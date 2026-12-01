xr# Guía Paso a Paso de Comprobación, Seguridad TLS/Ataques e Informe de Anomalías

**Proyecto:** Prototipo de Oxímetro de Pulso IoT — **Grupo 05** (`grupo05` / `oximetro01`)  
**Curso:** Internet de las Cosas · Universidad Santiago de Cali · 2026B  
**Autores:** Harold Montiel — Lucyana Rios

> Esta guía está diseñada para comprobar **de punta a punta** que todo el sistema funciona correctamente antes y durante la sustentación final, cubriendo: hardware + firmware, Docker + InfluxDB + Grafana, generación del **informe de anomalías**, y la demostración completa de **seguridad (ataques ANTES → activación TLS + Auth + ACL en Mosquitto, Node-RED y ESP32 → ataques DESPUÉS)**.

---

## 0. Lista de verificación previa (antes de empezar)

### 0.1 Hardware físico

- [ ] **LM324 alimentado a 3,3 V** (protege el ADC `GPIO3` del ESP32-C3).
- [ ] **CNY70** conectado a la entrada del LM324 y salida a `GPIO3`.
- [ ] **DS18B20** conectado a `GPIO1` con su **resistencia pull-up de 4,7 kΩ entre DATA y 3V3**.
- [ ] **OLED SSD1306** en `GPIO8 (SDA)` y `GPIO9 (SCL)` _(no pulsar el botón BOOT mientras mide)_.
- [ ] **microSD** (formateada en **FAT32**) en `GPIO4–GPIO7`, módulo alimentado a **5 V**.
- [ ] **Buzzer** conectado a `GPIO10`.
- [ ] **Sin canal DC opcional** (`PIN_DC = -1` en `config.h`, `pi_valida = false`).

### 0.2 Red, IP del PC y Firewall de Windows

1. Conecta **tanto tu PC como el ESP32-C3** a la **misma red Wi-Fi de 2.4 GHz** (recomendado: hotspot del celular).
2. En PowerShell, averigua la IP actual de tu PC en esa red:
   ```powershell
   Get-NetIPAddress -AddressFamily IPv4 | Where-Object { $_.InterfaceAlias -notmatch "Loopback|vEthernet" -and $_.IPAddress -notmatch "^169\.254" } | Select-Object InterfaceAlias, IPAddress
   ```
   Anota esa IP; en el resto de la guía la llamaremos **`<IP_PC>`** (ejemplo: `10.216.64.145` o `192.168.101.7`).
3. **Permite los puertos MQTT en el Firewall de Windows** (ejecutar una sola vez en PowerShell como **Administrador**; si el firewall bloquea `1883` o `8883`, el ESP32 dará error `estado=-2`):
   ```powershell
   New-NetFirewallRule -DisplayName "Oximetro MQTT 1883" -Direction Inbound -Protocol TCP -LocalPort 1883 -Action Allow
   New-NetFirewallRule -DisplayName "Oximetro MQTTS 8883" -Direction Inbound -Protocol TCP -LocalPort 8883 -Action Allow
   ```
4. Abre **Docker Desktop** y espera a que el motor indique _Running_.

---

## 1. Levantar y comprobar el Stack Docker (Fase ANTES)

Abre PowerShell en la raíz del proyecto (`C:\PlatformIO\IoT_Proyecto_Final\oximetro-iot`):

```powershell
cd infra
.\stack.ps1 -Accion levantar
.\stack.ps1 -Accion antes
.\stack.ps1 -Accion verificar
```

### Qué debes confirmar

- Los 4 contenedores aparecen activos (`Up`):
  - `ox-mosquitto` (`healthy`, escuchando en `1883`)
  - `ox-influxdb` (`healthy`, `:8086`)
  - `ox-nodered` (`healthy`, `:1880`)
  - `ox-grafana` (`Up`, `:3000`)
