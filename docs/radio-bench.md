# La radio para el banco de pruebas (solo recepción)

Qué se puede observar de la radio de las Goggles V2 con lo que ya hay en el repo y en el firmware de serie, y qué tendría que establecer un banco de pruebas. Detalle de la arquitectura en [radio-rx-chain.md](radio-rx-chain.md); estado general en [analog-estado.md](analog-estado.md).

Etiquetas: **[C]** confirmado (binario, script de serie o hardware), **[I]** inferido, **[S]** supuesto, **[?]** desconocido.

**Alcance:** observar. Nada de AMT, nada de funciones de transmisión (`forse_tx`), nada de tocar la configuración de RF. Solo se leen las regiones de memoria que ya usa la herramienta de DJI (`sdrs_log`); leer la dirección física `0x10420000` reinicia las gafas.

## 1. Identidad de la radio

| Dato | Valor | Certeza |
|---|---|---|
| Firmware cargado | `cp.img` V01.07, idéntico en las particiones `cp` y `cp_2` ([radio_partitions](../radio_partitions/README.md)) | [C] |
| Código del modo DIY | R7 (RTA7) `Jul 3 2020 17:23:21`, DSP `Jul 3 2020 16:57:48` | [C] volcado de `0xFFFC1000` |
| Versiones | `modemarm 01.00.01.134`, `modemdsp 01.00.01.125` | [C] |
| Cadena | PHY tipo LTE: R7 (control), X1643 (RF), 2 × XC4500 (sincronismo, FFT, demodulación) | [C] cadenas / [I] reparto |
| IQ tras el frontal digital | int16 I/Q, 30,72 Msps, filtro de canal de ~19 MHz, muesca en DC, espectro sin reflejar | [C] formato y filtro / [I] fs |
| Modo informado | `0x1130 = 2` («cp gnd mode» según `modem_info.sh`), también en las gafas | [C] |

## 2. Qué se puede leer (todo de solo lectura)

| Observable | Cómo | Qué da | Certeza |
|---|---|---|---|
| **Palabras de estado del CP**, `0xFFFC1000`–`0xFFFC11FF` (dentro de la región segura `FFFC0000:16`) | `modem_info.sh cps` (script de serie, ver nota) o `iq_probe.sh` con `REGIONS="FFFC0000:16"` | Estado en `0x111D`: 0 no trabaja, 1 emparejando, 2 normal, 3 perdido, 4 error ARM, 5 error DSP, 6 AMT, 7 búsqueda, 8 acceso aleatorio. Contador `0x111E`. Modo `0x1130`. Listo `0x1117` (= 0x55). Versiones y fechas de build | [C] script y volcados |
| **Registros RF**, `0xF8000000` | `analog/probe/rfcfg.py` sobre un volcado de `F8000000:64` | `nf` (MHz = nf + 3186), índice de ancho de banda, frecuencia de muestreo, 4 índices de ganancia, en vivo | [C] |
| **Estadísticas del enlace** | `adb logcat -d \| grep "V5 fSINR"` (las emite `dji_hdvt_gnd` / `dji_hg_wm150`) | `fSINR`, `DlMCS`, `DlTpt`, `DlFreq`, `DlBw`, `dschNum`, `dschErr`, `Noise0/1`, `RSSI0/1`, `RSRP0/1`, `sync`, `errRemain`, `dist`, `h`, `ssfn` | [C] |
| **Informe de intensidad por canal** | Lo pide el interfaz con `subscribe_signal_strength` (cadenas en `dji_hdvt_gnd` y `libapp_util.so`: «push sdr signal strength report to EW, num %d: %d, %d, %d, %d, %d, %d, %d, %d») | 8 valores por barrido, uno por canal, mientras está activo el menú de canal | [C] cadenas; [?] funciona sin enlace; [?] unidades |
| **Búfer IQ**, `0xFAD76780` | `iq_probe.sh`, `iqan.py`, `finepsd.py` | IQ temporal, solo en algunos estados (sin enlace y sin señal fuerte) | [C] |

Notas:

