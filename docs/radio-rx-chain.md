# Radio de las Goggles V2: cadena de recepción

Notas de ingeniería inversa sobre cómo se procesa la señal de radio en las DJI Goggles V2 (gl170), desde la antena hasta el vídeo en pantalla. Este documento se va ampliando a medida que avanza el análisis.

## Niveles de certeza

Cada afirmación lleva una etiqueta:

| Etiqueta | Significado |
|---|---|
| **[C] Confirmado** | Está literalmente en el binario (cadena, tabla, cabecera) o se ha medido en hardware. Se cita fichero y offset. |
| **[I] Inferido** | Deducido de nombres de funciones, mensajes de error o terminología, sin desensamblar el código. Muy probable, pero no verificado. |
| **[S] Supuesto** | Hipótesis basada en conocimiento general (LTE, CEVA, otros chips DJI). Puede ser incorrecta. |

Ningún punto de este documento procede todavía de desensamblado. Cuando se desensamble una función, la etiqueta pasará a [C] y se anotará la dirección.

## Fuentes

| Fichero | Origen | Notas |
|---|---|---|
| `cp.img` | `~/Downloads/gl170_v01.07.0000/decrypted/pkg/cp.img` (firmware V01.07.0000, build 10.05.20.64, fecha de cabecera 2023‑03‑21) | Descifrado con `dji_imah_fwsig.py`, clave TBIE‑2020‑02, firma no verificable (`-f`). Solo lectura: va firmado y no se puede modificar. |
| `cp_RTOSa.bin` | Módulo de `cp.img`, modo DIY (wm150_gls, Vista/Air Unit) | sha256 `81b1ef3bc182b098…` |
| `cp_X164a.bin` | Ídem, DSP CEVA X1643 | sha256 `48433319754cbd9a…` |
| `cp_X450a.bin` | Ídem, DSP CEVA XC4500 #0 | sha256 `3ff5b01e3c94a04d…` |
| `cp_X451a.bin` | Ídem, DSP CEVA XC4500 #1 | sha256 `c92fe09c3ca330eb…` |
| `lib/modules/pigeon_modem.ko` | Este repositorio (build 10.00.16.84) | Driver del lado Linux. Es de un build anterior al del `cp.img`. |

Los offsets son posiciones dentro de cada `.bin` extraído (no direcciones de memoria). Las direcciones de carga están en las cabeceras `.ini` de cada módulo (por ejemplo, los RTOS enlazan en `0x10020000`).

Solo se ha mirado el conjunto de imágenes del modo DIY (sufijo `a`). Los modos O3, Avata y FPV usan otras imágenes (sufijos sin letra, `c`, `d`) que no se han revisado para esto.

## 1. Arquitectura: qué núcleo hace qué

**[C]** `cp_LIST.bin` asigna una imagen a cada núcleo, por modo (wm170_gls, wm150_gls, upgrade_rcss, wm169_gls, wm169_air_unit_gls):

| Núcleo | Imagen (`cp_LIST.bin`) | Módulo DIY | Dirección de carga |
|---|---|---|---|
| ARM Cortex‑R7 | `pigeon_rta7.bin` (0xac) | `RTOSa` | `0x10420000` (enlaza en `0x10020000`) |
| ARM Cortex‑M0 | `pigeon_m0.bin` (0x2c8) | `M0IMa` | `0x10000000` |
| CEVA X1643 | `x1643.bin` (0x4e4) | `X164a` | `0x13000000` |
| CEVA XC4500 #0 | `xc4500_0.bin` (0x700) | `X450a` | `0x14000000` |
| CEVA XC4500 #1 | `xc4500_1.bin` (0x91c) | `X451a` | `0x15000000` |
| — | `share_info.bin` (0xb38) | `SHRIa` | — |
| — | — | `RFNVa`, `PHYSa` | `0x0B000000`, `0xBBD8000` |

- **[I]** Que "rta7" sea Cortex‑R7 y que x1643/xc4500 sean los DSP CEVA‑X1643 y CEVA‑XC4500 se deduce de los nombres.
- **[I]** `RFNV` = NVRAM de calibración RF. Se apoya en la cadena `RF_NVRAM LOAD ERR` del X1643 (0xacf68).
- **[S]** `PHYS` = parámetros de capa física. Solo se basa en el nombre y en una cabecera pequeña sin interpretar.
- **[I]** El X1643 tiene compilación `Jul  3 2020` (0xae160).

**[I] Base LTE.** Toda la terminología es de LTE: subtrama, SFN, PDCCH, PDSCH, PUCCH, TB/CB, HARQ, cell search, RRC/RRM. Las rutas de fuentes son `../PigeonPs/custom/hlc/…`, `../PigeonPs/custom/mac/…`.
**[S]** El PHY parece derivado de una pila LTE comercial (estilo LeadCore) adaptada por DJI.

## 2. Recorrido de la señal (recepción, aire → gafas)

```
antena ×2 → RF (LNA/PA, PLL) → ADC → Rx DFE (HW) → [XC4500 #0] sync + FFT + estimación de canal
         → [XC4500 #1] ecualización MIMO + demapeo QAM → [HW BRP] decodificación de canal + HARQ
         → [R7] MAC → AES → H.264 → vdec HW → LCDC/MIPI → pantallas
                     └→ mensajes ICC / memoria compartida → Linux (pigeon_modem.ko)
```

El X1643 no está en el camino de los datos. Coordina y temporiza todo lo anterior (RF, AGC, DFE, HARQ).

### 2.1 Antena y RF

- **[C]** El X1643 contiene el driver RF. Mensajes de error: `PLL LOCK FAIL` (0xabdec), `synt freq set value err` (0xad05c), `RC CAL FAIL` (0xac550), `input nf err` (0xabdfc), `2G freq offset is not support` (0xabe0c), `chain_num err` (0xabe4c).
- **[C]** Habla con el hardware por I2C y SPI: `I2C0 ret:%d` (0xac73c, también I2C3/4/5), `INVALID SPI ID` (0xac7fc).
- **[C]** Política del amplificador de potencia por banda: `UAVSS: 2G PABYPASS` (0xad5b0), `UAVSS: 5G NO_PABYPASS` (0xad5c4).
  - **[I]** En 2,4 GHz se salta el PA; en 5,8 GHz se usa.
- **[I]** Dos cadenas de recepción. Se basa en `chain_num`, `rx ant error` y en que el R7 registra `DRssi0` y `Drssi1` (0x267f4, 0x267fc).
- **[C] (en hardware, ver memoria del proyecto)** La frecuencia se pasa como `nf` = MHz − 3186. El registro de radio `DlFreq 2398` coincidió con 5584 MHz medido con el cronómetro de vueltas.
  - **[I]** Que el X1643 reciba ese mismo `nf` se basa en `input nf err` y `nf is error`.
- **[S]** Qué transceptor RF es (integrado en el SoC o externo) está sin identificar.

### 2.2 ADC y frontal digital (Rx DFE)

- **[C]** El X1643 configura un bloque "Rx DFE": `DdRxDfeInitAddWinCoef: rxdfe path index error!` (0xab91c), `rx dfe bitmap err`.
- **[I]** El DFE es hardware y aplica ventana/filtrado por cada camino de antena. Se deduce de "path index" y de que el DSP solo escribe coeficientes.
- **[S]** El DFE incluye diezmado, corrección DC/IQ y conversión de frecuencia, como en un frontal LTE típico. No hay cadenas que lo confirmen.
- **[C]** Hay mensajes `DAC ABB MAPPING ERROR` (lado TX, ABB = analog baseband).

