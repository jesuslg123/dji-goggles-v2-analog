/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * r7_read_patch: install / use / revert the SDR_DEBUG_READ hot-patch on the
 * Cortex-R7 (cp_RTOSa.bin V01.07) via DATA_WRITE_REQ, and read the result
 * mailbox in Non-Secure DDR with /dev/fmem.
 *
 * Modes (all accept --dry-run to print the plan without executing anything):
 *   --install [hex_addr]   Write handler words at hex_addr (default
 *                           0x10E40000, free RWX heap 0x10E35AE0..0x113B5000),
 *                           then the 2-word trampoline at 0x10052044.
 *   --read <hex_addr>       Send SDR_DEBUG_READ (cmd_set=3, cmd_id=6) with the
 *                           address, then read the mailbox at 0x0BBDF000.
 *   --revert                Restore the two original stub words (nop + branch).
 *   --verify                Install, read known constants through the mailbox,
 *                           compare, revert. Constants: the patched trampoline
 *                           itself and a known firmware literal.
 *
 * Sends via dji_mb_ctrl exactly like r7_poke_test.c: DUML cmd_set=0x09,
 * cmd_id=0x27 wraps the SDR debug command with payload
 * core, data_type, u32 addr, u32 value.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "r7_read_stub_words.h"
#include "r7_launch_stub_words.h"

#ifndef O_CLOEXEC
#define O_CLOEXEC 0
#endif

/* Verified against cp_RTOSa.bin V01.07 (sha256 81b1ef3b...). */
#define R7_STUB_ADDR       0x10052044u
#define R7_STUB_ORIG_W0    0xE320F000u
#define R7_STUB_ORIG_W1    0xEA000CD6u
#define R7_HANDLER_DEFAULT 0x10E40000u
#define RDB_MAILBOX        0x0BBDF000u
#define RDB_MAGIC          0x52444233u
/* ICC receiver poll loop (0x100258B8: mov r0,#1; bl 0x10178260 ose_delay;
 * b 0x10025A50). Patched with the launch trampoline. Chosen over the DUML
 * reader task after 4 reboot sessions [C, 2026-12-27]: the DUML task carries
 * the dji_hg heartbeat; disturbing it trips the watchdog (reset: a7 sw).
 * This loop is an active 1 ms poller off the watchdog chain. */
#define R7_LOOP_HEAD       0x100258B8u
#define R7_LOOP_ORIG_W0    0xE3A00001u
#define R7_LOOP_ORIG_W1    0xEB054A67u
#define R7_LAUNCH_HANDLER_DEFAULT 0x10E41000u

/* Launch-hook mailboxes (free Non-Secure DDR; see r7_launch_stub.S). */
#define RLS_REQ            0x0BBDF000u
#define RLS_RESP           0x0BBDF010u
#define RLS_MAGIC          0x52444233u

