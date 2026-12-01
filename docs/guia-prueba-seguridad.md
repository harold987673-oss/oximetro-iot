# Guía Paso a Paso — Prueba y Demostración del Apartado de Seguridad (20 %)

**Proyecto:** Prototipo de Oxímetro de Pulso IoT — **Grupo 05** (`grupo05` / `oximetro01`)  
**Entorno verificado:** Hotspot Móvil de Windows (**IP fija `192.168.137.1`**, banda 2,4 GHz) + Docker local (`ox-mosquitto`, `ox-nodered`, `ox-influxdb`, `ox-grafana`) + ESP32-C3 SuperMini  
**Análisis de superficie de ataque de soporte:** [docs/analisis-superficie-ataque.md](analisis-superficie-ataque.md)

> Esta guía permite ejecutar, comprobar y sustentar frente al docente la demostración obligatoria **ANTES vs. DESPUÉS** exigida en el punto **7.4 Seguridad (20 %)** de `especificaciones_proyecto_iot.pdf`: los **mismos 3 ataques STRIDE** pasan de **3/3 exitosos** a **0/3 exitosos**, manteniendo el prototipo legítimo y Grafana operando en vivo sobre TLS.

---

## 0. Preparación rápida (antes de entrar a sustentar)

1. **Hotspot Móvil de Windows activo** en banda **2,4 GHz** (tu PC tiene la IP fija `192.168.137.1`; así evitas el aislamiento entre clientes del celular y el certificado TLS no caduca por cambio de IP).
2. **Docker Desktop abierto** y servicio nativo `Mosquitto Broker` de Windows detenido (`Stopped`, para no chocar con el puerto `1883` de Docker).
3. **Reglas de Firewall de Windows creadas** (solo una vez en PowerShell como **Administrador**):
   ```powershell
   New-NetFirewallRule -DisplayName "Oximetro MQTT 1883" -Direction Inbound -Protocol TCP -LocalPort 1883 -Action Allow
   New-NetFirewallRule -DisplayName "Oximetro MQTTS 8883" -Direction Inbound -Protocol TCP -LocalPort 8883 -Action Allow
   New-NetFirewallRule -DisplayName "Oximetro HTTP 1880" -Direction Inbound -Protocol TCP -LocalPort 1880 -Action Allow
   ```
4. **Confirma que los certificados actuales incluyen `192.168.137.1` y `DNS:mosquitto` en el SAN** y que `passwords.txt` existe:
   ```powershell
   openssl x509 -in infra\mosquitto\certs\server.crt -noout -text | Select-String -Pattern "Subject Alternative Name" -Context 0,1
   Get-Item infra\mosquitto\config\passwords.txt | Select-Object Name, Length
   ```
   *(Si `passwords.txt` estuviera vacío o cambiara tu IP, ejecuta `.\infra\stack.ps1 -Accion certificados -IPs "192.168.137.1"` y `.\infra\stack.ps1 -Accion usuarios`.)*
5. **Abre estas 3 ventanas en pantalla:**
   - **Grafana:** `http://localhost:3000` → carpeta *Oximetro IoT* → dashboard *Oximetro de pulso IoT* (Panel 1 BPM y Panel 5 en vivo).
   - **PowerShell** ubicado en `C:\PlatformIO\IoT_Proyecto_Final\oximetro-iot\infra`.
   - *(Opcional, muy alto impacto)* **Wireshark** capturando sobre la interfaz del Hotspot Móvil (`Local Area Connection* ...`).

---

## Paso 1 — Fase ANTES (sistema vulnerable: 3/3 ataques exitosos)