### 2.3 AGC

- **[C]** El AGC está en el X1643: `agc can't get fine` (0xac5cc), `agc index out of range.` (0xad018), `DEBUG MGAP AGC` (0xae068).
- **[I]** Es un lazo por software con una tabla de ganancias indexada y una fase gruesa y otra fina ("can't get fine").
- **[I]** Usa huecos de medida (MGAP) para medir. No es compatible con LBT a la vez: `Cannot support LBT and MGAP in the same time!` (0xae4b0).
- **[C] (2026‑12‑09)** Tablas de ganancia del AGC localizadas en la sección `.data` DDR de `cp_X164a.bin`: **`0x11610C74`** (2,4 GHz, ≥ 58 entradas × 8 B) y **`0x11610E4C`** (5,8 GHz, ≥ 58 entradas × 8 B), formato `int16[4] = {gain_dB (-46..+27), lna_idx (0..3), tia_idx (0..2), pga_idx}`, más tabla auxiliar en **`0x11611060`** (stride 6 B). Residen en DDR protegida por `f0480000.tzasc`. `cp_RFNVa.bin` (`0x0000..0x5FFF`) usa tablas firmadas `int8` con centinela `0x9c` (`-100`, entrada deshabilitada), idénticas a `pwr.bin` de Sparrow2 (Goggles 3).

### 2.4 Temporización (trama y TPU)

- **[C]** El X1643 gestiona un temporizador de trama y una unidad de "timing points": `DjiFrameTimerCreate` (0xad210), `TP INSTR OVERFLOW` (0xad170), `spi cmd num overflow`, `TP gap time overflow`, conversiones `dd_local2abs` y `dd_net2local`.
- **[I]** Los comandos SPI al RF (cambios de ganancia o frecuencia) se programan para ejecutarse en instantes concretos de cada subtrama, como en un módem LTE.
- **[I]** La subtrama dura 1 ms. Los presupuestos de tiempo de los DSP son de 1 a 1,2 ms (ver 2.5 y 2.6).

### 2.5 Sincronización, FFT y estimación de canal (XC4500 #0)

- **[C]** Sincronización: `slot_peak_pos error!` (0x75764), `sync: wrong ics mode` (0x75718), `Bin Try Index Error!` (0x755c8), `sync: do not support bw<=5Mhz`, `Not Support DL 5M Sync!`.
  - **[I]** ICS = búsqueda inicial del enlace ("initial cell search"). El pico de slot es la detección del sincronismo.
  - **[S]** "Bin try" es la búsqueda del error de frecuencia (CFO) probando varios desplazamientos.
- **[C]** FFT: `wrong ifft size` (0x755b8), `fft m int msg invalid` (0x75a38).
- **[C]** Estimación de canal con presupuesto de tiempo: `DL RxChEst runs longer than 1.2ms` (0x75998), `UL RxChEst runs longer than 1ms`, `invalid rs type` (0x75858).
  - **[I]** Usa señales de referencia (RS) piloto, como LTE.
- **[C]** Conversión a dB: `algo_cf linear to db outdata format is error!` (0x75a90).
  - **[I]** Aquí se calculan las medidas de potencia y SNR que luego reporta el X1643 (`SIGNAL:slave=%d,time=%ld, snr=%d`, X1643 0xae0e8).

### 2.6 Demodulación (XC4500 #1)

- **[C]** MIMO: `DdMimoMemAllocLookup: invalid bw ind` (0x678fc), `mimo error int !`.
  - **[I]** Combina o ecualiza las dos antenas de recepción. Puede ser MRC o MIMO real; no se sabe cuál.
- **[C]** Modulación: `e_modulation_type error` (0x679e8), `not soupport modulation type!!!!` (0x67b6c).
  - **[I]** Demapeo QAM a bits blandos (LLR).
- **[C]** Tareas: `AlgoSc2RxPriTask`, `AlgoSc2RxSecTask`, `AlgoSc2TxTask`, `AlgoSc2BitRevTask` (0x67e24).
  - **[S]** BitRev = reordenación de bits (desentrelazado) antes del decodificador.
- **[C]** Presupuesto: `DL RxDemod runs longer than 1ms` (0x67ad8).
- **[C]** `SRC os number error` (0x67a78), `SRC bandwith error`.
  - **[S]** SRC = conversor de frecuencia de muestreo con factor de sobremuestreo. Sin confirmar.

### 2.7 Decodificación de canal y HARQ

- **[C]** `DdTxBrpOneTbComputeCbInfo: F is not zero.` (X1643 0xab718). También aparece en el X451.
  - **[I]** Es la segmentación de un bloque de transporte (TB) en bloques de código (CB) con F bits de relleno, exactamente el procedimiento del turbo‑código de LTE (TS 36.212). Indica codificación de tipo turbo, no LDPC.
  - **[I]** "BRP" (bit rate processing) es un acelerador hardware: `DdTxBrp: Reset Overtime!`, `1 Tb Complete Overtime!`. Las cadenas encontradas son del lado TX.
  - **[S]** La decodificación RX también se hace en el BRP. No hay cadena equivalente "DdRxBrp" que lo confirme.
- **[C]** HARQ en el X1643: `DL HARQ index error` (0xadea4), `UL HARQ index error`, `UAV not support harq`, `UL not support harq!`.
  - **[I]** Hay retransmisiones HARQ en bajada y no en subida.

### 2.8 Capas altas en el R7 (RTOSa)

- **[C]** Ficheros fuente: `dji_hlc.c` (0x15f1f), `dji_rrc.c` (0x3e40b), `dji_rrm.c` (0x45ee7), `dji_tbs_map.c` (0x4ebcb), `dji_hlc_x1643_intf.c` (0x3c91b), `dji_apcp_shram_intf.c` (0x1591f), `media_mac_if.c` (0x6b6e7), `dji_aes.c` (0x7cfce).
  - **[I]** HLC = control de enlace. Decide frecuencia, ancho de banda y MCS, y envía órdenes al X1643. RRC/RRM gestionan estados y recursos. `tbs_map` traduce el MCS a tamaño de bloque.
- **[C]** Cifrado: `sdr_sec, AES256 …` (0x805a0), `algo_type == E_SECURE_AES_256 || algo_type == E_SECURE_AES_128`, claves de sesión guardadas en `data/sdr_sec_record`.
  - **[I]** El flujo de vídeo va cifrado con AES y se descifra en el R7.
- **[C]** Decodificador de vídeo y pantalla en el mismo RTOS: `h264hwd_decoder.c` (0xce4d0), `wl_codec_vdec` (0x113609), LCDC/MIPI DSI, `LT9611` (0x71139, salida HDMI).
  - **[I]** El H.264 se decodifica en hardware controlado por el R7 y se envía directamente a las pantallas. Linux no participa en el camino del vídeo.
  - **[S]** En los modos que no son DIY el reparto podría cambiar. Sin revisar.
- **[C]** Registros visibles: `DlFreq` (0x26738), `DRssi0`, `Drssi1`.
- **[C]** Escaneo de canales de carreras: `P_L1C_HLC_SCAN_RACING_CHN_IND: num=%d, bw=%d, mode=%d, ch_info=[…]` (0x190f44).
  - **[I]** Devuelve por canal un valor de ocupación y potencia. Es lo más parecido a un analizador de espectro que existe, pero no da la señal.

### 2.9 Lado Linux

