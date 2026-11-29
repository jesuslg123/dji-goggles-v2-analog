# Capturas IQ reales

| Fichero | Origen | Condiciones |
|---|---|---|
| `nolink_s0_fad76780.iq` | Goggles V2, firmware 10.05.20.64, modo DIY (`dji_wm150pro.json`). Volcado `s0` de la región `0xFAD40000` (512 KB), desde `0xFAD76780` hasta el final de la región (`0xFADC0000`). | 2026‑11‑29, sin enlace: la radio buscaba la Vista (`sync 0`, `DlFreq 0`). Solo ruido del receptor. |

Formato: pares I,Q intercalados, int16 little‑endian, 75 296 muestras complejas (301 184 bytes). La frecuencia de muestreo no está medida; ver `../README.md`.

Leer en Python:

```python
import struct
d = open('nolink_s0_fad76780.iq', 'rb').read()
v = struct.unpack('<%dh' % (len(d) // 2), d)
iq = [complex(v[2 * k], v[2 * k + 1]) for k in range(len(v) // 2)]
```