- `DlFreq` del log **se queda congelado** al perder el enlace (siguió diciendo 5735 MHz con la radio en 5839 MHz). Para la frecuencia real usar los registros RF **[C]**.
- `modem_info.sh cps` también lee `0x0B52A018` (tiempo de ejecución), que no está entre las regiones que hemos volcado nosotros. Es uso normal del script de serie, pero no lo hemos ejecutado en este equipo. Para quedarnos en lo ya verificado, preferir el volcado de `FFFC0000:16` o `devmem` de `0xFFFC111C`–`0xFFFC111E`.
- Subcomandos de `modem_info.sh` que **actúan** sobre el módem y no se deben usar en el banco: `pair`, `auto`, `reboot`, `reverse`. `get`/`set`/`bridge` leen nodos de sysfs cuyo contenido no hemos mirado **[?]**.

## 3. Qué hace la radio en cada escenario (medido)

| Escenario | Estado CP (`0x111D`) | Registros RF | Log |
|---|---|---|---|
| **Sin enlace** (buscando) | `0x00` «no trabaja» en los 300 volcados de P0 (943 s) y en P1; contador `0x111E` **+2,00/s**; nunca `7` | alterna **5745 y 5839 MHz** (20 MHz, ganancia 60; la AGC baja a 37–59 a ratos) y hace **fases largas a 5766 MHz en 1,4 MHz** | `sync 0`, `DlFreq 0`, `dschNum 0` |
| **Con enlace** (5735 MHz, MCS 22) | `0x02` «normal»; contador `0xd8`, `0xd8`, `0xd9` | 5735 MHz, 20 MHz, ganancia 20–21 | `sync 1`, SINR 11, `RSSI0 − Noise0 = 12` |
| **Pérdida de enlace** | no volcado | deja el canal en ≤ 3 s y vuelve a saltar 5839 / 5745 | `DlFreq` congelado |
| **VTX analógico fuerte cerca** (R3, F6; pruebas del 29‑11) | no volcado | **cola del búfer congelada** con el vídeo del VTX dentro. La cabeza a rms ~2 y el modo de 1,4 MHz (5766 MHz, ganancia −10) **también salen sin VTX** (P0), así que no son efecto suyo | `dschNum 1`, `dschErr 1` (en P0 nunca: 0 de 3000 líneas), SINR −6 |

Los estados «con enlace» y «pérdida de enlace» salen de los volcados del 29‑11 (registros RF y log; `FFFC0000` solo en el de «con enlace»); «sin enlace» sale de P0/P1 (2026‑12‑02). Frecuencias de búsqueda fijadas en el código del R7: 5839 y 5745 MHz **[C]** ([radio-rx-chain.md](radio-rx-chain.md) §6.5). La fase de 1,4 MHz a 5766 MHz **no** está en ese código como frecuencia fija que conozcamos **[?]**.

## 4. Qué es el «test de RF» de serie

- `test_rf.sh` **no mide RF**: lee el contador `seq` de `modem_info.sh cps` dos veces, con 1 s de diferencia, y da «pass» si cambió **[C]**. `aging_test.sh` lo lanza como caso «cp state» cada ~10 s durante 2 h **[C]**.
- **[C] (P1, 2026‑12‑02)** El contador `0x111E` es un **latido**: sin enlace sube 2,01 veces por segundo, de forma regular (86 intervalos entre 0,41 y 0,63 s, sin saltos, 300 lecturas en 43 s), mientras `cp_report` se queda en `0x00`. Por tanto el test de serie (dos lecturas separadas 1 s) **pasa** sin enlace. Corrige una inferencia anterior que decía lo contrario: el `0x8e` «fijo» de tres volcados seguidos era solo que se tomaron en menos de medio segundo.
- `modem_info.sh boot` espera `0xBBEE3388` / `0x00003344` en `0x1120` / `0x1124`, que valen **0** en nuestros volcados, así que diría «ignormal boot» aunque la radio funcione **[C]**. No usarlo como criterio.

## 5. Lo que el banco tiene que establecer

