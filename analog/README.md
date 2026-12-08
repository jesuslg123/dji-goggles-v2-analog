# analog_rx: receptor de vídeo analógico para los DSP CEVA del Pigeon

Firmware experimental para recibir vídeo FPV analógico (FM, 5,8 GHz) con la radio interna de las Goggles V2, en lugar del enlace digital de DJI. Usa la misma notación de certeza que [docs/radio-rx-chain.md](../docs/radio-rx-chain.md): **[C]** confirmado, **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

> **Actualización importante (sesión 2026‑12‑08):** ver [../docs/sesion-2026-12-08-hallazgos-y-arquitectura.md](../docs/sesion-2026-12-08-hallazgos-y-arquitectura.md). Se han resuelto varias incógnitas `[?]` y detectado correcciones críticas antes de llevar este código al hardware:
> 1. **`ANALOG_MAILBOX_BASE = 0x11F00000` NO se debe usar:** `cp_X451a.bin` tiene su sección `.data` en `0x11F84E40..0x11FC4340` **[C]**; un buzón de `0xCD000` bytes en `0x11F00000` la corrompe. Mover a `0x0B6DA000`.
> 2. **Mapeo 1:1 y tamaño del anillo IQ:** confirmado **[C]** que los DSP ven `0xFAD76780` y la DDR con las mismas direcciones físicas que Linux (`cp_X164a.bin` carga en `0xFAC62000`), y que la SRAM abarca `0xFAB00000..0xFAF00000` (4 MB). Verificar si el anillo real mide `307 200` B (`76 800` muestras = 2,5 ms exactos) en vez del corte de `sdrs_log` en `0xFADC0000` (`301 184` B).
> 3. **Sintonía RX‑only sin AMT y ejecución en caliente en RAM:** el modo Broadcast (`SILENT_IND=1` + `nf` por `/dev/dmi_msg_local_cmd`) fija cualquier canal entre 5270 y 5924 MHz con TX apagado **[C]**, y `DATA_WRITE_REQ` (`cmd_set=3, cmd_id=7`) escribe arbitrariamente en la RAM del Cortex‑R7 (`0x10039300`) y los DSP **[C]**, permitiendo una arquitectura **Thin‑DSP / R7 + Linux ARM NEON** en RAM volátil sin compilador CEVA ni tocar `cp.img`.
> 4. **Cambios pendientes en `analog_rx` para vuelo FPV real (baja latencia):** (a) sintonizar LO a `f_VTX − 2 MHz` + traslación compleja y filtro paso bajo IQ ÷2 *antes* de `fast_atan2` (evita muesca DC y *FM clicks* en los bordes de ±9,6 MHz y ahorra 50 % de CPU en `atan2`); (b) en `cvbs_decoder`, emitir por campo/línea (<5 ms) aceptando cámaras CMOS FPV **240p/288p no entrelazadas** (el requisito actual `good_fields == 3` descarta el 100 % de sus cuadros y dispara `auto_polarity` cada 150 ms).

## Estado

| Parte | Estado |
|---|---|
| Procesado de señal (`src/`) | Escrito y **probado en el Mac** con señal sintética (ver "Pruebas"). |
| Capa de hardware (`hal/pigeon_hal.h`) | Interfaz definida. Cada función anota qué se sabe y qué falta. |
| Salida de imagen (`view/`) | **Probada en hardware**: un mod dentro del interfaz muestra en las gafas un cuadro decodificado por `analog_rx`. |
| Implementación para el chip (`hal/pigeon_hal.c`) | **No escrita a propósito**: se para con `#error`. Faltan direcciones y formatos que no conocemos ([?]); rellenarlos a ciegas tocaría registros al azar. |
| Compilación para CEVA | No hecha. Requiere el toolchain de CEVA, que no es público. |
| Prueba en hardware | Ninguna. |

Tú has dicho que te encargas del lado hardware (carga de la imagen y firma). Este código no resuelve eso.

## Cadena de procesado

```
IQ Q15 (30,72 Msps)  ->  discriminador FM (CORDIC)  ->  FIR paso bajo 5 MHz + diezmado ÷2
                     ->  decodificador CVBS (15,36 Msps)  ->  cuadro 720×576 luma 8 bits
```

