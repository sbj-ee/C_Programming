#include <stdio.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    uint8_t  magic;
    uint32_t seq;
    uint8_t  flags;
} Loose;

typedef struct {
    uint8_t  magic;
    uint32_t seq;
    uint8_t  flags;
} __attribute__((packed)) Packed;

/* Reordered: largest members first, so the compiler inserts less padding. */
typedef struct {
    uint32_t seq;
    uint8_t  magic;
    uint8_t  flags;
} Tight;

_Static_assert(sizeof(Packed) == 6, "packed config header must be 6 bytes");
_Static_assert(sizeof(Tight)  == 8, "tight layout is 4 + 1 + 1 + 2 pad");

int main(void)
{
    printf("Loose : sizeof=%zu  offsetof(seq)=%zu  offsetof(flags)=%zu\n",
           sizeof(Loose), offsetof(Loose, seq), offsetof(Loose, flags));
    printf("Packed: sizeof=%zu  offsetof(seq)=%zu  offsetof(flags)=%zu\n",
           sizeof(Packed), offsetof(Packed, seq), offsetof(Packed, flags));
    printf("Tight : sizeof=%zu  offsetof(seq)=%zu  offsetof(flags)=%zu\n",
           sizeof(Tight), offsetof(Tight, seq), offsetof(Tight, flags));
    return 0;
}
