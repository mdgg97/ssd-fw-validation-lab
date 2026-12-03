/*
 * ftl.c - Page-mapped Flash Translation Layer.
 *
 * Page layout in the spare (OOB) area:
 *
 *   offset  size  content
 *   0       1     bad block marker (page 0 only, 0xFF = good)
 *   8       16    page metadata {lba, crc32, seq}
 *   24      64    Hamming SECDED parity over the 512 data bytes
 *   88      2     Hamming SECDED parity over the metadata
 *
 * Every program carries a monotonically increasing sequence number.
 * After an unexpected power loss the L2P table is rebuilt by scanning
 * all pages and keeping the newest valid copy of each LBA. Torn pages
 * fail ECC or the CRC (which covers data, lba and seq) and are ignored.
 */
#include "ftl.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

#include "crc32.h"
#include "ecc.h"
#include "trace.h"

#define OOB_META      8u
#define OOB_META_SIZE 16u
#define OOB_DATA_ECC  24u
#define OOB_META_ECC  (OOB_DATA_ECC + ECC_PARITY_BYTES(NAND_PAGE_SIZE))
#define LBA_NONE      0xFFFFFFFFu
#define PPB           NAND_PAGES_PER_BLOCK

_Static_assert(OOB_META_ECC + ECC_PARITY_BYTES(OOB_META_SIZE) <= NAND_OOB_SIZE,
               "OOB layout does not fit into the spare area");

typedef struct {
    uint32_t lba;
    uint32_t crc;
    uint64_t seq;
} page_meta_t;

_Static_assert(sizeof(page_meta_t) == OOB_META_SIZE, "metadata size");

typedef enum { PG_ERASED, PG_VALID, PG_CORRUPT } page_kind_t;

struct ftl {
    nand_t      *nand;
    ftl_stats_t *st;
    FILE        *trace;
    uint32_t     l2p[FTL_NUM_LBAS];
    uint32_t     p2l[NAND_TOTAL_PAGES];
    uint64_t     scan_seq[FTL_NUM_LBAS];
    uint8_t      scan_corrected[FTL_NUM_LBAS];
    uint16_t     valid[NAND_NUM_BLOCKS];
    uint8_t      state[NAND_NUM_BLOCKS];
    uint32_t     active;
    uint32_t     wp;
    uint64_t     seq;
    uint32_t     allocs_since_wl;
    int          wl_pending;
    int          static_wl;
    int          read_only;
    int          mounted;
};

#define TRACE(f, ...) \
    trace_write((f)->trace, nand_time_us((f)->nand), "EVT", __VA_ARGS__)

static inline uint32_t ppa_of(uint32_t b, uint32_t p) { return b * PPB + p; }
static inline uint32_t blk_of(uint32_t ppa) { return ppa / PPB; }
static inline uint32_t pg_of(uint32_t ppa) { return ppa % PPB; }

static ftl_status_t from_nand(nand_status_t s)
{
    switch (s) {
    case NAND_OK:             return FTL_OK;
    case NAND_ERR_POWER_LOSS: return FTL_ERR_POWER_LOSS;
    default:                  return FTL_ERR_IO;
    }
}

/* ------------------------------------------------------------------ */
/* Page encoding                                                       */
/* ------------------------------------------------------------------ */

static int looks_erased(const uint8_t *data, const uint8_t *oob)
{
    uint32_t zeros = 0;
    for (uint32_t i = 0; i < NAND_PAGE_SIZE; i++) {
        zeros += 8u - (uint32_t)__builtin_popcount(data[i]);
        if (zeros > FTL_ERASED_MAX_ZEROS)
            return 0;
    }
    for (uint32_t i = 1; i < NAND_OOB_SIZE; i++) {
        zeros += 8u - (uint32_t)__builtin_popcount(oob[i]);
        if (zeros > FTL_ERASED_MAX_ZEROS)
            return 0;
    }
    return 1;
}

static uint32_t page_crc(const uint8_t *data, uint32_t lba, uint64_t seq)
{
    uint32_t c = crc32_update(0, data, NAND_PAGE_SIZE);
    c = crc32_update(c, &lba, sizeof(lba));
    return crc32_update(c, &seq, sizeof(seq));
}