| Bloque | Fichero | Qué hace |
|---|---|---|
| Discriminador FM | `src/fm_demod.c` | `arg(z[n]·conj(z[n−1]))` con CORDIC entero de 15 iteraciones. La salida es proporcional a la frecuencia instantánea. Un desvío de portadora solo añade un nivel de continua, que el decodificador absorbe. |
| Paso bajo + diezmado | `src/fir_decim.c`, `src/fir_taps_default.h` | FIR de 47 coeficientes Q15 (Hamming, corte 5 MHz), ganancia DC exacta = 1. Elimina el ruido fuera de banda y la subportadora de audio de 6,5 MHz. Los coeficientes se regeneran con `tools/gen_taps.py`. |
| Decodificador CVBS | `src/cvbs_decoder.c` | Detector de sincronismo con niveles adaptativos (punta de sincronismo y nivel de negro medidos en cada línea), flywheel horizontal con ventana (ignora pulsos de ecualización y ruido, sigue tras cortes), sincronismo vertical por pulsos anchos, paridad de campo por la fase del primer pulso ancho, y validación de la longitud de cada campo antes de entregar un cuadro. |
| Integración | `src/analog_rx.c`, `include/analog_rx.h` | Encadena los tres bloques; procesa bloques de hasta 4096 muestras. |
| Bucle del DSP | `hal/dsp_main.c` | Sintoniza y procesa bloques IQ indefinidamente. Solo para el destino. |

Restricciones de diseño pensadas para el DSP: solo enteros (sin FPU ni `libm`), sin memoria dinámica, contadores de 32 bits con aritmética que tolera el desbordamiento.

## Pruebas

```bash
make test
```

El banco de pruebas (`test/`) genera una carta de ajuste, la convierte en vídeo compuesto **PAL (BT.470) o NTSC (SMPTE 170M)** con sincronismos y entrelazado, la modula en FM con ruido, desvío de portadora y subportadora de audio, y la pasa por el pipeline completo. Escribe los cuadros en `build/*.pgm`. La carta incluye una franja de rayas de una línea de alto: si los campos se intercambiaran, las rayas se invertirían.

Resultados en el Mac (Apple M4):

| Prueba | Resultado |
|---|---|
| CORDIC frente a `atan2` | error máximo 4 LSB (0,022°) |
| `atan2` por tablas (el que usa el pipeline) | error máximo 9 LSB (0,05°) |
| Tono de 2,5 MHz | medido 2500,3 kHz |
| FIR, ganancia DC | exacta |
| PAL limpio (C/N 40 dB) | PSNR 38,0 dB |
| PAL con ruido (C/N 15 dB) | PSNR 28,3 dB |
| PAL, desvío de portadora 1 MHz | PSNR 35,8 dB |
| PAL, polaridad invertida (TX y RX configurados igual) | PSNR 35,7 dB |
| PAL, polaridad equivocada sin detección automática | 0 cuadros: se rechaza |
| PAL, polaridad equivocada **con detección automática** | 1 cambio de polaridad a los ~150 ms, PSNR 35,7 dB |
| NTSC limpio | PSNR 38,0 dB |
| NTSC con ruido (C/N 15 dB) | PSNR 29,0 dB |
| **Orden de campos** (PAL y NTSC) | correcto: con los campos intercambiados el PSNR cae a ~14 dB |

Notas:

- En cada caso bueno se descarta el primer campo tras enganchar (campo incompleto). Es lo esperado.
- La última fila PAL (línea 623) es media línea por norma y no entra en el PSNR.
- **Polaridad automática:** si no se valida ningún cuadro en 150 ms, el receptor prueba la otra polaridad con el decodificador reiniciado. Si la señal desaparece, alternará cada 150 ms hasta que vuelva.

Lo que estas pruebas **no** demuestran:

- Que la señal real de un VTX se parezca a la sintética. **[S]** Desvío de 6 MHz por voltio, sin preénfasis. Los VTX reales pueden usar preénfasis y otro desvío.
- El orden de campos real: generador y decodificador siguen las normas BT.470/SMPTE 170M, pero los dos los he escrito yo **[I]**.
- Rendimiento en el DSP (ver abajo).

## Captura real