- `InfluxDB health` devuelve `"status":"pass"`.
- `Grafana health` devuelve `"database":"ok"`.
- `Node-RED HTTP status` devuelve `200`.
- Abre en el navegador:
  - **Node-RED Dashboard:** `http://localhost:1880/dashboard`
  - **Grafana:** `http://localhost:3000` (usuario/clave de `infra/.env` → carpeta **Oximetro IoT** → dashboard **Oximetro de pulso IoT**).
  - Verifica en Grafana **Alerting → Alert rules** que aparezcan las 2 reglas aprovisionadas:
    1. `Anomalia cardiaca o de senal detectada`
    2. `Dispositivo sin reportar (fallo tecnico)`

---

## 2. Compilar, grabar y verificar el ESP32-C3 (Modo ANTES, sin TLS)

### 2.1 Configurar `firmware/src/config.h`

Verifica en `firmware/src/config.h`:

- `#define GRUPO "grupo05"`
- `#define WIFI_SSID "..."` y `#define WIFI_PASS "..."` (red 2.4 GHz del hotspot)
- `#define USAR_TLS 0`
- En la rama `#if USAR_TLS == 0`, actualiza `#define MQTT_BROKER "<IP_PC>"` con la IP que obtuviste en el paso 0.2.

### 2.2 Compilar, grabar y abrir Monitor Serie

```powershell
cd ..\firmware
pio run -t upload
pio device monitor
```

_(Si aparece `No serial data received`, desconecta temporalmente el OLED de GPIO8/9 o mantén pulsado `BOOT`, pulsa y suelta `RESET`, suelta `BOOT` y vuelve a ejecutar `pio run -t upload`.)_

### 2.3 Checklist del Monitor Serie y periféricos

Comprueba en el Monitor Serie que aparezca:

1. `Grupo: grupo05   Dispositivo: oximetro01`
2. `Seguridad: SIN CIFRAR (demo vulnerable)`
3. `OLED: iniciada`
4. `DS18B20: 1 sensor(es) en el bus de GPIO1`
5. `SD: montada, ... MB`
6. `WiFi: OK  IP=...`
7. `NTP: OK  epoch=17...` _(obligatorio: sin NTP válido Node-RED descarta `ts` y TLS falla)_
8. `MQTT: conectado`
9. Al colocar el dedo sobre el CNY70 y el DS18B20, líneas cada 1 s con formato:
   ```text
   [NET]  bpm= 74.2  ibi= 809  AC= 24.5mV  DC=1180mV  SQI= 92  T=32.40C  dedo
   ```
10. **Prueba de retirada de dedo:** retira el dedo → en ~3 s debe pasar a `----`, `bpm=nan`, OLED muestra `SIN DEDO`, y el gauge de Node-RED baja a `0` (no queda congelado).
11. **Prueba de control remoto del buzzer (verifica `mqtt.loop()`):** en `http://localhost:1880/dashboard`, pulsa **Probar buzzer** → el buzzer físico debe emitir los 3 tonos ascendentes (`1500/2000/2500 Hz`). Prueba también el interruptor **Silenciar buzzer**.
12. **Prueba de gestión de fallos de conexión (buffer offline):**
    - Desactiva brevemente el Wi-Fi/hotspot durante **20–30 segundos** con el dedo puesto.
    - En Monitor Serie las líneas cambiarán de `[NET]` a `[BUF]`.
    - Vuelve a activar el Wi-Fi → al reconectar verás `[buffer] ... registros recuperados`.
    - En **Grafana Panel 9** (_Dato en vivo frente a dato recuperado del buffer_) aparecerá la serie `buffer` rellenando el hueco cronológico exacto.
