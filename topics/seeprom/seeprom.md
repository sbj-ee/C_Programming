# Serial EEPROM configuration

How to persist a C struct in a serial EEPROM (a 24LCxx I2C or 25xx SPI
part) so the record survives a power cut mid-write. Exercise 35 is a
host-side 24LC256 emulator, a versioned A/B config layer, and
`pseeview`, a hexdump-style image viewer. This sheet is the reference;
the brief in the Drive Research folder walks through the same material
at more length.

The runtime struct is *not* the EEPROM image. Keep the struct naturally
aligned, and write a defined little-endian byte layout field by field.

## Config struct

Use fixed-width types, nested structs, fixed arrays (never pointers),
and enums for discrete states.

```c
#include <stdint.h>

typedef enum { LOG_ERROR = 0, LOG_WARN, LOG_INFO, LOG_DEBUG } LogLevel;

typedef struct {
    uint32_t ipv4;     /* host integer in RAM; little-endian on disk */
    uint16_t port;
} NetConfig;

typedef struct {
    char      hostname[32];
    NetConfig net;
    LogLevel  log_level;
    uint32_t  baud;
    uint16_t  sample_ms;   /* added in version 2 */
} Config;
```

## Layout, packing, and `_Static_assert`

The compiler inserts padding so each member is naturally aligned.
`sizeof` is often larger than the sum of the field sizes.  Use
`offsetof` from `<stddef.h>` to inspect the layout; reorder
largest-first to shrink it.  `__attribute__((packed))` removes padding
but makes member addresses unaligned — a HardFault on Cortex-M0+
(RP2040) and a portability hazard everywhere else.  Prefer an explicit
pack/unpack pair over memcpy of a packed struct.  Lock the size you
care about:

```c
_Static_assert(sizeof(Packed) == 6, "packed header must be 6 bytes");
```

## On-disk record

```
offset 0   magic    u32   "CFG1" (0x31474643)
offset 4   version  u16
offset 6   length   u16   payload bytes only
offset 8   seq      u32   monotonic slot sequence
offset 12  payload  length bytes
offset 12+length  crc32 u32   ISO 3309 / IEEE 802.3 over [0, 12+length)
```

A blank 24LCxx reads as `0xFF`.  Magic plus CRC rejects that.  The CRC
used in exercise 35 is zlib/Ethernet (`0xEDB88320`, reflected, init and
xor-out `0xFFFFFFFF`).  Test vector: `CRC32("123456789") == 0xCBF43926`.

On a version bump, keep old fields stable, append new ones, and fill
defaults when `version` or `length` is older.  Exercise 35 migrates a
v1 payload (48 bytes) to v2 (52 bytes, `sample_ms` default 100) on
load; the next save writes v2 into the other slot.

## Serialise, do not `memcpy`

Padding and host endianness must not become part of the image or the
CRC.  ESP32 and RP2040 are little-endian, as is typical Linux, but a
host tool or a future core should still see a defined layout:

```c
static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}
```

## EEPROM realities (24LC256 / 25LC256)

| Item        | Typical value                                      |
|-------------|----------------------------------------------------|
| Density     | 256 Kbit, 32,768 bytes                             |
| Page size   | 64 bytes                                           |
| Write cycle | 5 ms max (`t_WC`)                                  |
| Busy poll   | I2C: ACK polling (NAK while busy). SPI: WIP bit    |
| Endurance   | 1,000,000 erase/write cycles per cell              |
| Erased      | `0xFF`                                             |

A page write that runs off the end of the current page wraps *inside
that page*, not onto the next one.  A correct `eeprom_write` splits at
the page boundary.  During `t_WC` the part does not acknowledge; poll,
do not just `sleep(5)`.  A power cut mid-cycle can leave a page
partially programmed — that is why one copy of the config is not
enough.

## A/B slots

Two complete records at fixed addresses (exercise 35: slot A at
`0x0000`, slot B at `0x0100`, 256 bytes each):

- `config_load` reads both, drops a bad magic or CRC, and keeps the
  valid slot with the larger `seq`.
- `config_save` writes the *inactive* slot with `seq + 1` and
  read-back verifies.
- A mid-write power cut leaves the previous slot intact.

Save only when the record changed.  For data you write often, use a
ring of slots and inspect wear with `pseeview --wear`.

## Driver API

```c
int eeprom_read(Pseeprom *ee, uint16_t addr, void *dst, size_t len);
int eeprom_write(Pseeprom *ee, uint16_t addr, const void *src, size_t len);
int config_load(Pseeprom *ee, Config *out);
int config_save(Pseeprom *ee, const Config *in);
```

On the microcontroller those `eeprom_*` functions call the I2C or SPI
driver.  On the host they call the `pseeprom` emulator (32 KiB
file-backed image, 64-byte pages, ACK poll, endurance counters, power-
loss and bit-flip injection).  `pseeview` dumps the image in
`hexdump -C` form, with page marks, collapsed `0xFF` runs, colour,
`--diff`, and `--wear`.

See exercise 35 for the implementation and the tests (`make test` in
`exercises/35_seeprom_config`).

## Practice

1. *Layout audit.* Define a five-field header of your own as Loose,
   Packed, and Tight forms.  Print `sizeof` / `offsetof` for every
   field and lock the sizes with `_Static_assert`.  Do not pass a
   packed member address to a function that expects an aligned
   `uint32_t *`.  `layout.c` in exercise 35 is a starting point.

2. *CRC-16 swap.* Replace the CRC-32 with CRC-16-CCITT (poly `0x1021`,
   typical init `0xFFFF`).  Document the parameterisation you chose,
   update pack/unpack, and add a test vector.  Show with `pseeview`
   that the CRC field moved and shrank.

3. *Observe wrap, then fix it.* Temporarily change `eeprom_write` so a
   multi-page payload is issued as one `pseeprom_page_write`.  Use
   `pseeview --diff` against a correctly split write to show the wrap
   damage at the start of the page.  Restore the split and add a test
   that a 16-byte write starting at offset 56 does not touch address 0.

4. *A/B under fault.* Using the existing injector, write a test that
   power-fails the *second* page of a slot write — not just the first
   — and still loads the previous slot.  Then confirm a clean retry
   updates the image.

5. *v3 migration plus a wear ring.* Add a v3 field (a feature-flag
   word is enough).  Load a v2 image, fill the default, and save as
   v3.  Then replace the two-slot scheme with a ring of eight slots
   and use `pseeview --wear` to show that repeated saves walk the ring
   rather than hammering pages 0 and 4.
