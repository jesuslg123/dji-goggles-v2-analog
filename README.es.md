# Vídeo analógico en las DJI Goggles V2

[English](README.md) · **Español**

Ingeniería inversa de la radio de las DJI Goggles V2 (gl170, firmware 10.05.20.64, modo DIY) y un receptor experimental para que muestren **vídeo FPV analógico (FM, 5,8 GHz)** usando la radio interna en lugar del enlace digital de DJI.

El firmware de DJI **no** está en este repositorio (tiene copyright). Ver [docs/firmware-reference.md](docs/firmware-reference.md) para obtenerlo de tus propias gafas y comprobar los hashes.

Los documentos usan etiquetas de certeza: **[C]** confirmado (binario o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

[![Pantalla de las gafas grabada con un móvil: OSD de Betaflight sobre vídeo analógico, R1 5658 MHz](docs/img/goggles_live_r1.jpg)](docs/img/goggles_live_r1.mp4)

*La pantalla de las gafas hoy, grabada con un móvil (clic para el vídeo de 7 s): el OSD se lee, pero la imagen es en blanco y negro, con ruido, cortes y saltos.*

## Estado

**Experimental, todavía no apto para volar.** Funciona de extremo a extremo en hardware real: sintonía RX‑only, captura IQ y demodulación FM en un módulo de kernel, decodificación CVBS y visor dentro del interfaz de DJI (~43 fps).

### Limitaciones actuales

1. **Cortes y saltos de imagen.** En vivo la imagen se rompe en bandas horizontales, pierde el enganche y salta varias veces por segundo. Causas conocidas: la radio deja de escribir el anillo IQ ~3 ms cada ~20 ms (~15 % de la señal nunca se captura) **[C]**, y el visor en vivo re‑engancha mucho más que la decodificación *offline* del mismo flujo, por motivos aún sin aclarar **[?]**.
2. **Latencia sin medir [?].** Nadie ha medido todavía la latencia cámara → pantalla. Para volar hace falta bastante menos de ~25 ms.
3. **Un solo núcleo Cortex‑A7 [C]**, saturado: limita la FM a 5,12 Msps (imagen blanda, sin color en hardware). El demodulador SIMD32 más rápido compila pero aún no da abasto en vivo; de momento se usa el módulo de `1384b10`.
4. **Señal débil [I]:** con un VTX débil la imagen se llena de nieve; sin señal, el decodificador consume toda la CPU. Sin deénfasis.
5. **Una sola configuración probada:** unas gafas (10.05.20.64, modo DIY), sobre todo un Air65 NTSC en R1 y un dron PAL.
6. **Integración [S]:** arranque mediante ficheros en `/blackbox` y un *hook* de menú; sin interfaz de ajustes ni sesiones largas probadas.

Detalle en inglés: [README.md](README.md#current-limitations). Historial de la investigación: el análisis de la sesión 2026‑12‑08 está en [docs/sesion-2026-12-08-hallazgos-y-arquitectura.md](docs/sesion-2026-12-08-hallazgos-y-arquitectura.md) y el resumen general en [docs/analog-estado.md](docs/analog-estado.md).

## Estructura

```
.
├── README.md / README.es.md
├── analog/                código: receptor analógico, visor, módulo de kernel, sondas
└── docs/                  documentación de la investigación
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
| [firmware-reference.md](docs/firmware-reference.md) | Versiones del firmware, particiones de la radio, cómo obtenerlas y sus SHA‑256 |
| `img/` | Capturas de las primeras líneas de vídeo decodificadas |

## Cómo se ha hecho

Este proyecto se ha desarrollado con ayuda sustancial de asistentes de
programación con IA (Claude): código, análisis de capturas y binarios, y
borradores de la documentación. Los commits en los que han participado llevan
la línea `Co-Authored-By: Claude`. Toda afirmación **[C]** se comprobó en el
hardware o en los binarios; lo marcado **[I]**, **[S]** o **[?]** no, así que
tómalo como pista, no como hecho. Las revisiones y mediciones independientes
son especialmente bienvenidas. Si usas un agente de IA aquí, apúntalo a
[AGENTS.md](AGENTS.md).

## Seguridad

- Leer la dirección física `0x10420000` **reinicia las gafas** (violación del controlador TrustZone `f0480000.tzasc`). Las regiones Non‑Secure de `sdrs_log` y la SRAM `0xF8000000..0xFAF00000` se leen sin disparar TZASC.
- **No hace falta usar comandos AMT (`0x605`/`0x607`)**: usar siempre el modo oficial `SILENT_IND = 1` + `HDVT_SDR_CFG_ID_FREQ` (`SET_VT_CONFIG_INFO` / modo Broadcast), que fuerza silencio de transmisión en el R7 y L1.
- El trabajo de radio documentado es **solo de recepción**.