13. **Verificación de Grafana y InfluxDB en vivo:**
    - En **Grafana** (`http://localhost:3000`):
      - Panel 1 (_Frecuencia cardiaca_) muestra el BPM en `lpm`.
      - Panel 2 (_SQI_) muestra una sola aguja (`0–100 %`).
      - Panel 3 (_Estado del detector_) muestra **una sola caja** diciendo **`NORMAL`** (verde) o **`ANOMALIA`** (rojo).
      - Panel 10 (_Temperatura periférica_) muestra la lectura del DS18B20 en `°C`.
      - Panel 5 muestra una sola línea continua de BPM.
    - En **InfluxDB** (`http://localhost:8086` → _Data Explorer_): pega y ejecuta las 4 consultas de `infra/grafana/consultas-flux.md` para confirmar que devuelven datos reales de `grupo05`.

---

## 3. Prueba de Anomalías y Generación del Informe de Desempeño

Esta sección cubre el **15 %** de la rúbrica (_Detección de anomalías: método, alerta, demostración en vivo y evaluación de desempeño reportando detecciones y falsas alarmas_).

### 3.1 Validación previa sin hardware (respaldo algorítmico)

Desde la raíz del proyecto:

```powershell
python analisis\verificar_dsp.py
python analisis\evaluar_anomalias.py --sintetico
```

- `verificar_dsp.py` debe terminar con `RESULTADO: TODAS LAS PRUEBAS PASAN` (error < 1 lpm en 45–180 lpm).
- `evaluar_anomalias.py --sintetico` muestra la comparación `R1` (umbral fijo) vs `R2` (z-score robusto) vs `R3` (EWMA) vs `Firmware completo (R1+R2+R3+R4, 3/3)`.

### 3.2 Protocolo de prueba física real (20 minutos)

Con el stack Docker arriba y el ESP32-C3 publicando `[NET]` (y guardando también en microSD):

> **IMPORTANTE SOBRE LA HORA (`UTC`):** Tanto InfluxDB como la microSD guardan marcas de tiempo en **UTC**. Colombia está en **UTC-5**. Para anotar el instante exacto en formato ISO UTC sin cometer un error de 5 horas, ejecuta este comando en PowerShell cada vez que inicies o termines una maniobra:
>
> ```powershell
> (Get-Date).ToUniversalTime().ToString("yyyy-MM-ddTHH:mm:ssZ")
> ```

Realiza el siguiente guion cronometrado y anota los tiempos `inicio,fin,etiqueta` en `analisis\eventos.csv` (puedes copiar `analisis\eventos_ejemplo.csv` como plantilla):

| Minuto          | Maniobra física                                                                                                | Qué anomalía provoca                                                | Etiqueta sugerida en `eventos.csv`                                        |
| --------------- | -------------------------------------------------------------------------------------------------------------- | ------------------------------------------------------------------- | ------------------------------------------------------------------------- |
| `00:00 – 05:00` | Reposo sentado, mano quieta y tibia                                                                            | Ninguna (establece línea base y llena ventana de 60 s)              | _(no se anota)_                                                           |
| `05:00 – 05:30` | **20 sentadillas** y volver a poner el dedo inmediatamente                                                     | Taquicardia real + desviación > 3σ (`R2_zscore` / `R3_ewma` / `R1`) | `taquicardia_por_ejercicio`                                               |
| `05:30 – 08:00` | Recuperación en reposo _(nota: si el BPM sigue elevado respecto a la línea base, R3 EWMA detectará la deriva)_ | Deriva lenta de recuperación                                        | _(opcional: documentar si se incluye en la etiqueta o como recuperación)_ |
| `08:00 – 08:20` | **Retirar completamente el dedo** del CNY70 durante 20 s                                                       | Anomalía de calidad de señal (`R4_senal`)                           | `dedo_retirado`                                                           |
| `08:20 – 11:00` | Reposo normal                                                                                                  | Ninguna                                                             | _(no se anota)_                                                           |
| `11:00 – 11:30` | **Aguantar la respiración ~25 s** (apnea voluntaria)                                                           | Bradicardia relativa / variación de ritmo (`R2`/`R3`)               | `apnea_voluntaria`                                                        |
| `11:30 – 15:00` | Reposo normal                                                                                                  | Ninguna                                                             | _(no se anota)_                                                           |
| `15:00 – 15:15` | **Mover el dedo bruscamente** sobre el sensor durante 15 s                                                     | Artefacto de movimiento / caída de SQI (`R4_senal`)                 | `artefacto_movimiento`                                                    |
| `15:15 – 20:00` | Reposo final                                                                                                   | Ninguna                                                             | _(no se anota)_                                                           |

