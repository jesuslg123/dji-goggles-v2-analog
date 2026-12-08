# Plan de implementación: modo FPV analógico interno en las DJI Goggles V2

Plan práctico, ordenado por fases verificables, para volar un dron FPV analógico usando **únicamente la radio interna de 5,8 GHz** de las Goggles V2 (cero hardware externo, descartada la entrada AV‑IN), con **baja latencia** y activable desde el menú de las gafas.

El sustento técnico y las direcciones de binario detrás de cada decisión están en [sesion-2026-12-08-hallazgos-y-arquitectura.md](sesion-2026-12-08-hallazgos-y-arquitectura.md).

---

## Idea central (en pocas palabras)

Dentro de las gafas conviven dos entornos:

1. **El subsistema de Radio** (procesador ARM **Cortex‑R7** + tres DSP **CEVA**): recibe de las antenas un flujo crudo de **123 MB/s** (`30,72 Msps` IQ en `0xFAD76780`), demasiado grande para copiarlo entero a Linux en tiempo real.
2. **Android / Linux** (Cortex‑A7 con SIMD **ARM NEON**, donde viven `wtfos`, los menús y `msp-osd`): es fácil de programar y ya sabe pintar en pantalla, pero solo lee memoria de la radio a **~54 MB/s**.

En lugar de meter todo un receptor de televisión dentro de un chip CEVA cerrado (sin compilador público) o modificar en flash el firmware firmado `cp.img` (`PRAK`), **repartimos el trabajo usando tres puertas que ya trae el firmware de serie**:

```text
Antena 5,8 GHz
   │  1. Sintonía fija y segura (modo Espectador / Silencio oficial:
   │     TX apagado, sin saltos, 5270–5924 MHz)
   ▼
Subsistema de Radio — Cortex-R7 (compilador estándar arm-none-eabi-gcc)
   │  2. Mini-rutina inyectada en RAM en caliente (vía DATA_WRITE_REQ,
   │     sin tocar la flash): traslada el canal, demodula FM y diezma ÷4
   │     reduciendo 123 MB/s  ──►  7,68 MB/s en DDR compartida (0x0B6DA000)
   ▼
Android / Linux — Cortex-A7 + ARM NEON
   │  3. Lee esos 7,68 MB/s sin esfuerzo (~14 % del bus), decodifica líneas
   │     de vídeo al vuelo (sin esperar cuadros completos) y añade OSD
   ▼
Pantallas de las gafas (60 fps en NTSC / 50 fps en PAL, menú de canales R/F/A/B/E)
```

**Ventaja de seguridad:** todo vive en **memoria RAM volátil**. No se modifica ninguna partición de radio en flash; apagar y encender las gafas las devuelve siempre al estado original.

---

## Fases de implementación

Cada fase tiene un entregable concreto y un criterio claro de «hecho» antes de pasar a la siguiente.

### Fase 1 — Clavar la radio en el canal del VTX sin transmitir nada

- **Problema que resuelve:** de serie, sin una Caddx Vista enlazada, la radio salta cada 0,33 s entre 5745, 5839 y 5766 MHz.
- **Cómo se hace:** enviar por `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`) la configuración oficial `SET_VT_CONFIG_INFO` del modo *Audience / Broadcast* con `SILENT_IND = 1` (tag 10, transmisor apagado) y `FREQ = nf` (tag 1, donde `nf = MHz − 3186`, sintonizado **2 MHz por debajo del VTX** para esquivar la muesca DC del centro y dejar toda la excursión FM dentro de los ±9,6 MHz del filtro hardware).
- **Entregable:** utilidad ligera `analog_tune` (o script de prueba) ejecutable en las gafas.
- **Criterio de éxito:**
  1. Los registros RF en `0xF8000000` (`rfcfg.py`) muestran frecuencia fija en `f_VTX − 2 MHz` y ancho de banda de 20 MHz (`30,72 Msps`), sin saltos ni fases de 1,4 MHz.
  2. Diez volcados seguidos de `0xFAD76780` contienen todos la portadora FM continua del VTX.

---

### Fase 2 — Medir el anillo IQ real y validar la escritura en RAM del R7

