#define _POSIX_C_SOURCE 200809L

#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "pseeprom.h"
#include "config.h"

/*
 * pseeview — hexdump -C style viewer for a pseudo-SEEPROM image.
 *
 *   pseeview [options] image.bin
 *   pseeview [options] --diff old.bin new.bin
 */

#define C_RESET  "\033[0m"
#define C_DIM    "\033[2m"
#define C_BOLD   "\033[1m"
#define C_RED    "\033[31m"
#define C_GREEN  "\033[32m"
#define C_YELLOW "\033[33m"
#define C_MAGENTA "\033[35m"
#define C_CYAN   "\033[36m"
#define C_INV    "\033[7m"
#define C_BGA    "\033[48;5;24m"
#define C_BGB    "\033[48;5;22m"

typedef enum {
    K_NORM = 0,
    K_ERASED,
    K_MAGIC,
    K_VER,
    K_LEN,
    K_SEQ,
    K_CRC,
    K_SLOTA,
    K_SLOTB,
    K_DIFF
} Kind;

typedef struct {
    uint8_t  *data;
    size_t    size;
    uint32_t *page_writes;
    uint32_t  n_pages;
    int       have_meta;
} Image;

typedef struct {
    const char *file;
    const char *diff_file;
    size_t      offset;
    size_t      length;      /* 0 = to end */
    int         force_color;
    int         no_color;
    int         wear;
    int         page_size;
    uint16_t    slot_a;
    uint16_t    slot_b;
    uint16_t    slot_size;
} Opts;

static void usage(FILE *fp)
{
    fprintf(fp,
        "Usage: pseeview [options] image.bin\n"
        "       pseeview [options] --diff old.bin new.bin\n"
        "\n"
        "  -o, --offset N    start offset (decimal or 0xHEX)\n"
        "  -n, --length N    number of bytes to show\n"
        "      --diff FILE   compare two images; mark changed bytes\n"
        "      --wear        per-page write-count heatmap (reads FILE.meta)\n"
        "      --color       force ANSI color\n"
        "      --no-color    disable color\n"
        "      --page N      page size for separators (default 64)\n"
        "      --slot-a N    slot A offset (default 0x0000)\n"
        "      --slot-b N    slot B offset (default 0x0100)\n"
        "      --slot-size N slot size (default 256)\n"
        "  -h, --help        this help\n");
}

static int parse_num(const char *s, size_t *out)
{
    char *end = NULL;
    unsigned long v;

    if (!s || !*s)
        return -1;
    errno = 0;
    v = strtoul(s, &end, 0);
    if (errno || end == s || *end != '\0')
        return -1;
    *out = (size_t)v;
    return 0;
}

static int load_file(const char *path, uint8_t **out, size_t *n)
{
    FILE *fp = fopen(path, "rb");
    uint8_t *buf;
    size_t got, cap;

    if (!fp) {
        fprintf(stderr, "pseeview: cannot open %s: %s\n", path, strerror(errno));
        return -1;
    }
    if (fseek(fp, 0, SEEK_END) != 0) {
        fclose(fp);
        return -1;
    }
    cap = (size_t)ftell(fp);
    rewind(fp);
    buf = malloc(cap ? cap : 1);
    if (!buf) {
        fclose(fp);
        return -1;
    }
    got = fread(buf, 1, cap, fp);
    fclose(fp);
    *out = buf;
    *n = got;
    return 0;
}

static int load_meta(const char *image, Image *im)
{
    char *path;
    FILE *fp;
    uint32_t hdr[3];
    size_t n;

    n = strlen(image);
    path = malloc(n + 6);
    if (!path)
        return -1;
    memcpy(path, image, n);
    memcpy(path + n, ".meta", 6);
    fp = fopen(path, "rb");
    free(path);
    if (!fp)
        return 0;
    if (fread(hdr, sizeof hdr, 1, fp) != 1 ||
        hdr[0] != PSEEPROM_META_MAGIC) {
        fclose(fp);
        return -1;
    }
    /* Skip the byte-write table, then read page counts. */
    if (fseek(fp, (long)(sizeof hdr + (size_t)hdr[1] * sizeof(uint32_t)),
              SEEK_SET) != 0) {
        fclose(fp);
        return -1;
    }
    im->n_pages = hdr[2];
    im->page_writes = calloc(im->n_pages ? im->n_pages : 1, sizeof(uint32_t));
    if (!im->page_writes) {
        fclose(fp);
        return -1;
    }
    if (fread(im->page_writes, sizeof(uint32_t), im->n_pages, fp) != im->n_pages) {
        fclose(fp);
        return -1;
    }
    fclose(fp);
    im->have_meta = 1;
    return 0;
}