Ejemplo de `analisis\eventos.csv`:

```csv
inicio,fin,etiqueta
2026-11-30T18:05:00Z,2026-11-30T18:05:30Z,taquicardia_por_ejercicio
2026-11-30T18:08:00Z,2026-11-30T18:08:20Z,dedo_retirado
2026-11-30T18:11:00Z,2026-11-30T18:11:30Z,apnea_voluntaria
2026-11-30T18:15:00Z,2026-11-30T18:15:15Z,artefacto_movimiento
```

### 3.3 Generar el informe cuantitativo de anomalías y la gráfica

**Opción A — Leyendo directamente desde InfluxDB local (recomendada):**

1. Asegúrate de tener instalado el SDK de Python (solo la primera vez):
   ```powershell
   pip install influxdb-client matplotlib
   ```
2. Lee el token desde `infra\.env` (sin escribirlo a mano en el historial) y ejecuta la evaluación:
   ```powershell
   $token = (Get-Content infra\.env | Select-String '^INFLUX_TOKEN=').ToString().Split('=')[1]
   python analisis\evaluar_anomalias.py --influx --token $token --horas 1 --eventos analisis\eventos.csv --grafica analisis\resultado_anomalias.png
   ```

**Opción B — Plan B desde la tarjeta microSD (si no hubo red):**

