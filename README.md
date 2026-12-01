# Prototipo de Oxímetro de Pulso IoT (Grupo 05)

Monitorización no invasiva de **frecuencia cardíaca (BPM)**, morfología de la señal fotopletismográfica (**PPG**) y **temperatura periférica** con sensor óptico reflexivo discreto **CNY70**, procesamiento digital en el borde (**ESP32-C3 SuperMini**), detección estadística de anomalías (**z-score robusto + EWMA + SQI**) y arquitectura IoT local en **Docker** con seguridad **MQTT sobre TLS 1.2 + autenticación + ACL**.

**Internet de las Cosas · Universidad Santiago de Cali · Semestre 2026B**  
**Grupo 05:** Harold Montiel — Lucyana Rios

---

## 1. Alcance metrológico y limitaciones técnicas

El sensor óptico **CNY70** posee un único emisor infrarrojo (≈950 nm). La saturación de oxígeno clínica ($\text{SpO}_2$) exige dos longitudes de onda (roja ≈660 nm e infrarroja ≈940 nm) para calcular el cociente de razones $R = (AC_{\text{rojo}}/DC_{\text{rojo}}) / (AC_{\text{IR}}/DC_{\text{IR}})$.

- **Este prototipo NO mide $\text{SpO}_2$** y no publica valores simulados ni inventados de saturación.
- **Índice de perfusión (PI):** El montaje físico actual está acoplado en AC y **no dispone de canal DC opcional** (`PIN_DC = -1`), por lo que publica `pi: null` y `pi_valida: false` de forma explícita.
- **QoS en publicaciones del ESP32:** La librería `PubSubClient` soporta QoS 0 en `publish()` y QoS 1 en `subscribe()` y `Last Will` (`estado` retenido). La pérdida de conectividad se mitiga mediante un **buffer circular offline de 120 registros en RAM** + respaldo continuo en **microSD**.

### Variables reales adquiridas

| Magnitud | Símbolo | Método / Sensor |
|---|---|---|
| Frecuencia cardíaca | `bpm` | Mediana de 5 intervalos IBI (error ≤ 0,53 lpm validado sintéticamente) |
| Intervalo latido a latido | `ibi` | Detección de picos con envolvente adaptativa e interpolación parabólica |
| Variabilidad de corto plazo | `sdnn` | Desviación estándar de los últimos 5 IBI |
| Calidad de señal | `sqi` | Índice `0..100` (amplitud AC + consistencia del ritmo + penalización de saturación) |
| Temperatura periférica | `temp_c` | Sensor **DS18B20** en `GPIO1` (1-Wire asíncrono, resolución 11 bits) |

---

## 2. Arquitectura IoT y flujo de comunicación

```
  CNY70 (950 nm) ──► LM324 (acondicionamiento AC) ──► ESP32-C3 SuperMini (mononúcleo RISC-V)
                                                       ├── GPIO3  ADC1_CH3 @ 100 Hz (DSP + BPM + z-score/EWMA)
                                                       ├── GPIO1  1-Wire (4,7 kΩ pull-up) ──► DS18B20
                                                       ├── GPIO8/9 I2C (400 kHz) ───────────► OLED SSD1306
                                                       ├── GPIO4-7 SPI (4 MHz) ─────────────► microSD (CSV)
                                                       └── GPIO10 LEDC PWM ─────────────────► Buzzer local
                                                                      │
                                       MQTT 1883 (ANTES) / MQTT TLS 1.2 8883 + Auth + ACL (DESPUÉS)
                                                                      ▼
                         ┌────────────────────────────────────────────────────────────────────┐
                         │                STACK LOCAL EN DOCKER (infra/)                      │
                         │                                                                    │
                         │   Mosquitto ──(TLS+auth en DESPUÉS)──► Node-RED ──► InfluxDB 2.7   │
                         │   1883/8883     valida rangos y ts       :1880        :8086        │
                         │   ACL grupo05   controla buzzer             │            │         │
                         │                                             ▼            ▼         │
                         │                                       Dashboard     Grafana 11.3   │
                         │                                       PPG 25 Hz    11 paneles +    │
                         │                                       (/dashboard) 2 alertas +     │
                         │                                                    anotaciones     │
                         └────────────────────────────────────────────────────────────────────┘
```

### Estructura del repositorio

