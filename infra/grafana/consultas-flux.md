# Modelo de datos y consultas de Grafana (InfluxDB 2.7 / Flux)

> **El dashboard y las alertas ya vienen aprovisionados por código.**
> `infra/grafana/dashboards/oximetro.json` y `infra/grafana/provisioning/alerting/alertas.yml`
> se cargan automáticamente al iniciar Docker Compose. Este documento explica
> el modelo de datos, la justificación tecnológica y las consultas Flux usadas en los paneles.

> Cubre los criterios **Base de datos (10 %)** y **Visualización (10 %)** de `especificaciones_proyecto_iot.pdf`.

---

## 1. Modelo de datos y justificación de InfluxDB

InfluxDB 2.7 es una base de datos de **series temporales** optimizada para ingestión continua de sensores y consultas por ventanas de tiempo (`range`, `aggregateWindow`). A diferencia de una base relacional, almacena cada serie indexada por tiempo y etiquetas (*tags*), evitando escaneos completos en paneles con refresco cada 5 s y soportando políticas de retención automáticas.

- **Organización:** `usc-iot`
- **Bucket:** `sensores`
- **Measurement:** `oximetro`
- **Retención:** `30d` (configurada en `docker-compose.yml`)
- **Marca de tiempo:** `ts` generada por el ESP32-C3 (sincronizado por NTP) para preservar la cronología exacta incluso cuando se vacía el buffer offline.

### Fields (magnitudes numéricas medidas, tipo `float`)

| Field | Unidad | Origen | Nota |
|---|---|---|---|
| `bpm` | lpm | Mediana de 5 IBI | Ausente cuando no hay dedo o `SQI < 40` |
| `ibi` | ms | Intervalo pico a pico interpolado | Base de la variabilidad |
| `sdnn` | ms | Desviación estándar de 5 IBI | Variabilidad de corto plazo |
| `temp_c` | °C | Sensor DS18B20 en `GPIO1` (1-Wire) | Acotada a `10..45 °C` en Node-RED |
| `ac_mv` | mV | Amplitud pico a pico de la AC PPG | Diagnóstico del acondicionamiento analógico |
| `dc_mv` | mV | Nivel de continua estimado | Diagnóstico de polarización/saturación |
| `sqi` | % | Índice de calidad de señal (`0..100`) | `< 40` dispara regla `R4_senal` |
| `z` | adim. | Z-score robusto (`mediana/MAD`) | Magnitud de desviación estadística (R2) |
| `ewma` | lpm | Media móvil ponderada exponencial | Carta de control de derivas lentas (R3) |
| `anomalia` | 0 / 1 | Estado del detector con histéresis 3/3 | Permite contar segundos en alarma, anotaciones y reglas de alerta |
| `dedo` | 0 / 1 | Presencia de dedo detectada | Distingue ausencia de dedo de bradicardia extrema |
| `rssi` | dBm | Calidad del enlace Wi-Fi del ESP32-C3 | Salud y conectividad del dispositivo |
| `pi` | % | `100 · AC / DC` (opcional) | No escrito en montaje actual (`PIN_DC = -1`, `pi_valida = false`) |

### Tags (metadatos categóricos indexados, baja cardinalidad)

| Tag | Valores | Propósito |
|---|---|---|
| `grupo` | `grupo05` | Identificación del grupo en el bucket |
| `dispositivo` | `oximetro01` | Identificación del prototipo |
| `regla` | `ninguna`, `R1_clinico`, `R2_zscore`, `R3_ewma`, `R2+R3`, `R4_senal` (y combinaciones `+R1`) | Agrupar alarmas por motivo en el panel de barras |
| `origen` | `vivo`, `buffer` | Distinguir telemetría en tiempo real de datos recuperados tras corte Wi-Fi/MQTT |

> **Nota crítica de diseño Flux (`group()`):** Debido a que `regla` y `origen` son tags que cambian durante la sesión, InfluxDB devuelve una tabla separada por cada combinación `(regla, origen)`. Por ello, **todas las consultas de valor actual (`last()`) y series continuas (`aggregateWindow()`) aplican `|> group(columns: ["_field"])`** antes de agregar u ordenar por `_time`, evitando paneles duplicados o líneas fragmentadas.

---

## 2. Resumen de los 11 paneles aprovisionados en Grafana

Datasource aprovisionado: **`InfluxDB-Oximetro`** (UID: `influx-oximetro`, Query Language: **Flux**).

