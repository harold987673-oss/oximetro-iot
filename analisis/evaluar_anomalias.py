#!/usr/bin/env python3
"""
================================================================================
 EVALUACION DEL DESEMPENO DEL DETECTOR DE ANOMALIAS
 Proyecto: Oximetro de pulso IoT -- IoT USC 2026B

 La rubrica pide, textualmente: "reportar el desempeno del metodo sobre una
 prueba realizada por el grupo, indicando detecciones y falsas alarmas".
 Este script produce exactamente esa tabla.

 Compara tres metodos sobre la MISMA serie de BPM:
   R1  umbral fijo (50-120 lpm)      -> la linea base que el docente descarta
   R2  z-score robusto mediana/MAD   -> metodo evaluado
   R3  carta de control EWMA         -> metodo evaluado
   R2 o R3 con debounce de 3         -> lo que realmente corre en el ESP32

 MODOS DE USO
   # 1. Autoprueba sin red, con datos sintetizados y anomalias conocidas.
   #    Sirve para validar el script y para tener resultados de respaldo si
   #    InfluxDB falla el dia de la sustentacion.
   python3 evaluar_anomalias.py --sintetico

   # 2. Datos reales leidos de InfluxDB.
   python3 evaluar_anomalias.py --influx --horas 1 --eventos eventos.csv

   # 3. Datos reales leidos del CSV de la tarjeta microSD.
   #    Es la red de seguridad: el ESP32 escribe ese archivo HAYA O NO red, asi
   #    que si el dia de la prueba falla InfluxDB o el WiFi, la evaluacion del
   #    detector se rehace igual desde la tarjeta. Saca la microSD, copia el
   #    archivo ox_AAAAMMDD.csv al PC y corre:
   python3 evaluar_anomalias.py --csv ox_20261130.csv --eventos eventos.csv

 FORMATO DE eventos.csv  (lo llenas A MANO mientras haces la prueba;
 este registro etiquetado es la "verdad de referencia" y sin el no hay
 forma de contar falsas alarmas):

   inicio,fin,etiqueta
   2026-11-30T20:14:05Z,2026-11-30T20:14:35Z,taquicardia_por_ejercicio
   2026-11-30T20:16:00Z,2026-11-30T20:16:20Z,dedo_retirado
   2026-11-30T20:19:10Z,2026-11-30T20:19:40Z,apnea_voluntaria

 PROTOCOLO DE LA PRUEBA (20 minutos, hazlo una vez y grabalo):
   00:00-05:00  reposo, sentado, sin moverse        -> linea base
   05:00-05:30  20 sentadillas, vuelve a sentarse   -> taquicardia real
   05:30-08:00  recuperacion                        -> deriva lenta (la ve R3)
   08:00-08:20  retira el dedo del sensor           -> anomalia de calidad
   08:20-11:00  reposo
   11:00-11:30  aguanta la respiracion 25 s         -> bradicardia relativa
   11:30-15:00  reposo
   15:00-15:15  mueve el dedo con fuerza            -> artefacto de movimiento
   15:15-20:00  reposo
 Anota la hora de inicio y fin de cada maniobra en eventos.csv. El reloj del
 celular y el del ESP32 estan sincronizados por NTP, asi que coinciden.
================================================================================
"""
import argparse
import csv
import math
import random
import sys
from datetime import datetime, timedelta, timezone

# --- Parametros, identicos a config.h del firmware --------------------------
VENTANA = 60
VENTANA_MINIMA = 30
Z_UMBRAL = 3.0
EWMA_LAMBDA = 0.20
EWMA_L = 3.0
BPM_BRADI = 50.0
BPM_TAQUI = 120.0
CONSECUTIVAS = 3          # evaluaciones seguidas para ENCENDER la alarma
CONSECUTIVAS_LIMPIAS = 3  # evaluaciones seguidas para APAGARLA (histeresis)
TOLERANCIA_S = 10        # margen para dar un evento por detectado


