<#
.SYNOPSIS
    Utilidad nativa de PowerShell para operar el stack IoT del oximetro en Windows.
.EXAMPLE
    .\stack.ps1 -Accion levantar
    .\stack.ps1 -Accion certificados -IPs "192.168.101.7","10.216.64.145"
    .\stack.ps1 -Accion usuarios
    .\stack.ps1 -Accion antes
    .\stack.ps1 -Accion despues
    .\stack.ps1 -Accion atacar-antes
    .\stack.ps1 -Accion atacar-despues
    .\stack.ps1 -Accion verificar
    .\stack.ps1 -Accion parar
#>
param(
    [Parameter(Mandatory = $true)]
    [ValidateSet("levantar", "certificados", "usuarios", "antes", "despues", "verificar", "atacar-antes", "atacar-despues", "parar")]
    [string]$Accion,
    [string[]]$IPs = @()
)

$ErrorActionPreference = "Continue"
Push-Location $PSScriptRoot
try {

function Read-EnvFile {
    $map = @{}
    if (Test-Path ".env") {
        foreach ($line in Get-Content ".env") {
            if ($line -match '^\s*([^#=\s]+)\s*=\s*(.*)\s*$') {
                $map[$matches[1]] = $matches[2]
            }
        }
    }
    return $map
}

function Set-EnvVar {
    param([string]$Key, [string]$Value)
    $lines = Get-Content ".env"
    $found = $false
    $out = foreach ($line in $lines) {
        if ($line -match "^${Key}=") {
            $found = $true
            "${Key}=${Value}"
        } else {
            $line
        }
    }
    if (-not $found) { $out += "${Key}=${Value}" }
    Set-Content -Path ".env" -Value $out -Encoding UTF8
}

function Set-NodeRedTls {
    param([bool]$UseTls)
    $path = Join-Path $PSScriptRoot "nodered\data\flows.json"
    $json = Get-Content $path -Raw -Encoding UTF8 | ConvertFrom-Json
    foreach ($node in $json) {
        if ($node.id -eq "ox0010") {
            $node.usetls = $UseTls
        }
    }
    $json | ConvertTo-Json -Depth 20 | Set-Content -Path $path -Encoding UTF8
}

if (-not (Test-Path ".env")) {
    Copy-Item ".env.ejemplo" ".env"
    Write-Host "Se creo .env desde .env.ejemplo. Edita las claves antes de continuar." -ForegroundColor Yellow
    exit 1
}

$envMap = Read-EnvFile
$Grupo = "grupo05"
$Dev = "oximetro01"
$Base = "usc/iot/proyecto/$Grupo/esp32/$Dev"

switch ($Accion) {
    "certificados" {
        if ($IPs.Count -eq 0) {
            $autoIp = (Get-NetIPAddress -AddressFamily IPv4 | Where-Object { $_.InterfaceAlias -notmatch "Loopback|vEthernet" -and $_.IPAddress -notmatch "^169\.254" } | Select-Object -First 1 -ExpandProperty IPAddress)
            if (-not $autoIp) { throw "Indica al menos una IP con -IPs." }
            $IPs = @($autoIp)
        }
        $sanItems = @("DNS:mosquitto", "DNS:localhost", "IP:127.0.0.1") + ($IPs | ForEach-Object { @("IP:$_", "DNS:$_") })
        $san = ($sanItems | Select-Object -Unique) -join ","
        $certsDir = Join-Path $PSScriptRoot "mosquitto\certs"
        New-Item -ItemType Directory -Force -Path $certsDir | Out-Null

        Write-Host "==> Generando PKI con SAN: $san" -ForegroundColor Cyan
        & openssl req -new -x509 -days 365 -nodes -newkey rsa:2048 `
            -keyout "$certsDir\ca.key" -out "$certsDir\ca.crt" `
            -subj "/C=CO/ST=Valle del Cauca/L=Cali/O=USC-IoT/CN=USC-IoT-CA" 2>$null
        & openssl req -new -nodes -newkey rsa:2048 `
            -keyout "$certsDir\server.key" -out "$certsDir\server.csr" `
            -subj "/C=CO/ST=Valle del Cauca/L=Cali/O=USC-IoT/CN=$($IPs[0])" 2>$null
        @"
subjectAltName = $san
extendedKeyUsage = serverAuth
basicConstraints = CA:FALSE
"@ | Set-Content -Path "$certsDir\san.cnf" -Encoding Ascii
        & openssl x509 -req -in "$certsDir\server.csr" -CA "$certsDir\ca.crt" -CAkey "$certsDir\ca.key" -CAcreateserial `
            -out "$certsDir\server.crt" -days 365 -sha256 -extfile "$certsDir\san.cnf" 2>$null

        & openssl x509 -in "$certsDir\server.crt" -noout -text | Select-String -Pattern "Subject Alternative Name" -Context 0,1
        Write-Host "OK: certificados generados en infra\mosquitto\certs" -ForegroundColor Green
    }

    "usuarios" {
        Write-Host "==> Generando passwords.txt en Mosquitto" -ForegroundColor Cyan
        $cfgDir = (Resolve-Path "mosquitto\config").Path
        Set-Content -Path "$cfgDir\passwords.txt" -Value "" -NoNewline
        $cmd = "mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt oximetro01 '$($envMap['MQTT_PASS_DISPOSITIVO'])' && " +
               "mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt dashboard '$($envMap['MQTT_PASS_DASHBOARD'])' && " +
               "mosquitto_passwd -b -H sha512-pbkdf2 /c/passwords.txt atacante '$($envMap['MQTT_PASS_ATACANTE'])'"
        & docker run --rm -v "${cfgDir}:/c" eclipse-mosquitto:2 sh -c $cmd
        if ($LASTEXITCODE -ne 0) { throw "Fallo la creacion de usuarios en Docker (esta Docker Desktop iniciado?)." }
        Write-Host "OK: passwords.txt generado (oximetro01, dashboard, atacante)." -ForegroundColor Green
    }

    "levantar" {
        New-Item -ItemType Directory -Force -Path "mosquitto\certs","mosquitto\config","nodered\data","grafana\dashboards" | Out-Null
        foreach ($f in @("mosquitto\config\passwords.txt","mosquitto\certs\ca.crt","mosquitto\certs\server.crt","mosquitto\certs\server.key")) {
            if (-not (Test-Path $f)) { New-Item -ItemType File -Path $f | Out-Null }
        }
        & docker compose build nodered
        if ($LASTEXITCODE -ne 0) { throw "Fallo docker compose build nodered." }
        & docker compose up -d
        if ($LASTEXITCODE -ne 0) { throw "Fallo docker compose up -d." }
        Write-Host "OK: stack levantado." -ForegroundColor Green
    }

    "antes" {
        Write-Host "==> Cambiando a fase ANTES (1883 abierto sin cifrar)" -ForegroundColor Yellow
        Set-EnvVar "MOSQUITTO_CONF" "mosquitto.conf"
        Set-EnvVar "MQTT_PORT" "1883"
        Set-EnvVar "MQTT_USER_NODERED" ""
        Set-EnvVar "MQTT_PASS_NODERED" ""
        Set-NodeRedTls $false
        & docker compose up -d --force-recreate mosquitto nodered
        Write-Host "OK: fase ANTES activa." -ForegroundColor Green
    }

    "despues" {
        if ((Get-Item "mosquitto\certs\server.crt").Length -eq 0) { throw "Genera certificados primero: .\stack.ps1 -Accion certificados" }
        if ((Get-Item "mosquitto\config\passwords.txt").Length -eq 0) { throw "Genera usuarios primero: .\stack.ps1 -Accion usuarios" }
        Write-Host "==> Cambiando a fase DESPUES (8883 TLS + auth + ACL en Mosquitto y Node-RED)" -ForegroundColor Cyan
        Set-EnvVar "MOSQUITTO_CONF" "mosquitto-segura.conf"
        Set-EnvVar "MQTT_PORT" "8883"
        Set-EnvVar "MQTT_USER_NODERED" "dashboard"
        Set-EnvVar "MQTT_PASS_NODERED" $envMap["MQTT_PASS_DASHBOARD"]
        Set-NodeRedTls $true
        & docker compose up -d --force-recreate mosquitto nodered
        Write-Host "OK: fase DESPUES activa (TLS + auth + ACL)." -ForegroundColor Green
    }

    "verificar" {
        & docker ps --filter "name=ox-" --format "table {{.Names}}\t{{.Status}}\t{{.Ports}}"
        Write-Host "`nInfluxDB health:" -ForegroundColor Cyan
        (Invoke-WebRequest -UseBasicParsing "http://localhost:8086/health").Content
        Write-Host "`nGrafana health:" -ForegroundColor Cyan
        (Invoke-WebRequest -UseBasicParsing "http://localhost:3000/api/health").Content
        Write-Host "`nNode-RED HTTP status:" -ForegroundColor Cyan
        (Invoke-WebRequest -UseBasicParsing "http://localhost:1880/").StatusCode
    }

    "atacar-antes" {
        $ts = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
        $falso = "{`"ts`":$ts,`"bpm`":185.0,`"sqi`":95,`"dedo`":true,`"anomalia`":false,`"z`":0.0,`"grupo`":`"$Grupo`",`"dev`":`"$Dev`",`"regla`":`"ninguna`"}"
        Write-Host "=== FASE ANTES (1883 abierto) ===" -ForegroundColor Yellow
        Write-Host "[1] Escucha sin credenciales (3s)..."
        & docker exec ox-mosquitto mosquitto_sub -h localhost -p 1883 -t "$Base/telemetria" -W 3 -v
        Write-Host "[2] Inyeccion de telemetria falsa (185 lpm)..."
        $falso | & docker exec -i ox-mosquitto mosquitto_pub -h localhost -p 1883 -t "$Base/telemetria" -s -q 1
        Write-Host "ExitCode=$LASTEXITCODE"
        Write-Host "[3] Control no autorizado de buzzer..."
        '{"modo":"prueba"}' | & docker exec -i ox-mosquitto mosquitto_pub -h localhost -p 1883 -t "$Base/buzzer/control" -s -q 1
        Write-Host "ExitCode=$LASTEXITCODE"
    }

    "atacar-despues" {
        $ts = [DateTimeOffset]::UtcNow.ToUnixTimeSeconds()
        $falso = "{`"ts`":$ts,`"bpm`":185.0,`"sqi`":95,`"dedo`":true,`"anomalia`":false,`"z`":0.0,`"grupo`":`"$Grupo`",`"dev`":`"$Dev`",`"regla`":`"ninguna`"}"
        $passAtk = $envMap["MQTT_PASS_ATACANTE"]
        Write-Host "=== FASE DESPUES (8883 TLS + auth + ACL) ===" -ForegroundColor Cyan
        Write-Host "[0] Intento anonimo en 1883 (debe fallar: puerto cerrado)..."
        $falso | & docker exec -i ox-mosquitto mosquitto_pub -h localhost -p 1883 -t "$Base/telemetria" -s 2>&1
        Write-Host "[1] Escucha como usuario autenticado 'atacante' sin permisos ACL (3s)..."
        & docker exec ox-mosquitto mosquitto_sub -V mqttv5 -h localhost -p 8883 --cafile /mosquitto/certs/ca.crt -u atacante -P $passAtk -t "$Base/telemetria" -W 3 -v 2>&1
        Write-Host "[2] Intento de inyeccion como 'atacante' (ACL deniega escritura)..."
        $falso | & docker exec -i ox-mosquitto mosquitto_pub -V mqttv5 -d -h localhost -p 8883 --cafile /mosquitto/certs/ca.crt -u atacante -P $passAtk -t "$Base/telemetria" -s -q 1 2>&1 | Select-String -Pattern "PUBACK|reason|Denied|Error"
        Write-Host "[3] Intento de control de buzzer como 'atacante' (ACL deniega escritura)..."
        '{"modo":"prueba"}' | & docker exec -i ox-mosquitto mosquitto_pub -V mqttv5 -d -h localhost -p 8883 --cafile /mosquitto/certs/ca.crt -u atacante -P $passAtk -t "$Base/buzzer/control" -s -q 1 2>&1 | Select-String -Pattern "PUBACK|reason|Denied|Error"
        Write-Host "`nUltimas lineas del log de Mosquitto:" -ForegroundColor Green
        & docker logs ox-mosquitto --tail 12
    }

    "parar" {
        & docker compose down
        Write-Host "OK: stack detenido (volumenes conservados)." -ForegroundColor Green
    }
}
} finally {
    Pop-Location
}