static void image_free(Image *im)
{
    free(im->data);
    free(im->page_writes);
    memset(im, 0, sizeof *im);
}

static int use_color(const Opts *o)
{
    if (o->no_color)
        return 0;
    if (o->force_color)
        return 1;
    return isatty(STDOUT_FILENO);
}

/* Decode a config header at slot if the magic matches.  Returns payload
 * length (and sets crc_off) or -1 if the slot is not a valid header. */
static int slot_fields(const Image *im, size_t slot, size_t slot_size,
                       size_t *crc_off)
{
    uint32_t magic;
    uint16_t length;
    size_t off;

    if (slot + CONFIG_HDR_SIZE + 4 > im->size)
        return -1;
    magic = (uint32_t)im->data[slot]
          | ((uint32_t)im->data[slot + 1] << 8)
          | ((uint32_t)im->data[slot + 2] << 16)
          | ((uint32_t)im->data[slot + 3] << 24);
    if (magic != CONFIG_MAGIC)
        return -1;
    length = (uint16_t)im->data[slot + 6]
           | ((uint16_t)im->data[slot + 7] << 8);
    off = slot + CONFIG_HDR_SIZE + length;
    if (length > slot_size - CONFIG_HDR_SIZE - 4 || off + 4 > im->size)
        return -1;
    *crc_off = off;
    return (int)length;
}

static Kind kind_at(const Opts *o, const Image *im, const Image *other,
                    size_t addr)
{
    size_t crc_off;
    int plen;

    if (other && addr < other->size && addr < im->size &&
        im->data[addr] != other->data[addr])
        return K_DIFF;

    if (addr >= o->slot_a && addr < (size_t)o->slot_a + o->slot_size) {
        plen = slot_fields(im, o->slot_a, o->slot_size, &crc_off);
        if (plen >= 0) {
            if (addr < (size_t)o->slot_a + 4)
                return K_MAGIC;
            if (addr < (size_t)o->slot_a + 6)
                return K_VER;
            if (addr < (size_t)o->slot_a + 8)
                return K_LEN;
            if (addr < (size_t)o->slot_a + 12)
                return K_SEQ;
            if (addr >= crc_off && addr < crc_off + 4)
                return K_CRC;
        }
        return K_SLOTA;
    }
    if (addr >= o->slot_b && addr < (size_t)o->slot_b + o->slot_size) {
        plen = slot_fields(im, o->slot_b, o->slot_size, &crc_off);
        if (plen >= 0) {
            if (addr < (size_t)o->slot_b + 4)
                return K_MAGIC;
            if (addr < (size_t)o->slot_b + 6)
                return K_VER;
            if (addr < (size_t)o->slot_b + 8)
                return K_LEN;
            if (addr < (size_t)o->slot_b + 12)
                return K_SEQ;
            if (addr >= crc_off && addr < crc_off + 4)
                return K_CRC;
        }
        return K_SLOTB;
    }
    if (addr < im->size && im->data[addr] == 0xFF)
        return K_ERASED;
    return K_NORM;
}

static const char *ansi_for(Kind k)
{
    switch (k) {
    case K_ERASED: return C_DIM;
    case K_MAGIC:  return C_BOLD C_GREEN;
    case K_VER:
    case K_LEN:    return C_BOLD C_YELLOW;
    case K_SEQ:    return C_BOLD C_CYAN;
    case K_CRC:    return C_BOLD C_MAGENTA;
    case K_SLOTA:  return C_BGA;
    case K_SLOTB:  return C_BGB;
    case K_DIFF:   return C_BOLD C_INV C_RED;
    default:       return "";
    }
}

static int line_all_ff(const Image *im, size_t off, size_t end)
{
    size_t i, last = off + 16;
    if (last > end)
        last = end;
    if (last > im->size)
        last = im->size;
    if (off >= last)
        return 0;
    for (i = off; i < last; i++) {
        if (i >= im->size || im->data[i] != 0xFF)
            return 0;
    }
    /* A short last line of 0xFF still counts as erased. */
    return 1;
}

static void put_byte_hex(int color, Kind k, int diff_nocolor, uint8_t b)
{
    if (diff_nocolor) {
        printf("%c%02x", (k == K_DIFF) ? '*' : ' ', b);
        return;
    }
    if (color && k != K_NORM) {
        printf("%s%02x%s", ansi_for(k), b, C_RESET);
        return;
    }
    printf("%02x", b);
}

