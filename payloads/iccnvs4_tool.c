/*
 * ps5-ddd-research: /dev/iccnvs4 tool
 *
 * A collaboration payload for comparing the ICC NVS DDD-state record across
 * consoles, firmwares and pairing states, and for (optionally) testing the
 * write pathway that Sony's own SceSysCore uses on this partition.
 *
 * It is SAFE BY DEFAULT: out of the box it only reads. It dumps three regions
 * of /dev/iccnvs4, writes a full binary backup you can restore from, and runs
 * a non-destructive write self-test that writes the SAME bytes back to the
 * factory area (changing nothing) to learn whether pwrite() is honoured on
 * your firmware. The one destructive action — flipping the DDD state byte at
 * offset 0x1000 — is gated behind a compile-time switch that is OFF.
 *
 * Why this exists
 * ---------------
 * The record format at offset 0x1000 cannot be worked out from a single
 * console. We need the same 64 bytes from drives in different states:
 *   - PAIRED (0)            — a normally working attached drive
 *   - FACTORY_PAIRED (5)    — a drive that was never account-paired
 *   - DELETE_INCOMPLETE (4) — the stuck state this research started from
 * If you have a WORKING drive, running this read-only and sharing the
 * (redacted) dump is the single most useful thing you can contribute.
 *
 * Pairing-state enum (byte 0 of the 0x1000 record; see docs/FINDINGS.md):
 *   0 PAIRED   1 PAIRED_TO_ANOTHER   2 NOT_PAIRED   3 REGISTER_INCOMPLETE
 *   4 DELETE_INCOMPLETE   5 FACTORY_PAIRED   6 FACTORY_PAIRED_TO_ANOTHER
 *
 * Evidence this write pathway is real (see docs/NVS_WRITE_RESEARCH.md):
 * SceSysCore.elf (SceMdbg) opens /dev/iccnvs4 O_RDWR and pwrite()s 8 bytes to
 * offset 0xc30 with no MAC/HMAC step. This tool reuses exactly that pathway.
 *
 * ---------------------------------------------------------------------------
 *  SAFETY SWITCHES — read before building
 * ---------------------------------------------------------------------------
 *  DO_STATE_WRITE   0 = never write the state byte (default, read-only run).
 *                   1 = after backing up, write STATE_WRITE_VALUE to 0x1000.
 *  STATE_WRITE_VALUE  byte to write to 0x1000 byte 0 when DO_STATE_WRITE=1.
 *                     0x00 = try to force PAIRED. 0x04 = restore
 *                     DELETE_INCOMPLETE (rollback). 0x05 = FACTORY_PAIRED.
 *
 *  The identity write self-test (0xc30) always runs and never changes data.
 *  Set SELFTEST_WRITE to 0 to skip even that if you want a pure read.
 * ---------------------------------------------------------------------------
 */

#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>

#include <ps5/kernel.h>

/* ----- safety switches (see header) ----- */
#ifndef DO_STATE_WRITE
#define DO_STATE_WRITE     0
#endif
#ifndef STATE_WRITE_VALUE
#define STATE_WRITE_VALUE  0x00
#endif
#ifndef SELFTEST_WRITE
#define SELFTEST_WRITE     1
#endif

#define NVS_DEV   "/dev/iccnvs4"
#define OFF_HDR   0x0000
#define OFF_FACT  0x0c30   /* SysCore read/write area (SDK version) */
#define OFF_STATE 0x1000   /* DDD state record (byte 0 = pairing state) */
#define REGION    64       /* bytes dumped/backed up per region */

/* Bytes in the 0x1000 record that are console-unique material and must be
 * redacted before a dump is shared publicly (see docs/ICC_NVS.md). */
#define STATE_REDACT_OFF  0x10
#define STATE_REDACT_LEN  4

static void escalate(void) {
    pid_t pid = getpid();
    kernel_set_ucred_authid(pid, 0x4800000000000010ULL);
    uint8_t caps[16];
    kernel_get_ucred_caps(pid, caps);
    caps[7] |= 0x40;
    kernel_set_ucred_caps(pid, caps);
    setuid(0);
}

