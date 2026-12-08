# VRX-Firm-Image: vídeo analógico en las DJI Goggles V2

Ingeniería inversa de la radio de las DJI Goggles V2 (gl170, firmware 10.05.20.64, modo DIY) y un receptor experimental para que muestren **vídeo FPV analógico (FM, 5,8 GHz)** usando la radio interna en lugar del enlace digital de DJI.

El repositorio contiene dos cosas distintas:

1. **El firmware de referencia**: el sistema de archivos de las gafas (Android 6) y las particiones de la radio, para consulta. No se modifica.
2. **El trabajo propio**: el receptor `analog_rx` (en `analog/`), las sondas de captura y la documentación de lo investigado.

Los documentos usan etiquetas de certeza: **[C]** confirmado (binario o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Estado en pocas líneas

- El receptor (FM, filtro y decodificador PAL/NTSC en C solo con enteros) **funciona con señal sintética** en el Mac. **Todavía no se ha validado con una señal real.**
- La **salida de imagen en las gafas está probada**: un mod dentro del interfaz (`analog/view/`) muestra cuadros decodificados por `analog_rx`.
- El búfer IQ de la radio (`0xFAD76780`) y los registros de RF (`0xF8000000`) están localizados. Desde Linux no hay un camino para leer el IQ en tiempo real.
- La capa de hardware para los DSP CEVA (`analog/hal/pigeon_hal.c`) **no está escrita a propósito**, porque faltan direcciones y formatos. Tampoco hay toolchain de CEVA.

El estado completo y los caminos posibles están en [docs/analog-estado.md](docs/analog-estado.md).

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
| [analog-estado.md](docs/analog-estado.md) | Resumen de lo que se sabe, caminos posibles (entrada AV, AMT, código propio en los DSP) y próximos pasos |
| [radio-rx-chain.md](docs/radio-rx-chain.md) | Cadena de recepción de la radio, de la antena a la pantalla, con evidencias |
| [radio-bench.md](docs/radio-bench.md) | Qué se puede observar de la radio en un banco de pruebas, solo en recepción |
| `img/` | Capturas de las primeras líneas de vídeo decodificadas |

### `radio_partitions/`

Copias de solo lectura de las particiones `dsp`, `rtos` y `cp` de las gafas, con los módulos descifrados (DSP CEVA X1643, XC4500 y RTOS del Cortex‑R7), sus cabeceras y sus SHA‑256. Ver [radio_partitions/README.md](radio_partitions/README.md).

### Rootfs original

Son `bin/`, `xbin/`, `lib/`, `etc/`, `fonts/`, `usr/`, `gui/` y los archivos sueltos de la raíz: el sistema de archivos de las gafas (`full_pigeon_wm170_gls-userdebug`, Android 6.0, build del 2021‑02‑24) tal como se extrajo de la imagen. Sirve para consultar los binarios y las librerías de DJI (por ejemplo `libduml_hal.so`, que usa `analog_view`). No se edita.

## Seguridad

- Leer la dirección física `0x10420000` **reinicia las gafas**. Las regiones de `sdrs_log` se pueden leer sin problema.
- Los comandos AMT `0x605`/`0x607` podrían activar la transmisión. No se deben usar sin vigilar el espectro.
- El trabajo de radio documentado es **solo de recepción**.
