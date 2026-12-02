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
| **Sin enlace** (buscando) | `0x00` «no trabaja»; contador `0x111E` fijo en `0x8e` en tres volcados seguidos | salta entre **5745 y 5839 MHz**, 20 MHz, ganancia 60 | `sync 0`, `DlFreq 0` |
| **Con enlace** (5735 MHz, MCS 22) | `0x02` «normal»; contador `0xd8`, `0xd8`, `0xd9` | 5735 MHz, 20 MHz, ganancia 20–21 | `sync 1`, SINR 11, `RSSI0 − Noise0 = 12` |
| **Pérdida de enlace** | no volcado | deja el canal en ≤ 3 s y vuelve a saltar 5839 / 5745 | `DlFreq` congelado |
| **Interferente fuerte cercano** (VTX analógico, misma banda) | no volcado | nivel del búfer IQ ~36 dB menor; registros a 1,4 MHz (1920 kHz), 5766 MHz, ganancia −10; el búfer deja de rellenarse | `dschNum 1`, `dschErr 1`, SINR −6 |

Los estados «sin enlace» y «con enlace» salen de los volcados de `FFFC0000` y `F8000000` de la misma sesión; los otros dos, de los registros RF y del log (no se volcó `FFFC0000` en esas pruebas). Frecuencias de búsqueda fijadas en el código del R7: 5839 y 5745 MHz **[C]** ([radio-rx-chain.md](radio-rx-chain.md) §6.5).

## 4. Qué es el «test de RF» de serie

- `test_rf.sh` **no mide RF**: lee el contador `seq` de `modem_info.sh cps` dos veces, con 1 s de diferencia, y da «pass» si cambió **[C]**. `aging_test.sh` lo lanza como caso «cp state» cada ~10 s durante 2 h **[C]**.
- **[I]** Con el contador fijo en `0x8e` que vimos sin enlace, ese test de serie daría «rf test failed» con las gafas sin enlace. No está comprobado con lecturas a 10 Hz (ver §6, prueba E).
- `modem_info.sh boot` espera `0xBBEE3388` / `0x00003344` en `0x1120` / `0x1124`, que valen **0** en nuestros volcados, así que diría «ignormal boot» aunque la radio funcione **[C]**. No usarlo como criterio.

## 5. Lo que el banco tiene que establecer

1. **Unidades y calibración de `RSSI`/`Noise`/`RSRP`.** Con enlace `RSSI0 − Noise0 = 12` frente a `fSINR 11`, lo que sugiere ~1 dB por unidad **[I]**. Pero los valores absolutos (−1835, −1847) y el salto a −8689 con ganancia 60 no tienen interpretación **[?]**. Necesita una fuente de potencia absoluta conocida: **con un solo VTX no se puede**.
2. **Ganancia ↔ potencia de entrada.** Índice 20–21 con enlace, 60 con solo ruido, −10 en modo estrecho **[C]**. La curva en dB absolutos necesita fuente calibrada; la **relativa** sí se puede sacar con los pasos de potencia del VTX (prueba P2).
3. **Banda pasante y desplazamiento real.** Filtro de ~19 MHz sin enlace **[C]**. Dónde cae una señal respecto a la frecuencia nominal **[?]**: se mide moviendo el VTX por sus canales (prueba P3).
4. **Salto 5745/5839:** orden y tiempo de permanencia **[?]** (prueba P0).
5. **Estado del CP durante la búsqueda:** ¿pasa a `7` «búsqueda»? Sin enlace vimos `0` **[?]** (prueba P0).
6. **Contador `0x111E`:** ¿latido o contador de eventos? **[?]** (prueba P1).
7. **Informe de intensidad por canal:** si funciona sin enlace y qué escala usa **[?]**.
8. **Qué configuración RF está activa en cada captura.** Los registros de `F8000000` son un anillo de configuraciones por salto (hasta 10 entradas); no sabemos cuál es la activa **[?]**. Por eso, en estados de salto, la frecuencia y la ganancia de una captura se deducen por la posición de la señal, no de los registros.

**Clasificador del búfer IQ [C].** `benchsum.py` compara el espectro de los primeros 16 KB del búfer con un volcado de solo ruido. En 45 volcados del bucle de pérdida de enlace salieron tres clases sin solapes:

| Clase | Bandas de los bordes sobre el ruido | RMS | Qué es |
|---|---|---|---|
| Muestras del frontal | −1 a +8 dB | 22–119 | Se ven los flancos del filtro de canal |
| Datos procesados | +70 a +74 dB | 988–1484 | Espectro plano sin flancos (la Vista buscando, o enlace) |
| Modo estrecho (1,4 MHz) | ≈ 0 dB, centro −35 dB | 3 | Modo de 1,4 MHz (1920 kHz en los registros) |

Solo la primera clase sirve para medir el VTX.

## 6. Banco con un solo VTX analógico (solo recepción)

**Qué da un VTX:** pasos de **frecuencia** (su tabla de canales, nominal; el error real del VTX es **[?]**, probablemente de unos MHz), pasos **relativos** de potencia (sus niveles: 25 → 200 mW son 9 dB si la salida real sigue la tabla, **[S]**) y la **distancia** (duplicarla ≈ −6 dB en espacio libre; en interior hay multitrayecto, **[S]**). **Qué no da:** nivel absoluto. Las medidas serán relativas.

**Montaje común:** gafas en modo normal, **Vista apagada** (salvo P4), VTX en un dron fijo a 1–2 m con la misma orientación de antena en todas las pruebas, **nunca encender el VTX sin antena**. Cambiar canal y potencia desde el OSD de Betaflight, como en uso normal.

| Prueba | VTX | Qué se hace | Qué se obtiene |
|---|---|---|---|
| **P0. Línea base** | apagado | `iqloop.sh 300 2` (~12 min) | Ruido de referencia del frontal en cada frecuencia de búsqueda (`--ref` del resto), orden y permanencia del salto 5745/5839, estado del CP en búsqueda |
| **P1. Latido** | apagado (y con la Vista enlazada si se puede) | leer `0x111E` a 10 Hz durante 30 s | Si el contador es un latido y si el test de serie fallaría sin enlace |
| **P2. Umbral y ganancia relativa** | canal más cercano a una frecuencia de búsqueda (F6 5840 para 5839, A7 5745 para 5745) | subir la potencia paso a paso desde la mínima; en cada paso `iqloop.sh 20 2` | A qué paso la radio pasa a modo estrecho o a datos procesados; si el exceso espectral crece ~ como los pasos de potencia (**linealidad relativa**) |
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

## 7. Reglas

- Solo leer las regiones de `sdrs_log` (`F8000000`, `F8800000`, `F9000000`, `FAC52000`, `FAD40000`, `FFFC0000`, y las de DDR `0B6DA000`, `118FF000`, `11A00000`, `11F00000`).
- No leer `0x10420000` (reinicia las gafas).
- Sin AMT, sin `forse_tx`, sin `pair`/`reboot`/`reverse`/`auto`.
- Los volcados de las gafas se borran de `/blackbox` al terminar.