static void build_oob(uint8_t *oob, const uint8_t *data, uint32_t lba,
                      uint64_t seq)
{
    page_meta_t m = { lba, page_crc(data, lba, seq), seq };
    memset(oob, 0xFF, NAND_OOB_SIZE);
    memcpy(oob + OOB_META, &m, sizeof(m));
    ecc_encode(data, NAND_PAGE_SIZE, oob + OOB_DATA_ECC);
    ecc_encode(oob + OOB_META, OOB_META_SIZE, oob + OOB_META_ECC);
}

static ftl_status_t read_phys(ftl_t *f, uint32_t ppa, uint8_t *data,
                              page_meta_t *meta, uint32_t *corrected,
                              page_kind_t *kind)
{
    uint8_t oob[NAND_OOB_SIZE];
    nand_status_t ns = nand_read_page(f->nand, blk_of(ppa), pg_of(ppa),
                                      data, oob);
    if (ns != NAND_OK)
        return from_nand(ns);

    *corrected = 0;
    if (looks_erased(data, oob)) {
        *kind = PG_ERASED;
        return FTL_OK;
    }

    uint8_t mbuf[OOB_META_SIZE];
    memcpy(mbuf, oob + OOB_META, sizeof(mbuf));
    ecc_result_t rm = ecc_decode(mbuf, sizeof(mbuf), oob + OOB_META_ECC,
                                 corrected);
    ecc_result_t rd = ecc_decode(data, NAND_PAGE_SIZE, oob + OOB_DATA_ECC,
                                 corrected);
    memcpy(meta, mbuf, sizeof(*meta));
    f->st->ecc_corrected_bits += *corrected;

    if (rm == ECC_UNCORRECTABLE || rd == ECC_UNCORRECTABLE ||
        meta->lba >= FTL_NUM_LBAS ||
        meta->crc != page_crc(data, meta->lba, meta->seq)) {
        *kind = PG_CORRUPT;
        return FTL_OK;
    }
    *kind = PG_VALID;
    return FTL_OK;
}

/* ------------------------------------------------------------------ */
/* Mapping                                                             */
/* ------------------------------------------------------------------ */

static void unmap_lba(ftl_t *f, uint32_t lba)
{
    uint32_t old = f->l2p[lba];
    if (old < NAND_TOTAL_PAGES) {
        f->p2l[old] = LBA_NONE;
        f->valid[blk_of(old)]--;
    }
    f->l2p[lba] = PPA_INVALID;
}

static void map_lba(ftl_t *f, uint32_t lba, uint32_t ppa)
{
    unmap_lba(f, lba);
    f->l2p[lba] = ppa;
    f->p2l[ppa] = lba;
    f->valid[blk_of(ppa)]++;
}

static uint32_t count_state(const ftl_t *f, ftl_block_state_t s)
{
    uint32_t n = 0;
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        n += f->state[b] == s;
    return n;
}

static void update_read_only(ftl_t *f)
{
    uint32_t good = NAND_NUM_BLOCKS - count_state(f, BLK_BAD);
    if (!f->read_only && good < FTL_USER_BLOCKS + FTL_MIN_SPARE_BLOCKS) {
        f->read_only = 1;
        TRACE(f, "type=READ_ONLY good_blocks=%u", good);
    }
}

/* ------------------------------------------------------------------ */
/* Block allocation, program path, bad block handling                  */
/* ------------------------------------------------------------------ */

static ftl_status_t program_mapped(ftl_t *f, uint32_t lba,
                                   const uint8_t *data);

