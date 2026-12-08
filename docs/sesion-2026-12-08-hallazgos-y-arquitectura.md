# Sesión 2026-12-08: Revisión crítica, nuevos hallazgos en binarios y arquitectura objetivo

Documento que recoge el análisis crítico del estado previo del proyecto, las **correcciones factuales verificadas en los binarios** (`cp_RTOSa.bin`, `cp_X164a/X450a/X451a.bin`, `cp_LIST.bin`, `dji_gls_wm150`, `dji_hg_wm150`, `libduml_hal.so`) y el **replanteamiento de arquitectura** para lograr el objetivo real:

> **Objetivo definido:** modo nativo en las DJI Goggles V2 para volar un dron FPV analógico **usando exclusivamente la radio interna de 5,8 GHz (cero hardware externo, descartada la vía AV-IN)**, con **mínima latencia de vídeo** e integrado limpiamente como opción de menú o modo dedicado de gafas.

Etiquetas de certeza: **[C]** confirmado en binario o hardware, **[I]** inferido con base directa, **[S]** supuesto/diseño propuesto, **[?]** pendiente de verificar en hardware.

---

## 1. Correcciones críticas al estado anterior

### 1.1 Bug crítico en `ANALOG_MAILBOX_BASE = 0x11F00000` [C]

En `analog/hal/target_config.h` se había elegido `0x11F00000` (ocupando `0xCD000` = 820 KB, rango `0x11F00000..0x11FCD000`) asumiendo **[S]** que las tres regiones DDR volcadas por `bin/sdrs_log` (`0x0B6DA000`, `0x11A00000`, `0x11F00000`) contenían únicamente registros de depuración prescindibles.

Al decodificar el formato interno de `cp_X164a.bin`, `cp_X450a.bin` y `cp_X451a.bin` (**§2.1**), queda confirmado **[C]** que `0x11A00000` y `0x11F00000` contienen las **secciones `.data` en DDR en vivo** de los dos CEVA XC4500:

- `cp_X450a.bin` carga datos inicializados en `0x11A84E40..0x11AC4000` y `0x11DFF000..0x11DFF0A0`.
- `cp_X451a.bin` carga datos inicializados en **`0x11F84E40..0x11FC4340`** y `0x12200000..0x122000A0`.

**Impacto:** escribir un buzón de `0xCD000` bytes en `0x11F00000` **sobrescribe las variables globales de `XC4500 #1`** (`0x11F84E40..0x11FC4340`). Cualquier intercambio por DDR debe usar `0x0B6DA000` (5 MB) o una subregión verificada libre fuera de las secciones de los DSP.

### 1.2 El tamaño real del anillo IQ y el mapa MMU del SoC [C]

- **Tabla MMU/MPU del Cortex-R7 localizada [C]:** en `cp_RTOSa.bin` (`VMA 0x1017F6B8..0x1017FA90`), entradas de 20 bytes `(tipo, vaddr, paddr, size, attr)`.
- La región donde vive el búfer IQ (`0xFAD76780`) pertenece a un bloque contiguo de **4 MB de SRAM compartida de banda base**: **`0xFAB00000..0xFAF00000`** **[C]**.
- Antes de `0xFAD76780` (`0xFAD40000..0xFAD7677F`) hay tablas/datos estáticos con RMS ~19 000 que no cambian entre volcados (**[C]**, comprobado en `p2_s4/t100..t103`; `iq_find` los ignoraba por su techo `RMS <= 12000`).
- **Advertencia sobre `ANALOG_IQ_BYTES = 301184`:** `0xFADC0000` no es necesariamente el final del anillo IQ, sino el límite artificial del comando `dd count=512` de `sdrs_log` (`0xFAD40000 + 512 KB`). A 30,72 Msps, `75 296` muestras (2,45104 ms) no encaja con ninguna frontera LTE; en cambio, **`76 800` muestras (`307 200` bytes, hasta `0xFADC1780`) son exactamente `2,500 ms` (5 slots LTE)** **[I]**. Si el anillo real mide 2,5 ms y el lector envuelve en `0xFADC0000`, se pierden 1 504 muestras (~0,77 líneas NTSC) cada 2,5 ms. Como `0xFAB00000..0xFAF00000` está mapeado y fuera de DDR, leer 32 KB más allá de `0xFADC0000` es seguro frente a TZASC (**§1.3**).

