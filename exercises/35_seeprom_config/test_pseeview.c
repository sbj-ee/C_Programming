#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "pseeprom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define EXPECT(cond)                                                           \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static int slurp(const char *path, char *buf, size_t cap)
{
    FILE *fp = fopen(path, "rb");
    size_t n;
    if (!fp)
        return -1;
    n = fread(buf, 1, cap - 1, fp);
    fclose(fp);
    buf[n] = '\0';
    return 0;
}

static int run_cmd(const char *cmd)
{
    int rc = system(cmd);
    return rc;
}

int main(void)
{
    char img[128], img2[128], out[128], cmd[512];
    char text[65536];
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee;
    Config c;
    pid_t pid = getpid();

    snprintf(img,  sizeof img,  "/tmp/pseeview-%d.img", (int)pid);
    snprintf(img2, sizeof img2, "/tmp/pseeview-%d-b.img", (int)pid);
    snprintf(out,  sizeof out,  "/tmp/pseeview-%d.out", (int)pid);
    unlink(img);
    unlink(img2);
    {
        char meta[140];
        snprintf(meta, sizeof meta, "%s.meta", img);
        unlink(meta);
    }

    ee = pseeprom_open(img, &opts);
    EXPECT(ee != NULL);
    config_defaults(&c);
    EXPECT(config_save(ee, &c) == 0);
    memcpy(c.hostname, "gateway.example.com", 20);
    EXPECT(config_save(ee, &c) == 0);
    pseeprom_close(ee);

    /* Basic hexdump: magic, page separators, collapsed 0xFF. */
    snprintf(cmd, sizeof cmd,
             "./pseeview --no-color -n 1024 %s > %s", img, out);
    EXPECT(run_cmd(cmd) == 0);
    EXPECT(slurp(out, text, sizeof text) == 0);
    EXPECT(strstr(text, "CFG1") != NULL);
    EXPECT(strstr(text, "---- page 0 @ 0x0000 ----") != NULL);
    EXPECT(strstr(text, "---- page 1 @ 0x0040 ----") != NULL);
    EXPECT(strstr(text, "\n*\n") != NULL);
    EXPECT(strstr(text, "node") != NULL);
    EXPECT(strstr(text, ".example.com") != NULL);
    EXPECT(strstr(text, "gate") != NULL);
    EXPECT(strstr(text, "way.example.com") != NULL);

    /* Range. */
    snprintf(cmd, sizeof cmd,
             "./pseeview --no-color --offset 0x100 --length 16 %s > %s",
             img, out);
    EXPECT(run_cmd(cmd) == 0);
    EXPECT(slurp(out, text, sizeof text) == 0);
    EXPECT(strstr(text, "00000100") != NULL);
    EXPECT(strstr(text, "00000000") == NULL);
    EXPECT(strstr(text, "---- page 4 @ 0x0100 ----") != NULL);

    /* Color forced: ANSI escapes present, including a field highlight. */
    snprintf(cmd, sizeof cmd,
             "./pseeview --color --offset 0 --length 16 %s > %s", img, out);
    EXPECT(run_cmd(cmd) == 0);
    EXPECT(slurp(out, text, sizeof text) == 0);
    EXPECT(strstr(text, "\033[") != NULL);

    /* Diff: copy the image, flip one payload byte in the copy, compare. */
    {
        FILE *a, *b;
        uint8_t *buf;
        long sz;
        a = fopen(img, "rb");
        EXPECT(a != NULL);
        fseek(a, 0, SEEK_END);
        sz = ftell(a);
        rewind(a);
        buf = malloc((size_t)sz);
        EXPECT(buf != NULL);
        EXPECT(fread(buf, 1, (size_t)sz, a) == (size_t)sz);
        fclose(a);
        buf[0x20] ^= 0x01; /* flip a byte in slot A payload / padding */
        b = fopen(img2, "wb");
        EXPECT(b != NULL);
        EXPECT(fwrite(buf, 1, (size_t)sz, b) == (size_t)sz);
        fclose(b);
        free(buf);
    }
    snprintf(cmd, sizeof cmd,
             "./pseeview --no-color --diff %s --offset 0 --length 64 %s > %s",
             img, img2, out);
    EXPECT(run_cmd(cmd) == 0);
    EXPECT(slurp(out, text, sizeof text) == 0);
    EXPECT(strchr(text, '*') != NULL);
    EXPECT(strstr(text, "!") != NULL);

    /* Wear heatmap from the sidecar.  Slot A and B each took a few pages. */
    snprintf(cmd, sizeof cmd,
             "./pseeview --wear --no-color --offset 0 --length 0 %s > %s",
             img, out);
    /* length 0 means whole file; wear prints first, then the dump.
     * Restrict dump with -n 16 so the output stays small. */
    snprintf(cmd, sizeof cmd,
             "./pseeview --wear --no-color -n 16 %s > %s", img, out);
    EXPECT(run_cmd(cmd) == 0);
    EXPECT(slurp(out, text, sizeof text) == 0);
    EXPECT(strstr(text, "Per-page write counts") != NULL);
    /* At least one non-zero page count should appear (right-aligned). */
    EXPECT(strstr(text, "    1") != NULL || strstr(text, "    2") != NULL);

    unlink(img);
    unlink(img2);
    unlink(out);
    {
        char meta[140];
        snprintf(meta, sizeof meta, "%s.meta", img);
        unlink(meta);
    }

    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_pseeview: all tests passed\n");
    return 0;
}
