/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * Host unit tests for dmi_cmd.h and fpv_channels.h.
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "dmi_cmd.h"
#include "fpv_channels.h"

static int g_fails = 0;

#define CHECK(cond, msg)                                                                           \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL (%s:%d): %s\n", __FILE__, __LINE__, msg);                        \
            g_fails++;                                                                             \
        }                                                                                          \
    } while (0)

static void test_silent_tune_packet(void) {
    uint8_t pkt[32];
    size_t len;

    /* R1 = 5658 MHz, LO = 5656 MHz -> nf = 5656 - 3186 = 2470 = 0x09A6 */
    const uint8_t expected_r1_lo[16] = {
        0xCE, 0xFA, 0xED, 0xFE, /* magic 0xFEEDFACE LE */
        0x0A, 0xC0,             /* len1 = 10 (0x00A), cmd_set = 3 (<<14 = 0xC000) */
        0x09,                   /* cmd_id = 9 (SET_VT_CONFIG_INFO) */
        0x03, 0x00, 0x00,       /* tag 3 = 0 */
        0x0A, 0x01, 0x00,       /* tag 10 (SILENT_IND) = 1 */
        0x01, 0xA6, 0x09        /* tag 1 (FREQ) = 0x09A6 (2470) */
    };

    len = dmi_build_silent_tune_pkt(pkt, sizeof(pkt), 5656);
    CHECK(len == 16, "R1-2MHz packet length must be 16");
    CHECK(memcmp(pkt, expected_r1_lo, 16) == 0, "R1-2MHz packet bytes must match disassembly");

    /* Boundary checks */
    CHECK(dmi_build_silent_tune_pkt(pkt, sizeof(pkt), 5270) == 16, "min LO 5270 MHz accepted");
    CHECK(dmi_build_silent_tune_pkt(pkt, sizeof(pkt), 5924) == 16, "max LO 5924 MHz accepted");
    CHECK(dmi_build_silent_tune_pkt(pkt, sizeof(pkt), 5269) == 0, "5269 MHz rejected");
    CHECK(dmi_build_silent_tune_pkt(pkt, sizeof(pkt), 5925) == 0, "5925 MHz rejected");
    CHECK(dmi_build_silent_tune_pkt(pkt, 15, 5740) == 0, "short output buffer rejected");
}

static void test_fpv_channels(void) {
    CHECK(fpv_channel_to_mhz("R1") == 5658, "R1 == 5658");
    CHECK(fpv_channel_to_mhz("r8") == 5917, "r8 == 5917 (case-insensitive)");
    CHECK(fpv_channel_to_mhz("F1") == 5740, "F1 == 5740");
    CHECK(fpv_channel_to_mhz("A7") == 5745, "A7 == 5745");
    CHECK(fpv_channel_to_mhz("L1") == 5362, "L1 == 5362");
    CHECK(fpv_channel_to_mhz("B4") == 5790, "B4 == 5790");
    CHECK(fpv_channel_to_mhz("E1") == 5705, "E1 == 5705");
    CHECK(fpv_channel_to_mhz("R0") == 0, "R0 invalid");
    CHECK(fpv_channel_to_mhz("R9") == 0, "R9 invalid");
    CHECK(fpv_channel_to_mhz("X1") == 0, "X1 invalid");
    CHECK(fpv_channel_to_mhz("R10") == 0, "R10 invalid");
    CHECK(fpv_channel_to_mhz("") == 0, "empty invalid");
    CHECK(fpv_side_offset(5658, DMI_RF_MAX_MHZ) == 3, "R1 +3");
    CHECK(fpv_side_offset(5921, DMI_RF_MAX_MHZ) == 3, "+3 up to the highest LO");
    CHECK(fpv_side_offset(5922, DMI_RF_MAX_MHZ) == -3, "-3 past it");
    for (size_t b = 0; b < FPV_NUM_BANDS; b++)
        for (int c = 0; c < 8; c++) {
            unsigned m = FPV_BANDS[b].mhz[c];
            int lo = (int)m + fpv_side_offset(m, DMI_RF_MAX_MHZ);
            CHECK(m > DMI_RF_MAX_MHZ || (lo >= (int)DMI_RF_MIN_MHZ && lo <= (int)DMI_RF_MAX_MHZ), "LO in range");
        }
}

