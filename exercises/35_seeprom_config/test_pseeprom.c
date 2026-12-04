#define _POSIX_C_SOURCE 200809L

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

static void make_path(char *buf, size_t n, const char *name)
{
    snprintf(buf, n, "/tmp/pseeprom-%d-%s", (int)getpid(), name);
}

static void test_erased_and_persist(void)
{
    char path[128];
    Pseeprom *ee;
    uint8_t b;
    uint16_t i;
    const uint8_t msg[] = "hello";
    uint8_t out[6];

    make_path(path, sizeof path, "persist.bin");
    unlink(path);
    unlink("/tmp/gone"); /* silence unused worries */

    {
        char meta[140];
        snprintf(meta, sizeof meta, "%s.meta", path);
        unlink(meta);
        ee = pseeprom_open(path, NULL);
        EXPECT(ee != NULL);
        for (i = 0; i < 256; i++) {
            EXPECT(eeprom_read(ee, i, &b, 1) == 0);
            EXPECT(b == 0xFF);
        }
        EXPECT(eeprom_write(ee, 0x10, msg, 5) == 0);
        pseeprom_close(ee);

        ee = pseeprom_open(path, NULL);
        EXPECT(ee != NULL);
        memset(out, 0, sizeof out);
        EXPECT(eeprom_read(ee, 0x10, out, 5) == 0);
        EXPECT(memcmp(out, msg, 5) == 0);
        pseeprom_close(ee);
        unlink(path);
        unlink(meta);
    }
}

static void test_page_wrap(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t data[8];
    uint8_t page[64];
    int i;

    EXPECT(ee != NULL);
    /* Fill page 0 with a known pattern first. */
    for (i = 0; i < 64; i++)
        data[0] = (uint8_t)i; /* dummy to keep compiler quiet */
    {
        uint8_t pat[64];
        for (i = 0; i < 64; i++)
            pat[i] = (uint8_t)i;
        EXPECT(eeprom_write(ee, 0, pat, 64) == 0);
    }

    /* Start at offset 60 in page 0 and write 8 bytes.  The last four
     * must wrap to addresses 0..3, leaving 4..59 untouched. */
    for (i = 0; i < 8; i++)
        data[i] = (uint8_t)(0xA0 + i);
    EXPECT(pseeprom_page_write(ee, 60, data, 8) == 0);
    /* write_cycle_ms == 0 commits immediately */

    EXPECT(eeprom_read(ee, 0, page, 64) == 0);
    EXPECT(page[60] == 0xA0);
    EXPECT(page[61] == 0xA1);
    EXPECT(page[62] == 0xA2);
    EXPECT(page[63] == 0xA3);
    EXPECT(page[0]  == 0xA4);
    EXPECT(page[1]  == 0xA5);
    EXPECT(page[2]  == 0xA6);
    EXPECT(page[3]  == 0xA7);
    EXPECT(page[4]  == 4);    /* untouched */
    EXPECT(page[59] == 59);
    pseeprom_close(ee);
}

static void test_ack_poll(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 5, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t v = 0x42, r = 0;

    EXPECT(ee != NULL);
    EXPECT(pseeprom_ack_poll(ee) == true);
    EXPECT(pseeprom_page_write(ee, 0, &v, 1) == 0);
    EXPECT(pseeprom_is_busy(ee) == true);
    EXPECT(pseeprom_ack_poll(ee) == false);
    EXPECT(eeprom_read(ee, 0, &r, 1) == -1); /* NAK while busy */
    pseeprom_tick(ee, 4);
    EXPECT(pseeprom_ack_poll(ee) == false);
    pseeprom_tick(ee, 1);
    EXPECT(pseeprom_ack_poll(ee) == true);
    EXPECT(eeprom_read(ee, 0, &r, 1) == 0);
    EXPECT(r == 0x42);
    pseeprom_close(ee);
}