`make build/run_capture` compila una herramienta que pasa una captura IQ real (`probe/captures/`) por el pipeline e informa del enganche horizontal. Con la única captura de VTX disponible **no engancha**: la excursión FM quedaba casi entera fuera de la banda pasante de la radio **[I]** (ver `probe/README.md`). El receptor sigue sin estar validado con señal real.
## Posición del canal dentro de la ventana de la radio (modelo, 2026‑12‑02)

Medido en el banco ([docs/radio-bench.md](../docs/radio-bench.md) §7b): la radio entrega 20 MHz alrededor del LO (5745 o 5839 MHz) y un VTX a 5740 MHz aparece a −5…−6 MHz del centro **[C]**.

En el Mac, el pipeline actual (sin filtro previo) decodifica una señal sintética con la portadora desplazada de −10 a +6 MHz; solo falla a ±8 MHz o más por solapamiento en el discriminador (fs/2 = 15,36 MHz) **[C, sintético]**. Un offset de −5 MHz entra en `make test` (`offset_m5mhz`, PSNR 35,7 dB).

Si se aplica antes un paso banda que imita la ventana de la radio (paso bajo simétrico de 9,6 MHz en I y Q, ver `BANDSWEEP=1 build/test_analog_rx`), la decodificación pasa a depender del offset de forma irregular, sin relación con el ruido (C/N 25, 40 o 60 dB dan lo mismo): con 40 dB decodifica con la portadora en −8, −6, +2 y +4 MHz y falla en −10, −4, −2, 0, +6, +8 y +10 MHz **[C, modelo]**. Es determinista, así que parece un efecto del recorte de bandas laterales sobre el discriminador (clics por ceros de envolvente) **[I]**, no ruido. El modelo del filtro es mío, no la respuesta real de la radio (que sí se midió: −6 dB a ±9,6 MHz) **[S]**, así que **no se debe concluir todavía qué canal es mejor** ni que el receptor falle con señal real; falta la señal real de un VTX con enlace.

**Primer enganche con señal real [C]:** las dos capturas de F1 con la señal en el buffer (`probe/captures/p2_s4/t116` y `t107`, desde el desplazamiento 0x36780, unos 2,4 ms) pasan por `run_capture` en PAL con polaridad normal: `locked 1`, 29 y 34 líneas dibujadas, 0 pérdidas de enganche, niveles punta/negro −17000/−12700, y longitud de línea seguida 1955,8 y 1962,9 muestras (PAL esperado 1966,1; diferencia ≤ 0,5 %). Con la polaridad invertida no engancha. Es solo enganche horizontal en un buffer de decenas de líneas (sin sincronismo vertical, sin cuadro completo) y el caso de F1 no está contrastado con otra fuente **[?]**; aun así es la primera vez que el receptor engancha con la señal real de un VTX.

**Imágenes [C, confirmado por la persona que mira las gafas y el montaje]:** al dibujar las líneas de 8 volcados enganchados ([docs/img/analog_first_lines.png](../docs/img/analog_first_lines.png), tiras de ~17 líneas, solo campo impar) «se ven zonas de vídeo real, se entrevén». Es decir, el contenido decodificado es vídeo de la cámara y no ruido. Pero con desgarro horizontal (cada línea desplazada un poco respecto a la anterior) y tramos en negro; no se sabe aún si es el sincronismo de línea de este decodificador con señal real o la señal misma **[?]**. Cada volcado son 2,4 ms, así que no hay cuadro completo posible desde volcados.

**Corrección y mejora del 2026‑12‑02 [C]:** medidos los pulsos de sincronismo del vídeo demodulado de F1 (t107): anchura 75 muestras a 15,36 MHz (4,9 µs), separación entre líneas **976,0 muestras = 63,54 µs, es decir NTSC** (no PAL: antes lo había decodificado como PAL y dije que la longitud de línea cuadraba con PAL, lo cual era un error: 1966 vs 1952 muestras de entrada, la diferencia era solo de 0,5 %). Además, cada ~10 líneas hay un salto de fase: un intervalo de 778 en lugar de 976 muestras, ≈ 12,9 µs de señal que faltan en el buffer **[C]**; la causa no se conoce **[?]**. Cambios hechos: (1) decodificar como NTSC; (2) muesca de la subportadora de color (3,58 MHz NTSC; 4,43 PAL) antes del decodificador, ya que el patrón rayado que se veía era la crominancia; `analog_rx_config_t.chroma_notch`; (3) en `cvbs_decoder`, un sincronismo de línea fuera de la ventana del flywheel que se repite una línea después **re-engancha** a la nueva fase (`relocks`), para sobrevivir a esos saltos. Montaje: [docs/img/analog_lines_ntsc.png](../docs/img/analog_lines_ntsc.png): ~10 líneas rectas y con contenido reconocible entre saltos; tras cada salto vuelven a aparecer líneas desplazadas y basura **[C]**. Sigue sin haber cuadro completo.

