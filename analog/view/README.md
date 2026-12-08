# analog_view: mostrar imagen en las Goggles V2

Mod de prueba de la **salida de imagen** del receptor analógico. Muestra en las pantallas un cuadro en grises (PGM). Más adelante recibirá los cuadros del receptor que corra en la radio.

> **Nota de revisión (2026‑12‑08):** ver [../../docs/sesion-2026-12-08-hallazgos-y-arquitectura.md](../../docs/sesion-2026-12-08-hallazgos-y-arquitectura.md).
> - **Causa de los cuelgues/reinicios a los ~6 s identificada [C/I]:** `libduml_hal.so` / `libduml_frwk.so` abren `/dev/watchdog` (`Watchdog_Init`/`Watchdog_Feed`) y solo ceden el watchdog al kernel al salir por `SIGINT`; parar `dji_gls_wm150` y lanzar `dji_gls_wm150_original` a mano desde `adb` rompe el ciclo de watchdog y `RCCommon`. Debe cargarse siempre mediante `wtfos-modloader`.
> - **Latencia y estabilidad de refresco:** `analog_view.c` reserva hoy `2 × 4,66 MB` pero hace `push_frame` una sola vez sobre `fb[0]` y sobreescribe `va[0]` en caliente con `mem_sync` cada 8 ms. Debe cambiarse a **double‑buffering real** (`fb[0]` ↔ `fb[1]`, `768 × 480/576` NV12 = ~550–660 KB por buffer) sincronizado con `duss_hal_display_wait_sync_signal`.
> - **Dirección del buzón:** no usar `0x11F00000` (pisa `.data` de `XC4500 #1`); usar `0x0B6DA000`.

Etiquetas: **[C]** confirmado, **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Resultado (2026‑12‑02)

**[C] Funciona.** Con el mod cargado en el interfaz de las gafas, la carta de ajuste decodificada por `analog_rx` (`analog/build/clean.pgm`, 720 × 576) **se ve en las pantallas**, confirmado por el usuario. `push_frame` devuelve 0 y el interfaz sigue funcionando.

## Cómo funciona

