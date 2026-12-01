# Análisis de la Superficie de Ataque y Demostración de Seguridad

**Proyecto:** Prototipo de Oxímetro de Pulso IoT — Grupo 05 (`grupo05` / `oximetro01`)  
**Curso:** Internet de las Cosas · Universidad Santiago de Cali · 2026B  
**Autores:** Harold Montiel — Lucyana Rios  
**Metodologías de referencia:** STRIDE (Microsoft) y OWASP IoT Top 10

> Este documento cubre el requisito obligatorio **7.4 Seguridad (20 % de la evaluación)** de `especificaciones_proyecto_iot.pdf`.

---

## 1. Activos que se deben proteger

| ID | Activo | Propiedad crítica (CIA) | Impacto si se compromete |
|---|---|---|---|
| **A1** | Signos vitales en tránsito y en reposo (`bpm`, `ibi`, `sdnn`, `temp_c`, onda PPG, alertas) | **Confidencialidad e Integridad** | Exposición de datos sensibles de salud o inyección de lecturas falsas (ej. taquicardia ficticia de 185 lpm o supresión de emergencia real). |
| **A2** | Control remoto del actuador local (buzzer en `buzzer/control`) | **Integridad y Disponibilidad** | Un atacante puede silenciar la alarma acústica del dispositivo médico (fallo silencioso crítico) o disparar falsas alarmas. |
| **A3** | Credenciales y secretos (clave Wi-Fi, claves MQTT, token de InfluxDB, clave privada `server.key`/`ca.key`, credenciales Grafana) | **Confidencialidad** | Suplantación de dispositivos, acceso no autorizado a la base histórica o borrado/alteración de flujos y paneles. |
| **A4** | Serie temporal histórica en InfluxDB (`bucket: sensores`) y respaldo en microSD | **Integridad y Disponibilidad** | Corrupción del historial clínico, pérdida de trazabilidad y alteración de métricas de evaluación. |
| **A5** | Disponibilidad del broker MQTT y servicios del stack Docker | **Disponibilidad** | Interrupción del monitoreo en tiempo real en Node-RED y Grafana. |

---

## 2. Puntos de entrada de la superficie de ataque

Se analizan los cuatro planos exigidos por las especificaciones:

### 2.1 Dispositivos (Edge / Hardware físico)
- **ESP32-C3 SuperMini:** puerto USB nativo (flasheo/lectura de memoria flash sin cifrado de flash activado), consola serie (115200 bps), tarjeta microSD extraíble con CSV en texto claro.
- **Periféricos y pines:** bus I²C OLED en `GPIO8/GPIO9` (pines de *strapping*; pulsar BOOT durante operación cortocircuita SCL), sensor analógico CNY70 + LM324 (`GPIO3`), sensor 1-Wire DS18B20 (`GPIO1`).

### 2.2 Comunicaciones (Red y protocolos)
- **Enlace Wi-Fi 2.4 GHz (WPA2-Personal):** tráfico entre ESP32-C3 y el host local.
- **Broker MQTT (puerto `1883` en fase ANTES; `8883/TLS` en fase DESPUÉS):** publicación de telemetría/onda/alertas/LWT y suscripción a comandos `buzzer/control`.
- **Red interna Docker (`oximetro_default`):** comunicación entre Mosquitto, Node-RED, InfluxDB y Grafana.
- **NTP (UDP 123):** sincronización de reloj necesaria para validación de certificados X.509 y timestamps.

### 2.3 Servicios (Contenedores Docker)
- **Mosquitto (`:1883` / `:8883`):** broker MQTT expuesto a la red LAN para recibir al ESP32-C3.
- **InfluxDB 2.7 (`:8086`):** API HTTP de escritura/consulta protegida por token.
- **Node-RED (`:1880`):** motor de flujos y puente MQTT → InfluxDB.
- **Grafana (`:3000`):** servidor web de dashboards y motor de alertas.