```
firmware/
  platformio.ini                       entorno ESP32-C3 SuperMini (USB CDC nativo)
  src/config.h.ejemplo                 plantilla editable (pines, umbrales, grupo05, TLS)
  src/certs.h.ejemplo                  plantilla del certificado CA para setCACert()
  src/main.cpp                         DSP 100 Hz, anomalías R1-R4, OLED, SD, DS18B20, MQTT thread-safe
infra/
  docker-compose.yml                   Mosquitto + InfluxDB 2.7 + Node-RED 4 + Grafana 11.3
  .env.ejemplo                         plantilla de variables y contraseñas (no subir .env)
  stack.ps1                            automatización nativa para Windows PowerShell
  levantar.sh                          automatización para Linux/macOS/WSL (--modo antes|despues)
  verificar.sh                         verificación automática de los 4 servicios y tópico grupo05
  atacante.sh                          guion de los 3 ataques STRIDE (antes y después)
  mosquitto/config/mosquitto.conf          fase ANTES (1883 en claro, anónimo)
  mosquitto/config/mosquitto-segura.conf   fase DESPUÉS (8883 TLS 1.2 + auth + ACL)
  mosquitto/config/acl                     mínimo privilegio para grupo05
  nodered/Dockerfile                   imagen reproducible con InfluxDB + Dashboard 2.0
  nodered/data/flows.json              puente MQTT->InfluxDB, validación, onda 25 Hz, buzzer, catch
  nodered/data/settings.js             configuración Node-RED y mitigación adminAuth
  grafana/provisioning/datasources/    datasource Flux InfluxDB-Oximetro
  grafana/provisioning/dashboards/     carga automática de oximetro.json
  grafana/provisioning/alerting/       2 reglas de alerta (anomalía clínica y desconexión)
  grafana/dashboards/oximetro.json     11 paneles + anotaciones de anomalías
  grafana/consultas-flux.md            modelo de datos documentado y consultas Flux
analisis/
  verificar_dsp.py                     validación del DSP contra PPG sintética (45-180 lpm)
  evaluar_anomalias.py                 evaluación VP/FN/FA/Precision/Recall/F1 (sintético, InfluxDB o SD)
  eventos_ejemplo.csv                  plantilla de verdad de referencia para la prueba real de 20 min
docs/
  analisis-superficie-ataque.md        análisis formal STRIDE / OWASP IoT Top 10 (punto 7.4)
```

---

## 3. Hardware y mapa de pines (ESP32-C3 SuperMini)

| Pin | Función | Nota de montaje |
|---|---|---|
| `GPIO3` | Señal PPG (`ADC1_CH3`) | Salida acondicionada del LM324 (alimentar LM324 a 3,3 V para proteger el ADC) |
| `GPIO1` | Temperatura (`1-Wire`) | DS18B20 conectado con resistencia pull-up de **4,7 kΩ a 3V3** |
| `GPIO8 / GPIO9` | OLED SSD1306 (`SDA` / `SCL`) | Pines de *strapping*: no pulsar `BOOT` durante operación |
| `GPIO4–GPIO7` | microSD (`SCK=4, MISO=5, MOSI=6, CS=7`) | Módulo con regulador alimentado a 5 V y FAT32 |
| `GPIO10` | Buzzer (LEDC PWM) | Alertas acústicas diferenciadas por regla y clic de latido |
| `GPIO0` | Libre (`ADC1_CH0`) | Reservado para canal DC futuro (`PIN_DC = -1` actualmente) |
| `GPIO2` | No usar | Pin de *strapping* |

**Justificación del ESP32-C3 SuperMini:** arquitectura RISC-V de 32 bits a 160 MHz con Wi-Fi 2.4 GHz integrado, aceleración criptográfica para TLS 1.2 (`mbedTLS`), ADC de 12 bits calibrado en eFuse, soporte FreeRTOS para garantizar muestreo determinista a 100 Hz mientras atiende red y periféricos, bajo costo y formato compacto.

---

## 4. Tópicos MQTT y formato de mensajes

Base oficial: `usc/iot/proyecto/grupo05/esp32/oximetro01/`

| Tópico | Dirección | QoS / Retain | Payload JSON de ejemplo |
|---|---|---|---|
| `.../telemetria` | ESP32 → Broker → Node-RED | QoS 0 / `false` | `{"ts":1764500000,"seq":42,"bpm":74.2,"ibi":809,"sdnn":18.4,"pi":null,"temp_c":32.5,"pi_valida":false,"ac_mv":24.6,"dc_mv":1180,"sqi":92,"dedo":true,"saturado":false,"latidos":120,"anomalia":false,"regla":"ninguna","z":0.35,"ewma":73.9,"rssi":-54,"heap":165000,"up_s":120,"pend":0,"sd":true,"sd_n":110,"grupo":"grupo05","dev":"oximetro01"}` |
| `.../ppg` | ESP32 → Broker → Node-RED | QoS 0 / `false` | `{"ts":1764500000,"fs":25,"v":[12,35,88,120,...]}` *(25 muestras/s en décimas de mV)* |
| `.../alerta` | ESP32 → Broker → Node-RED | QoS 0 / `false` | `{"ts":1764500010,"regla":"R2+R3","bpm":118.4,"z":4.12,"sqi":88}` |
| `.../estado` | ESP32 (LWT) → Broker | QoS 1 / `true` | `"online"` al conectar / `"offline"` por Last Will ante desconexión |
| `.../buzzer/control` | Node-RED → Broker → ESP32 | QoS 1 / `false` | `{"modo":"prueba"}`, `{"modo":"silencio"}`, `{"modo":"auto"}` |
| `.../buzzer/estado` | ESP32 → Broker | QoS 0 / `true` | `{"silenciado":false,"beep_latido":true}` |

