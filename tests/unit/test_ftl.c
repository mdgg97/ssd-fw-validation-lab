#include <stdlib.h>
#include <string.h>

#include "ftl.h"
#include "nand.h"
#include "unit.h"

typedef struct {
    nand_t *nand;
    ftl_t *ftl;
    ftl_stats_t st;
} rig_t;

static rig_t *rig_new(uint32_t bad, int static_wl)
{
    rig_t *r = calloc(1, sizeof(*r));
    nand_config_t c = { .endurance = 100000, .factory_bad_blocks = bad,
                        .read_noise_ppm = 0, .seed = 7 };
    r->nand = nand_create(&c);
    r->ftl = ftl_create(r->nand, &r->st, static_wl);
    ftl_mount(r->ftl);
    return r;
}

static void rig_free(rig_t *r)
{
    ftl_destroy(r->ftl);
    nand_destroy(r->nand);
    free(r);
}

/* Deterministic page pattern derived from (lba, generation). */
static void pattern(uint8_t *buf, uint32_t lba, uint32_t gen)
{
    uint32_t x = lba * 2654435761u ^ (gen + 1u) * 40503u;
    for (uint32_t i = 0; i < NAND_PAGE_SIZE; i++) {
        x = x * 1664525u + 1013904223u;
        buf[i] = (uint8_t)(x >> 24);
    }
}

void test_ftl_unwritten_reads_zero(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t buf[NAND_PAGE_SIZE];
    memset(buf, 0xAA, sizeof(buf));
    CHECK_EQ(ftl_read(r->ftl, 10, buf), FTL_OK);
    for (uint32_t i = 0; i < NAND_PAGE_SIZE; i++)
        CHECK_EQ(buf[i], 0);
    rig_free(r);
}

void test_ftl_range_checks(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t buf[NAND_PAGE_SIZE] = { 0 };
    CHECK_EQ(ftl_write(r->ftl, FTL_NUM_LBAS, buf), FTL_ERR_RANGE);
    CHECK_EQ(ftl_read(r->ftl, FTL_NUM_LBAS, buf), FTL_ERR_RANGE);
    rig_free(r);
}

void test_ftl_overwrite_with_gc_keeps_data(void)
{
    rig_t *r = rig_new(2, 1);
    uint8_t w[NAND_PAGE_SIZE], rd[NAND_PAGE_SIZE];
    uint32_t gen[FTL_NUM_LBAS] = { 0 };
    uint32_t x = 1;
    /* Fill the device and then overwrite 4x its capacity randomly. */
    for (uint32_t lba = 0; lba < FTL_NUM_LBAS; lba++) {
        pattern(w, lba, 0);
        CHECK_EQ(ftl_write(r->ftl, lba, w), FTL_OK);
    }
    for (uint32_t i = 0; i < FTL_NUM_LBAS * 4; i++) {
        x = x * 1103515245u + 12345u;
        uint32_t lba = (x >> 8) % FTL_NUM_LBAS;
        pattern(w, lba, ++gen[lba]);
        CHECK_EQ(ftl_write(r->ftl, lba, w), FTL_OK);
    }
    CHECK(r->st.gc_runs > 0);
    CHECK_EQ(ftl_check_consistency(r->ftl), 0);
    for (uint32_t lba = 0; lba < FTL_NUM_LBAS; lba++) {
        pattern(w, lba, gen[lba]);
        CHECK_EQ(ftl_read(r->ftl, lba, rd), FTL_OK);
        CHECK(memcmp(w, rd, sizeof(w)) == 0);
    }
    rig_free(r);
}

void test_ftl_remount_rebuilds_mapping(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t w[NAND_PAGE_SIZE], rd[NAND_PAGE_SIZE];
    for (uint32_t lba = 0; lba < 200; lba++) {
        pattern(w, lba, 0);
        CHECK_EQ(ftl_write(r->ftl, lba, w), FTL_OK);
    }
    for (uint32_t lba = 0; lba < 50; lba++) {      /* newer generation */
        pattern(w, lba, 1);
        CHECK_EQ(ftl_write(r->ftl, lba, w), FTL_OK);
    }
    ftl_unmount(r->ftl);
    CHECK_EQ(ftl_mount(r->ftl), FTL_OK);
    CHECK_EQ(ftl_mapped_lbas(r->ftl), 200);
    for (uint32_t lba = 0; lba < 200; lba++) {
        pattern(w, lba, lba < 50 ? 1u : 0u);
        CHECK_EQ(ftl_read(r->ftl, lba, rd), FTL_OK);
        CHECK(memcmp(w, rd, sizeof(w)) == 0);
    }
    CHECK_EQ(ftl_check_consistency(r->ftl), 0);
    rig_free(r);
}

void test_ftl_program_fail_retires_block(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t w[NAND_PAGE_SIZE], rd[NAND_PAGE_SIZE];
    for (uint32_t lba = 0; lba < 10; lba++) {
        pattern(w, lba, 0);
        CHECK_EQ(ftl_write(r->ftl, lba, w), FTL_OK);
    }
    uint32_t victim = ftl_active_block(r->ftl);
    nand_inject_program_fail(r->nand, victim);
    pattern(w, 10, 0);
    CHECK_EQ(ftl_write(r->ftl, 10, w), FTL_OK);
    CHECK_EQ(ftl_block_state(r->ftl, victim), BLK_BAD);
    CHECK(nand_is_bad(r->nand, victim));
    CHECK_EQ(r->st.grown_bad_blocks, 1);
    for (uint32_t lba = 0; lba <= 10; lba++) {
        pattern(w, lba, 0);
        CHECK_EQ(ftl_read(r->ftl, lba, rd), FTL_OK);
        CHECK(memcmp(w, rd, sizeof(w)) == 0);
        CHECK(ftl_lookup(r->ftl, lba) / NAND_PAGES_PER_BLOCK != victim);
    }
    rig_free(r);
}

void test_ftl_trim_unmaps(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t w[NAND_PAGE_SIZE], rd[NAND_PAGE_SIZE];
    pattern(w, 5, 0);
    CHECK_EQ(ftl_write(r->ftl, 5, w), FTL_OK);
    CHECK_EQ(ftl_trim(r->ftl, 5), FTL_OK);
    CHECK_EQ(ftl_lookup(r->ftl, 5), PPA_INVALID);
    CHECK_EQ(ftl_read(r->ftl, 5, rd), FTL_OK);
    CHECK_EQ(rd[0], 0);
    CHECK_EQ(ftl_check_consistency(r->ftl), 0);
    rig_free(r);
}

void test_ftl_single_bit_error_corrected(void)
{
    rig_t *r = rig_new(0, 1);
    uint8_t w[NAND_PAGE_SIZE], rd[NAND_PAGE_SIZE];
    pattern(w, 3, 0);
    CHECK_EQ(ftl_write(r->ftl, 3, w), FTL_OK);
    uint32_t ppa = ftl_lookup(r->ftl, 3);
    nand_flip_bits(r->nand, ppa / NAND_PAGES_PER_BLOCK, ppa % NAND_PAGES_PER_BLOCK, 17, 0x04);
    CHECK_EQ(ftl_read(r->ftl, 3, rd), FTL_OK);
    CHECK(memcmp(w, rd, sizeof(w)) == 0);
    CHECK_EQ(r->st.ecc_corrected_bits, 1);
    rig_free(r);
}