static ftl_status_t alloc_block(ftl_t *f)
{
    for (;;) {
        /* Dynamic wear leveling: use the least worn free block. */
        uint32_t best = BLOCK_NONE, best_ec = UINT32_MAX;
        for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++) {
            uint32_t ec = nand_erase_count(f->nand, b);
            if (f->state[b] == BLK_FREE && ec < best_ec) {
                best = b;
                best_ec = ec;
            }
        }
        if (best == BLOCK_NONE) {
            /* No erasable block left: the drive cannot make progress any
             * more. Protect the data that is still readable. */
            if (!f->read_only) {
                f->read_only = 1;
                TRACE(f, "type=READ_ONLY reason=NO_FREE_BLOCKS");
            }
            return FTL_ERR_NO_SPACE;
        }

        nand_status_t ns = nand_erase_block(f->nand, best);
        if (ns == NAND_ERR_ERASE_FAIL) {
            f->st->erase_fails++;
            f->st->grown_bad_blocks++;
            f->state[best] = BLK_BAD;
            nand_mark_bad(f->nand, best);
            TRACE(f, "type=BAD_BLOCK block=%u reason=ERASE_FAIL ec=%u",
                  best, best_ec);
            update_read_only(f);
            continue;
        }
        if (ns != NAND_OK)
            return from_nand(ns);

        f->state[best] = BLK_ACTIVE;
        f->active = best;
        f->wp = 0;
        if (++f->allocs_since_wl >= FTL_WL_CHECK_INTERVAL) {
            f->allocs_since_wl = 0;
            f->wl_pending = 1;
        }
        return FTL_OK;
    }
}

/* Move every still-mapped page out of block b. */
static ftl_status_t evacuate(ftl_t *f, uint32_t b)
{
    uint8_t data[NAND_PAGE_SIZE];
    page_meta_t m;
    uint32_t corr;
    page_kind_t kind;

    for (uint32_t p = 0; p < PPB; p++) {
        uint32_t ppa = ppa_of(b, p);
        uint32_t lba = f->p2l[ppa];
        if (lba == LBA_NONE)
            continue;
        ftl_status_t s = read_phys(f, ppa, data, &m, &corr, &kind);
        if (s != FTL_OK)
            return s;
        if (kind == PG_VALID && m.lba == lba) {
            s = program_mapped(f, lba, data);
            if (s != FTL_OK)
                return s;
            f->st->gc_page_copies++;
        } else {
            /* Remember the loss instead of silently returning zeros. */
            f->st->ecc_uncorrectable++;
            unmap_lba(f, lba);
            f->l2p[lba] = PPA_UNCORRECTABLE;
            TRACE(f, "type=DATA_LOSS lba=%u ppa=%u", lba, ppa);
        }
    }
    return FTL_OK;
}

static ftl_status_t handle_program_fail(ftl_t *f, uint32_t b)
{
    f->active = BLOCK_NONE;
    f->state[b] = BLK_BAD;          /* never allocate or GC it again */
    TRACE(f, "type=BAD_BLOCK block=%u reason=PROGRAM_FAIL ec=%u", b,
          nand_erase_count(f->nand, b));
    ftl_status_t s = evacuate(f, b);
    if (s == FTL_OK) {
        /* Only persist the marker once all data is safe elsewhere. */
        nand_mark_bad(f->nand, b);
        f->st->grown_bad_blocks++;
    }
    update_read_only(f);
    return s;
}

static ftl_status_t program_mapped(ftl_t *f, uint32_t lba,
                                   const uint8_t *data)
{
    for (int attempt = 0; attempt < 8; attempt++) {
        if (f->active == BLOCK_NONE || f->wp >= PPB) {
            if (f->active != BLOCK_NONE)
                f->state[f->active] = BLK_CLOSED;
            f->active = BLOCK_NONE;
            ftl_status_t s = alloc_block(f);
            if (s != FTL_OK)
                return s;
        }

        uint8_t oob[NAND_OOB_SIZE];
        build_oob(oob, data, lba, f->seq++);
        uint32_t b = f->active, p = f->wp++;
        nand_status_t ns = nand_program_page(f->nand, b, p, data, oob);

        if (ns == NAND_OK) {
            map_lba(f, lba, ppa_of(b, p));
            f->st->nand_page_writes++;
            return FTL_OK;
        }
        if (ns != NAND_ERR_PROGRAM_FAIL)
            return from_nand(ns);

        f->st->program_fails++;
        ftl_status_t s = handle_program_fail(f, b);
        if (s != FTL_OK)
            return s;
        /* retry on a fresh block */
    }
    return FTL_ERR_IO;
}

