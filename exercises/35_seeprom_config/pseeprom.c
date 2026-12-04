#define _POSIX_C_SOURCE 200809L

#include "pseeprom.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__unix__) || defined(__APPLE__)
#define _PSEEPROM_HAS_FSYNC 1
#include <unistd.h>
#endif

struct Pseeprom {
    uint8_t   mem[PSEEPROM_SIZE];
    uint32_t  byte_writes[PSEEPROM_SIZE];
    uint32_t  page_writes[PSEEPROM_PAGE_COUNT];
    char     *path;
    char     *meta_path;
    uint32_t  endurance;
    uint32_t  twc_ms;
    uint32_t  rng;

    int       busy;
    uint32_t  busy_left;

    uint16_t  latch_page;
    uint8_t   latch[PSEEPROM_PAGE_SIZE];
    uint8_t   load_off[PSEEPROM_PAGE_SIZE];
    size_t    load_count;

    int       power_loss_armed;
    size_t    power_loss_keep;
    uint32_t  pending_flips;
};

static uint32_t rng_next(Pseeprom *ee)
{
    /* xorshift32 — deterministic given the seed */
    uint32_t x = ee->rng ? ee->rng : 0xA341316Cu;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    ee->rng = x;
    return x;
}

static char *meta_name(const char *path)
{
    size_t n = strlen(path);
    char *s = malloc(n + 6);
    if (!s)
        return NULL;
    memcpy(s, path, n);
    memcpy(s + n, ".meta", 6);
    return s;
}

static int write_image(Pseeprom *ee)
{
    FILE *fp;

    if (!ee->path)
        return 0;
    fp = fopen(ee->path, "wb");
    if (!fp)
        return -1;
    if (fwrite(ee->mem, 1, PSEEPROM_SIZE, fp) != PSEEPROM_SIZE) {
        fclose(fp);
        return -1;
    }
    fflush(fp);
#if _PSEEPROM_HAS_FSYNC
    fsync(fileno(fp));
#endif
    if (fclose(fp) != 0)
        return -1;
    return 0;
}

static int write_meta(Pseeprom *ee)
{
    FILE *fp;
    uint32_t hdr[3];

    if (!ee->meta_path)
        return 0;
    fp = fopen(ee->meta_path, "wb");
    if (!fp)
        return -1;
    hdr[0] = PSEEPROM_META_MAGIC;
    hdr[1] = PSEEPROM_SIZE;
    hdr[2] = PSEEPROM_PAGE_COUNT;
    if (fwrite(hdr, sizeof hdr, 1, fp) != 1 ||
        fwrite(ee->byte_writes, sizeof(uint32_t), PSEEPROM_SIZE, fp) != PSEEPROM_SIZE ||
        fwrite(ee->page_writes, sizeof(uint32_t), PSEEPROM_PAGE_COUNT, fp) !=
            PSEEPROM_PAGE_COUNT) {
        fclose(fp);
        return -1;
    }
    fflush(fp);
#if _PSEEPROM_HAS_FSYNC
    fsync(fileno(fp));
#endif
    return fclose(fp) == 0 ? 0 : -1;
}

static int read_meta(Pseeprom *ee)
{
    FILE *fp;
    uint32_t hdr[3];

    if (!ee->meta_path)
        return 0;
    fp = fopen(ee->meta_path, "rb");
    if (!fp)
        return 0; /* first run: counters start at zero */
    if (fread(hdr, sizeof hdr, 1, fp) != 1 ||
        hdr[0] != PSEEPROM_META_MAGIC ||
        hdr[1] != PSEEPROM_SIZE ||
        hdr[2] != PSEEPROM_PAGE_COUNT ||
        fread(ee->byte_writes, sizeof(uint32_t), PSEEPROM_SIZE, fp) != PSEEPROM_SIZE ||
        fread(ee->page_writes, sizeof(uint32_t), PSEEPROM_PAGE_COUNT, fp) !=
            PSEEPROM_PAGE_COUNT) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    return 0;
}