- **[C]** `pigeon_modem.ko` está compilado desde `…/driver/icc_v2/…` (0x7c32a). Hace de puente: abre canales ICC, mapea memoria de recepción y entrega paquetes (`GET_BRIDGE_RX_PKT` 0x8a77, `fail to remap rx memory` 0x8064).
- **[I]** Por ahí pasan mensajes de control, estado y registros del CP, no muestras IQ.
- **[I]** El R7 tiene un interfaz de memoria compartida AP/CP (`dji_apcp_shram_intf.c`). Encaja con la estructura compartida `0x0B52A000` vista en el análisis del emparejamiento (bindfix).

## 3. Formato del enlace

| Dato | Valor | Certeza | Evidencia |
|---|---|---|---|
| Anchos de bajada | 10 / 20 / 40 MHz | [C] | assert en RTOSa con `E_L1C_BANDWIDTH_10M/20M/40M` (0x1910aa) |
| Ancho de subida | 1,4 MHz | [C] | `pMsg->t_config.u16_ul_bandwidth == E_L1C_BANDWIDTH_1P4M` (0x1842b) |
| Bajada < 10 MHz | no admitida en sincronización | [C] | `sync: do not support bw<=5Mhz` (X450) |
| Canales de bajada | PDCCH0, PDCCH1 (control), PDSCH (datos/vídeo) | [C] nombres / [I] función | `pdcch0 only`, `pdsch sync type error` (X450); `pdcch0payload.bin`, `pdschpayload.bin` (X164) |
| Canales de subida | PUCCH1, PRSCH | [C] nombres / [I] función | `PUCCH1 Payload Overflow` (X164 0xae3a0), `prsch rx ant error` (X450 0x75cf4) |
| Subtrama | 1 ms | [I] | presupuestos de 1 / 1,2 ms en X450/X451 |
| Modulación | OFDM en bajada | [I] | FFT/IFFT, RS, estimación de canal |
| Codificación | tipo turbo (segmentación LTE) | [I] | `F is not zero` |
| LBT / huecos de medida | existen | [C] | `Cannot support LBT and MGAP…` |
| Frecuencia | `nf` = MHz − 3186 | [C] (hardware) | `DlFreq 2398` = 5584 MHz |

## 4. Implicaciones para los proyectos

| Afirmación | Certeza |
|---|---|
| Las muestras IQ solo existen en el DFE y en la memoria de los DSP. | [I] |
| No hay ninguna vía que *exporte* IQ a Linux en tiempo real. Sí se puede leer memoria física con `/dev/fmem` (sección 6.3), lo que permitiría instantáneas si se localiza el búfer. | [I] sin exportación; [C] `/dev/fmem` |
| El `cp.img` va firmado (PRAK) y no se puede re‑firmar, así que cambiar el procesado de los DSP (por ejemplo, para demodular FM analógico) no es viable. | [C] firma no verificable con claves públicas; [I] que el arranque la compruebe |
| Lo que sí se puede controlar desde Linux: frecuencia (mod low‑band, verificado en hardware), ancho de banda y MCS mediante mensajes, y leer RSSI/SNR/escaneo. | [C] frecuencia; [I] el resto |

## 5. IQ, demodulación y recepción de analógico

### 5.1 Qué parte de la cadena depende del tipo de señal

| Etapa | ¿Sirve para cualquier señal? | Certeza |
|---|---|---|
| Antena, LNA, PLL (2.1) | Sí. Sintoniza cualquier frecuencia dentro de su rango; el mod low‑band lo demuestra (5584 MHz). | [C] frecuencia fuera de tabla; [S] rango exacto del sintetizador |
| ADC + Rx DFE (2.2) | Sí. Entrega muestras IQ de lo que haya en el canal, sea cual sea el tipo de modulación. | [C] búfer IQ visto en hardware (6.4); [S] frecuencia de muestreo |
| AGC (2.3) | Casi. Ajusta la ganancia según potencia, pero sus medidas se programan en la trama DJI. | [I] |
| Sync / FFT / estimación de canal (2.5) | **No.** Busca el sincronismo de la señal DJI. Si no lo encuentra, no pasa nada a las etapas siguientes. | [I] |
| Demodulación y decodificación (2.6, 2.7) | **No.** OFDM + QAM + turbo, específico del enlace DJI. | [I] |

**[I]** Las muestras IQ son el último punto donde la señal es "genérica". Recibir otra modulación (por ejemplo FM analógico) exigiría código nuevo justo ahí, en lugar de la etapa de sincronización.

### 5.2 Qué haría falta para analógico (FM, 5,8 GHz)

Pasos de un receptor de vídeo analógico y quién los haría:

| Paso | Dónde tendría que ejecutarse | Viable | Certeza |
|---|---|---|---|
| Sintonizar 5,3–5,9 GHz | RF actual | Sí | [C] rango probado en 5584 MHz; [S] resto |
| Filtrar ~20 MHz de canal | DFE en modo 20 MHz | Sí, la banda pasante es ~19 MHz (62 % de 30,72 Msps) | [C] forma del filtro medida; [I] fs = 30,72 Msps |
| Discriminador FM (IQ → vídeo compuesto) | Código nuevo en un DSP CEVA | **No**: código de DSP firmado | [C] firma PRAK no verificable con claves públicas; [I] que se compruebe al arrancar |
| Decodificar PAL/NTSC (sincronismos, color) | Código nuevo en DSP o R7 | **No**: firmado | ídem |
| Llevar la imagen a las pantallas | Pipeline LCDC del R7 | Solo desde el R7 (firmado) | [I] |

### 5.3 Formas de sacar IQ que existen

- **[C]** Estadísticas del enlace visibles en el registro del R7 (cadenas contiguas en `cp_RTOSa.bin` 0x26738–0x26814): `DlFreq`, `DlBw`, `UlMcs`, `DlMcs`, `TxPower`, `goodput`, `fSINR`, `noise0`, `noise1`, `SINR0`, `SINR1`, `RSSI0`, `RSSI1`, `RSRP0`, `RSRP1`, `DRssi0`, `Drssi1`, `fFO1`.
  - **[I]** Son valores agregados (dB, offset de frecuencia), no muestras.
- **[C]** Escaneo de canales de carreras (2.8): ocupación por canal.
- **[C]** `DIAG recv DUMP_MEM_REQ %x, %d` (0x4d80): lectura de memoria por diagnóstico.
  - **[S]** En teoría podría leer un búfer IQ de la memoria de un DSP. En la práctica serían instantáneas sueltas, sin tiempo real: inútil para vídeo y sin probar.
- **[C]** `CPA7_dump_file`, `DSP0_dump_file`, `DSP1_dump_file` (0x24434–0x24454).
  - **[I]** Volcados de memoria tras un fallo (assert), no un flujo de datos.
- **[C]** `u32_tpu_snapshot_type` (X1643 0xac8bc).
  - **[S]** Es una captura de tiempos de la TPU, no de muestras.

- **[C]** Linux puede leer memoria física con `/dev/fmem`, incluidas las memorias de los DSP que vuelca `sdrs_log` (sección 6.3).
  - **[S]** Si el búfer IQ está en una de ellas, se pueden sacar instantáneas de IQ desde Linux. Sería lento y sin tiempo real, pero basta para localizar el búfer y estudiar su formato.

**[I] Conclusión:** no hay ningún flujo IQ continuo hacia Linux. Como mucho, instantáneas por `/dev/fmem`.

### 5.4 La vía que sí existe: AV‑in (ADV7280)