- **Problema que resuelve:** confirmar dos datos físicos antes de escribir el puente en tiempo real:
  1. Dónde termina exactamente el búfer circular IQ que empieza en `0xFAD76780` (la SRAM llega hasta `0xFAF00000`; `0xFADC0000` era solo el corte de 512 KB de `sdrs_log`, y es muy probable que el anillo real mida `307 200` bytes = `76 800` muestras = **2,5 ms exactos**). Además, localizar si hay un registro o contador de posición de escritura.
  2. Confirmar en vivo que el comando oficial `DATA_WRITE_REQ` (`cmd_set = 3, cmd_id = 7`, función `0x10039300` del R7) y `SDR_DEBUG_READ` (`cmd_id = 6`) escriben y leen palabras de 32 bits en zonas libres de RAM del Cortex‑R7 y en `0x0B6DA000`.
- **Entregable:** herramienta de sonda `r7_poke_test` y mapa exacto `[inicio..fin]` del anillo IQ.
- **Criterio de éxito:**
  1. Longitud exacta del anillo IQ medida en bytes/muestras sin costuras inesperadas.
  2. Escritura y lectura verificada de un valor testigo (`0xDEADBEEF`) en RAM libre de radio vía `DATA_WRITE_REQ` sin reiniciar ni desestabilizar las gafas.

---

### Fase 3 — Adaptar el receptor `analog_rx` para vuelo FPV real (baja latencia)

- **Problema que resuelve:** el código actual de `analog/` funciona con cartas sintéticas, pero tiene tres frenos para volar de verdad:
  1. No filtra ni centra el canal antes del discriminador FM (mete ruido de canales vecinos y sufre *clicks* si roza la muesca DC o los bordes de ±9,6 MHz).
  2. Espera dos campos entrelazados perfectos antes de publicar un cuadro: eso añade **33–40 ms de latencia** y, con cámaras micro‑FPV CMOS (como la del BetaFPV Air65, que suelen emitir **240p/288p sin entrelazado real**), descarta el 100 % de los cuadros e invierte la polaridad cada 150 ms.
  3. Si se pierde un pulso vertical en un giro detrás de un obstáculo, congela la imagen en lugar de mostrar nieve en vivo.
- **Cómo se hace (desarrollado y validado primero en el Mac con capturas reales):**
  - Añadir **rotación compleja (+2 MHz) + filtro paso bajo IQ con diezmado ÷2** antes del discriminador FM (mejora ~3 dB la sensibilidad y reduce a la mitad el coste del `atan2`).
  - Cambiar `cvbs_decoder` a **modo de baja latencia por líneas/campos (<5 ms)**: pintar cada línea según llega, soportar **240p/288p progresivo** y mantener barrido continuo (*free‑run*, mostrando nieve real en cortes de señal en vez de pantalla congelada).
  - Detectar polaridad por enganche horizontal HSYNC (<3 ms) en lugar de esperar cuadros completos.
  - Optimizar el tramo de Linux con intrínsecos **ARM NEON**.
- **Entregable:** `analog_rx` v2 pasando tanto los tests sintéticos como las capturas reales del VTX de la Fase 1, con banco de pruebas de señal 240p no entrelazada y microcortes de RF.
- **Criterio de éxito:** decodificación limpia de capturas continuas reales del VTX a 60 campos/s en menos del 20 % de un núcleo Cortex‑A7.

---

### Fase 4 — Puente en tiempo real Radio (Cortex‑R7) → Linux (`0x0B6DA000`)

- **Problema que resuelve:** bajar el caudal de 123 MB/s a un flujo ligero que Linux pueda leer en continuo sin perder muestras.
- **Cómo se hace:**
  - Compilar con `arm-none-eabi-gcc` una rutina compacta y sin dependencias para el **Cortex‑R7** (que en modo `SILENT_IND = 1` no tiene enlace digital H.264/AES que atender).
  - Inyectarla en RAM mediante `DATA_WRITE_REQ` y engancharla a una tarea periódica/hilo libre del R7.
  - La rutina sigue el anillo `0xFAD76780`, aplica traslación + discriminador FM + diezmado ÷4 y escribe muestras de vídeo FM a **7,68 Msps (7,68 MB/s)** con contador de posición en un anillo dentro de **`0x0B6DA000`** (evitando `0x11F00000`, que contenía `.data` de `XC4500 #1`).
  - *(Optimización opcional posterior: si el presupuesto de CPU del R7 alcanza holgadamente, mover también el sincronismo de línea al propio R7 o escribir directo al plano `LCDC` para bajar aún más la latencia).* 