### 1.3 Causa real del reinicio al leer `0x10420000` (TZASC) [C]

`bin/start_dji_system_wm150.sh` configura `/sys/devices/platform/f0480000.tzasc/tzasc_bug_on`. `f0480000.tzasc` es el **ARM TrustZone Address Space Controller** sobre la DDR (`0x00000000..0x3FFFFFFF`) **[C]**:

- El código DDR del R7 (`0x10020000..0x113B8000`) y las imágenes DDR de carga de los DSP (`0x12800000..0x15600000`) están marcados como Secure/protegidos frente a Linux → leer `0x10420000` desde `/dev/fmem` dispara violación TZASC y reinicia el SoC.
- Las ventanas DDR `0x0B6DA000` (5 MB), `0x11A00000` (4100 KB, hasta `0x11E01000`) y `0x11F00000` (4096 KB), así como los periféricos/SRAM/TCM en `0xF8000000..0xFFFFFFFF` (fuera del controlador DDR), **son accesibles desde Linux sin disparar TZASC** **[C]**.

### 1.4 Causa de los reinicios/congelaciones a los ~6 s al probar `analog_view` [C/I]

1. **Hardware Watchdog (`/dev/watchdog`):** `lib/libduml_hal.so` y `lib/libduml_frwk.so` exportan `Watchdog_Init`, `Watchdog_Feed` y `Watchdog_Delete` **[C]**, y registran un manejador para `SIGINT` (`"receive sigint!process quit,let kernel feed watchdog!!!"` → `ioctl WDIOC_KERN_FEED_WDG`). Además, `dji_hdvt_gnd` ejecuta `hdvt_sdrs_heartbeat_watchdog_entry` **[C]**. Parar `dji_gls_wm150` o matarlo con `SIGTERM`/`SIGKILL` y relanzar `dji_gls_wm150_original` a mano desde `adb shell` rompe la cadena de alimentación del watchdog y los canales IPC `RCCommon`.
2. **Escritura sobre el buffer en pantalla sin double-buffering:** `analog/view/analog_view.c` reserva dos buffers ION de 4,66 MB (`fb[0]`, `fb[1]`), hace un único `push_frame` de `fb[0]` y sobreescribe `va[0]` continuamente con `duss_hal_mem_sync` cada 8 ms mientras el DMA de pantalla lo escanea.

---

## 2. Nuevos hallazgos en binarios (resuelven incógnitas `[?]`)

### 2.1 Formato propietario de las imágenes CEVA (`cp_X164*`, `cp_X450*`, `cp_X451*`) [C]

Cada fichero descifrado `cp_X*.bin` NO es un volcado plano, sino una secuencia de bloques con cabecera de **32 bytes** (`8 × uint32_t` little-endian):

```text
offset +0x00: uint32_t mem_type   // 1 = Programa (PTCM / DDR code), 2 = Datos (DTCM / DDR data)
offset +0x04: uint32_t byte_size  // habitualmente bloques de 0x1000 bytes (o resto final)
offset +0x08: uint32_t dsp_addr   // dirección destino en el mapa de memoria del propio DSP
offset +0x0C..0x1F: 5 × uint32_t  // 0x00000000
seguido de byte_size bytes de datos; termina con una cabecera de 32 bytes a cero.
```

Mapa completo extraído de las imágenes del modo DIY (`wm150_gls`):