static void put_ascii(int color, Kind k, uint8_t b)
{
    char ch = (b >= 0x20 && b <= 0x7E) ? (char)b : '.';
    if (color && k != K_NORM)
        printf("%s%c%s", ansi_for(k), ch, C_RESET);
    else
        printf("%c", ch);
}

static void dump_hex(const Opts *o, const Image *im, const Image *other)
{
    int color = use_color(o);
    int diff_nocolor = (other != NULL && !color);
    size_t start = o->offset;
    size_t end = im->size;
    size_t off;
    int in_ff_run = 0;
    int page_size = o->page_size > 0 ? o->page_size : (int)PSEEPROM_PAGE_SIZE;

    if (o->length != 0 && start + o->length < end)
        end = start + o->length;
    if (start > im->size)
        start = im->size;

    off = start;
    while (off < end) {
        size_t i, row_end;
        int any_diff = 0;

        if ((off % (size_t)page_size) == 0) {
            printf("---- page %zu @ 0x%04zx ----\n",
                   off / (size_t)page_size, off);
        }

        if (line_all_ff(im, off, end) &&
            !(other && off < other->size && !line_all_ff(other, off, end))) {
            /* Peek: is the next 16-byte line also erased?  If so, collapse. */
            size_t next = off + 16;
            if (in_ff_run) {
                off = next;
                continue;
            }
            if (next < end && line_all_ff(im, next, end) &&
                !(other && next < other->size &&
                  !line_all_ff(other, next, end))) {
                printf("*\n");
                in_ff_run = 1;
                off = next;
                continue;
            }
        } else {
            in_ff_run = 0;
        }

        /* Offset column is 8 hex digits, like hexdump -C. */
        printf("%08zx ", off);

        row_end = off + 16;
        for (i = 0; i < 16; i++) {
            size_t a = off + i;
            if (i == 8)
                printf(" ");
            printf(" ");
            if (a >= end || a >= im->size) {
                if (diff_nocolor)
                    printf("   ");
                else
                    printf("  ");
            } else {
                Kind k = kind_at(o, im, other, a);
                if (k == K_DIFF)
                    any_diff = 1;
                put_byte_hex(color, k, diff_nocolor, im->data[a]);
            }
        }
        printf("  |");
        for (i = 0; i < 16; i++) {
            size_t a = off + i;
            if (a >= end || a >= im->size)
                putchar(' ');
            else
                put_ascii(color, kind_at(o, im, other, a), im->data[a]);
        }
        printf("|");
        if (any_diff && !color)
            printf("  !");
        printf("\n");
        off = row_end;
    }
}

static uint32_t heat_color(uint32_t v, uint32_t max)
{
    /* 0 = dim, then green → yellow → red.  Return an ANSI 256-color index. */
    unsigned n;
    if (max == 0 || v == 0)
        return 0;
    n = (unsigned)((v * 10u + max - 1) / max); /* 1..10 */
    if (n < 1)
        n = 1;
    if (n > 10)
        n = 10;
    if (n <= 4)
        return 22 + n;      /* greens */
    if (n <= 7)
        return 226 - (7 - n); /* yellows */
    return 196 + (10 - n);  /* reds — close enough */
}

static void dump_wear(const Opts *o, const Image *im)
{
    uint32_t max = 0;
    uint32_t i, cols = 16;
    int color = use_color(o);
    uint32_t rows;

    if (!im->have_meta || !im->page_writes) {
        fprintf(stderr, "pseeview: no write-count sidecar (expected %s.meta)\n",
                o->file);
        return;
    }
    for (i = 0; i < im->n_pages; i++)
        if (im->page_writes[i] > max)
            max = im->page_writes[i];

    printf("Per-page write counts  (%u pages, page size %d, max %u)\n",
           im->n_pages, o->page_size, max);
    printf("       ");
    for (i = 0; i < cols; i++)
        printf("  +%-3u", i);
    printf("\n");

    rows = (im->n_pages + cols - 1) / cols;
    {
        uint32_t skipped = 0;
        for (i = 0; i < rows; i++) {
            uint32_t c, any = 0;
            uint32_t p0 = i * cols;
            for (c = 0; c < cols; c++) {
                uint32_t p = p0 + c;
                if (p < im->n_pages && im->page_writes[p] != 0)
                    any = 1;
            }
            if (!any) {
                skipped++;
                continue;
            }
            {
                size_t base = (size_t)i * cols * (size_t)o->page_size;
                printf("0x%04zx ", base);
                for (c = 0; c < cols; c++) {
                    uint32_t p = p0 + c;
                    if (p >= im->n_pages) {
                        printf("      ");
                        continue;
                    }
                    if (color) {
                        uint32_t hc = heat_color(im->page_writes[p], max);
                        if (im->page_writes[p] == 0)
                            printf("  %s%4u%s", C_DIM, 0, C_RESET);
                        else
                            printf("  \033[38;5;%um%4u%s", hc,
                                   im->page_writes[p], C_RESET);
                    } else {
                        printf("  %4u", im->page_writes[p]);
                    }
                }
                printf("\n");
            }
        }
        if (skipped)
            printf("(%u all-zero row%s omitted)\n",
                   skipped, skipped == 1 ? "" : "s");
    }
}