- **Entregable:** binario `r7_fm_bridge.bin` + cargador en caliente desde Linux.
- **Criterio de éxito:** flujo continuo en `0x0B6DA000` sin vueltas perdidas (`0 laps`) leído desde Linux por `mmap(/dev/mem)` durante >10 minutos seguidos.

---

### Fase 5 — Visor estable a 60 fps e integración en el menú de las gafas (`wtfos`)

- **Problema que resuelve:** eliminar los cuelgues/reinicios a los ~6 s de las pruebas anteriores y dar una experiencia integrada para volar sin usar `adb`.
- **Cómo se hace:**
  1. **Carga limpia con `wtfos-modloader`:** integrar `libanalog_view.so` en el arranque normal del servicio `dji_gls_wm150` (igual que `msp-osd`), sin matar el proceso a mano para no disparar `/dev/watchdog` ni romper `RCCommon`.
  2. **Double‑buffering NV12 real a 60 fps:** usar los dos buffers ION (`fb[0]` y `fb[1]`) de tamaño ajustado (`768 × 480` / `768 × 576` NV12 ≈ 550–660 KB en lugar de 4,66 MB), alternando `duss_hal_display_push_frame` sincronizado con `duss_hal_display_wait_sync_signal` para cero *tearing* y mínima latencia.
  3. **Opción en el menú actual de las gafas (sin reiniciar):**
     - Al activar **«Modo Analógico»**: detiene el liveview digital (`gs_lv_src_cp_stop_liveview`), activa sintonía silenciosa en el último canal guardado, inyecta/arranca el puente en RAM y abre el plano de vídeo analógico.
     - Con el **joystick 5D** (izquierda/derecha = canal 1..8, arriba/abajo = banda R/F/A/B/E): cambia `nf` al instante y muestra en esquina un mini‑OSD con banda, canal, MHz y nivel de señal.
     - Al salir del modo analógico: desactiva el plano, para el puente y devuelve el control al modo digital normal en menos de 1 segundo.
- **Entregable:** paquete instalable `wtfos` (`analog-vrx`) listo para usar en campo.
- **Criterio de éxito:** sesión continua de >15 minutos cambiando de canales con el botón 5D, imagen fluida a 60 fps, baja latencia apta para volar el Air65 y 0 reinicios.

---

## Resumen rápido de dependencias y riesgos por fase

| Fase | Qué se necesita para probarla | Riesgo | Plan B si surge un obstáculo |
|---|---|---|---|
| **1. Sintonía fija RX‑only** | Gafas por ADB + VTX encendido | Muy bajo (API oficial de modo Audience con `SILENT_IND=1`) | Activar el barrido/escucha desde el propio proceso `dji_gls_wm150` interceptando `modem_ctrl` |
| **2. Anillo IQ y `DATA_WRITE_REQ`** | Gafas por ADB (solo RAM) | Bajo (si una dirección falla, un apagado limpia todo) | Si el R7 tuviera MPU estricta sobre `.text`, usar su región RWX/datos o un micro‑stub de 30 instrucciones en `XC4500` (`core != 0` / `/dev/fmem`) |
| **3. `analog_rx` baja latencia + 240p** | Solo el Mac + capturas de Fase 1 | Nulo | Ajustar ancho del filtro y constantes del flywheel con tus capturas reales |
| **4. Puente R7 → Linux (`7,68 MB/s`)** | `arm-none-eabi-gcc` (ya instalado) + Gafas | Medio (ajustar presupuesto de CPU a 30,72 Msps) | Diezmar ÷4 con discriminador diferencial entero sin tabla (`I·dQ − Q·dI`) en ~6 instrucciones por muestra, o repartir con `XC4500` |
| **5. Mod `wtfos` + Menú + 60 fps** | NDK (ya instalado) + Gafas | Bajo (misma técnica probada por `msp-osd`) | Tecla rápida dedicada (pulsación larga atrás/5D) antes de pulir el XML del menú |