| Imagen | Tipo | Rango `dsp_addr` | Tamaño | Correspondencia física AP / R7 |
|---|---|---|---|---|
| `cp_X164a.bin` | `1` (Code) | `0x00000000..0x0002FF80` | 191,9 KB | PTCM interna X1643 |
| `cp_X164a.bin` | `1` (Code) | `0x11400000..0x11426D00` | 155,3 KB | DDR (`0x11400000`, mapeo 1:1) |
| `cp_X164a.bin` | `1` (Code) | `0x12800000..0x128002C0` | 704 B | DDR (`0x12800000`, mapeo 1:1) |
| `cp_X164a.bin` | `2` (Data) | `0x00001A00..0x0000E2C0` | 50,2 KB | **`0xF8001A00..0xF800E2C0`** (verificado byte a byte contra volcado `F8000000`) |
| `cp_X164a.bin` | `2` (Data) | `0x11604E40..0x11651000` | 297,0 KB | DDR X1643 |
| `cp_X164a.bin` | `2` (Data) | `0x118FF000..0x118FF0A0` | 160 B | DDR (volcada por `sdrs_log`!) |
| `cp_X164a.bin` | `2` (Data) | **`0xFAC62000..0xFAC63FC0`** | 8,0 KB | **SRAM banda base `0xFAC62000` (mapeo 1:1 exacto con AP/R7)** |
| `cp_X450a.bin` | `1` (Code) | `0x00000000..0x000231C0` | 140,4 KB | PTCM interna XC4500 #0 (`0xF8A00000` en MMU R7) |
| `cp_X450a.bin` | `1` (Code) | `0x11900000..0x119087E0`, `0x12A00000` | 34,9 KB | DDR XC4500 #0 |
| `cp_X450a.bin` | `2` (Data) | `0x00000000..0x0007F020` | 105,6 KB | **`0xF8800000..0xF887F020`** (DTCM XC4500 #0, 512 KB) |
| `cp_X450a.bin` | `2` (Data) | `0x11A84E40..0x11AC4000`, `0x11DFF000` | 248,6 KB | DDR XC4500 #0 (dentro de `0x11A00000:4100K`) |
| `cp_X451a.bin` | `1` (Code) | `0x00000000..0x00016D80` | 91,4 KB | PTCM interna XC4500 #1 (`0xF9200000` en MMU R7) |
| `cp_X451a.bin` | `1` (Code) | `0x11E00000..0x11E048C0`, `0x12C00000` | 19,1 KB | DDR XC4500 #1 (`0x11E00000..0x11E01000` entra en `11A00000:4100K`) |
| `cp_X451a.bin` | `2` (Data) | `0x00000000..0x0007F020` | 113,9 KB | **`0xF9000000..0xF907F020`** (DTCM XC4500 #1, 512 KB) |
| `cp_X451a.bin` | `2` (Data) | `0x11F84E40..0x11FC4340`, `0x12200000` | 249,0 KB | DDR XC4500 #1 (dentro de `0x11F00000:4096K`) |

**Conclusión clave [C]:** cualquier código en los DSP CEVA accede directamente a `0xFAD76780` y a la DDR compartida usando exactamente la misma dirección física de 32 bits que Linux y el R7.

### 2.2 Sintonía fija y segura (RX-only, TX silenciado) sin usar AMT: modo Broadcast / Audience [C]

Hasta ahora se pensaba que para fijar la frecuencia de recepción en las gafas sin una Vista enlazada había que arriesgarse con comandos AMT (`0x605`/`0x607`), cuyos campos `0x7FFF, 1` podrían activar transmisión.

El desensamblado conjunto de `bin/dji_gls_wm150` (`listen_brdcast` en `0x1EFF0..0x1F134`, `set_silent` en `0x20998`), `bin/dji_hg_wm150` (`hdvt_send_cmd_to_cp` en `0x24B54`) y `cp_RTOSa.bin` (parser TLV en `0x10051180..0x100519BC` y `0x1004CDA8`) demuestra un **camino oficial de serie para sintonizar cualquier frecuencia en recepción pura**:

1. **Protocolo `/dev/dmi_msg_local_cmd` [C]:**
   - Cabecera de 7 bytes: `magic = 0xFEEDFACE` (LE: `CE FA ED FE`), `u16 len_and_set = (payload_len + 1) | (cmd_set << 14)`, `u8 cmd_id`, seguido de `payload`.
2. **Modo silencio RF (`HDVT_SDR_CFG_ID_SILENT_IND`, tag TLV `10` = `0x0A`) + frecuencia (`HDVT_SDR_CFG_ID_FREQ`, tag TLV `1`) [C]:**
   - Es exactamente lo que ejecuta `dji_gls_wm150` al escuchar un canal en modo **Audience / Broadcast** (`listen brdcast at %d`): envía un TLV de 9 bytes `[tag=3: val=0, tag=10: val=1, tag=1: val=nf]` mediante `SET_VT_CONFIG_INFO`.
   - En `cp_RTOSa.bin` (`0x100517E4..0x10051938`), cuando `ctx[1] != 0` (modo gafas) y llega `tag 10 == 1` (`SILENT_IND = 1`) junto con `tag 1 = nf`:
     - Valida `nf` contra la tabla de bandas `0x10185A1C` (`0x10065100`): acepta de serie **5270–5924 MHz** (`nf = 2084..2738`, cubriendo **todos los canales FPV analógicos A, B, E, F, Raceband R1–R8 y Lowband** desde 5362 hasta 5917 MHz, ya que R1=5658 → `nf=2472` y R8=5917 → `nf=2731` caen dentro de las bandas 3, 4 y 5) **[C]**.
     - Guarda `ctx->nf = nf` (`[r4, #0x7c]`) y llama a `0x1004CDA8`, que activa el flag de silencio TX (`+0x30383A = 1`), detiene la máquina de búsqueda (`0x10041290`), ordena silencio RF a L1 (`0x10043600`) y envía la nueva frecuencia (`0x1004CD4C`) **[C]**.

Esto elimina la necesidad de usar `AMT 0x605` y resuelve la sintonización de cualquier canal FPV analógico (R1–R8, F1–F8, A1–A8, B1–B8, E1–E8) sin transmitir jamás.

### 2.3 Primitiva oficial de escritura arbitraria en RAM del R7 y DSPs (`DATA_WRITE_REQ`) [C]

Desensamblando la cadena completa desde `bin/dji_hg_wm150` (`hdvt_sdr_debug_write` en `0x26C74`, `hdvt_send_cmd_to_cp` en `0x24B54`) hasta `cp_RTOSa.bin` (lector `0xFEEDFACE` en `0x1002AA1C` → tarea `0x6F` en `0x10055AE4` → despachador `0x2005` en `0x10051E64` → caso `cmd_id = 7` `DATA_WRITE_REQ` en `0x1005204C`):

- **Formato en `/dev/dmi_msg_local_cmd` (`0xFEEDFACE`):**
  - `cmd_set = 3`, `cmd_id = 7` (`SDR_AP_CMD_SDR_DEBUG_WRITE` / `DATA_WRITE_REQ`), payload de 10 bytes (`+0x01..0x0A` tras `cmd_id`):
    `u32 addr` (`+1`), `u32 value` (`+5`), `u8 core` (`+9`), `u8 data_type` (`+10`).
  - También existe `cmd_set = 3, cmd_id = 6` (`SDR_AP_CMD_SDR_DEBUG_READ` en `0x26B20` / `0x10052044`).
- **Ejecución en el Cortex‑R7 (`core == 0`) [C]:**
  - Si `addr` no es uno de los pseudo‑registros `0xFFFF00xx`, `0x10052970` invoca directamente **`0x10039300(addr, data_type, value)`**:
    - `data_type == 0`: `str r2, [r0]` → **`*(uint32_t *)addr = value`** (32 bits, sin ningún filtro de rango).
    - `data_type == 1`: `strh r2, [r0]` → **`*(uint16_t *)addr = value`** (16 bits).
    - `data_type == 2`: `strb r2, [r0]` → **`*(uint8_t *)addr = value`** (8 bits).
  - Como la realiza el propio Cortex‑R7 desde el lado Secure del módem, **no la bloquea el TZASC** (`f0480000.tzasc` solo filtra al AP Linux).
- **Reenvío a los DSP CEVA (`core != 0`) [C]:** `0x100529A4` llama a `0x10042194(ctx, msg)`, reenviando la orden de escritura al núcleo DSP indicado.

**Implicación estratégica mayúscula [C/I]:** ya **no estamos bloqueados ni por la firma criptográfica `PRAK` de `cp.img` ni por la ausencia del compilador propietario de CEVA**:
1. Todo vive en RAM volátil tras un arranque normal (cero riesgo de brickear las gafas: apagar y encender restaura el firmware original intacto).
2. Podemos compilar código **ARMv7‑R nativo con `arm-none-eabi-gcc`** (ya instalado en el Mac) e inyectarlo en caliente en la RAM del **Cortex‑R7** (que tiene mapeados tanto el búfer IQ `0xFAD76780` como el controlador hardware de pantalla `LCDC`), o inyectar un micro‑stub en `XC4500` por `core != 0`.

---

## 3. Challenge a la arquitectura: diseño óptimo de baja latencia

Para volar un dron FPV analógico, **la latencia extremo a extremo (cámara → fotones en pantalla) y la estabilidad ante cortes de RF son críticas** (<15–25 ms deseables; nunca congelar imagen ni exigir entrelazado perfecto).

### 3.1 Qué descartamos o cambiamos respecto al enfoque previo

| Aspecto del enfoque previo | Problema real | Nuevo enfoque propuesto |
|---|---|---|
| Meter todo `analog_rx` + `cvbs_decoder` + `frame_mailbox` (820 KB) + `analog_rx_t` (440 KB) en un DSP CEVA | Requiere toolchain propietario CEVA inexistente; usa `0x11F00000` pisando `.data` de XC4500 #1; espera cuadros completos entrelazados (+33 ms de latencia añadida solo en buffering). | **Arquitectura Thin-DSP (o R7) + Streaming por líneas/bandas**, reduciendo los 123 MB/s en origen y evitando esperar a cuadros completos. |
| Pasar los 30,72 Msps crudos directo a `fast_atan2` sin mezclador complejo ni filtro de canal IQ previo | 1) Si sintonizas exacto (`offset = 0`), la **muesca DC del Rx DFE** rompe el centro del FM.<br>2) Si desplazas −5 MHz, una banda lateral se sale del corte ±9,6 MHz del DFE provocando *FM clicks*.<br>3) Entran 20 MHz de ruido e interferentes al discriminador no lineal (−3 dB de umbral FM). | **Sintonizar el LO a `f_VTX − 2 MHz`** (la señal FM queda en +2 MHz, esquivando la muesca DC y cabiendo entera en ±9,6 MHz) + **rotación compleja a 0 Hz + filtro paso bajo IQ con diezmado ÷2 antes del discriminador** (15,36 Msps → mitad de CPU en `atan2` y +3 dB mejor umbral FM). |
| `iq_ring.h` comparando 301 KB contra una copia *shadow* | Gasta el doble de ancho de banda de memoria, 301 KB extra de RAM y asume tamaño fijo `301 184` bytes (`0xFADC0000`). | Verificar primero el final exacto del anillo pasando `0xFADC0000` y localizar el registro DMA/write-pointer en `0xF8000000`/`0xFAB00000` (o usar contador de bloque del propio productor). |
| `cvbs_decoder` esperando 2 campos entrelazados perfectos (`good_fields == 3`) y cambiando polaridad cada 150 ms si `frames == 0` | Las cámaras CMOS micro-FPV (p. ej. BetaFPV C03) suelen emitir **240p/288p no entrelazado** (todos los campos con la misma fase `field == 1`): `good_fields` jamás llega a 3 → **0 cuadros siempre** y `auto_polarity` invirtiendo cada 150 ms en bucle. Además acumular 2 campos añade **33,3 ms (NTSC) / 40 ms (PAL)** de latencia innecesaria. | **Renderizado por campo / rolling scanlines (<4–8 ms de latencia):** pintar cada línea activa conforme llega (line-doubling de campo o escritura directa al buffer de campo a 60 Hz NTSC / 50 Hz PAL), aceptar 240p/288p progresivo y mantener barrido *free-run* (nieve visible en vez de pantalla congelada) durante microcortes de RF. Detectar polaridad por enganche HSYNC (<3 ms), no por cuadros completos. |
| Lanzar `dji_gls_wm150_original` a mano y sobreescribir `va[0]` sin double-buffer | Reinicios/congelaciones por `/dev/watchdog` y `RCCommon`; *tearing* y coste de `mem_sync` sobre 4,66 MB. | **Integración nativa en `dji_gls_wm150` vía `wtfos-modloader`**: opción en menú (o cambio de canal de vídeo `GlassVideoChnlUIManager` parando el liveview digital + activando sintonía silenciosa Broadcast), usando buffers NV12 `768×480`/`768×576` (~550–660 KB) sincronizados con `duss_hal_display_wait_sync_signal` / double-buffer a 60 fps. |