1. Extrae la microSD del prototipo y copia `/ox_AAAAMMDD.csv` a la carpeta `analisis\`.
2. Ejecuta:
   ```powershell
   python analisis\evaluar_anomalias.py --csv analisis\ox_20261130.csv --eventos analisis\eventos.csv --grafica analisis\resultado_anomalias.png
   ```

### 3.4 Qué debes incluir en tu informe técnico y diapositivas

- La **tabla comparativa** completa (`VP`, `FN`, `FA`, `Precisión`, `Recall`, `F1`) que imprime el script para `R1` (umbral fijo), `R2` (z-score robusto), `R3` (EWMA), `R2 o R3 crudo` (sin histéresis) y `Firmware completo (R1+R2+R3+R4, 3/3)`.
- La imagen **`analisis\resultado_anomalias.png`** (curva real de BPM, franjas naranjas = eventos reales etiquetados, franjas rojas = alarmas disparadas por el detector).
- **Idea clave para defender:** demuestra numéricamente cómo el **debounce/histéresis 3/3** reduce drásticamente las falsas alarmas frente al detector crudo y cómo **R2+R3** detectan anomalías contextuales (ej. salto de 72 a 98 lpm o bradicardia relativa) que el umbral fijo `R1 (50–120 lpm)` no detecta.

---

## 4. Demostración de Seguridad: Ataques ANTES → TLS + Auth + ACL → Ataques DESPUÉS

Esta sección cubre el **20 %** de la rúbrica (_Análisis de la superficie de ataque + demostración antes y después del componente_). El análisis formal está en [docs/analisis-superficie-ataque.md](file:///C:/PlatformIO/IoT_Proyecto_Final/oximetro-iot/docs/analisis-superficie-ataque.md).

### 4.1 Fase ANTES — Ejecutar los 3 ataques contra el sistema vulnerable (puerto 1883)

1. Confirma que el stack está en fase ANTES y el ESP32 está conectado (`USAR_TLS 0`):
   ```powershell
   cd infra
   .\stack.ps1 -Accion antes
   ```
2. _(Opcional, muy alto impacto visual)_ Abre **Wireshark**, selecciona tu interfaz Wi-Fi y aplica el filtro:
   ```text
   tcp.port == 1883
   ```
   Haz clic derecho sobre un paquete MQTT → **Follow → TCP Stream**: se verá el tópico `usc/iot/proyecto/grupo05/...` y el JSON de signos vitales **completamente en texto claro**.
3. Ejecuta los 3 ataques en vivo:
   ```powershell
   .\stack.ps1 -Accion atacar-antes
   ```
4. **Comprueba y muestra al docente que los 3 ataques tuvieron éxito:**
   - **Ataque 1 (Fuga de información — STRIDE Information Disclosure):** si el ESP32 está enviando telemetría, el comando `[1]` imprime en consola los signos vitales sin ninguna credencial.
   - **Ataque 2 (Suplantación — STRIDE Spoofing/Tampering):** el comando `[2]` inyecta `185.0 lpm` falsos (`ExitCode=0`). Mira **Grafana Panel 1 / Panel 5**: aparece el pico falso de 185 lpm en la base de datos.
   - **Ataque 3 (Control no autorizado del actuador — STRIDE Elevation of Privilege):** el comando `[3]` envía `{"modo":"prueba"}` a `buzzer/control` (`ExitCode=0`) y **el buzzer físico del ESP32 suena sin autorización**.

---

### 4.2 Activar la protección completa (TLS 1.2/1.3 + Autenticación PBKDF2-SHA512 + ACL en Mosquitto, Node-RED y ESP32)

Ejecuta estos 5 pasos en orden:

1. **Generar certificados PKI con SAN incluyendo `DNS:mosquitto` (para Node-RED) y la IP actual de tu PC (para el ESP32):**

   ```powershell
   cd infra
   .\stack.ps1 -Accion certificados -IPs "<IP_PC>"
   ```

   _(Si quieres incluir dos IPs —por ejemplo Wi-Fi casa y hotspot celular— pásalas separadas por coma: `-IPs "192.168.101.7","10.216.64.145"`.)_
   Verifica que la salida muestre `X509v3 Subject Alternative Name` con `DNS:mosquitto` y `IP Address:<IP_PC>`.

2. **Generar el archivo de usuarios y contraseñas (`passwords.txt`):**

   ```powershell
   .\stack.ps1 -Accion usuarios
   ```

   Esto crea los hashes `sha512-pbkdf2` para `oximetro01`, `dashboard` y `atacante` usando las claves de `infra\.env`.

3. **Copiar el certificado raíz CA (`ca.crt`) al firmware (`firmware\src\certs.h`):**
   - Abre `infra\mosquitto\certs\ca.crt` y copia **todo su contenido** (desde `-----BEGIN CERTIFICATE-----` hasta `-----END CERTIFICATE-----`).
   - Pégalo en `firmware\src\certs.h` dentro de `R"EOF( ... )EOF"`.
   - _(Nunca uses `setInsecure()` en el ESP32: `setCACert(CA_CERT)` es lo que bloquea ataques MITM.)_

4. **Activar TLS en el firmware (`firmware\src\config.h`) y regrabar el ESP32-C3:**
   - Cambia `#define USAR_TLS 0` por `#define USAR_TLS 1`.
   - Verifica en la rama `#else` que:
     - `#define MQTT_BROKER "<IP_PC>"` (idéntica a la IP del SAN)
     - `#define MQTT_PUERTO 8883`
     - `#define MQTT_USER "oximetro01"`
     - `#define MQTT_PASS` coincida con `MQTT_PASS_DISPOSITIVO` en `infra\.env`.
   - Compila y graba:
     ```powershell
     cd ..\firmware
     pio run -t upload
     pio device monitor
     ```

5. **Cambiar Mosquitto y Node-RED a fase DESPUÉS (puerto 8883 TLS + usuario `dashboard`):**
   ```powershell
   cd ..\infra
   .\stack.ps1 -Accion despues
   ```

### 4.3 Verificar que el sistema legítimo sigue funcionando bajo TLS