static int parse_args(int argc, char **argv, Opts *o)
{
    int i;
    memset(o, 0, sizeof *o);
    o->page_size = (int)PSEEPROM_PAGE_SIZE;
    o->slot_a = CONFIG_SLOT_A;
    o->slot_b = CONFIG_SLOT_B;
    o->slot_size = CONFIG_SLOT_SIZE;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        size_t v;
        if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
            usage(stdout);
            exit(0);
        } else if ((strcmp(a, "-o") == 0 || strcmp(a, "--offset") == 0) &&
                   i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0)
                return -1;
            o->offset = v;
        } else if ((strcmp(a, "-n") == 0 || strcmp(a, "--length") == 0) &&
                   i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0)
                return -1;
            o->length = v;
        } else if (strcmp(a, "--diff") == 0 && i + 1 < argc) {
            o->diff_file = argv[++i];
        } else if (strcmp(a, "--wear") == 0) {
            o->wear = 1;
        } else if (strcmp(a, "--color") == 0) {
            o->force_color = 1;
        } else if (strcmp(a, "--no-color") == 0) {
            o->no_color = 1;
        } else if (strcmp(a, "--page") == 0 && i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0 || v == 0)
                return -1;
            o->page_size = (int)v;
        } else if (strcmp(a, "--slot-a") == 0 && i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0)
                return -1;
            o->slot_a = (uint16_t)v;
        } else if (strcmp(a, "--slot-b") == 0 && i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0)
                return -1;
            o->slot_b = (uint16_t)v;
        } else if (strcmp(a, "--slot-size") == 0 && i + 1 < argc) {
            if (parse_num(argv[++i], &v) != 0)
                return -1;
            o->slot_size = (uint16_t)v;
        } else if (a[0] == '-') {
            fprintf(stderr, "pseeview: unknown option %s\n", a);
            return -1;
        } else if (!o->file) {
            o->file = a;
        } else if (o->diff_file && !o->file) {
            o->file = a;
        } else if (o->file && o->diff_file) {
            /* already have both */
            fprintf(stderr, "pseeview: extra argument %s\n", a);
            return -1;
        } else if (o->file && !o->diff_file) {
            /* allow: pseeview --diff a b  already handled; or pseeview a --diff b */
            fprintf(stderr, "pseeview: extra argument %s\n", a);
            return -1;
        } else {
            o->file = a;
        }
    }
    /* Support: pseeview --diff old new  (new is positional after --diff
     * consumed old).  If --diff took one file and a positional remains
     * already in o->file, that is the new image — swap so file=new,
     * diff_file=old?  Convention: show the second file, mark vs first.
     *
     * Usage says: pseeview --diff old.bin new.bin
     * Current parser: --diff takes old.bin, next positional is new.bin
     * → file=new, diff_file=old.  Dump new, compare against old.  Good
     * if the positional is parsed into o->file.  Yes.
     */
    if (!o->file) {
        usage(stderr);
        return -1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    Opts o;
    Image im = {0}, other = {0};
    int rc = 0;

    if (parse_args(argc, argv, &o) != 0)
        return 2;
    if (load_file(o.file, &im.data, &im.size) != 0)
        return 1;
    if (load_meta(o.file, &im) != 0) {
        fprintf(stderr, "pseeview: failed to read %s.meta\n", o.file);
        rc = 1;
        goto done;
    }
    if (o.diff_file) {
        if (load_file(o.diff_file, &other.data, &other.size) != 0) {
            rc = 1;
            goto done;
        }
    }
    if (o.wear)
        dump_wear(&o, &im);
    dump_hex(&o, &im, o.diff_file ? &other : NULL);

done:
    image_free(&im);
    image_free(&other);
    return rc;
}
