# Analógico en las Goggles V2: estado y próximos pasos

Resumen actualizado al **2026‑12‑09**. El **plan de implementación paso a paso** está en [plan-implementacion-analogico.md](plan-implementacion-analogico.md), la auditoría comparativa con Goggles 3 (`OpenDJI-Analog v8.0` y `fuck-visor`) y los hallazgos forenses del AGC X1643 están en [referencias-goggles3-opendji-visor.md](referencias-goggles3-opendji-visor.md), y el análisis previo en [sesion-2026-12-08-hallazgos-y-arquitectura.md](sesion-2026-12-08-hallazgos-y-arquitectura.md); el resto de evidencias está en [radio-rx-chain.md](radio-rx-chain.md), [radio-bench.md](radio-bench.md), [../analog/README.md](../analog/README.md) y [../analog/probe/README.md](../analog/probe/README.md).

Etiquetas: **[C]** confirmado (binario o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## 1. Qué sabemos

| Tema | Resultado | Certeza |
|---|---|---|
| Cadena de radio | PHY tipo LTE: Cortex‑R7 (control), CEVA X1643 (RF/AGC), 2 × CEVA XC4500 (sincronismo, FFT, demodulación) | [C] cadenas / [I] reparto |
| Formato IQ | int16 I/Q intercalados, filtro de canal de ~19 MHz (62 % de fs), muesca en DC | [C] hardware |
| Frecuencia de muestreo | 30,72 Msps | [I] alta confianza (tabla del firmware + periodo de línea NTSC medido) |
| Espectro | no reflejado (I/Q no cruzados) | [I] |
| Búfer IQ | `0xFAD76780` (≥ 294 KB), solo con IQ temporal en algunos estados; con enlace o señal DJI guarda datos procesados | [C] hardware |
| Registros RF | `0xF8000000`: frecuencia, ancho de banda, ganancia en vivo (`analog/probe/rfcfg.py`) | [C] |
| Búsqueda sin enlace | ciclo fijo de 3,07 s: 5 saltos de 0,33 s alternando **5745 / 5839 MHz** (20 MHz) + 1,40 s a **5766 MHz** en modo de 1,4 MHz | [C] hardware (P0b) |
| Tras perder el enlace | abandona el canal en ≤ 3 s | [C] hardware |
| Lectura de memoria y TZASC | `f0480000.tzasc` protege código DDR (`0x10420000` reinicia); son Non‑Secure `0x0B6DA000`, `0x11A00000`, `0x11F00000` y todo `0xF8000000..0xFAF00000` (4 MB SRAM banda base `0xFAB00000..0xFAF00000`) | [C] binario + hardware |
| Formato e imágenes DSP CEVA | Bloques de 32 B `(mem_type, size, dsp_addr)` en `cp_X164a/X450a/X451a.bin`; mapeo 1:1 hacia `0xFAD76780` y DDR; **ojo:** `0x11F00000` contiene `.data` de `XC4500 #1` (`0x11F84E40`), usar `0x0B6DA000` para buzón | [C] binario |
| Sintonía fija RX-only sin AMT | `SET_VT_CONFIG_INFO` con `SILENT_IND=1` (tag 10) + `FREQ=nf` (tag 1) por `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`): apaga TX, detiene búsqueda y acepta **5270–5924 MHz** (`nf` 2084–2738, todos los canales FPV) | [C] desensamblado |
| Escritura/lectura debug CP | `SDR_AP_CMD_SDR_DEBUG_READ/WRITE` (`cmd_set=3, cmd_id=6/7`, `DATA_WRITE_REQ` en R7 `0x1005204C`): escritura directa por `core` (0 = R7, >0 = DSP) | [C] desensamblado |
| Receptor `analog_rx` | FM + vídeo compuesto PAL/NTSC en C entero; funciona con señal sintética; **sin validar con señal real** | [C] |
| Captura real del VTX | 34 líneas NTSC en una captura congelada, pero con la excursión FM casi entera fuera de banda | [C] |
| Camino IQ a Linux en tiempo real | no existe con el firmware de serie (`/dev/fmem` ~6 MB/s frente a ~123 MB/s; búfer no continuo) | [C] medido |
| Modos AMT | trama Linux: magic `0x4D54`, `amt_id` `0x600`–`0x64F` reenviados a la radio por `/dev/dmi_msg_amt_cmd` | [C] |
| Fijar canal por AMT | `0x605` / `0x607` envían nf + ancho de banda a la capa física también en las gafas | [C] instrucciones / [S] que sintonice |
| Salida de imagen desde Linux | API `duss_hal_display_*` (`push_frame` a un plano, búferes ion). Probado: el interfaz tiene la pantalla en exclusiva; parándolo, `test_disp` reserva el plano de vídeo (1440 × 1520) pero `push_frame` falla (−1001). **Resuelto**: un mod dentro de `dji_gls_wm150` (método de msp-osd) muestra en las gafas un cuadro decodificado por `analog_rx` (`analog/view/`) | [C] hardware |
| Intercambio radio → Linux | La pantalla acepta NV12 720 × 576; Linux mapea la DDR del módem con `/dev/mem` y copia a ~54 MB/s (~8 ms por cuadro). Diseño: la radio escribe cuadros en un anillo en su DDR, el mod los copia al plano | [C] medidas / [S] diseño |
| Riesgo de `0x605`/`0x607` | el mensaje interno lleva campos `0x7FFF` y `1` de significado desconocido; **podrían activar transmisión** | [?] |

