#include "config.h"
#include "pseeprom.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define EXPECT(cond)                                                           \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            failures++;                                                        \
        }                                                                      \
    } while (0)

static void test_crc_vector(void)
{
    const char *s = "123456789";
    EXPECT(crc32_ieee(s, 9) == 0xCBF43926u);
}

static void test_save_load(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    Config in, out;
    ConfigSlotInfo a, b;

    EXPECT(ee != NULL);
    config_defaults(&in);
    EXPECT(config_load(ee, &out) == -1); /* blank EEPROM */
    EXPECT(config_save(ee, &in) == 0);
    memset(&out, 0, sizeof out);
    EXPECT(config_load(ee, &out) == 0);
    EXPECT(strcmp(out.hostname, "node.example.com") == 0);
    EXPECT(out.net.port == 8080);
    EXPECT(out.net.ipv4 == in.net.ipv4);
    EXPECT(out.log_level == LOG_INFO);
    EXPECT(out.baud == 115200);
    EXPECT(out.sample_ms == 100);

    EXPECT(config_inspect(ee, CONFIG_SLOT_A, &a) == 0);
    EXPECT(config_inspect(ee, CONFIG_SLOT_B, &b) == 0);
    EXPECT(a.valid == 1);
    EXPECT(b.valid == 0);
    EXPECT(a.seq == 1);

    memcpy(in.hostname, "gateway.example.com", 20);
    in.net.port = 443;
    EXPECT(config_save(ee, &in) == 0);
    EXPECT(config_inspect(ee, CONFIG_SLOT_A, &a) == 0);
    EXPECT(config_inspect(ee, CONFIG_SLOT_B, &b) == 0);
    EXPECT(a.valid == 1);
    EXPECT(b.valid == 1);
    EXPECT(b.seq == 2);
    EXPECT(config_load(ee, &out) == 0);
    EXPECT(strcmp(out.hostname, "gateway.example.com") == 0);
    EXPECT(out.net.port == 443);
    pseeprom_close(ee);
}

static void test_ab_survives_power_loss(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 5, .seed = 7 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    Config first, second, loaded;
    ConfigSlotInfo a, b;

    EXPECT(ee != NULL);
    config_defaults(&first);
    memcpy(first.hostname, "alpha.example.com", 18);
    first.net.port = 1000;
    EXPECT(config_save(ee, &first) == 0);

    config_defaults(&second);
    memcpy(second.hostname, "bravo.example.com", 18);
    second.net.port = 2000;

    /* config_save writes the inactive slot (B) as a multi-page program
     * via eeprom_write, which flushes each page.  Arming power-loss
     * interrupts the first page of that write; read-back verify fails
     * and slot A must still load. */
    pseeprom_inject_power_loss(ee, 8);
    EXPECT(config_save(ee, &second) == -1);

    EXPECT(config_inspect(ee, CONFIG_SLOT_A, &a) == 0);
    EXPECT(config_inspect(ee, CONFIG_SLOT_B, &b) == 0);
    EXPECT(a.valid == 1);
    EXPECT(b.valid == 0);

    memset(&loaded, 0, sizeof loaded);
    EXPECT(config_load(ee, &loaded) == 0);
    EXPECT(strcmp(loaded.hostname, "alpha.example.com") == 0);
    EXPECT(loaded.net.port == 1000);

    /* A later clean save must succeed and become the active slot. */
    EXPECT(config_save(ee, &second) == 0);
    EXPECT(config_load(ee, &loaded) == 0);
    EXPECT(strcmp(loaded.hostname, "bravo.example.com") == 0);
    EXPECT(loaded.net.port == 2000);
    pseeprom_close(ee);
}

static void test_v1_migration(void)
{
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee = pseeprom_open(NULL, &opts);
    uint8_t buf[CONFIG_SLOT_SIZE];
    Config c;
    size_t payload, total;
    uint32_t crc;

    EXPECT(ee != NULL);
    memset(buf, 0xFF, sizeof buf);
    config_defaults(&c);
    memcpy(c.hostname, "legacy.example.com", 19);
    c.sample_ms = 0; /* not in v1 */
    payload = config_pack(&c, CONFIG_VERSION_V1, buf + CONFIG_HDR_SIZE,
                          sizeof buf - CONFIG_HDR_SIZE - 4);
    EXPECT(payload == CONFIG_PAYLOAD_V1);
    /* pack_le helpers are in config.c; write a v1 header here. */
    buf[0] = 0x43; buf[1] = 0x46; buf[2] = 0x47; buf[3] = 0x31;
    buf[4] = 1; buf[5] = 0;                 /* version 1 */
    buf[6] = (uint8_t)payload; buf[7] = 0;  /* length */
    buf[8] = 1; buf[9] = 0; buf[10] = 0; buf[11] = 0; /* seq 1 */
    total = CONFIG_HDR_SIZE + payload;
    crc = crc32_ieee(buf, total);
    buf[total + 0] = (uint8_t)crc;
    buf[total + 1] = (uint8_t)(crc >> 8);
    buf[total + 2] = (uint8_t)(crc >> 16);
    buf[total + 3] = (uint8_t)(crc >> 24);
    EXPECT(eeprom_write(ee, CONFIG_SLOT_A, buf, total + 4) == 0);

    memset(&c, 0, sizeof c);
    EXPECT(config_load(ee, &c) == 0);
    EXPECT(strcmp(c.hostname, "legacy.example.com") == 0);
    EXPECT(c.sample_ms == 100); /* filled in from the v2 default */

    /* Saving writes a v2 record into the other slot. */
    EXPECT(config_save(ee, &c) == 0);
    {
        ConfigSlotInfo b;
        EXPECT(config_inspect(ee, CONFIG_SLOT_B, &b) == 0);
        EXPECT(b.valid == 1);
        EXPECT(b.version == CONFIG_VERSION);
        EXPECT(b.length == CONFIG_PAYLOAD_V2);
    }
    pseeprom_close(ee);
}

int main(void)
{
    test_crc_vector();
    test_save_load();
    test_ab_survives_power_loss();
    test_v1_migration();
    if (failures) {
        fprintf(stderr, "%d failure(s)\n", failures);
        return 1;
    }
    printf("test_config: all tests passed\n");
    return 0;
}