- **[C]** El R7 tiene un driver completo del decodificador de vídeo analógico ADV7280M (`adv7280m: … init`, `set_video_standard`, `video_streamon`, `read_status`, `free_run`; 0x926e4–0x93964) y el mensaje `ANALOG_MODE_SET_REQ:` (0x352d4).
- **[I]** Ese chip recibe vídeo compuesto por un pin físico (entrada AV) y lo convierte a digital para las pantallas. Ya hace el paso "decodificar PAL/NTSC" en hardware.
- **[S]** La forma realista de ver analógico en las gafas es un receptor externo de 5,8 GHz (módulo tipo RX5808) conectado a esa entrada AV. No necesita tocar firmware firmado.
- **[S]** No se sabe cómo lo hace el mod analógico de Visor para Goggles 3; su web pública no da detalles.

## 6. Mapa de memoria y canales AP↔CP

Fuente: device tree de Linux en `normal.img` (firmware V01.07, descifrado con TBIE‑2020‑02). Hay 6 DTB; el de nuestras gafas es `DTB2`, modelo "DJI Pigeon WM170 GLASS V2". El nodo `modem` es idéntico en el DTB7 (WM150 GLASS V5).

### 6.1 Memoria

| Rango | Uso | Certeza |
|---|---|---|
| `0x08000000`–`0x13F00000` | `modem_rsv_region@0`, `no-map`: DDR reservada al CP (imágenes, búferes) | [C] |
| `0x1B700000`–`0x3D000000` | `modem_rsv_region@1`, `no-map` | [C] |
| `0x60000000`, 8 MB | `modem,top_sys`: registros del subsistema módem | [C] nombre / [S] que el DFE, la TPU y el ABB estén aquí |
| `0xFFFC1000`, 4 KB | `modem,top_share`: SRAM compartida (el estado del enlace en `0xFFFC111D` del bindfix cae aquí) | [C] |
| `0x0B52A000`, 64 KB | `modem,nvram_uncal_share` (la estructura compartida del análisis de emparejamiento) | [C] |
| `0x0B53A000`, 128 KB | `modem,nvram_cal_share` | [C] |

### 6.2 Canales ICC (AP = Linux, ap1 = R7, dsp0–2 = X1643, XC4500 #0, #1)

| Canal | ICC | Memoria compartida | Notas |
|---|---|---|---|
| `dmi_log_x1643` / `xc4500_0` / `xc4500_1` / `rta7` | ap0↔dsp0/1/2, ap0↔ap1 | `0x13500000`… | registros (logs) de cada núcleo [C] |
| `dmi_msg_remote_cmd`, `local_cmd`, `amt_cmd` | ap0↔ap1 1.0/2.0/3.0 | `0x13678000`… | mensajes de control [C] |
| `dmi_data_video` | ap1→ap0 6.0 | `0x0DBDA000`, 512 KB, paquetes de 2 KB | vídeo crudo del R7 a Linux [C] nombre |
| `dmi_display_tx` / `dmi_display_rx` | ap0→ap1 8.0 / ap1→ap0 8.0 | — | **canal de pantalla de Linux al R7** [C] nombre / [S] que permita enviar imágenes |
| `dmi_media_video` | ap1→ap0 11.0 | `0x35000000`, 12 MB | [C] |
| `dmi_liveview_store` | ap1→ap0 10.0 | `0x3C000000`, 6 MB | [C] |

**[S]** `dmi_display_tx` podría ser la vía para mostrar imagen sin tocar el R7: el DSP deja el cuadro en DDR compartida, Linux lo recoge y lo envía por ese canal. Sin verificar.

### 6.3 Acceso a memoria física, TZASC, MMU del R7 y formato de los DSP CEVA (actualizado 2026‑12‑08)

- **[C]** El kernel incluye el driver `fmem` (cadena `fmem` en el kernel descomprimido). `bin/dump_p1_bw.sh` lee DDR con `busybox dd if=/dev/fmem`.
- **[C]** `bin/sdrs_log` vuelca, cuando muere un DSP, estas regiones (`busybox dd if=/dev/fmem bs=1K skip=<dir/1024> count=<KB>`): `0xF8000000` 64 KB, `0xF8800000` 512 KB, `0xF9000000` 512 KB, `0xFAC52000` 88 KB, `0xFAD40000` 512 KB, `0xFFFC0000` 16 KB, `0x0B6DA000` 5 MB, `0x118FF000` 4 KB, `0x11A00000` 4100 KB, `0x11F00000` 4 MB.
- **[C] (2026‑12‑08)** Tabla MMU/MPU del Cortex‑R7 en `cp_RTOSa.bin` (`VMA 0x1017F6B8..0x1017FA90`) y formato en bloques de 32 bytes `(mem_type, byte_size, dsp_addr, 0…)` decodificado en `cp_X164a/X450a/X451a.bin` (ver detalle completo en [sesion-2026-12-08-hallazgos-y-arquitectura.md](sesion-2026-12-08-hallazgos-y-arquitectura.md)):
  - `0xF8000000` = DTCM de X1643; `0xF8800000` / `0xF8A00000` = DTCM (512 KB) / PTCM (192 KB) de XC4500 #0; `0xF9000000` / `0xF9200000` = DTCM / PTCM de XC4500 #1.
  - `0xFAB00000..0xFAF00000` (4 MB) = SRAM compartida de banda base L1 (incluye `0xFAC62000` cargada por `cp_X164a.bin` y el anillo IQ en `0xFAD76780`). **Confirma mapeo físico 1:1** de los DSP hacia la SRAM `0xFAxxxxxx` y la DDR.
  - `0x11A00000:4100K` y `0x11F00000:4096K` contienen las secciones `.data` en DDR de `XC4500 #0` (`0x11A84E40..0x11AC4000`) y `XC4500 #1` (`0x11F84E40..0x11FC4340`); **no son simples regiones vacías de log**.
  - El reinicio al leer `0x10420000` desde Linux lo causa el controlador TrustZone `f0480000.tzasc` (`tzasc_bug_on` en `start_dji_system_wm150.sh`).
- **[C] (2026‑12‑08) Sintonía fija RX‑only y escritura arbitraria en RAM por `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`):**
  - `SET_VT_CONFIG_INFO` con `SILENT_IND=1` (tag 10) + `FREQ=nf` (tag 1), usado por `listen_brdcast` (modo Audience), detiene los saltos de búsqueda en las gafas, silencia el transmisor y sintoniza cualquier frecuencia entre **5270 y 5924 MHz** (`nf` 2084–2738) sin usar AMT (`0x100518D0`, `0x1004CDA8`).
  - `DATA_WRITE_REQ` (`cmd_set=3, cmd_id=7`, `0x1005204C`) ejecuta `*(uint32_t *)addr = value` sin filtro en el propio Cortex‑R7 (`core=0`, `0x10039300`) o lo reenvía a los DSP (`core!=0`, `0x10042194`), permitiendo *hot‑patching* en RAM volátil sin modificar ni re‑firmar `cp.img`.
- Herramienta para buscar el búfer IQ en esos volcados: `analog/probe/` (rama `analog-dsp`).

### 6.4 Búfer IQ localizado (hardware, 2026‑11‑29)

