# Análisis de referencias Goggles 3 (`OpenDJI-Analog` y `fuck-visor`) y configuración RF en Goggles V2

Fecha: **2026‑12‑09**  
Repositorios clonados y conservados localmente (excluidos de git vía `.gitignore`):
- `refs/OpenDJI-Analog/` — espejo de `https://github.com/0x796935/OpenDJI-Analog` (verificado idéntico al árbol activo `https://codeberg.org/yi5/OpenG3` @ `d6d7075`, `v8.0`).
- `refs/fuck-visor/` — clon de `https://github.com/mojavemesa-lgtm/fuck-visor`.

Capturas y pruebas forenses reales de esta sesión conservadas en:
- `analog/probe/captures/` (314 volcados vivos de DTCM X1643 `0xF8000000` e IQ `0xFAD76780`).
- `scratch/slot_A.iq`, `scratch/slot_B.iq`, `scratch/slot_C.iq` (los 3 estados reales del AGC del X1643 capturados en vivo con el dron **BetaFPV AIR65** NTSC en R1 5658 MHz) y `scratch/test_neon_slots.c`.

---

## 1. Comparativa arquitectónica: DJI Goggles 3 vs DJI Goggles V2

| Aspecto | DJI Goggles 3 (`ZV902` — `OpenDJI-Analog` / `fuck-visor`) | DJI Goggles V2 (`WM170/WM150` — este proyecto) |
|---|---|---|
| **AP Linux** | Dual/Quad ARM64 moderno + GPU/display | **1 solo núcleo ARMv7 Cortex‑A7** (`Linux 4.9.130-rt125`), NEON 64‑bit + `SDIV` |
| **Chip SDR / Banda base** | **Sparrow2 (`2ca3:1020`)** externo al AP, conectado por **USB 3.0 interno** | **Pigeon integrado en el SoC**: Cortex‑R7 + CEVA‑X1643 + 2× CEVA‑XC4500 sobre el mismo bus AXI |
| **Arranque y seguridad SDR** | BootROM USB (`2ca3:0040`) reiniciable por GPIO + bootloader LK interactivo **sin bloqueo de carga en RAM volátil** (`s2_ap_hook.c` en Cortex‑M7) | `cp.img` **firmado (PRAK)** cargado al arrancar + controlador **TrustZone `f0480000.tzasc`** protegiendo DDR del CP (`0x10000000..0x118FEFFF`); **prohibido parchear código de radio** |
| **Transporte IQ → Linux** | Bulk USB 3.0 limitado a **~27,5 MB/s** (`15,36 Msps` o ráfagas recortadas) | Acceso AXI directo con `ioremap_cache` a SRAM `0xFAD76780` a **`388,1 MB/s`** (**14× más rápido** que el USB 3.0 de G3), `30,72 Msps` continuos |
| **Control oficial de canal RX** | Requiere comandos propietarios a L1C2 (`s2_ap_hook.c`) sobre USB | Vía oficial limpia **`SET_VT_CONFIG_INFO` (`SILENT_IND=1` + `FREQ=nf`)** vía `dji_mb_ctrl` (`5270–5924 MHz`, TX apagado) |

---

## 2. Por qué `fuck-visor` fracasó y cómo lo resolvió `OpenDJI-Analog v8.0`

### 2.1 Diagnóstico de `refs/fuck-visor`
El propio repositorio documenta tres bloqueos graves (`notes/rolling-live-vs-replay.md`, `notes/research/rx-gain-control.md`):
1. **Solo ~9–10 FPS y cuelgues DMA/USB a los 2–4 minutos:** usaba capturas por bloques discretos sin enganchar el flujo RX continuo del controlador L1C2.
2. **«Tercio muerto» (`507 ms` de silencio cada `~1,5 s`):** la máquina de búsqueda del módem Sparrow2 apagaba o cambiaba la cadena RX durante un tercio del ciclo de búsqueda.
3. **Sin control real de ganancia RFIC ni prueba con cámara real:** nunca localizó las plantillas SPI de ganancia del transceptor (`0x217c` / `0x25xx`) y solo probó tonos/barras generados por armónicos de un ESP32‑S3, sin enfrentarse a una cámara CMOS FPV real con excursión FM completa + subportadora de color + OSD.

