# Sonda IQ: encontrar dónde viven las muestras IQ

Objetivo: localizar en memoria el búfer donde el frontal digital (Rx DFE) deja las muestras IQ. Es el dato **[?]** número 1 de `hal/pigeon_hal.h`.

Etiquetas: **[C]** confirmado, **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

## Resultado (2026‑11‑29, en hardware)

**Búfer IQ localizado en `0xFAD76780`.**

Condiciones: Goggles V2, firmware 10.05.20.64, modo DIY (Vista), **sin enlace** (la radio buscaba la Vista: `sync 0`, `DlFreq 0`). Tres volcados de las memorias de los DSP con `iq_probe.sh`. Las gafas siguieron funcionando con normalidad: el contador de trama `ssfn` siguió avanzando, sin reinicios ni cortes.

| Hecho | Certeza | Evidencia |
|---|---|---|
| Leer las memorias de los DSP con la radio en marcha funciona y no la perturba | [C] | 3 volcados de 1,7 MB + 2 de DDR; `ssfn` avanzando y uptime continuo |
| Hay un búfer vivo con estadística de IQ desde `0xFAD76780` hasta al menos `0xFADC0000` (fin de la región volcada): 301 184 bytes, 75 296 muestras complejas | [C] | cambia el 100 % entre volcados; justo antes, datos estáticos |
| Formato: I,Q intercalados, int16 little‑endian, resolución completa de 16 bits | [C] | los 16 valores del nibble bajo aparecen por igual; I/Q correlación 0,02 |
| Es ruido gaussiano (sin enlace): \|z\|⁴/(\|z\|²)² = 2,02, RMS ~137 (−47 dBFS), máximo ±614 | [C] | `iq_find`, `iqan.py` |
| Está filtrado digitalmente: banda pasante plana en el 62 % de fs, flancos abruptos, rechazo de −56 dB | [C] | espectro medio (FFT de 256 puntos) |
| Hay una muesca en DC (−9 dB en el centro) | [C] | ídem |
| Es la **salida del Rx DFE** (después del filtro de canal), no el ADC crudo | [I] | filtrado digital + muesca DC |
| Receptor de conversión directa (zero‑IF) con eliminación de DC | [I] | muesca DC |
| Un solo flujo continuo, no dos antenas intercaladas muestra a muestra | [I] | correlación lag‑1 = 0,47 (sobremuestreo); potencia igual en pares e impares |
| La región 0xFAD40000 es memoria de datos de un DSP (probablemente un XC4500) | [S] | es la única región con IQ; no sabemos de qué núcleo es |
| fs = 30,72 Msps (20 MHz) | [S] | 62 % de banda pasante ≈ 19 MHz si fs = 30,72 MHz, coherente con un canal de 20 MHz. Pero con 61,44 Msps y 40 MHz daría la misma proporción. **Sin medir.** |
| El búfer termina en `0xFADC0000` | [?] | ese es solo el final de la región que vuelca `sdrs_log` |
| Dos antenas en bloques separados | [?] | |
| No hay IQ en las regiones de DDR de `sdrs_log` | [C] | 2 volcados de DDR sin candidatos vivos |

Otras zonas vivas de tipo `gauss` y pequeñas (2–4 KB) en `0xF8800000`: **[S]** resultados intermedios de algún DSP (FFT, estimación de canal). Sin estudiar.

La captura está en [`captures/`](captures/README.md).

### Con enlace a la Vista (2026‑11‑29 16:40)

Condiciones: `sync 1`, `DlFreq 2549` (5735 MHz), `DlBw 4`, MCS 22, SINR 11. Mismos 3 volcados.

