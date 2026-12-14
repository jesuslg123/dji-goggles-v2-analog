/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_poke_test: Phase 2 verification tool for DATA_WRITE_REQ (DUML cmd_set=0x09, cmd_id=0x27)
 * via dji_mb_ctrl -> dji_hg_wm150 -> /dev/dmi_msg_local_cmd -> Cortex-R7 (0x10039300).
 *
 * Modes:
 *   --verify-ddr [hex_addr]   Safe round-trip test in Non-Secure DDR (default 0x0BBD9000,
 *                             near the end of the 5 MB 0x0B6DA000 window): reads original u32
 *                             via /dev/fmem, writes 0xDEADBEEF via R7 DATA_WRITE_REQ, verifies
 *                             via /dev/fmem, and restores the original word.
 *   --write <addr> <val>      Send a single DATA_WRITE_REQ (options: --core N, --type 0|1|2).
 *   --dry-run                 Print the packet without executing dji_mb_ctrl.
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

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

#define DEFAULT_VERIFY_ADDR 0x0BBD9000u /* inside 0x0B6DA000..0x0BBDA000 (5 MB Non-Secure DDR) */
#define TEST_MAGIC_VALUE 0xDEADBEEFu

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s --verify-ddr [hex_addr] [--dry-run]\n"
            "  %s --write <hex_addr> <hex_val> [--core 0] [--type 0|1|2] [--dry-run]\n",
            prog, prog);
}

static int parse_u32(const char *s, uint32_t *out) {
    char *end = NULL;
    unsigned long v;
    if (!s || !s[0])
        return -1;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno != 0 || !end || *end != '\0')
        return -1;
    *out = (uint32_t)v;
    return 0;
}