### 2.2 Claves de `refs/OpenDJI-Analog` (`OpenG3 v8.0`)
En Goggles 3, `OpenDJI-Analog` puede cargar un *hook* C en la RAM volátil del Cortex‑M7 de Sparrow2 (`sdr/s2_ap_hook.c`) porque el BootROM/LK de Sparrow2 acepta carga por USB:
- **Lado radio (exclusivo de Sparrow2, no aplicable ni necesario en V2):** fuerza recepción continua L1C2 y parchea las plantillas SPI del RFIC (`0x217c`, `0x25xx`) usando la LUT de 17 palabras en `0x73002e34`.
- **Lado DSP de vídeo (`sdr/fm_cvbs_demod.c`, 100 % trasladable y mejorable en Linux NEON para V2):**
  1. **Separador de sincronismos con LPF dedicado ~500 kHz** (estilo LM1881) para que la subportadora de color (`3,58 / 4,43 MHz`) y el ruido FM nunca disparen falsos flancos HSYNC.
  2. **Despiker de *clicks* FM por mediana de 3 muestras con umbral de *outlier*** (elimina «chispas» blancas/negras cerca del umbral FM sin emborronar bordes de OSD).
  3. **Separación Y/C por filtro notch/peine en la subportadora** para eliminar el *dot‑crawl* diagonal antes de escalar luma.
  4. **PLL de *colorburst* referenciado a reloj de muestra continuo** + detección PAL *swinging‑burst* (`±135°`) con peine 1H + *Automatic Color Control* (ACC).
  5. ***Color killer* por coherencia vectorial inter‑línea** (`|E[B]| / E[|B|]`), evitando nieve coloreada cuando la cámara es B/N o el canal está sin señal.

---

## 3. Investigación profunda de la radio Goggles V2: ¿podemos o necesitamos reconfigurar el AGC del X1643?

Respetando estrictamente la regla de **no parchear ni ejecutar código en `cp.img` / Cortex‑R7 / CEVA** y **no tocar regiones protegidas por TZASC**, auditamos `cp_X164a.bin`, `cp_RFNVa.bin`, `cp_RTOSa.bin` y los 314 volcados reales de DTCM `0xF8000000`:

### 3.1 Hallazgos forenses confirmados `[C]` en los binarios y SRAM de V2
1. **Tablas exactas de ganancia AGC del CEVA‑X1643 localizadas en `cp_X164a.bin` `[C]`:**
   - **`0x11610C74`** (banda 2,4 GHz, ≥ 58 entradas × 8 B) y **`0x11610E4C`** (banda 5,8 GHz, ≥ 58 entradas × 8 B): cada entrada es `int16[4] = {gain_dB (-46..+27), lna_idx (0..3), tia_idx (0..2), pga_idx}`, seguida en **`0x11611060`** por una tabla auxiliar de *stride* 6 B.
   - Estas tablas residen en la sección `.data` DDR del X1643 (`0x11604E40..0x1164A840`), dentro del rango **`0x10000000..0x118FEFFF` protegido por `f0480000.tzasc`** (inaccesible desde Linux `/dev/fmem`).
2. **Estructura de `cp_RFNVa.bin` (`0x0000..0x5FFF`) `[C]`:**
   - Usa exactamente la misma convención de tablas `int8` firmadas con centinela **`0x9c` (`-100` = entrada deshabilitada)** que `pwr.bin` en Sparrow2 (Goggles 3).
3. **Descriptores vivos de captura IQ y estado AGC en DTCM Non‑Secure del X1643 (`0xF8000000`) `[C]`:**
   - **`0xF800E4C0`** (espejado en `+0x1820`, `+0x1840`, `+0xC0C4`): descriptor hardware vivo de la captura ICS `{start_ptr, end_ptr = 0xFADD0780, nf, gain[0..1]}`, donde `start_ptr` rota exactamente cada `1,000 ms` por los 3 slots: `0xFAD76780 → 0xFAD94780 → 0xFADB2780`.
   - **`0xF8004220..0x4284`**: estado vivo del lazo AGC con potencia IQ medida por antena (`+0x4238..0x425C`) y ganancias aplicadas `g[0..3]` (`+0x4268..0x4270`).
   - **`0xF8009F10..0x9F2C`**: índices activos del AGC y punteros `0x0B52B118` / `0x0B52B1D0` hacia `nvram_uncal_share` (`0x0B52A000`, Non‑Secure).