### 1.1 Verificar modo abierto (`1883` en claro, anónimo)
En `firmware/src/config.h` confirma `#define USAR_TLS 0` y `#define MQTT_BROKER "192.168.137.1"` (con el firmware ya grabado en el ESP32-C3). Luego en PowerShell (`infra\`):

```powershell
.\stack.ps1 -Accion antes
.\stack.ps1 -Accion verificar
```

Confirma en Grafana que llegan los latidos reales del ESP32-C3 (y que Node-RED en `http://localhost:1880/dashboard` muestra `DISPOSITIVO EN LINEA`).

### 1.2 Evidencia de tráfico en texto claro (opcional en Wireshark)
Aplica el filtro:
```text
tcp.port == 1883
```
Haz clic derecho en un paquete `MQTT Publish Message` → **Follow → TCP Stream**. Señala al docente que el tópico `usc/iot/proyecto/grupo05/esp32/oximetro01/telemetria` y los signos vitales (`bpm`, `temp_c`, `anomalia`) viajan **completamente legibles en texto claro**.

### 1.3 Ejecutar los 3 ataques STRIDE en fase ANTES
```powershell
.\stack.ps1 -Accion atacar-antes
```

### Qué señalar al docente (3/3 exitosos)
| Ataque | Amenaza STRIDE / OWASP | Evidencia visible en vivo |
|---|---|---|
| **`[1]` Escucha sin credenciales** | *Information Disclosure* (I7) | El atacante se suscribe al tópico de `grupo05` sin usuario ni clave y captura los signos vitales del paciente. |
| **`[2]` Inyección falsa (`185,0 lpm`)** | *Spoofing / Tampering* (I1 / I6) | `ExitCode=0`. En **Grafana** (Panel 1 / Panel 5) aparece un pico fraudulento de **185 lpm** guardado en InfluxDB como si viniera del oxímetro real. |
| **`[3]` Control remoto del buzzer** | *Elevation of Privilege* (I1 / I6) | `ExitCode=0`. El **buzzer físico del ESP32-C3 suena** (y un atacante podría enviar `{"modo":"silencio"}` para desactivar la alarma clínica silenciosamente). |

---

## Paso 2 — Aplicar la protección completa (TLS + Auth + ACL en Mosquitto, Node-RED y ESP32-C3)

### 2.1 Activar TLS en el ESP32-C3 y regrabar
1. Confirma que `firmware/src/certs.h` contiene el certificado `infra/mosquitto/certs/ca.crt` vigente (ya actualizado para `192.168.137.1`).
2. En `firmware/src/config.h`, cambia únicamente la línea del interruptor de seguridad:
   ```cpp
   #define USAR_TLS 1
   ```
   *(Verifica que en `#else` esté `#define MQTT_BROKER "192.168.137.1"`, `#define MQTT_PUERTO 8883`, `#define MQTT_USER "oximetro01"` y que `MQTT_PASS` coincida con `MQTT_PASS_DISPOSITIVO` en `infra/.env`.)*
3. Compila y graba en la placa *(recuerda cerrar el Monitor Serie antes de subir; si aparece `No serial data received`, desconecta 1 s el OLED de GPIO8/9 o pulsa `BOOT` + `RESET`)*:
   ```powershell
   cd ..\firmware
   pio run -t upload
   ```

### 2.2 Activar fase DESPUÉS en Docker (Mosquitto `:8883` + Node-RED sobre TLS como `dashboard`)
```powershell
cd ..\infra
.\stack.ps1 -Accion despues
```

---

## Paso 3 — Comprobar que el sistema legítimo funciona cifrado extremo a extremo

Antes de lanzar los ataques en DESPUÉS, demuestra que la seguridad **no rompió la operación normal**:

1. **Monitor Serie del ESP32-C3** (`pio device monitor -d ..\firmware`):
   - `Seguridad: TLS + auth + ACL`
   - `NTP: OK` o `Hora local (HTTP 192.168.137.1:1880): OK  epoch=...` *(necesario para validar vigencia del certificado X.509)*
   - `MQTT: conectando a 192.168.137.1:8883 como c3-grupo05-... ... conectado`
   - Líneas `[NET]` continuas.
2. **Logs de Node-RED (autenticado con TLS + CA + usuario `dashboard`):**
   ```powershell
   docker logs ox-nodered --tail 15
   ```
   Verifica la línea:
   ```text
   Connected to broker: node-red-oximetro@mqtts://mosquitto:8883
   ```
3. **Logs de Mosquitto:**
   ```powershell
   docker logs ox-mosquitto --tail 20
   ```
   Verifica las conexiones cifradas (`negotiated TLSv1.2` / `TLSv1.3`) de **`u'dashboard'`** (Node-RED) y **`u'oximetro01'`** (ESP32-C3).
4. **Grafana (`http://localhost:3000`):** muestra que el BPM y la temperatura siguen actualizándose normalmente en vivo.

---

## Paso 4 — Fase DESPUÉS (repetir los mismos 3 ataques: 0/3 exitosos)

### 4.1 Evidencia de tráfico cifrado (opcional en Wireshark)
Cambia el filtro a:
```text
tcp.port == 8883
```
Muestra que ahora todo el tráfico es **`TLSv1.2 / TLSv1.3 Application Data`**: ni el tópico ni los signos vitales son legibles.

### 4.2 Ejecutar los mismos ataques contra el broker protegido
```powershell
.\stack.ps1 -Accion atacar-despues
```

### Qué señalar al docente (0/3 exitosos)
| Prueba | Mecanismo que la bloquea | Evidencia exacta en pantalla |
|---|---|---|
| **`[0]` Intento anónimo en `:1883`** | Cierre de puerto en claro (`mosquitto-segura.conf`) | Error inmediato de conexión (el puerto `1883` ya no escucha). |
| **`[1]` Escucha como `atacante` autenticado** | **ACL de lectura** (`infra/mosquitto/config/acl`) | El usuario se autentica por TLS, pero termina en **`Timed out`** con **0 mensajes** (*autenticar ≠ autorizar*). |
| **`[2]` Inyección falsa (`185,0 lpm`) como `atacante`** | **ACL de escritura** | Mosquitto devuelve explícitamente **`received PUBACK (Mid: 1, RC:135)`** (*Not authorized* en MQTT v5). **Grafana no muestra ningún pico de 185 lpm.** |
| **`[3]` Control del buzzer como `atacante`** | **ACL de escritura** | Mosquitto devuelve **`received PUBACK (Mid: 1, RC:135)`** y el **buzzer físico NO suena**. |

> **Frase clave para la sustentación:** *"El usuario `atacante` sí posee credenciales válidas y negocia TLS, demostrando que la autenticación por sí sola no basta: la lista de control de acceso (ACL) de mínimo privilegio es la que garantiza que únicamente `oximetro01` publique telemetría y únicamente `dashboard` controle el buzzer."*

---

## Paso 5 — Pruebas adicionales opcionales y retorno limpio a fase ANTES

### 5.1 Prueba de dispositivo clonado (opcional, 30 s)
Si cambias `MQTT_PASS` en `firmware/src/config.h` por una contraseña incorrecta y grabas el ESP32-C3, el Monitor Serie imprimirá:
```text
fallo MQTT, estado=5
```
(`estado=5 = MQTT_CONNECT_UNAUTHORIZED`), demostrando rechazo por autenticación de dispositivos no autorizados.

### 5.2 Mitigación del editor de Node-RED (opcional)
En `infra/nodered/data/settings.js` ya está preparado el bloque `adminAuth` con roles `admin` (`*`) y `lector` (`read`):
1. Genera el hash: `docker compose -f infra/docker-compose.yml exec nodered npx node-red admin hash-pw`
2. Pega el hash en `settings.js`, descomenta `adminAuth` y ejecuta `docker compose -f infra/docker-compose.yml restart nodered`.

### 5.3 Volver a fase ANTES (para dejar todo listo antes de iniciar el demo en vivo)
```powershell
cd infra
.\stack.ps1 -Accion antes
```
Y vuelve a poner `#define USAR_TLS 0` en `firmware/src/config.h` (regrabando el ESP32-C3) para empezar la exposición desde la fase vulnerable.

---

## Solución rápida si algo falla durante la prueba TLS

| Error observado | Causa más probable | Solución en 15 segundos |
|---|---|---|
| `fallo MQTT, estado=-2` con `USAR_TLS 1` | 1) El ESP32 no sincronizó reloj (`epoch < 1700000000`); 2) `certs.h` no coincide con `ca.crt`; 3) La IP del PC no está en el SAN; 4) Firewall bloqueando `8883` o `1880` | Verifica `Hora local (HTTP): OK` en Monitor Serie; verifica SAN con `openssl x509`; asegura regla de firewall `8883` y `1880`. |
| `fallo MQTT, estado=5` con `USAR_TLS 1` | Contraseña de `oximetro01` distinta entre `config.h` y `infra/.env` o falta regenerar `passwords.txt` | Iguala las contraseñas y ejecuta `.\stack.ps1 -Accion usuarios` + `docker compose restart mosquitto`. |
| Node-RED no se conecta en `despues` | Certificado sin `DNS:mosquitto` en el SAN o `passwords.txt` desactualizado | Ejecuta `.\stack.ps1 -Accion certificados -IPs "192.168.137.1"`, `.\stack.ps1 -Accion usuarios`, actualiza `certs.h` y corre `.\stack.ps1 -Accion despues`. |