## 2. Decisión de objetivo y nueva arquitectura (2026‑12‑08)

- **Descartada la vía AV‑IN externa (Camino A):** aunque las V2 sí tienen el ADV7280M cableado al jack de 3,5 mm, el objetivo del proyecto es **volar un dron analógico usando únicamente la radio interna de 5,8 GHz, sin hardware externo y con mínima latencia**.
- **Descartado AMT `0x605` (Camino B antiguo):** reemplazado por la vía oficial y segura **`SILENT_IND=1` + `HDVT_SDR_CFG_ID_FREQ`** (`listen_brdcast` / modo Audience por `/dev/dmi_msg_local_cmd`), que apaga TX y fija cualquier canal entre 5270 y 5924 MHz **[C]**.
- **Nueva arquitectura objetivo de baja latencia** (detalle en [sesion-2026-12-08-hallazgos-y-arquitectura.md](sesion-2026-12-08-hallazgos-y-arquitectura.md)):
  1. **Sintonía a `f_VTX − 2 MHz` + traslación compleja y filtro IQ ÷2 antes del discriminador FM:** evita la muesca DC del DFE, mantiene las dos bandas laterales dentro de ±9,6 MHz, mejora ~3 dB el umbral FM y reduce a la mitad el coste de `atan2`.
  2. **Ejecución Thin‑DSP / Hot‑patch en RAM + Linux ARM NEON:** probar primero inyección en caliente en RAM (vía `DATA_WRITE_REQ` `cmd_set=3, cmd_id=7` o `/dev/fmem` sobre memoria Non‑Secure) con un micro‑stub que diezme 123 MB/s → **7,68 MB/s** en `0x0B6DA000`, resolviendo CVBS/OSD en Linux con NEON sin depender de compilador CEVA ni tocar `cp.img` en flash.
  3. **Decodificador CVBS de baja latencia por campo/línea (<5–8 ms):** soporte para cámaras CMOS FPV **240p/288p no entrelazadas** (que con el `good_fields == 3` actual darían 0 cuadros y disparo continuo de `auto_polarity`), sin esperar 2 campos completos (+33 ms) y con *free‑run* en cortes de RF.
  4. **Integración UX en caliente dentro del menú de `wm150_gls` (`wtfos`):** conmutar entre modo digital y analógico en <1 s sin reiniciar las gafas, corrigiendo los reinicios a los ~6 s causados por `/dev/watchdog` al lanzar el GUI manualmente y activando double‑buffering NV12 real.

## 2b. Progreso verificado en hardware y qué falta (2026‑12‑08)

### Completado y verificado [C]
- **Fase 1 — Sintonía fija RX‑only (`analog/probe/analog_tune.c`, `analog/include/dmi_cmd.h`, `analog/include/fpv_channels.h`):**
  - Confirmado que `/dev/dmi_msg_local_cmd` está abierto en exclusiva por `dji_hg_wm150` (`EBUSY`); el envío limpio sin reiniciar procesos ni tocar el watchdog se hace vía `dji_mb_ctrl` al host `0x0E00` (`cmd_set=0x09, cmd_id=0x0D`, `-a 0`).
  - Probado en vivo en las gafas con VTX en **R1 (`5658 MHz`, LO = `5656 MHz`, `nf = 2470`, `SILENT_IND = 1`)**: `rfcfg.py` confirma frecuencia clavada a 5656 MHz, `30720 kHz` (`bw = 4`), cero saltos de búsqueda y caída de ganancia AGC (`g = -36`).
  - Probado también cambio de canal en vivo (`analog_tune F1` → LO `5738 MHz`, `nf = 2552`).