/* ------------------------------------------------------------------ */
/* Garbage collection and static wear leveling                         */
/* ------------------------------------------------------------------ */

static ftl_status_t collect_block(ftl_t *f, uint32_t victim, const char *why)
{
    TRACE(f, "type=%s victim=%u valid=%u ec=%u", why, victim,
          f->valid[victim], nand_erase_count(f->nand, victim));
    ftl_status_t s = evacuate(f, victim);
    if (s != FTL_OK)
        return s;
    f->state[victim] = BLK_FREE;    /* erased lazily on allocation */
    return FTL_OK;
}

static ftl_status_t ensure_free_blocks(ftl_t *f)
{
    for (int guard = 0; guard < (int)NAND_NUM_BLOCKS * 2; guard++) {
        if (count_state(f, BLK_FREE) >= FTL_GC_LOW_WATERMARK)
            return FTL_OK;

        /* Greedy policy: the closed block with the fewest valid pages. */
        uint32_t victim = BLOCK_NONE, min_valid = PPB;
        for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++) {
            if (f->state[b] == BLK_CLOSED && f->valid[b] < min_valid) {
                victim = b;
                min_valid = f->valid[b];
            }
        }
        if (victim == BLOCK_NONE)
            return FTL_OK;          /* nothing reclaimable right now */

        ftl_status_t s = collect_block(f, victim, "GC");
        if (s != FTL_OK)
            return s;
        f->st->gc_runs++;
    }
    return FTL_OK;
}

static ftl_status_t wear_level(ftl_t *f)
{
    f->wl_pending = 0;
    uint32_t max_ec = 0, min_ec = UINT32_MAX, cold = BLOCK_NONE;
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++) {
        if (f->state[b] == BLK_BAD)
            continue;
        uint32_t ec = nand_erase_count(f->nand, b);
        if (ec > max_ec)
            max_ec = ec;
        if (f->state[b] == BLK_CLOSED && ec < min_ec) {
            min_ec = ec;
            cold = b;
        }
    }
    if (cold == BLOCK_NONE || max_ec - min_ec <= FTL_WL_THRESHOLD)
        return FTL_OK;
    /* Cold data pins a young block: move it so the block gets reused. */
    f->st->wl_runs++;
    return collect_block(f, cold, "WEAR_LEVEL");
}

/* ------------------------------------------------------------------ */
/* Public API                                                          */
/* ------------------------------------------------------------------ */

ftl_t *ftl_create(nand_t *nand, ftl_stats_t *persistent_stats, int static_wl)
{
    ftl_t *f = calloc(1, sizeof(*f));
    if (!f)
        return NULL;
    f->nand = nand;
    f->st = persistent_stats;
    f->static_wl = static_wl;
    f->active = BLOCK_NONE;
    f->seq = 1;
    return f;
}

void ftl_destroy(ftl_t *f) { free(f); }
void ftl_set_trace(ftl_t *f, FILE *trace) { f->trace = trace; }

/*
 * Refresh copies that needed ECC correction during the mount scan and
 * still need it on a second read. Such persistent marginal bits are
 * typical for a program that was interrupted by power loss but still
 * passed the CRC: one more transient bit error in the same ECC word
 * would make the LBA uncorrectable. (Found by the randomized SPO +
 * read-noise stress test, see docs/FINDINGS.md.)
 */
static ftl_status_t mount_scrub(ftl_t *f)
{
    if (f->read_only)
        return FTL_OK;
    uint8_t data[NAND_PAGE_SIZE];
    page_meta_t m;
    uint32_t corr;
    page_kind_t kind;
    for (uint32_t lba = 0; lba < FTL_NUM_LBAS; lba++) {
        uint32_t ppa = f->l2p[lba];
        if (!f->scan_corrected[lba] || ppa >= NAND_TOTAL_PAGES)
            continue;
        ftl_status_t s = read_phys(f, ppa, data, &m, &corr, &kind);
        if (s != FTL_OK)
            return s;
        if (kind != PG_VALID || m.lba != lba || corr == 0)
            continue;
        TRACE(f, "type=MOUNT_SCRUB lba=%u ppa=%u bits=%u", lba, ppa, corr);
        s = ensure_free_blocks(f);
        if (s == FTL_OK)
            s = program_mapped(f, lba, data);
        if (s == FTL_ERR_POWER_LOSS)
            return s;
        if (s == FTL_OK)
            f->st->read_reclaims++;
    }
    return FTL_OK;
}

