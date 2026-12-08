# VRX-Firm-Image: vídeo analógico en las DJI Goggles V2

Ingeniería inversa de la radio de las DJI Goggles V2 (gl170, firmware 10.05.20.64, modo DIY) y un receptor experimental para que muestren **vídeo FPV analógico (FM, 5,8 GHz)** usando la radio interna en lugar del enlace digital de DJI.

El repositorio contiene dos cosas distintas:

1. **El firmware de referencia**: el sistema de archivos de las gafas (Android 6) y las particiones de la radio, para consulta. No se modifica.
2. **El trabajo propio**: el receptor `analog_rx` (en `analog/`), las sondas de captura y la documentación de lo investigado.

Los documentos usan etiquetas de certeza: **[C]** confirmado (binario o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Estado en pocas líneas

- **Objetivo fijado (2026‑12‑08):** modo analógico 5,8 GHz **100 % con la radio interna (sin hardware externo, descartada la entrada AV‑IN)**, priorizando **mínima latencia** para vuelo FPV y conmutable desde el menú de las gafas.
- **Verificado en hardware (2026‑12‑08, Fases 1–3):**
  - **Sintonía fija RX‑only funcionando en vivo (`analog/probe/analog_tune.c`) [C]:** vía `dji_mb_ctrl` (`cmd_set=0x09, cmd_id=0x0D` al host `0x0E00`, `SILENT_IND=1`, `LO = f_VTX − 2 MHz`). Confirmado con `rfcfg.py` en R1 (`nf=2470`, 5656 MHz, 30,72 Msps, `bw=4`, cero saltos y TX silenciado).
  - **OSD real de Betaflight decodificado con nitidez (`docs/img/r1_osd_phase1.png`) [C]:** con `analog_rx` v2 (DDC complejo + filtro IQ de media banda ÷2 + decodificador CVBS de baja latencia compatible con 240p/288p y *free‑run*), 7 de 10 volcados en R1 engancharon horizontalmente y decodificaron texto legible (`3.8V DE65PRO HOR`, `FLY 00:00`).
  - **Anillo IQ y seguridad de memoria [C]:** confirmado que el anillo en `0xFAD76780` continúa vivo más allá de `0xFADC0000` y `0xFADC1780` (al menos hasta `0xFADC8000`, >334 KB); leer hasta `0xFAF00000` reinicia las gafas. Corregido `ANALOG_MAILBOX_BASE` a `0x0B6DA000` para no pisar `.data` de `XC4500 #1`.
- **Qué falta para vídeo continuo en vivo:**
  1. **Fase 4 (puente en tiempo real Radio → Linux):** reducir en origen el flujo IQ de 123 MB/s a un flujo continuo legible por Linux (~7,68 MB/s en `0x0B6DA000`) para pasar de volcados de ~2,5 ms (~34 líneas) a cuadros completos a 60/50 fps.
  2. **Fase 5 (visor `wtfos` estable):** integrar `libanalog_view.so` en el arranque normal de `dji_gls_wm150` (sin matar el proceso, evitando `/dev/watchdog`), activar *double‑buffering* NV12 sincronizado a VSYNC y añadir el selector de bandas/canales con el joystick 5D.

El análisis completo de la sesión 2026‑12‑08 está en [docs/sesion-2026-12-08-hallazgos-y-arquitectura.md](docs/sesion-2026-12-08-hallazgos-y-arquitectura.md) y el resumen general en [docs/analog-estado.md](docs/analog-estado.md).

## Estructura

```
.
├── README.md              este archivo
├── analog/                ★ código propio: receptor analógico
├── docs/                  ★ documentación de la investigación
├── radio_partitions/      ★ particiones de la radio volcadas y descifradas
│
├── bin/ xbin/ lib/        ┐
├── etc/ fonts/ usr/       │ rootfs original de las gafas
├── gui/                   │ (un solo commit de importación; solo referencia)
├── build.prop             │
├── recovery-from-boot.p   │
├── vendor                 │
└── [SYS]/                 ┘
```

### `analog/`: receptor de vídeo analógico

Detalle en [analog/README.md](analog/README.md).

| Carpeta | Contenido |
|---|---|
| `include/`, `src/` | Pipeline DSP: discriminador FM con CORDIC (`fm_demod`), FIR paso bajo con diezmado ÷2 (`fir_decim`), decodificador de vídeo compuesto (`cvbs_decoder`) y la integración (`analog_rx`). También el anillo IQ (`iq_ring.h`) y el buzón de cuadros (`frame_mailbox.h`). |
| `hal/` | Capa de hardware del chip Pigeon: interfaz (`pigeon_hal.h`), bucle del DSP (`dsp_main.c`) y configuración del destino (`target_config*.h`). |
| `test/` | Pruebas en el Mac: un generador de señal PAL/NTSC modulada en FM y pruebas del pipeline, el anillo IQ, el buzón y el bucle DSP. |
| `view/` | `analog_view`: el mod que pinta los cuadros en las pantallas de las gafas. Ver [analog/view/README.md](analog/view/README.md). |
| `probe/` | Sondas y análisis en hardware: scripts de captura (`*.sh`), análisis IQ y espectro (`*.py`), `iq_find.c` y las capturas en `captures/`. Ver [analog/probe/README.md](analog/probe/README.md). |
| `tools/` | Generadores de los coeficientes del FIR y de las tablas FM. |

Compilar y probar en el host:

```bash
cd analog && make test
```

Los resultados se escriben en `analog/build/`, que no está versionado.

### `docs/`

| Documento | Tema |
|---|---|
| [plan-implementacion-analogico.md](docs/plan-implementacion-analogico.md) | ★ **Plan de implementación paso a paso** (5 fases) para conseguir el modo analógico interno de baja latencia |
| [sesion-2026-12-08-hallazgos-y-arquitectura.md](docs/sesion-2026-12-08-hallazgos-y-arquitectura.md) | ★ Revisión crítica (2026‑12‑08): mapa de secciones CEVA, sintonía segura Broadcast/Silent, correcciones de bugs y nueva arquitectura de baja latencia |
| [analog-estado.md](docs/analog-estado.md) | Resumen general del estado del proyecto, lo medido en el banco y hoja de ruta actualizada |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | Cadena de recepción de la radio, de la antena a la pantalla, con evidencias |
| [radio-bench.md](docs/radio-bench.md) | Qué se puede observar de la radio en un banco de pruebas, solo en recepción |
| `img/` | Capturas de las primeras líneas de vídeo decodificadas |

### `radio_partitions/`

Copias de solo lectura de las particiones `dsp`, `rtos` y `cp` de las gafas, con los módulos descifrados (DSP CEVA X1643, XC4500 y RTOS del Cortex‑R7), sus cabeceras y sus SHA‑256. Ver [radio_partitions/README.md](radio_partitions/README.md).

### Rootfs original

Son `bin/`, `xbin/`, `lib/`, `etc/`, `fonts/`, `usr/`, `gui/` y los archivos sueltos de la raíz: el sistema de archivos de las gafas (`full_pigeon_wm170_gls-userdebug`, Android 6.0, build del 2021‑02‑24) tal como se extrajo de la imagen. Sirve para consultar los binarios y las librerías de DJI (por ejemplo `libduml_hal.so`, que usa `analog_view`). No se edita.

## Seguridad

- Leer la dirección física `0x10420000` **reinicia las gafas** (violación del controlador TrustZone `f0480000.tzasc`). Las regiones Non‑Secure de `sdrs_log` y la SRAM `0xF8000000..0xFAF00000` se leen sin disparar TZASC.
- **No hace falta usar comandos AMT (`0x605`/`0x607`)**: usar siempre el modo oficial `SILENT_IND = 1` + `HDVT_SDR_CFG_ID_FREQ` (`SET_VT_CONFIG_INFO` / modo Broadcast), que fuerza silencio de transmisión en el R7 y L1.
- El trabajo de radio documentado es **solo de recepción**.
