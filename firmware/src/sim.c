/*
 * sim.c - Device model: NVMe command processing on top of the FTL,
 * power state handling, persistent SMART counters and trace output.
 */
#include "sim.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "ftl.h"
#include "nand.h"
#include "trace.h"

struct sim {
    sim_config_t cfg;
    nand_t      *nand;
    ftl_t       *ftl;
    FILE        *trace;
    int          ready;
    int          clean;            /* last power-down was orderly */
    /* Persistent counters (modelled as controller NVRAM). */
    ftl_stats_t  stats;
    uint64_t     power_cycles;
    uint64_t     unsafe_shutdowns;
    uint64_t     host_read_cmds;
    uint64_t     host_write_cmds;
    uint64_t     blocks_read;
    uint64_t     blocks_written;
    uint64_t     media_errors;
};

#define EVT(s, ...) trace_write((s)->trace, nand_time_us((s)->nand), "EVT", __VA_ARGS__)

/* ------------------------------------------------------------------ */
/* Lifecycle and power                                                 */
/* ------------------------------------------------------------------ */

sim_t *sim_create(const sim_config_t *cfg)
{
    sim_t *s = calloc(1, sizeof(*s));
    if (!s)
        return NULL;
    s->cfg = *cfg;
    if (s->cfg.endurance == 0)
        s->cfg.endurance = 3000;
    nand_config_t nc = {
        .endurance = s->cfg.endurance,
        .factory_bad_blocks = cfg->factory_bad_blocks,
        .read_noise_ppm = cfg->read_noise_ppm,
        .seed = cfg->seed,
    };
    s->nand = nand_create(&nc);
    s->ftl = s->nand ? ftl_create(s->nand, &s->stats, (int)cfg->static_wl) : NULL;
    if (!s->ftl) {
        nand_destroy(s->nand);
        free(s);
        return NULL;
    }
    s->clean = 1;
    if (sim_power_on(s) != 0) {
        sim_destroy(s);
        return NULL;
    }
    return s;
}

void sim_destroy(sim_t *s)
{
    if (!s)
        return;
    sim_trace_close(s);
    ftl_destroy(s->ftl);
    nand_destroy(s->nand);
    free(s);
}

void sim_geometry(sim_geometry_t *g)
{
    g->page_size = NAND_PAGE_SIZE;
    g->pages_per_block = NAND_PAGES_PER_BLOCK;
    g->num_blocks = NAND_NUM_BLOCKS;
    g->num_lbas = FTL_NUM_LBAS;
    g->mdts_blocks = NVME_MDTS_BLOCKS;
}

int sim_trace_open(sim_t *s, const char *path)
{
    sim_trace_close(s);
    s->trace = fopen(path, "w");
    if (!s->trace)
        return -1;
    ftl_set_trace(s->ftl, s->trace);
    return 0;
}

void sim_trace_close(sim_t *s)
{
    if (s->trace) {
        fclose(s->trace);
        s->trace = NULL;
    }
    ftl_set_trace(s->ftl, NULL);
}

int sim_power_on(sim_t *s)
{
    if (s->ready)
        return 0;
    nand_power_on(s->nand);
    if (!s->clean)
        s->unsafe_shutdowns++;
    s->power_cycles++;
    s->clean = 0;
    EVT(s, "type=POWER_ON cycle=%" PRIu64 " unsafe=%" PRIu64,
        s->power_cycles, s->unsafe_shutdowns);
    ftl_status_t rc = ftl_mount(s->ftl);
    s->ready = rc == FTL_OK;
    return s->ready ? 0 : -1;
}

void sim_shutdown(sim_t *s)
{
    if (!s->ready)
        return;
    EVT(s, "type=SHUTDOWN");
    ftl_unmount(s->ftl);
    nand_power_off(s->nand);
    s->ready = 0;
    s->clean = 1;
    if (s->trace)
        fflush(s->trace);
}

void sim_power_loss(sim_t *s)
{
    EVT(s, "type=POWER_LOSS");
    ftl_unmount(s->ftl);
    nand_power_off(s->nand);
    s->ready = 0;
    if (s->trace)
        fflush(s->trace);
}

int sim_is_ready(const sim_t *s) { return s->ready; }

/* ------------------------------------------------------------------ */
/* NVMe helpers                                                        */
/* ------------------------------------------------------------------ */