1. **Unidades y calibración de `RSSI`/`Noise`/`RSRP`.** Con enlace `RSSI0 − Noise0 = 12` frente a `fSINR 11`, lo que sugiere ~1 dB por unidad **[I]**. Pero los valores absolutos (−1835, −1847) y el salto a −8689 con ganancia 60 no tienen interpretación **[?]**. Necesita una fuente de potencia absoluta conocida: **con un solo VTX no se puede**.
2. **Ganancia ↔ potencia de entrada.** Índice 20–21 con enlace, 60 con solo ruido, −10 en modo estrecho **[C]**. La curva en dB absolutos necesita fuente calibrada; la **relativa** sí se puede sacar con los pasos de potencia del VTX (prueba P2).
3. **Banda pasante y desplazamiento real.** Filtro de ~19 MHz sin enlace **[C]**. Dónde cae una señal respecto a la frecuencia nominal **[?]**: se mide moviendo el VTX por sus canales (prueba P3).
4. **Salto 5745/5839:** alterna en casi cada volcado de P0, pero el tiempo de permanencia **no se puede deducir** con un muestreo de ~3,15 s (cualquier ciclo de ~6,3 s, 2,1 s, 1,3 s… da la misma alternancia) **[?]** (prueba P0b).
5. **Estado del CP durante la búsqueda:** resuelto, es `0x00` todo el tiempo y nunca `7` **[C]** (P0). `cp_report` no sirve para detectar la búsqueda.
6. **Contador `0x111E`:** resuelto sin enlace, es un latido de ~2 Hz **[C]** (P1). Falta ver si con enlace va igual.
7. **Informe de intensidad por canal:** si funciona sin enlace y qué escala usa **[?]**.
8. **Qué configuración RF está activa en cada captura.** Los registros de `F8000000` son un anillo de hasta 10 configuraciones por salto. En P0 el anillo era uniforme (una sola configuración repetida) en 257 de 300 volcados, y ahí identifica la frecuencia **[C]**; los otros 43 son pasos de la AGC en 20 MHz. Pero 8 de los 203 volcados uniformes a 20 MHz y ganancia 60 tienen la cabeza del búfer más de 20 dB por debajo de su referencia, es decir, registros y búfer no siempre van sincronizados **[C]**. Con anillo no uniforme, o con señales cerca, deducir la frecuencia por la posición de la señal.

**Clasificador del búfer IQ [C].** `benchsum.py` compara el espectro de los primeros 16 KB del búfer con un volcado de solo ruido. En 45 volcados del bucle de pérdida de enlace salieron tres clases sin solapes:

| Clase | Bandas de los bordes sobre el ruido | RMS | Qué es |
|---|---|---|---|
| Muestras del frontal | −1 a +8 dB | 22–119 | Se ven los flancos del filtro de canal |
| Datos procesados | +70 a +74 dB | 988–1484 | Espectro plano sin flancos (la Vista buscando, o enlace) |
| Modo estrecho (1,4 MHz) | ≈ 0 dB, centro −35 dB | 3 | Modo de 1,4 MHz (1920 kHz en los registros) |

Solo la primera clase sirve para medir el VTX.

## 6. Resultados de la línea base (P0) y del latido (P1), 2026‑12‑02

Condiciones: gafas recién arrancadas (uptime 240 s al empezar P0), **VTX y Vista apagados**, gafas quietas. **P0**: 300 volcados cada ~3,15 s (943 s) de `FFFC0000`, `F8000000` y `FAD40000` (un salto de 19,5 s entre los volcados 355 y 356, sin explicar). **P1**: 300 lecturas de `0xFFFC111E` a ~7 Hz durante 43 s. Los volcados crudos (176 MiB) están en git comprimidos (`analog/probe/captures/p0.tar.xz.part-*`, 51 MB; cómo extraerlos en [`captures/README.md`](../analog/probe/captures/README.md)); extraídos viven en `captures/p0/`, que git ignora. El resumen por frecuencia está en [`captures/p0_summary.txt`](../analog/probe/captures/p0_summary.txt) (`benchsum.py captures/p0 --ref-dir captures/p0`).