- **Fase 2 — Anillo IQ (`analog/probe/phase2_iq_ring_probe.sh`, `analog/probe/ring_end.py`):**
  - Confirmado que el búfer IQ vivo en `0xFAD76780` continúa más allá de `0xFADC0000` y `0xFADC1780` (al menos hasta `0xFADC8000`, >334 KB).
  - **Límite de seguridad medido [C]:** leer `/dev/fmem` hasta `0xFAF00000` reinicia las gafas (hueco/región protegida entre `0xFADC8000` y `0xFAF00000`).
- **Fase 3 — Receptor `analog_rx` v2 baja latencia y decodificación real de OSD (`analog/src/analog_rx.c`, `analog/src/cvbs_decoder.c`, `analog/hal/target_config.h`):**
  - Corregido `ANALOG_MAILBOX_BASE` de `0x11F00000` a **`0x0B6DA000`** (evita pisar `.data` de `XC4500 #1`).
  - Añadido desplazamiento complejo NCO (`ddc_shift_hz`), filtro paso bajo IQ de media banda con diezmado ÷2 previo al discriminador (`iq_decim = 2`), taps FIR dedicados a 15,36 MHz, soporte de vídeo a `7,68 Msps`, modo `low_latency` con salida por campo y callback inmediato por línea (`on_line`), detección automática + *line‑doubling* de cámaras **240p/288p progresivas**, *free‑run* en microcortes RF y auto‑polaridad rápida por HSYNC.
  - Probado con capturas reales del VTX en R1 (`DDC_HZ=-1500000 IQ_DECIM=2`): 7 de 10 volcados engancharon (`tip ≈ -14200`, `blank ≈ -5100`, `fs ≈ 30,714 MHz`) y decodificaron con nitidez el OSD de Betaflight (`3.8V DE65PRO HOR`, `FLY 00:00`) guardado en [img/r1_osd_phase1.png](img/r1_osd_phase1.png).
  - Todos los tests de host (`make -C analog test`) y compilación cruzada ARMv7 (`sh analog/view/build.sh`) pasan en verde.

### Fase 5 y optimizaciones verificadas en hardware [C]
- **Integración nativa en el menú de las gafas (`analog/view/analog_view.c`, `analog/view/wtfos/analog-vrx.desktop`):**
  - Entrada dedicada **"Built-in AV"** en el menú principal de DJI vía `/opt/lib/libmenu_hook.so` + `/opt/share/applications/analog-vrx.desktop` (sin interferir con el menú normal ni con el AV‑IN externo).
  - En espera no reserva ningún plano de pantalla; al entrar en **"Built-in AV"** adquiere el plano 2 (conviviendo con `msp-osd` en el plano 6), usa *double‑buffering* NV12 (648 KB/búfer) con **ARM NEON** (`-mcpu=cortex-a7 -mfpu=neon -O3`) y toma control exclusivo de `/dev/input/event0` (`EVIOCGRAB`).
  - Mapa real de botones medido en `/proc/device-tree/gpio_keys` y verificado en vivo: **Arriba (`0xCE`) / Abajo (`0xCD`)** corto = canal `1..8`, largo (≥ 0,6 s) = banda `A/B/E/F/R/L`; **Izq (`0xCF`) / Der (`0xD0`)** libres para brillo; **Back (`0xC9`)** suelta `EVIOCGRAB`, libera el plano y ejecuta `analog_tune --restore` (`SILENT_IND=0`, TLV `0A 00 00`) para quitar el icono de ojo (Audience) y volver al modo digital normal.
  - Modo `snap` acelerado con lectura `pread64` en bloque único y pipeline ping‑pong de 2 hilos (sin `usleep`), mejorando notablemente el refresco pero limitado físicamente a ~6,6 MB/s por el acceso *Strongly-Ordered* desde Linux.
