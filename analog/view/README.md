# analog_view: mostrar imagen en las Goggles V2

Mod de prueba de la **salida de imagen** del receptor analógico. Muestra en las pantallas un cuadro en grises (PGM). Más adelante recibirá los cuadros del receptor que corra en la radio.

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

Log del mod: `/blackbox/analog_view.log`. La imagen dura `ANALOG_VIEW_SECONDS` (90 s) y después el plano se vuelve transparente.

**Notas:**

- Arrancando `dji_gls_wm150_original` a mano no se cargan los mods de wtfos (msp-osd, low‑band). Para uso normal habría que empaquetarlo para modloader y comprobar que convive con msp-osd, que intercepta las mismas funciones y usa el mismo id de plano.
- El canal de vídeo del interfaz se puede seguir con `GlassVideoChnlUIManager::setNextVideoChannel` (1 reproducción, 3 vídeo en directo, 4 AV‑IN, según msp-osd).

## Siguiente paso

Conectarlo con el receptor: el código de la radio dejaría cada cuadro en memoria compartida y este mod lo copiaría al plano. **[?]** Qué región de memoria pueden ver a la vez la radio y Linux.
