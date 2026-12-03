/*
 * ecc.c - Hamming(72,64) SECDED.
 *
 * Code word positions 1..71 hold 7 Hamming parity bits at the powers
 * of two and the 64 data bits everywhere else. An eighth parity bit
 * over the whole word turns SEC into SECDED. The stored parity byte
 * is: bits 0..6 = Hamming syndrome bits, bit 7 = overall parity.
 */
#include "ecc.h"

#include <string.h>

static uint8_t pos_of_bit[64];   /* data bit -> code word position */
static int8_t  bit_of_pos[128];  /* code word position -> data bit */
static int     tables_ready;

static void build_tables(void)
{
    uint8_t pos = 1;
    memset(bit_of_pos, -1, sizeof(bit_of_pos));
    for (int bit = 0; bit < 64; bit++) {
        while ((pos & (pos - 1)) == 0)   /* skip powers of two */
            pos++;
        pos_of_bit[bit] = pos;
        bit_of_pos[pos] = (int8_t)bit;
        pos++;
    }
    tables_ready = 1;
}

static uint8_t syndrome_of(uint64_t data)
{
    uint8_t syn = 0;
    while (data) {
        int bit = __builtin_ctzll(data);
        syn ^= pos_of_bit[bit];
        data &= data - 1;
    }
    return syn;
}

uint8_t ecc_encode_word(uint64_t data)
{
    if (!tables_ready)
        build_tables();
    uint8_t syn = syndrome_of(data);
    unsigned overall = (unsigned)(__builtin_popcountll(data) +
                                  __builtin_popcount(syn)) & 1u;
    return (uint8_t)(syn | (overall << 7));
}

ecc_result_t ecc_decode_word(uint64_t *data, uint8_t parity)
{
    if (!tables_ready)
        build_tables();
    uint8_t stored_syn = parity & 0x7Fu;
    uint8_t s = syndrome_of(*data) ^ stored_syn;
    unsigned p = (unsigned)(__builtin_popcountll(*data) +
                            __builtin_popcount(stored_syn) +
                            (parity >> 7)) & 1u;

    if (s == 0 && p == 0)
        return ECC_CLEAN;
    if (p == 0)
        return ECC_UNCORRECTABLE;        /* even number of errors      */
    if (s == 0)
        return ECC_CORRECTED;            /* overall parity bit flipped */
    if ((s & (s - 1)) == 0)
        return ECC_CORRECTED;            /* a Hamming parity bit flipped */
    if (bit_of_pos[s] < 0)
        return ECC_UNCORRECTABLE;        /* syndrome points outside word */
    *data ^= 1ull << bit_of_pos[s];
    return ECC_CORRECTED;
}

void ecc_encode(const uint8_t *buf, size_t len, uint8_t *parity)
{
    for (size_t i = 0; i < len / ECC_WORD_BYTES; i++) {
        uint64_t w;
        memcpy(&w, buf + i * ECC_WORD_BYTES, sizeof(w));
        parity[i] = ecc_encode_word(w);
    }
}

ecc_result_t ecc_decode(uint8_t *buf, size_t len, const uint8_t *parity,
                        uint32_t *corrected_bits)
{
    ecc_result_t worst = ECC_CLEAN;
    for (size_t i = 0; i < len / ECC_WORD_BYTES; i++) {
        uint64_t w;
        memcpy(&w, buf + i * ECC_WORD_BYTES, sizeof(w));
        ecc_result_t r = ecc_decode_word(&w, parity[i]);
        if (r == ECC_UNCORRECTABLE) {
            worst = ECC_UNCORRECTABLE;
            continue;
        }
        if (r == ECC_CORRECTED) {
            memcpy(buf + i * ECC_WORD_BYTES, &w, sizeof(w));
            if (corrected_bits)
                (*corrected_bits)++;
            if (worst == ECC_CLEAN)
                worst = ECC_CORRECTED;
        }
    }
    return worst;
}