### 3.2 Ejecución en caliente sin romper `PRAK` ni depender de toolchain CEVA

Confirmada en binario la primitiva `DATA_WRITE_REQ` (`0x10039300`, §2.3), disponemos de dos arquitecturas en RAM volátil (sin modificar `cp.img` en flash):

1. **Opción R7 + Linux NEON (la más limpia y 100 % con toolchains abiertos GCC/NDK):**
   - Inyectar mediante `DATA_WRITE_REQ` (`core = 0, type = 0`) una rutina ARMv7‑R compilada con `arm-none-eabi-gcc` en el **Cortex‑R7** (que en modo analógico `SILENT_IND=1` no tiene tráfico MAC/AES/H.264 que procesar).
   - La rutina del R7 lee el anillo IQ en `0xFAD76780` (SRAM banda base mapeada en su MMU), realiza la traslación de −2 MHz + diezmado ÷4 + discriminador FM rápido en enteros ARMv7‑R (o escribe directamente líneas YUV al buffer del plano `LCDC`, o deja el flujo de vídeo demodulado de **7,68 MB/s** en `0x0B6DA000` para que Linux con **ARM NEON** decodifique CVBS + pinte OSD y empuje a 60 fps).
   - Si el propio R7 llega por CPU a decodificar las líneas CVBS y escribirlas directo en el framebuffer del `LCDC`, **la latencia cae al mínimo físico posible (<2–4 ms, sub‑frame)** porque desaparece incluso el paso por Linux.
