# analog_rx: receptor de vídeo analógico para los DSP CEVA del Pigeon

Firmware experimental para recibir vídeo FPV analógico (FM, 5,8 GHz) con la radio interna de las Goggles V2, en lugar del enlace digital de DJI. Usa la misma notación de certeza que [docs/radio-rx-chain.md](../docs/radio-rx-chain.md): **[C]** confirmado, **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Estado

| Parte | Estado |
|---|---|
| Procesado de señal (`src/`) | Escrito y **probado en el Mac** con señal sintética (ver "Pruebas"). |
| Capa de hardware (`hal/pigeon_hal.h`) | Interfaz definida. Cada función anota qué se sabe y qué falta. |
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

El banco de pruebas (`test/`) genera una carta de ajuste, la convierte en vídeo compuesto PAL con sincronismos y entrelazado según BT.470, la modula en FM con ruido, desvío de portadora y subportadora de audio, y la pasa por el pipeline completo. Escribe los cuadros decodificados en `build/*.pgm`.

Resultados en el Mac (Apple M4):

| Prueba | Resultado |
|---|---|
| CORDIC frente a `atan2` | error máximo 4 LSB (0,022°) |
| Tono de 2,5 MHz | medido 2500,3 kHz |
| FIR, ganancia DC | exacta |
| Señal limpia (C/N 40 dB) | 3 cuadros, PSNR 38,2 dB, sin pérdidas de enganche |
| Con ruido (C/N 15 dB) | PSNR 28,9 dB |
| Desvío de portadora de 1 MHz | PSNR 35,9 dB |
| Polaridad invertida (TX y RX configurados igual) | PSNR 35,9 dB |
| Polaridad equivocada | 0 cuadros: se rechaza correctamente |

En cada caso bueno el primer campo tras enganchar se descarta (campo incompleto). Es lo esperado.

Lo que estas pruebas **no** demuestran:

- Que la señal real de un VTX se parezca a la sintética. **[S]** Desvío de 6 MHz por voltio, sin preénfasis. Los VTX reales pueden usar preénfasis y otro desvío.
- Que el formato IQ del DFE sea el supuesto (16 bits, 30,72 Msps, entrelazado). **[S]**
- NTSC: los tiempos están implementados pero **no hay prueba NTSC** y el orden de campos NTSC no está verificado. **[S]**
- Rendimiento en el DSP (ver abajo).

## Captura real

`make build/run_capture` compila una herramienta que pasa una captura IQ real (`probe/captures/`) por el pipeline e informa del enganche horizontal. Con la única captura de VTX disponible **no engancha**: la excursión FM quedaba casi entera fuera de la banda pasante de la radio **[I]** (ver `probe/README.md`). El receptor sigue sin estar validado con señal real.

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
4. **[?] Salida de imagen:** solo el R7 controla las pantallas **[I]**. Hace falta un canal ICC o memoria compartida y código en el R7 para mostrar el cuadro. El R7 también va firmado.
5. **[?] Arranque:** qué núcleo carga los DSP, qué formato de imagen espera y qué mensaje de configuración inicial espera cada XC4500 (`DSP[%d] recv cpu cfg msg` **[C]**).
6. **[?] Toolchain:** compilador y enlazador de CEVA, mapa de memoria del DSP.

Qué núcleo sustituir es una decisión abierta **[S]**:

- **Sustituir un XC4500:** el X1643 de serie seguiría controlando RF y AGC, pero intentaría sincronizar el enlace DJI y podría reiniciarse al no encontrarlo.
- **Sustituir el X1643:** tendríamos que controlar el RF nosotros.

## Pendiente

- [ ] Color (PAL/NTSC): demodulación de crominancia con referencia de burst; mientras tanto, filtro notch de crominancia para la luma.
- [ ] Deénfasis (si los VTX reales usan preénfasis).
- [ ] Detección automática de polaridad (probar ambas hasta enganchar).
- [ ] Prueba NTSC en el banco de pruebas.
- [ ] Versión vectorizada del discriminador y del FIR.
- [ ] Rellenar `hal/pigeon_hal.c` a medida que se confirmen los [?].