ftl_status_t ftl_mount(ftl_t *f)
{
    if (!nand_is_powered(f->nand))
        return FTL_ERR_POWER_LOSS;

    for (uint32_t i = 0; i < FTL_NUM_LBAS; i++) {
        f->l2p[i] = PPA_INVALID;
        f->scan_seq[i] = 0;
    }
    for (uint32_t i = 0; i < NAND_TOTAL_PAGES; i++)
        f->p2l[i] = LBA_NONE;
    memset(f->valid, 0, sizeof(f->valid));

    uint8_t data[NAND_PAGE_SIZE];
    page_meta_t m;
    uint32_t corr, corrupt = 0, bad = 0;
    page_kind_t kind;
    uint64_t max_seq = 0;

    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++) {
        if (nand_is_bad(f->nand, b)) {
            f->state[b] = BLK_BAD;
            bad++;
            continue;
        }
        f->state[b] = BLK_FREE;
        for (uint32_t p = 0; p < PPB; p++) {
            uint32_t ppa = ppa_of(b, p);
            ftl_status_t s = read_phys(f, ppa, data, &m, &corr, &kind);
            if (s != FTL_OK)
                return s;
            if (kind == PG_ERASED)
                continue;
            if (kind == PG_CORRUPT) {
                corrupt++;
                continue;
            }
            if (m.seq > max_seq)
                max_seq = m.seq;
            if (f->l2p[m.lba] == PPA_INVALID || m.seq > f->scan_seq[m.lba]) {
                f->l2p[m.lba] = ppa;
                f->scan_seq[m.lba] = m.seq;
                f->scan_corrected[m.lba] = corr != 0;
            }
        }
    }

    uint32_t mapped = 0;
    for (uint32_t lba = 0; lba < FTL_NUM_LBAS; lba++) {
        uint32_t ppa = f->l2p[lba];
        if (ppa < NAND_TOTAL_PAGES) {
            f->p2l[ppa] = lba;
            f->valid[blk_of(ppa)]++;
            mapped++;
        }
    }
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        if (f->state[b] != BLK_BAD)
            f->state[b] = f->valid[b] ? BLK_CLOSED : BLK_FREE;

    f->seq = max_seq + 1;
    f->active = BLOCK_NONE;
    f->wp = 0;
    f->wl_pending = 0;
    f->read_only = 0;
    update_read_only(f);
    f->mounted = 1;

    ftl_status_t s = mount_scrub(f);
    if (s != FTL_OK)
        return s;
    TRACE(f, "type=MOUNT bad_blocks=%u mapped=%u corrupt_pages=%u seq=%" PRIu64,
          bad, mapped, corrupt, f->seq);
    return FTL_OK;
}

void ftl_unmount(ftl_t *f)
{
    f->mounted = 0;
    f->active = BLOCK_NONE;
}

ftl_status_t ftl_write(ftl_t *f, uint32_t lba, const uint8_t *data)
{
    if (!f->mounted)
        return FTL_ERR_NOT_MOUNTED;
    if (lba >= FTL_NUM_LBAS)
        return FTL_ERR_RANGE;
    if (f->read_only)
        return FTL_ERR_READ_ONLY;

    ftl_status_t s = ensure_free_blocks(f);
    if (s == FTL_OK && f->static_wl && f->wl_pending) {
        s = wear_level(f);
        if (s == FTL_OK)
            s = ensure_free_blocks(f);
    }
    if (s != FTL_OK)
        return s;

    s = program_mapped(f, lba, data);
    if (s == FTL_OK)
        f->st->host_page_writes++;
    return s;
}