- **[C]** Leer las memorias de los DSP por `/dev/fmem` con la radio en marcha funciona sin perturbarla (3 volcados, contador de trama avanzando, sin reinicios).
- **[C]** Búfer vivo con muestras IQ desde `0xFAD76780` hasta al menos `0xFADC0000` (301 184 bytes = 75 296 muestras complejas): I,Q intercalados, int16 little‑endian.
- **[C]** Sin enlace contiene ruido gaussiano a −47 dBFS, filtrado digitalmente (banda plana en el 62 % de fs, −56 dB fuera de banda) y con una muesca en DC.
- **[I]** Es la salida del Rx DFE (2.2), no el ADC crudo, en un receptor de conversión directa.
- **[S]** fs = 30,72 Msps. Sin medir.
- **[C]** Con enlace (5735 MHz, MCS 22) el mismo búfer contiene otra cosa: espectro plano, envolvente casi constante, ráfagas cada ~4796 muestras. Ninguna región volcada tiene entonces IQ temporal filtrado.
- **[I]** Es memoria de trabajo de un DSP que se reutiliza: IQ temporal solo mientras busca el enlace.
- **[S]** Es el búfer de captura de la búsqueda inicial (ICS, 2.5).
- **[C]** Con un VTX analógico fuerte a 3 MHz (R3, 5732 MHz) la **cola** del búfer (desde +24 KB) quedó **congelada** (0 % de cambios entre volcados) con el vídeo del VTX dentro, y el log mostró `dschNum 1, dschErr 1`. En la línea base sin VTX ni Vista (P0, 300 volcados, [radio-bench.md](radio-bench.md) §6) la cola **nunca** se congela y `dschNum` nunca pasa de 0: ambas cosas son específicas del VTX **[C]**. La cabeza del búfer a rms ~2 (36 dB menos), que antes atribuí al VTX, sale también sin él **[C]**. El FM no aparece en la cabeza.
- **[I]** Con el firmware de serie este búfer no sirve para recibir analógico en tiempo real.
- **[C]** Pero la zona que quedó congelada contiene una captura de 69 152 muestras cuya salida FM tiene un periodo de línea de vídeo de 1951,2 muestras (34 líneas).
- **[I]** Es el vídeo del VTX, en NTSC, y **fs = 30,72 Msps** (NTSC daría 30,70 MHz, ±0,15 %).
- **[C]** Al pasarla por `analog_rx` no engancha: solo ~9,4 µs por línea tienen amplitud fuerte (borrado, en el borde de la banda pasante, −0,319 fs); el resto llega 30–50 dB atenuado.
- **[I]** La excursión FM del VTX caía casi entera fuera de la banda pasante (~19 MHz). Para recibir analógico, la radio tiene que estar centrada en el VTX.
- **[C]** Con el VTX en A8 (5725) la señal desaparece; en A7 (5745) aparece una línea en +0,252 fs, pero débil y sin estructura de línea.
- **[I]** El espectro no está reflejado.
- **[I]** Con el firmware de serie no se ha conseguido ninguna captura con el FM dentro de banda, así que el receptor sigue sin validar con señal real.
- **[C]** En `0xF8000000` hay registros de configuración RF: `nf`, índice de ancho de banda (4), `30720`/`61440` kHz y 4 valores de ganancia (60 con ruido, 20–21 con enlace, **[I]** índice de ganancia). Junto a ellos, la tabla LTE de frecuencias de muestreo (1920…61440 kHz) y tamaños de FFT (128…4096).
- **[I]** fs = 30,72 Msps, con alta confianza: lo dicen la tabla y la medida del periodo de línea.
- **[C]** Mientras busca, la radio salta de frecuencia (5745 y 5839 MHz vistos). El `DlFreq` del log se queda congelado tras perder el enlace y no refleja la frecuencia real.
- **[C]** Con el VTX en F6 (5840 MHz) los registros estaban a 1,4 MHz (1920 kHz), 5766 MHz y ganancia −10. Ese estado **también ocurre sin VTX ni Vista** (P0b: son 1,40 s de cada ciclo de búsqueda de 3,07 s, el 46 % del tiempo), así que **no** es una reacción a la interferencia **[C]**; **[I]** es parte del ciclo de búsqueda.
- Detalle y siguientes experimentos: `analog/probe/README.md`.

## 6.5 Cómo manda el R7 la sintonía a L1 (desensamblado, 2026‑11‑29)

Herramienta: `arm-none-eabi-objdump -D -b binary -m arm --adjust-vma=0x10020000 cp_RTOSa.bin`.

| Hecho | Certeza | Evidencia |
|---|---|---|
| El código del R7 (RTOSa) es **ARM de 32 bits**, no Thumb | [C] | tablas de saltos y cargas `ldr rX, [pc, #…]` coherentes solo en modo ARM |
| Los logs no referencian sus cadenas: se emiten con un identificador numérico (`movw r0, #id` + `bl 0x100227d8`). Por eso muchas cadenas no tienen referencias | [C] | p. ej. id `0x210b` en el manejador de `SET_DEFINED_FREQ_BW` |
| `0x10038950` construye un mensaje de **32 bytes, tipo 10**, con `nf` (de `ctx+0x7c`) en +24, índice de ancho de banda (de `ctx+0x7e`) en +26 y un argumento en +28, y lo envía con `0x1005c114(ctx->byte0, msg)` | [C] instrucciones | |
| Ese mensaje es la orden de sintonía hacia L1 (X1643) | [I] | campos nf/bw; `assert` exige bw ∈ {3, 4, 5} = 10/20/40 MHz |
| `0x10038a70` es la **rutina de salto de frecuencia en búsqueda**: recorre una lista de hasta 40 entradas (`ctx+0xa4` índice, módulo 40), con `nf` u16 en `ctx+0xa8+2·i` y código de ancho de banda u8 en `ctx+0x148+i`; copia la entrada a `ctx+0x7c/+0x7e` y llama a `0x10038950` | [C] instrucciones / [I] significado | encaja con los saltos 5745/5839 MHz vistos en los registros RF |
| El manejador de `E_HLC_SET_DEFINED_FREQ_BW` (cerca de `0x100558fc`) lee el código de ancho de banda (`+12`) y la frecuencia (`+14`) pedidos de una estructura global en `0x10C6E398`, los compara con `ctx+0x7e/+0x7c` y, si cambian, llama a `0x10037cb4` (frecuencia), `0x100379e8` (ancho de banda) y `0x10038950` (envío a L1) | [C] instrucciones / [I] nombres | |
| `0x10038548` prepara la búsqueda con **frecuencias fijas en el código**: caso normal A = 2653 (**5839 MHz**) y B = 2559 (**5745 MHz**), código de ancho de banda 2; si `0x100372f8() == 7`, solo 5745; si `ctx[1] == 0` y no, solo 5839; si `0x10038518()` (área 0xC01/0xC41), inválidas; en otra banda (`0x10036198() != 1`), 1010 y 1067/2550 con código 3 | [C] constantes (`movw r0, #0xa5d` / `#0x9ff`) | |
| `0x10038490` rellena las 40 entradas eligiendo A o B con un generador pseudoaleatorio (LFSR en `0x1003833c`, semilla en `ctx+0x70`) | [C] instrucciones / [I] LFSR | |
| Esto coincide con lo medido en hardware: los registros RF alternan 5745 y 5839 MHz mientras la radio busca | [C] | sección 6.4 |
| En la estructura global `0x10C6E398`: **`+14` = nf (u16)** y **`+12` = código de ancho de banda (u8)**. Escritores: inicialización en `0x10039454` (`+14 = ctx+0x98`), el manejador de `0x1004f6c0` (copia la frecuencia de un mensaje a `+14` y directamente a `ctx+0x7c`) y un parser TLV en `0x100511c8` (frecuencia u16 validada con `0x10065100`, que devuelve 0xFF si no está permitida; elemento de tipo 4 = ancho de banda < 3) | [C] instrucciones / [I] significado | |
| El mensaje TLV es la configuración de canal que manda Linux al elegir canal (el camino que usó el mod low‑band) | [S] | |
| **(2026‑12‑08)** Parser TLV de `SET_VT_CONFIG_INFO` = `0x10050ff0` (llamado desde `0x100530f0`). Etiqueta 4: valor `< 3` se guarda en `global+12` y marca "ancho de banda cambiado"; valor `≥ 3` marca error y **descarta el mensaje entero** | [C] | `0x10051288–0x100512f4`, salida en `0x100517bc` |
| El ancho de banda pedido solo se aplica si `ctx[1] == 0` (unidad de aire): rama `0x100519c4` → código vía `0x100375dc`/`0x100361cc` (1→5, 2→4, 3→3, 4→2 = 40/20/10/5 MHz) → `ctx+0x7e` → orden de sintonía tipo 10 (`0x10038950`) | [C] instrucciones | |
| En las gafas (`ctx[1] != 0`) la rama de `SILENT_IND` llama a `0x10050c80` → `0x10041114`, que manda a L1 un mensaje **tipo 9 sin campo de ancho de banda** (solo `nf | 0xB0000000`). L1 conserva el ancho de banda de la última orden tipo 10, la del salto de búsqueda (código 2 → `bw 4`, 20 MHz) | [C] instrucciones / [I] que L1 lo conserva | explica `rate 30720 kHz, bw 4` fijo en las pruebas de `analog_tune --bw` |
| La lista de búsqueda usa código 3 (10 MHz) solo en la otra banda (`0x10036198() != 1`); en 5,8 GHz siempre código 2 | [C] | `0x10038548` |
| Conclusión: **no hay orden desde Linux que ponga las gafas a 10 MHz / 15,36 Msps**. Solo quedaría escribir la RAM del R7 (`DATA_WRITE_REQ`) en `ctx+0x7e` o en la lista `ctx+0x148`, pero `ctx` es una estructura grande (> 3 MB) pasada por pila, sin dirección estática conocida, y la RAM del R7 no se puede leer en vivo | [C] / [I] | |
| Con un canal manual elegido y sin Vista, la radio deja de saltar 5745/5839 y se queda en ese canal | — | no comprobable: las gafas no dejan elegir canal sin la unidad de aire enlazada |
| Al perder el enlace, la radio abandona el canal en ≤ 3 s y vuelve a saltar 5839/5745 | [C] | bucle de volcados, `analog/probe/README.md` |
| La Vista, al perder el enlace, transmite en 5839 MHz (una de las frecuencias fijas de búsqueda) para reencontrar las gafas | [I] | señal tipo DJI fuerte en 5839 con la Vista encendida tras perder el enlace por interferencia |