4. **Inexistencia de comando TLV oficial de ganancia fija en `SILENT_IND=1` `[C]`:**
   - En `cp_RTOSa.bin` (`0x10050ff0` → `0x10050c80` → `0x10041114`), la ruta de gafas (`ctx[1] != 0`) con `SILENT_IND=1` envía al X1643 únicamente un mensaje interno **tipo 9** de un solo campo (`nf | 0xB0000000`), ignorando tags de ancho de banda o ganancia manual; y los modos AMT con parámetros RF (`0x60C`) o bien exigen unidad de aire (`ctx[1] == 0`) o bien conllevan campos desconocidos (`0x605`/`0x607` con `0x7FFF, 1`) con riesgo de transmisión.

### 3.2 El descubrimiento decisivo en vivo (`slot_A.iq`, `slot_B.iq`, `slot_C.iq`): ¡NO hace falta tocar el AGC de la radio! `[C]`
Al capturar y analizar muestra a muestra los **3 estados reales de ganancia** por los que cicla el X1643 frente al AIR65 en R1 (`5658 MHz`):

| Estado AGC X1643 | `IQ RMS` (30,72 Msps) | Salida `fm_neon_demod` (`10,24 Msps`) | `gaps (-32768)` | `min / max` FM | Correlación 1H (`AC_1H`) | Subportadora `3,5795 MHz` (*colorburst*) |
|---|---:|---:|---:|---:|---:|---:|
| **Estado A** (`slot_A.iq`) | `4218,0` | `10 240` muestras | **`0`** | `-3865 / +3734` | `0,379` | **40 IRE p‑p (`0,188`)** |
| **Estado B** (`slot_B.iq`) | `114,3` (−31 dB) | `10 240` muestras | **`0`** | `-4330 / +2329` | `0,304` | **40 IRE p‑p (`0,209`, `+34,8 Hz`)** |
| **Estado C** (`slot_C.iq`) | `8,74` (−54 dB) | `10 240` muestras | **`0`** | `-4317 / +3751` | `0,335` | **40 IRE p‑p (`0,201`)** |

**Conclusiones fundamentales `[C]`:**
1. **El Estado C (`IQ RMS ≈ 8,7`) NO es un corte de RF ni silencio:** contiene exactamente la misma portadora FM de vídeo y el mismo *colorburst* NTSC de 40 IRE que los estados A y B, simplemente atenuados 54 dB en amplitud IQ lineal. Como la información está en la **fase instantánea** (`atan2(im, re)`), un discriminador FM con **prefiltro IQ `[1, 2, 1]/4` a 30,72 Msps** (+3 dB de C/N antes del producto conjugado no lineal) + **escalado por exponente de bloque (`__builtin_clz`)** + **despiker de mediana** recupera vídeo continuo con niveles `tip`/`blank` **invariantes en menos de ±5 % a lo largo de los 54 dB de salto del AGC**, sin necesidad alguna de parchear el X1643.
2. **La causa real de los `164` *relocks* y bandas rotas en `n1.raw` eran dos bugs de nuestro propio pipeline:**
   - El antiguo `analog_neon.c` emitía **`5 025` falsos huecos de 1 muestra (`CVBS_GAP_SAMPLE = -32768`)** cuando un vector puntual caía bajo `FM_TINY` o en una frontera de salto de ganancia, haciendo que `line_in_gap()` descartase **`2 041` líneas válidas (4,5 % del vídeo)**. Ahora las muestras degeneradas o saltos `≥ 18 dB` mantienen `last_ang` sin emitir falsos `-32768`.
   - En `cvbs_decoder.c`, `on_rise` permitía re‑enganchar la fase horizontal en mitad de un campo con solo `cand_cnt >= 2` (`RELOCK_EDGES`), dejando que cajas oscuras del OSD o bordes verticales de la escena secuestrasen el HSYNC. Al exigir `coast_cnt >= 8` y `cand_cnt >= 6`, más el LPF de sincronismo de ~550 kHz, los *relocks* sobre la misma captura real `n1.raw` cayeron de **`164` a `2`** y se recuperaron `+1 969` líneas limpias.
