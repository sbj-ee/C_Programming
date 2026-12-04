#ifndef CONFIG_H
#define CONFIG_H

#include <stddef.h>
#include <stdint.h>

#include "pseeprom.h"

/*
 * Versioned device configuration, stored in two A/B slots for
 * power-fail safety.  The on-disk layout is little-endian and is
 * written field-by-field — never by memcpy of a C struct.
 *
 *   offset 0   magic    u32   "CFG1" (0x31474643)
 *   offset 4   version  u16
 *   offset 6   length   u16   payload bytes only
 *   offset 8   seq      u32   monotonic slot sequence
 *   offset 12  payload  length bytes
 *   offset 12+length  crc32 u32  (ISO 3309 / IEEE 802.3, of bytes [0, 12+length))
 */

#define CONFIG_MAGIC      0x31474643u
#define CONFIG_VERSION    2
#define CONFIG_VERSION_V1 1

#define CONFIG_SLOT_A     0x0000u
#define CONFIG_SLOT_B     0x0100u
#define CONFIG_SLOT_SIZE  256u

#define CONFIG_HDR_SIZE   12u
#define CONFIG_PAYLOAD_V1 48u
#define CONFIG_PAYLOAD_V2 52u

typedef enum {
    LOG_ERROR = 0,
    LOG_WARN  = 1,
    LOG_INFO  = 2,
    LOG_DEBUG = 3
} LogLevel;

typedef struct {
    uint32_t ipv4;   /* host integer in RAM; little-endian on disk */
    uint16_t port;
} NetConfig;

typedef struct {
    char      hostname[32];
    NetConfig net;
    LogLevel  log_level;
    uint32_t  baud;
    uint16_t  sample_ms; /* added in version 2 */
} Config;

/* On-disk header, decoded to host integers. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t length;
    uint32_t seq;
    uint32_t crc;
    int      valid;
    uint16_t addr;
} ConfigSlotInfo;

uint32_t crc32_ieee(const void *data, size_t len);

void config_defaults(Config *out);

/* Serialize / deserialize the payload (not the header) to little-endian
 * bytes.  Returns the number of bytes written, or 0 on error. */
size_t config_pack(const Config *in, uint16_t version, uint8_t *out, size_t cap);
int    config_unpack(Config *out, uint16_t version, const uint8_t *in, size_t len);

int config_load(Pseeprom *ee, Config *out);
int config_save(Pseeprom *ee, const Config *in);

/* Inspect one slot.  valid is set if magic, length, and CRC all check out. */
int config_inspect(Pseeprom *ee, uint16_t addr, ConfigSlotInfo *info);

#endif /* CONFIG_H */
