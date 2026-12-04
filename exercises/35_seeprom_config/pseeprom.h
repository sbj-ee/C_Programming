#ifndef PSEEPROM_H
#define PSEEPROM_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

/*
 * Host-side emulator of a Microchip 24LC256-class I2C serial EEPROM:
 * 32,768 bytes, 64-byte pages, erased state 0xFF, 5 ms write cycle.
 *
 * The image file is a raw 32 KiB dump (created as 0xFF).  A sidecar
 * "<path>.meta" holds per-byte and per-page write counters.
 */

#define PSEEPROM_SIZE       32768u
#define PSEEPROM_PAGE_SIZE  64u
#define PSEEPROM_PAGE_COUNT (PSEEPROM_SIZE / PSEEPROM_PAGE_SIZE)
#define PSEEPROM_TWC_MS     5u
#define PSEEPROM_ENDURANCE  1000000u

#define PSEEPROM_META_MAGIC 0x314D5350u  /* "PSM1" little-endian */

typedef struct Pseeprom Pseeprom;

typedef struct {
    uint32_t endurance;      /* 0 = unlimited; default 1,000,000 */
    uint32_t write_cycle_ms; /* busy window after a page program; default 5 */
    uint32_t seed;           /* PRNG seed for fault injection */
} PseepromOpts;

/* Open or create a file-backed image.  path == NULL means RAM-only. */
Pseeprom *pseeprom_open(const char *path, const PseepromOpts *opts);
void      pseeprom_close(Pseeprom *ee);

/* Advance simulated time.  A pending page program commits when the
 * write-cycle window elapses. */
void pseeprom_tick(Pseeprom *ee, uint32_t ms);

/* I2C-style ACK poll: true = ACK (ready), false = NAK (busy). */
bool pseeprom_ack_poll(Pseeprom *ee);
bool pseeprom_is_busy(const Pseeprom *ee);

/*
 * Hardware-abstracted API used by config_load / config_save.
 * eeprom_write splits at page boundaries (a correct driver never
 * relies on the chip's wraparound) and waits out each write cycle.
 * eeprom_read fails with -1 if the device is busy.
 */
int eeprom_read(Pseeprom *ee, uint16_t addr, void *dst, size_t len);
int eeprom_write(Pseeprom *ee, uint16_t addr, const void *src, size_t len);

/*
 * Raw chip page-program: at most one page latch (64 bytes).  If the
 * payload runs off the end of the page, the address wraps *within
 * that page*, exactly like a 24LCxx.  Starts a write cycle; data is
 * not committed until the window elapses (or eeprom_write waits).
 */
int pseeprom_page_write(Pseeprom *ee, uint16_t addr, const void *src, size_t len);

/* Force-commit any pending write (same as ticking out the remainder). */
void pseeprom_flush(Pseeprom *ee);

/* Fault injection.  The next committing page program keeps only the
 * first keep_bytes of the latch, in load order (0 means half).  The
 * rest of the page is left at its old value — a power loss mid-write. */
void pseeprom_inject_power_loss(Pseeprom *ee, size_t keep_bytes);

/* Flip n_flips random bits in the array immediately. */
void pseeprom_flip_bits(Pseeprom *ee, uint32_t n_flips);

/* After the next commit, flip n_flips random bits in the programmed bytes. */
void pseeprom_inject_bit_flips(Pseeprom *ee, uint32_t n_flips);

uint32_t       pseeprom_byte_writes(const Pseeprom *ee, uint16_t addr);
uint32_t       pseeprom_page_writes(const Pseeprom *ee, uint16_t page);
const uint8_t *pseeprom_image(const Pseeprom *ee);
const uint32_t *pseeprom_byte_write_counts(const Pseeprom *ee);
const uint32_t *pseeprom_page_write_counts(const Pseeprom *ee);

/* Persist image + counters now.  Called automatically on close and
 * after every committed program. */
int pseeprom_sync(Pseeprom *ee);

#endif /* PSEEPROM_H */