- **Experimento de ancho de banda en modo silencioso [C]:**
  - Probado `tag 4` (`HDVT_SDR_CFG_ID_BANDWIDTH`) con valores `0` y `1` junto con `SILENT_IND=1`: la búsqueda inicial (ICS) mantiene fijo `rate 30720 kHz, bw 4` (20 MHz).
  - 2026‑12‑08: repetido ya sintonizado, con la etiqueta 4 en el mismo TLV que la frecuencia (`analog_tune --bw N`, orden MODE, SILENT_IND=1, BANDWIDTH, FREQ) y valores `0..3`: el registro RF sigue en `rate 30720 kHz, bw 4` con todos; solo cambia la ganancia. Sin reinicios. La radio ignora esta etiqueta en modo silencioso; conseguir 15,36 Msps exigiría encontrar en `cp_RTOSa.bin` qué ruta aplica `E_HLC_SET_DEFINED_FREQ_BW`.

### Investigación: cómo leer `0xFAD76780` más rápido sin parchear la radio [C]
- **Diagnóstico (`analog/view/physmap.c` actualizado a `mmap64`):**
  - Corregido el desbordamiento de `off_t` de 32 bits (`0xFAD40000 > 2 GB`): `/dev/mem` mapea `0xFAD40000` directamente y mide **`6,6 MB/s`** tanto con `O_SYNC` como sin `O_SYNC` (frente a **54 MB/s** en la DDR `0x0B6DA000`). El kernel Linux ARM mapea toda dirección `>= high_memory` como *Strongly-Ordered*, desactivando las ráfagas AXI y el *pipelining*.
- **Hardware Linux disponible en las gafas [C]:**
  - Kernel `Linux 4.9.130-rt125-647248-g7084ccf23c3c #1 SMP PREEMPT armv7l` (`vermagic=4.9.130-rt125-647248-g7084ccf23c3c SMP preempt mod_unload ARMv7 p2v8`), con **módulos `.ko` cargables sin firma** y 1 núcleo Cortex‑A7 (`cpu0`).
  - Controlador DMA hardware **Synopsys DesignWare AXI‑DMA (`dw_axi_dmac` en `f040c000.dmac0`)** ya activo en Linux (`/sys/class/dma/dma0chan0..7`), con **6 canales libres (`dma0chan2..dma0chan7`, `in_use=0`)**.
- **Siguiente experimento sin tocar el firmware de radio:**
  - Compilar un pequeño módulo de kernel Linux (`analog_dma.ko`) para medir el caudal real leyendo `0xFAD76780` mediante:
    1. **`dmaengine` `DMA_MEMCPY`** sobre `dma0chan2` (ráfagas AXI hardware con 0 % de CPU).
    2. **`ioremap_wc()`** (Write‑Combine / Normal Non‑Cacheable en lugar de *Strongly-Ordered*) para habilitar ráfagas AXI de 64 bytes desde el Cortex‑A7.
  - Si `dw_axi_dmac` supera los **123 MB/s**, Linux podría leer el anillo IQ en continuo a 60 fps reales sin modificar nada en la radio; incluso a 40–80 MB/s multiplicaría 6×–12× la tasa de captura con 0 % de CPU en la lectura.

### Qué falta para vídeo continuo en vivo (60/50 fps)
1. **Aceleración de captura IQ → Linux (DMA Linux o Fase 4):** bien mediante el experimento de **DesignWare AXI‑DMA (`dw_axi_dmac`) / `ioremap_wc`** en un módulo `.ko` de Linux (sin parchear la radio), o bien mediante el productor *freestanding* [r7_fm_bridge.c](../analog/hal/r7_fm_bridge.c) escribiendo `video_ring_t` (7,68 MB/s) en `0x0B6DA000` (el visor `analog_view` ya está listo en modo `vring:0B6DA000`).

## 2c. Estado actual del pipeline continuo 100 % Linux AP (2026‑12‑08, rama `analog-dsp` @ `1384b10`)

Sin parchear `cp.img` ni ejecutar código en Cortex‑R7/CEVA, ya funciona de extremo a extremo la recepción analógica nativa 5,8 GHz desde **"Built‑in AV"** en el menú superior:

### Logros verificados en hardware [C]
- **Geometría exacta del anillo IQ hardware (`analog/probe/ring_period.c`):** `0xFAD76780..0xFADD0780` = **`368,640 B` (`0x5A000`, `3 × 1,000 ms`)** a `30,72 Msps × 4 B`.
- **Módulo de kernel `analog_dma.ko` (`analog/kmod/analog_dma.c`):**
  - `ioremap_cache` + `v7_flush_kern_dcache_area` alcanza **`388,1 MB/s`** en kernel (**`196,4 MB/s`** en `/dev/analog_iq` vía `arm_copy_to_user` con bracketing DACR `CONFIG_CPU_SW_DOMAIN_PAN`, 30× más rápido que `/dev/fmem`).
  - `kthread` `SCHED_FIFO 70` sigue los 3 slots de `1,000 ms` con `usleep_range`, demodula FM en kernel con SIMD ARMv7 de 1 ciclo (`SHADD16` + `SMUAD` + `SMUSDX`) + `fast_atan2_q14` con `SDIV` hardware (inmune a saltos de AGC) y publica en un anillo FM continuo (`/dev/analog_fm`) de `64 ms` a **`5,12 Msps` (`FM_DECIM=6`, `10,24 MB/s`)**.
  - **Pausas periódicas de la radio (`~3 ms` cada `~20 ms`) [C]:** el hardware deja de escribir el último slot ~150 µs antes de cada pausa (dejando muestras de hace 3 ms con desfase `-30` muestras). Se blanquean las últimas `200 µs` (`FM_PAUSE_TAIL_BLANK`) con `CVBS_GAP_SAMPLE (-32768)`, se rellena la pausa hasta `16 ms` (`FM_GAP_NS=18 ms`) y se vigilan los 3 slots al reiniciar (fix `cur==0`). En captura continua de 3,0 s (`docs/img/r1_3s_50fps.gif`): **148/149 campos dentro de ±1 px vertical y 149/149 dentro de ±1 px horizontal (`lock_losses=0`, `false_vs=0`)**.
  - **Squelch por potencia IQ en origen (`mag < [128, 512]`):** enmascara caídas muertas del LNA (`IQ RMS = 2..10`) antes de `atan2`.
- **Visor `analog_view` (`analog/view/analog_view.c`) y decodificador CVBS (`analog/src/cvbs_decoder.c`):**
  - Hilos separados decode (`nice -12`) y present (`nice -4`), 3 buffers ION NV12, render NEON rápido y presentación a **1 paridad (`25 FPS` PAL / `30 FPS` NTSC)** para evitar overruns del anillo en el único núcleo Cortex‑A7 (`rate=10,24/10,24 MB/s`, `dropped=0`, `skipped=0`, `losses=0`).
  - Autodetección PAL/NTSC por periodo crudo de VSYNC pre‑puerta (`raw_vs_period`), preservando niveles `tip/blank/thr` al conmutar; offset LO por defecto **`0 MHz`** (`analog/probe/analog_tune.c`) para evitar *phase‑wrap* en cámaras luminosas reales (verificado con dron AIR65 NTSC y dron PAL).

### Por qué la calidad aún es mala comparada con unas gafas analógicas dedicadas (cuellos de botella abiertos)
1. **Inestabilidad del AGC del X1643 (`analog/probe/agc_sweep.c`) [C]:** en modo `SILENT_IND=1`, el AGC conmuta el LNA ~30 dB y desploma el `IQ RMS` de `~3200` a `2–6` durante **`30–65 ms` el 24–39 % del tiempo** en todos los offsets probados (`-6..+10 MHz`). Esto congela zonas del cuadro, provoca parpadeos y limita drásticamente la fluidez en movimiento.
2. **Pausa de captura de la radio (`3 ms` cada `20 ms`) [C]:** ~15 % del vídeo nunca se captura en `0xFAD76780` (debe interpolarse/congelarse desde el campo anterior).
3. **Techo de CPU de 1 solo núcleo Cortex‑A7 [C]:** a `7,68 Msps` (`FM_DECIM=4`) la CPU se satura (`skipped > 0`, overruns); a `5,12 Msps` (`FM_DECIM=6`) no hay overruns pero solo quedan ~270 muestras activas/línea, se pierde nitidez en OSD/escena fina y la subportadora de color (`3,58 / 4,43 MHz`) hace aliasing (tramado diagonal).
4. **Sin decodificación de color ni filtros de vídeo:** solo luminancia (blanco y negro), sin filtro notch/peine de croma ni de‑énfasis FM, y en cámaras reales luminosas (AIR65 NTSC) aún aparecen `relocks` residuales (~20–40/s en vivo) y líneas sueltas degradadas.
5. **Vías pendientes de investigar (sin romper firma de `cp.img`):**
   - Comprobar si existen comandos oficiales/fábrica (`dji_hg_wm150`, `sdrs_log_cmd`, `amt_test_cmd`, tags TLV adicionales de `SET_VT_CONFIG_INFO`) que desactiven el AGC o la pausa de 3 ms en RX‑only, o si hay una segunda cadena RX / búfer IQ alternativo en `0xFAB00000..0xFADD1000`.
   - Optimizar el demodulador en kernel (NEON en kernel con `kernel_neon_begin()` o `dw_axi_dmac` para liberar CPU de lectura SRAM) para poder subir a `7,68–15,36 Msps` con filtrado paso‑bajo / notch de croma + de‑énfasis + decodificación de color PAL/NTSC.
   - Analizar por qué en vivo `analog_view` tiene más `relocks` que `dd` + decodificación offline sobre el mismo `/dev/analog_fm` (latencia de `read()`, contención de bus con `duss_disp` / `mem_sync`, o variaciones de nivel en el AIR65).