| ID | Panel | Tipo | Qué demuestra |
|---|---|---|---|
| **1** | Frecuencia cardiaca | Stat (`lpm`) | Valor actual con umbrales de color; vacío sin dedo |
| **2** | Calidad de senal (SQI) | Gauge (`%`) | Calidad instantánea (`<40` rojo, `40–70` naranja, `>=70` verde) |
| **3** | Estado del detector | Stat (rango `NORMAL` / `ANOMALIA`) | Mapeo por rango (`<0.5` → `NORMAL`, `>=0.5` → `ANOMALIA`) |
| **10** | Temperatura periférica | Stat (`°C`) | Lectura DS18B20 (`<28 °C` vasoconstricción / baja perfusión) |
| **4** | Enlace | Stat (`dBm`) | RSSI Wi-Fi; `No data` evidencia pérdida de conectividad |
| **5** | Frecuencia cardiaca en tiempo real | Time series (`lpm`) | Evolución continua con umbrales R1 y anotaciones rojas de anomalía |
| **6** | Histórico: mínimo, promedio y máximo | Time series (`lpm`) | Consulta histórica agregada en 3 curvas (`maximo`, `promedio`, `minimo`) |
| **7** | Alarmas por regla | Bar chart (`s`) | Segundos acumulados en alarma agrupados por tag `regla` |
| **8** | Amplitud AC frente a calidad de señal | Time series (`mV` / `%`) | Correlación entre caída de amplitud AC y caída del SQI |
| **9** | Dato en vivo frente a dato recuperado del buffer | Time series (`lpm`) | Evidencia visual de tolerancia a fallos (`origen = vivo` vs `buffer`) |
| **11** | Temperatura periférica frente a amplitud de la señal | Time series (`mV` / `°C`) | Relación fisiológica entre temperatura del dedo y señal PPG |

---

## 3. Reglas de alerta aprovisionadas (`infra/grafana/provisioning/alerting/alertas.yml`)

1. **`Anomalia cardiaca o de senal detectada`** (`ox-alerta-anomalia`): evalúa cada `10s` el máximo de `anomalia` en los últimos `2m`; dispara alerta crítica inmediatamente (`for: 0s`) si `> 0.5`.
2. **`Dispositivo sin reportar (fallo tecnico)`** (`ox-alerta-desconexion`): evalúa cada `10s` el conteo de `rssi` en los últimos `90s`; `noDataState: Alerting` (`for: 30s`) para distinguir una desconexión técnica de un evento clínico.

---

## 4. Consultas Flux de verificación para la sustentación

Listas para ejecutar en el Data Explorer de InfluxDB (`http://localhost:8086`):

```flux
// 1. Conteo de puntos de BPM almacenados en la última hora (grupo05)
from(bucket: "sensores")
  |> range(start: -1h)
  |> filter(fn: (r) => r._measurement == "oximetro" and r._field == "bpm")
  |> filter(fn: (r) => r.grupo == "grupo05" and r.dispositivo == "oximetro01")
  |> group(columns: ["_field"])
  |> count()
```

```flux
// 2. Estadística descriptiva de BPM (n, mínimo, máximo y promedio)
from(bucket: "sensores")
  |> range(start: -1h)
  |> filter(fn: (r) => r._measurement == "oximetro" and r._field == "bpm")
  |> filter(fn: (r) => r.grupo == "grupo05" and r.dispositivo == "oximetro01")
  |> group(columns: ["_field"])
  |> reduce(
      identity: {n: 0.0, suma: 0.0, min: 300.0, max: 0.0},
      fn: (r, accumulator) => ({
        n:    accumulator.n + 1.0,
        suma: accumulator.suma + r._value,
        min:  if r._value < accumulator.min then r._value else accumulator.min,
        max:  if r._value > accumulator.max then r._value else accumulator.max
      }))
  |> map(fn: (r) => ({r with promedio: r.suma / r.n}))
```

```flux
// 3. Datos recuperados desde el buffer offline del ESP32 tras un corte de red
from(bucket: "sensores")
  |> range(start: -6h)
  |> filter(fn: (r) => r._measurement == "oximetro" and r.grupo == "grupo05" and r.origen == "buffer")
  |> keep(columns: ["_time", "_field", "_value", "regla"])
```

```flux
// 4. Duración total en alarma por regla (en segundos, telemetría a 1 Hz)
from(bucket: "sensores")
  |> range(start: -6h)
  |> filter(fn: (r) => r._measurement == "oximetro" and r._field == "anomalia")
  |> filter(fn: (r) => r.grupo == "grupo05" and r.dispositivo == "oximetro01")
  |> filter(fn: (r) => r._value > 0.5)
  |> group(columns: ["regla"])
  |> count()
  |> group()
  |> rename(columns: {_value: "segundos_en_alarma"})
```