static int send_debug_write_mb(uint32_t addr, uint32_t val, uint8_t core, uint8_t data_type,
                               int dry_run) {
    /* DUML payload order for cmd_set=0x09 cmd_id=0x27 (verified in dji_hg_wm150 at 0x26c74):
     * u8 core, u8 data_type, u32 addr LE, u32 val LE */
    char hex[32];
    pid_t pid;
    int status = 0;

    snprintf(hex, sizeof(hex), "%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X", core, data_type,
             (unsigned)(addr & 0xFFu), (unsigned)((addr >> 8) & 0xFFu),
             (unsigned)((addr >> 16) & 0xFFu), (unsigned)((addr >> 24) & 0xFFu),
             (unsigned)(val & 0xFFu), (unsigned)((val >> 8) & 0xFFu),
             (unsigned)((val >> 16) & 0xFFu), (unsigned)((val >> 24) & 0xFFu));

    printf("duml 09:27 payload: %s\n", hex);
    if (dry_run) {
        printf("dry-run: not invoking dji_mb_ctrl\n");
        return 0;
    }

    pid = fork();
    if (pid < 0) {
        fprintf(stderr, "error: fork(): %s\n", strerror(errno));
        return -1;
    }
    if (pid == 0) {
        execlp("dji_mb_ctrl", "dji_mb_ctrl", "-S", "test", "-R", "diag", "-g", "14", "-t", "0",
               "-s", "09", "-c", "27", hex, (char *)NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) {
        fprintf(stderr, "error: waitpid(): %s\n", strerror(errno));
        return -1;
    }
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "error: dji_mb_ctrl exited with %d\n",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

static int read_fmem_u32(uint32_t addr, uint32_t *out) {
    uint8_t page[4096];
    uint32_t page_base = addr & ~4095u;
    uint32_t page_off = addr & 4095u;
    int fd;
    ssize_t r;

    if ((addr & 3u) != 0)
        return -1;
    fd = open("/dev/fmem", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "error: open(/dev/fmem): %s\n", strerror(errno));
        return -1;
    }
    if (lseek(fd, (off_t)page_base, SEEK_SET) == (off_t)-1) {
        fprintf(stderr, "error: lseek(0x%08X): %s\n", page_base, strerror(errno));
        close(fd);
        return -1;
    }
    r = read(fd, page, sizeof(page));
    close(fd);
    if (r < (ssize_t)(page_off + 4u)) {
        fprintf(stderr, "error: short read from /dev/fmem (%zd)\n", r);
        return -1;
    }
    *out = (uint32_t)page[page_off] | ((uint32_t)page[page_off + 1] << 8) |
           ((uint32_t)page[page_off + 2] << 16) | ((uint32_t)page[page_off + 3] << 24);
    return 0;
}

int main(int argc, char **argv) {
    int dry_run = 0;
    int mode = 0; /* 1=verify-ddr, 2=write */
    uint32_t addr = DEFAULT_VERIFY_ADDR;
    uint32_t val = TEST_MAGIC_VALUE;
    uint8_t core = 0;
    uint8_t data_type = 0;
    int i;

    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }

    for (i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            usage(argv[0]);
            return 0;
        } else if (strcmp(argv[i], "--dry-run") == 0 || strcmp(argv[i], "-n") == 0) {
            dry_run = 1;
        } else if (strcmp(argv[i], "--core") == 0 && i + 1 < argc) {
            uint32_t tmp = 0;
            if (parse_u32(argv[++i], &tmp) != 0 || tmp > 255u) {
                fprintf(stderr, "error: invalid --core\n");
                return 2;
            }
            core = (uint8_t)tmp;
        } else if (strcmp(argv[i], "--type") == 0 && i + 1 < argc) {
            uint32_t tmp = 0;
            if (parse_u32(argv[++i], &tmp) != 0 || tmp > 2u) {
                fprintf(stderr, "error: invalid --type (0=u32, 1=u16, 2=u8)\n");
                return 2;
            }
            data_type = (uint8_t)tmp;
        } else if (strcmp(argv[i], "--verify-ddr") == 0) {
            mode = 1;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                if (parse_u32(argv[++i], &addr) != 0) {
                    fprintf(stderr, "error: invalid address for --verify-ddr\n");
                    return 2;
                }
            }
        } else if (strcmp(argv[i], "--write") == 0 && i + 2 < argc) {
            mode = 2;
            if (parse_u32(argv[++i], &addr) != 0 || parse_u32(argv[++i], &val) != 0) {
                fprintf(stderr, "error: invalid addr/val for --write\n");
                return 2;
            }
        } else {
            fprintf(stderr, "error: unknown or incomplete option '%s'\n", argv[i]);
            usage(argv[0]);
            return 2;
        }
    }

    if (mode == 1) {
        uint32_t orig = 0, after = 0;
        if (addr < 0x0B6DA000u || addr >= 0x0BBDA000u || (addr & 3u) != 0) {
            fprintf(stderr,
                    "error: --verify-ddr address 0x%08X must be 4-byte aligned inside Non-Secure "
                    "0x0B6DA000..0x0BBD9FFC\n",
                    addr);
            return 2;
        }
        printf("r7_poke_test: --verify-ddr at 0x%08X (magic=0x%08X)\n", addr, TEST_MAGIC_VALUE);
        if (dry_run)
            return send_debug_write_mb(addr, TEST_MAGIC_VALUE, 0, 0, 1) == 0 ? 0 : 1;

        if (read_fmem_u32(addr, &orig) != 0)
            return 1;
        printf("  before: 0x%08X\n", orig);

        if (send_debug_write_mb(addr, TEST_MAGIC_VALUE, 0, 0, 0) != 0)
            return 1;
        usleep(20000);

        if (read_fmem_u32(addr, &after) != 0)
            return 1;
        printf("  after:  0x%08X\n", after);

        (void)send_debug_write_mb(addr, orig, 0, 0, 0);

        if (after == TEST_MAGIC_VALUE) {
            printf("PASS: R7 DATA_WRITE_REQ verified at 0x%08X (restored 0x%08X)\n", addr, orig);
            return 0;
        }
        fprintf(stderr, "FAIL: expected 0x%08X, read back 0x%08X\n", TEST_MAGIC_VALUE, after);
        return 1;
    } else if (mode == 2) {
        printf("r7_poke_test: DATA_WRITE_REQ addr=0x%08X val=0x%08X core=%u type=%u\n", addr, val,
               core, data_type);
        return send_debug_write_mb(addr, val, core, data_type, dry_run) == 0 ? 0 : 1;
    }

    usage(argv[0]);
    return 2;
}