ftl_status_t ftl_read(ftl_t *f, uint32_t lba, uint8_t *data)
{
    if (!f->mounted)
        return FTL_ERR_NOT_MOUNTED;
    if (lba >= FTL_NUM_LBAS)
        return FTL_ERR_RANGE;

    f->st->host_page_reads++;
    uint32_t ppa = f->l2p[lba];
    if (ppa == PPA_INVALID) {
        memset(data, 0, NAND_PAGE_SIZE);   /* deallocated: reads zeros */
        return FTL_OK;
    }
    if (ppa == PPA_UNCORRECTABLE)
        return FTL_ERR_UNCORRECTABLE;

    page_meta_t m;
    uint32_t corr;
    page_kind_t kind;
    ftl_status_t s = read_phys(f, ppa, data, &m, &corr, &kind);
    if (s != FTL_OK)
        return s;
    if (kind != PG_VALID || m.lba != lba) {
        f->st->ecc_uncorrectable++;
        TRACE(f, "type=UNCORRECTABLE lba=%u ppa=%u", lba, ppa);
        return FTL_ERR_UNCORRECTABLE;
    }
    if (corr) {
        TRACE(f, "type=ECC_CORRECTED lba=%u ppa=%u bits=%u", lba, ppa, corr);
        if (corr >= FTL_READ_RECLAIM_BITS && !f->read_only) {
            /* Refresh weak data before it becomes uncorrectable. */
            f->st->read_reclaims++;
            TRACE(f, "type=READ_RECLAIM lba=%u ppa=%u bits=%u", lba, ppa, corr);
            s = ensure_free_blocks(f);
            if (s == FTL_OK)
                s = program_mapped(f, lba, data);
            if (s == FTL_ERR_POWER_LOSS)
                return s;
        }
    }
    return FTL_OK;
}

ftl_status_t ftl_trim(ftl_t *f, uint32_t lba)
{
    if (!f->mounted)
        return FTL_ERR_NOT_MOUNTED;
    if (lba >= FTL_NUM_LBAS)
        return FTL_ERR_RANGE;
    unmap_lba(f, lba);
    f->st->trims++;
    return FTL_OK;
}

int ftl_is_read_only(const ftl_t *f) { return f->read_only; }
uint32_t ftl_bad_block_count(const ftl_t *f) { return count_state(f, BLK_BAD); }
uint32_t ftl_free_block_count(const ftl_t *f) { return count_state(f, BLK_FREE); }

uint32_t ftl_mapped_lbas(const ftl_t *f)
{
    uint32_t n = 0;
    for (uint32_t i = 0; i < FTL_NUM_LBAS; i++)
        n += f->l2p[i] < NAND_TOTAL_PAGES;
    return n;
}

uint32_t ftl_lookup(const ftl_t *f, uint32_t lba)
{
    return lba < FTL_NUM_LBAS ? f->l2p[lba] : PPA_INVALID;
}

int ftl_block_state(const ftl_t *f, uint32_t block)
{
    return block < NAND_NUM_BLOCKS ? f->state[block] : -1;
}

uint32_t ftl_active_block(const ftl_t *f) { return f->active; }

int ftl_check_consistency(const ftl_t *f)
{
    uint16_t cnt[NAND_NUM_BLOCKS] = { 0 };
    for (uint32_t lba = 0; lba < FTL_NUM_LBAS; lba++) {
        uint32_t ppa = f->l2p[lba];
        if (ppa >= NAND_TOTAL_PAGES)
            continue;
        if (f->p2l[ppa] != lba)
            return 1;
        if (f->state[blk_of(ppa)] == BLK_FREE)
            return 2;
        cnt[blk_of(ppa)]++;
    }
    for (uint32_t ppa = 0; ppa < NAND_TOTAL_PAGES; ppa++) {
        uint32_t lba = f->p2l[ppa];
        if (lba != LBA_NONE && (lba >= FTL_NUM_LBAS || f->l2p[lba] != ppa))
            return 3;
    }
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++)
        if (cnt[b] != f->valid[b])
            return 4;
    return 0;
}