**Los saltos de fase, medidos [C] / hipótesis [I]:** en 18 volcados con señal, los saltos aparecen cada ≈ 9,8 líneas de vídeo (76,5 KB; 5 casos exactos de 18 espaciados medidos, el resto múltiplos), cada uno acorta 198 muestras de vídeo (396 muestras IQ, 12,9 µs) y, en el IQ crudo del volcado de F1 t107, cada uno coincide con una discontinuidad de un solo paso de fase (índices 17184, 39456, 59437 de 75296; el paso cae entre los dos sincronismos que delimitan el salto). Las posiciones **no** son las mismas en volcados distintos. **[I]** Hipótesis: el buffer se está escribiendo mientras lo copio (leo ~54 MB/s, la radio produce ~123 MB/s), así que el volcado mezcla tramos de instantes distintos; es lo que explicaría que las costuras se muevan. No explica por qué el salto es siempre de unas 396 muestras **[?]**. Prueba hecha con el VTX en F1 pegado a las gafas (`probe/seamloop.sh`, bloques de dd de 1, 2 y 4 KB, 4 vueltas): de 12 volcados, 4 llevan señal viva en 20 MHz, 2 son el mismo buffer congelado (idénticos entre sí, 26 sincronismos con intervalos de 9763 muestras) y 6 son modo estrecho o ruido. Con bloques de 1 KB los saltos siguen separados 76,5 KB (9,8 líneas) como en las pruebas anteriores; con 4 KB, en el único par medido, 53,1 KB (6,8 líneas); con 2 KB no hay patrón. **[C]** que el espaciado cambia con el tamaño de bloque en estos datos, **[I]** que las costuras vienen de copiar un buffer que sigue escribiéndose; con 1–2 pares por tamaño **no es concluyente** **[?]**. Los bloques de 64 KB o más dejaron el bucle muerto y las gafas se reiniciaron en esa ejecución (reinicios que ya veníamos viendo, uptime 65–149 s) **[I]**: no repetir.

## Preparación para el DSP (2026‑12‑02)

Solo se prepara el código del receptor. La carga y la firma de la imagen del DSP las haces tú, y aquí no se toca nada de eso.

**Comprobado en el Mac [C]:**
- Los cuatro módulos de `src/` compilan con `-ffreestanding -fno-builtin` y solo piden símbolos de la propia biblioteca (nada de `libm`, `memcpy`, `memset` ni divisiones de 64 bits). El filtro de crominancia nuevo se rehízo con aritmética de 32 bits para esto.
- Memoria estática: `analog_rx_t` = 439 888 bytes, de ellos 414 720 el cuadro de 720×576, 8 192 el anillo del decodificador y 16 384 los búferes de trabajo. Sin memoria dinámica.
- Presupuesto de tiempo: 32,55 ns por muestra de entrada a 30,72 Msps. En el M4 el pipeline gasta 5,7 ns por muestra; en el Cortex‑A7 de las gafas, 227 ns (el A7 es 7× demasiado lento). Con el filtro de crominancia nuevo no he vuelto a medirlo **[?]**.
- `hal/dsp_main.c` ya usa NTSC (la señal medida en el banco) y sigue siendo el bucle de entrada: lee bloques del HAL, los pasa a `analog_rx_process` y entrega cuadros con `hal_frame_out`.

