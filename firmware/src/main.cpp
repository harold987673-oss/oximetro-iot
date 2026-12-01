// ============================================================================
//  PROTOTIPO DE OXIMETRO DE PULSO  --  Firmware ESP32-C3 SuperMini
//  Internet de las Cosas  --  Universidad Santiago de Cali  --  2026B
//  Harold Montiel / Lucyana Rios
//
//  Cadena completa:
//    CNY70 -> LM324 -> GPIO3 (ADC1_CH3) -> DSP -> BPM -> anomalia
//           -> buzzer GPIO10 + MQTT -> Node-RED -> InfluxDB -> Grafana
//
//  ALCANCE METROLOGICO (leelo antes de sustentar):
//  El CNY70 es un sensor reflexivo de UNA sola longitud de onda (~950 nm, IR).
//  La SpO2 se obtiene del cociente de cocientes entre DOS longitudes de onda
//  (roja ~660 nm e infrarroja ~940 nm):
//        R = (AC_rojo/DC_rojo) / (AC_IR/DC_IR)
//  Con un solo emisor ese cociente no existe, asi que ESTE PROTOTIPO NO MIDE
//  SpO2. Lo que si mide, y mide bien, es la onda fotopletismografica y de ella:
//    - frecuencia cardiaca (BPM) por intervalos latido a latido
//    - indice de perfusion (AC/DC x 100), si hay canal de DC
//    - variabilidad del intervalo (SDNN)
//    - un indice de calidad de senal (SQI)
//  Ver seccion 2 de la guia para la justificacion y para la ruta de 2 canales.
// ============================================================================

#include <Arduino.h>
#include <WiFi.h>
#include <PubSubClient.h>
#include <ArduinoJson.h>
#include <time.h>
#include <sys/time.h>
#include <math.h>

#include "config.h"

#if USAR_SD
#include <SPI.h>
#include <SD.h>
#endif

#if USAR_TEMP
#include <OneWire.h>
#include <DallasTemperature.h>
#endif

#if USAR_OLED
#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#endif

#if USAR_TLS
#include <WiFiClientSecure.h>
#include "certs.h"
#endif

// ============================================================================
//  SECCION 1 -- TOPICS MQTT
//  Jerarquia de lo general a lo particular, igual que en el Laboratorio 3.
// ============================================================================
static const String TOPIC_BASE =
    "usc/iot/proyecto/" GRUPO "/esp32/" DISPOSITIVO "/";

static const String TOPIC_TELEMETRIA = TOPIC_BASE + "telemetria";
static const String TOPIC_ONDA = TOPIC_BASE + "ppg";
static const String TOPIC_ALERTA = TOPIC_BASE + "alerta";
static const String TOPIC_ESTADO = TOPIC_BASE + "estado";
static const String TOPIC_CMD = TOPIC_BASE + "buzzer/control";
static const String TOPIC_CMD_ACK = TOPIC_BASE + "buzzer/estado";

// ============================================================================
//  SECCION 2 -- FILTROS DIGITALES
// ============================================================================

// Biquad en forma directa II transpuesta. Buen comportamiento numerico en float
// y solo dos variables de estado por etapa.
struct Biquad
{
  float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0;
  float z1 = 0, z2 = 0;

  // Pasa-bajas de 2do orden, formulas de Robert Bristow-Johnson.
  void disenarPasaBajas(float fc, float fs, float q)
  {
    const float w0 = 2.0f * (float)M_PI * fc / fs;
    const float cosw = cosf(w0);
    const float alpha = sinf(w0) / (2.0f * q);
    const float a0 = 1.0f + alpha;
    b0 = ((1.0f - cosw) * 0.5f) / a0;
    b1 = (1.0f - cosw) / a0;
    b2 = b0;
    a1 = (-2.0f * cosw) / a0;
    a2 = (1.0f - alpha) / a0;
    z1 = z2 = 0;
  }

  inline float procesar(float x)
  {
    const float y = b0 * x + z1;
    z1 = b1 * x - a1 * y + z2;
    z2 = b2 * x - a2 * y;
    return y;
  }
};

// Butterworth de 4to orden = dos biquads en cascada con estos factores Q.
// Q1 = 1/(2 cos(pi/8)), Q2 = 1/(2 cos(3pi/8)).
// A 100 Hz de muestreo y fc=4 Hz, atenua la red de 60 Hz unos 94 dB.
static Biquad lp1, lp2;

// Seguidor de linea base: un polo a 0.20 Hz. Su salida es la componente DC
// (lo que absorben tejido, hueso y sangre venosa); restarla deja la AC pulsatil,
// que es apenas 0.5 % a 2 % de la senal optica total.
static float alfaDC = 0.0f;
static float dcEstimado = 0.0f;
static bool dcInicializado = false;

// ============================================================================
//  SECCION 3 -- ESTADO COMPARTIDO ENTRE LA TAREA DE MUESTREO Y loop()
// ============================================================================
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;

struct Medida
{
  float bpm = NAN;
  float ibiMs = NAN;
  float sdnnMs = NAN;
  float acMv = 0; // amplitud pico a pico de la AC filtrada
  float dcMv = 0;
  float pi = NAN; // indice de perfusion
  bool piValida = false;
  int sqi = 0;
  bool dedo = false;
  bool saturado = false;
  float tempC = NAN; // temperatura periferica del dedo
  uint32_t latidos = 0;
};
static Medida med; // protegida por mux

// Onda diezmada lista para publicar
static const int MUESTRAS_ONDA = FS_ONDA_HZ;
static int16_t ondaBuf[MUESTRAS_ONDA];
static volatile int ondaIdx = 0;
static volatile bool ondaLista = false;
static int16_t ondaCopia[MUESTRAS_ONDA];

// Pulso de buzzer por latido, lo consume loop()
static volatile bool latidoNuevo = false;

#if USAR_OLED
// Anillo de la onda que se dibuja en la pantalla: una muestra por columna.
// Se guarda ya escalado a 0..255 respecto de la envolvente, asi la onda llena
// la pantalla igual con un dedo caliente que con uno frio.
static Adafruit_SSD1306 oled(OLED_ANCHO, OLED_ALTO, &Wire, -1);
static uint8_t oledOnda[OLED_ANCHO] = {0};
static volatile uint16_t oledPos = 0;
static bool oledVivo = false;
static uint8_t oledCopia[OLED_ANCHO];
static uint16_t oledCopiaPos = 0;
#endif

// ============================================================================
//  SECCION 4 -- TAREA DE MUESTREO (100 Hz)
//
//  Por que una tarea de FreeRTOS y no millis() dentro de loop():
//  loop() tambien atiende MQTT y reconexiones, que bloquean cientos de ms.
//  Con vTaskDelayUntil la tarea compensa su propia deriva, asi que la tasa
//  PROMEDIO es exactamente 100 Hz y los IBI medidos con el contador de
//  muestras son correctos aunque una muestra llegue 2 ms tarde.
//  El tick de FreeRTOS en el ESP32 es de 1 ms, asi que 10 ms son 10 ticks
//  exactos: no hay error de redondeo.
// ============================================================================

// --- Detector de envolvente y de picos -------------------------------------
static float envMax = 0, envMin = 0, decaimientoEnv = 0;
static bool porEncima = false;
static float picoVal = -1e9f;
static float picoPos = 0, ultimoPicoPos = 0; // posicion en muestras, fraccionaria
static float yPrev2 = 0, yPrev1 = 0;         // registro de desplazamiento de 3
static uint32_t nMuestras = 0;

// --- Historia de intervalos latido a latido --------------------------------
static float ibiBuf[5] = {0};
static int ibiN = 0, ibiPos = 0;

static float medianaIbi()
{
  float v[5];
  const int n = ibiN < 5 ? ibiN : 5;
  for (int i = 0; i < n; i++)
    v[i] = ibiBuf[i];
  for (int i = 1; i < n; i++)
  { // insercion: n <= 5
    float k = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > k)
    {
      v[j + 1] = v[j];
      j--;
    }
    v[j + 1] = k;
  }
  return v[n / 2];
}