**Aviso [C]:** leer por `/dev/fmem` la dirección física `0x10420000` (donde se suponía cargado el código del R7) **reinicia las gafas** al instante (2026‑11‑29: uptime a 9 s, el fichero de salida ni llegó a crearse). Probablemente la zona está protegida por hardware. No leer direcciones fuera de las regiones que vuelca `sdrs_log` (sección 6.3), que sí son seguras. La RAM del R7 (`0x10C6xxxx`) queda sin poder leerse en vivo por este camino.

### 6.5.1 Búsqueda del AGC en el código del X1643 (2026‑12‑08)

| Hecho | Certeza | Evidencia |
|---|---|---|
| `cp_X164a.bin` desempaquetado en segmentos: código PTCM `0x0..0x2FF80`, código DDR `0x11400000..0x11426D00`, datos DTCM `0x1A00..0xE2C0`, datos DDR `0x11604E40..`, SRAM `0xFAC62000` | [C] | cabeceras de 32 bytes (§6.3) |
| Cadenas del AGC en datos DDR: `agc can't get fine` `0x1164E42C`, `agc index out of range.` `0x1164EE58`, `DEBUG MGAP AGC` `0x1164FE88`. Ninguna dirección aparece tal cual en el código ni en tablas de punteros: el CEVA codifica los inmediatos repartidos por los bits de la instrucción | [C] búsqueda / [I] causa | |
| El bloque de estado del AGC (`0xF8004220..0x42A0`) es `.bss` (ceros en la imagen); no hay parámetros iniciales del AGC junto a él | [C] | comparación imagen ↔ volcado vivo |
| El valor de 16 bits `0x4238` aparece 6 veces en `0x1141C601..0x1141C78D` (código DDR): candidato a la rutina del AGC. Sin confirmar: con instrucciones de longitud variable, las coincidencias pueden ser casuales | [S] | |
| Intento de deducir la codificación desde el binario: palabras de 16 bits; `0x3CA0` es casi seguro NOP (palabra más frecuente, en tiradas de 1–4); la secuencia `5880 5820` seguida de NOP aparece 323 veces en el código DDR cada 26–60 bytes, candidata a retorno de función (~600 funciones) | [I] estadística | |
| Ni direcciones absolutas (`0x114xxxxx`, cadenas `0x1164xxxx`) ni direcciones de funciones aparecen como campos de 16/32 bits legibles: los inmediatos van repartidos por bits. Sin el manual del ISA o el ensamblador de CEVA no se ha podido identificar la instrucción de llamada | [C] búsqueda | |
| No hay desensamblador público (Ghidra, IDA, binutils) para CEVA‑X1643; leer la rutina exige deducir antes la codificación de instrucciones | [C] búsqueda web | |
| **(2026‑12‑09)** Tablas de ganancia AGC localizadas en `cp_X164a.bin`: `0x11610C74` (2,4 GHz) y **`0x11610E4C`** (5,8 GHz), entradas `int16[4] = {gain_dB, lna_idx, tia_idx, pga_idx}` + `0x11611060` (stride 6 B) | [C] binario | ver [referencias-goggles3-opendji-visor.md](referencias-goggles3-opendji-visor.md) §3.1 |
| **(2026‑12‑09)** Descriptor vivo de captura IQ en DTCM Non‑Secure del X1643 **`0xF800E4C0`** (espejado en `+0x1820/+0x1840/+0xC0C4`): `{start_ptr, end_ptr = 0xFADD0780, nf, gain[0..1]}`, con `start_ptr` rotando `0xFAD76780 → 0xFAD94780 → 0xFADB2780` cada `1,000 ms`; potencias IQ por antena en `0xF8004238..0x425C`, ganancias `g[0..3]` en `0xF8004268..0x4270` e índices/punteros NVRAM (`0x0B52B118/0x0B52B1D0`) en `0xF8009F10..0x9F2C` | [C] 314 volcados hardware | `analog/probe/captures/` |
| **(2026‑12‑09)** Los 3 estados reales del AGC en `SILENT_IND=1` (`RMS ≈ 4218`, `114,3` y `8,74`) contienen vídeo FM coherente + *colorburst* NTSC de 40 IRE completo; no hace falta parchear el AGC en el X1643 | [C] capturas `slot_A/B/C.iq` | [referencias-goggles3-opendji-visor.md](referencias-goggles3-opendji-visor.md) §3.2 |

## 6.6 Modos de prueba (AMT, fábrica) y caminos hacia Linux (2026‑12‑02)