**Lo que el DSP tiene que traer, y no sabemos [?]** (lista completa y estados en `hal/pigeon_hal.h`):
1. Dónde está el buffer de IQ visto desde el DSP, y el evento de «bloque listo». Desde Linux está en 0xFAD76780, pero con un anillo que se sobrescribe y costuras que no sabemos explicar (sección anterior).
2. Sintonía y control de ganancia. La ganancia automática de la radio mueve el índice sola (de −45 a +27 en el banco); el receptor no supone nivel fijo.
3. Dónde dejar el cuadro (el DSP no puede pintar; se necesita un mensaje al R7 o memoria compartida) y 415 KB de memoria para el cuadro.
4. Cuántas muestras por segundo y cuánto tiempo de CPU da cada núcleo (X1643, XC4500) y cuál está libre.

**Lo que puede hacer el DSP mejor que Linux [I]:** leer el buffer con su propio reloj de producción evita las costuras de la copia desde Linux, si es que las costuras vienen de eso. El decodificador ya re-engancha tras un salto de fase de unas 400 muestras, así que tolera algunas costuras.

## Cargar en el DSP: todo lo que queda listo en local (2026‑12‑02)

Objetivo: imagen en tiempo real. Lo que sigue está hecho y probado en el Mac; lo que no se puede probar sin el chip está marcado.

| Pieza | Fichero | Estado |
|---|---|---|
| Receptor (FM, crominancia, CVBS NTSC, re-enganche) | `src/` | **[C]** `make test` |
| Programa del DSP: bucle IQ → receptor → cuadros | `hal/dsp_main.c` | **[C]** ejecutado entero en el Mac contra una radio falsa (`make dsp-loop-test`: 9 cuadros en 0,3 s = 30 fps, PSNR 36,4 dB con la portadora a −5 MHz) |
| HAL del DSP | `hal/pigeon_hal.c` | **[C]** en el Mac; sigue el anillo de IQ con `include/iq_ring.h` |
| Configuración | `hal/target_config.h` | valores por defecto elegidos (marcados [C]/[S]); se pueden sobrescribir con `-DANALOG_TARGET_CONFIG=...` |
| Buzón de cuadros DSP → Linux | `include/frame_mailbox.h` | **[C]** prueba con hilo escritor y lector, 0 cuadros rotos en 11 ejecuciones (`make mailbox-test`). La primera versión tenía una carrera (2 de 3000 cuadros rotos); la prueba la encontró y se corrigió con el contador `begun` |
| Visor en las gafas (modo vivo) | `view/analog_view.c` | compila (NDK); **[?]** el modo vivo todavía no probado en las gafas |
| Radio falsa para probar el visor sin DSP | `view/mailbox_feed.c` | compila para Mac y gafas; **[?]** sin probar en las gafas |

**Valores elegidos por mí en `hal/target_config.h` (nada que rellenar para compilar):**
1. Buzón de cuadros en **0x11F00000** (4096 KB, 820 KB usados). **[S]** elegido entre las tres regiones que `sdrs_log` vuelca porque es la de tamaño redondo; no sé si el DSP la ve en la misma dirección ni si es libre para una imagen propia **[?]**. El visor rechaza cualquier otra dirección.
2. Entrada de IQ en **0xFAD76780**, 301184 bytes. El tamaño es **[C]**; que el DSP use la misma dirección es **[S]**.
3. «Bloque listo»: no se conoce el aviso de la radio **[?]**, así que no se espera a ninguno. `include/iq_ring.h` sigue el buffer por lo que cambia en él: **[C]** medido con `probe/wptr.sh` que, en un salto de 20 MHz, todo el buffer se reescribe en continuo (cada ventana de 4 KB cambia en cada lectura; a 123 MB/s da la vuelta cada 2,4 ms) y que se queda quieto en el modo estrecho. **[C]** en el Mac, contra un escritor simulado a 30,72 Msps: 46,08 millones de muestras leídas en orden, sin saltos (`make iq-ring-test`). **[S]** que el hardware real se comporte igual (por ejemplo, que escriba el buffer entero en orden creciente).
4. Sintonía y ganancia: no se envía nada **[S]**: el X1643 original sigue sintonizando (5745/5839) y con su AGC.