| Hecho | Certeza | Evidencia |
|---|---|---|
| El búfer de `0xFAD76780` sigue vivo, pero su contenido cambia de naturaleza: espectro **plano en toda la banda** (sin flancos de filtro), envolvente casi constante (env 1,27–1,35), fase uniforme, histograma de I en forma de arcoseno (no hay nubes de QAM) | [C] | `seg.py`/`iqan.py` sobre `captures/link_s0_fad76780.bin` |
| Estructura periódica: ráfaga fuerte (RMS ~1750, ~1300 muestras) cada **~4796 muestras**, resto RMS ~600 | [C] | autocorrelación de la envolvente |
| **Ninguna ventana viva de las regiones volcadas** tiene la firma de IQ temporal filtrado (banda plana + flancos > 25 dB). Sin enlace, la misma búsqueda encuentra todo el búfer (≈ 55 dB) | [C] | `skirt.py` sobre los volcados con y sin enlace |
| El búfer es memoria de trabajo de un DSP que se reutiliza según la fase: IQ temporal mientras busca, otros datos con enlace | [I] | lo anterior |
| Sin enlace es el búfer de captura para la búsqueda inicial del enlace (ICS, XC4500 #0, sección 2.5 del documento de la radio) | [S] | encaja con "sync: wrong ics mode" y con que solo haya IQ temporal sin enlace |
| Con enlace, el contenido son datos en el dominio de la frecuencia o secuencias de sincronismo/pilotos | [S] | espectro blanco + envolvente casi constante |
| Con enlace, el IQ temporal va directo a un acelerador hardware (FFT) o a memoria no volcada | [S] | |

**Consecuencia para el analógico [I]:** cuando reciban analógico, las gafas no tendrán enlace DJI, así que la radio estará en modo búsqueda y, según lo visto, ese búfer contendrá IQ temporal. Lo que falta saber es en qué frecuencia está sintonizada durante la búsqueda **[?]**: puede ir saltando de canal.

### Vista apagada, VTX analógico encendido (2026‑11‑29 ~16:58)

Condiciones: la frecuencia del VTX no se anotó. Tras apagar la Vista, la radio siguió marcando `sync 1` y `DlFreq 2549` (5735 MHz), con SINR −6, MCS 0 y valores congelados durante más de un minuto. Cuatro volcados de `0xFAD40000` y `0xF8800000`.

| Hecho | Certeza | Evidencia |
|---|---|---|
| Al perder la Vista, la radio se queda en la última frecuencia (5735 MHz) y el log mantiene `sync 1` con valores congelados | [C] | logcat durante más de 60 s |
| El búfer vuelve a contener IQ temporal filtrado (banda del 62 %, flancos de 45–64 dB) | [C] | `iqan.py` en los 4 volcados |
| En 2 de los 4 volcados hay ráfagas de señal de banda ancha (~7000 y ~4000 muestras, RMS 450–900, env 3,7–3,9) que ocupan casi toda la banda pasante, más fuertes hacia frecuencias positivas (+13 dB sobre el ruido) | [C] | `fmline.py`, espectro ráfaga frente a ruido |
| Tras demodular en FM no hay periodicidad de línea de vídeo (autocorrelación ≤ 0,025 entre 1500 y 2600 muestras) | [C] | `fmline.py` |
| La señal vista no es el VTX (un VTX es continuo y de envolvente constante) | [I] | lo anterior |
| Es tráfico por paquetes, p. ej. WiFi de 5 GHz (canal 149 = 5745 MHz) | [S] | ráfagas, envolvente irregular, más potencia por encima de 5735 |
| El VTX estaba fuera de la ventana de la radio (≈ 5735 ± 9,5 MHz si fs = 30,72 Msps) | [S] | frecuencia del VTX desconocida |

### VTX en R3 (2026‑11‑29 ~17:05)

La primera prueba no podía funcionar: el VTX estaba en **Raceband R7 = 5880 MHz**, 145 MHz por encima de la radio. Segunda prueba con el VTX en **R3 = 5732 MHz nominal**, 3 MHz por debajo de 5735. Seis volcados de `0xFAD40000`.

| Hecho | Certeza | Evidencia |
|---|---|---|
| La radio seguía en `DlFreq 2549` (5735 MHz), `sync 1` congelado | [C] | logcat |
| Los 6 volcados son prácticamente ruido: RMS 130–145, igual que sin enlace y sin VTX; espectro con la forma del filtro | [C] | `iqan.py` |
| Hay una línea estrecha y débil en **−0,1543 fs** (+3,3 dB en s1 y +5,6 dB en s4 sobre s0), ausente en los otros 4 volcados | [C] | `finepsd.py` (FFT de 1024) |
| Un VTX a 3 MHz con potencia normal debería verse con muchos dB de margen y en todos los volcados (transmite sin parar) | [I] | |
| La línea es el VTX | [S] | Si lo fuera: con fs = 30,72 Msps estaría en 5735 − 4,74 = 5730,3 MHz, a 1,7 MHz de su frecuencia nominal (plausible). Con un VTX exacto en 5732 MHz, fs saldría 19,4 Msps, que no encaja con ninguna configuración tipo LTE. |
| Posibles causas de una señal tan débil: VTX en modo pit (potencia mínima), lejos o sin antena; o la línea es un espurio y el VTX no se ve | [S] | |

Pendiente (hecho más abajo): repetir con el VTX apagado y luego encendido a potencia normal.

> **Corrección (2026‑12‑02, línea base P0 sin VTX ni Vista, 300 volcados):** el modo de 1,4 MHz a 5766 MHz con ganancia −10…+10 y la cabeza del búfer a rms ~2 aparecen **solos** durante la búsqueda: son 1,40 s de cada ciclo de 3,07 s (P0b). Las filas de esta sección y de las dos siguientes que los atribuyen al VTX están tachadas o corregidas. Lo que sí es específico del VTX: la **cola** del búfer congelada con su vídeo, y `dschNum 1 / dschErr 1` en el log. Detalle en [`docs/radio-bench.md`](../../docs/radio-bench.md) §6.

### VTX en R3 a potencia normal (2026‑11‑29 16:54)

| Hecho | Certeza | Evidencia |
|---|---|---|
| La radio seguía en 5735 MHz; el log pasa a `dschNum 1, dschErr 1` (intenta decodificar algo y falla) | [C] | logcat |
| Solo los primeros ~22 KB del búfer siguen vivos, con ruido filtrado a RMS ~2 LSB: unos **36 dB menos** que antes (137) | [C] | perfil por bloques de 2 KB, histograma de valores |
| El resto del búfer ha quedado **estático** (0 % de cambios en 6 volcados) y es muy impulsivo (env 92): no es FM ni IQ temporal | [C] | |
| ~~La radio «ve» el VTX: reacciona bajando mucho la ganancia y cambia de estado~~ **Corregido 2026‑12‑02:** la cabeza del búfer a rms ~2, el modo de 1,4 MHz y la ganancia baja salen también sin VTX (P0). Lo específico del VTX es la cola congelada y `dschNum 1` | [C] | `docs/radio-bench.md` §6 |
| El FM del VTX no queda guardado en este búfer en este estado | [C] | en ninguna parte del búfer aparece |
| Con una señal fuerte en el canal, el procesado de serie cambia de fase y deja de usar este búfer como captura de IQ | [S] | |

**Conclusión de la sonda [I]:** el búfer de `0xFAD76780` contiene IQ temporal de la antena solo en algunos estados del firmware de serie. Con el VTX presente la cola del búfer quedó congelada en lugar de refrescarse (en la línea base sin VTX nunca), así que **no sirve para recibir analógico en tiempo real con el firmware de serie**. Pero, como se ve en la sección siguiente, sí llegó a guardar una captura congelada con el vídeo FM. Para recibir analógico hará falta código propio en el DSP que controle la captura (el plan de `analog/`). La frecuencia de muestreo sigue **[?]**.

### Control con el VTX apagado y vuelta a encender (2026‑11‑29 ~16:57–16:59)

El dron con el VTX se quedó sin batería después de la prueba anterior, y eso permitió un control.

| Hecho | Certeza | Evidencia |
|---|---|---|
| **VTX apagado:** todo el búfer vivo, ruido filtrado a RMS ~31 (otro nivel de ganancia distinto de los 137 de la primera prueba) | [C] | 3 volcados |
| **VTX encendido otra vez (R3, potencia normal):** se repite el patrón de la prueba 3: primeros ~20 KB vivos a RMS ~2 y el resto congelado, `dschNum 1` | [C] | 3 volcados idénticos en la parte congelada |
| La **congelación de la cola** va ligada al VTX (nunca en P0); la cabeza a rms ~2 **no** (sale sin VTX) | [C] | aparece dos veces con el VTX y desaparece sin él; P0 sin VTX: 0 de 299 pares |
| La parte congelada (desde `0xFAD76780` + 24 KB, 69 152 muestras) contiene una señal fuerte (RMS ~280) cuya salida FM se repite cada **1951,2 muestras** de media en 34 líneas; autocorrelación 0,42 en ese retardo. Cada periodo: una rampa lenta y un pulso brusco | [C] | `lines.py`, `fmline`-style autocorrelación; imagen `captures/vtx_r3_frozen_lines.png` |
| Es **vídeo analógico FM del VTX**: estructura de línea con pulso de sincronismo | [I] | periodo de línea + forma del perfil + solo aparece con el VTX |
| **fs ≈ 30,70 MHz** si el vídeo es NTSC (63,556 µs/línea); 30,49 MHz si fuera PAL. La media sobre 34 líneas tiene un error de ±0,15 % (±3 muestras en los extremos) | [C] cálculo / [I] NTSC | |
| **fs = 30,72 Msps** (20 MHz, numerología LTE) y el VTX emite NTSC | [I] | NTSC da 30,70 MHz (0,07 % de diferencia, dentro del error); PAL queda a 0,75 %, fuera del error |
| El pulso de sincronismo sale como frecuencia **alta** (pico positivo) tras el discriminador: polaridad invertida respecto a lo que supone `analog_rx`, o I/Q cruzados (espectro reflejado) | [S] | perfil del discriminador; hay que confirmarlo con más líneas |
| La radio capturó esa señal en el momento en que apareció y luego dejó de escribir esa zona | [S] | |

### Captura real por el receptor `analog_rx` (2026‑11‑29)

`analog/build/run_capture probe/captures/vtx_r3_frozen_s0_fad76780.iq 24576 {0|1} ntsc`

| Hecho | Certeza | Evidencia |
|---|---|---|
| El decodificador **no engancha** con ninguna polaridad (0 líneas, sin niveles válidos) | [C] | `run_capture` |
| En cada línea, solo ~9,4 µs tienen señal fuerte (amplitud ~1200) y a frecuencia fija **−0,319 fs** (≈ −9,8 MHz si fs = 30,72 Msps), justo en el borde de la banda pasante (±0,31 fs) | [C] | frecuencia instantánea y amplitud por bloques de 32 muestras |
| El resto de la línea llega 30–50 dB más débil: ~40 durante el vídeo activo y ~3 durante unos 5 µs tras la meseta | [C] | ídem |
| La excursión FM del VTX cae casi entera **fuera de la banda pasante** del filtro de canal de la radio; solo el borrado entra, por el borde. Por eso los sincronismos y el vídeo no se pueden recuperar de esta captura | [I] | un FM tiene amplitud constante; la caída coincide con los flancos del filtro |
| El periodo de línea medido (1951,2 muestras) sigue siendo válido: lo marca la meseta, que sí está en banda | [I] | |
| La portadora del VTX estaba unos 10 MHz desplazada respecto a la frecuencia central de la radio | [S] | Si la radio está en 5735 MHz y el espectro no está reflejado, el borrado estaría en ~5725 MHz, 7 MHz por debajo de R3 nominal. Con I/Q cruzados estaría en ~5745 MHz. No encaja limpiamente con ninguna de las dos; la frecuencia real de la radio en ese estado no está verificada |

**Lección [I]:** para recibir analógico, la radio tiene que estar sintonizada en el centro de la excursión FM del VTX. Con el filtro de 20 MHz (banda pasante ~19 MHz), unos pocos MHz de desvío ya sacan los sincronismos de la banda.

### Contraste con gafas analógicas y VTX en A8 (2026‑11‑29)

| Hecho | Certeza | Evidencia |
|---|---|---|
| Durante las pruebas en R3, unas gafas analógicas independientes recibían el VTX en `CH-R-3 5732M` con imagen limpia y en color. Dron: BetaFPV Air65 (OSD `AIR65 R`), a pocos metros | [C] | foto del usuario: `captures/vtx_r3_analog_goggles_photo.jpg` |
| Con el VTX cambiado a **A8 (5725 MHz)**, la radio (aún en 5735) hizo una captura congelada nueva: solo continua (pico en DC, el resto −20 dB) y ruido, RMS ~18; **sin meseta ni periodicidad de línea** (autocorrelación 0,06) | [C] | volcados `iqprobe_a8`, `iqan.py` |
| Bajar el VTX 7 MHz sacó la señal de la banda por completo | [I] | comparación con R3 |
| El espectro **no está reflejado** (I/Q no cruzados): en R3 el borrado estaba en el borde inferior (−9,8 MHz) y al bajar el VTX se fue fuera por ese lado | [I] | una sola prueba; hay que confirmarlo con A7 |
| El nivel de borrado del VTX cae ~6,8 MHz por debajo de su frecuencia nominal (5732 → ~5725,2 MHz) | [S] | si la radio está de verdad en 5735 MHz |
| Las gafas analógicas siguen mostrando imagen en R3 con el VTX en A8 porque solo hay 7 MHz de diferencia y el FM de vídeo ocupa 15–20 MHz | [I] | |

### VTX en A7 (5745 MHz)

| Hecho | Certeza | Evidencia |
|---|---|---|
| La radio vuelve a ganancia normal y rellena todo el búfer (RMS ~140, como sin VTX); no hay captura congelada | [C] | 3 volcados |
| Aparece una línea estrecha en **+0,252 fs** (+15 dB sobre la referencia sin enlace) y un pico en DC; el resto es ruido (env 2,14) | [C] | `finepsd.py`, `iqan.py` |
| Sin periodicidad de línea tras demodular (≤ 0,05); `run_capture` no engancha con ninguna polaridad | [C] | |
| La señal pasa al lado positivo al subir el VTX (R3 → A7): **el espectro no está reflejado** | [I] | R3: rasgo en −0,319 fs; A8: fuera por abajo; A7: rasgo en +0,252 fs |
| La mayor parte de la potencia del VTX sigue fuera de la banda pasante; solo entra una cola | [I] | señal débil frente al ruido pese a estar a pocos metros |
| Los rasgos no encajan con un desplazamiento fijo: −9,8 MHz en R3 y +7,7 MHz en A7 son 17,5 MHz de diferencia, frente a los 13 MHz entre canales. O son niveles distintos de la señal FM, o la radio no está exactamente en 5735 MHz en este estado | [S] | |

**Conclusión de las pruebas con VTX [I]:** con el firmware de serie no se controla ni la sintonía ni la ganancia de la radio, y el búfer solo guarda capturas en algunos estados. Ninguna captura ha tenido el FM del VTX dentro de la banda pasante, así que `analog_rx` sigue **sin validar con señal real**. Lo que sí sale de estas pruebas:

- **[I]** fs = 30,72 Msps (periodo de línea NTSC).
- **[I]** El espectro no está reflejado.
- **[C]** El búfer es int16 IQ con filtro de ~19 MHz.

Para avanzar hace falta controlar el sintetizador RF (sintonizar exactamente en el VTX) y la ganancia, es decir, los puntos [?] de `hal/pigeon_hal.h`.

### Registros de configuración RF en `0xF8000000` (2026‑11‑29)

Buscando el valor de frecuencia (`nf`) en los volcados aparecen, en la región `0xF8000000`, registros de formato fijo (cada 0xD0 bytes) con la configuración de RF. Decodificador: `rfcfg.py`.

| Hecho | Certeza | Evidencia |
|---|---|---|
| Justo antes de los registros hay una tabla `1920, 3840, 7680, 15360, 30720, 61440` seguida de `7…12`: frecuencias de muestreo LTE por ancho de banda (1,4 a 40 MHz) y exponentes de tamaño de FFT (128 a 4096) | [C] valores / [I] significado | volcados con y sin enlace |
| Cada registro lleva `30720`, `61440`, `nf` y un índice de ancho de banda = 4 (coincide con `DlBw 4`) | [C] | |
| **fs = 30,72 Msps** | [I] alta confianza | Dos pruebas independientes: la tabla (índice 4 → 30720 kHz) y el periodo de línea del VTX (30,70 MHz en NTSC) |
| Con enlace, `nf = 2549` (5735 MHz) = `DlFreq` del log | [C] | |
| **Mientras busca, la radio salta de frecuencia**: en un mismo volcado hay registros con 5745 MHz (2559) y 5839 MHz (2653) | [C] | volcado sin enlace `s0` |
| Tras apagar la Vista, el log seguía mostrando `DlFreq 2549 sync 1`, pero los registros decían **5839 MHz**: el log estaba congelado y no era la frecuencia real | [C] | volcado `iqprobe_now`, minutos después de las pruebas con VTX |
| Las pruebas R3/A8/A7 se hicieron **sin saber la frecuencia real** de la radio; sus desplazamientos no son interpretables | [I] | lo anterior |
| El campo `g` (4 valores iguales) es el índice de ganancia: 60 solo con ruido, 20–21 con la Vista enlazada, 58 en un registro reciente | [I] | |
| Los valores del PLL no están en las regiones volcadas (búsqueda de N/frac para referencias de 19,2 a 245,76 MHz sin resultados que no sean coincidencias) | [C] búsqueda / [S] interpretación | |

**Consecuencia:** las capturas deben volcar `F8000000` y `FAD40000` juntas (`REGIONS="F8000000:64 FAD40000:512"`) para saber a qué frecuencia y con qué ganancia se tomó cada IQ. Con la radio pasando la mayor parte del tiempo en 5839 MHz, un VTX en **Fatshark F6 (5840 MHz)** caería casi centrado.

### VTX en F6 (5840 MHz) con registros RF (2026‑11‑29)

| Hecho | Certeza | Evidencia |
|---|---|---|
| Con el VTX en F6, los registros RF cambian a **1920 kHz, índice de ancho de banda 0 (1,4 MHz), 5766 MHz (nf 2580) y ganancia −10** en las cuatro rutas | [C] | `rfcfg.py` sobre `vtx_f6_s0_rfcfg_f8000000.bin` |
| El log seguía mostrando `DlFreq 2549, sync 1` | [C] | logcat |
| El búfer IQ repite el patrón de "señal fuerte": tramo vivo a RMS ~3 y el resto congelado; la parte congelada es ruido gaussiano (env 2,12) sin estructura de línea, ni a 1,92 ni a 30,72 Msps | [C] | `iqan.py`, autocorrelación FM |
| El VTX no aparece en la captura | [C] | |
| ~~Con un VTX fuerte cerca, la radio pasa a un modo de banda estrecha de 1,4 MHz en otra frecuencia y baja la ganancia al mínimo~~ **Corregido 2026‑12‑02:** ese modo (1920 kHz, 5766 MHz, ganancia −10…+10) ocurre también sin VTX en la búsqueda (P0) | [C] | `docs/radio-bench.md` §6 |
| Es un modo de exploración de canales o de medida de interferencias | [S] | encaja con `SCAN_RACING_CHN` y LBT/MGAP del firmware, sin verificar |

**Corrección (2026‑12‑02):** el cambio de modo ya no se atribuye al VTX; ver el recuadro de la sección anterior.

**Balance [I]:** cada vez que el VTX es fuerte, el firmware de serie cambia de estado (otra frecuencia, otro ancho de banda, ganancia mínima) y deja de rellenar el búfer. Las pruebas a ciegas con el VTX no van a dar una captura útil. El siguiente paso con sentido es entender cómo manda el R7 la configuración de frecuencia, ancho de banda y ganancia al X1643 (el R7 es ARM y se puede desensamblar), en lugar de seguir esperando que el firmware de serie capture por casualidad.

### Bucle de volcados al perder el enlace (2026‑11‑29, `iqloop.sh`)

La Vista estaba en el "CH3" de las gafas, que resultó ser **5695 MHz** (`DlFreq 2509`), y el VTX en **R2 (5695 MHz)**, mismo canal. Volcados de registros RF y búfer IQ cada ~3 s durante ~3 minutos. La Vista **siguió encendida**: el enlace se perdió por la interferencia del VTX. Ojo: el `printf "%02d"` del shell de las gafas no funciona; el script numera los volcados `t100…`.

| Hecho | Certeza | Evidencia |
|---|---|---|
| Con el VTX en el mismo canal, el SINR del enlace DJI cayó de 11 a −6 | [C] | logcat |
| t100 (enlazada): 5695 MHz, 20 MHz, ganancia −36; el búfer contiene datos procesados (espectro plano, periodo de 4800 muestras), sin FM | [C] | `rfcfg`-style decode, `iqan.py`, autocorrelación |
| A los ≤ 3 s la radio ya no está en 5695: pasa por el modo de 1,4 MHz en 5766 y luego salta 5839/5745 durante el resto del bucle | [C] | registros RF por volcado |
| En 5839 MHz aparece repetidamente una señal fuerte (ganancia ~31, RMS del búfer ~1100–1400) con la misma firma de datos procesados (espectro plano, periodo 4800); con ganancia 60 el búfer es ruido (RMS ~116) | [C] | |
| **La Vista no se apagó**: siguió encendida todo el bucle. La pérdida de enlace la provocó la interferencia del VTX en el mismo canal | [C] | confirmado por el usuario |
| La señal fuerte de 5839 MHz es la Vista buscando las gafas en la frecuencia fija de búsqueda tras perder el enlace | [I] | Vista encendida + misma firma que el enlace + 5839 es una de las dos frecuencias fijas del código (sección 6.5 del documento de la radio) |
| Las dos partes (gafas y Vista) se reencuentran en 5839/5745 tras perder el enlace | [I] | |
| La ventana tras perder el enlace (≤ 3 s en la frecuencia anterior) es demasiado corta y no produjo ninguna captura del VTX | [C] | |
| Queda sin probar el caso con la Vista apagada de verdad (sin otra señal DJI en 5839) | — | |

**Balance [I]:** con el firmware de serie, sin enlace la radio solo escucha 5745/5839; con enlace o con una señal tipo DJI usa el búfer para datos procesados; y al perder el enlace abandona el canal en menos de 3 s. No hay estado del firmware de serie que deje IQ temporal de un canal arbitrario de forma continua.

### Siguientes experimentos

1. ~~Con enlace a la Vista~~: hecho (arriba). No confirma la entrada de antena: con enlace el búfer contiene otra cosa.
2. **Vista apagada y VTX analógico encendido en 5732 MHz (R3) o lo más cerca posible de 5735 MHz**, que es donde se queda la radio. Anotar la frecuencia exacta en una frecuencia conocida dentro del canal sintonizado: la posición del pico en el espectro da la **frecuencia de muestreo real** y el signo de la frecuencia (I/Q no invertidos o invertidos).
3. Leer 4 KB pasado `0xFADC0000` para ver dónde termina el búfer. **Riesgo [S]:** si la dirección no existe, un error de bus podría reiniciar las gafas.
4. Volcados más seguidos (solo el búfer, ~300 KB) para ver cómo se escribe: ¿anillo? ¿por bloques de subtrama?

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

**Aviso [C]:** leer por `/dev/fmem` la dirección física `0x10420000` reinició las gafas (2026‑11‑29). Usa solo las regiones de la tabla de `sdrs_log`.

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
- **[C]** Probado con volcados reales: ver "Resultado".