Motivación: un vídeo del usuario muestra otras gafas (modelo no identificable en los fotogramas; **[S]** Goggles 3 con un mod) recibiendo analógico con la radio interna, con un panel "ANALOG RECEIVER" que fija 5880 MHz, elige antena A–D y ajusta la ganancia. Se buscó en el firmware V2 un modo que fije frecuencia/ganancia/antena o saque IQ en tiempo real.

| Hecho | Certeza | Evidencia |
|---|---|---|
| `bin/amt_test_cmd` no es de radio: gestiona efuse y la clave RPMB | [C] | cadenas `efuse_pro`, `rpmb_key_inject` |
| AMT es un **puente PC ↔ procesador de radio**: `dji_hdvt_gnd` (y `dji_hg_wm150`) abren `/dev/dmi_msg_amt_cmd`, reenvían comandos que llegan del PC ("AMT forward cp command, cmdID=0x%x") y devuelven las respuestas ("forward to pc") | [C] cadenas / [I] flujo | |
| Hay modo de fábrica en el lado Linux: `SDR_AP_CMD_SDR_FACTORY_REQ`, "factory link test, fix band", "factory link test mode, reconfig sdr" | [C] cadenas | `dji_hdvt_gnd` |
| Hay petición de barrido de frecuencias y empuje de resultados: `hg_hdvt_sdr_scan freq req`, `chnl_freq_scan_stat_push` | [C] cadenas | `dji_hdvt_gnd` |
| En el R7: `FACTORY_MODE_REQ`, `FACTORY_MODE_SET_REQ: from %d to %d`, `RRC_FACTORY_MODE_SET`, estados "to amt" / "amt to idle" y `DJI_MSG_AMT_EU_TEST_REQ` con `dl_freq`, `dl_bw`, `dl_mcs`, `ul_mcs`, `area_id`, `daa_flag` y **`forse_tx`** | [C] cadenas | |
| `DJI_MSG_AMT_EU_TEST_REQ` es un modo de ensayo de conformidad (CE) que fija frecuencia y ancho de banda | [I] | campos del mensaje |
| Incluye transmisión forzada (`forse_tx`): **no usar** las funciones de transmisión, que pueden emitir fuera de norma | [C] campo / precaución | |
| Las funciones de `dji_amt.c` del R7 sobre todo reservan y reenvían mensajes a otras tareas; el tratamiento de las pruebas RF estaría en el X1643 (`AMT_MODE_CNF`), código CEVA sin desensamblador | [C] estructura / [I] reparto | desensamblado `0x1003472c…` |
| **No hay rastro de captura o envío de IQ a Linux** en las cadenas de `dji_hdvt_gnd`, `dji_hg_wm150`, el R7 ni los DSP | [C] búsqueda | términos iq/capture/dump/snapshot/tone/rf_test |
| Canales de alta velocidad hacia Linux (`dmi_data_video`, 512 KB en paquetes de 2 KB; `dmi_data_hs`, ion, 2 KB × 256) llevan el vídeo DJI ya comprimido, del orden de decenas de Mbit/s | [C] DTB / [I] caudal | |
| Ese caudal (≈ 6 MB/s o menos) no alcanza para IQ crudo (≈ 123 MB/s) y queda justo para un vídeo analógico ya demodulado y diezmado, que habría que generar en la radio | [I] | |

### Formato de los mensajes AMT en el R7 (desensamblado)

| Hecho | Certeza | Evidencia |
|---|---|---|
| Despachador AMT en `0x10034b60`: tipo = u16 en `msg+26`, menos `0x602`, tabla de saltos de **12 casos (tipos `0x602`–`0x60D`)**; carga útil desde `msg+32` | [C] | `sub r0, r0, #0x602; cmp r0, #12; addcc pc, pc, r0, lsl #2` |
| Respuestas con `0x1003432c(id, resultado)`, ids `0x652`, `0x655`, `0x656`, `0x657`, `0x65a`, `0x65d` | [C] instrucciones / [I] significado | |
| **`0x60C` = `DJI_MSG_AMT_EU_TEST_REQ`**. Carga: 8 × u16 LE: `test`, `area_id`, `daa_flag`, `forse_tx`, `dl_mcs`, `ul_mcs`, `dl_freq` (nf), `dl_bw` | [C] | orden de argumentos del `printf` en `0x10035154–0x10035194` |
| `0x60C` solo se acepta si `ctx[1] == 0` y `0x1005d2c4(ctx+6) == 2`; si no, responde `0x652` con resultado 0 | [C] | `0x10035198–0x100351b0`, rama `0x10035394` |
| En las gafas `ctx[1] != 0` (buscan en dos frecuencias, sección 6.5), así que **las gafas rechazarían `0x60C`**: el modo ensayo EU es de la unidad de aire | [I] | |
| Si se acepta y `test == 0`: `global+14 = dl_freq`, `global+12 = f(dl_bw) − 1`, `ctx+0x7c = dl_freq`, `dl_bw` válido 3 o 4 → `ctx+0x7e`, y envía la orden de sintonía (`0x10038950`); `area_id`, `forse_tx`, MCS se guardan en globales | [C] | `0x1003527c–0x10035344` |
| **`0x609`**: carga u16 = nf; lo clasifica en banda 0–5 con la tabla de `0x1018592c`, guarda nf y banda en globales y llama a `0x100417e0(ctx, banda)` (o a `0x1003450c` si está fuera de rango). **No comprueba `ctx[1]`** | [C] | `0x10034f9c–0x100350d4` |
| `0x100417e0(ctx, banda)` **no sintoniza**: envía un mensaje de tipo 16 (28 bytes) con un único dato, `1 << banda` (máscara de bandas) | [C] | `0x100417e0–0x1004187c` |
| `0x609` es una **medida por banda** (RSSI u ocupación) de fábrica: activa la banda, espera a recibir 4 resultados de esa banda (`0x1003449c`) y responde con un informe de 137 bytes (`0x1003450c`), tras lo cual borra la banda pedida | [I] | flujo de `0x1003449c`, `0x100346f0`, `0x1003450c` |
| `0x609` y `0x60C` no sirven para dejar **las gafas** sintonizadas en una frecuencia arbitraria | [I] | `0x60C` exige `ctx[1] == 0`; `0x609` solo usa máscara de bandas |
| **Resto de tipos AMT** (resumen de `0x10034bf4–0x10034f9c`, `0x100350d8–0x10035150`, `0x100353a4–0x10035444`): | | |
| `0x602`: entra o sale del modo AMT (`u16 +0 == 1` → estado AMT vía `0x1005cc6c(3)` / `0x1005d2d4(ctx, 6)`); según `u16 +2`, llama a `0x10034260` o `0x10033fd8` con `u16 +4`, `u16 +6`; responde `0x652` | [C] instrucciones / [I] significado | |
| `0x603`, `0x604`: construyen y envían mensajes internos (`0x1003488c`, `0x10034930`) | [C] | |
| **`0x605`**: pasa los 12 bytes de la carga a `0x1005cd8c`, que los envía a la capa física como **mensaje interno de tipo 24** (36 bytes); el log imprime `u16 +2` y `u16 +4`; responde `0x655`. **No comprueba `ctx[1]`** | [C] | `0x10034dd8–0x10034e10`, `0x1005cd8c` |
| `0x606`: guarda dos u32 de la carga en `ctx+100/104/112` (`ctx+0x70` es la semilla de la lista de saltos) y llama a `0x10039e80`, `0x10039e70`, `0x10041290` | [C] / [S] identificadores de emparejamiento | |
| **`0x607`**: carga `u8 canal`, `u8 banda` (canal ≤ 13 si banda 0, ≤ 28 si banda 1); cancela temporizadores y llama a `0x1005ce40(ctx, banda, canal)`: `nf = base[banda] + canal × paso[banda]`, `ctx+0x7c = nf`, `ctx+0x7e = bw(banda+1)`. En la unidad de aire sintoniza directamente; **en las gafas** espera 2 s y envía el mensaje de tipo 24 con `{0, nf, bw, 0x7FFF, 1, 0x7FFF}`. No rechaza en las gafas | [C] | `0x10034ea8–0x10034f20`, `0x1005ce40–0x1005cfd8` |
| Formato de la carga de `0x605` = 6 × u16 `{0, nf, índice_bw, 0x7FFF, 1, 0x7FFF}` (el mismo que construye `0x607` en las gafas) | [I] | analogía con `0x607` |
| Valores iniciales de `base`/`paso` (`0x10185900`): `911, 906` / `20, 10`; no encajan con nf de 5,8 GHz. Cerca hay listas que parecen de canales: `2081…2361` (paso 40), `1009…1064`, `2545, 2652, 2601, 2641, 2561` | [C] valores / [?] significado | quizá se sobrescriben en ejecución |
| `0x608`: consulta de estado (`0x1005d314`, `0x100343e8`) | [I] | |
| `0x60A`/`0x60B`/`0x60D`: llamadas internas y cambio de modos de fábrica (`0x60D` con valores 16, 17, 8, 0 → `0x1005d608` / `0x1005d584`) | [C] instrucciones / [I] significado | |
| Qué hace el X1643 con el mensaje de tipo 24 y qué son `0x7FFF` y `1`: **desconocido; podrían ser parámetros de transmisión** | [?] | |
| **`0x605` (o `0x607`) es el mejor candidato para fijar la frecuencia de recepción de las gafas** | [S] | Probarlo exigiría enviar comandos AMT a la radio (entrar con `0x602`, luego `0x605`) y comprobar con los registros RF. No se ha enviado nada. Antes habría que asegurar que no activa transmisión |
| Tabla de bandas `0x1018592c` (entradas inicio, paso, número, fin): 2,4 GHz nf 1001–1083; 5 GHz nf 2084–2183, 2184–2283, … hasta 2738 | [C] valores | |
| En 2,4 GHz nf = MHz − 1400 (1001–1083 → 2401–2483 MHz); en 5 GHz nf = MHz − 3186 (2084–2738 → 5270–5924 MHz) | [I] 2,4 GHz / [C] 5 GHz | |
| **Trama AMT en Linux** (`dji_hdvt_gnd`, Thumb): el mensaje que llega del PC lleva en `+20` una cabecera AMT: u16 magic = **`0x4D54`** ("TM"), u16 `amt_id`, u32 `payload_len`, y luego la carga | [C] | `0xa352–0xa3f0`: `ldrh r2,[r1,#20]; cmp r2,#0x4D54`; `ldrh r0,[r5,#22]`; `ldr [r5,#24]` |
| Si `amt_id − 0x600 ≤ 79` (**`0x600`–`0x64F`**), se reenvía **tal cual** al procesador de radio: `write(fd_dmi_msg_amt_cmd, cabecera, payload_len + 8)` | [C] | `0xa3f0–0xa402` → `0x33460`, `write@plt` en `0x3359a` |
| Los demás `amt_id` los atiende Linux (`DJI_AP_AMT_STATE_REQ`, `DJI_AP_GET_BOARD_ID_REQ`, `DJI_AP_GET_VERSION_REQ`, …) | [C] cadenas / [I] reparto | rama `0xa460` con `tbh` |
| Los `amt_id` reenviados son los mismos tipos que despacha el R7 (`0x602`–`0x60D`); en el R7 el tipo aparece en `msg+26` y la carga en `msg+32` (cabecera ICC delante) | [I] | numeración coincidente |