static uint16_t ftl_to_nvme(ftl_status_t rc, int is_write)
{
    switch (rc) {
    case FTL_OK:                return NVME_SC_SUCCESS;
    case FTL_ERR_RANGE:         return NVME_SC_LBA_OUT_OF_RANGE;
    case FTL_ERR_UNCORRECTABLE: return NVME_SC_UNRECOVERED_READ;
    case FTL_ERR_NO_SPACE:      return NVME_SC_CAPACITY_EXCEEDED;
    case FTL_ERR_READ_ONLY:     return NVME_SC_NS_WRITE_PROTECTED;
    case FTL_ERR_POWER_LOSS:    return NVME_SC_ABORT_POWER_LOSS;
    case FTL_ERR_NOT_MOUNTED:   return NVME_SC_NS_NOT_READY;
    default:                    return is_write ? NVME_SC_WRITE_FAULT
                                                : NVME_SC_INTERNAL;
    }
}

static const char *io_name(uint8_t op)
{
    switch (op) {
    case NVME_IO_FLUSH: return "FLUSH";
    case NVME_IO_WRITE: return "WRITE";
    case NVME_IO_READ:  return "READ";
    case NVME_IO_DSM:   return "DSM";
    default:            return "UNKNOWN";
    }
}

static const char *admin_name(uint8_t op)
{
    switch (op) {
    case NVME_ADMIN_IDENTIFY:     return "IDENTIFY";
    case NVME_ADMIN_GET_LOG_PAGE: return "GET_LOG_PAGE";
    default:                      return "UNKNOWN";
    }
}

static int range_ok(uint64_t slba, uint64_t nblocks)
{
    return slba < FTL_NUM_LBAS && nblocks <= FTL_NUM_LBAS - slba;
}

/* ------------------------------------------------------------------ */
/* I/O commands                                                        */
/* ------------------------------------------------------------------ */

static uint16_t do_rw(sim_t *s, const nvme_cmd_t *c, int is_write)
{
    uint32_t n = c->nlb + 1u;
    if (c->nlb >= NVME_MDTS_BLOCKS)
        return NVME_SC_INVALID_FIELD;
    if (!range_ok(c->slba, n))
        return NVME_SC_LBA_OUT_OF_RANGE;
    if (!c->buf || c->buf_len < n * FTL_LBA_SIZE)
        return NVME_SC_INVALID_FIELD;

    uint8_t *buf = c->buf;
    ftl_status_t rc = FTL_OK;
    uint32_t done = 0;
    if (is_write)
        s->host_write_cmds++;
    else
        s->host_read_cmds++;

    for (; done < n; done++) {
        uint32_t lba = (uint32_t)c->slba + done;
        uint8_t *p = buf + (size_t)done * FTL_LBA_SIZE;
        rc = is_write ? ftl_write(s->ftl, lba, p) : ftl_read(s->ftl, lba, p);
        if (rc != FTL_OK)
            break;
    }
    if (is_write)
        s->blocks_written += done;
    else
        s->blocks_read += done;

    if (rc == FTL_ERR_UNCORRECTABLE)
        s->media_errors++;
    if (rc == FTL_ERR_POWER_LOSS)
        sim_power_loss(s);
    return ftl_to_nvme(rc, is_write);
}

static uint16_t do_dsm(sim_t *s, const nvme_cmd_t *c)
{
    uint32_t nr = (c->cdw10 & 0xFFu) + 1u;
    if (!c->buf || c->buf_len < nr * sizeof(nvme_dsm_range_t))
        return NVME_SC_INVALID_FIELD;
    const nvme_dsm_range_t *r = c->buf;
    for (uint32_t i = 0; i < nr; i++)
        if (!range_ok(r[i].slba, r[i].nlb))
            return NVME_SC_LBA_OUT_OF_RANGE;
    for (uint32_t i = 0; i < nr; i++)
        for (uint32_t k = 0; k < r[i].nlb; k++)
            ftl_trim(s->ftl, (uint32_t)r[i].slba + k);
    return NVME_SC_SUCCESS;
}

static uint16_t process_io(sim_t *s, const nvme_cmd_t *c)
{
    if (!s->ready)
        return NVME_SC_NS_NOT_READY;
    if (c->nsid != NVME_NSID)
        return NVME_SC_INVALID_NS;
    switch (c->opcode) {
    case NVME_IO_FLUSH: return NVME_SC_SUCCESS;  /* no volatile cache */
    case NVME_IO_WRITE: return do_rw(s, c, 1);
    case NVME_IO_READ:  return do_rw(s, c, 0);
    case NVME_IO_DSM:   return do_dsm(s, c);
    default:            return NVME_SC_INVALID_OPCODE;
    }
}