| Hecho | Certeza |
|---|---|
| **Latido:** `0x111E` sube a **2,00/s** con regularidad: 1886 ticks en 943 s (P0) y 2,01/s en 43 s (P1), intervalos entre 0,41 y 0,63 s, sin saltos | [C] |
| `cp_report` (`0x111D`) vale `0x00` y el modo `2` en **los 300 volcados** y en las 300 lecturas de P1; **nunca `7`** («búsqueda») aunque la radio salta de frecuencia | [C] |
| En los primeros ~225 volcados la frecuencia **alterna 5745 / 5839 MHz** en casi cada volcado (204 de 225 rachas son de 1 volcado; la más larga, 12 volcados ≈ 37 s) | [C] |
| Desde el volcado 326 aparecen **fases largas a 5766 MHz en modo de 1,4 MHz** (rachas de 17, 9 y 9 volcados = 54, 29 y 29 s; 36 de 300 en total), con índice de ganancia −10, −5, −4 y +10 y la **cabeza del búfer a rms ~2**. Sin VTX ni Vista | [C] |
| Por tanto ese modo, esos índices de ganancia y esa cabeza a rms ~2 son parte del **ciclo normal de búsqueda**, no una reacción a un VTX. Qué los dispara **[?]** | [C] / [?] |
| La **cola** del búfer (a partir de +24 KB) **nunca está congelada** en la línea base: 0 de 299 pares consecutivos con bloques iguales; en las fases de 1,4 MHz tiene ruido normal (rms 94–109) sin estructura de línea de vídeo. En las pruebas con VTX (R3, F6) sí estaba congelada y con su vídeo. **El congelado es específico de la presencia del VTX** | [C] |
| `dschNum 1`, `dschErr 1` **nunca** aparece en la línea base (0 de 3000 líneas de estadísticas: todas `dschNum 0, dschErr 0, sync 0, DlFreq 0, fSINR 0`); sí apareció con el VTX encendido | [C] |
| Anillo RF uniforme en 257 de 300 volcados; los 43 no uniformes son pasos de la AGC en 20 MHz (22 índices distintos entre −10 y 60) | [C] |
| **Ruido de referencia** (20 MHz, ganancia 60, anillo uniforme): **5745 MHz → rms mediano 93,5** (101 de 104 volcados utilizables); **5839 MHz → 132,9** (90 de 93). A 5839 hay **3,0 dB más** con el mismo índice de ganancia | [C] |
| Causa de esos 3 dB: ganancia distinta por banda, ruido ambiental de 5,8 GHz, o ambas | [?] |
| **Repetibilidad:** cada banda central del perfil fluctúa **±0,4–0,8 dB** (σ) respecto a su referencia; las de los bordes ±1,6–4 dB. Un exceso ≥ 2–3 dB en las bandas centrales es detectable | [C] |
| **Eventos ambientales** (rms por encima de la referencia): a 5745 MHz **+5,3 dB** (volcado 178); a 5839 MHz **+8,1, +14,1 y +15,6 dB** (volcados 133, 199, 209); unos 3 % de los volcados. Son emisores externos en 5,8 GHz | [C] nivel / [S] origen |
| Registros y búfer no siempre van sincronizados: 8 de 203 volcados uniformes a 20 MHz y ganancia 60 tienen la cabeza a −34…−38 dB | [C] |

**Qué corrige de lo escrito antes:**

- «Con un VTX fuerte cerca la radio pasa al modo de 1,4 MHz / 5766 MHz / ganancia −10 y deja de capturar» (probe README, radio-rx-chain §6.4): ese modo sale solo. Lo específico del VTX es la **cola congelada** y `dschNum 1`.
- «Con el contador fijo en `0x8e`, el test de serie fallaría sin enlace»: falso; es un latido de 2/s (§4).
- «La radio sin enlace salta entre 5745 y 5839»: incompleto; también hace fases largas a 5766 MHz en 1,4 MHz.


## 7. Banco con un solo VTX analógico (solo recepción)

**Qué da un VTX:** pasos de **frecuencia** (su tabla de canales, nominal; el error real del VTX es **[?]**, probablemente de unos MHz), pasos **relativos** de potencia (sus niveles: 25 → 200 mW son 9 dB si la salida real sigue la tabla, **[S]**) y la **distancia** (duplicarla ≈ −6 dB en espacio libre; en interior hay multitrayecto, **[S]**). **Qué no da:** nivel absoluto. Las medidas serán relativas.

**Montaje común:** gafas en modo normal, **Vista apagada** (salvo P4), VTX en un dron fijo a 1–2 m con la misma orientación de antena en todas las pruebas, **nunca encender el VTX sin antena**. Cambiar canal y potencia desde el OSD de Betaflight, como en uso normal. **Ojo:** en P0 el modo de 1,4 MHz (cabeza del búfer a rms ~2, inutilizable) empezó a los 935 s de uptime (volcado 326) y ocupó ~12 % de los volcados en rachas de 29–54 s; en cada paso conviene tomar suficientes volcados (≥ 20) y trabajar con la mediana, y quitar los que caigan en esa fase o en un evento ambiental.