**Balance [I]:**

- En V2 hay mecanismos de serie para **fijar frecuencia y ancho de banda** (modo de ensayo EU, modo de fábrica). Servirían para tener la radio quieta en la frecuencia del VTX durante capturas como las de 6.4.
- **No hay ninguno que saque IQ o vídeo analógico en tiempo real** a Linux. Recibir analógico en V2 con la radio interna sigue requiriendo código propio en la radio (DSP) que demodule y entregue el vídeo.
- Lo que hace el vídeo de referencia no se puede trasladar sin saber cómo lo hace esa plataforma **[?]**.

## 7. Prototipo de receptor analógico

En la rama `analog-dsp`, carpeta [`analog/`](../analog/README.md): demodulador FM + decodificador de vídeo compuesto en C entero, pensado para un DSP CEVA.

- **[C] (medido en el Mac)** Funciona con señal sintética: PSNR 29–38 dB, incluido C/N 15 dB.
- **[?]** La integración con el chip está sin resolver: entrada IQ, sintonía, salida de imagen por el R7, arranque y toolchain.

Detalle en `analog/README.md`.

## 8. Pendiente

- [ ] Desensamblar `dji_hlc_x1643_intf.c` (R7, ARM) para obtener el formato de los mensajes R7 → X1643 (frecuencia, ancho de banda, MCS).
- [x] Localizar la tabla de AGC (`cp_X164a.bin` `0x11610C74` / `0x11610E4C`, §2.3 y §6.5.1).
- [x] Interpretar estructura base de `RFNV` (tablas `int8` con centinela `0x9c = -100`, §2.3).
- [ ] Identificar el transceptor RF.
- [ ] Confirmar si el decodificador RX también está en el BRP.
- [ ] Repetir con las imágenes O3 (`d`) y FPV (sin letra).
- [ ] Medir el ancho del filtro del DFE y la frecuencia de muestreo del ADC (¿cabe un canal FM de vídeo en modo 20/40 MHz?).
- [ ] Ver qué memoria permite leer `DUMP_MEM_REQ` y desde dónde se puede invocar.
- [x] Volcar las memorias de los DSP con `analog/probe/iq_probe.sh` mientras la radio recibe y localizar el búfer IQ (`0xFAD76780`, sección 6.4).
- [x] Medir la frecuencia de muestreo del búfer IQ con un VTX analógico: 30,70 MHz si NTSC, coherente con 30,72 Msps (6.4).
- [x] Ver el búfer IQ con enlace activo (no hay IQ temporal con enlace, 6.4).
- [ ] Averiguar dónde termina el búfer y en qué frecuencia sintoniza la radio durante la búsqueda.
- [ ] Comprobar si `dmi_display_tx` permite a Linux enviar imágenes a las pantallas.
- [x] Formato de `DJI_MSG_AMT_EU_TEST_REQ` (tipo `0x60C`, 8 × u16; las gafas lo rechazarían) y de `0x609` (nf → banda), sección 6.6.
- [x] `0x100417e0` (no sintoniza: máscara de bandas) y trama AMT de Linux (magic `0x4D54`, `amt_id` `0x600`–`0x64F` reenviados al procesador de radio), sección 6.6.
- [x] Revisar los tipos AMT restantes: candidatos `0x605`/`0x607` (mensaje interno de tipo 24 con nf y ancho de banda, aplicable a las gafas), sección 6.6.
- [ ] Antes de cualquier prueba activa: averiguar si el mensaje de tipo 24 implica transmisión (campos `0x7FFF`, `1`). Nunca usar `forse_tx`.
- [ ] Identificar en qué pines del conector llega la entrada AV del ADV7280 en las Goggles V2.