---

## 5. Instalación y ejecución desde cero

### Requisitos previos
- **Docker Desktop** (incluye Docker Compose v2)
- **Python 3.9+** (para scripts de análisis DSP y evaluación de anomalías)
- **OpenSSL** (para generar la PKI local en el demo de seguridad)
- **VS Code + PlatformIO** (para compilar y grabar el firmware en el ESP32-C3)

### Paso 1 — Configurar y levantar el stack Docker

**En Windows (PowerShell):**
```powershell
cd infra
Copy-Item .env.ejemplo .env    # edita contraseñas y genera INFLUX_TOKEN
.\stack.ps1 -Accion levantar
.\stack.ps1 -Accion verificar
```

**En Linux / macOS / WSL (Bash):**
```bash
cd infra
cp .env.ejemplo .env           # edita contraseñas y genera INFLUX_TOKEN
./levantar.sh
./verificar.sh
```

| Servicio | URL | Propósito |
|---|---|---|
| Grafana | `http://localhost:3000` | 11 paneles + anotaciones + 2 reglas de alerta |
| Node-RED | `http://localhost:1880` | Flujo MQTT → InfluxDB y dashboard PPG en `/dashboard` |
| InfluxDB | `http://localhost:8086` | Series temporales (`org: usc-iot`, `bucket: sensores`) |
| Mosquitto | `<IP-del-PC>:1883` / `:8883` | Broker MQTT (abierto en ANTES, TLS+auth+ACL en DESPUÉS) |

> Las credenciales de InfluxDB y Mosquitto en Node-RED se inyectan automáticamente desde variables de entorno (`${INFLUX_TOKEN}`, `${MQTT_USER}`, `${MQTT_PASS}`), eliminando configuraciones manuales no documentadas.

### Paso 2 — Compilar y grabar el firmware (ESP32-C3)

```powershell
cd firmware
Copy-Item src\config.h.ejemplo src\config.h   # configura WIFI_SSID, WIFI_PASS y MQTT_BROKER
Copy-Item src\certs.h.ejemplo  src\certs.h
pio run -t upload
pio device monitor
```

---

## 6. Procedimiento de validación y demostración

### 6.1 Validación DSP y detección de anomalías

```powershell
# 1. Validar cadena DSP (error esperado < 1 lpm en 45-180 lpm)
python analisis\verificar_dsp.py

# 2. Autoprueba sintética del detector (compara R1 vs R2 vs R3 vs Firmware completo)
python analisis\evaluar_anomalias.py --sintetico

# 3. Evaluación sobre prueba real de 20 min (desde InfluxDB local o CSV de microSD)
python analisis\evaluar_anomalias.py --influx --token "<TOKEN>" --horas 1 --eventos analisis\eventos.csv --grafica resultado.png
python analisis\evaluar_anomalias.py --csv ox_20261130.csv --eventos analisis\eventos.csv --grafica resultado.png
```

### 6.2 Demostración de seguridad (Antes vs. Después)

Ver análisis completo en [docs/analisis-superficie-ataque.md](docs/analisis-superficie-ataque.md).

```powershell
cd infra
# Fase ANTES (puerto 1883 abierto): 3/3 ataques exitosos
.\stack.ps1 -Accion antes
.\stack.ps1 -Accion atacar-antes

# Preparar PKI (incluye DNS:mosquitto + IP del PC) y usuarios PBKDF2-SHA512
.\stack.ps1 -Accion certificados -IPs "192.168.101.7","10.216.64.145"
.\stack.ps1 -Accion usuarios
# Copiar infra\mosquitto\certs\ca.crt en firmware\src\certs.h, poner USAR_TLS 1 y regrabar ESP32

# Fase DESPUÉS (puerto 8883 TLS 1.2 + auth + ACL en Mosquitto y Node-RED): 0/3 ataques exitosos
.\stack.ps1 -Accion despues
.\stack.ps1 -Accion atacar-despues
```

---

## 7. Documentación complementaria

- **Guía paso a paso de comprobación, TLS/ataques e informe de anomalías:** [docs/guia-validacion-y-demostracion.md](docs/guia-validacion-y-demostracion.md)
- **Análisis de superficie de ataque (Punto 7.4):** [docs/analisis-superficie-ataque.md](docs/analisis-superficie-ataque.md)
- **Modelo de datos y consultas Flux (Puntos 7.1 y 7.2):** [infra/grafana/consultas-flux.md](infra/grafana/consultas-flux.md)
- **Reglas de alerta Grafana:** [infra/grafana/provisioning/alerting/alertas.yml](infra/grafana/provisioning/alerting/alertas.yml)
- **Seguridad del repositorio:** Nunca subir `infra/.env`, `firmware/src/config.h`, `firmware/src/certs.h`, `infra/mosquitto/certs/`, `passwords.txt` ni `flows_cred.json` (todos excluidos en `.gitignore`).