static void commit_pending(Pseeprom *ee)
{
    size_t i, ncommit;
    uint16_t base;

    if (!ee->busy)
        return;

    base = (uint16_t)(ee->latch_page * PSEEPROM_PAGE_SIZE);
    ncommit = ee->load_count;
    if (ee->power_loss_armed) {
        size_t keep = ee->power_loss_keep;
        if (keep == 0)
            keep = ee->load_count / 2;
        if (keep > ncommit)
            keep = ncommit;
        ncommit = keep;
        ee->power_loss_armed = 0;
        ee->power_loss_keep = 0;
    }

    for (i = 0; i < ncommit; i++) {
        uint16_t addr = (uint16_t)(base + ee->load_off[i]);
        uint32_t *cnt = &ee->byte_writes[addr];
        if (*cnt < UINT32_MAX)
            (*cnt)++;
        if (ee->endurance != 0 && *cnt > ee->endurance) {
            /* Worn cell: the new value does not stick. */
            continue;
        }
        ee->mem[addr] = ee->latch[ee->load_off[i]];
    }

    if (ee->page_writes[ee->latch_page] < UINT32_MAX)
        ee->page_writes[ee->latch_page]++;

    if (ee->pending_flips) {
        uint32_t f;
        for (f = 0; f < ee->pending_flips && ncommit > 0; f++) {
            size_t pick = (size_t)(rng_next(ee) % (uint32_t)ncommit);
            uint16_t addr = (uint16_t)(base + ee->load_off[pick]);
            uint8_t bit = (uint8_t)(rng_next(ee) & 7u);
            ee->mem[addr] ^= (uint8_t)(1u << bit);
        }
        ee->pending_flips = 0;
    }

    ee->busy = 0;
    ee->busy_left = 0;
    ee->load_count = 0;
    memset(ee->latch, 0, sizeof ee->latch);
    memset(ee->load_off, 0, sizeof ee->load_off);
    pseeprom_sync(ee);
}

int pseeprom_sync(Pseeprom *ee)
{
    if (!ee)
        return -1;
    if (write_image(ee) != 0)
        return -1;
    if (write_meta(ee) != 0)
        return -1;
    return 0;
}

Pseeprom *pseeprom_open(const char *path, const PseepromOpts *opts)
{
    Pseeprom *ee = calloc(1, sizeof *ee);
    FILE *fp;

    if (!ee)
        return NULL;

    memset(ee->mem, 0xFF, sizeof ee->mem);
    ee->endurance = PSEEPROM_ENDURANCE;
    ee->twc_ms = PSEEPROM_TWC_MS;
    ee->rng = 0xA341316Cu;
    if (opts) {
        ee->endurance = opts->endurance; /* 0 = unlimited */
        ee->twc_ms = opts->write_cycle_ms; /* 0 = commit immediately */
        if (opts->seed)
            ee->rng = opts->seed;
    }

    if (path) {
        ee->path = malloc(strlen(path) + 1);
        if (!ee->path) {
            free(ee);
            return NULL;
        }
        memcpy(ee->path, path, strlen(path) + 1);
        ee->meta_path = meta_name(path);
        if (!ee->meta_path) {
            free(ee->path);
            free(ee);
            return NULL;
        }
        fp = fopen(path, "rb");
        if (fp) {
            size_t n = fread(ee->mem, 1, PSEEPROM_SIZE, fp);
            fclose(fp);
            if (n != PSEEPROM_SIZE) {
                /* Undersize or empty file: treat unread tail as erased. */
                if (n < PSEEPROM_SIZE)
                    memset(ee->mem + n, 0xFF, PSEEPROM_SIZE - n);
            }
            if (read_meta(ee) != 0) {
                pseeprom_close(ee);
                return NULL;
            }
        } else if (write_image(ee) != 0) {
            pseeprom_close(ee);
            return NULL;
        }
    }
    return ee;
}

void pseeprom_close(Pseeprom *ee)
{
    if (!ee)
        return;
    if (ee->busy)
        commit_pending(ee);
    else
        pseeprom_sync(ee);
    free(ee->path);
    free(ee->meta_path);
    free(ee);
}

void pseeprom_tick(Pseeprom *ee, uint32_t ms)
{
    if (!ee || !ee->busy)
        return;
    if (ms >= ee->busy_left)
        commit_pending(ee);
    else
        ee->busy_left -= ms;
}

void pseeprom_flush(Pseeprom *ee)
{
    if (ee)
        commit_pending(ee);
}

bool pseeprom_is_busy(const Pseeprom *ee)
{
    return ee && ee->busy;
}

bool pseeprom_ack_poll(Pseeprom *ee)
{
    if (!ee)
        return false;
    return !ee->busy;
}