### 2.4 Aplicaciones (Interfaces y lógica)
- **Editor de Node-RED (`http://<host>:1880`) y Dashboard (`:1880/dashboard`):** si `adminAuth` no está activo, cualquier host en la red puede inspeccionar/editar flujos.
- **Interfaz Grafana (`http://<host>:3000`):** autenticada por usuario/contraseña (`GF_USERS_ALLOW_SIGN_UP=false`).
- **Parser de comandos del firmware (`alRecibirMensaje`) y validador de Node-RED (`ox0021`):** reciben payloads JSON desde MQTT.

---

## 3. Matriz de amenazas (STRIDE + OWASP IoT Top 10)

| ID | Punto de entrada | Amenaza (STRIDE) | OWASP IoT Top 10 | Escenario de ataque concreto | Riesgo inicial |
|---|---|---|---|---|---|
| **T1** | Comunicaciones / Mosquitto `:1883` | **Information Disclosure** | I7 — Transferencia insegura de datos | Escucha pasiva (`mosquitto_sub` o Wireshark `tcp.port==1883`) capturando JSON de signos vitales en texto claro. | **Crítico** |
| **T2** | Comunicaciones / Mosquitto `:1883` | **Spoofing / Tampering** | I1 / I6 — Falta de autenticación y autorización | Publicación falsa en `usc/iot/proyecto/grupo05/esp32/oximetro01/telemetria` inyectando 185 lpm falsos en InfluxDB y Grafana. | **Crítico** |
| **T3** | Dispositivo / `buzzer/control` | **Tampering / Elevation of Privilege** | I1 / I6 — Control no autorizado | Publicación en `.../buzzer/control` (`{"modo":"silencio"}`) desactivando la alarma acústica del dispositivo. | **Crítico** |
| **T4** | Comunicaciones / TLS sin CA | **Spoofing (MITM)** | I7 — Validación TLS ausente (`setInsecure`) | Atacante en la misma red intercepta tráfico TLS presentando un certificado autofirmado falso. | **Alto** |
| **T5** | Servicios / Mosquitto | **Denial of Service** | I2 — Servicios de red sin límites | Inundación de mensajes o payloads gigantes contra el broker. | **Medio** |
| **T6** | Aplicaciones / Node-RED `:1880` | **Elevation of Privilege / Disclosure** | I1 / I5 — Consola administrativa sin clave | Acceso sin autenticación al editor de Node-RED para modificar flujos o desviar datos. | **Alto** |
| **T7** | Repositorio Git | **Information Disclosure** | I1 — Credenciales hardcodeadas o filtradas | Subir `.env`, `config.h`, `passwords.txt`, `flows_cred.json` o `*.key` al repositorio público. | **Alto** |
| **T8** | Dispositivo / Firmware | **Tampering (payload malicioso)** | I6 — Falta de validación de entrada | Envío de JSON malformado, longitudes excesivas o valores fuera de rango fisiológico. | **Medio** |

---

## 4. Mitigaciones implementadas y propuestas