# ============================================================================
#  METODOS DE DETECCION
# ============================================================================
def mediana(v):
    s = sorted(v)
    n = len(s)
    return s[n // 2] if n % 2 else 0.5 * (s[n // 2 - 1] + s[n // 2])


def mad(v, med):
    return mediana([abs(x - med) for x in v])


def detectar(serie, metodo, debounce=1, limpias=1):
    """serie: lista de (timestamp, bpm, sqi). Devuelve lista de bool por muestra.

    debounce: muestras seguidas en anomalia para encender la alarma.
    limpias : muestras seguidas normales para apagarla. Sin esta histeresis,
              una sola muestra buena en medio de una anomalia larga parte la
              alarma en dos, y el conteo de falsas alarmas se infla con
              fragmentos de un segundo que no corresponden a nada real."""
    ventana, ewma, consec, consec_ok = [], None, 0, 0
    salida, activa = [], False

    for _ts, bpm, sqi in serie:
        disparo = False

        if bpm is None or (sqi is not None and sqi < 40):
            # Anomalia de calidad de dato: no entra a la ventana estadistica,
            # porque contaminarla con basura arruina la mediana y la MAD.
            disparo = metodo in ("R4", "R2oR3", "firmware")
        else:
            ventana.append(bpm)
            ventana[:] = ventana[-VENTANA:]
            ewma = bpm if ewma is None else EWMA_LAMBDA * bpm + (1 - EWMA_LAMBDA) * ewma

            if len(ventana) >= VENTANA_MINIMA:
                med = mediana(ventana)
                sigma = 1.4826 * mad(ventana, med)
                z = (bpm - med) / sigma if sigma > 0.5 else 0.0
                s_ewma = sigma * math.sqrt(EWMA_LAMBDA / (2 - EWMA_LAMBDA))

                r1 = bpm < BPM_BRADI or bpm > BPM_TAQUI
                r2 = abs(z) > Z_UMBRAL
                r3 = sigma > 0.5 and (ewma > med + EWMA_L * s_ewma or
                                      ewma < med - EWMA_L * s_ewma)

                disparo = {"R1": r1, "R2": r2, "R3": r3,
                           "R2oR3": r2 or r3, "firmware": r1 or r2 or r3,
                           "R4": False}[metodo]
            elif metodo == "R1":
                disparo = bpm < BPM_BRADI or bpm > BPM_TAQUI

        if disparo:
            consec, consec_ok = consec + 1, 0
        else:
            consec, consec_ok = 0, consec_ok + 1

        if consec >= debounce:
            activa = True
        elif consec_ok >= limpias:
            activa = False
        salida.append(activa)

    return salida


# ============================================================================
#  METRICAS
# ============================================================================
def agrupar_rachas(ts, banderas):
    """Convierte una lista de bool en rachas (inicio, fin). Una alarma de 30 s
    es UN evento, no 30. Contar por muestra infla las falsas alarmas y da una
    tabla que no significa nada."""
    rachas, ini = [], None
    for i, b in enumerate(banderas):
        if b and ini is None:
            ini = ts[i]
        elif not b and ini is not None:
            rachas.append((ini, ts[i - 1]))
            ini = None
    if ini is not None:
        rachas.append((ini, ts[-1]))
    return rachas


def evaluar(ts, banderas, eventos):
    rachas = agrupar_rachas(ts, banderas)
    tol = timedelta(seconds=TOLERANCIA_S)

    detectados, perdidos = [], []
    for ini, fin, etq in eventos:
        if any(not (r_fin < ini - tol or r_ini > fin + tol) for r_ini, r_fin in rachas):
            detectados.append(etq)
        else:
            perdidos.append(etq)

    falsas = []
    for r_ini, r_fin in rachas:
        if not any(not (r_fin < ini - tol or r_ini > fin + tol)
                   for ini, fin, _ in eventos):
            falsas.append((r_ini, r_fin))

    vp, fn, fp = len(detectados), len(perdidos), len(falsas)
    precision = vp / (vp + fp) if (vp + fp) else 0.0
    recall = vp / (vp + fn) if (vp + fn) else 0.0
    f1 = 2 * precision * recall / (precision + recall) if (precision + recall) else 0.0
    return dict(vp=vp, fn=fn, fp=fp, precision=precision, recall=recall, f1=f1,
                rachas=len(rachas), detectados=detectados, perdidos=perdidos,
                falsas=falsas)


# ============================================================================
#  FUENTES DE DATOS
# ============================================================================
def serie_sintetica(minutos=20, semilla=42):
    """Reproduce el protocolo de prueba de la cabecera, con anomalias en
    posiciones conocidas, para validar el script sin hardware."""
    rnd = random.Random(semilla)
    t0 = datetime(2026, 11, 30, 20, 0, 0, tzinfo=timezone.utc)
    serie, eventos = [], []
    base = 72.0

    guion = [
        (0, 300, "reposo"),
        (300, 330, "taquicardia_por_ejercicio"),
        (330, 480, "recuperacion"),
        (480, 500, "dedo_retirado"),
        (500, 660, "reposo"),
        (660, 690, "apnea_voluntaria"),
        (690, 900, "reposo"),
        (900, 915, "artefacto_movimiento"),
        (915, minutos * 60, "reposo"),
    ]
    for ini, fin, etq in guion:
        if etq not in ("reposo", "recuperacion"):
            eventos.append((t0 + timedelta(seconds=ini),
                            t0 + timedelta(seconds=fin), etq))

    def tramo(s):
        for ini, fin, etq in guion:
            if ini <= s < fin:
                return etq, ini, fin
        return "reposo", 0, 1

    for s in range(minutos * 60):
        etq, ini, fin = tramo(s)
        ts = t0 + timedelta(seconds=s)
        bpm, sqi = base + rnd.gauss(0, 1.8), 90 + rnd.randint(-5, 8)

        if etq == "taquicardia_por_ejercicio":
            bpm = base + 60 * ((s - ini) / (fin - ini)) + rnd.gauss(0, 3)
        elif etq == "recuperacion":
            bpm = base + 58 * math.exp(-(s - ini) / 45.0) + rnd.gauss(0, 2.5)
        elif etq == "dedo_retirado":
            bpm, sqi = None, rnd.randint(0, 25)
        elif etq == "apnea_voluntaria":
            bpm = base - 20 + rnd.gauss(0, 2)
        elif etq == "artefacto_movimiento":
            bpm, sqi = base + rnd.gauss(0, 35), rnd.randint(10, 35)

        serie.append((ts, bpm, min(100, max(0, sqi))))

    return serie, eventos


def serie_influx(url, token, org, bucket, horas, grupo, dev):
    try:
        from influxdb_client import InfluxDBClient
    except ImportError:
        sys.exit("Falta el SDK: pip install influxdb-client")

    flux = f'''
from(bucket: "{bucket}")
  |> range(start: -{horas}h)
  |> filter(fn: (r) => r._measurement == "oximetro")
  |> filter(fn: (r) => r.grupo == "{grupo}" and r.dispositivo == "{dev}")
  |> filter(fn: (r) => r._field == "bpm" or r._field == "sqi")
  |> pivot(rowKey: ["_time"], columnKey: ["_field"], valueColumn: "_value")
  |> sort(columns: ["_time"])
'''
    with InfluxDBClient(url=url, token=token, org=org) as c:
        tablas = c.query_api().query(flux)
        serie = []
        for t in tablas:
            for r in t.records:
                serie.append((r["_time"],
                              r.values.get("bpm"),
                              int(r.values.get("sqi") or 0)))
    if not serie:
        sys.exit("InfluxDB no devolvio datos. Revisa bucket, measurement y tags.")
    return serie


def serie_csv(ruta):
    """Lee el CSV que el firmware escribe en la microSD.

    Cabecera esperada:
      ts,bpm,ibi_ms,sdnn_ms,pi,temp_c,ac_mv,dc_mv,sqi,dedo,anomalia,regla,z
    Los campos vacios son valores que el firmware no pudo medir (sin dedo),
    y se traducen a None para que el detector los trate como R4.
    """
    serie = []
    with open(ruta, newline="", encoding="utf-8") as f:
        for fila in csv.DictReader(f):
            try:
                ts = datetime.fromtimestamp(int(fila["ts"]), tz=timezone.utc)
            except (ValueError, KeyError):
                continue
            bpm = fila.get("bpm", "").strip()
            sqi = fila.get("sqi", "").strip()
            serie.append((ts,
                          float(bpm) if bpm else None,
                          int(float(sqi)) if sqi else 0))
    if not serie:
        sys.exit(f"{ruta} no tiene filas validas. Revisa la cabecera del CSV.")
    serie.sort(key=lambda r: r[0])
    return serie


def leer_eventos(ruta):
    eventos = []
    with open(ruta, newline="", encoding="utf-8") as f:
        for fila in csv.DictReader(f):
            eventos.append((
                datetime.fromisoformat(fila["inicio"].replace("Z", "+00:00")),
                datetime.fromisoformat(fila["fin"].replace("Z", "+00:00")),
                fila["etiqueta"],
            ))
    return eventos


# ============================================================================
#  INFORME
# ============================================================================
def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--sintetico", action="store_true",
                    help="autoprueba con datos simulados y anomalias conocidas")
    ap.add_argument("--influx", action="store_true", help="leer de InfluxDB")
    ap.add_argument("--csv", help="leer del CSV de la microSD")
    ap.add_argument("--eventos", help="CSV con el registro etiquetado a mano")
    ap.add_argument("--horas", type=int, default=1)
    ap.add_argument("--url", default="http://localhost:8086")
    ap.add_argument("--token", default="")
    ap.add_argument("--org", default="usc-iot")
    ap.add_argument("--bucket", default="sensores")
    ap.add_argument("--grupo", default="grupo05")
    ap.add_argument("--dev", default="oximetro01")
    ap.add_argument("--grafica", default="", help="ruta PNG de salida (opcional)")
    a = ap.parse_args()

    if a.sintetico:
        serie, eventos = serie_sintetica()
        print(">> Modo autoprueba: 20 min sintetizados, 4 anomalias inyectadas\n")
    elif a.csv:
        serie = serie_csv(a.csv)
        if not a.eventos:
            sys.exit("Para --csv hace falta --eventos con el registro etiquetado")
        eventos = leer_eventos(a.eventos)
        print(f">> Leidas {len(serie)} muestras de {a.csv}\n")
    elif a.influx:
        if not (a.token and a.org):
            sys.exit("Para --influx hace falta --token y --org")
        serie = serie_influx(a.url, a.token, a.org, a.bucket, a.horas, a.grupo, a.dev)
        if not a.eventos:
            sys.exit("Para --influx hace falta --eventos con el registro etiquetado")
        eventos = leer_eventos(a.eventos)
    else:
        ap.print_help()
        return 1

    ts = [p[0] for p in serie]
    validos = sum(1 for p in serie if p[1] is not None)

    print("=" * 78)
    print(" EVALUACION DEL DETECTOR DE ANOMALIAS")
    print("=" * 78)
    print(f" Muestras            : {len(serie)}  ({validos} con BPM valido)")
    print(f" Ventana temporal    : {ts[0].isoformat()}  ->  {ts[-1].isoformat()}")
    print(f" Eventos de referencia: {len(eventos)}")
    for ini, fin, etq in eventos:
        print(f"    {ini.strftime('%H:%M:%S')} - {fin.strftime('%H:%M:%S')}  {etq}")
    print(f"\n Parametros: ventana={VENTANA}  z>{Z_UMBRAL}  lambda={EWMA_LAMBDA}"
          f"  L={EWMA_L}  debounce={CONSECUTIVAS}  tolerancia={TOLERANCIA_S}s")

    metodos = [
        ("R1  umbral fijo 50-120 lpm",                 "R1",       1, 1),
        ("R2  z-score robusto (mediana/MAD)",          "R2",       1, 1),
        ("R3  carta EWMA",                             "R3",       1, 1),
        ("R2 o R3  crudo, sin histeresis",             "R2oR3",    1, 1),
        ("R2 o R3  + debounce 3 al encender",          "R2oR3",    CONSECUTIVAS, 1),
        ("R2 o R3  + debounce 3/3 (solo estadistico)", "R2oR3",    CONSECUTIVAS,
                                                                   CONSECUTIVAS_LIMPIAS),
        ("Firmware completo (R1+R2+R3+R4, 3/3) <-- ESP32", "firmware", CONSECUTIVAS,
                                                                   CONSECUTIVAS_LIMPIAS),
    ]

    print("\n" + "=" * 78)
    print(f" {'Metodo':<42}{'VP':>4}{'FN':>4}{'FA':>4}{'Prec':>8}{'Rec':>7}{'F1':>7}")
    print("-" * 78)

    resultados = {}
    for nombre, clave, deb, lim in metodos:
        banderas = detectar(serie, clave, deb, lim)
        m = evaluar(ts, banderas, eventos)
        resultados[nombre] = (m, banderas)
        print(f" {nombre:<42}{m['vp']:>4}{m['fn']:>4}{m['fp']:>4}"
              f"{m['precision']:>8.2f}{m['recall']:>7.2f}{m['f1']:>7.2f}")

    print("-" * 78)
    print(" VP = detecciones correctas   FN = anomalias no detectadas")
    print(" FA = falsas alarmas (rachas de alarma fuera de todo evento real)")
    print("=" * 78)

    clave_final = [k for k in resultados if "ESP32" in k][0]
    m, _ = resultados[clave_final]
    print("\n DETALLE DEL METODO IMPLEMENTADO EN EL FIRMWARE")
    print(f"   Detectadas        : {', '.join(m['detectados']) or 'ninguna'}")
    print(f"   No detectadas     : {', '.join(m['perdidos']) or 'ninguna'}")
    if m["falsas"]:
        print("   Falsas alarmas    :")
        for ini, fin in m["falsas"]:
            dur = (fin - ini).total_seconds()
            print(f"      {ini.strftime('%H:%M:%S')} ({dur:.0f} s)")
    else:
        print("   Falsas alarmas    : ninguna")

    if m["falsas"]:
        print("\n   REVISA EL ETIQUETADO antes de aceptar estas falsas alarmas:")
        print("   si caen justo despues de una maniobra, puede que no sean falsas.")
        print("   La recuperacion tras el ejercicio es parte de la anomalia")
        print("   fisiologica y dura hasta que la frecuencia vuelve a la linea")
        print("   base. Si tu eventos.csv solo marca los 30 s de sentadillas, el")
        print("   detector acierta y tu etiqueta se queda corta. Documenta el")
        print("   criterio que uses: es una decision de medicion, no un bug.")

    base, _ = resultados["R1  umbral fijo 50-120 lpm"]
    print("\n POR QUE NO BASTA UN UMBRAL FIJO (comparacion directa):")
    print(f"   R1 detecto {base['vp']}/{len(eventos)} eventos con {base['fp']} falsas alarmas")
    print(f"   El metodo del firmware detecto {m['vp']}/{len(eventos)} con {m['fp']} falsas alarmas")
    print("   Un umbral fijo no puede ver una anomalia CONTEXTUAL: 95 lpm esta")
    print("   dentro del rango 'normal', pero en alguien cuya linea base es 72")
    print("   lpm es una desviacion de mas de 3 sigma. El z-score robusto la ve")
    print("   porque compara contra la historia reciente DE ESE paciente, no")
    print("   contra una constante de la poblacion.")

    if a.grafica:
        try:
            import matplotlib
            matplotlib.use("Agg")
            import matplotlib.pyplot as plt

            _, banderas = resultados[clave_final]
            x = [p[0] for p in serie]
            y = [p[1] if p[1] is not None else float("nan") for p in serie]
            fig, ax = plt.subplots(figsize=(14, 5))
            ax.plot(x, y, lw=0.9, color="steelblue", label="BPM")
            for ini, fin, etq in eventos:
                ax.axvspan(ini, fin, color="orange", alpha=0.25)
                ax.annotate(etq, (ini, ax.get_ylim()[1]), fontsize=7, rotation=90,
                            va="top", ha="right")
            for ini, fin in agrupar_rachas(x, banderas):
                ax.axvspan(ini, fin, color="red", alpha=0.18)
            ax.axhline(BPM_TAQUI, ls="--", lw=0.8, color="gray")
            ax.axhline(BPM_BRADI, ls="--", lw=0.8, color="gray")
            ax.set_ylabel("Frecuencia cardiaca (lpm)")
            ax.set_title("Deteccion de anomalias: naranja = evento real, "
                         "rojo = alarma del detector", fontweight="bold")
            ax.legend(loc="upper right", fontsize=8)
            ax.grid(alpha=0.3)
            fig.tight_layout()
            fig.savefig(a.grafica, dpi=110)
            print(f"\n Grafica guardada en {a.grafica}")
        except ImportError:
            print("\n (matplotlib no disponible, se omite la grafica)")

    print()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