2. **Opción Thin‑DSP CEVA (`core != 0` o `/dev/fmem`) + Linux NEON:**
   - Si el R7 fuera justo de ciclos a 30,72 Msps, un micro‑stub de ~30 instrucciones en `XC4500` hace únicamente el diezmado/discriminador (123 MB/s → **7,68 MB/s** en `0x0B6DA000`) y el Cortex‑A7 de Linux con **ARM NEON** ejecuta todo `cvbs_decoder` + OSD + menú.

2. **Vía 2 (Si ya dispones de método propio de carga DSP):**
   - Ahora conocemos el formato exacto de empaquetado en bloques de 32 bytes (`mem_type=1/2`, §2.1) y las direcciones reales para no corromper `.data` (`0x0B6DA000` para el buzón). Aun en ese caso, hay que aplicar las tres correcciones del pipeline (§3.1): offset de LO de ~2 MHz + DDC/filtro IQ previo al discriminador, salida por campo a 60/50 fps compatible con 240p/288p sin esperar entrelazado estricto, y visor integrado en `wtfos`.

---

## 4. Integración UX en las gafas: Menú vs. Modo dedicado

Comparativa entre las dos opciones planteadas para activar el modo analógico en las Goggles V2:

| Opción | Cómo funciona internamente | Ventajas | Inconvenientes |
|---|---|---|---|
| **1. Entrada en el menú actual (dentro de `wm150_gls` vía `wtfos`)** — **Recomendada** | Igual que `msp-osd` / `GlassAvInChnlUI`: añade entrada "Analog 5.8G" (o reutiliza el slot de canal de vídeo en `GlassVideoChnlUIManager`). Al entrar: para el pipeline H.264 digital (`gs_lv_src_cp_stop_liveview`), pone la radio en `SILENT_IND=1` + `nf = canal_FPV − 2 MHz`, activa el demodulador y muestra OSD propio de banda/canal/RSSI (R1–R8, F1–F8, etc.) controlado con el joystick 5D. Al salir: restaura búsqueda digital normal. | **Cambio instantáneo (<1 s) sin reiniciar las gafas**; convive con `wtfos`, `msp-osd` y tus drones digitales Vista/Air Unit en la misma sesión. | Comparte proceso con `dji_gls_wm150` (hay que respetar sus hilos y usar double-buffer limpio). |
| **2. Modo de gafas independiente (como cambiar entre DJI FPV `wm170` y DIY `wm150`)** | `switch_glass_mode` cambia `unrd -s product_type ...` y reinicia las gafas (~25–30 s de reboot), ejecutando un script `start_dji_system_analog.sh` dedicado. | Entorno Linux limpio dedicado solo a analógico. | Obliga a reiniciar las gafas cada vez que alternas entre un dron analógico y uno digital; además `LK` (bootloader) solo carga imágenes de radio para los `product_type` registrados en `cp_LIST.bin`, por lo que debajo seguiría arrancando la base `wm150_gls`. |

