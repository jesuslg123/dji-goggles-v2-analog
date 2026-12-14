/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * analog_tune: Lock the DJI Goggles V2 internal 5.8 GHz radio onto an analog FPV
 * channel in official silent RX-only mode (Audience/Broadcast: SILENT_IND=1 + FREQ=nf).
 *
 * Default transport: invokes stock `dji_mb_ctrl` to send DUML cmd_set=0x09 cmd_id=0x0D
 * to host 0x0E00 (dji_hg_wm150), which owns /dev/dmi_msg_local_cmd exclusively and forwards
 * the 9-byte TLV as SET_VT_CONFIG_INFO (cmd_set=3, cmd_id=9).
 *
 * Never enables TX: SILENT_IND=1 is always set unconditionally.
 * Default LO offset is -2 MHz (tunes LO to f_VTX - 2 MHz) so the FM carrier sits at +2 MHz,
 * dodging the Rx DFE DC notch while keeping the full FM deviation inside the +-9.6 MHz filter.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "dmi_cmd.h"
#include "fpv_channels.h"

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s <channel|MHz> [--offset <MHz>] [--bw <id>] [--dry-run] [--dev <path>]\n"
            "  %s --list\n"
            "\n"
            "Examples:\n"
            "  %s R1                  # VTX at 5658 MHz -> LO 5656 MHz (default -2 MHz offset)\n"
            "  %s F1 --offset 0       # VTX at 5740 MHz -> LO 5740 MHz (exact)\n"
            "  %s 5740 --dry-run      # Print command/packet without sending\n"
            "\n"
            "--bw <id>: also send HDVT_SDR_CFG_ID_BANDWIDTH (TLV tag 4) = id in the same packet, before FREQ\n"
            "           (experimental: asks the radio for a narrower downlink bandwidth / lower IQ rate).\n"
            "\n"
            "Safe RX-only mode: always sends SILENT_IND=1 (TX off). Valid LO range: %u..%u MHz.\n",
            prog, prog, prog, prog, prog, DMI_RF_MIN_MHZ, DMI_RF_MAX_MHZ);
}

static void list_channels(void) {
    size_t b;
    int c;
    for (b = 0; b < FPV_NUM_BANDS; b++) {
        printf("%c (%-8s):", FPV_BANDS[b].band, FPV_BANDS[b].name);
        for (c = 0; c < 8; c++)
            printf(" %c%d=%u", FPV_BANDS[b].band, c + 1, FPV_BANDS[b].mhz[c]);
        printf("\n");
    }
}

