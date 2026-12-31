/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * dmi_cmd.h: Framing for /dev/dmi_msg_local_cmd (Linux AP -> Cortex-R7 CP).
 *
 * Wire format verified by disassembling bin/dji_hg_wm150 (hdvt_send_cmd_to_cp at 0x24b54)
 * and bin/dji_gls_wm150 (listen_brdcast at 0x1efe6..0x1f0b4):
 *
 *   offset +0..3:  uint32_t magic = 0xFEEDFACE (LE: CE FA ED FE)
 *   offset +4:     uint8_t  len_lo = (payload_len + 1) & 0xFF
 *   offset +5:     uint8_t  len_hi_and_set = (((payload_len + 1) >> 8) & 0x03) | ((cmd_set & 0x03) << 6)
 *   offset +6:     uint8_t  cmd_id
 *   offset +7..:   uint8_t  payload[payload_len]
 *
 * Total packet length: 7 + payload_len (max 1024 bytes in hdvt_send_cmd_to_cp).
 */
#ifndef DMI_CMD_H
#define DMI_CMD_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define DMI_CMD_DEV_PATH "/dev/dmi_msg_local_cmd"
#define DMI_CMD_HEADER_BYTES 7u
#define DMI_CMD_MAX_PACKET_BYTES 1024u

/* Verified cmd_set / cmd_id pairs from bin/dji_hg_wm150 */
#define DMI_CMD_SET_SDR 3u
#define DMI_CMD_ID_SDR_DEBUG_READ 6u      /* SDR_AP_CMD_SDR_DEBUG_READ */
#define DMI_CMD_ID_SDR_DEBUG_WRITE 7u     /* SDR_AP_CMD_SDR_DEBUG_WRITE / DATA_WRITE_REQ */
#define DMI_CMD_ID_SET_VT_CONFIG_INFO 9u  /* SDR_AP_CMD_SET_VT_CONFIG_INFO */
#define DMI_CMD_ID_SET_SDR_SILENT 25u     /* SDR_AP_CMD_SET_SDR_SILENT */

/* TLV tags for SET_VT_CONFIG_INFO (each entry is 3 bytes: u8 tag, u16 val LE) */
#define DMI_VT_TAG_FREQ 1u        /* HDVT_SDR_CFG_ID_FREQ (value = nf = MHz - 3186) */
#define DMI_VT_TAG_MODE 3u        /* sent as 0 by listen_brdcast */
#define DMI_VT_TAG_BANDWIDTH 4u   /* HDVT_SDR_CFG_ID_BANDWIDTH (id; meaning of values under test) */
#define DMI_VT_TAG_SILENT_IND 10u /* HDVT_SDR_CFG_ID_SILENT_IND (1 = TX silent / RX-only) */

/* Official frequency range accepted by cp_RTOSa.bin (band table 0x10185A1C) */
#define DMI_RF_NF_OFFSET_MHZ 3186u
#define DMI_RF_MIN_MHZ 5270u
#define DMI_RF_MAX_MHZ 5924u

/*
 * Pack a /dev/dmi_msg_local_cmd frame into `out`.
 * Returns total packet length (7 + payload_len), or 0 on invalid arguments.
 */
static inline size_t dmi_cmd_pack(uint8_t *out, size_t out_cap, uint8_t cmd_set, uint8_t cmd_id,
                                  const void *payload, size_t payload_len) {
    size_t total = DMI_CMD_HEADER_BYTES + payload_len;
    uint16_t len1;

    if (!out || cmd_set > 3u || total > DMI_CMD_MAX_PACKET_BYTES || total > out_cap)
        return 0;
    if (payload_len > 0 && !payload)
        return 0;

    len1 = (uint16_t)(payload_len + 1u);
    out[0] = 0xCEu;
    out[1] = 0xFAu;
    out[2] = 0xEDu;
    out[3] = 0xFEu;
    out[4] = (uint8_t)(len1 & 0xFFu);
    out[5] = (uint8_t)(((len1 >> 8) & 0x03u) | ((cmd_set & 0x03u) << 6));
    out[6] = cmd_id;
    if (payload_len > 0)
        memcpy(out + DMI_CMD_HEADER_BYTES, payload, payload_len);
    return total;
}

/*
 * Build the 16-byte SET_VT_CONFIG_INFO frame that puts the radio in official
 * Audience/Broadcast silent RX-only mode (SILENT_IND = 1) tuned to `lo_mhz`.
 *
 * Returns 16 on success, or 0 if `lo_mhz` is outside [5270, 5924] or buffer too small.
 */
static inline size_t dmi_build_silent_tune_pkt(uint8_t *out, size_t out_cap, uint16_t lo_mhz) {
    uint8_t tlv[9];
    uint16_t nf;

    if (lo_mhz < DMI_RF_MIN_MHZ || lo_mhz > DMI_RF_MAX_MHZ)
        return 0;

    nf = (uint16_t)(lo_mhz - DMI_RF_NF_OFFSET_MHZ);

    /* Identical 9-byte TLV sequence built by dji_gls_wm150 listen_brdcast (0x1f088..0x1f0b2) */
    tlv[0] = DMI_VT_TAG_MODE;
    tlv[1] = 0x00u;
    tlv[2] = 0x00u;

    tlv[3] = DMI_VT_TAG_SILENT_IND;
    tlv[4] = 0x01u;
    tlv[5] = 0x00u;

    tlv[6] = DMI_VT_TAG_FREQ;
    tlv[7] = (uint8_t)(nf & 0xFFu);
    tlv[8] = (uint8_t)((nf >> 8) & 0xFFu);

    return dmi_cmd_pack(out, out_cap, DMI_CMD_SET_SDR, DMI_CMD_ID_SET_VT_CONFIG_INFO, tlv,
                        sizeof(tlv));
}

