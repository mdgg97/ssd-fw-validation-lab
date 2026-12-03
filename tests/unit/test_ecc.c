#include <string.h>

#include "crc32.h"
#include "ecc.h"
#include "unit.h"

static uint64_t rng = 0x9E3779B97F4A7C15ull;
static uint64_t rand64(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 7;
    rng ^= rng << 17;
    return rng;
}

void test_ecc_clean_roundtrip(void)
{
    for (int i = 0; i < 1000; i++) {
        uint64_t d = rand64(), orig = d;
        uint8_t p = ecc_encode_word(d);
        CHECK_EQ(ecc_decode_word(&d, p), ECC_CLEAN);
        CHECK(d == orig);
    }
}

void test_ecc_corrects_every_single_data_bit(void)
{
    for (int i = 0; i < 50; i++) {
        uint64_t orig = rand64();
        uint8_t p = ecc_encode_word(orig);
        for (int bit = 0; bit < 64; bit++) {
            uint64_t d = orig ^ (1ull << bit);
            CHECK_EQ(ecc_decode_word(&d, p), ECC_CORRECTED);
            CHECK(d == orig);
        }
    }
}

void test_ecc_corrects_parity_bit_errors(void)
{
    uint64_t orig = rand64();
    uint8_t p = ecc_encode_word(orig);
    for (int bit = 0; bit < 8; bit++) {
        uint64_t d = orig;
        CHECK_EQ(ecc_decode_word(&d, (uint8_t)(p ^ (1u << bit))), ECC_CORRECTED);
        CHECK(d == orig);
    }
}

void test_ecc_detects_all_double_bit_errors(void)
{
    uint64_t orig = rand64();
    uint8_t p = ecc_encode_word(orig);
    /* 72 bit code word: 64 data + 8 parity bits; test every pair. */
    for (int a = 0; a < 72; a++) {
        for (int b = a + 1; b < 72; b++) {
            uint64_t d = orig;
            uint8_t q = p;
            if (a < 64) d ^= 1ull << a; else q ^= (uint8_t)(1u << (a - 64));
            if (b < 64) d ^= 1ull << b; else q ^= (uint8_t)(1u << (b - 64));
            CHECK_EQ(ecc_decode_word(&d, q), ECC_UNCORRECTABLE);
        }
    }
}

void test_ecc_buffer_counts_corrections(void)
{
    uint8_t buf[512], ref[512], par[64];
    for (size_t i = 0; i < sizeof(buf); i++)
        buf[i] = (uint8_t)rand64();
    memcpy(ref, buf, sizeof(buf));
    ecc_encode(buf, sizeof(buf), par);
    buf[3] ^= 0x10;   /* word 0 */
    buf[100] ^= 0x01; /* word 12 */
    buf[511] ^= 0x80; /* word 63 */
    uint32_t corrected = 0;
    CHECK_EQ(ecc_decode(buf, sizeof(buf), par, &corrected), ECC_CORRECTED);
    CHECK_EQ(corrected, 3);
    CHECK(memcmp(buf, ref, sizeof(buf)) == 0);

    buf[8] ^= 0x03;   /* two bits in word 1 */
    CHECK_EQ(ecc_decode(buf, sizeof(buf), par, &corrected), ECC_UNCORRECTABLE);
}

void test_crc32_reference_vector(void)
{
    CHECK_EQ(crc32_update(0, "123456789", 9), 0xCBF43926u);
    /* incremental == one-shot */
    uint32_t c = crc32_update(0, "1234", 4);
    CHECK_EQ(crc32_update(c, "56789", 5), 0xCBF43926u);
}