static float desviacionIbi()
{
  const int n = ibiN < 5 ? ibiN : 5;
  if (n < 2)
    return 0;
  float m = 0;
  for (int i = 0; i < n; i++)
    m += ibiBuf[i];
  m /= n;
  float s = 0;
  for (int i = 0; i < n; i++)
    s += (ibiBuf[i] - m) * (ibiBuf[i] - m);
  return sqrtf(s / (n - 1));
}

static void tareaMuestreo(void *)
{
  TickType_t t = xTaskGetTickCount();
  const TickType_t periodo = pdMS_TO_TICKS(1000 / FS_HZ);
#if PUBLICAR_ONDA || USAR_OLED
  int decimador = 0;
#endif

  for (;;)
  {
    vTaskDelayUntil(&t, periodo);

    // --- 1. Leer el ADC con sobremuestreo ---------------------------------
    // analogReadMilliVolts aplica la curva de calibracion grabada en el eFuse
    // de la placa: es mucho mas lineal que analogRead() crudo, que en el C3
    // se curva en los extremos.
    uint32_t acc = 0;
    for (int i = 0; i < SOBREMUESTREO; i++)
      acc += analogReadMilliVolts(PIN_PPG);
    const float crudoMv = (float)acc / SOBREMUESTREO;

    // --- 2. Separar DC y AC ------------------------------------------------
    if (!dcInicializado)
    {
      dcEstimado = crudoMv;
      dcInicializado = true;
    }
    dcEstimado += alfaDC * (crudoMv - dcEstimado);
    const float ac = crudoMv - dcEstimado;

    // --- 3. Pasa-bajas 4to orden: fuera red electrica, EMG y ruido termico -
#if INVERTIR_SENAL
    const float ppg = -lp2.procesar(lp1.procesar(ac));
#else
    const float ppg = lp2.procesar(lp1.procesar(ac));
#endif

    nMuestras++;

    // --- 4. Envolvente adaptativa -----------------------------------------
    if (ppg > envMax)
      envMax = ppg;
    else
      envMax += (ppg - envMax) * decaimientoEnv;
    if (ppg < envMin)
      envMin = ppg;
    else
      envMin += (ppg - envMin) * decaimientoEnv;

    const float amp = envMax - envMin;

    // --- 5. Deteccion de picos con umbral adaptativo e histeresis ---------
    // El umbral no es fijo: sigue la envolvente, asi que funciona igual con
    // un dedo frio de poca perfusion o con uno caliente de senal grande.
    const float umbral = envMin + UMBRAL_PICO * amp;
    const float rearme = umbral - HISTERESIS_PICO * amp;
    const float refractarioMuestras = (float)(REFRACTARIO_MS * FS_HZ) / 1000.0f;

    bool hayLatido = false;

    if (amp > AMP_MIN_MV)
    {
      if (!porEncima && ppg > umbral)
      {
        porEncima = true;
        picoVal = -1e9f;
        picoPos = 0;
      }
      else if (porEncima)
      {
        // Maximo local en y1 (la muestra anterior) con interpolacion
        // parabolica del vertice. El pico real del pulso casi nunca cae
        // exactamente sobre una muestra: a 100 Hz, sin interpolar, el IBI
        // solo se puede medir en pasos de 10 ms, y eso son +/-5 lpm de error
        // a 180 lpm. Ajustar una parabola por y0, y1, y2 baja ese error
        // un orden de magnitud y cuesta tres operaciones.
        if (yPrev1 >= yPrev2 && yPrev1 > ppg && yPrev1 > picoVal)
        {
          const float den = yPrev2 - 2.0f * yPrev1 + ppg;
          float d = (den != 0.0f) ? 0.5f * (yPrev2 - ppg) / den : 0.0f;
          if (d < -0.5f)
            d = -0.5f;
          if (d > 0.5f)
            d = 0.5f;
          picoVal = yPrev1;
          picoPos = (float)(nMuestras - 1) + d;
        }
        if (ppg < rearme)
        {
          porEncima = false;
          if (picoPos > 0 && picoPos - ultimoPicoPos >= refractarioMuestras)
          {
            if (ultimoPicoPos != 0)
            {
              const float ibi = (picoPos - ultimoPicoPos) * (1000.0f / FS_HZ);
              if (ibi >= IBI_MIN_MS && ibi <= IBI_MAX_MS)
              {
                ibiBuf[ibiPos] = ibi;
                ibiPos = (ibiPos + 1) % 5;
                if (ibiN < 5)
                  ibiN++;
                hayLatido = true;
              }
            }
            ultimoPicoPos = picoPos;
          }
        }
      }
    }
    else
    {
      porEncima = false; // sin dedo: no acumules picos de ruido ni conserves IBI viejos
      ibiN = 0;
      ibiPos = 0;
      ultimoPicoPos = 0;
    }

    // Timeout de latido: si pasan mas de IBI_MAX_MS sin detectar un nuevo pulso,
    // los intervalos acumulados ya estan vencidos y no deben congelar el BPM.
    const uint32_t maxSinLatidoMuestras = (uint32_t)((IBI_MAX_MS * FS_HZ) / 1000);
    if (ultimoPicoPos > 0 && nMuestras > (uint32_t)ultimoPicoPos &&
        (nMuestras - (uint32_t)ultimoPicoPos) > maxSinLatidoMuestras)
    {
      ibiN = 0;
      ibiPos = 0;
      ultimoPicoPos = 0;
    }

    yPrev2 = yPrev1;
    yPrev1 = ppg;

    // --- 6. Calidad de senal ----------------------------------------------
    const bool saturado = (crudoMv < MV_SATURACION_BAJA ||
                           crudoMv > MV_SATURACION_ALTA);

    float sAmp = amp / (AMP_MIN_MV * 5.0f); // 0..1
    if (sAmp > 1)
      sAmp = 1;
    float sCons = 1.0f; // consistencia del ritmo
    if (ibiN >= 3)
    {
      const float m = medianaIbi();
      const float cv = (m > 0) ? desviacionIbi() / m : 1.0f;
      sCons = 1.0f - cv / 0.25f;
      if (sCons < 0)
        sCons = 0;
      if (sCons > 1)
        sCons = 1;
    }
    int sqi = (int)roundf(100.0f * (0.5f * sAmp + 0.5f * sCons));
    if (saturado)
      sqi = sqi / 3; // penalizacion dura
    const bool dedo = (amp > AMP_MIN_MV) && !saturado && (ibiN >= 3);

    // --- 7. Publicar el estado para loop() --------------------------------
    portENTER_CRITICAL(&mux);
    med.acMv = amp;
    med.dcMv = dcEstimado;
    med.sqi = sqi;
    med.dedo = dedo;
    med.saturado = saturado;
    if (ibiN >= 3 && dedo)
    {
      const float m = medianaIbi();
      med.ibiMs = m;
      med.bpm = 60000.0f / m;
      med.sdnnMs = desviacionIbi();
    }
    else
    {
      med.bpm = NAN;
      med.ibiMs = NAN;
      med.sdnnMs = NAN;
    }
    if (hayLatido)
    {
      med.latidos++;
      latidoNuevo = true;
    }
    portEXIT_CRITICAL(&mux);

    // --- 8. Diezmado de la onda para el dashboard -------------------------
    // La senal ya pasa por un pasa-bajas de 4 Hz, asi que al bajar de 100 a
    // 25 Hz no hay aliasing: Nyquist de 12.5 Hz queda muy por encima de 4 Hz.
#if PUBLICAR_ONDA || USAR_OLED
    if (++decimador >= FS_HZ / FS_ONDA_HZ)
    {
      decimador = 0;
      const int16_t decimasMv = (int16_t)roundf(ppg * 10.0f);

      // Escala a 0..255 contra la envolvente del momento. Sin dedo la
      // amplitud es ruido, asi que se fija a la mitad y la pantalla muestra
      // una linea plana en vez de ruido amplificado a pantalla completa.
      float v = 0.5f;
      if (amp > AMP_MIN_MV)
      {
        v = (ppg - envMin) / amp;
        if (v < 0.0f)
          v = 0.0f;
        else if (v > 1.0f)
          v = 1.0f;
      }

      portENTER_CRITICAL(&mux);
#if PUBLICAR_ONDA
      if (!ondaLista)
      {
        ondaBuf[ondaIdx++] = decimasMv; // decimas de mV
        if (ondaIdx >= MUESTRAS_ONDA)
        {
          ondaIdx = 0;
          ondaLista = true;
        }
      }
#endif
#if USAR_OLED
      oledOnda[oledPos] = (uint8_t)(v * 255.0f);
      oledPos = (oledPos + 1) % OLED_ANCHO;
#endif
      portEXIT_CRITICAL(&mux);
    }
#endif
  }
}