3. **La pausa periódica de `3,200 ms` del X1643 es coherente en fase horizontal a `±0,05 µs` (`51,000` / `52,000` líneas NTSC) `[C]`:**
   - El *flywheel* horizontal la atraviesa sin perder el enganche (`lock_losses = 0`), y añadimos **`pll_rephase = 1`** tras cada pausa/relock para que el PLL de *colorburst* enganche la nueva fase de subportadora en **0 líneas** (eliminando las bandas arcoíris de 15 líneas tras cada pausa).
4. **Por qué `analog_view` en vivo se veía peor que `fm_offline` sobre el mismo `/dev/analog_fm` `[C]`:**
   - `analog_view.c` forzaba `g_fm_render_div ^= 1` (`skip_render = 1` en campos alternos, bajando a 25/30 FPS) y descartaba la mitad de las filas (`y + parity`), lo que **cortaba la mitad de los trazos horizontales de 1 línea del chip OSD Betaflight (`AT7456E`/MAX7456)** y dejaba las 51 líneas de cada pausa de `3,2 ms` con píxeles viejos de `33–67 ms` en lugar de `< 16,7 ms`. Corregido para renderizar a **50/60 Hz completos** con copia directa NV12 (`Y` + `CbCr`), idéntica 1:1 a `fm_offline`.

---

## 4. Mejoras implementadas en el pipeline Linux NEON (`10,24 Msps` + Color PAL/NTSC NV12)

1. **`analog/kmod/analog_neon.c` + `analog/kmod/analog_dma.c` (`10,24 Msps` `FM_DECIM=3` y `7,68 Msps` `FM_DECIM=4`):**
   - Estado y *scratch* movidos fuera de la pila de kernel de 8 KB (`g_fm_dem` en `.bss`: marco de pila reducido de `1 108 B` a **`124 B`**).
   - Eliminados los **26 *spills* de registros NEON a pila y 18 *stalls* `vmov.16`** por iteración del FIR de 12 taps (`W_LO`/`W_HI` empaquetados en `d`‑registers con `vmlal_lane_s16`, verificado con `arm-none-eabi-objdump -d`).
   - Prefiltro complejo `[1, 2, 1]/4` (`vrhadd_s16`) a `30,72 Msps`, supresión de saltos de ganancia LNA `≥ 18 dB`, despiker continuo de mediana de 3 taps (`FM_CLICK_THR = 3800`) y consulta dinámica de `fs_hz` por `pread64(..., ANALOG_FM_INFO_OFFSET = 0x7FFF0000LL)`.
2. **`analog/src/cvbs_decoder.c` + `analog/include/cvbs_decoder.h`:**
   - Separador de sincronismos con LPF dedicado ~550 kHz + compensación exacta del retardo de paso (`sync_delay_q8`), *fast‑path* NEON de 8 muestras en vídeo activo y inmunidad a micro‑huecos.
   - **Separador Y/C trigonométrico exacto de 3 taps con cero (`-∞ dB`) en `f_sc`** (`a + 2·b·cos(m·ω_sc) = 0`, `a + 2·b = 1`, coeficientes 100 % positivos) + *peaking* HF suave de luminancia para máxima nitidez de OSD.
   - **Demodulador de color PAL/NTSC a tasa nativa** (evitando el *aliasing* de `2·f_sc` al remuestrear las 360 columnas UV) + cascada *boxcar* `8×4` de **fase cero exacta (`>> 5`, retardo `0,000` muestras)** + PLL de *colorburst* con *rephase* instantáneo tras pausa, seguimiento de deriva de cristal (ppm), peine 1H PAL (`±135°`), ACC y *color killer* por coherencia (`8/8` barras SMPTE/EBU exactas con `max_err = 7 LSB` en `make -C analog test`).
3. **`analog/view/analog_view.c`:**
   - Consulta automática de `fs_hz` desde `/dev/analog_fm`, presentación completa a **50/60 FPS** y copia de ambos planos **NV12 (`DUSS_PIXFMT_YUV8_SP420_YUV = 2`: `Y` + `CbCr`)** con neutralización UV bajo el banner Mini‑OSD y restauración garantizada `SILENT_IND=0` al salir con Back (`0xC8/0xC9/0xCB/0xCC`).
