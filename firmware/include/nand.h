/*
 * nand.h - Behavioural model of a raw NAND flash die.
 *
 * Models the physical rules a controller firmware has to obey
 * (erase-before-program, block-granular erase, limited endurance)
 * and offers hooks for fault injection: power loss in the middle of
 * an operation, program/erase failures, retention bit errors and
 * transient read noise.
 */
#ifndef SSD_NAND_H
#define SSD_NAND_H

#include <stdint.h>
#include "config.h"

typedef enum {
    NAND_OK = 0,
    NAND_ERR_ADDR,
    NAND_ERR_NOT_ERASED,     /* program on an already programmed page */
    NAND_ERR_PROGRAM_FAIL,   /* status register reports program fail   */
    NAND_ERR_ERASE_FAIL,     /* status register reports erase fail     */
    NAND_ERR_POWER_LOSS      /* power dropped, operation aborted       */
} nand_status_t;

typedef struct {
    uint32_t endurance;          /* P/E cycles until erase starts failing */
    uint32_t factory_bad_blocks; /* bad blocks marked at "manufacturing"  */
    uint32_t read_noise_ppm;     /* chance per page read of 1 bit flip    */
    uint32_t seed;               /* RNG seed for reproducible runs        */
} nand_config_t;

typedef struct {
    uint64_t reads;
    uint64_t programs;
    uint64_t erases;
    uint64_t program_fails;
    uint64_t erase_fails;
    uint64_t read_bitflips;      /* transient flips injected on reads     */
} nand_stats_t;

typedef struct nand nand_t;

nand_t       *nand_create(const nand_config_t *cfg);
void          nand_destroy(nand_t *n);

nand_status_t nand_read_page(nand_t *n, uint32_t block, uint32_t page,
                             uint8_t *data, uint8_t *oob);
nand_status_t nand_program_page(nand_t *n, uint32_t block, uint32_t page,
                                const uint8_t *data, const uint8_t *oob);
nand_status_t nand_erase_block(nand_t *n, uint32_t block);

int           nand_is_bad(const nand_t *n, uint32_t block);
void          nand_mark_bad(nand_t *n, uint32_t block);
uint32_t      nand_erase_count(const nand_t *n, uint32_t block);
uint64_t      nand_time_us(const nand_t *n);
void          nand_advance_time(nand_t *n, uint32_t us);
void          nand_get_stats(const nand_t *n, nand_stats_t *out);

/* ---- power ----------------------------------------------------------- */
void          nand_power_off(nand_t *n);
void          nand_power_on(nand_t *n);
int           nand_is_powered(const nand_t *n);

/* ---- fault injection ------------------------------------------------- */
/* Cut power during the n-th following program/erase (n >= 1, 0 = off). */
void          nand_inject_power_loss(nand_t *n, uint32_t ops_until_loss);
void          nand_inject_program_fail(nand_t *n, uint32_t block);
void          nand_inject_erase_fail(nand_t *n, uint32_t block);
void          nand_set_read_noise(nand_t *n, uint32_t ppm);
/* Flip stored bits: offset indexes data[0..PAGE) followed by oob[0..OOB). */
void          nand_flip_bits(nand_t *n, uint32_t block, uint32_t page,
                             uint32_t offset, uint8_t mask);

#endif /* SSD_NAND_H */