**Prueba de todo junto, en el Mac y casi en tiempo real [C]:** `make dsp-ring-test` ejecuta `hal/dsp_main.c` y el HAL por defecto contra un hilo que hace de radio (señal NTSC con la portadora a −5 MHz escrita en continuo en un anillo de 301184 bytes): salen cuadros por el buzón con PSNR 36,4 dB y 0 vueltas perdidas. El generador del Mac solo llega a unos 10 Msps (un tercio del tiempo real), así que sale a 5 cuadros por segundo; el tiempo real depende de la velocidad del DSP **[?]**.

**Compilar para el DSP:** necesita el toolchain de CEVA (no lo tengo). Los fuentes ya compilan en modo independiente (`-ffreestanding`, solo enteros, sin memoria dinámica). El programa es `hal/dsp_main.c` + `hal/pigeon_hal.c` + `src/*.c`, con `-DANALOG_TARGET_CONFIG='"target_config_local.h"' -Iinclude -Isrc -Ihal`.

**Cuerpo de los 415 KB del cuadro:** `static analog_rx_t rx` ocupa 440 KB; hay que ponerlo en DDR, no en la RAM local del DSP **[?]** (¿tiene sitio?).

**Ver la imagen:** `view/build.sh` genera `dist/libanalog_view.so`. Para el modo vivo, escribir la dirección del buzón (hex) en `/blackbox/analog_view.mailbox` y arrancar el visor como en `view/README.md`; parar con `touch /blackbox/analog_view.stop`. El registro en `/blackbox/analog_view.log` muestra cada 2 s los cuadros vistos, el latido de la radio (marca STALLED si se para) y los contadores del decodificador.

**Prueba del visor vivo en las gafas con la radio falsa (2026‑12‑02):** el visor encontró el buzón, abrió el plano y empezó el modo vivo **[C]** (`push_frame` 0, 143 cuadros publicados por `mailbox_feed` en ~6 s, el visor copió 48, es decir unos 8 por segundo: copiar 415 KB al búfer ion es lento, mejorable **[I]**). A los ~6 s **las gafas se reiniciaron** (uptime 13 s al volver; el registro del interfaz mostraba fallos de `RCCommon` tras parar el servicio) **[C]**. No sé si fue por el visor **[?]**: las gafas se han reiniciado solas varias veces en esta sesión (uptimes de 65 a 149 s a mitad de pruebas sin tocar nada) y no hay tombstone ni registro del reinicio anterior. Lo que sí se probó antes sin reinicios: el modo estático de 45 s. No he repetido la prueba para no forzar otro reinicio sin saber la causa; **el reinicio sigue sin explicar** **[?]**. **[C]** (visto por el usuario): durante esos segundos se vio el patrón de cuadros con **una línea que se movía de izquierda a derecha y luego se quedó parada**. Es decir, el camino buzón → visor → pantalla sí funciona en vivo; lo que queda por aclarar es el reinicio de las gafas a los ~6 s.

**Prueba sin DSP del camino de pantalla [pendiente, ver arriba]:** `view/mailbox_feed` (en las gafas) crea un buzón en un fichero y publica un patrón con una barra en movimiento; con `/blackbox/analog_view.mailbox` = `file:/blackbox/fake_mailbox.bin`, el visor debería mostrarlo a ~25 cuadros por segundo. Requiere parar el interfaz de las gafas, como en las pruebas del visor.

**Lo que no sé si funcionará en tiempo real [?]:**
- Con el DSP leyendo el IQ en continuo no deberían aparecer las costuras de los volcados, pero no lo sabemos.
- Un cuadro NTSC completo sale por cada dos campos (30 por segundo); si falla el sincronismo vertical no se publica nada y la pantalla se queda en el último cuadro. El latido del buzón permite distinguir «DSP parado» de «sin cuadros».
- El decodificador solo publica cuadros con campos válidos; con relaciones de ruido bajas puede tardar.

## Estado final del visor en las gafas y lo que falta (2026‑12‑02)

**Verificado en las gafas [C]:** el mod se carga dentro del interfaz y muestra una imagen estática (carta de ajuste); en modo vivo con el buzón falso se vio «una línea que se movía de izquierda a derecha sobre los cuadros» (usuario). En `view/README.md` están los pasos.