int pseeprom_page_write(Pseeprom *ee, uint16_t addr, const void *src, size_t len)
{
    const uint8_t *p = src;
    size_t i;
    uint16_t page, off;

    if (!ee || !src)
        return -1;
    if (ee->busy)
        return -1;
    if ((uint32_t)addr >= PSEEPROM_SIZE)
        return -1;
    if (len == 0)
        return 0;

    page = (uint16_t)(addr / PSEEPROM_PAGE_SIZE);
    off  = (uint16_t)(addr % PSEEPROM_PAGE_SIZE);

    ee->latch_page = page;
    ee->load_count = 0;
    memset(ee->latch, 0, sizeof ee->latch);

    /* More than 64 data bytes wrap the latch and overwrite earlier loads,
     * matching the 24LC256 page-write buffer behaviour. */
    for (i = 0; i < len; i++) {
        uint16_t lo = (uint16_t)((off + i) % PSEEPROM_PAGE_SIZE);
        size_t k, found;

        ee->latch[lo] = p[i];
        found = 0;
        for (k = 0; k < ee->load_count; k++) {
            if (ee->load_off[k] == (uint8_t)lo) {
                /* Re-load of the same offset: keep original load-order slot
                 * (the cell is still programmed once). */
                found = 1;
                break;
            }
        }
        if (!found && ee->load_count < PSEEPROM_PAGE_SIZE)
            ee->load_off[ee->load_count++] = (uint8_t)lo;
    }

    ee->busy = 1;
    ee->busy_left = ee->twc_ms;
    if (ee->twc_ms == 0)
        commit_pending(ee);
    return 0;
}

int eeprom_read(Pseeprom *ee, uint16_t addr, void *dst, size_t len)
{
    uint8_t *out = dst;
    size_t i;

    if (!ee || !dst)
        return -1;
    if (ee->busy)
        return -1;
    if ((uint32_t)addr >= PSEEPROM_SIZE)
        return -1;

    /* Sequential read wraps at the end of the array, like the 24LC256. */
    for (i = 0; i < len; i++) {
        uint16_t a = (uint16_t)((addr + i) % PSEEPROM_SIZE);
        out[i] = ee->mem[a];
    }
    return 0;
}

int eeprom_write(Pseeprom *ee, uint16_t addr, const void *src, size_t len)
{
    const uint8_t *p = src;

    if (!ee || !src)
        return -1;
    if ((uint32_t)addr >= PSEEPROM_SIZE)
        return -1;
    if ((uint32_t)addr + len > PSEEPROM_SIZE)
        return -1;

    while (len > 0) {
        size_t room, chunk;

        if (ee->busy)
            pseeprom_flush(ee);

        room = PSEEPROM_PAGE_SIZE - (addr % PSEEPROM_PAGE_SIZE);
        chunk = len < room ? len : room;
        if (pseeprom_page_write(ee, addr, p, chunk) != 0)
            return -1;
        /* A blocking driver ACK-polls until the write cycle ends. */
        pseeprom_flush(ee);

        addr = (uint16_t)(addr + chunk);
        p += chunk;
        len -= chunk;
    }
    return 0;
}

void pseeprom_inject_power_loss(Pseeprom *ee, size_t keep_bytes)
{
    if (!ee)
        return;
    ee->power_loss_armed = 1;
    ee->power_loss_keep = keep_bytes;
}

void pseeprom_flip_bits(Pseeprom *ee, uint32_t n_flips)
{
    uint32_t i;
    if (!ee)
        return;
    for (i = 0; i < n_flips; i++) {
        uint16_t addr = (uint16_t)(rng_next(ee) % PSEEPROM_SIZE);
        uint8_t bit = (uint8_t)(rng_next(ee) & 7u);
        ee->mem[addr] ^= (uint8_t)(1u << bit);
    }
    pseeprom_sync(ee);
}

void pseeprom_inject_bit_flips(Pseeprom *ee, uint32_t n_flips)
{
    if (ee)
        ee->pending_flips = n_flips;
}

uint32_t pseeprom_byte_writes(const Pseeprom *ee, uint16_t addr)
{
    if (!ee || (uint32_t)addr >= PSEEPROM_SIZE)
        return 0;
    return ee->byte_writes[addr];
}

uint32_t pseeprom_page_writes(const Pseeprom *ee, uint16_t page)
{
    if (!ee || (uint32_t)page >= PSEEPROM_PAGE_COUNT)
        return 0;
    return ee->page_writes[page];
}

const uint8_t *pseeprom_image(const Pseeprom *ee)
{
    return ee ? ee->mem : NULL;
}

const uint32_t *pseeprom_byte_write_counts(const Pseeprom *ee)
{
    return ee ? ee->byte_writes : NULL;
}

const uint32_t *pseeprom_page_write_counts(const Pseeprom *ee)
{
    return ee ? ee->page_writes : NULL;
}