uint16_t nvme_io(sim_t *s, const nvme_cmd_t *cmd, nvme_cpl_t *cpl)
{
    uint64_t t0 = nand_time_us(s->nand);
    nand_advance_time(s->nand, CTRL_T_CMD_US);
    uint16_t st = process_io(s, cmd);
    uint64_t t1 = nand_time_us(s->nand);
    cpl->cid = cmd->cid;
    cpl->status = st;
    cpl->result = 0;
    trace_write(s->trace, t1, "CMD",
                "q=IO op=%s cid=%u nsid=%u slba=%" PRIu64 " nlb=%u status=0x%04X lat_us=%" PRIu64,
                io_name(cmd->opcode), cmd->cid, cmd->nsid, cmd->slba, cmd->nlb,
                st, t1 - t0);
    return st;
}

/* ------------------------------------------------------------------ */
/* Admin commands                                                      */
/* ------------------------------------------------------------------ */

static void fill_smart(sim_t *s, nvme_smart_log_t *l)
{
    memset(l, 0, sizeof(*l));
    uint32_t ec_min = UINT32_MAX, ec_max = 0, good = 0;
    uint64_t ec_sum = 0;
    for (uint32_t b = 0; b < NAND_NUM_BLOCKS; b++) {
        if (ftl_block_state(s->ftl, b) == BLK_BAD)
            continue;
        uint32_t ec = nand_erase_count(s->nand, b);
        ec_min = ec < ec_min ? ec : ec_min;
        ec_max = ec > ec_max ? ec : ec_max;
        ec_sum += ec;
        good++;
    }
    if (!good)
        ec_min = 0;
    uint32_t ec_avg = good ? (uint32_t)(ec_sum / good) : 0;

    const uint32_t spare_total = NAND_NUM_BLOCKS - FTL_USER_BLOCKS;
    uint32_t spare = good > FTL_USER_BLOCKS ? good - FTL_USER_BLOCKS : 0;
    l->available_spare = (uint8_t)(spare * 100u / spare_total);
    l->available_spare_threshold =
        (uint8_t)(FTL_MIN_SPARE_BLOCKS * 100u / spare_total);
    uint32_t used = ec_avg * 100u / s->cfg.endurance;
    l->percentage_used = (uint8_t)(used > 255u ? 255u : used);

    if (l->available_spare < l->available_spare_threshold)
        l->critical_warning |= 0x01;
    if (s->stats.ecc_uncorrectable)
        l->critical_warning |= 0x04;
    if (ftl_is_read_only(s->ftl))
        l->critical_warning |= 0x08;

    l->data_units_read = (s->blocks_read + 999u) / 1000u;
    l->data_units_written = (s->blocks_written + 999u) / 1000u;
    l->host_read_commands = s->host_read_cmds;
    l->host_write_commands = s->host_write_cmds;
    l->power_cycles = s->power_cycles;
    l->unsafe_shutdowns = s->unsafe_shutdowns;
    l->media_errors = s->media_errors;

    l->nand_page_writes = s->stats.nand_page_writes;
    l->host_page_writes = s->stats.host_page_writes;
    l->gc_runs = s->stats.gc_runs;
    l->wl_runs = s->stats.wl_runs;
    l->read_reclaims = s->stats.read_reclaims;
    l->ecc_corrected_bits = s->stats.ecc_corrected_bits;
    l->grown_bad_blocks = s->stats.grown_bad_blocks;
    l->bad_blocks_total = ftl_bad_block_count(s->ftl);
    l->erase_count_min = ec_min;
    l->erase_count_max = ec_max;
    l->erase_count_avg = ec_avg;
}

static void copy_padded(char *dst, size_t n, const char *src)
{
    memset(dst, ' ', n);              /* NVMe strings are space padded */
    size_t len = strlen(src);
    memcpy(dst, src, len < n ? len : n);
}

