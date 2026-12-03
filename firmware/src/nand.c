/*
 * nand.c - Behavioural NAND model with fault injection.
 */
#include "nand.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint8_t data[NAND_PAGE_SIZE];
    uint8_t oob[NAND_OOB_SIZE];
    uint8_t programmed;
} nand_page_t;

typedef struct {
    nand_page_t pages[NAND_PAGES_PER_BLOCK];
    uint32_t    erase_count;
    uint8_t     inject_program_fail;
    uint8_t     inject_erase_fail;
} nand_block_t;

struct nand {
    nand_block_t  blocks[NAND_NUM_BLOCKS];
    nand_config_t cfg;
    nand_stats_t  stats;
    uint32_t      rng;
    uint64_t      time_us;
    uint32_t      power_loss_countdown;
    int           powered;
};

/* xorshift32: tiny, deterministic, good enough for fault injection */
static uint32_t rng_next(nand_t *n)
{
    uint32_t x = n->rng;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    n->rng = x;
    return x;
}

static void page_erase(nand_page_t *p)
{
    memset(p->data, 0xFF, sizeof(p->data));
    memset(p->oob, 0xFF, sizeof(p->oob));
    p->programmed = 0;
}

static int addr_ok(uint32_t block, uint32_t page)
{
    return block < NAND_NUM_BLOCKS && page < NAND_PAGES_PER_BLOCK;
}

nand_t *nand_create(const nand_config_t *cfg)
{
    nand_t *n = calloc(1, sizeof(*n));
    if (!n)
        return NULL;
    n->cfg = *cfg;
    if (n->cfg.endurance == 0)
        n->cfg.endurance = 3000;
    n->rng = cfg->seed ? cfg->seed : 0x2545F491u;
    n->powered = 1;

    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        for (uint32_t p = 0; p < NAND_PAGES_PER_BLOCK; p++)
            page_erase(&n->blocks[b].pages[p]);

    /* Factory bad blocks: marker byte 0 of page 0 spare area != 0xFF. */
    uint32_t marked = 0;
    while (marked < cfg->factory_bad_blocks && marked < NAND_NUM_BLOCKS / 4) {
        uint32_t b = rng_next(n) % NAND_NUM_BLOCKS;
        if (!nand_is_bad(n, b)) {
            nand_mark_bad(n, b);
            marked++;
        }
    }
    return n;
}

void nand_destroy(nand_t *n)
{
    free(n);
}

static void inject_read_noise(nand_t *n, const nand_block_t *blk,
                              uint8_t *data, uint8_t *oob)
{
    if (!n->cfg.read_noise_ppm)
        return;
    /* Worn blocks are noisier: scale the error rate with wear. */
    uint64_t ppm = n->cfg.read_noise_ppm;
    ppm += ppm * 4u * blk->erase_count / n->cfg.endurance;
    if ((rng_next(n) % 1000000u) >= ppm)
        return;
    /* Never touch the bad block marker (oob[0]). */
    uint32_t span = NAND_PAGE_SIZE + NAND_OOB_SIZE - 1u;
    uint32_t off = rng_next(n) % span;
    uint8_t mask = (uint8_t)(1u << (rng_next(n) % 8u));
    if (off < NAND_PAGE_SIZE)
        data[off] ^= mask;
    else
        oob[off - NAND_PAGE_SIZE + 1u] ^= mask;
    n->stats.read_bitflips++;
}

nand_status_t nand_read_page(nand_t *n, uint32_t block, uint32_t page,
                             uint8_t *data, uint8_t *oob)
{
    if (!n->powered)
        return NAND_ERR_POWER_LOSS;
    if (!addr_ok(block, page))
        return NAND_ERR_ADDR;
    const nand_block_t *blk = &n->blocks[block];
    memcpy(data, blk->pages[page].data, NAND_PAGE_SIZE);
    memcpy(oob, blk->pages[page].oob, NAND_OOB_SIZE);
    inject_read_noise(n, blk, data, oob);
    n->stats.reads++;
    n->time_us += NAND_T_READ_US;
    return NAND_OK;
}

/* Returns 1 if power is cut during this operation. */
static int power_loss_now(nand_t *n)
{
    if (n->power_loss_countdown == 0)
        return 0;
    if (--n->power_loss_countdown == 0) {
        n->powered = 0;
        return 1;
    }
    return 0;
}

