# Sonda IQ: encontrar dónde viven las muestras IQ

Objetivo: localizar en memoria el búfer donde el frontal digital (Rx DFE) deja las muestras IQ. Es el dato **[?]** número 1 de `hal/pigeon_hal.h`.

Etiquetas: **[C]** confirmado, **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Por qué este método

- La búsqueda estática de direcciones de registros en las imágenes no da resultados limpios: en el R7 las direcciones se forman con instrucciones, y en los DSP habría que desensamblar código CEVA, para el que no hay herramientas públicas.
- **[C]** El kernel de las gafas tiene el driver `fmem`, y los scripts de serie leen memoria física con él (`bin/dump_p1_bw.sh`: `busybox dd if=/dev/fmem … skip=`).
- **[C]** `bin/sdrs_log` ya trae una tabla de regiones de memoria de los DSP que vuelca con `busybox dd if=/dev/fmem bs=1K skip=<dir/1024> count=<KB>` cuando muere un DSP ("FATAL: DSP DIED, START MEMORY DUMP!", directorio `/blackbox/sdrs_log/dsp_crash`).

Así que la estrategia es empírica: volcar esas regiones mientras la radio recibe y buscar en el Mac las zonas que se comportan como IQ.

## Regiones (de `bin/sdrs_log`)

| Dirección | Tamaño | Qué es |
|---|---|---|
| `0xF8000000` | 64 KB | **[S]** memoria interna de un DSP (rango 0xF8–0xFA no está en el device tree de Linux) |
| `0xF8800000` | 512 KB | **[S]** ídem |
| `0xF9000000` | 512 KB | **[S]** ídem |
| `0xFAC52000` | 88 KB | **[S]** ídem |
| `0xFAD40000` | 512 KB | **[S]** ídem |
| `0xFFFC0000` | 16 KB | **[C]** SRAM compartida: el device tree declara `modem,top_share = <0xfffc1000 0x1000>` |
| `0x0B6DA000` | 5120 KB | **[C]** DDR dentro de `modem_rsv_region@0` (0x08000000–0x13F00000) |
| `0x118FF000` | 4 KB | **[C]** ídem |
| `0x11A00000` | 4100 KB | **[C]** ídem |
| `0x11F00000` | 4096 KB | **[C]** ídem |

**[S]** Las regiones 0xF8–0xFA parecen ir por parejas con las de DDR (una por DSP), por el orden de la tabla. No está verificado.

## Uso

En las gafas (adb shell, root con wtfos):

```bash
adb push analog/probe/iq_probe.sh /blackbox/iq_probe.sh
```

Primera prueba, una sola región pequeña, para comprobar que leer memoria de un DSP en marcha no da problemas:

```bash
adb shell 'REGIONS="F8000000:64" sh /blackbox/iq_probe.sh 1'
```

Si va bien: dos volcados de las memorias de los DSP (~1,7 MB cada uno), **con la radio recibiendo**:

```bash
adb shell 'sh /blackbox/iq_probe.sh 2'
```

```bash
adb pull /blackbox/iqprobe
```

En el Mac:

```bash
make -C analog build/iq_find
```

```bash
analog/build/iq_find -s 30720000 iqprobe/s*_dsp_mem_*.bin
```

Para incluir las regiones de DDR (~15 MB por volcado) usa `SET=all`.

**Precaución [S]:** la herramienta de serie solo lee las regiones 0xF8–0xFA *después* de que un DSP haya caído. Leerlas con los DSP en marcha no se ha probado: podría cortar el enlace o, en el peor caso, colgar el bus hasta reiniciar. El script solo lee, nunca escribe.

## Experimentos sugeridos

1. **Gafas enlazadas con la Vista** (señal OFDM): buscar zonas `gauss` vivas. Es el IQ normal del enlace DJI.
2. **Gafas sin enlace** (solo ruido del receptor): también `gauss` vivo, pero con RMS menor. Si cambia el RMS entre 1 y 2, eso confirma que el búfer es la entrada de antena.
3. **VTX analógico encendido cerca, en una frecuencia que las gafas tengan sintonizada** (por ejemplo, con el mod low‑band): buscar `const-env` vivo, que es el FM analógico. La columna `freq` da el desvío medio de portadora.
4. Repetir con el VTX en otra frecuencia del canal y ver si `freq` se mueve en consonancia. Eso confirma también la frecuencia de muestreo.

## Qué detecta `iq_find`

Lee cada ventana (2048 bytes por defecto) como pares I,Q de 16 bits (`-f s8` para 8 bits) y exige que sea plausible como IQ:

- Media cercana a cero.
- Potencia I/Q equilibrada.
- Correlación I/Q baja.
- Pocos ceros.
- Nivel de 8 a 12 000 de RMS.

Si pasa, la clasifica:

| Clase | Criterio | Qué suele ser |
|---|---|---|
| `gauss` | \|z\|⁴/(\|z\|²)² ≈ 2 | OFDM del enlace DJI o ruido del receptor |
| `const-env` | ≈ 1 | FM analógico, tono |
| `tone-table` | envolvente constante con paso de fase perfectamente regular | twiddles de la FFT, tablas de oscilador (estáticas). Si sale viva, es un tono real. |

Con dos volcados o más, solo se listan las zonas que cambian entre volcados ("vivas"). `-a` lista también las estáticas.

## Validación

- **[C] (medido)** `make probe-test` usa una región sintética con código aleatorio, ceros, una tabla de enteros, twiddles de FFT y un bloque gaussiano estático como señuelos, más dos búferes vivos (OFDM y FM). Encuentra los dos vivos, marca los señuelos como estáticos y no da falsos positivos.
- **[C] (medido)** Pasado por las imágenes reales `cp_X164a/X450a/X451a/RFNVa.bin` (código y tablas reales, sin IQ): 0 candidatos. En `cp_RTOSa.bin` y `cp_RTOS.bin` (ARM) hay de 2 a 10 ventanas sueltas de código de alta entropía clasificadas como `gauss`. Son estáticas, así que con dos volcados no se listan.
- **[?]** Sin probar con volcados reales.