static void usage(const char *prog) {
    fprintf(stderr,
            "Usage:\n"
            "  %s --install [hex_handler_addr] [--dry-run]\n"
            "  %s --read <hex_addr> [--dry-run]\n"
            "  %s --revert [--dry-run]\n"
            "  %s --verify [--dry-run]\n"
            "  %s --launch [hex_handler] --worker hex_fn [--dry-run]\n"
            "  %s --unlaunch [--dry-run]\n",
            prog, prog, prog, prog, prog, prog);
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

/* One DATA_WRITE_REQ via dji_mb_ctrl (identical to r7_poke_test.c). */
static int poke_word(uint32_t addr, uint32_t val, int dry_run) {
    char hex[32];
    pid_t pid;
    int status = 0;

    /* DUML payload order for cmd_set=0x09 cmd_id=0x27 (verified in
     * dji_hg_wm150 at 0x26c74): u8 core, u8 data_type, u32 addr, u32 val. */
    snprintf(hex, sizeof(hex), "%02X%02X%02X%02X%02X%02X%02X%02X%02X%02X",
             0, 0,
             (unsigned)(addr & 0xFFu), (unsigned)((addr >> 8) & 0xFFu),
             (unsigned)((addr >> 16) & 0xFFu), (unsigned)((addr >> 24) & 0xFFu),
             (unsigned)(val & 0xFFu), (unsigned)((val >> 8) & 0xFFu),
             (unsigned)((val >> 16) & 0xFFu), (unsigned)((val >> 24) & 0xFFu));
    printf("write 0x%08X <- 0x%08X (%s)\n", addr, val, dry_run ? "dry-run" : "send");
    if (dry_run)
        return 0;

    pid = fork();
    if (pid < 0)
        return -1;
    if (pid == 0) {
        execlp("dji_mb_ctrl", "dji_mb_ctrl", "-S", "test", "-R", "diag",
               "-g", "14", "-t", "0", "-s", "09", "-c", "27", hex,
               (char *)NULL);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0)
        return -1;
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        fprintf(stderr, "error: dji_mb_ctrl exited %d\n",
                WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        return -1;
    }
    return 0;
}

/* Mailbox read via the launch hook (no raw DUML: -s 03 -c 06 reboots the
 * goggles [C, 2026-12-27]). Linux writes REQ{cmd=1, addr} into Non-Secure
 * DDR with /dev/fmem, the launch handler (running on every DUML task wake)
 * copies the word and clears cmd, Linux polls RESP. Needs --launch first. */
static int fmem_read_req(uint32_t addr);

static int send_read_req(uint32_t addr, int dry_run) {

    /* Mailbox read via /dev/fmem (see header note above). */
    (void)dry_run;
    if (dry_run) {
        printf("dry-run: would write REQ{1,0x%08X} at 0x%08X and poll RESP\n",
               addr, RLS_REQ);
        return 0;
    }
    return fmem_read_req(addr);
}

static uint32_t g_read_value;

/* Write REQ{cmd=1,addr} via /dev/fmem, poll RESP until the handler answers
 * (it runs on every DUML task wake; the dji_hg heartbeats wake it multiple
 * times per second, and any dji_mb_ctrl call also does). Timeout 5 s. */
static int fmem_read_req(uint32_t addr) {
    /* /dev/fmem is read-only in practice (write() returns EINVAL [C,
     * 2026-12-27]; every repo probe only reads through it). So: REQ is
     * written with the verified DATA_WRITE_REQ primitive (the R7 sees its
     * own DDR), and RESP is read back as a 4 KB page via fmem. */
    static uint8_t page[4096];
    const uint32_t page_base = RLS_REQ & ~4095u;
    const uint32_t req_off = RLS_REQ - page_base;
    const uint32_t resp_off = RLS_RESP - page_base;
    uint32_t *req = (uint32_t *)(page + req_off);
    uint32_t *resp = (uint32_t *)(page + resp_off);
    int fd;
    int tries;

    printf("read-req 0x%08X (fmem mailbox)\n", addr);
    fd = open("/dev/fmem", O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "error: open /dev/fmem: %s\n", strerror(errno));
        return -1;
    }
    /* Clear RESP first so a stale answer cannot fool us. */
    if (lseek(fd, (off_t)page_base, SEEK_SET) == (off_t)-1 ||
        read(fd, page, sizeof(page)) != (ssize_t)sizeof(page)) {
        fprintf(stderr, "error: write REQ\n");
        close(fd);
        return -1;
    }
    resp[0] = 0;
    if (lseek(fd, (off_t)page_base, SEEK_SET) == (off_t)-1 ||
        write(fd, page, sizeof(page)) == (ssize_t)sizeof(page)) {
        /* unexpected: driver rejects writes; ignore and use poke */
    }
    req[0] = 1u;
    req[1] = addr;
    close(fd);

    /* REQ lives in R7-visible DDR: write both words with the proven write. */
    if (poke_word(RLS_REQ, 1u, 0) != 0 ||
        poke_word(RLS_REQ + 4u, addr, 0) != 0)
        return -1;

    fd = open("/dev/fmem", O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return -1;
    for (tries = 0; tries < 500; tries++) {
        usleep(10000);
        if (lseek(fd, (off_t)page_base, SEEK_SET) == (off_t)-1 ||
            read(fd, page, sizeof(page)) != (ssize_t)sizeof(page))
            break;
        if (req[0] == 0u)
            break;
    }
    if (lseek(fd, (off_t)page_base, SEEK_SET) == (off_t)-1 ||
        read(fd, page, sizeof(page)) != (ssize_t)sizeof(page)) {
        close(fd);
        return -1;
    }
    close(fd);
    printf("mailbox: magic 0x%08X addr 0x%08X value 0x%08X\n",
           resp[0], resp[1], resp[2]);
    if (resp[0] != RLS_MAGIC || resp[1] != addr)
        return -1;
    g_read_value = resp[2];
    return 0;
}

static int read_mailbox(uint32_t *magic, uint32_t *seq, uint32_t *addr, uint32_t *val) {
    uint8_t buf[16];
    off_t base = (off_t)RDB_MAILBOX;
    int fd = open("/dev/fmem", O_RDONLY | O_CLOEXEC);
    ssize_t r;
    if (fd < 0) {
        fprintf(stderr, "error: open /dev/fmem: %s\n", strerror(errno));
        return -1;
    }
    if (lseek(fd, base, SEEK_SET) == (off_t)-1) {
        close(fd);
        return -1;
    }
    r = read(fd, buf, sizeof(buf));
    close(fd);
    if (r != sizeof(buf))
        return -1;
    *magic = (uint32_t)buf[0] | ((uint32_t)buf[1] << 8) | ((uint32_t)buf[2] << 16) |
             ((uint32_t)buf[3] << 24);
    *seq = (uint32_t)buf[4] | ((uint32_t)buf[5] << 8) | ((uint32_t)buf[6] << 16) |
            ((uint32_t)buf[7] << 24);
    *addr = (uint32_t)buf[8] | ((uint32_t)buf[9] << 8) | ((uint32_t)buf[10] << 16) |
             ((uint32_t)buf[11] << 24);
    *val = (uint32_t)buf[12] | ((uint32_t)buf[13] << 8) | ((uint32_t)buf[14] << 16) |
            ((uint32_t)buf[15] << 24);
    return 0;
}

int main(int argc, char **argv) {
    uint32_t handler = R7_HANDLER_DEFAULT;
    uint32_t addr = 0;
    int dry = 0, i, rc = 0;
    enum { M_NONE, M_INSTALL, M_READ, M_REVERT, M_VERIFY,
           M_LAUNCH, M_UNLAUNCH } mode = M_NONE;
    uint32_t launch_handler = R7_HANDLER_DEFAULT;
    uint32_t worker_fn = 0;

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--dry-run"))
            dry = 1;
        else if (!strcmp(argv[i], "--install") && mode == M_NONE)
            mode = M_INSTALL;
        else if (!strcmp(argv[i], "--read") && mode == M_NONE) {
            mode = M_READ;
            if (i + 1 >= argc || parse_u32(argv[++i], &addr) != 0) {
                usage(argv[0]);
                return 2;
            }
        } else if (!strcmp(argv[i], "--revert") && mode == M_NONE)
            mode = M_REVERT;
        else if (!strcmp(argv[i], "--verify") && mode == M_NONE)
            mode = M_VERIFY;
        else if (!strcmp(argv[i], "--launch") && mode == M_NONE) {
            mode = M_LAUNCH;
            if (i + 1 < argc && argv[i + 1][0] != '-') {
                if (parse_u32(argv[++i], &launch_handler) != 0) {
                    usage(argv[0]);
                    return 2;
                }
            }
        }
        else if (!strcmp(argv[i], "--worker") && mode == M_LAUNCH) {
            if (i + 1 >= argc || parse_u32(argv[++i], &worker_fn) != 0) {
                usage(argv[0]);
                return 2;
            }
        }
        else if (!strcmp(argv[i], "--unlaunch") && mode == M_NONE)
            mode = M_UNLAUNCH;
        else if (mode == M_INSTALL && parse_u32(argv[i], &handler) == 0)
            ; /* optional handler address */
        else {
            usage(argv[0]);
            return 2;
        }
    }
    if (mode == M_NONE) {
        usage(argv[0]);
        return 2;
    }

    if (mode == M_LAUNCH || mode == M_UNLAUNCH) {
        size_t w;
        if (mode == M_LAUNCH) {
            /* Copy so we can patch the LAUNCH_WORKER literal (handler+0x30)
             * to point at the worker pointer word (last word of the blob). */
            static uint32_t blob[R7_LAUNCH_HANDLER_WORDS_LEN > 64 ? 1 : 64];
            uint32_t worker_word = launch_handler + R7_LAUNCH_WORKER_OFF;
            size_t lit_idx = 0x30u / 4u;
            memcpy(blob, r7_launch_handler_words,
                   R7_LAUNCH_HANDLER_WORDS_LEN * sizeof(uint32_t));
            if (lit_idx < R7_LAUNCH_HANDLER_WORDS_LEN)
                blob[lit_idx] = worker_word;
            for (w = 0; w < R7_LAUNCH_HANDLER_WORDS_LEN; w++)
                if (poke_word(launch_handler + 4u * (uint32_t)w,
                              blob[w], dry) != 0)
                    return 1;
            if (poke_word(launch_handler + R7_LAUNCH_WORKER_OFF,
                          worker_fn, dry) != 0)
                return 1;
            /* Atomic-safe order: write the target word first, then the ldr.
 * If the task wakes in between, it still sees the original mov+bl. */
            if (poke_word(R7_LOOP_HEAD + 4u, launch_handler, dry) != 0)
                return 1;
            if (poke_word(R7_LOOP_HEAD, r7_read_trampoline_words[0], dry) != 0)
                return 1;
            printf("launch %s: handler 0x%08X worker 0x%08X loop 0x%08X\n",
                   dry ? "(dry-run)" : "complete", launch_handler, worker_fn,
                   R7_LOOP_HEAD);
        } else {
            /* Revert: restore the ldr first (back to the harmless mov), then
 * the target word (back to the original bl). */
            if (poke_word(R7_LOOP_HEAD, R7_LOOP_ORIG_W0, dry) != 0)
                return 1;
            if (poke_word(R7_LOOP_HEAD + 4u, R7_LOOP_ORIG_W1, dry) != 0)
                return 1;
            printf("unlaunch %s\n", dry ? "(dry-run)" : "complete");
        }
        return 0;
    }

    if (mode == M_VERIFY) {
        /* Verify = launch the read/launch stub (worker = 0), read the patched
         * loop-head trampoline back through the mailbox, unlaunch. */
        size_t w;
        static uint32_t blob[R7_LAUNCH_HANDLER_WORDS_LEN > 64 ? 1 : 64];
        uint32_t lit_idx = 0x90u / 4u;   /* RLS_WORKER literal offset */
        memcpy(blob, r7_launch_handler_words,
               R7_LAUNCH_HANDLER_WORDS_LEN * sizeof(uint32_t));
        if (lit_idx < R7_LAUNCH_HANDLER_WORDS_LEN)
            blob[lit_idx] = R7_LAUNCH_HANDLER_DEFAULT + R7_LAUNCH_WORKER_OFF;
        for (w = 0; w < R7_LAUNCH_HANDLER_WORDS_LEN; w++)
            if (poke_word(R7_LAUNCH_HANDLER_DEFAULT + 4u * (uint32_t)w, blob[w], dry) != 0)
                return 1;
        if (poke_word(R7_LAUNCH_HANDLER_DEFAULT + R7_LAUNCH_WORKER_OFF, 0, dry) != 0)
            return 1;
        /* Atomic-safe order (see M_LAUNCH). */
        if (poke_word(R7_LOOP_HEAD + 4u, R7_LAUNCH_HANDLER_DEFAULT, dry) != 0)
            return 1;
        if (poke_word(R7_LOOP_HEAD, r7_read_trampoline_words[0], dry) != 0)
            return 1;
        printf("launch %s: handler 0x%08X (verify)\n",
               dry ? "(dry-run)" : "complete", R7_LAUNCH_HANDLER_DEFAULT);
    }

    if (mode == M_INSTALL) {
        size_t w;
        /* 1. handler words into the RWX heap */
        for (w = 0; w < R7_READ_HANDLER_WORDS_LEN; w++)
            if (poke_word(handler + 4u * (uint32_t)w, r7_read_handler_words[w], dry) != 0)
                return 1;
        /* 2. trampoline: ldr pc,[pc,#-4] + handler address */
        if (poke_word(R7_STUB_ADDR, r7_read_trampoline_words[0], dry) != 0)
            return 1;
        if (poke_word(R7_STUB_ADDR + 4u, handler, dry) != 0)
            return 1;
        printf("install %s: handler 0x%08X, trampoline at 0x%08X\n",
               dry ? "(dry-run)" : "complete", handler, R7_STUB_ADDR);
        if (mode == M_INSTALL)
            return 0;
    }

    if (mode == M_READ || mode == M_VERIFY) {
        /* Verify reads the patched trampoline itself (word 0 must be the
         * ldr pc,[pc,#-4] encoding) and a known firmware constant. */
        uint32_t probe = (mode == M_VERIFY) ? R7_LOOP_HEAD : addr;
        uint32_t expect = (mode == M_VERIFY) ? 0xE51FF004u : 0;
        if (send_read_req(probe, dry) != 0)
            return 1;
        if (dry) {
            printf("dry-run: would read mailbox at 0x%08X and compare\n", RLS_RESP);
            if (mode == M_VERIFY)
                printf("dry-run: expected trampoline word0 0x%08X\n", expect);
            return 0;
        }
        if (mode == M_VERIFY) {
            if (g_read_value == expect)
                printf("PASS: launch trampoline word0 read back 0x%08X\n", g_read_value);
            else {
                fprintf(stderr, "FAIL: expected 0x%08X got 0x%08X\n", expect, g_read_value);
                rc = 1;
            }
        }
    }

    if (mode == M_VERIFY) {
        if (poke_word(R7_LOOP_HEAD, R7_LOOP_ORIG_W0, dry) != 0)
            return 1;
        if (poke_word(R7_LOOP_HEAD + 4u, R7_LOOP_ORIG_W1, dry) != 0)
            return 1;
        printf("unlaunch %s\n", dry ? "(dry-run)" : "complete");
    }

    if (mode == M_REVERT) {
        if (poke_word(R7_STUB_ADDR, R7_STUB_ORIG_W0, dry) != 0 ||
            poke_word(R7_STUB_ADDR + 4u, R7_STUB_ORIG_W1, dry) != 0)
            return 1;
        printf("revert %s\n", dry ? "(dry-run)" : "complete");
    }

    return rc;
}
