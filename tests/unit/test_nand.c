#include <stdlib.h>
#include <string.h>

#include "nand.h"
#include "unit.h"

static nand_t *mk(uint32_t endurance, uint32_t bad)
{
    nand_config_t c = { .endurance = endurance, .factory_bad_blocks = bad,
                        .read_noise_ppm = 0, .seed = 42 };
    return nand_create(&c);
}

static uint32_t first_good(nand_t *n)
{
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        if (!nand_is_bad(n, b))
            return b;
    return 0;
}

void test_nand_erased_page_reads_ff(void)
{
    nand_t *n = mk(100, 0);
    uint8_t d[NAND_PAGE_SIZE], o[NAND_OOB_SIZE];
    CHECK_EQ(nand_read_page(n, 3, 5, d, o), NAND_OK);
    for (uint32_t i = 0; i < NAND_PAGE_SIZE; i++)
        CHECK_EQ(d[i], 0xFF);
    nand_destroy(n);
}

void test_nand_program_read_and_no_overwrite(void)
{
    nand_t *n = mk(100, 0);
    uint8_t d[NAND_PAGE_SIZE], o[NAND_OOB_SIZE], r[NAND_PAGE_SIZE], ro[NAND_OOB_SIZE];
    memset(d, 0xA5, sizeof(d));
    memset(o, 0xFF, sizeof(o));
    CHECK_EQ(nand_program_page(n, 1, 0, d, o), NAND_OK);
    CHECK_EQ(nand_read_page(n, 1, 0, r, ro), NAND_OK);
    CHECK(memcmp(d, r, sizeof(d)) == 0);
    CHECK_EQ(nand_program_page(n, 1, 0, d, o), NAND_ERR_NOT_ERASED);
    CHECK_EQ(nand_erase_block(n, 1), NAND_OK);
    CHECK_EQ(nand_erase_count(n, 1), 1);
    CHECK_EQ(nand_program_page(n, 1, 0, d, o), NAND_OK);
    nand_destroy(n);
}

void test_nand_factory_bad_blocks(void)
{
    nand_t *n = mk(100, 5);
    uint32_t bad = 0;
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        bad += (uint32_t)nand_is_bad(n, b);
    CHECK_EQ(bad, 5);
    nand_destroy(n);
}

void test_nand_wears_out_at_endurance(void)
{
    nand_t *n = mk(10, 0);
    for (int i = 0; i < 10; i++)
        CHECK_EQ(nand_erase_block(n, 2), NAND_OK);
    CHECK_EQ(nand_erase_block(n, 2), NAND_ERR_ERASE_FAIL);
    nand_destroy(n);
}

void test_nand_power_loss_injection(void)
{
    nand_t *n = mk(100, 0);
    uint32_t b = first_good(n);
    uint8_t d[NAND_PAGE_SIZE], o[NAND_OOB_SIZE];
    memset(d, 0x00, sizeof(d));
    memset(o, 0xFF, sizeof(o));
    nand_inject_power_loss(n, 2);
    CHECK_EQ(nand_program_page(n, b, 0, d, o), NAND_OK);
    CHECK_EQ(nand_program_page(n, b, 1, d, o), NAND_ERR_POWER_LOSS);
    CHECK(!nand_is_powered(n));
    CHECK_EQ(nand_read_page(n, b, 0, d, o), NAND_ERR_POWER_LOSS);
    nand_power_on(n);
    CHECK_EQ(nand_read_page(n, b, 0, d, o), NAND_OK);
    /* torn page stays programmed: needs an erase before reuse */
    CHECK_EQ(nand_program_page(n, b, 1, d, o), NAND_ERR_NOT_ERASED);
    nand_destroy(n);
}

void test_nand_injected_failures(void)
{
    nand_t *n = mk(100, 0);
    uint8_t d[NAND_PAGE_SIZE], o[NAND_OOB_SIZE];
    memset(d, 0x11, sizeof(d));
    memset(o, 0xFF, sizeof(o));
    nand_inject_program_fail(n, 4);
    CHECK_EQ(nand_program_page(n, 4, 0, d, o), NAND_ERR_PROGRAM_FAIL);
    CHECK_EQ(nand_program_page(n, 4, 1, d, o), NAND_OK);   /* one-shot */
    nand_inject_erase_fail(n, 4);
    CHECK_EQ(nand_erase_block(n, 4), NAND_ERR_ERASE_FAIL);
    nand_stats_t st;
    nand_get_stats(n, &st);
    CHECK_EQ(st.program_fails, 1);
    CHECK_EQ(st.erase_fails, 1);
    nand_destroy(n);
}