static void test_split_write_no_wrap(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 5, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t data[16], out[16];
    int i;

    EXPECT(ee != NULL);
    for (i = 0; i < 16; i++)
        data[i] = (uint8_t)(0x70 + i);
    /* Spans the page 0 / page 1 boundary.  eeprom_write must split. */
    EXPECT(eeprom_write(ee, 56, data, 16) == 0);
    EXPECT(eeprom_read(ee, 56, out, 16) == 0);
    EXPECT(memcmp(out, data, 16) == 0);
    /* Page 0 start was not overwritten by wrap. */
    {
        uint8_t b = 0;
        EXPECT(eeprom_read(ee, 0, &b, 1) == 0);
        EXPECT(b == 0xFF);
    }
    pseeprom_close(ee);
}

static void test_endurance(void)
{
    PseepromOpts opts = { .endurance = 2, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t a = 0x11, b = 0x22, c = 0x33, r = 0;

    EXPECT(ee != NULL);
    EXPECT(eeprom_write(ee, 7, &a, 1) == 0);
    EXPECT(eeprom_write(ee, 7, &b, 1) == 0);
    EXPECT(pseeprom_byte_writes(ee, 7) == 2);
    EXPECT(eeprom_read(ee, 7, &r, 1) == 0);
    EXPECT(r == 0x22);
    /* Third program exceeds the limit; the new value must not stick. */
    EXPECT(eeprom_write(ee, 7, &c, 1) == 0);
    EXPECT(pseeprom_byte_writes(ee, 7) == 3);
    EXPECT(eeprom_read(ee, 7, &r, 1) == 0);
    EXPECT(r == 0x22);
    pseeprom_close(ee);
}

static void test_power_loss_partial(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 5, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t first[8], second[8], out[8];
    int i;

    EXPECT(ee != NULL);
    for (i = 0; i < 8; i++)
        first[i] = (uint8_t)(0x10 + i);
    EXPECT(eeprom_write(ee, 0, first, 8) == 0);

    for (i = 0; i < 8; i++)
        second[i] = (uint8_t)(0x80 + i);
    pseeprom_inject_power_loss(ee, 3);
    EXPECT(pseeprom_page_write(ee, 0, second, 8) == 0);
    EXPECT(pseeprom_is_busy(ee));
    pseeprom_flush(ee);

    EXPECT(eeprom_read(ee, 0, out, 8) == 0);
    EXPECT(out[0] == 0x80);
    EXPECT(out[1] == 0x81);
    EXPECT(out[2] == 0x82);
    EXPECT(out[3] == 0x13); /* old */
    EXPECT(out[7] == 0x17);
    pseeprom_close(ee);
}

static void test_bit_flips(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 99 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t before[64], after[64];
    int diffs = 0, i;

    EXPECT(ee != NULL);
    memcpy(before, pseeprom_image(ee), 64);
    pseeprom_flip_bits(ee, 8);
    memcpy(after, pseeprom_image(ee), 64);
    /* flips are anywhere in the 32 KiB image; just check the call works
     * and that a targeted inject-on-commit flips programmed bytes. */
    pseeprom_close(ee);

    ee = pseeprom_open(NULL, &opts);
    EXPECT(ee != NULL);
    memset(before, 0x00, 64);
    EXPECT(eeprom_write(ee, 0, before, 64) == 0);
    pseeprom_inject_bit_flips(ee, 4);
    EXPECT(eeprom_write(ee, 0, before, 64) == 0);
    memcpy(after, pseeprom_image(ee), 64);
    for (i = 0; i < 64; i++)
        if (after[i] != 0)
            diffs++;
    EXPECT(diffs >= 1);
    EXPECT(diffs <= 4);
    (void)before;
    pseeprom_close(ee);
}

int main(void)
{
    test_erased_and_persist();
    test_page_wrap();
    test_ack_poll();
    test_split_write_no_wrap();
    test_endurance();
    test_power_loss_partial();
    test_bit_flips();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_pseeprom: all tests passed\n");
    return 0;
}