**Recomendación:** implementar la **Opción 1 (modo conmutable en caliente desde el menú de `wm150_gls` vía `wtfos`)**. No requiere reiniciar, aprovecha que el modo `wm150_gls` ya tiene cargado `cp_RTOSa` con soporte para `listen_brdcast`/`SILENT_IND=1` en toda la banda 5270–5924 MHz, y permite cambiar de canal analógico con el botón 5D igual que en un receptor integrado.

---

## 5. Próximos pasos concretos de validación (en orden)

1. **Prueba pasiva/segura de sintonía silenciosa (`SILENT_IND=1` + `nf`):** enviar desde Linux el comando `listen_brdcast` (o elegir un canal en Audience) con un VTX encendido en p. ej. R1/F1/R8 y verificar en `0xF8000000` (`rfcfg.py`) que la radio **deja de saltar 5745/5839/5766**, se queda fija en `nf` a 20 MHz (30,72 Msps) y el búfer IQ `0xFAD76780` entrega la señal FM continua sin emisión RF.
2. **Medir el final exacto del anillo IQ en `0xFAB00000..0xFAF00000`:** volcar `0xFADC0000..0xFADC8000` (32 KB) para confirmar si el anillo mide exactamente `307 200` bytes (`76 800` muestras = 2,5 ms) y buscar su puntero de escritura.
3. **Prueba de escritura en caliente en RAM de radio (sin tocar flash):** comprobar si `SDR_AP_CMD_SDR_DEBUG_WRITE` o `/dev/fmem` permiten escribir 4 bytes en una zona libre de `0x0B6DA000` y de la TCM/DDR de `XC4500 #1`.
4. **Actualizar `analog_rx` y `analog_view`:**
   - Mover `ANALOG_MAILBOX_BASE` a `0x0B6DA000`.
   - Añadir rotación compleja + filtro paso bajo IQ ÷2 previo al discriminador FM.
   - Rediseñar `cvbs_decoder` para salida por campo/línea de baja latencia (<5 ms) con soporte 240p/288p no entrelazado y *free-run* en cortes.
   - Pasar `analog_view` a paquete `wtfos` con double-buffer NV12 sincronizado a VSYNC.
