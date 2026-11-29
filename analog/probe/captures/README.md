# Capturas IQ reales

| Fichero | Origen | Condiciones |
|---|---|---|
| `link_s0_fad76780.bin` | Mismo volcado y rango, 2026‑11‑29 16:40, **con enlace** a la Vista (`sync 1`, `DlFreq 2549` = 5735 MHz, `DlBw 4`, MCS 22, SINR 11). | **No es IQ temporal** (ver `../README.md`): espectro plano, envolvente casi constante, ráfagas cada ~4796 muestras. Se guarda como referencia. |
| `nolink_s0_fad76780.iq` | Goggles V2, firmware 10.05.20.64, modo DIY (`dji_wm150pro.json`). Volcado `s0` de la región `0xFAD40000` (512 KB), desde `0xFAD76780` hasta el final de la región (`0xFADC0000`). | 2026‑11‑29, sin enlace: la radio buscaba la Vista (`sync 0`, `DlFreq 0`). Solo ruido del receptor. |

Formato: pares I,Q intercalados, int16 little‑endian, 75 296 muestras complejas (301 184 bytes). La frecuencia de muestreo no está medida; ver `../README.md`.

Leer en Python:

```python
import struct
d = open('nolink_s0_fad76780.iq', 'rb').read()
v = struct.unpack('<%dh' % (len(d) // 2), d)
iq = [complex(v[2 * k], v[2 * k + 1]) for k in range(len(v) // 2)]
```