**No verificado / falla [C]:** en 4 sesiones seguidas con el mod en modo vivo o de instantáneas, a los pocos segundos la pantalla se quedó congelada o solo mostró el logo y adb desapareció, y hubo que reiniciar las gafas. También se perdió adb sin tocar nada (una vez con el interfaz normal) **[C]**. La causa **no está identificada [?]**. Lo que ya se descartó: el volumen de escritura en disco (el buzón falso en `/tmp`, en RAM, falló igual), la sincronización de caché por cuadro (`/blackbox/analog_view.nosync`) y la CPU de la radio falsa (14 % en 4 s). Sospecha sin comprobar **[?]**: arrancar `dji_gls_wm150_original` a mano tras `setprop dji.glasses_wm150_service 0` deja el sistema inestable; el visor debería cargarse como lo hace msp-osd (por el cargador de mods de wtfos al arrancar el servicio), no a mano.

**Modo de instantáneas (`echo snap > /blackbox/analog_view.mailbox`):** la lectura de 294 KB con `pread64` desde `/dev/fmem` y la decodificación en el ARM están escritas pero **no han llegado a pintar nada en las gafas [?]**; la primera versión tenía un fallo de 32 bits (corregido: `pread64`), y la sesión siguiente se cayó antes de poder comprobar. El mismo cálculo en el Mac sí funciona: `probe/mosaic.py DIR OUT.pgm` apila las franjas decodificadas de un directorio de volcados.

**Lo que falta, ordenado:**
1. Cargar el visor por el cargador de mods de wtfos en vez de a mano, y repetir la prueba con la radio falsa (descarta o confirma la sospecha de arriba).
2. Que el DSP escriba el buzón: necesita tu imagen del DSP con `hal/pigeon_hal.c` y las direcciones de `hal/target_config.h` ([S] marcadas allí).
3. Comprobar en el chip que el anillo de IQ se comporta como el modelo de `include/iq_ring.h`.
4. Velocidad: el visor copia 415 KB al búfer ion por cuadro; con sincronización de caché va a ~8 cuadros/s, sin ella a ~23 cuadros/s **[C]**. NTSC solo llena 480 filas de 576 (el resto del buzón queda a 0) **[I]**.
5. Audio, color y OSD no están: solo luma.

## Rendimiento

Medido en un Apple M4, C escalar `-O2`, coste por muestra compleja de entrada (tiempo real a 30,72 Msps = 32,55 ns):

| Versión | FM | FIR | CVBS | Total | Margen |
|---|---|---|---|---|---|
| Inicial (CORDIC de 15 iteraciones) | 11,19 ns | 1,85 ns | 1,53 ns | 14,57 ns | 2,2× |
| **Actual** (`atan2` por tablas + FIR plegado) | **2,24 ns** | 1,89 ns | 1,56 ns | **5,69 ns** | **5,7×** |

- **[C] (medido)** El discriminador nuevo (`fast_atan2_q15`: recíproco por tabla de 256 entradas, `atan` por tabla de 257 con interpolación, sin bucles ni divisiones) es 5 veces más rápido. Su error máximo es 9 LSB (0,05°) y las imágenes de las pruebas salen idénticas (mismos PSNR que con CORDIC).
- **[C] (medido)** El plegado del FIR simétrico (24 MAC por salida en lugar de 47) no mejora en el M4, porque el compilador ya vectorizaba la versión sin plegar. En un DSP con MAC explícitas sí reduce las operaciones a la mitad **[I]**.

### Estimación para un CEVA‑XC4500 [S]

Operaciones escalares por muestra de entrada, aproximadas: discriminador ~30, FIR ~25 (24 MAC cada 2 muestras más sumas), decodificador CVBS ~12. Total **~67 operaciones/muestra ≈ 2,1 Gop/s** a 30,72 Msps.

- **[?]** El reloj de los XC4500 no aparece en el firmware ni en el device tree.
- **[I]** Comparación: el firmware de serie hace en los dos XC4500 la recepción LTE de 20 MHz a 30,72 Msps con dos antenas (FFT de 2048, estimación de canal, ecualización MIMO, demapeo). Eso cuesta del mismo orden o más por muestra que este receptor, que solo trata una antena. Es plausible que quepa, con vectorización, repartido entre los dos XC4500 (FM + FIR en uno, CVBS en otro).
- Siguientes optimizaciones con sentido en el DSP: procesar el discriminador en vectores (todas las muestras son independientes salvo `z[n-1]`) y usar las MAC duales/cuádruples para el FIR.