/*
 * Radio scan request, DUML cmd_set=0x09 cmd_id=0x66, sent with dji_mb_ctrl to host 0x0E00.
 *
 * With bw = 1 the radio fills the IQ ring at 15.36 Msps (10 MHz channel, 3 x 61,440 B slots)
 * instead of 30.72 Msps, so its own front end does the /2 the A7 otherwise pays for, and a single
 * request keeps the ring running for about 2 s. Source: neonlightzz/goggles-v2-analog-sdr
 * (README, docs/FINDINGS.md), also measured on V2 in docs/ceva-offload.md §22 [C].
 * The R7 log string `P_L1C_HLC_SCAN_RACING_CHN_IND: num=%d, bw=%d, mode=%d, ch_info=[...]`
 * (docs/radio-rx-chain.md 2.8) matches a {num, bw, channels} layout [I].
 *
 * Payload (34 bytes): u8 num = 16, u8 bw (1 = 10 MHz, 0 = 20 MHz), 16 x u16 LE nf (MHz - 3186).
 * The list must have exactly 16 entries: a 1-entry payload reset the radio and the SoC on their
 * unit [C per their notes]. This builder only ever writes 16 copies of one frequency.
 * [C] R7 scan entry can clear the local watch flag (docs/ceva-offload.md §23).
 * [?] A preceding SILENT_IND=1 does not establish RF silence during scan.
 */
#define DUML_CMD_ID_SET_VT_CONFIG 0x0Du /* cmd_set 0x09: forwarded as SET_VT_CONFIG_INFO */
#define DUML_CMD_ID_SCAN 0x66u           /* cmd_set 0x09: racing-channel scan */
#define DMI_SCAN_ENTRIES 16u
#define DMI_SCAN_PAYLOAD_BYTES (2u + 2u * DMI_SCAN_ENTRIES)
#define DMI_SCAN_BW_10MHZ 1u
#define DMI_SCAN_BW_20MHZ 0u

/* Returns DMI_SCAN_PAYLOAD_BYTES, or 0 if lo_mhz is out of range, bw invalid or `out` too small. */
static inline size_t dmi_build_scan_payload(uint8_t *out, size_t out_cap, uint16_t lo_mhz, uint8_t bw) {
    uint16_t nf;
    unsigned i;

    if (!out || out_cap < DMI_SCAN_PAYLOAD_BYTES || bw > 1u)
        return 0;
    if (lo_mhz < DMI_RF_MIN_MHZ || lo_mhz > DMI_RF_MAX_MHZ)
        return 0;
    nf = (uint16_t)(lo_mhz - DMI_RF_NF_OFFSET_MHZ);
    out[0] = (uint8_t)DMI_SCAN_ENTRIES;
    out[1] = bw;
    for (i = 0; i < DMI_SCAN_ENTRIES; i++) {
        out[2u + 2u * i] = (uint8_t)(nf & 0xFFu);
        out[3u + 2u * i] = (uint8_t)(nf >> 8);
    }
    return DMI_SCAN_PAYLOAD_BYTES;
}

/*
 * Build a 17-byte DATA_WRITE_REQ (SDR_AP_CMD_SDR_DEBUG_WRITE, cmd_set=3, cmd_id=7) frame.
 * Payload (10 bytes, verified in bin/dji_hg_wm150 at 0x26c74..0x26d02):
 *   u32 addr LE, u32 value LE, u8 core (0=R7, >0=DSP), u8 data_type (0=u32, 1=u16, 2=u8).
 */
static inline size_t dmi_build_debug_write_pkt(uint8_t *out, size_t out_cap, uint32_t addr,
                                               uint32_t value, uint8_t core, uint8_t data_type) {
    uint8_t p[10];
    if (data_type > 2u)
        return 0;
    p[0] = (uint8_t)(addr & 0xFFu);
    p[1] = (uint8_t)((addr >> 8) & 0xFFu);
    p[2] = (uint8_t)((addr >> 16) & 0xFFu);
    p[3] = (uint8_t)((addr >> 24) & 0xFFu);
    p[4] = (uint8_t)(value & 0xFFu);
    p[5] = (uint8_t)((value >> 8) & 0xFFu);
    p[6] = (uint8_t)((value >> 16) & 0xFFu);
    p[7] = (uint8_t)((value >> 24) & 0xFFu);
    p[8] = core;
    p[9] = data_type;
    return dmi_cmd_pack(out, out_cap, DMI_CMD_SET_SDR, DMI_CMD_ID_SDR_DEBUG_WRITE, p, sizeof(p));
}

/*
 * Build a 13-byte SDR_AP_CMD_SDR_DEBUG_READ (cmd_set=3, cmd_id=6) frame.
 * Payload (6 bytes, verified in bin/dji_hg_wm150 at 0x26b20..0x26ba0):
 *   u32 addr LE, u8 core (0=R7, >0=DSP), u8 data_type (0=u32, 1=u16, 2=u8).
 */
static inline size_t dmi_build_debug_read_pkt(uint8_t *out, size_t out_cap, uint32_t addr,
                                              uint8_t core, uint8_t data_type) {
    uint8_t p[6];
    if (data_type > 2u)
        return 0;
    p[0] = (uint8_t)(addr & 0xFFu);
    p[1] = (uint8_t)((addr >> 8) & 0xFFu);
    p[2] = (uint8_t)((addr >> 16) & 0xFFu);
    p[3] = (uint8_t)((addr >> 24) & 0xFFu);
    p[4] = core;
    p[5] = data_type;
    return dmi_cmd_pack(out, out_cap, DMI_CMD_SET_SDR, DMI_CMD_ID_SDR_DEBUG_READ, p, sizeof(p));
}

#endif /* DMI_CMD_H */