| Prueba | VTX | Qué se hace | Qué se obtiene |
|---|---|---|---|
| **P0. Línea base** | apagado | `iqloop.sh 300 2` (~15 min: cada paso tarda ~3,15 s) | **Hecho** (§6): referencia de ruido por frecuencia, ritmo de búsqueda, estado del CP |
| **P0b. Ritmo del salto** | apagado | variante de `iqloop.sh` que solo vuelque `F8000000` a ~10 Hz durante 60 s (hay que añadirla) | Tiempo de permanencia y orden de 5745 / 5839 / 5766 |
| **P1. Latido** | apagado (y con la Vista enlazada si se puede) | leer `0x111E` a 10 Hz durante 30 s | Si el contador es un latido y si el test de serie fallaría sin enlace. **Hecho sin enlace:** latido de 2,01/s, el test pasa |
| **P2. Umbral y ganancia relativa** | canal más cercano a una frecuencia de búsqueda (F6 5840 para 5839, A7 5745 para 5745) | subir la potencia paso a paso desde la mínima; en cada paso `iqloop.sh 20 2` | A qué paso aparece la cola congelada, o cambian `dschNum`/ganancia/clase (el modo estrecho **no** sirve de señal: sale solo); si el exceso espectral crece ~ como los pasos de potencia (**linealidad relativa**) |
| **P3. Banda pasante** | con una potencia **por debajo** del umbral de P2 | recorrer los canales a ±20 MHz de cada frecuencia de búsqueda; `iqloop.sh 10 2` en cada uno | Forma del filtro (cuánto cae hacia ±9,5 MHz), y dónde cae la señal frente a la frecuencia nominal |
| **P4. Interferente (opcional)** | en el canal de la Vista enlazada | subir la potencia paso a paso con la Vista enlazada y quieta; `iqloop.sh 10 2` | `fSINR`, `DlMCS` y `dschErr` frente al paso de potencia |

Canales estándar cercanos a cada frecuencia de búsqueda (tablas A/B/F/R, MHz nominales):

- Alrededor de **5745**: 5725 (A8), 5732 (R3), 5733 (B1), 5740 (F1), **5745 (A7)**, 5752 (B2), 5760 (F2), 5765 (A6), 5769 (R4), 5771 (B3).
- Alrededor de **5839**: 5820 (F5), 5825 (A3), 5828 (B6), **5840 (F6)**, 5843 (R6), 5845 (A2), 5847 (B7), 5860 (F7).

Para saber a qué frecuencia de búsqueda corresponde una captura, usar la posición del exceso en `benchsum.py` (un canal a +7 MHz de 5745 cae en la banda 11; pasados ±11 MHz el filtro rechaza ≥ 55 dB y ya no se ve, **[C]** por el espectro del ruido), no los registros (§5.8).

Comandos (sustituir `SERIAL` por el de las gafas; hay otro dispositivo con ADB):

```bash
adb -s SERIAL push analog/probe/iqloop.sh /blackbox/iqloop.sh
```

```bash
adb -s SERIAL shell 'sh /blackbox/iqloop.sh 20 2 /blackbox/iq_p2_paso3'
```

```bash
adb -s SERIAL pull /blackbox/iq_p2_paso3 analog/probe/captures/p2_paso3
```

```bash
python3 analog/probe/benchsum.py analog/probe/captures/p2_paso3 --ref analog/probe/captures/p0/t100_FAD40000.bin
```

Latido (P1), con el resumen del contador:

```bash
adb -s SERIAL shell 'i=0; while [ $i -lt 300 ]; do busybox devmem 0xFFFC111E 8; usleep 100000; i=$((i+1)); done' | tr -d '\r' | sort | uniq -c
```

Cada iteración vuelca ~0,6 MB y tarda ~2,5 s, así que un paso de 20 iteraciones son ~50 s y 12 MB. Borrar los directorios de `/blackbox` al terminar cada prueba.

## 8. Reglas

- Solo leer las regiones de `sdrs_log` (`F8000000`, `F8800000`, `F9000000`, `FAC52000`, `FAD40000`, `FFFC0000`, y las de DDR `0B6DA000`, `118FF000`, `11A00000`, `11F00000`).
- No leer `0x10420000` (reinicia las gafas).
- Sin AMT, sin `forse_tx`, sin `pair`/`reboot`/`reverse`/`auto`.
- Los volcados de las gafas se borran de `/blackbox` al terminar.