1. **Monitor Serie del ESP32-C3:** debe mostrar:
   - `Seguridad: TLS + auth + ACL`
   - `NTP: OK`
   - `MQTT: conectando a <IP_PC>:8883 ... conectado`
   - Líneas `[NET]` normales con BPM y temperatura.
2. **Logs de Node-RED (autenticado por TLS como `dashboard`):**
   ```powershell
   docker logs ox-nodered --tail 15
   ```
   Debe mostrar:
   ```text
   [mqtt-broker:Mosquitto del stack] Connected to broker: node-red-oximetro@mqtts://mosquitto:8883
   ```
3. **Logs de Mosquitto:**
   ```powershell
   docker logs ox-mosquitto --tail 15
   ```
   Debe mostrar las conexiones cifradas (`negotiated TLSv1.2/TLSv1.3`) de `u'dashboard'` (Node-RED) y `u'oximetro01'` (ESP32-C3).
4. **Grafana (`http://localhost:3000`):** confirma que las gráficas siguen recibiendo los latidos reales en vivo sin interrupción.

---

### 4.4 Fase DESPUÉS — Repetir los mismos 3 ataques contra el sistema protegido

1. _(Opcional)_ En **Wireshark**, cambia el filtro a:
   ```text
   tcp.port == 8883
   ```
   Muestra al docente que ahora solo se observan paquetes **`Application Data` cifrados** (ni el tópico ni los signos vitales son legibles).
2. Ejecuta los ataques en fase DESPUÉS:
   ```powershell
   cd infra
   .\stack.ps1 -Accion atacar-despues
   ```
3. **Evidencia exacta que debes mostrar (0 de 3 ataques exitosos):**
   - **Paso `[0]` (Puerto 1883 anónimo):** falla de inmediato porque el puerto `1883` en claro está cerrado.
   - **Ataque `[1]` (Fuga de información como `atacante` autenticado):** termina en `Timed out` con **0 mensajes recibidos** (autenticar ≠ autorizar: el ACL no da permiso de lectura a `atacante`).
   - **Ataque `[2]` (Inyección falsa de 185 lpm como `atacante`):** Mosquitto responde explícitamente:
     ```text
     received PUBACK (Mid: 1, RC:135)
     ```
     (`RC:135 = Not authorized` en MQTT v5). **Grafana no registra ningún pico de 185 lpm.**
   - **Ataque `[3]` (Control no autorizado del buzzer como `atacante`):** Mosquitto responde **`PUBACK (Mid: 1, RC:135)`** y **el buzzer físico NO suena**.
   - **Prueba adicional opcional (dispositivo clonado):** si cambias `MQTT_PASS` en `config.h` por una clave errónea, el Monitor Serie del ESP32 mostrará `fallo MQTT, estado=5` (no autorizado).
   - **Mitigación adicional opcional (Editor Node-RED):** si deseas demostrar también protección del editor web en `:1880`, genera el hash con `docker compose exec nodered npx node-red admin hash-pw`, descomenta `adminAuth` en `infra/nodered/data/settings.js` y reinicia Node-RED (`docker compose restart nodered`).

---

## 5. Solución rápida de problemas (Troubleshooting)