static int parse_int(const char *s, int *out) {
    char *end = NULL;
    long v;
    if (!s || !s[0])
        return -1;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || !end || *end != '\0' || v < -100000 || v > 100000)
        return -1;
    *out = (int)v;
    return 0;
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (w == 0) {
            errno = EIO;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

static int send_tlv_via_mb_ctrl(const uint8_t *tlv, size_t len) {
    char hex[64];
    size_t i;
    pid_t pid;
    int status = 0;

    if (len * 2 + 1 > sizeof(hex))
        return -1;
    for (i = 0; i < len; i++)
        snprintf(hex + i * 2, 3, "%02X", tlv[i]);

    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "error: fork() failed: %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        /*
         * DUML target 0x0E00 (vt_gnd / dji_hg_wm150), cmd_set=0x09, cmd_id=0x0D (SET_VT_CONFIG_INFO).
         * attrib=0 (fire-and-forget, same as dji_gls_wm150 duss_event_send) so it returns immediately.
         */
        execlp("dji_mb_ctrl", "dji_mb_ctrl", "-S", "test", "-R", "diag", "-g", "14", "-t", "0",
               "-s", "09", "-c", "0d", "-a", "0", hex, (char *)NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) {
        fprintf(stderr, "error: waitpid() failed: %s\n", strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "error: dji_mb_ctrl exited with status %d\n",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv) {
    const char *target_arg = NULL;
    const char *dev_path = NULL;
    int offset_mhz = 0; /* 0 MHz (zero-IF): keeps bright white AND sync tip wrap-free inside +-7.68 MHz */
    int dry_run = 0;
    int bw_id = -1;
    int i;
    uint16_t vtx_mhz = 0;
    int lo_mhz_signed;
    uint16_t lo_mhz;
    uint16_t nf;
    uint8_t pkt[32];
    size_t pkt_len;

    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--list") == 0 || strcmp(argv[i], "-l") == 0) {
            list_channels();
            return 0;
        } else if (strcmp(argv[i], "--restore") == 0) {
            /* Official set_silent(0): 3-byte TLV [tag=10 (SILENT_IND), val=0] -> exit Audience eye mode */
            static const uint8_t tlv_restore[3] = {DMI_VT_TAG_SILENT_IND, 0x00u, 0x00u};
            if (send_tlv_via_mb_ctrl(tlv_restore, sizeof(tlv_restore)) != 0)
                return 1;
            printf("ok: restored normal DJI digital mode (SILENT_IND=0)\n");
            return 0;
        } else if (strcmp(argv[i], "--dry-run") == 0 || strcmp(argv[i], "-n") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--offset") == 0 && i + 1 < argc) {
            if (parse_int(argv[++i], &offset_mhz) != 0 || offset_mhz < -20 || offset_mhz > 20) {
                fprintf(stderr, "error: invalid --offset (expected integer in -20..20 MHz)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--bw") == 0 && i + 1 < argc) {
            if (parse_int(argv[++i], &bw_id) != 0 || bw_id < 0 || bw_id > 7) {
                fprintf(stderr, "error: invalid --bw (expected 0..7)\n");
                return 2;
            }
        } else if (strcmp(argv[i], "--dev") == 0 && i + 1 < argc) {
            dev_path = argv[++i];
        } else if (argv[i][0] == '-') {
            fprintf(stderr, "error: unknown option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        } else if (!target_arg) {
            target_arg = argv[i];
        } else {
            fprintf(stderr, "error: unexpected argument '%s'\n", argv[i]);
            return 2;
        }
    }

    if (!target_arg) {
        fprintf(stderr, "error: missing <channel|MHz>\n");
        usage(argv[0]);
        return 2;
    }

    vtx_mhz = fpv_channel_to_mhz(target_arg);
    if (vtx_mhz == 0) {
        int mhz_val = 0;
        if (parse_int(target_arg, &mhz_val) != 0 || mhz_val < 1000 || mhz_val > 10000) {
            fprintf(stderr, "error: '%s' is neither a known FPV channel (e.g. R1, F1) nor a MHz integer\n",
                    target_arg);
            return 2;
        }
        vtx_mhz = (uint16_t)mhz_val;
    }

    lo_mhz_signed = (int)vtx_mhz + offset_mhz;
    if (lo_mhz_signed < (int)DMI_RF_MIN_MHZ || lo_mhz_signed > (int)DMI_RF_MAX_MHZ) {
        fprintf(stderr, "error: LO %d MHz (VTX %u MHz + offset %d MHz) outside safe range %u..%u MHz\n",
                lo_mhz_signed, vtx_mhz, offset_mhz, DMI_RF_MIN_MHZ, DMI_RF_MAX_MHZ);
        return 2;
    }
    lo_mhz = (uint16_t)lo_mhz_signed;
    nf = (uint16_t)(lo_mhz - DMI_RF_NF_OFFSET_MHZ);

    pkt_len = dmi_build_silent_tune_pkt(pkt, sizeof(pkt), lo_mhz);
    if (pkt_len == 0) {
        fprintf(stderr, "error: failed to build SET_VT_CONFIG_INFO packet\n");
        return 1;
    }

    printf("analog_tune: target=%s (%u MHz) offset=%+d MHz -> LO=%u MHz (nf=%u), SILENT_IND=1 (RX-only)\n",
           target_arg, vtx_mhz, offset_mhz, lo_mhz, nf);
    printf("packet (%zu bytes):", pkt_len);
    for (i = 0; i < (int)pkt_len; i++)
        printf(" %02X", pkt[i]);
    printf("\n");

    if (dry_run && bw_id < 0) {
        printf("dry-run: not sending\n");
        return 0;
    }

    if (dev_path) {
        int fd = open(dev_path, O_RDWR | O_CLOEXEC);
        if (fd < 0) {
            fprintf(stderr, "error: open(%s) failed: %s\n", dev_path, strerror(errno));
            return 1;
        }
        if (write_all(fd, pkt, pkt_len) != 0) {
            fprintf(stderr, "error: write(%s) failed: %s\n", dev_path, strerror(errno));
            close(fd);
            return 1;
        }
        close(fd);
        printf("ok: sent SET_VT_CONFIG_INFO to %s\n", dev_path);
        return 0;
    }

    if (bw_id >= 0) {
        /* MODE, SILENT_IND=1, BANDWIDTH, FREQ: bandwidth goes in before the frequency it applies to */
        uint8_t tlv[12];
        memcpy(tlv, pkt + DMI_CMD_HEADER_BYTES, 6);
        tlv[6] = DMI_VT_TAG_BANDWIDTH;
        tlv[7] = (uint8_t)bw_id;
        tlv[8] = 0x00u;
        memcpy(tlv + 9, pkt + DMI_CMD_HEADER_BYTES + 6, 3);
        printf("TLV with bandwidth id %d:", bw_id);
        for (i = 0; i < 12; i++)
            printf(" %02X", tlv[i]);
        printf("\n");
        if (dry_run)
            return 0;
        if (send_tlv_via_mb_ctrl(tlv, sizeof(tlv)) != 0)
            return 1;
        printf("ok: tuned LO=%u MHz (nf=%u) bandwidth id %d via dji_mb_ctrl (SILENT_IND=1)\n", lo_mhz, nf, bw_id);
        return 0;
    }

    if (send_tlv_via_mb_ctrl(pkt + DMI_CMD_HEADER_BYTES, 9) != 0)
        return 1;

    printf("ok: tuned LO=%u MHz (nf=%u) via dji_mb_ctrl (SILENT_IND=1)\n", lo_mhz, nf);
    return 0;
}