static void test_generic_pack(void) {
    uint8_t pkt[32];
    uint8_t payload[10] = {0x00, 0xA0, 0x6D, 0x0B, 0xEF, 0xBE, 0xAD, 0xDE, 0x00, 0x00};
    size_t len = dmi_cmd_pack(pkt, sizeof(pkt), DMI_CMD_SET_SDR, DMI_CMD_ID_SDR_DEBUG_WRITE,
                              payload, sizeof(payload));
    CHECK(len == 17, "DATA_WRITE_REQ packet length == 17");
    CHECK(pkt[4] == 11 && pkt[5] == 0xC0 && pkt[6] == 7, "DATA_WRITE_REQ header");
    CHECK(memcmp(pkt + 7, payload, sizeof(payload)) == 0, "DATA_WRITE_REQ payload");
    CHECK(dmi_cmd_pack(pkt, sizeof(pkt), 4, 7, payload, sizeof(payload)) == 0,
          "cmd_set > 3 rejected");
}

static void test_debug_read_write(void) {
    uint8_t pkt[32];
    const uint8_t exp_w[17] = {
        0xCE, 0xFA, 0xED, 0xFE, /* magic */
        0x0B, 0xC0,             /* len1 = 11, cmd_set = 3 */
        0x07,                   /* cmd_id = 7 (DATA_WRITE_REQ) */
        0x00, 0xA0, 0x6D, 0x0B, /* addr = 0x0B6DA000 LE */
        0xEF, 0xBE, 0xAD, 0xDE, /* value = 0xDEADBEEF LE */
        0x00,                   /* core = 0 (R7) */
        0x00                    /* data_type = 0 (u32) */
    };
    const uint8_t exp_r[13] = {
        0xCE, 0xFA, 0xED, 0xFE, /* magic */
        0x07, 0xC0,             /* len1 = 7, cmd_set = 3 */
        0x06,                   /* cmd_id = 6 (SDR_DEBUG_READ) */
        0x00, 0xA0, 0x6D, 0x0B, /* addr = 0x0B6DA000 LE */
        0x00,                   /* core = 0 (R7) */
        0x00                    /* data_type = 0 (u32) */
    };

    CHECK(dmi_build_debug_write_pkt(pkt, sizeof(pkt), 0x0B6DA000u, 0xDEADBEEFu, 0, 0) == 17,
          "debug_write len == 17");
    CHECK(memcmp(pkt, exp_w, 17) == 0, "debug_write bytes match disassembly");
    CHECK(dmi_build_debug_write_pkt(pkt, sizeof(pkt), 0x0B6DA000u, 0, 0, 3) == 0,
          "debug_write invalid data_type rejected");

    CHECK(dmi_build_debug_read_pkt(pkt, sizeof(pkt), 0x0B6DA000u, 0, 0) == 13,
          "debug_read len == 13");
    CHECK(memcmp(pkt, exp_r, 13) == 0, "debug_read bytes match disassembly");
    CHECK(dmi_build_debug_read_pkt(pkt, sizeof(pkt), 0x0B6DA000u, 0, 3) == 0,
          "debug_read invalid data_type rejected");
}

static void test_scan_payload(void) {
    uint8_t p[64];
    unsigned i;
    int all_r1 = 1;

    /* R1 at LO 5658 MHz -> nf 2472 = 0x09A8, 10 MHz scan ring */
    CHECK(dmi_build_scan_payload(p, sizeof(p), 5658, DMI_SCAN_BW_10MHZ) == 34, "scan payload is 34 bytes");
    CHECK(p[0] == 16 && p[1] == 1, "scan payload header: 16 entries, bw 10 MHz");
    for (i = 0; i < 16; i++)
        all_r1 &= p[2 + 2 * i] == 0xA8 && p[3 + 2 * i] == 0x09;
    CHECK(all_r1, "all 16 entries carry nf 0x09A8 (never a shorter list)");
    CHECK(dmi_build_scan_payload(p, 33, 5658, 1) == 0, "short buffer rejected");
    CHECK(dmi_build_scan_payload(p, sizeof(p), 5269, 1) == 0, "LO below 5270 MHz rejected");
    CHECK(dmi_build_scan_payload(p, sizeof(p), 5925, 1) == 0, "LO above 5924 MHz rejected");
    CHECK(dmi_build_scan_payload(p, sizeof(p), 5658, 2) == 0, "unknown bw rejected");
}

int main(void) {
    test_silent_tune_packet();
    test_scan_payload();
    test_fpv_channels();
    test_generic_pack();
    test_debug_read_write();
    if (g_fails == 0) {
        printf("test_dmi_cmd: PASS\n");
        return 0;
    }
    fprintf(stderr, "test_dmi_cmd: %d failure(s)\n", g_fails);
    return 1;
}
