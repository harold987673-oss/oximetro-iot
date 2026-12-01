#!/usr/bin/env python3
"""
Verificacion del algoritmo de DSP del firmware.

Porta a Python EXACTAMENTE la misma cadena que corre en el ESP32-C3
(seguidor de DC, Butterworth de 4to orden, envolvente adaptativa y detector
de picos con histeresis y periodo refractario) y la prueba contra una PPG
sintetica de frecuencia conocida, contaminada con:
  - un DC enorme (el 98-99 % de la senal, como en la realidad)
  - red electrica de 60 Hz
  - ruido blanco
  - deriva lenta de linea base (movimiento del dedo)

Si el error de BPM se mantiene por debajo de 1 lpm, el algoritmo del firmware
esta bien. Sirve como evidencia en el informe.

    python3 verificar_dsp.py
"""
import math
import random

FS = 100
FC_DC = 0.20
FC_LP = 4.0
TAU_ENV = 2.0
UMBRAL_PICO = 0.60
HISTERESIS = 0.15
REFRACTARIO_MS = 300
IBI_MIN_MS, IBI_MAX_MS = 300, 2000
AMP_MIN_MV = 8.0


class Biquad:
    """Identico a la estructura Biquad del firmware."""

    def __init__(self, fc, fs, q):
        w0 = 2 * math.pi * fc / fs
        cosw = math.cos(w0)
        alpha = math.sin(w0) / (2 * q)
        a0 = 1 + alpha
        self.b0 = ((1 - cosw) * 0.5) / a0
        self.b1 = (1 - cosw) / a0
        self.b2 = self.b0
        self.a1 = (-2 * cosw) / a0
        self.a2 = (1 - alpha) / a0
        self.z1 = self.z2 = 0.0

    def procesar(self, x):
        y = self.b0 * x + self.z1
        self.z1 = self.b1 * x - self.a1 * y + self.z2
        self.z2 = self.b2 * x - self.a2 * y
        return y