// ============================================================================
//  SECCION 5 -- DETECCION DE ANOMALIAS EN EL BORDE
//
//  Requisito del docente: "al menos un metodo que vaya mas alla de un umbral
//  fijo". Se implementan dos y se reporta cual disparo:
//
//   R1  Umbral clinico fijo (referencia de comparacion, NO es el metodo).
//   R2  Z-score ROBUSTO: z = (x - mediana) / (1.4826 * MAD).
//       Se usa mediana y MAD en vez de media y desviacion porque una sola
//       anomalia grande contamina la media y la desviacion, y el detector
//       se "traga" su propia anomalia. 1.4826 es el factor que hace que la
//       MAD estime la sigma de una normal.
//   R3  Carta de control EWMA: ewma = L*x + (1-L)*ewma, con limites
//       mediana +/- L*sigma*sqrt(lambda/(2-lambda)). Detecta derivas lentas
//       y sostenidas que el z-score puntual deja pasar.
//   R4  Anomalia de CALIDAD DE DATO: SQI bajo (dedo retirado, artefacto).
//
//  La alarma exige CONSECUTIVAS_ALARMA evaluaciones seguidas. Ese debounce es
//  lo que baja las falsas alarmas y es justo lo que debes reportar medido.
// ============================================================================
static float ventana[VENTANA_ANOM];
static int ventN = 0, ventPos = 0;
static float ewma = NAN;
static int consecutivas = 0;   // seguidas en anomalia
static int consecutivasOk = 0; // seguidas normales

static bool anomaliaActiva = false;
static float zUltimo = 0;
static char reglaUltima[24] = "ninguna";

static void ordenarCopia(float *dst, int n)
{
  for (int i = 1; i < n; i++)
  {
    float k = dst[i];
    int j = i - 1;
    while (j >= 0 && dst[j] > k)
    {
      dst[j + 1] = dst[j];
      j--;
    }
    dst[j + 1] = k;
  }
}

// Devuelve true si se debe ALARMAR (ya con debounce aplicado).
static bool evaluarAnomalia(float bpm, int sqi, bool dedo)
{
  strcpy(reglaUltima, "ninguna");
  zUltimo = 0;

  // R4: la calidad del dato es una anomalia en si misma.
  if (!dedo || sqi < SQI_MINIMO)
  {
    strcpy(reglaUltima, "R4_senal");
    consecutivas++;
    consecutivasOk = 0;
    // Nota: se sale ANTES de tocar la ventana estadistica. Meter basura en la
    // historia arruinaria la mediana y la MAD, y el detector quedaria ciego
    // justo despues de recuperar la senal.
    if (consecutivas >= CONSECUTIVAS_ALARMA)
    {
      anomaliaActiva = true;
      return true;
    }
    return anomaliaActiva;
  }
  if (isnan(bpm))
    return anomaliaActiva;

  // Historia deslizante
  ventana[ventPos] = bpm;
  ventPos = (ventPos + 1) % VENTANA_ANOM;
  if (ventN < VENTANA_ANOM)
    ventN++;

  // Estadisticos robustos
  float tmp[VENTANA_ANOM];
  for (int i = 0; i < ventN; i++)
    tmp[i] = ventana[i];
  ordenarCopia(tmp, ventN);
  const float mediana = tmp[ventN / 2];

  for (int i = 0; i < ventN; i++)
    tmp[i] = fabsf(ventana[i] - mediana);
  ordenarCopia(tmp, ventN);
  const float mad = tmp[ventN / 2];
  const float sigma = 1.4826f * mad;

  // EWMA siempre se actualiza, incluso durante el calentamiento
  if (isnan(ewma))
    ewma = bpm;
  else
    ewma = EWMA_LAMBDA * bpm + (1.0f - EWMA_LAMBDA) * ewma;

  // Sin historia suficiente no se evalua: evita falsas alarmas de arranque.
  if (ventN < VENTANA_MINIMA)
  {
    consecutivas = 0;
    consecutivasOk = 0;
    anomaliaActiva = false;
    return false;
  }

  bool disparo = false;

  // R2 -- z-score robusto
  if (sigma > 0.5f)
  { // sigma minima: evita dividir por ~0
    zUltimo = (bpm - mediana) / sigma;
    if (fabsf(zUltimo) > Z_UMBRAL)
    {
      disparo = true;
      strcpy(reglaUltima, "R2_zscore");
    }
  }

  // R3 -- carta EWMA
  if (sigma > 0.5f)
  {
    const float sEwma = sigma * sqrtf(EWMA_LAMBDA / (2.0f - EWMA_LAMBDA));
    const float lsc = mediana + EWMA_L * sEwma;
    const float lic = mediana - EWMA_L * sEwma;
    if (ewma > lsc || ewma < lic)
    {
      disparo = true;
      if (strcmp(reglaUltima, "R2_zscore") == 0)
        strcpy(reglaUltima, "R2+R3");
      else
        strcpy(reglaUltima, "R3_ewma");
    }
  }

  // R1 -- umbral clinico fijo, solo para comparar en el informe
  if (bpm < BPM_BRADI || bpm > BPM_TAQUI)
  {
    if (!disparo)
      strcpy(reglaUltima, "R1_clinico");
    else
      strcat(reglaUltima, "+R1");
    disparo = true;
  }

  // Histeresis asimetrica: hacen falta 3 evaluaciones seguidas en anomalia
  // para encender la alarma y otras 3 seguidas normales para apagarla. Sin la
  // segunda mitad, una sola muestra buena en medio de una anomalia larga parte
  // la alarma en pedazos y el conteo de falsas alarmas del informe se dispara.
  if (disparo)
  {
    consecutivas++;
    consecutivasOk = 0;
  }
  else
  {
    consecutivas = 0;
    consecutivasOk++;
  }

  if (consecutivas >= CONSECUTIVAS_ALARMA)
    anomaliaActiva = true;
  else if (consecutivasOk >= CONSECUTIVAS_LIMPIAS)
    anomaliaActiva = false;

  return anomaliaActiva;
}

// ============================================================================
//  SECCION 6 -- BUZZER NO BLOQUEANTE (GPIO10)
//  Nada de delay(): un reproductor de patrones movido por millis(), para que
//  el MQTT y el muestreo nunca se detengan mientras suena la alarma.
// ============================================================================
enum Patron
{
  P_SILENCIO,
  P_LATIDO,
  P_BRADI,
  P_TAQUI,
  P_ESTADISTICO,
  P_SENAL,
  P_PRUEBA
};

struct Paso
{
  uint16_t freq;
  uint16_t ms;
}; // freq 0 = silencio

static const Paso PAT_LATIDO[] = {{2200, 12}, {0, 0}};
static const Paso PAT_BRADI[] = {{1000, 350}, {0, 200}, {1000, 350}, {0, 0}};
static const Paso PAT_TAQUI[] = {{2800, 90}, {0, 70}, {2800, 90}, {0, 70}, {2800, 90}, {0, 0}};
static const Paso PAT_ESTADISTICO[] = {{1800, 150}, {0, 120}, {1800, 150}, {0, 0}};
static const Paso PAT_SENAL[] = {{700, 200}, {0, 0}};
static const Paso PAT_PRUEBA[] = {{1500, 120}, {0, 80}, {2000, 120}, {0, 80}, {2500, 200}, {0, 0}};

static const Paso *patronActual = nullptr;
static int pasoIdx = 0;
static unsigned long pasoT0 = 0;
static bool silenciado = false; // se controla por MQTT
static bool beepLatido = BEEP_POR_LATIDO;

static void buzzerInit()
{
#if BUZZER_ACTIVO
  pinMode(PIN_BUZZER, OUTPUT);
  digitalWrite(PIN_BUZZER, LOW);
#else
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  ledcAttach(PIN_BUZZER, 2000, 8);
#else
  ledcSetup(0, 2000, 8);
  ledcAttachPin(PIN_BUZZER, 0);
#endif
#endif
}