static uint16_t process_admin(sim_t *s, const nvme_cmd_t *c)
{
    if (!s->ready)
        return NVME_SC_NS_NOT_READY;

    switch (c->opcode) {
    case NVME_ADMIN_IDENTIFY: {
        uint8_t cns = c->cdw10 & 0xFFu;
        if (cns == NVME_CNS_CONTROLLER) {
            if (!c->buf || c->buf_len < sizeof(nvme_id_ctrl_t))
                return NVME_SC_INVALID_FIELD;
            nvme_id_ctrl_t id;
            char sn[21];
            memset(&id, 0, sizeof(id));
            snprintf(sn, sizeof(sn), "SBSIM%08X", s->cfg.seed);
            copy_padded(id.sn, sizeof(id.sn), sn);
            copy_padded(id.mn, sizeof(id.mn), FW_MODEL);
            copy_padded(id.fr, sizeof(id.fr), FW_REVISION);
            id.nn = 1;
            id.mdts_blocks = NVME_MDTS_BLOCKS;
            id.vwc = 0;
            memcpy(c->buf, &id, sizeof(id));
            return NVME_SC_SUCCESS;
        }
        if (cns == NVME_CNS_NAMESPACE) {
            if (c->nsid != NVME_NSID)
                return NVME_SC_INVALID_NS;
            if (!c->buf || c->buf_len < sizeof(nvme_id_ns_t))
                return NVME_SC_INVALID_FIELD;
            nvme_id_ns_t ns = {
                .nsze = FTL_NUM_LBAS,
                .ncap = FTL_NUM_LBAS,
                .nuse = ftl_mapped_lbas(s->ftl),
                .lba_size = FTL_LBA_SIZE,
            };
            memcpy(c->buf, &ns, sizeof(ns));
            return NVME_SC_SUCCESS;
        }
        return NVME_SC_INVALID_FIELD;
    }
    case NVME_ADMIN_GET_LOG_PAGE: {
        if ((c->cdw10 & 0xFFu) != NVME_LOG_SMART)
            return NVME_SC_INVALID_FIELD;
        if (!c->buf || c->buf_len < sizeof(nvme_smart_log_t))
            return NVME_SC_INVALID_FIELD;
        nvme_smart_log_t l;
        fill_smart(s, &l);
        memcpy(c->buf, &l, sizeof(l));
        return NVME_SC_SUCCESS;
    }
    default:
        return NVME_SC_INVALID_OPCODE;
    }
}

uint16_t nvme_admin(sim_t *s, const nvme_cmd_t *cmd, nvme_cpl_t *cpl)
{
    uint64_t t0 = nand_time_us(s->nand);
    nand_advance_time(s->nand, CTRL_T_CMD_US);
    uint16_t st = process_admin(s, cmd);
    uint64_t t1 = nand_time_us(s->nand);
    cpl->cid = cmd->cid;
    cpl->status = st;
    cpl->result = 0;
    trace_write(s->trace, t1, "CMD",
                "q=ADMIN op=%s cid=%u nsid=%u cdw10=0x%X status=0x%04X lat_us=%" PRIu64,
                admin_name(cmd->opcode), cmd->cid, cmd->nsid, cmd->cdw10, st,
                t1 - t0);
    return st;
}

/* ------------------------------------------------------------------ */
/* Fault injection and debug access                                    */
/* ------------------------------------------------------------------ */

void sim_inject_power_loss(sim_t *s, uint32_t n) { nand_inject_power_loss(s->nand, n); }
void sim_inject_program_fail(sim_t *s, uint32_t b) { nand_inject_program_fail(s->nand, b); }
void sim_inject_erase_fail(sim_t *s, uint32_t b) { nand_inject_erase_fail(s->nand, b); }
void sim_set_read_noise(sim_t *s, uint32_t ppm) { nand_set_read_noise(s->nand, ppm); }

void sim_flip_bits(sim_t *s, uint32_t block, uint32_t page, uint32_t offset,
                   uint8_t mask)
{
    nand_flip_bits(s->nand, block, page, offset, mask);
}

uint32_t sim_debug_l2p(const sim_t *s, uint32_t lba) { return ftl_lookup(s->ftl, lba); }
uint32_t sim_debug_erase_count(const sim_t *s, uint32_t b) { return nand_erase_count(s->nand, b); }
int sim_debug_block_state(const sim_t *s, uint32_t b) { return ftl_block_state(s->ftl, b); }
uint32_t sim_debug_active_block(const sim_t *s) { return ftl_active_block(s->ftl); }
int sim_debug_consistency(const sim_t *s) { return ftl_check_consistency(s->ftl); }
uint64_t sim_time_us(const sim_t *s) { return nand_time_us(s->nand); }
