#include "config.h"

#include <string.h>

uint32_t crc32_ieee(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    int b;

    for (i = 0; i < len; i++) {
        crc ^= p[i];
        for (b = 0; b < 8; b++)
            crc = (crc & 1u) ? (crc >> 1) ^ 0xEDB88320u : (crc >> 1);
    }
    return crc ^ 0xFFFFFFFFu;
}

static void put_le16(uint8_t *p, uint16_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint16_t get_le16(const uint8_t *p)
{
    return (uint16_t)p[0] | ((uint16_t)p[1] << 8);
}

static uint32_t get_le32(const uint8_t *p)
{
    return (uint32_t)p[0]
         | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16)
         | ((uint32_t)p[3] << 24);
}

void config_defaults(Config *out)
{
    memset(out, 0, sizeof *out);
    memcpy(out->hostname, "node.example.com", 17);
    out->net.ipv4    = (192u << 24) | (168u << 16) | (1u << 8) | 10u;
    out->net.port    = 8080;
    out->log_level   = LOG_INFO;
    out->baud        = 115200;
    out->sample_ms   = 100;
}

size_t config_pack(const Config *in, uint16_t version, uint8_t *out, size_t cap)
{
    size_t need = (version <= CONFIG_VERSION_V1) ? CONFIG_PAYLOAD_V1
                                                 : CONFIG_PAYLOAD_V2;
    if (!in || !out || cap < need)
        return 0;

    memset(out, 0, need);
    memcpy(out, in->hostname, sizeof in->hostname);
    put_le32(out + 32, in->net.ipv4);
    put_le16(out + 36, in->net.port);
    put_le16(out + 38, 0);                  /* reserved */
    out[40] = (uint8_t)in->log_level;
    out[41] = 0;
    put_le16(out + 42, 0);                  /* reserved */
    put_le32(out + 44, in->baud);
    if (need >= CONFIG_PAYLOAD_V2) {
        put_le16(out + 48, in->sample_ms);
        put_le16(out + 50, 0);
    }
    return need;
}

int config_unpack(Config *out, uint16_t version, const uint8_t *in, size_t len)
{
    size_t need = (version <= CONFIG_VERSION_V1) ? CONFIG_PAYLOAD_V1
                                                 : CONFIG_PAYLOAD_V2;
    if (!out || !in || len < need)
        return -1;

    memset(out, 0, sizeof *out);
    memcpy(out->hostname, in, sizeof out->hostname);
    out->hostname[sizeof out->hostname - 1] = '\0';
    out->net.ipv4  = get_le32(in + 32);
    out->net.port  = get_le16(in + 36);
    out->log_level = (LogLevel)in[40];
    out->baud      = get_le32(in + 44);
    if (version >= 2 && len >= CONFIG_PAYLOAD_V2)
        out->sample_ms = get_le16(in + 48);
    else
        out->sample_ms = 100; /* v1 → v2 default */
    return 0;
}

static int parse_slot(const uint8_t *buf, size_t n, ConfigSlotInfo *info)
{
    uint16_t length;
    uint32_t crc, got;
    size_t crc_off;

    memset(info, 0, sizeof *info);
    if (n < CONFIG_HDR_SIZE + 4)
        return -1;

    info->magic   = get_le32(buf + 0);
    info->version = get_le16(buf + 4);
    info->length  = get_le16(buf + 6);
    info->seq     = get_le32(buf + 8);
    length        = info->length;
    crc_off       = (size_t)CONFIG_HDR_SIZE + length;
    if (info->magic != CONFIG_MAGIC)
        return 0;
    if (length > CONFIG_SLOT_SIZE - CONFIG_HDR_SIZE - 4)
        return 0;
    if (crc_off + 4 > n)
        return 0;
    crc = get_le32(buf + crc_off);
    got = crc32_ieee(buf, crc_off);
    info->crc = crc;
    info->valid = (crc == got) ? 1 : 0;
    return 0;
}

int config_inspect(Pseeprom *ee, uint16_t addr, ConfigSlotInfo *info)
{
    uint8_t buf[CONFIG_SLOT_SIZE];

    if (!ee || !info)
        return -1;
    if (eeprom_read(ee, addr, buf, sizeof buf) != 0)
        return -1;
    if (parse_slot(buf, sizeof buf, info) != 0)
        return -1;
    info->addr = addr;
    return 0;
}

static int write_slot(Pseeprom *ee, uint16_t addr, uint32_t seq, const Config *in)
{
    uint8_t buf[CONFIG_SLOT_SIZE];
    uint8_t check[CONFIG_SLOT_SIZE];
    size_t payload, total;
    uint32_t crc;

    memset(buf, 0xFF, sizeof buf);
    payload = config_pack(in, CONFIG_VERSION, buf + CONFIG_HDR_SIZE,
                          sizeof buf - CONFIG_HDR_SIZE - 4);
    if (payload == 0)
        return -1;

    put_le32(buf + 0, CONFIG_MAGIC);
    put_le16(buf + 4, CONFIG_VERSION);
    put_le16(buf + 6, (uint16_t)payload);
    put_le32(buf + 8, seq);
    total = CONFIG_HDR_SIZE + payload;
    crc = crc32_ieee(buf, total);
    put_le32(buf + total, crc);
    total += 4;

    if (eeprom_write(ee, addr, buf, total) != 0)
        return -1;
    if (eeprom_read(ee, addr, check, total) != 0)
        return -1;
    if (memcmp(buf, check, total) != 0)
        return -1;
    return 0;
}

int config_load(Pseeprom *ee, Config *out)
{
    ConfigSlotInfo a, b;
    const ConfigSlotInfo *pick = NULL;
    uint8_t buf[CONFIG_SLOT_SIZE];

    if (!ee || !out)
        return -1;

    if (config_inspect(ee, CONFIG_SLOT_A, &a) != 0 ||
        config_inspect(ee, CONFIG_SLOT_B, &b) != 0)
        return -1;

    if (a.valid && b.valid)
        pick = (a.seq >= b.seq) ? &a : &b;
    else if (a.valid)
        pick = &a;
    else if (b.valid)
        pick = &b;
    else
        return -1;

    if (eeprom_read(ee, pick->addr, buf, sizeof buf) != 0)
        return -1;
    if (config_unpack(out, pick->version, buf + CONFIG_HDR_SIZE, pick->length) != 0)
        return -1;
    return 0;
}

int config_save(Pseeprom *ee, const Config *in)
{
    ConfigSlotInfo a, b;
    uint16_t dest;
    uint32_t seq;

    if (!ee || !in)
        return -1;
    if (config_inspect(ee, CONFIG_SLOT_A, &a) != 0 ||
        config_inspect(ee, CONFIG_SLOT_B, &b) != 0)
        return -1;

    if (a.valid && b.valid) {
        if (a.seq >= b.seq) {
            dest = CONFIG_SLOT_B;
            seq  = a.seq + 1u;
        } else {
            dest = CONFIG_SLOT_A;
            seq  = b.seq + 1u;
        }
    } else if (a.valid) {
        dest = CONFIG_SLOT_B;
        seq  = a.seq + 1u;
    } else if (b.valid) {
        dest = CONFIG_SLOT_A;
        seq  = b.seq + 1u;
    } else {
        dest = CONFIG_SLOT_A;
        seq  = 1u;
    }
    return write_slot(ee, dest, seq, in);
}