static void hex_dump(FILE *f, const char *label, const uint8_t *data, int len) {
    fprintf(f, "%s (%d bytes):\n", label, len);
    for (int i = 0; i < len; i += 16) {
        fprintf(f, "  %04x:", i);
        for (int j = 0; j < 16 && i + j < len; j++)
            fprintf(f, " %02x", data[i + j]);
        fprintf(f, "  ");
        for (int j = 0; j < 16 && i + j < len; j++) {
            uint8_t c = data[i + j];
            fprintf(f, "%c", (c >= 0x20 && c < 0x7f) ? c : '.');
        }
        fprintf(f, "\n");
    }
}

/* Pick a writable output directory: prefer a mounted USB stick, else /data. */
static const char *out_dir(void) {
    static const char *cands[] = {
        "/mnt/usb0", "/mnt/usb1", "/mnt/usb2", "/mnt/usb3", NULL
    };
    struct stat st;
    for (int i = 0; cands[i]; i++) {
        if (stat(cands[i], &st) == 0 && S_ISDIR(st.st_mode))
            return cands[i];
    }
    return "/data";
}

/* Write len bytes to <dir>/<name>; returns 0 on success. */
static int write_file(const char *dir, const char *name,
                      const void *buf, size_t len) {
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) return -1;
    ssize_t w = write(fd, buf, len);
    close(fd);
    return (w == (ssize_t)len) ? 0 : -1;
}

/* Open iccnvs4 the way SysCore does, with graceful fallback. Sets *writable. */
static int open_nvs(FILE *f, int *writable) {
    *writable = 1;
    int fd = open(NVS_DEV, O_RDWR);
    if (fd >= 0) { fprintf(f, "open %s O_RDWR: fd=%d\n", NVS_DEV, fd); return fd; }
    fprintf(f, "open %s O_RDWR failed (errno=%d), trying raw mode\n",
            NVS_DEV, errno);
    fd = open(NVS_DEV, 0x00010002);           /* mode mini-syscore uses */
    if (fd >= 0) { fprintf(f, "open %s raw 0x10002: fd=%d\n", NVS_DEV, fd); return fd; }
    fprintf(f, "open %s raw failed (errno=%d), falling back to O_RDONLY\n",
            NVS_DEV, errno);
    *writable = 0;
    fd = open(NVS_DEV, O_RDONLY);
    fprintf(f, "open %s O_RDONLY: fd=%d errno=%d\n", NVS_DEV, fd, errno);
    return fd;
}

/* Read a region, dump it, and stash it in out[REGION]. Returns bytes read. */
static ssize_t grab(FILE *f, int fd, const char *label, off_t off, uint8_t *out) {
    memset(out, 0, REGION);
    ssize_t rd = pread(fd, out, REGION, off);
    fprintf(f, "\n%s @0x%04lx: pread=%zd errno=%d\n",
            label, (long)off, rd, rd < 0 ? errno : 0);
    if (rd > 0) hex_dump(f, label, out, (int)rd);
    return rd;
}