Mismo método que [fpv-wtf/msp-osd](https://github.com/fpv-wtf/msp-osd) (`jni/hw/dji_display.c`, `jni/displayport_osd_shim.c`), reimplementado sin copiar código (msp-osd es GPL‑3):

1. Se carga **dentro de `dji_gls_wm150_original`**. El interfaz tiene `/dev/dmi_display_tx` en exclusiva, así que una app aparte no puede pintar (probado con `test_disp`).
2. Intercepta dos funciones de `libduml_hal.so`:
   - `duss_hal_mem_alloc`: la primera llamada da el manejador ion del interfaz;
   - `duss_hal_display_aquire_plane`: cuando el interfaz reserva su plano 5, da la instancia de pantalla.
3. Un hilo propio espera esos manejadores (en la prueba llegaron a los 1,1 s) y:
   - reserva un plano extra (`aquire_plane` con modo 6 en V2, id pedido 6);
   - configura la mezcla: `is_enable 1`, `blending_alg 1`, `order 2`, sin alfa global, `voffset 575`;
   - reserva 2 búferes ion de `0x473100` bytes (1440 × 810 × 4) y los mapea;
   - dibuja en el búfer 1, lo copia al 0 y hace **un único `push_frame`** del búfer 0. Las actualizaciones posteriores se escriben directamente en el búfer 0, que el hardware sigue leyendo.
4. Formato en V2: `DUSS_PIXFMT_RGBA8888_GOGGLES_V2` = **20012**, 1440 × 810, stride 5760. Bytes por píxel: **B, G, R, A invertido** (0 = opaco, 255 = transparente).

| Hecho | Certeza |
|---|---|
| Estructura `duss_frame_buffer`: empieza por `duss_object { int ref_count; void *lock; void (*on_released)(); }`. Sin `ref_count`, `push_frame` lee el formato como búfer y el interfaz se cae (`SIGSEGV` en `duss_hal_mem_get_size(0x4e2c)`) | [C] tombstone del primer intento |
| La imagen sale encajada a toda la altura del plano (810 filas) y centrada | [C] visto por el usuario / [S] colocación exacta en cada ojo |
| Qué hace exactamente el modo de plano 6 y el valor de `voffset` en V2 | [?] |

## Probarlo a mano

```bash
./build.sh
```

```bash
adb push dist/libanalog_view.so /tmp/libanalog_view.so
```

```bash
adb push ../build/clean.pgm /blackbox/analog_view.pgm
```

Para el interfaz normal y arranca uno con el mod. La sesión de `adb` tiene que quedarse abierta: si se cierra, el interfaz arrancado a mano muere.

```bash
adb shell 'setprop dji.glasses_wm150_service 0; sleep 3; cd /system/bin; LD_PRELOAD=/tmp/libanalog_view.so exec dji_gls_wm150_original -g -f'
```

Para volver a la normalidad (con modloader, msp-osd, etc.):

```bash
adb shell 'kill $(busybox pidof dji_gls_wm150_original); sleep 3; setprop dji.glasses_wm150_service 1'
```

Log del mod: `/blackbox/analog_view.log`. La imagen dura `ANALOG_VIEW_SECONDS` (45 s) y después el plano se oculta. Modo de píxel en `/blackbox/analog_view.cfg`: `rgba` (por defecto, 1440 × 810), `nv12` (720 × 576 centrado) o `y8` (no admitido por la pantalla).

**Notas:**

- Arrancando `dji_gls_wm150_original` a mano no se cargan los mods de wtfos (msp-osd, low‑band). Para uso normal habría que empaquetarlo para modloader y comprobar que convive con msp-osd, que intercepta las mismas funciones y usa el mismo id de plano.
- El canal de vídeo del interfaz se puede seguir con `GlassVideoChnlUIManager::setNextVideoChannel` (1 reproducción, 3 vídeo en directo, 4 AV‑IN, según msp-osd).

## Formatos y memoria (2026‑12‑02, en hardware)

| Hecho | Certeza | Evidencia |
|---|---|---|
| El plano extra acepta **NV12** (`DUSS_PIXFMT_YUV8_SP420_YUV` = 2) de 720 × 576, stride 768, sin escalar: la carta se ve más pequeña y centrada | [C] | visto por el usuario, `push_frame` 0 |
| `DUSS_PIXFMT_SINGLE_PLANE_8BIT` (40000, solo luma) **no se admite** | [C] | `push_frame` −1001 |
| Los búferes ion del mod están en la memoria física **0x18825000 y 0x18C99000**, las mismas direcciones en dos arranques distintos, fuera de las zonas ion del device tree (0x13F00000–0x17300000, 0x1B300000–0x1B700000) | [C] | log del mod |
| Esa memoria la lee el motor de pantalla (lado del R7) a partir de la dirección física que le pasa Linux, así que los maestros de bus del lado de la radio llegan a ella | [I] | `push_frame` funciona con esos búferes |
| Si los DSP de la radio pueden direccionar esa memoria | [?] | mapa de direcciones de los DSP desconocido |
| **Linux puede mapear la DDR del módem** con `mmap` de `/dev/mem` (solo lectura); `/dev/fmem` no admite `mmap` | [C] | `physmap` sobre 0x0B6DA000 y 0x11A00000, datos iguales a `dd` |
| Copia desde esa DDR mapeada: **~54 MB/s** (con o sin `O_SYNC`) → 7,7 ms por cuadro de luma 720 × 576, ~19 % de un núcleo a 25 fps | [C] | `physmap ... bench` |

`physmap.c` es la herramienta de esas medidas (solo lectura; usar solo direcciones de las regiones de `sdrs_log`).

## Intercambio de cuadros radio → Linux (diseño)

Opción elegida **[S]**, porque no exige que la radio conozca direcciones de Linux:

1. El receptor en la radio escribe cada cuadro (luma 720 × 576, 8 bits) en un anillo de 2–3 cuadros dentro de **DDR del módem** que controle su propio firmware. Delante va una cabecera con magic, ancho, alto, stride, contador de secuencia por cuadro y cuadro listo.
2. El mod de Linux mapea esa zona con `/dev/mem`, sondea el contador (p. ej. cada 5 ms) y copia la luma del último cuadro completo al plano Y del búfer **NV12** que se muestra. La crominancia es fija a 128 y el `push_frame` se hace una sola vez.
3. Coste en Linux medido: ~8 ms por cuadro de copia.

Pendiente **[?]**: qué dirección de la DDR del módem usará el firmware propio de la radio para ese anillo. Debe ser una zona que el firmware de serie no use, o que el firmware propio reserve. La convención (dirección fija y formato de cabecera) se fija cuando exista el código de la radio.

## Siguiente paso

Conectarlo con el receptor siguiendo el diseño de arriba en cuanto haya código de radio que escriba cuadros.

## Modos con el receptor (2026‑12‑02)

`/blackbox/analog_view.mailbox` elige de dónde salen los cuadros:

| Contenido del fichero | Modo | Estado |
|---|---|---|
| (no existe) | cuadro estático de `/blackbox/analog_view.pgm` o patrón de prueba, 45 s | **[C]** funciona |
| `HEXADDR` (0x0B6DA000, 0x11A00000 o 0x11F00000, alineada a 4 KB) | vivo: copia el cuadro más reciente del buzón del DSP (`include/frame_mailbox.h`) | compila; sin DSP no se puede probar **[?]** |
| `file:/ruta` | vivo desde un fichero (con `dist/mailbox_feed` como radio falsa) | se vio moverse la línea; luego las gafas se colgaron **[C]** |
| `snap` | instantáneas: lee el buffer de IQ, decodifica en el ARM y pinta franjas rotando | sin verificar **[?]** |

Parar: `touch /blackbox/analog_view.stop`. Registro: `/blackbox/analog_view.log` (cada 2–3 s). `touch /blackbox/analog_view.nosync` desactiva la sincronización de caché por cuadro (más rápido). Ver el estado de fiabilidad en `analog/README.md`, «Estado final del visor».