static void buzzerTono(uint16_t f)
{
#if BUZZER_ACTIVO
  digitalWrite(PIN_BUZZER, f > 0 ? HIGH : LOW);
#else
#if ESP_ARDUINO_VERSION_MAJOR >= 3
  if (f == 0)
  {
    ledcWrite(PIN_BUZZER, 0);
  }
  else
  {
    ledcWriteTone(PIN_BUZZER, f);
    ledcWrite(PIN_BUZZER, 128);
  }
#else
  if (f == 0)
  {
    ledcWrite(0, 0);
  }
  else
  {
    ledcWriteTone(0, f);
    ledcWrite(0, 128);
  }
#endif
#endif
}

static void lanzarPatron(Patron p)
{
  if (silenciado && p != P_PRUEBA)
  {
    patronActual = nullptr;
    buzzerTono(0);
    return;
  }
  switch (p)
  {
  case P_LATIDO:
    patronActual = PAT_LATIDO;
    break;
  case P_BRADI:
    patronActual = PAT_BRADI;
    break;
  case P_TAQUI:
    patronActual = PAT_TAQUI;
    break;
  case P_ESTADISTICO:
    patronActual = PAT_ESTADISTICO;
    break;
  case P_SENAL:
    patronActual = PAT_SENAL;
    break;
  case P_PRUEBA:
    patronActual = PAT_PRUEBA;
    break;
  default:
    patronActual = nullptr;
    buzzerTono(0);
    return;
  }
  pasoIdx = 0;
  pasoT0 = millis();
  buzzerTono(patronActual[0].freq);
}

static void atenderBuzzer()
{
  if (!patronActual)
    return;
  const Paso &p = patronActual[pasoIdx];
  if (p.ms == 0)
  {
    patronActual = nullptr;
    buzzerTono(0);
    return;
  }
  if (millis() - pasoT0 >= p.ms)
  {
    pasoIdx++;
    pasoT0 = millis();
    buzzerTono(patronActual[pasoIdx].freq);
  }
}

static inline void led(bool on)
{
#if USAR_LED_INTEGRADO
  digitalWrite(PIN_LED, on ? LOW : HIGH); // logica invertida en el SuperMini
#endif
}

// ============================================================================
//  SECCION 6b -- PANTALLA OLED
//
//  Se refresca desde loop(), nunca desde la tarea de muestreo: un cuadro
//  completo de 128x64 son 1024 bytes y a 400 kHz tarda unos 25 ms. Hacerlo
//  dentro de la tarea de 100 Hz se comeria dos muestras y medio. Como la
//  tarea tiene prioridad 5 y loop() tiene 1, la tarea interrumpe al dibujado
//  y el muestreo no pierde un solo punto.
// ============================================================================
#if USAR_OLED

static void oledInit()
{
  Wire.begin(PIN_SDA, PIN_SCL);
  Wire.setClock(I2C_HZ);
  oledVivo = oled.begin(SSD1306_SWITCHCAPVCC, OLED_DIR);
  if (!oledVivo)
  {
    // No es fatal: el prototipo sigue midiendo y publicando sin pantalla.
    Serial.printf("OLED: no responde en 0x%02X. Revisa el conector U4 "
                  "(1=GND 2=3V3 3=SCL 4=SDA) y prueba la direccion 0x3D.\n",
                  OLED_DIR);
    return;
  }
  oled.clearDisplay();
  oled.setTextColor(SSD1306_WHITE);
  oled.setTextSize(1);
  oled.setCursor(0, 0);
  oled.println(F("Oximetro de pulso"));
  oled.println(F("IoT USC 2026B"));
  oled.println();
  oled.println(F("Pon el dedo en el"));
  oled.println(F("sensor CNY70"));
  oled.display();
  Serial.println("OLED: iniciada");
}

// Dibuja la onda en la mitad inferior, con el anillo desenrollado para que
// la muestra mas reciente quede a la derecha y la onda avance de izquierda
// a derecha, como en un monitor de signos vitales.
static void oledDibujarOnda(int y0, int alto)
{
  const int base = y0 + alto - 1;
  int yAnterior = -1;
  for (int x = 0; x < OLED_ANCHO; x++)
  {
    const int idx = (oledCopiaPos + x) % OLED_ANCHO;
    const int y = base - (oledCopia[idx] * (alto - 1)) / 255;
    if (yAnterior >= 0)
      oled.drawLine(x - 1, yAnterior, x, y, SSD1306_WHITE);
    else
      oled.drawPixel(x, y, SSD1306_WHITE);
    yAnterior = y;
  }
}

#if USAR_SD
static bool sdViva = false; // declarada aqui para que oledRefrescar la vea
#endif

static void oledRefrescar(const Medida &m, bool conectado, bool alarma,
                          const char *regla)
{
  if (!oledVivo)
    return;

  portENTER_CRITICAL(&mux);
  memcpy(oledCopia, oledOnda, sizeof(oledCopia));
  oledCopiaPos = oledPos;
  portEXIT_CRITICAL(&mux);

  oled.clearDisplay();

  // ---- Linea 1: el numero grande --------------------------------------
  oled.setTextColor(SSD1306_WHITE);
  if (m.dedo && !isnan(m.bpm))
  {
    oled.setTextSize(2);
    oled.setCursor(0, 0);
    oled.printf("%3.0f", m.bpm);
    oled.setTextSize(1);
    oled.setCursor(40, 8);
    oled.print(F("lpm"));
  }
  else
  {
    oled.setTextSize(1);
    oled.setCursor(0, 0);
    oled.print(m.saturado ? F("SENAL SATURADA") : F("SIN DEDO"));
    oled.setCursor(0, 9);
    oled.print(m.saturado ? F("baja la ganancia") : F("pon el dedo"));
  }

  // ---- Esquina superior derecha: red y alarma --------------------------
  oled.setTextSize(1);
  oled.setCursor(58, 0);
  oled.print(conectado ? F("MQTT") : F("----"));
#if USAR_SD
  oled.setCursor(88, 0);
  oled.print(sdViva ? F("SD") : F("--"));
#endif
  if (alarma)
  {
    oled.fillRect(98, 0, 30, 9, SSD1306_WHITE);
    oled.setTextColor(SSD1306_BLACK);
    oled.setCursor(100, 1);
    oled.print(F("ALRM"));
    oled.setTextColor(SSD1306_WHITE);
  }

  // ---- Linea 2: detalle -------------------------------------------------
  oled.setCursor(64, 9);
  if (alarma)
    oled.print(regla);
  else if (m.piValida)
    oled.printf("PI %.1f%%", m.pi);
  else if (!isnan(m.ibiMs))
    oled.printf("IBI %.0fms", m.ibiMs);

  // ---- Linea 3: calidad, amplitud y temperatura ------------------------
  // A tamano 1 cada caracter ocupa 6 px, asi que en 128 px caben 21. Lo que
  // pase de ahi se corta sin aviso: cuenta los caracteres antes de tocar esto.
  oled.setCursor(0, 18);
  if (isnan(m.tempC))
    oled.printf("SQI%3d  AC%4.0fmV", m.sqi, m.acMv);
  else
    oled.printf("SQI%3d AC%3.0f %4.1fC", m.sqi, m.acMv, m.tempC);

  // ---- Separador y onda -------------------------------------------------
  oled.drawFastHLine(0, 27, OLED_ANCHO, SSD1306_WHITE);
  oledDibujarOnda(29, OLED_ALTO - 29);

  oled.display();
}

#endif // USAR_OLED

// ============================================================================
//  SECCION 6c -- TEMPERATURA (DS18B20) Y REGISTRO EN microSD
// ============================================================================

#if USAR_TEMP
static OneWire oneWire(PIN_TEMP);
static DallasTemperature ds18b20(&oneWire);
static float tempC = NAN;
static bool tempPendiente = false;
static unsigned long tempT0 = 0;

static void tempInit()
{
  ds18b20.begin();
  ds18b20.setResolution(TEMP_BITS);
  // La clave de todo: sin esto, requestTemperatures() se queda esperando los
  // 375 ms de la conversion y bloquea loop(), que es donde viven MQTT y la
  // pantalla. En modo asincrono se pide la medida y se recoge despues.
  ds18b20.setWaitForConversion(false);
  Serial.printf("DS18B20: %d sensor(es) en el bus de GPIO%d\n",
                ds18b20.getDeviceCount(), PIN_TEMP);
  if (ds18b20.getDeviceCount() == 0)
    Serial.println("DS18B20: ninguno. Falta la resistencia de 4k7 "
                   "entre DATA y 3V3, o el cableado esta mal.");
}

