#define _POSIX_C_SOURCE 200809L

#include "config.h"
#include "pseeprom.h"

#include <stdio.h>
#include <string.h>

static void print_config(const char *tag, const Config *c)
{
    unsigned a = (unsigned)((c->net.ipv4 >> 24) & 0xFFu);
    unsigned b = (unsigned)((c->net.ipv4 >> 16) & 0xFFu);
    unsigned d = (unsigned)((c->net.ipv4 >>  8) & 0xFFu);
    unsigned e = (unsigned)(c->net.ipv4 & 0xFFu);

    printf("%s  host=%s  ip=%u.%u.%u.%u  port=%u  baud=%u  sample_ms=%u\n",
           tag, c->hostname, a, b, d, e,
           (unsigned)c->net.port, (unsigned)c->baud,
           (unsigned)c->sample_ms);
}

int main(int argc, char **argv)
{
    const char *path = (argc > 1) ? argv[1] : "seeprom.img";
    PseepromOpts opts = { .endurance = 0, .write_cycle_ms = 0, .seed = 1 };
    Pseeprom *ee;
    Config c;

    ee = pseeprom_open(path, &opts);
    if (!ee) {
        fprintf(stderr, "demo: cannot open %s\n", path);
        return 1;
    }

    config_defaults(&c);
    if (config_save(ee, &c) != 0) {
        fprintf(stderr, "demo: first save failed\n");
        pseeprom_close(ee);
        return 1;
    }
    memset(&c, 0, sizeof c);
    if (config_load(ee, &c) != 0) {
        fprintf(stderr, "demo: load failed\n");
        pseeprom_close(ee);
        return 1;
    }
    print_config("slot A", &c);

    memcpy(c.hostname, "gateway.example.com", 20);
    c.net.port  = 443;
    c.sample_ms = 50;
    if (config_save(ee, &c) != 0) {
        fprintf(stderr, "demo: second save failed\n");
        pseeprom_close(ee);
        return 1;
    }
    memset(&c, 0, sizeof c);
    if (config_load(ee, &c) != 0) {
        fprintf(stderr, "demo: reload failed\n");
        pseeprom_close(ee);
        return 1;
    }
    print_config("slot B", &c);

    printf("Wrote %s (and %s.meta).  Inspect with:\n", path, path);
    printf("  ./pseeview --no-color -n 512 %s\n", path);
    printf("  ./pseeview --wear --no-color %s\n", path);
    pseeprom_close(ee);
    return 0;
}