| Amenaza | Mitigación | Estado | Evidencia técnica |
|---|---|---|---|
| **T1** (Fuga en claro) | **TLS 1.2 obligatorio en puerto `8883`** (`mosquitto-segura.conf`), cerrando el puerto `1883`. Tanto el ESP32-C3 (`WiFiClientSecure`) como Node-RED (`tls-config` con `/certs/ca.crt`) cifran extremo a extremo. | **Implementada y demostrable** | `infra/mosquitto/config/mosquitto-segura.conf`, `infra/nodered/data/flows.json` (`ox0011`), `firmware/src/main.cpp` |
| **T4** (MITM) | **Validación estricta de CA y SAN:** El ESP32 usa `setCACert(CA_CERT)` (nunca `setInsecure()`) y Node-RED usa `verifyservercert: true`. El certificado incluye `SAN = DNS:mosquitto, DNS:localhost, IP:127.0.0.1, IP:<IP-host>`. | **Implementada y demostrable** | `firmware/src/main.cpp`, `firmware/src/certs.h`, `infra/levantar.sh`, `infra/stack.ps1` |
| **T2** (Suplantación) | **Autenticación por usuario/contraseña** (`allow_anonymous false`, hashes `sha512-pbkdf2` en `passwords.txt`) con credenciales diferenciadas (`oximetro01`, `dashboard`, `atacante`). | **Implementada y demostrable** | `infra/mosquitto/config/mosquitto-segura.conf`, `passwords.txt` |
| **T2, T3** (Manipulación y elevación de privilegios) | **Listas de Control de Acceso (ACL) de mínimo privilegio:** `oximetro01` solo escribe sus tópicos de datos y lee `buzzer/control`; `dashboard` (Node-RED) solo lee `grupo05/#` y escribe `buzzer/control`; `atacante` (autenticado) tiene **cero permisos**. | **Implementada y demostrable** | `infra/mosquitto/config/acl` |
| **T5** (DoS en broker) | Límites en Mosquitto: `max_inflight_messages 20`, `max_queued_messages 1000`, `message_size_limit 8192`. | **Implementada** | `infra/mosquitto/config/mosquitto*.conf` |
| **T6** (Editor Node-RED abierto) | Bloque `adminAuth` con roles `admin` (`*`) y `lector` (`read`) documentado y listo para activar en `infra/nodered/data/settings.js`. | **Documentada / lista para activar** | `infra/nodered/data/settings.js` |
| **T7** (Fuga en repositorio) | `.gitignore` excluye `infra/.env`, `firmware/src/config.h`, `firmware/src/certs.h`, `infra/mosquitto/certs/`, `passwords.txt`, `flows_cred.json` y respaldos. Las credenciales de Grafana y Node-RED se inyectan mediante variables de entorno. | **Implementada** | `.gitignore`, `infra/docker-compose.yml`, `infra/nodered/data/flows_cred.json` |
| **T8** (Payloads maliciosos) | Validación estricta de longitud, esquema JSON y comandos permitidos en `alRecibirMensaje()` (ESP32) y validación de tipos, timestamp NTP y rangos fisiológicos en `ox0021` (Node-RED). | **Implementada** | `firmware/src/main.cpp`, `infra/nodered/data/flows.json` |
| **Trabajo futuro (hardware/producción)** | TLS mutuo (mTLS, `require_certificate true`), cifrado de flash/NVS en ESP32-C3, HTTPS en Grafana/InfluxDB/Node-RED detrás de reverse proxy y rotación automática de certificados. | **Propuesta (alcance futuro)** | Documentado en `mosquitto-segura.conf` y este análisis |

---

## 5. Protocolo de demostración en vivo (Antes vs. Después)

La demostración ejecuta los **mismos 3 ataques** (T1 fuga, T2 suplantación 185 lpm, T3 control de buzzer) contra el sistema antes y después de aplicar TLS + autenticación + ACL:

| Fase | Comando Windows (PowerShell) | Comando Linux/macOS (Bash) | Resultado esperado |
|---|---|---|---|
| **1. Fase ANTES** (vulnerable) | `.\infra\stack.ps1 -Accion antes`<br>`.\infra\stack.ps1 -Accion atacar-antes` | `./infra/levantar.sh --modo antes`<br>`./infra/atacante.sh antes` | **3/3 ataques exitosos:** se leen signos vitales en claro, se inyectan 185 lpm en Grafana y se controla el buzzer. |
| **2. Aplicar mitigación** | `.\infra\stack.ps1 -Accion certificados -IPs <IP>`<br>`.\infra\stack.ps1 -Accion usuarios`<br>`.\infra\stack.ps1 -Accion despues` *(y `USAR_TLS 1` + `certs.h` en ESP32)* | `./infra/levantar.sh --certificados <IP>`<br>`./infra/levantar.sh --usuarios`<br>`./infra/levantar.sh --modo despues` | Puerto `1883` cerrado; Mosquitto y Node-RED operan sobre `8883` TLS 1.2 + auth + ACL. |
| **3. Fase DESPUÉS** (protegida) | `.\infra\stack.ps1 -Accion atacar-despues` | `./infra/atacante.sh despues <IP>` | **0/3 ataques exitosos:** puerto `1883` rechazado; usuario autenticado `atacante` bloqueado por ACL (`ACL denying access` en logs), mientras `oximetro01` y `dashboard` (Node-RED) siguen operando normalmente. |