## 2d. Resolución de causas raíz RF/DSP, 10,24 Msps NEON y Color PAL/NTSC NV12 (2026‑12‑09)

Detalle completo en [referencias-goggles3-opendji-visor.md](referencias-goggles3-opendji-visor.md):
- **Causa raíz RF/AGC resuelta sin parchear la radio `[C]`:**
  - Localizadas las tablas AGC del X1643 en `cp_X164a.bin` (`0x11610C74` / `0x11610E4C`, DDR protegida por TZASC) y el descriptor vivo de slots IQ en DTCM Non‑Secure `0xF800E4C0`.
  - Demostrado sobre los 3 estados reales del AGC frente al AIR65 en R1 (`slot_A.iq` RMS `4218`, `slot_B.iq` RMS `114,3`, `slot_C.iq` RMS `8,74`) que **los 3 estados portan vídeo FM coherente y *colorburst* NTSC completo de 40 IRE**. Con prefiltro complejo `[1, 2, 1]/4` a `30,72 Msps` + supresión de falsos `-32768` (`FM_TINY`) + despiker de mediana, los niveles FM permanecen invariantes en los 54 dB de excursión del AGC (`gaps = 0` en A/B/C) y los *relocks* en `n1.raw` caen de **`164` a `2`** (`+1 969` líneas recuperadas).
- **Demodulador FM NEON en kernel sin *spills* (`analog/kmod/analog_neon.c`):**
  - Pila de `fm_neon_demod` reducida de `1 108 B` a **`124 B`** (`.bss`), 0 *spills* NEON y 0 *stalls* `vmov.16` en los bucles FIR de 12 taps (`FM_DECIM=3` → **`10,24 Msps`** y `FM_DECIM=4` → **`7,68 Msps`**), más consulta automática de `fs_hz` en `ANALOG_FM_INFO_OFFSET` (`0x7FFF0000LL`).
- **Separación Y/C exacta + Color PAL/NTSC NV12 + Visor a 50/60 Hz (`analog/src/cvbs_decoder.c`, `analog/view/analog_view.c`):**
  - Separador de sincronismos LPF ~550 kHz con compensación exacta de retardo, *fast‑path* NEON de 8 muestras, notch Y/C trigonométrico exacto de 3 taps (`-∞ dB` en `f_sc`), demodulación de croma a tasa nativa + filtro *boxcar* `8×4` de fase cero, PLL de *colorburst* con *rephase* instantáneo tras pausa de `3,2 ms`, peine 1H PAL, ACC y *color killer* por coherencia (`8/8` barras SMPTE/EBU con `max_err = 7 LSB`).
  - Eliminado el salto de campos alternos (`g_fm_render_div`) y el descarte de filas impares en `analog_view.c` que degradaba los trazos horizontales de 1 línea del OSD MAX7456 en vivo respecto a `fm_offline`, presentando ambos planos **NV12 (`Y` + `CbCr`)** a 50/60 Hz completos.

## 3. Qué tienes que hacer tú

1. **Subir el trabajo a GitHub** (nada está subido aún):

   ```bash
   git -C . push origin main
   ```

   ```bash
   git -C . push origin analog-dsp
   ```

2. **Elegir camino.** Recomendación: **A** si quieres ver analógico pronto en las gafas; **B** si quieres seguir con la radio interna.