// Maquina de dos estados: pedir / recoger. Nunca espera.
static void tempAtender()
{
  const unsigned long ahora = millis();
  if (!tempPendiente)
  {
    if (ahora - tempT0 >= PERIODO_TEMP_MS)
    {
      ds18b20.requestTemperatures();
      tempPendiente = true;
      tempT0 = ahora;
    }
  }
  else if (ahora - tempT0 >= 450)
  { // 375 ms a 11 bits, con margen
    const float t = ds18b20.getTempCByIndex(0);
    tempC = (t > -40.0f && t < 85.0f) ? t : NAN; // -127 = desconectado
    tempPendiente = false;
    tempT0 = ahora;
  }
}
#endif // USAR_TEMP

#if USAR_SD
// sdViva ya declarada antes de oledRefrescar
static String sdArchivo;
static String sdLote;
static int sdLineas = 0;
static uint32_t sdEscritas = 0, sdPerdidas = 0;
static bool sdEsperandoNtp = false;

static void sdAbrirArchivoActual()
{
  const time_t ahora = time(nullptr);
  if (ahora > 1700000000)
  {
    struct tm tm_;
    gmtime_r(&ahora, &tm_);
    char nombre[40];
    snprintf(nombre, sizeof(nombre), "/ox_%04d%02d%02d.csv",
             tm_.tm_year + 1900, tm_.tm_mon + 1, tm_.tm_mday);
    sdArchivo = nombre;
    sdEsperandoNtp = false;
  }
  else
  {
    sdArchivo = "/ox_sesion.csv";
    sdEsperandoNtp = true;
  }

  if (!SD.exists(sdArchivo))
  {
    File f = SD.open(sdArchivo, FILE_WRITE);
    if (f)
    {
      f.println("ts,bpm,ibi_ms,sdnn_ms,pi,temp_c,ac_mv,dc_mv,sqi,dedo,anomalia,regla,z");
      f.close();
      Serial.printf("SD: archivo nuevo %s\n", sdArchivo.c_str());
    }
  }
  else
  {
    Serial.printf("SD: anexando a %s\n", sdArchivo.c_str());
  }
}

static void sdInit()
{
  SPI.begin(PIN_SD_SCK, PIN_SD_MISO, PIN_SD_MOSI, PIN_SD_CS);
  sdViva = SD.begin(PIN_SD_CS, SPI, SD_HZ);
  if (!sdViva)
  {
    // No es fatal: el prototipo sigue midiendo y publicando sin tarjeta.
    Serial.println("SD: no monta. Revisa en este orden:");
    Serial.println("  1. el modulo alimentado a 5V si tiene regulador propio");
    Serial.println("  2. la tarjeta formateada en FAT32, no exFAT");
    Serial.println("  3. SD_HZ mas bajo si los cables son largos");
    return;
  }
  Serial.printf("SD: montada, %llu MB\n", SD.cardSize() / (1024ULL * 1024ULL));

  // Un archivo por dia. Si NTP aun no sincroniza (tareaRed es asincrona),
  // arranca en /ox_sesion.csv y cambia automaticamente al llegar NTP.
  sdAbrirArchivoActual();
  sdLote.reserve(1200);
}

// Se acumulan SD_LINEAS_LOTE lineas antes de tocar la tarjeta. Cada
// open/write/close cuesta decenas de ms, y de vez en cuando la tarjeta hace un
// borrado de bloque que tarda cientos. Escribir cada segundo congelaria loop()
// una de cada diez veces; escribir cada diez segundos, casi nunca.
static void sdAnotar(const String &linea)
{
  if (!sdViva)
    return;
  if (sdEsperandoNtp && time(nullptr) > 1700000000)
  {
    if (sdLineas > 0)
    {
      File f = SD.open(sdArchivo, FILE_APPEND);
      if (f)
      {
        f.print(sdLote);
        f.close();
        sdEscritas += sdLineas;
      }
      sdLote = "";
      sdLineas = 0;
    }
    sdAbrirArchivoActual();
  }
  sdLote += linea;
  sdLote += '\n';
  if (++sdLineas < SD_LINEAS_LOTE)
    return;

  File f = SD.open(sdArchivo, FILE_APPEND);
  if (f)
  {
    f.print(sdLote);
    f.close();
    sdEscritas += sdLineas;
  }
  else
  {
    sdPerdidas += sdLineas;
    Serial.println("SD: fallo al abrir el archivo, lote descartado");
  }
  sdLote = "";
  sdLineas = 0;
}
#endif // USAR_SD

// ============================================================================
//  SECCION 7 -- MQTT
// ============================================================================
#if USAR_TLS
static WiFiClientSecure clienteRed;
#else
static WiFiClient clienteRed;
#endif
static PubSubClient mqtt(clienteRed);

static String clientId;
static unsigned long ultimaTelemetria = 0;
static uint32_t secuencia = 0;
static SemaphoreHandle_t mtxMqtt = nullptr; // serializa acceso a PubSubClient
static volatile bool mqttConectado = false;

// --- Buffer circular para fallos de conexion -------------------------------
// Requisito 6 del docente: "gestionar los fallos de conexion". No basta con
// reconectar: los datos que se generan mientras no hay red se guardan con su
// marca de tiempo y se vacian al volver, para que la serie no tenga huecos.
struct Registro
{
  uint32_t ts;
  float bpm, pi, tempC;
  int16_t sqi;
  bool dedo;
  bool anomalia;
  float z;
  char regla[24];
};
static Registro bufOffline[BUFFER_OFFLINE];
static int bufN = 0, bufCabeza = 0;
static uint32_t descartados = 0;

static void guardarOffline(const Registro &r)
{
  bufOffline[(bufCabeza + bufN) % BUFFER_OFFLINE] = r;
  if (bufN < BUFFER_OFFLINE)
    bufN++;
  else
  {
    bufCabeza = (bufCabeza + 1) % BUFFER_OFFLINE;
    descartados++;
  }
}

// Nota: el llamador debe poseer mtxMqtt antes de invocar publicarRegistro().
static bool publicarRegistro(const Registro &r, bool desdeBuffer)
{
  JsonDocument d;
  d["ts"] = r.ts;
  if (isnan(r.bpm))
    d["bpm"] = nullptr;
  else
    d["bpm"] = serialized(String(r.bpm, 1));
  if (isnan(r.pi))
    d["pi"] = nullptr;
  else
    d["pi"] = serialized(String(r.pi, 2));
  if (isnan(r.tempC))
    d["temp_c"] = nullptr;
  else
    d["temp_c"] = serialized(String(r.tempC, 2));
  d["sqi"] = r.sqi;
  d["dedo"] = r.dedo;
  d["anomalia"] = r.anomalia;
  d["regla"] = r.regla[0] ? r.regla : "ninguna";
  d["z"] = serialized(String(r.z, 2));
  d["buf"] = desdeBuffer;
  d["grupo"] = GRUPO;
  d["dev"] = DISPOSITIVO;

  char payload[320];
  const size_t n = serializeJson(d, payload);
  return mqtt.publish(TOPIC_TELEMETRIA.c_str(), (const uint8_t *)payload, n, false);
}

// Se invoca exclusivamente desde loop() bajo mtxMqtt para evitar condiciones
// de carrera sobre bufOffline y PubSubClient.
static void vaciarOffline()
{
  int enviados = 0;
  while (bufN > 0 && mqtt.connected() && enviados < 10)
  { // a lo sumo 10 por vuelta para no bloquear la pantalla
    if (!publicarRegistro(bufOffline[bufCabeza], true))
      break;
    bufCabeza = (bufCabeza + 1) % BUFFER_OFFLINE;
    bufN--;
    enviados++;
    mqtt.loop();
  }
  if (enviados)
    Serial.printf("[buffer] %d registros recuperados, quedan %d\n", enviados, bufN);
}