def mediana(v):
    s = sorted(v)
    return s[len(s) // 2]


def procesar(crudo_mv):
    """Devuelve (bpm_estimado_por_muestra, lista_de_IBI)."""
    lp1 = Biquad(FC_LP, FS, 0.54120)
    lp2 = Biquad(FC_LP, FS, 1.30656)
    alfa_dc = 1.0 - math.exp(-2 * math.pi * FC_DC / FS)
    decaimiento = 1.0 / (TAU_ENV * FS)
    refractario = (REFRACTARIO_MS * FS) // 1000

    dc = crudo_mv[0]
    env_max = env_min = 0.0
    por_encima = False
    pico_val = -1e9
    pico_pos = ultimo_pico = 0.0
    y0 = y1 = 0.0
    ibis, ibi_buf = [], []
    bpm_serie = []

    for n, x in enumerate(crudo_mv, start=1):
        dc += alfa_dc * (x - dc)
        ac = x - dc
        ppg = lp2.procesar(lp1.procesar(ac))

        env_max = ppg if ppg > env_max else env_max + (ppg - env_max) * decaimiento
        env_min = ppg if ppg < env_min else env_min + (ppg - env_min) * decaimiento
        amp = env_max - env_min

        if amp > AMP_MIN_MV:
            umbral = env_min + UMBRAL_PICO * amp
            rearme = umbral - HISTERESIS * amp
            if not por_encima and ppg > umbral:
                por_encima, pico_val, pico_pos = True, -1e9, 0.0
            elif por_encima:
                # Maximo local en y1, con interpolacion parabolica del vertice:
                # el pico verdadero casi nunca cae sobre una muestra.
                if y1 >= y0 and y1 > ppg and y1 > pico_val:
                    den = y0 - 2.0 * y1 + ppg
                    d = 0.5 * (y0 - ppg) / den if den != 0 else 0.0
                    d = max(-0.5, min(0.5, d))
                    pico_val, pico_pos = y1, (n - 1) + d
                if ppg < rearme:
                    por_encima = False
                    if pico_pos > 0 and pico_pos - ultimo_pico >= refractario:
                        if ultimo_pico != 0:
                            ibi = (pico_pos - ultimo_pico) * (1000.0 / FS)
                            if IBI_MIN_MS <= ibi <= IBI_MAX_MS:
                                ibi_buf.append(ibi)
                                ibi_buf = ibi_buf[-5:]
                                ibis.append(ibi)
                        ultimo_pico = pico_pos
        else:
            por_encima = False

        y0, y1 = y1, ppg

        bpm_serie.append(60000.0 / mediana(ibi_buf) if len(ibi_buf) >= 3 else None)

    return bpm_serie, ibis


def ppg_sintetica(bpm, segundos, dc_mv=1300.0, ac_mv=20.0,
                  red_mv=6.0, ruido_mv=1.5, deriva_mv=40.0, semilla=7):
    """PPG realista: subida sistolica rapida, muesca dicrota y bajada lenta."""
    rnd = random.Random(semilla)
    f = bpm / 60.0
    out = []
    for i in range(int(segundos * FS)):
        t = i / FS
        fase = (t * f) % 1.0
        # forma de onda: armonicos que imitan el pulso arterial
        pulso = (math.exp(-((fase - 0.15) ** 2) / 0.004)
                 + 0.35 * math.exp(-((fase - 0.38) ** 2) / 0.012)
                 - 0.10)
        v = dc_mv
        v += deriva_mv * math.sin(2 * math.pi * 0.05 * t)   # movimiento del dedo
        v += ac_mv * pulso
        v += red_mv * math.sin(2 * math.pi * 60.0 * t)      # red electrica
        v += rnd.gauss(0, ruido_mv)
        out.append(v)
    return out


def main():
    print("=" * 68)
    print(" Verificacion del DSP del firmware del oximetro")
    print(f" fs={FS} Hz   DC={FC_DC} Hz   LP={FC_LP} Hz (Butterworth 4to orden)")
    print("=" * 68)

    # Atenuacion teorica de la red electrica
    at = (60.0 / FC_LP) ** 4
    print(f"\nAtenuacion de 60 Hz por el filtro: {20*math.log10(at):.0f} dB "
          f"(factor {at:.0f}x)\n")

    print(f"{'BPM real':>9} {'BPM medido':>11} {'error':>7} {'latidos':>8} "
          f"{'IBI medio':>10} {'veredicto':>10}")
    print("-" * 68)

    fallos = 0
    for bpm_real in (45, 55, 60, 72, 85, 100, 120, 150, 180):
        crudo = ppg_sintetica(bpm_real, segundos=30)
        serie, ibis = procesar(crudo)
        validos = [b for b in serie[FS * 8:] if b is not None]   # tras estabilizar
        if not validos:
            print(f"{bpm_real:>9} {'sin deteccion':>11}")
            fallos += 1
            continue
        medido = mediana(validos)
        err = medido - bpm_real
        ibi_medio = sum(ibis) / len(ibis) if ibis else 0
        ok = abs(err) < 1.0
        fallos += 0 if ok else 1
        print(f"{bpm_real:>9} {medido:>11.2f} {err:>+7.2f} {len(ibis):>8} "
              f"{ibi_medio:>9.1f}ms {'OK' if ok else 'FALLA':>10}")

    # Caso sin dedo: no debe inventar latidos
    print("-" * 68)
    sin_dedo = ppg_sintetica(72, 20, ac_mv=0.0, ruido_mv=2.0)
    serie, ibis = procesar(sin_dedo)
    validos = [b for b in serie if b is not None]
    print(f"Sin dedo (AC=0, solo ruido): {len(validos)} muestras con BPM "
          f"-> {'OK, no inventa latidos' if len(validos) == 0 else 'FALLA: falsos positivos'}")
    if validos:
        fallos += 1

    # Caso senal muy debil: dedo frio, mala perfusion
    debil = ppg_sintetica(72, 30, ac_mv=11.0, ruido_mv=1.5)
    serie, _ = procesar(debil)
    validos = [b for b in serie[FS * 8:] if b is not None]
    if validos:
        m = mediana(validos)
        ok = abs(m - 72) < 2.0
        print(f"Senal debil (AC=11 mV, dedo frio): {m:.2f} lpm "
              f"-> {'OK' if ok else 'FALLA'}")
        fallos += 0 if ok else 1
    else:
        print("Senal debil: sin deteccion -> revisar AMP_MIN_MV")
        fallos += 1

    print("=" * 68)
    print(f"RESULTADO: {'TODAS LAS PRUEBAS PASAN' if fallos == 0 else f'{fallos} fallos'}")
    print("=" * 68)
    return 0 if fallos == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