| Síntoma                                                        | Causa más probable                                                                                                                 | Solución inmediata                                                                                                                                 |
| -------------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------- | -------------------------------------------------------------------------------------------------------------------------------------------------- |
| `MQTT: fallo, estado=-2` en modo `USAR_TLS 0`                  | Firewall de Windows bloqueando `1883` o `MQTT_BROKER` no coincide con `<IP_PC>`                                                    | Revisa `ipconfig`, actualiza `MQTT_BROKER` en `config.h` y crea la regla de firewall del paso 0.2.                                                 |
| `MQTT: fallo, estado=-2` en modo `USAR_TLS 1`                  | 1) `NTP` falló (sin fecha válida); 2) `<IP_PC>` no está en el SAN del certificado; 3) `certs.h` desactualizado; 4) Firewall `8883` | Revisa `NTP: OK` en serie; corre `.\stack.ps1 -Accion certificados -IPs "<IP_PC>"`; actualiza `certs.h` y regraba; abre puerto `8883` en firewall. |
| `MQTT: fallo, estado=5`                                        | Clave de `oximetro01` en `config.h` distinta a `MQTT_PASS_DISPOSITIVO` en `infra/.env` o falta correr `usuarios`                   | Iguala ambas claves y ejecuta `.\stack.ps1 -Accion usuarios` + `docker compose restart mosquitto`.                                                 |
| `DS18B20: 0 sensor(es)` o `T=nan`                              | Falta resistencia pull-up de `4,7 kΩ` entre `GPIO1` y `3V3`, o cable suelto                                                        | Revisa la resistencia de `4,7 kΩ` y el pinout del DS18B20 (GND / DATA / VDD).                                                                      |
| Grafana sin datos aunque el ESP32 diga `[NET]`                 | `ox-nodered` desconectado del broker o `NTP` del ESP32 falló (`ts < 1700000000`)                                                   | Revisa `docker logs ox-nodered --tail 30`; confirma `Connected to broker` y `NTP: OK` en el ESP32.                                                 |
| `No serial data received` al grabar ESP32-C3                   | `GPIO8`/`GPIO9` (pines de strapping) retenidos por el OLED                                                                         | Desconecta el conector del OLED (o pulsa `BOOT` + `RESET`), graba y vuelve a conectar el OLED.                                                     |
| Al terminar la prueba quieres volver a empezar en modo abierto | Stack quedó en fase `DESPUÉS`                                                                                                      | Ejecuta `.\infra\stack.ps1 -Accion antes` y pon `USAR_TLS 0` en `config.h`.                                                                        |

---

## 6. Guion sugerido para los 15 minutos de sustentación

| Tiempo          | Bloque                                                 | Qué mostrar en pantalla / hardware                                                                                                                                                                                                                                                                                                          |
| --------------- | ------------------------------------------------------ | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| `0:00 – 2:00`   | **Problemática, alcance metrológico y arquitectura**   | Explicar por qué CNY70 (1 longitud de onda) mide BPM/PPG y **no SpO₂**, justificación de ESP32-C3 + DS18B20 + OLED + microSD + Docker local.                                                                                                                                                                                                |
| `2:00 – 5:00`   | **Prototipo físico + Base de datos + Visualización**   | Mostrar el prototipo midiendo en vivo (OLED + Node-RED onda PPG 25 Hz + Grafana 11 paneles + botón _Probar buzzer_ + consultas Flux en InfluxDB + recuperación de buffer offline).                                                                                                                                                          |
| `5:00 – 8:30`   | **Detección de anomalías (en vivo + informe)**         | Provocar una anomalía en vivo (retirar dedo / ejercicio / apnea) mostrando alerta en OLED, buzzer, Node-RED y Grafana (Panel 3 `ANOMALIA`, anotaciones rojas y Panel 7 por regla). Mostrar tabla real `VP/FN/FA/F1` y `resultado_anomalias.png` comparando R1 vs R2+R3+debounce 3/3.                                                        |
| `8:30 – 13:30`  | **Seguridad (Superficie de ataque + ANTES y DESPUÉS)** | Resumen de activos/amenazas STRIDE (`docs/analisis-superficie-ataque.md`). Ejecutar `atacar-antes` (3/3 exitosos: fuga, 185 lpm en Grafana y buzzer sonando). Cambiar a `despues` (`USAR_TLS 1`) y ejecutar `atacar-despues` (0/3 exitosos: `1883` cerrado, `PUBACK RC:135`, Node-RED en `mqtts://mosquitto:8883` y ESP32 real graficando). |
| `13:30 – 15:00` | **Conclusiones y trabajo futuro**                      | Resumen de logros, limitaciones honestas (SpO₂ de 2 longitudes de onda, mTLS, cifrado de flash) y cierre para los 5 min de preguntas.                                                                                                                                                                                                       |