## Qué falta para que funcione en el chip

Todo está detallado en `hal/pigeon_hal.h`. Resumen:

1. **[?] Entrada IQ:** dirección y formato del búfer del DFE, señal de bloque listo (DMA o interrupción), frecuencia de muestreo real. Búsqueda en curso con [`probe/`](probe/README.md): volcados de memoria de los DSP por `/dev/fmem` y un clasificador de búferes IQ.
2. **[?] Sintonía RF:** cómo el X1643 de serie programa el sintetizador (comandos SPI/I2C temporizados por la TPU), o si se puede dejar el X1643 de serie sintonizando y haciendo AGC mientras otro núcleo demodula.
3. **[?] Ganancia:** tabla de AGC y cómo fijar un índice. **[S]** Para una primera prueba a corta distancia puede bastar una ganancia fija.
4. **Salida de imagen.** **[C]** Linux ya tiene una API para empujar cuadros al servicio de pantalla del R7: `duss_hal_display_*` en `libduml_hal.so` (reservar plano, fijar fuente, `push_frame`, callbacks de ciclo de cuadro, memoria ion), sobre los canales `dmi_display_tx/rx`. **[C]** `bin/test_disp` la usa para mostrar cuadros leídos de un fichero (YUV420/422, ARGB). **[C] (prueba en hardware, 2026‑12‑02)**:
   - `/dev/dmi_display_tx` lo tiene abierto en exclusiva el interfaz (`dji_gls_wm150_original`).
   - Con el interfaz parado (`setprop dji.glasses_wm150_service 0`; se restaura con `1`), `test_disp` abre la pantalla, reserva el plano de vídeo (1440 × 1520) y registra el callback de cuadro.
   - Pero `panel power on` falla y `push_frame` devuelve −1001 o se bloquea. **No se ha conseguido pintar nada**: con el interfaz parado, la pantalla se queda congelada en la última imagen y no aparece el color de prueba (observado por el usuario). Al restaurar, solo se reinicia el interfaz; las gafas no se reinician (uptime continuo).
   - Formatos de píxel: 0 = NV12, 2 = YUV 4:2:2, 6 = RGBA8888, 9 = RGB8888, entre otros.

   **[C] Resuelto con un mod dentro del interfaz** (`view/`, método de msp-osd): intercepta los manejadores de pantalla e ion del interfaz, reserva un plano propio de 1440 × 810 RGBA y empuja cuadros. **Probado en hardware: la carta de ajuste decodificada por `analog_rx` se ve en las gafas** (2026‑12‑02). Detalle en [`view/README.md`](view/README.md). **[?]** Qué región de memoria compartida pueden ver a la vez la radio y Linux.

   **Cuidado:** `test_disp` atrapa las señales normales y no termina con `timeout`; hay que matarlo con `kill -9` y volver a arrancar el interfaz.
5. **[?] Arranque:** qué núcleo carga los DSP, qué formato de imagen espera y qué mensaje de configuración inicial espera cada XC4500 (`DSP[%d] recv cpu cfg msg` **[C]**).
6. **[?] Toolchain:** compilador y enlazador de CEVA, mapa de memoria del DSP.

Qué núcleo sustituir es una decisión abierta **[S]**:

- **Sustituir un XC4500:** el X1643 de serie seguiría controlando RF y AGC, pero intentaría sincronizar el enlace DJI y podría reiniciarse al no encontrarlo.
- **Sustituir el X1643:** tendríamos que controlar el RF nosotros.

## Pendiente

- [ ] Color (PAL/NTSC): demodulación de crominancia con referencia de burst; mientras tanto, filtro notch de crominancia para la luma.
- [ ] Deénfasis (si los VTX reales usan preénfasis).
- [x] Detección automática de polaridad.
- [x] Prueba NTSC en el banco de pruebas, con comprobación del orden de campos.
- [x] Discriminador sin bucles ni divisiones (tablas) y FIR plegado.
- [ ] Versión vectorizada (intrínsecos CEVA) del discriminador y del FIR.
- [ ] Rellenar `hal/pigeon_hal.c` a medida que se confirmen los [?].
