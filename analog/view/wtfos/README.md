# analog-vrx (`wtfos-modloader`)

Paquete de carga limpia para `libanalog_view.so` en las DJI Goggles V2 con **wtfos**, evitando el reinicio de `/dev/watchdog` que ocurría al relanzar `dji_gls_wm150_original` manualmente.

## Instalación

```bash
sh analog/view/build.sh
sh analog/view/wtfos/install.sh
```

## Control en caliente (sin reiniciar)

- **Elegir fuente de vídeo (`/blackbox/analog_view.mailbox`):**
  - `vring:0B6DA000` — flujo continuo `video_ring_t` de Fase 4 (7,68 MB/s `int8` → decodificador CVBS baja latencia a 60/50 fps).
  - `0B6DA000` (o `file:/blackbox/test.box`) — buzón `frame_mailbox_t`.
  - `snap` — modo mosaico de capturas rápidas en ARM con DDC `−1,5 MHz` + filtro IQ ÷2.
- **Cambiar de canal en vivo (`/blackbox/analog_view.ch`):**
  ```bash
  adb shell 'echo R1 > /blackbox/analog_view.ch'
  ```
  Actualiza el Mini‑OSD (`ANALOG R1 5658MHZ`) y ejecuta `/blackbox/analog_tune R1` (RX‑only, `SILENT_IND=1`).
- **Activar espera de VSYNC (opcional):** `adb shell touch /blackbox/analog_view.vsync`.
- **Ocultar el plano y salir del bucle:** `adb shell touch /blackbox/analog_view.stop`.
- **Registro:** `/blackbox/analog_view.log`.

## Desinstalación

```bash
sh analog/view/wtfos/uninstall.sh
```