3. **Si eliges A:** abre las gafas o consulta el manual para ver si las V2 tienen entrada AV (conector y pines). Con eso preparo la parte de software: activar el modo analógico desde wtfos.

4. **Si eliges B**, antes de enviar ningún comando a la radio:
   - Ten a mano algo que vea si las gafas transmiten en 5,8 GHz durante la prueba: un analizador de espectro, un SDR o, como mínimo, otras gafas analógicas mirando el RSSI en esa frecuencia.
   - Apaga la Vista y deja el VTX en una frecuencia conocida.
   - Dime explícitamente que quieres enviar los comandos AMT (`0x602` para entrar en modo AMT y `0x605` con la frecuencia del VTX). Preparo el script, tú decides cuándo lanzarlo, y si se detecta transmisión lo paramos y salimos del modo AMT (`0x602` con 0) o reiniciamos las gafas.

5. **Si eliges C:** necesito saber cómo cargarías tú una imagen de DSP propia (el `cp.img` va firmado). Sin eso no se puede avanzar en esa vía.

## 3b. Banco con un solo VTX: lo que ya está medido (2026‑12‑02)

Detalle y etiquetas **[C]/[I]/[?]** en `docs/radio-bench.md` §6–7b. Resumen:

- **Confirmado [C]:** el IQ crudo del front-end contiene el canal del VTX en la posición esperada: F1 (5740 MHz) aparece a −5…−6 MHz del LO de 5745 MHz, así que el eje de frecuencias del buffer y la fórmula nf = MHz − 3186 son correctos.
- **Confirmado [C]:** la radio busca con un ciclo fijo de 3,07 s (5 saltos de 0,33 s alternando 5745/5839 MHz a 20 MHz y 1,4 s en modo estrecho a 5766 MHz). El modo estrecho ocurre sin VTX.
- **Confirmado [C]:** a 5745 MHz el índice de ganancia baja al acercar el VTX (−45…−40 cerca; 16…21 lejos; 21…27 más lejos), compatible con una AGC. Unidad y curva ganancia↔potencia **[?]** (distancias y mW sin medir).
- **Confirmado [C]:** con la señal presente (potencia mínima) no aparecieron la cola congelada ni `dsch 1/1` que sí vimos en otra prueba con enlace; esas dos señales no son una prueba de que haya señal, solo de que hay vídeo reconocido.
- **Pendiente [?]:** potencia absoluta (sin generador ni atenuadores no se puede), causa de los reinicios espontáneos de las gafas, ráfagas a 5839 MHz.
- **Consecuencia para C [I]:** el receptor propio deberá trabajar sobre el IQ de 20 MHz del LO y centrar el canal con un desplazamiento digital; la AGC de la radio ya mueve la ganancia, así que el DSP de demodulación no debería asumir un nivel fijo.

## 3c. Estado del receptor y del visor (2026‑12‑02)

- **Hecho [C]:** el receptor propio engancha vídeo real de un VTX (NTSC), se ven zonas de imagen en los volcados (confirmado por la persona que los mira). El programa del DSP y su HAL pasan una prueba completa en el Mac contra una radio simulada (`make test` en `analog/`).
- **No hecho:** imagen en vivo en las gafas. Falta (a) cargar el DSP, que haces tú, y (b) un visor en las gafas que no las deje inestables: en 4 sesiones se congelaron. Detalle y lista ordenada en `analog/README.md`, «Estado final del visor en las gafas y lo que falta».
- **Para subir a GitHub:** solo las ramas `analog-dsp` y `main`; el remoto debe seguir privado.

## 4. Archivos y herramientas

| Ruta | Qué es |
|---|---|
| `analog/src/`, `analog/include/` | receptor `analog_rx` (FM + CVBS) |
| `analog/test/` | banco de pruebas sintético, `run_capture` para capturas reales |
| `analog/probe/iq_probe.sh`, `iqloop.sh` | volcados de solo lectura en las gafas (también en `/blackbox/`) |
| `analog/probe/iq_find.c`, `iqan.py`, `skirt.py`, `fmline.py`, `lines.py`, `finepsd.py`, `seg.py` | análisis de IQ en el Mac |
| `analog/probe/rfcfg.py` | decodifica los registros RF (frecuencia, ancho de banda, ganancia) |
| `analog/probe/captures/` | capturas reales (sin enlace, con enlace, VTX en R3/A7/F6) |