nand_status_t nand_program_page(nand_t *n, uint32_t block, uint32_t page,
                                const uint8_t *data, const uint8_t *oob)
{
    if (!n->powered)
        return NAND_ERR_POWER_LOSS;
    if (!addr_ok(block, page))
        return NAND_ERR_ADDR;
    nand_block_t *blk = &n->blocks[block];
    nand_page_t *pg = &blk->pages[page];
    if (pg->programmed)
        return NAND_ERR_NOT_ERASED;

    n->time_us += NAND_T_PROG_US;
    n->stats.programs++;

    if (power_loss_now(n)) {
        /* Torn program: cells are only partially charged. Model this as
         * the full image with a burst of random bit errors on top. */
        memcpy(pg->data, data, NAND_PAGE_SIZE);
        memcpy(pg->oob, oob, NAND_OOB_SIZE);
        uint32_t flips = 8u + rng_next(n) % 120u;
        for (uint32_t i = 0; i < flips; i++) {
            uint32_t off = rng_next(n) % (NAND_PAGE_SIZE + NAND_OOB_SIZE - 1u);
            uint8_t mask = (uint8_t)(1u << (rng_next(n) % 8u));
            if (off < NAND_PAGE_SIZE)
                pg->data[off] ^= mask;
            else
                pg->oob[off - NAND_PAGE_SIZE + 1u] ^= mask;
        }
        pg->programmed = 1;
        return NAND_ERR_POWER_LOSS;
    }

    if (blk->inject_program_fail) {
        blk->inject_program_fail = 0;
        pg->programmed = 1;          /* page content is undefined now */
        memset(pg->data, 0x00, NAND_PAGE_SIZE);
        n->stats.program_fails++;
        return NAND_ERR_PROGRAM_FAIL;
    }

    /* NAND programming can only clear bits (1 -> 0). */
    for (uint32_t i = 0; i < NAND_PAGE_SIZE; i++)
        pg->data[i] &= data[i];
    for (uint32_t i = 0; i < NAND_OOB_SIZE; i++)
        pg->oob[i] &= oob[i];
    pg->programmed = 1;
    return NAND_OK;
}

nand_status_t nand_erase_block(nand_t *n, uint32_t block)
{
    if (!n->powered)
        return NAND_ERR_POWER_LOSS;
    if (block >= NAND_NUM_BLOCKS)
        return NAND_ERR_ADDR;
    nand_block_t *blk = &n->blocks[block];

    n->time_us += NAND_T_ERASE_US;
    n->stats.erases++;

    if (nand_is_bad(n, block)) {
        n->stats.erase_fails++;
        return NAND_ERR_ERASE_FAIL;
    }

    if (power_loss_now(n)) {
        /* Interrupted erase: only part of the block got erased. */
        uint32_t done = rng_next(n) % NAND_PAGES_PER_BLOCK;
        for (uint32_t p = 0; p < done; p++)
            page_erase(&blk->pages[p]);
        blk->erase_count++;
        return NAND_ERR_POWER_LOSS;
    }

    if (blk->inject_erase_fail || blk->erase_count >= n->cfg.endurance) {
        blk->inject_erase_fail = 0;
        n->stats.erase_fails++;
        return NAND_ERR_ERASE_FAIL;
    }

    for (uint32_t p = 0; p < NAND_PAGES_PER_BLOCK; p++)
        page_erase(&blk->pages[p]);
    blk->erase_count++;
    return NAND_OK;
}

int nand_is_bad(const nand_t *n, uint32_t block)
{
    if (block >= NAND_NUM_BLOCKS)
        return 1;
    return n->blocks[block].pages[0].oob[0] != 0xFF;
}

void nand_mark_bad(nand_t *n, uint32_t block)
{
    if (block < NAND_NUM_BLOCKS)
        n->blocks[block].pages[0].oob[0] = 0x00;
}

uint32_t nand_erase_count(const nand_t *n, uint32_t block)
{
    return block < NAND_NUM_BLOCKS ? n->blocks[block].erase_count : 0;
}

uint64_t nand_time_us(const nand_t *n) { return n->time_us; }
void nand_advance_time(nand_t *n, uint32_t us) { n->time_us += us; }
void nand_get_stats(const nand_t *n, nand_stats_t *out) { *out = n->stats; }

void nand_power_off(nand_t *n) { n->powered = 0; n->power_loss_countdown = 0; }
void nand_power_on(nand_t *n) { n->powered = 1; }
int nand_is_powered(const nand_t *n) { return n->powered; }

void nand_inject_power_loss(nand_t *n, uint32_t ops_until_loss)
{
    n->power_loss_countdown = ops_until_loss;
}

void nand_inject_program_fail(nand_t *n, uint32_t block)
{
    if (block < NAND_NUM_BLOCKS)
        n->blocks[block].inject_program_fail = 1;
}

void nand_inject_erase_fail(nand_t *n, uint32_t block)
{
    if (block < NAND_NUM_BLOCKS)
        n->blocks[block].inject_erase_fail = 1;
}

void nand_set_read_noise(nand_t *n, uint32_t ppm)
{
    n->cfg.read_noise_ppm = ppm;
}

void nand_flip_bits(nand_t *n, uint32_t block, uint32_t page,
                    uint32_t offset, uint8_t mask)
{
    if (!addr_ok(block, page))
        return;
    nand_page_t *pg = &n->blocks[block].pages[page];
    if (offset < NAND_PAGE_SIZE)
        pg->data[offset] ^= mask;
    else if (offset < NAND_PAGE_SIZE + NAND_OOB_SIZE)
        pg->oob[offset - NAND_PAGE_SIZE] ^= mask;
}
