# Capturas IQ reales

| Fichero | Origen | Condiciones |
|---|---|---|
| `link_s0_fad76780.bin` | Mismo volcado y rango, 2026‑11‑29 16:40, **con enlace** a la Vista (`sync 1`, `DlFreq 2549` = 5735 MHz, `DlBw 4`, MCS 22, SINR 11). | **No es IQ temporal** (ver `../README.md`): espectro plano, envolvente casi constante, ráfagas cada ~4796 muestras. Se guarda como referencia. |
| `vtx1_s2_fad76780.iq` | Mismo rango, volcado `s2` de 4, 2026‑11‑29 ~16:58. Vista apagada, VTX analógico encendido (frecuencia sin anotar). La radio seguía en 5735 MHz con `sync 1` congelado (SINR −6, MCS 0). | IQ temporal filtrado otra vez. Ráfagas de señal de banda ancha (RMS ~450, env 3,85) sobre ruido; **sin periodicidad de vídeo** tras demodular FM. No parece el VTX. |
| `vtx_r3_s4_fad76780.iq` | Mismo rango, volcado `s4` de 6, 2026‑11‑29 ~17:05. Vista apagada, VTX en Raceband R3 (5732 MHz nominal). Radio fija en 5735 MHz (`sync 1` congelado). | Casi solo ruido (RMS ~137). Línea estrecha y débil en −0,1543 fs (+5,6 dB sobre la referencia), presente en 2 de 6 volcados. No confirmada como el VTX. |
| `vtx_r3_highpower_s0_fad76780.bin` | Mismo rango, volcado `s0` de 6, 2026‑11‑29 16:54. VTX en R3 a potencia normal, radio fija en 5735 MHz (`sync 1`, `dschNum 1`, `dschErr 1`). | Primeros 22 KB vivos pero casi a cero (RMS ~2 LSB, ruido filtrado); el resto **estático** e impulsivo (env 92). No contiene el FM. |
| `vtx_off_control_s0_fad76780.iq` | Mismo rango, 2026‑11‑29 ~16:57. Control: el dron (VTX) se había quedado sin batería. Radio en 5735 MHz, `sync 1` congelado. | Todo el búfer vivo, ruido filtrado a RMS ~31. |
| `vtx_r3_frozen_s0_fad76780.iq` | Mismo rango, 2026‑11‑29 ~16:59. Dron otra vez encendido, VTX en R3 a potencia normal. | Primeros ~20 KB vivos a RMS ~2; desde +24 KB, **captura congelada con vídeo FM**: periodo de línea 1951,2 muestras. Imagen de las líneas: `vtx_r3_frozen_lines.png`. |
| `vtx_a7_s0_fad76780.iq` | Mismo rango, 2026‑11‑29. VTX en **A7 (5745 MHz)**, radio en 5735 MHz (`sync 1` congelado). | Búfer entero vivo, ganancia normal (RMS ~140). Línea estrecha en **+0,252 fs** (+15 dB) y pico en DC; envolvente de ruido (2,14); sin periodicidad de línea; `analog_rx` no engancha. |
| `vtx_f6_s0_fad76780.iq` + `vtx_f6_s0_rfcfg_f8000000.bin` | 2026‑11‑29, VTX en **Fatshark F6 (5840 MHz)**. Volcados IQ y registros RF juntos. | Registros: **1920 kHz, bw 0 (1,4 MHz), 5766 MHz, ganancia −10**. IQ: tramo vivo a RMS ~3 y resto congelado gaussiano (env 2,12), sin estructura de línea. Ese estado (1,4 MHz, 5766 MHz, ganancia −10) **también ocurre sin VTX** en la línea base P0. |
| `search_s0_rfcfg_f8000000.bin` | Región `0xF8000000` en búsqueda (log congelado en 5735), justo antes de F6. | Registros: 30720 kHz, bw 4, **5839 MHz**, ganancia 58–60. |
| `nolink_s0_fad76780.iq` | Goggles V2, firmware 10.05.20.64, modo DIY (`dji_wm150pro.json`). Volcado `s0` de la región `0xFAD40000` (512 KB), desde `0xFAD76780` hasta el final de la región (`0xFADC0000`). | 2026‑11‑29, sin enlace: la radio buscaba la Vista (`sync 0`, `DlFreq 0`). Solo ruido del receptor. |

Formato: pares I,Q intercalados, int16 little‑endian, 75 296 muestras complejas (301 184 bytes). La frecuencia de muestreo no está medida; ver `../README.md`.

Leer en Python:

```python
import struct
d = open('nolink_s0_fad76780.iq', 'rb').read()
v = struct.unpack('<%dh' % (len(d) // 2), d)
iq = [complex(v[2 * k], v[2 * k + 1]) for k in range(len(v) // 2)]
```


## Líneas base y bucles grandes

| Directorio / fichero | Qué es |
|---|---|
| `p0.tar.xz.part-aa`, `p0.tar.xz.part-ab` (27,0 + 23,8 MB), **en la release `v0.1.0` de GitHub, no en git**; descárgalos a esta carpeta | P0, 2026‑12‑02: 1500 ficheros (176 MiB) de 300 volcados de `FFFC0000`, `F8000000` y `FAD40000` cada ~3,15 s con VTX y Vista apagados (`iqloop.sh 300 2`), comprimidos con xz. Extraer con `cat p0.tar.xz.part-* \| tar -xJ` desde esta carpeta: crea `p0/`, que git ignora |
| [`p0.sha256`](p0.sha256) | SHA‑256 de los 1500 ficheros ya extraídos (`cd p0 && shasum -a 256 -c ../p0.sha256`). El ciclo comprimir → partir → extraer se comprobó fichero a fichero |
| [`p0_summary.txt`](p0_summary.txt) | Salida de `benchsum.py p0 --ref-dir p0`: una línea por volcado y la referencia de ruido por frecuencia |
| [`p0b/`](p0b/) | P0b, 2026‑12‑02: 4473 muestras de 8 KB de `F8000000` (anillo RF) en 180 s (`hoploop.sh 180`): `times.txt`, `slices.bin.gz` (1 MB) y `hopsum.txt` con el resumen. `python3 hopsum.py captures/p0b` |