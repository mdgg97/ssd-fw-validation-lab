/*
 * ftl.h - Page-mapped Flash Translation Layer.
 *
 * Responsibilities:
 *   - logical-to-physical mapping (L2P) with out-of-place writes
 *   - greedy garbage collection
 *   - dynamic + static wear leveling
 *   - bad block management (factory and grown)
 *   - ECC + CRC protected pages, read reclaim (refresh)
 *   - power-loss safe mount by scanning sequence numbers in the OOB
 */
#ifndef SSD_FTL_H
#define SSD_FTL_H

#include <stdint.h>
#include <stdio.h>
#include "nand.h"

#define PPA_INVALID        0xFFFFFFFFu  /* LBA not mapped (reads zeros)     */
#define PPA_UNCORRECTABLE  0xFFFFFFFEu  /* data lost, reads fail until write */
#define BLOCK_NONE         0xFFFFFFFFu

typedef enum {
    FTL_OK = 0,
    FTL_ERR_RANGE,
    FTL_ERR_UNCORRECTABLE,
    FTL_ERR_NO_SPACE,
    FTL_ERR_READ_ONLY,
    FTL_ERR_POWER_LOSS,
    FTL_ERR_NOT_MOUNTED,
    FTL_ERR_IO
} ftl_status_t;

typedef enum {
    BLK_FREE = 0,
    BLK_ACTIVE,
    BLK_CLOSED,
    BLK_BAD
} ftl_block_state_t;

/* Counters that survive power cycles (kept in the simulated NVRAM). */
typedef struct {
    uint64_t host_page_writes;
    uint64_t host_page_reads;
    uint64_t nand_page_writes;     /* host + GC + WL + reclaim programs */
    uint64_t gc_runs;
    uint64_t gc_page_copies;
    uint64_t wl_runs;
    uint64_t read_reclaims;
    uint64_t ecc_corrected_bits;
    uint64_t ecc_uncorrectable;
    uint64_t grown_bad_blocks;
    uint64_t program_fails;
    uint64_t erase_fails;
    uint64_t trims;
} ftl_stats_t;

typedef struct ftl ftl_t;

ftl_t        *ftl_create(nand_t *nand, ftl_stats_t *persistent_stats,
                         int static_wl);
void          ftl_destroy(ftl_t *f);
void          ftl_set_trace(ftl_t *f, FILE *trace);

ftl_status_t  ftl_mount(ftl_t *f);
void          ftl_unmount(ftl_t *f);

ftl_status_t  ftl_write(ftl_t *f, uint32_t lba, const uint8_t *data);
ftl_status_t  ftl_read(ftl_t *f, uint32_t lba, uint8_t *data);
ftl_status_t  ftl_trim(ftl_t *f, uint32_t lba);

int           ftl_is_read_only(const ftl_t *f);
uint32_t      ftl_bad_block_count(const ftl_t *f);
uint32_t      ftl_free_block_count(const ftl_t *f);
uint32_t      ftl_mapped_lbas(const ftl_t *f);

/* Debug / white-box access for tests. */
uint32_t      ftl_lookup(const ftl_t *f, uint32_t lba);
int           ftl_block_state(const ftl_t *f, uint32_t block);
uint32_t      ftl_active_block(const ftl_t *f);
/* Returns 0 if internal mapping tables are consistent. */
int           ftl_check_consistency(const ftl_t *f);

#endif /* SSD_FTL_H */
