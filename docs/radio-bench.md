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

1. **Unidades y calibración de `RSSI`/`Noise`/`RSRP`.** Con enlace `RSSI0 − Noise0 = 12` frente a `fSINR 11`, lo que sugiere ~1 dB por unidad **[I]**. Pero los valores absolutos (−1835, −1847) y el salto a −8689 con ganancia 60 no tienen interpretación **[?]**. Hace falta una fuente de potencia conocida.
2. **Ganancia ↔ potencia de entrada.** Índice 20–21 con enlace, 60 con solo ruido, −10 en modo estrecho **[C]**; la curva completa **[?]**.
3. **Banda pasante y desplazamiento real.** Filtro de ~19 MHz sin enlace **[C]**; dónde cae una señal respecto a la frecuencia nominal con la radio fija **[?]**. Las pruebas con VTX se hicieron sin saber la frecuencia real de la radio (el log estaba congelado).
4. **Salto 5745/5839:** orden y tiempo de permanencia **[?]**.
5. **Estado del CP durante la búsqueda:** ¿pasa a `7` «búsqueda»? Sin enlace vimos `0` **[?]**.
6. **Contador `0x111E`:** ¿latido o contador de eventos? **[?]**.
7. **Informe de intensidad por canal:** si funciona sin enlace y qué escala usa **[?]**.

## 6. Pruebas propuestas (solo recepción, por cable o con atenuación)

| Prueba | Montaje | Qué se registra | Responde a |
|---|---|---|---|
| **A. Línea base sin enlace** | Vista apagada, 10 min | `FFFC0000` + `F8000000` + log cada 1 s | §5.4, §5.5 |
| **B. Línea base con enlace** | Vista enlazada y quieta, 10 min | lo mismo | referencia de SINR/MCS/ganancia |
| **C. Barrido de atenuación** | Atenuadores calibrados entre la Vista y las gafas, pasos de 3 dB | ganancia, `fSINR`, `RSSI`, `Noise`, `DlMCS`, `dschErr` por paso | §5.1, §5.2 |
| **D. Interferente co‑canal** | VTX analógico con atenuadores calibrados | lo mismo + estado CP | cuánto interferente degrada el enlace |
| **E. Latido** | cualquier estado, 30 s | `0x111E` leído a 10 Hz | §5.6 y el test de serie |

Hace falta instrumentación con nivel conocido (atenuadores calibrados o generador). Para todas, ampliar `iqloop.sh` para volcar también `FFFC0000:16` en cada paso (16 KB, coste despreciable): hoy solo vuelca `F8000000` y `FAD40000`, por lo que el estado del CP no aparece en la línea temporal.

## 7. Reglas

- Solo leer las regiones de `sdrs_log` (`F8000000`, `F8800000`, `F9000000`, `FAC52000`, `FAD40000`, `FFFC0000`, y las de DDR `0B6DA000`, `118FF000`, `11A00000`, `11F00000`).
- No leer `0x10420000` (reinicia las gafas).
- Sin AMT, sin `forse_tx`, sin `pair`/`reboot`/`reverse`/`auto`.
- Los volcados de las gafas se borran de `/blackbox` al terminar.