// --- Comandos entrantes ----------------------------------------------------
// El firmware NUNCA confia en el payload: valida tipo, rango y topic. En un
// broker publico cualquiera puede publicar aqui, y eso es exactamente lo que
// se demuestra en el analisis de superficie de ataque.
static void alRecibirMensaje(char *topic, byte *payload, unsigned int longitud)
{
  if (!TOPIC_CMD.equals(topic))
    return;
  if (longitud == 0 || longitud > 200)
  {
    Serial.println("[cmd] longitud invalida");
    return;
  }

  JsonDocument d;
  if (deserializeJson(d, payload, longitud))
  {
    Serial.println("[cmd] JSON invalido");
    return;
  }
  if (!d["modo"].is<const char *>())
  {
    Serial.println("[cmd] falta 'modo'");
    return;
  }

  const char *modo = d["modo"];
  if (!strcmp(modo, "silencio"))
  {
    silenciado = true;
    lanzarPatron(P_SILENCIO);
  }
  else if (!strcmp(modo, "auto"))
  {
    silenciado = false;
  }
  else if (!strcmp(modo, "prueba"))
  {
    lanzarPatron(P_PRUEBA);
  }
  else
  {
    Serial.printf("[cmd] modo desconocido: %s\n", modo);
    return;
  }

  if (d["beep_latido"].is<bool>())
    beepLatido = d["beep_latido"].as<bool>();

  JsonDocument ack;
  ack["silenciado"] = silenciado;
  ack["beep_latido"] = beepLatido;
  char buf[96];
  const size_t n = serializeJson(ack, buf);
  mqtt.publish(TOPIC_CMD_ACK.c_str(), (const uint8_t *)buf, n, true);
  Serial.printf("[cmd] aplicado: %s\n", modo);
}

// ---- Evento WiFi para tarea RTOS ------------------------------------------
static volatile bool wifiConectado = false;
static SemaphoreHandle_t semWiFi = nullptr;

static void eventoWiFi(WiFiEvent_t evento, WiFiEventInfo_t info)
{
  switch (evento)
  {
  case ARDUINO_EVENT_WIFI_STA_START:
    // El ESP32-C3 SuperMini suele fallar con AUTH_EXPIRE (motivo=2) a 19.5 dBm
    // por desadaptacion de su antena ceramica; 8.5 dBm estabiliza el enlace.
    WiFi.setTxPower(WIFI_POWER_8_5dBm);
    break;
  case ARDUINO_EVENT_WIFI_STA_GOT_IP:
    wifiConectado = true;
    Serial.printf("WiFi: OK  IP=%s  RSSI=%d dBm  canal=%d\n",
                  WiFi.localIP().toString().c_str(), WiFi.RSSI(), WiFi.channel());
    if (semWiFi)
      xSemaphoreGive(semWiFi);
    break;
  case ARDUINO_EVENT_WIFI_STA_DISCONNECTED:
    wifiConectado = false;
    Serial.printf("WiFi: desconectado (motivo=%d), la tarea RTOS reintentara...\n",
                  info.wifi_sta_disconnected.reason);
    break;
  default:
    break;
  }
}

