# VRX-Firm-Image: vídeo analógico en las DJI Goggles V2

Ingeniería inversa de la radio de las DJI Goggles V2 (gl170, firmware 10.05.20.64, modo DIY) y un receptor experimental para que muestren **vídeo FPV analógico (FM, 5,8 GHz)** usando la radio interna en lugar del enlace digital de DJI.

El repositorio contiene dos cosas distintas:

1. **El firmware de referencia**: el sistema de archivos de las gafas (Android 6) y las particiones de la radio, para consulta. No se modifica.
2. **El trabajo propio**: el receptor `analog_rx` (en `analog/`), las sondas de captura y la documentación de lo investigado.

Los documentos usan etiquetas de certeza: **[C]** confirmado (binario o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Estado en pocas líneas

- **Objetivo fijado (2026‑12‑08):** modo analógico 5,8 GHz **100 % con la radio interna (sin hardware externo, descartada la entrada AV‑IN)**, priorizando **mínima latencia** para vuelo FPV y conmutable desde el menú de las gafas.
- El receptor (`analog_rx`) ya enganchó horizontalmente y decodificó líneas reales NTSC de un VTX en volcados (`F1`), y la salida de imagen dentro de `dji_gls_wm150` (`analog/view/`) está probada en las pantallas.
- **Nuevos hallazgos clave en binarios (2026‑12‑08):**
  - **Sintonía fija y segura sin AMT (`SILENT_IND=1` + `nf`):** el modo Broadcast/Audience (`SET_VT_CONFIG_INFO` por `/dev/dmi_msg_local_cmd`) detiene el salto de búsqueda, apaga el transmisor RF y sintoniza de serie cualquier frecuencia entre **5270 y 5924 MHz** (todos los canales FPV A/B/E/F/R/L) **[C]**.
  - **Formato y mapa de memoria de los DSP CEVA resueltos [C]:** bloques de 32 bytes `(tipo, tamaño, dsp_addr)` en `cp_X164a/X450a/X451a.bin`; confirmado mapeo físico 1:1 hacia `0xFAD76780` y DDR, y detectado que `0x11F00000` pisa `.data` de `XC4500 #1` (`0x11F84E40`), por lo que el intercambio debe ir en `0x0B6DA000`.
  - **Escritura arbitraria oficial en RAM del Cortex‑R7 y DSPs (`DATA_WRITE_REQ`) [C]:** `cmd_set=3, cmd_id=7` por `/dev/dmi_msg_local_cmd` ejecuta `*(uint32_t *)addr = value` sin filtro en el propio R7 (`0x10039300`, saltándose TZASC y `PRAK` en RAM volátil y permitiendo código ARMv7‑R con `arm-none-eabi-gcc`).
  - **Causa de reinicios identificada [C/I]:** lectura de `0x10420000` bloqueada por TrustZone `TZASC` (`f0480000.tzasc`); reinicios a los ~6 s en el visor explicados por `/dev/watchdog` (`libduml_hal.so`) al relanzar el interfaz fuera de `wtfos`.
  - **Replanteamiento de arquitectura:** pasar de esperar cuadros entrelazados completos en CEVA a **sintonía desplazada ~2 MHz (esquivando muesca DC) + filtrado IQ ÷2 previo al discriminador + renderizado por campo/línea de baja latencia (<5–8 ms, compatible con cámaras FPV 240p/288p)**, evaluando *hot-patching* en RAM con micro-stub diezmador (**Thin‑DSP + Linux ARM NEON**) antes de depender de un toolchain CEVA o de re-firmar `cp.img`.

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
