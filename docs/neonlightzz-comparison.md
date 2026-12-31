# Comparison with `neonlightzz/goggles-v2-analog-sdr`, and our scan-ring measurements

Date: 2026-12-14. [goggles-v2-analog-sdr](https://github.com/neonlightzz/goggles-v2-analog-sdr)
(MIT) has the same goal on the same hardware: analog 5.8 GHz video on stock Goggles V2 through
the internal radio. It is worth reading if you are interested in this project.

Tags: **[C]** confirmed, **[I]** inferred, **[S]** assumed, **[?]** unknown. Figures marked
**"reported"** come from their repository and have not been reproduced by us.

**They are ahead on the end result**: they report live colour PAL/NTSC, where our live picture is
5.12 Msps black and white.

## At a glance

| | This project | neonlightzz |
|---|---|---|
| IQ source | Radio SRAM ring `0xFAD76780` | Same ring |
| Where it runs | Kernel module demodulates, viewer decodes | Userspace, read-only `/dev/mem` |
| Radio command | Silent tune (`SILENT_IND=1`), 30.72 Msps | Scan `0x09/0x66` (15.36 Msps) or watch `0x09/0x41` (30.72 Msps) |
| Decimation | On the CPU | In the radio, when scanning |
| Ring reads | Cached: `ioremap_cache` plus per-slot invalidate, 388 MB/s **[C]** | DMA copy to a cacheable ION buffer, 28 → ~4.7 µs per line (reported) |
| Display | NV12 hardware plane | NV12 hardware plane |
| Live picture | Black and white **[C]** | Colour (reported) |
| Licence | GPL-2.0-only | MIT |

Both projects see the radio stop writing the ring for ~3 ms every ~20 ms.

## What we take from it

- **Let the radio decimate.** Their scan command halves the ring's data rate. We tried it; results
  below.
- **Cacheable reads matter more than DMA [I].** Their DMA win comes from a cacheable destination.
  Our module already reads the ring through the cache, so it has most of that win. Our earlier
  AXI-DMA test saved ~8 % on top of cached reads **[C]**.
- **A radio-free regression bench** that feeds synthetic IQ to the real demodulator.
- **Dead ends they measured (reported):** demodulating straight from uncached memory (20× slower),
  prefetching the next line, DMA for the display blit, and a second display thread.

Nothing was copied from their code.

## Scan ring on our goggles (2026-12-14)

Goggles V2, VTX on R1, viewer in standby. An experimental module build, not in this repository,
read the scan ring at 7.68 Msps FM output.

Their notes warn that a scan request with a 1-entry frequency list reset the radio and the SoC.
**Always send all 16 entries.**

- **[C]** After a silent tune plus the scan request, the RF registers read `rate 15360 kHz, bw 3`
  and the ring becomes three 61,440-byte slots, one per ms. No reboot.
- **[C, seen on screen]** DJI's Audience eye icon (`SILENT_IND=1`) stays on. **[?]** RF output was
  not measured, so this does not prove the transmitter is off.
- **[C]** Cost and continuity, from the module's 30 s statistics:

| | Watch (30.72 Msps) | Scan (15.36 Msps) |
|---|---|---|
| SRAM line fills per 1 ms slot (mean) | 201 µs | 103 µs |
| Demodulation per slot (mean) | 555 µs | 482–504 µs |
| Gap slots per 30 s | 4,385 (14.6 %) | 6,691–7,288 (22–24 %) |
| Missed slots per 30 s | 8 | 1,019–1,514 |

- **[C]** The scan ring degrades ~2–3 s after a request and must be refreshed. Each refresh
  through DJI's `dji_mb_ctrl` took 0.7–1.2 s, because the tool builds a whole message client per
  call **[C, binary]**. Refreshing every 1 s or back to back made little difference, and 1.9 s
  captures held only ~0.8–1.1 s of stream.

**Conclusion:** the scan ring halves the memory cost but loses about half the signal when
refreshed this way. It is not usable for live video yet. The next step would be a persistent
process that sends the request without starting `dji_mb_ctrl` each time **[I]**. Whether that
makes the ring regular is **[?]**.