// ---- Tarea RTOS de red (WiFi + NTP + respaldo HTTP Date + MQTT) -----------
// Corre en su propia tarea FreeRTOS (ESP32-C3 es mononucleo RISC-V) con
// prioridad 3. No bloquea setup() ni loop().
// Usa WiFi.onEvent() + semaforo para despertar solo cuando hay trabajo.
static int64_t diasDesdeEpoch(int y, int m, int d)
{
  y -= (m <= 2) ? 1 : 0;
  const int era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

// Sincroniza el reloj desde la cabecera HTTP "Date:" del stack local (Node-RED
// en MQTT_BROKER:1880). Permite operar 100% sin Internet y validar certificados
// TLS aunque el hotspot o firewall bloquee UDP 123 (NTP).
static bool sincronizarHoraLocalHttp()
{
  WiFiClient http;
  http.setTimeout(2500);
  if (!http.connect(MQTT_BROKER, 1880))
    return false;

  http.printf("HEAD / HTTP/1.0\r\nHost: %s\r\nConnection: close\r\n\r\n", MQTT_BROKER);
  const unsigned long t0 = millis();
  while (http.connected() && !http.available() && (millis() - t0) < 2500)
    vTaskDelay(pdMS_TO_TICKS(20));

  bool ok = false;
  while (http.available())
  {
    String linea = http.readStringUntil('\n');
    linea.trim();
    if (linea.length() == 0)
      break;
    if (linea.startsWith("Date:") || linea.startsWith("date:"))
    {
      // Formato RFC-7231: "Date: Mon, 30 Nov 2026 20:17:27 GMT"
      char dow[8], monStr[8];
      int dia = 0, anio = 0, hh = 0, mm = 0, ss = 0;
      if (sscanf(linea.c_str() + 5, " %7[^,], %d %7s %d %d:%d:%d",
                 dow, &dia, monStr, &anio, &hh, &mm, &ss) == 7)
      {
        static const char *MESES[12] = {
            "Jan", "Feb", "Mar", "Apr", "May", "Jun",
            "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
        int mes = 0;
        for (int i = 0; i < 12; i++)
        {
          if (strncasecmp(monStr, MESES[i], 3) == 0)
          {
            mes = i + 1;
            break;
          }
        }
        if (mes >= 1 && anio >= 2024)
        {
          const int64_t epoch = diasDesdeEpoch(anio, mes, dia) * 86400LL +
                                (int64_t)hh * 3600LL + (int64_t)mm * 60LL + ss;
          if (epoch > 1700000000LL)
          {
            struct timeval tv{};
            tv.tv_sec = (time_t)epoch;
            tv.tv_usec = 0;
            settimeofday(&tv, nullptr);
            ok = true;
            Serial.printf("Hora local (HTTP %s:1880): OK  epoch=%lu\n",
                          MQTT_BROKER, (unsigned long)epoch);
          }
        }
      }
      break;
    }
  }
  http.stop();
  return ok;
}

static void sincronizarNtp()
{
  configTime(0, 0, "pool.ntp.org", "time.google.com", "time.cloudflare.com");
  Serial.print("NTP: sincronizando");
  for (int i = 0; i < 12 && time(nullptr) < 1700000000; i++)
  {
    Serial.print(".");
    vTaskDelay(pdMS_TO_TICKS(400));
  }
  const time_t ahora = time(nullptr);
  if (ahora >= 1700000000)
  {
    Serial.printf("  OK  epoch=%lu\n", (unsigned long)ahora);
    return;
  }
  Serial.println("  sin respuesta UDP 123, probando hora local del PC...");
  if (!sincronizarHoraLocalHttp())
    Serial.println("Hora: FALLO (ni NTP ni HTTP local respondieron)");
}

static void tareaRed(void *)
{
  // --- Primer intento de conexion WiFi ---
  WiFi.persistent(false); // evita guardar/leer credenciales obsoletas en NVS
  WiFi.onEvent(eventoWiFi);
  WiFi.mode(WIFI_STA);
  WiFi.disconnect(false, true);
  vTaskDelay(pdMS_TO_TICKS(100));
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  WiFi.setSleep(false);
  WiFi.setAutoReconnect(true); // el driver reintenta solo tras desconexion

  if (semWiFi)
    xSemaphoreTake(semWiFi, 0);

  WiFi.begin(WIFI_SSID, WIFI_PASS);
  WiFi.setTxPower(WIFI_POWER_8_5dBm);
  Serial.printf("WiFi: conectando a \"%s\" (TX=%d, tarea RTOS)...\n",
                WIFI_SSID, (int)WiFi.getTxPower());

  // Esperar la primera conexion con timeout de 20 s
  if (xSemaphoreTake(semWiFi, pdMS_TO_TICKS(20000)) == pdTRUE && wifiConectado)
  {
    // Sincronizar hora (necesaria para TLS y para timestamps de InfluxDB)
    sincronizarNtp();
  }
  else
  {
    Serial.println("WiFi: tiempo agotado en la conexion inicial");
  }

  TickType_t ultimoIntento = xTaskGetTickCount();
  TickType_t ultimoIntentoHora = xTaskGetTickCount();
  const TickType_t esperaReintento = pdMS_TO_TICKS(8000);
  const TickType_t esperaReintentoHora = pdMS_TO_TICKS(30000);

  // --- Bucle permanente: reconectar WiFi, reloj tardio y MQTT ---
  for (;;)
  {
    // Si no hay WiFi, desconectar limpio y reintentar cada 8 s
    if (!wifiConectado)
    {
      mqttConectado = false;
      if ((xTaskGetTickCount() - ultimoIntento) >= esperaReintento)
      {
        ultimoIntento = xTaskGetTickCount();
        Serial.println("WiFi: reintentando conexion...");
        WiFi.disconnect(false, false);
        vTaskDelay(pdMS_TO_TICKS(300));
        WiFi.setTxPower(WIFI_POWER_8_5dBm);
        WiFi.begin(WIFI_SSID, WIFI_PASS);
      }
      vTaskDelay(pdMS_TO_TICKS(250));
      continue;
    }

    // Si el reloj aun no sincroniza, reintentar como maximo cada 30 s
    if (time(nullptr) < 1700000000 &&
        (xTaskGetTickCount() - ultimoIntentoHora) >= esperaReintentoHora)
    {
      ultimoIntentoHora = xTaskGetTickCount();
      sincronizarNtp();
    }

    // WiFi OK: reconectar MQTT si esta caido (protegido por mtxMqtt)
    if (!mqttConectado && mtxMqtt && xSemaphoreTake(mtxMqtt, pdMS_TO_TICKS(200)) == pdTRUE)
    {
      if (!mqtt.connected())
      {
        Serial.printf("MQTT: conectando a %s:%d como %s ... ",
                      MQTT_BROKER, MQTT_PUERTO, clientId.c_str());
        const bool ok = mqtt.connect(clientId.c_str(), MQTT_USER, MQTT_PASS,
                                     TOPIC_ESTADO.c_str(), 1, true, "offline", true);
        if (ok)
        {
          Serial.println("conectado");
          mqtt.publish(TOPIC_ESTADO.c_str(), "online", true);
          mqtt.subscribe(TOPIC_CMD.c_str(), 1);
          mqttConectado = true;
        }
        else
        {
          Serial.printf("fallo MQTT, estado=%d\n", mqtt.state());
          mqttConectado = false;
        }
      }
      else
      {
        mqttConectado = true;
      }
      xSemaphoreGive(mtxMqtt);
      if (!mqttConectado)
        vTaskDelay(pdMS_TO_TICKS(2000));
    }

    // mqtt.loop() y vaciarOffline() se ejecutan en loop() bajo mtxMqtt.
    vTaskDelay(pdMS_TO_TICKS(500));
  }
}

// ============================================================================
//  SECCION 8 -- setup()
// ============================================================================
void setup()
{
  Serial.begin(115200);
  delay(400);
  Serial.println("\n==========================================");
  Serial.println(" Oximetro de pulso IoT -- ESP32-C3");
  Serial.printf(" Grupo: %s   Dispositivo: %s\n", GRUPO, DISPOSITIVO);
  Serial.printf(" Seguridad: %s\n", USAR_TLS ? "TLS + auth + ACL" : "SIN CIFRAR (demo vulnerable)");
  Serial.println("==========================================");

#if USAR_LED_INTEGRADO
  pinMode(PIN_LED, OUTPUT);
  led(false);
#endif
  buzzerInit();

  // --- ADC -----------------------------------------------------------------
  analogReadResolution(12);
  analogSetAttenuation(ADC_11db); // ~0..2500 mV utiles en el ESP32-C3

  // --- Filtros -------------------------------------------------------------
  lp1.disenarPasaBajas(FC_LP_HZ, FS_HZ, 0.54120f); // Butterworth 4to orden
  lp2.disenarPasaBajas(FC_LP_HZ, FS_HZ, 1.30656f);
  alfaDC = 1.0f - expf(-2.0f * (float)M_PI * FC_DC_HZ / FS_HZ);
  decaimientoEnv = 1.0f / (TAU_ENVOLVENTE_S * FS_HZ);
  Serial.printf("DSP: fs=%d Hz  DC=%.2f Hz  LP=%.1f Hz (4to orden)  alfaDC=%.5f\n",
                FS_HZ, FC_DC_HZ, FC_LP_HZ, alfaDC);

#if USAR_OLED
  oledInit();
#endif
#if USAR_TEMP
  tempInit();
#endif

  // --- Red (tarea RTOS dedicada) -------------------------------------------
  semWiFi = xSemaphoreCreateBinary();
  mtxMqtt = xSemaphoreCreateMutex();

  // Inicializar modo STA antes de leer macAddress() para no obtener 00:00:00...
  WiFi.mode(WIFI_STA);
  String mac = WiFi.macAddress();
  mac.replace(":", "");
  clientId = String("c3-") + GRUPO + "-" + mac.substring(6);

#if USAR_TLS
  clienteRed.setCACert(CA_CERT); // valida que el broker sea el tuyo
  clienteRed.setTimeout(10);
#endif
  mqtt.setServer(MQTT_BROKER, MQTT_PUERTO);
  mqtt.setCallback(alRecibirMensaje);
  mqtt.setKeepAlive(30);
  mqtt.setBufferSize(1024); // la onda PPG no cabe en los 256 B por defecto
  Serial.printf("MQTT: topic base %s\n", TOPIC_BASE.c_str());

  // Prioridad 3: por debajo de muestreo (5), por encima de loop() (1)
  xTaskCreate(tareaRed, "red", 8192, nullptr, 3, nullptr);

#if USAR_SD
  sdInit();
#endif

  // --- Tarea de muestreo ---------------------------------------------------
  // Prioridad 5: por encima de loop() (1), por debajo de las tareas de WiFi.
  xTaskCreate(tareaMuestreo, "ppg", 4096, nullptr, 5, nullptr);
  Serial.println("Tarea de muestreo arrancada. Pon el dedo en el CNY70.\n");
}

// ============================================================================
//  SECCION 9 -- loop()
// ============================================================================
void loop()
{
  atenderBuzzer();
#if USAR_TEMP
  tempAtender();
#endif

  // --- Mantener keepalive MQTT, recibir comandos y vaciar buffer offline ---
  // Toma mtxMqtt de forma no bloqueante: si tareaRed esta en handshake TLS,
  // loop() sigue refrescando OLED y buzzer sin congelarse.
  if (mtxMqtt && xSemaphoreTake(mtxMqtt, 0) == pdTRUE)
  {
    if (mqtt.connected())
    {
      mqtt.loop();
      mqttConectado = mqtt.connected();
      if (mqttConectado && bufN > 0)
        vaciarOffline();
    }
    else
    {
      mqttConectado = false;
    }
    xSemaphoreGive(mtxMqtt);
  }

  // --- Clic por latido ------------------------------------------------------
  if (latidoNuevo)
  {
    portENTER_CRITICAL(&mux);
    latidoNuevo = false;
    portEXIT_CRITICAL(&mux);
    led(true);
    if (beepLatido && !patronActual && !anomaliaActiva)
      lanzarPatron(P_LATIDO);
  }
  else if (!patronActual)
  {
    led(false);
  }

  // --- Pantalla ------------------------------------------------------------
  // Va antes del bloque de 1 Hz para que la onda se mueva fluida aunque la
  // telemetria solo salga una vez por segundo.
#if USAR_OLED
  static unsigned long ultimoOled = 0;
  if (millis() - ultimoOled >= (unsigned long)(1000 / OLED_FPS))
  {
    ultimoOled = millis();
    Medida mo;
    portENTER_CRITICAL(&mux);
    mo = med;
    portEXIT_CRITICAL(&mux);
    oledRefrescar(mo, mqttConectado, anomaliaActiva, reglaUltima);
  }
#endif

  // --- Onda PPG para el dashboard ------------------------------------------
#if PUBLICAR_ONDA
  if (ondaLista && mqttConectado)
  {
    if (mtxMqtt && xSemaphoreTake(mtxMqtt, pdMS_TO_TICKS(5)) == pdTRUE)
    {
      if (mqtt.connected())
      {
        portENTER_CRITICAL(&mux);
        memcpy(ondaCopia, ondaBuf, sizeof(ondaCopia));
        ondaLista = false;
        portEXIT_CRITICAL(&mux);

        JsonDocument d;
        d["ts"] = (uint32_t)time(nullptr);
        d["fs"] = FS_ONDA_HZ;
        JsonArray v = d["v"].to<JsonArray>();
        for (int i = 0; i < MUESTRAS_ONDA; i++)
          v.add(ondaCopia[i]);
        char payload[768];
        const size_t n = serializeJson(d, payload);
        mqtt.publish(TOPIC_ONDA.c_str(), (const uint8_t *)payload, n, false);
      }
      else
      {
        mqttConectado = false;
      }
      xSemaphoreGive(mtxMqtt);
    }
  }
#endif

  // --- Telemetria y evaluacion de anomalias, 1 Hz ---------------------------
  // Se evalua a 1 Hz y no latido a latido para que la serie temporal sea
  // regular: el z-score y la EWMA suponen muestras equiespaciadas.
  if (millis() - ultimaTelemetria < PERIODO_TELEMETRIA_MS)
    return;
  ultimaTelemetria = millis();

  Medida m;
  portENTER_CRITICAL(&mux);
  m = med;
  portEXIT_CRITICAL(&mux);

  const bool eraAnomalia = anomaliaActiva;
  const bool alarma = evaluarAnomalia(m.bpm, m.sqi, m.dedo);

  // Indice de perfusion: solo tiene sentido si hay un canal de DC real.
#if PIN_DC >= 0
  const float dcReal = (float)analogReadMilliVolts(PIN_DC);
  m.pi = (dcReal > 50.0f) ? (100.0f * m.acMv / dcReal) : NAN;
  m.piValida = !isnan(m.pi);
  m.dcMv = dcReal;
#else
  m.pi = NAN;
  m.piValida = false;
#endif

  // Devolver el indice de perfusion al estado compartido: se calcula aqui
  // sobre una copia local, y sin esto la pantalla nunca lo veria.
#if USAR_TEMP
  m.tempC = tempC;
#endif

  portENTER_CRITICAL(&mux);
  med.pi = m.pi;
  med.piValida = m.piValida;
  med.dcMv = m.dcMv;
  med.tempC = m.tempC;
  portEXIT_CRITICAL(&mux);

  secuencia++;

  // --- Buzzer segun la regla que disparo -----------------------------------
  if (alarma && !eraAnomalia)
  {
    // el buzzer suena con red o sin ella: la alerta local no depende de la nube
    if (!strcmp(reglaUltima, "R4_senal"))
      lanzarPatron(P_SENAL);
    else if (!isnan(m.bpm) && m.bpm < BPM_BRADI)
      lanzarPatron(P_BRADI);
    else if (!isnan(m.bpm) && m.bpm > BPM_TAQUI)
      lanzarPatron(P_TAQUI);
    else
      lanzarPatron(P_ESTADISTICO);

    JsonDocument a;
    a["ts"] = (uint32_t)time(nullptr);
    a["regla"] = reglaUltima;
    if (isnan(m.bpm))
      a["bpm"] = nullptr;
    else
      a["bpm"] = serialized(String(m.bpm, 1));
    a["z"] = serialized(String(zUltimo, 2));
    a["sqi"] = m.sqi;
    char buf[192];
    const size_t n = serializeJson(a, buf);
    if (mqttConectado && mtxMqtt && xSemaphoreTake(mtxMqtt, pdMS_TO_TICKS(10)) == pdTRUE)
    {
      if (mqtt.connected())
        mqtt.publish(TOPIC_ALERTA.c_str(), (const uint8_t *)buf, n, false);
      else
        mqttConectado = false;
      xSemaphoreGive(mtxMqtt);
    }
    Serial.printf(">>> ALERTA  regla=%s  bpm=%.1f  z=%.2f\n", reglaUltima, m.bpm, zUltimo);
  }

  // --- Telemetria -----------------------------------------------------------
  JsonDocument d;
  d["ts"] = (uint32_t)time(nullptr);
  d["seq"] = secuencia;
  if (isnan(m.bpm))
    d["bpm"] = nullptr;
  else
    d["bpm"] = serialized(String(m.bpm, 1));
  if (isnan(m.ibiMs))
    d["ibi"] = nullptr;
  else
    d["ibi"] = serialized(String(m.ibiMs, 0));
  if (isnan(m.sdnnMs))
    d["sdnn"] = nullptr;
  else
    d["sdnn"] = serialized(String(m.sdnnMs, 1));
  if (isnan(m.pi))
    d["pi"] = nullptr;
  else
    d["pi"] = serialized(String(m.pi, 2));
  if (isnan(m.tempC))
    d["temp_c"] = nullptr;
  else
    d["temp_c"] = serialized(String(m.tempC, 2));
  d["pi_valida"] = m.piValida;
  d["ac_mv"] = serialized(String(m.acMv, 1));
  d["dc_mv"] = serialized(String(m.dcMv, 0));
  d["sqi"] = m.sqi;
  d["dedo"] = m.dedo;
  d["saturado"] = m.saturado;
  d["latidos"] = m.latidos;
  d["anomalia"] = alarma;
  d["regla"] = reglaUltima;
  d["z"] = serialized(String(zUltimo, 2));
  if (isnan(ewma))
    d["ewma"] = nullptr;
  else
    d["ewma"] = serialized(String(ewma, 1));
  d["rssi"] = WiFi.RSSI();
  d["heap"] = (uint32_t)ESP.getFreeHeap();
  d["up_s"] = (uint32_t)(millis() / 1000);
  d["pend"] = bufN;
#if USAR_SD
  d["sd"] = sdViva;
  d["sd_n"] = sdEscritas;
#endif
  d["grupo"] = GRUPO;
  d["dev"] = DISPOSITIVO;

  char payload[640];
  const size_t n = serializeJson(d, payload);

#if USAR_SD
  // El CSV se escribe SIEMPRE, haya red o no. Es la copia local: si el dia de
  // la prueba falla InfluxDB, la evaluacion del detector se puede rehacer
  // desde la tarjeta con  evaluar_anomalias.py --csv
  {
    char linea[224];
    snprintf(linea, sizeof(linea),
             "%lu,%s,%s,%s,%s,%s,%.1f,%.0f,%d,%d,%d,%s,%.2f",
             (unsigned long)time(nullptr),
             isnan(m.bpm) ? "" : String(m.bpm, 1).c_str(),
             isnan(m.ibiMs) ? "" : String(m.ibiMs, 0).c_str(),
             isnan(m.sdnnMs) ? "" : String(m.sdnnMs, 1).c_str(),
             isnan(m.pi) ? "" : String(m.pi, 2).c_str(),
             isnan(m.tempC) ? "" : String(m.tempC, 2).c_str(),
             m.acMv, m.dcMv, m.sqi, m.dedo ? 1 : 0, alarma ? 1 : 0,
             reglaUltima, zUltimo);
    sdAnotar(String(linea));
  }
#endif

  bool publicado = false;
  if (mqttConectado && mtxMqtt && xSemaphoreTake(mtxMqtt, pdMS_TO_TICKS(15)) == pdTRUE)
  {
    if (mqtt.connected())
      publicado = mqtt.publish(TOPIC_TELEMETRIA.c_str(), (const uint8_t *)payload, n, false);
    else
      mqttConectado = false;
    xSemaphoreGive(mtxMqtt);
  }

  if (!publicado)
  {
    Registro r{};
    r.ts = (uint32_t)time(nullptr);
    r.bpm = m.bpm;
    r.pi = m.pi;
    r.tempC = m.tempC;
    r.sqi = (int16_t)m.sqi;
    r.dedo = m.dedo;
    r.anomalia = alarma;
    r.z = zUltimo;
    strncpy(r.regla, reglaUltima, sizeof(r.regla) - 1);
    r.regla[sizeof(r.regla) - 1] = '\0';
    guardarOffline(r);
  }

  Serial.printf("%s  bpm=%5.1f  ibi=%4.0f  AC=%5.1fmV  DC=%4.0fmV  SQI=%3d  T=%5.2fC  %s  %s%s\n",
                publicado ? "[NET]" : "[BUF]",
                m.bpm, m.ibiMs, m.acMv, m.dcMv, m.sqi, m.tempC,
                m.dedo ? "dedo" : "----",
                alarma ? "ANOMALIA " : "",
                alarma ? reglaUltima : "");
}