int main(void) {
    escalate();

    const char *dir = out_dir();
    char logpath[256];
    snprintf(logpath, sizeof(logpath), "%s/iccnvs4_tool.txt", dir);
    FILE *f = fopen(logpath, "w");
    if (!f) { f = fopen("/data/iccnvs4_tool.txt", "w"); dir = "/data"; }
    if (!f) return 1;

    fprintf(f, "ps5-ddd-research /dev/iccnvs4 tool\n");
    fprintf(f, "output dir: %s\n", dir);
    fprintf(f, "DO_STATE_WRITE=%d STATE_WRITE_VALUE=0x%02x SELFTEST_WRITE=%d\n",
            DO_STATE_WRITE, STATE_WRITE_VALUE, SELFTEST_WRITE);

    int writable = 0;
    int fd = open_nvs(f, &writable);
    if (fd < 0) {
        fprintf(f, "\nFATAL: cannot open %s\n", NVS_DEV);
        fclose(f);
        return 1;
    }

    /* ---- 1. Dump + full binary backup of the three regions ---- */
    uint8_t hdr[REGION], fact[REGION], state[REGION];
    grab(f, fd, "header",       OFF_HDR,   hdr);
    grab(f, fd, "factory 0xc30", OFF_FACT,  fact);
    ssize_t srd = grab(f, fd, "state 0x1000", OFF_STATE, state);

    /* Full, UNREDACTED backups — keep these; they let you roll back a write. */
    write_file(dir, "iccnvs4_0x0000.bin", hdr,   REGION);
    write_file(dir, "iccnvs4_0x0c30.bin", fact,  REGION);
    if (srd > 0) write_file(dir, "iccnvs4_0x1000.bin", state, REGION);
    fprintf(f, "\nfull backups written to %s/iccnvs4_0x*.bin\n", dir);

    /* Redacted copy of the state record, safe to share publicly. */
    if (srd > 0) {
        uint8_t red[REGION];
        memcpy(red, state, REGION);
        for (int i = 0; i < STATE_REDACT_LEN; i++)
            red[STATE_REDACT_OFF + i] = 0xAA;   /* AA = redacted marker */
        fprintf(f, "\n--- SHAREABLE (bytes 0x%02x..0x%02x redacted) ---\n",
                STATE_REDACT_OFF, STATE_REDACT_OFF + STATE_REDACT_LEN - 1);
        hex_dump(f, "state 0x1000 [redacted]", red, REGION);
        fprintf(f, "pairing_state_byte = 0x%02x (", state[0]);
        const char *names[] = {"PAIRED","PAIRED_TO_ANOTHER","NOT_PAIRED",
            "REGISTER_INCOMPLETE","DELETE_INCOMPLETE","FACTORY_PAIRED",
            "FACTORY_PAIRED_TO_ANOTHER"};
        fprintf(f, "%s)\n", state[0] <= 6 ? names[state[0]] : "UNKNOWN");
    }

    /* ---- 2. Non-destructive write self-test on 0xc30 ---- */
    if (SELFTEST_WRITE && writable) {
        uint8_t probe[8], verify[8];
        ssize_t rd = pread(fd, probe, 8, OFF_FACT);
        if (rd == 8) {
            ssize_t wr = pwrite(fd, probe, 8, OFF_FACT);   /* identity write */
            int werr = errno;
            ssize_t vr = pread(fd, verify, 8, OFF_FACT);
            int same = (vr == 8) && (memcmp(probe, verify, 8) == 0);
            fprintf(f, "\nwrite self-test @0xc30 (identity, no data change):\n");
            fprintf(f, "  pwrite=%zd errno=%d, readback matches=%d\n",
                    wr, wr < 0 ? werr : 0, same);
            if (wr == 8 && same)
                fprintf(f, "  => WRITE PATHWAY OK (pwrite honoured on this fw)\n");
            else if (wr < 0)
                fprintf(f, "  => WRITE REJECTED by driver (errno above)\n");
            else
                fprintf(f, "  => WRITE SILENT/odd (wrote but readback differs)\n");
        } else {
            fprintf(f, "\nwrite self-test skipped: pread@0xc30=%zd\n", rd);
        }
    } else {
        fprintf(f, "\nwrite self-test skipped (writable=%d SELFTEST_WRITE=%d)\n",
                writable, SELFTEST_WRITE);
    }

    /* ---- 3. Gated destructive state-byte write ---- */
#if DO_STATE_WRITE
    if (writable && srd > 0) {
        uint8_t val = (uint8_t)STATE_WRITE_VALUE;
        fprintf(f, "\n### STATE WRITE ENABLED ###\n");
        fprintf(f, "backing up full 0x1000 record before write... ");
        fprintf(f, "%s\n", write_file(dir, "iccnvs4_0x1000.pre.bin",
                                      state, REGION) == 0 ? "ok" : "FAILED");
        uint8_t old = state[0];
        ssize_t wr = pwrite(fd, &val, 1, OFF_STATE);
        int werr = errno;
        uint8_t back = 0xFF;
        pread(fd, &back, 1, OFF_STATE);
        fprintf(f, "pwrite 0x%02x -> 0x1000[0]: pwrite=%zd errno=%d, readback=0x%02x\n",
                val, wr, wr < 0 ? werr : 0, back);
        fprintf(f, "state byte: 0x%02x -> 0x%02x (%s)\n", old, back,
                back == val ? "changed" : "unchanged/rejected");
        fprintf(f, "ROLLBACK: rebuild with -DDO_STATE_WRITE=1 "
                   "-DSTATE_WRITE_VALUE=0x%02x, or restore iccnvs4_0x1000.bin\n",
                   old);
    } else {
        fprintf(f, "\nstate write skipped (writable=%d)\n", writable);
    }
#else
    fprintf(f, "\nstate write DISABLED (build with -DDO_STATE_WRITE=1 to enable)\n");
#endif

    close(fd);
    fprintf(f, "\ndone.\n");
    fclose(f);
    return 0;
}
