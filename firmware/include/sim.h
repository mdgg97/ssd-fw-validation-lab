/*
 * sim.h - Device level API: power control, fault injection and the
 * NVMe command entry points. This is what the Python test harness
 * binds to through ctypes (libssdsim.so).
 */
#ifndef SSD_SIM_H
#define SSD_SIM_H

#include <stdint.h>
#include "nvme.h"

typedef struct {
    uint32_t endurance;
    uint32_t factory_bad_blocks;
    uint32_t read_noise_ppm;
    uint32_t seed;
    uint32_t static_wl;      /* 1 = enable static wear leveling */
} sim_config_t;

typedef struct {
    uint32_t page_size;
    uint32_t pages_per_block;
    uint32_t num_blocks;
    uint32_t num_lbas;
    uint32_t mdts_blocks;
} sim_geometry_t;

typedef struct sim sim_t;

sim_t   *sim_create(const sim_config_t *cfg);
void     sim_destroy(sim_t *s);
void     sim_geometry(sim_geometry_t *out);
int      sim_trace_open(sim_t *s, const char *path);
void     sim_trace_close(sim_t *s);

/* ---- power ----------------------------------------------------------- */
int      sim_power_on(sim_t *s);       /* 0 on success (FTL mounted)    */
void     sim_shutdown(sim_t *s);       /* orderly shutdown              */
void     sim_power_loss(sim_t *s);     /* abrupt power cut              */
int      sim_is_ready(const sim_t *s);

/* ---- NVMe ------------------------------------------------------------ */
uint16_t nvme_admin(sim_t *s, const nvme_cmd_t *cmd, nvme_cpl_t *cpl);
uint16_t nvme_io(sim_t *s, const nvme_cmd_t *cmd, nvme_cpl_t *cpl);

/* ---- fault injection ------------------------------------------------- */
void     sim_inject_power_loss(sim_t *s, uint32_t nand_ops);
void     sim_inject_program_fail(sim_t *s, uint32_t block);
void     sim_inject_erase_fail(sim_t *s, uint32_t block);
void     sim_set_read_noise(sim_t *s, uint32_t ppm);
void     sim_flip_bits(sim_t *s, uint32_t block, uint32_t page,
                       uint32_t offset, uint8_t mask);

/* ---- white-box debug access ----------------------------------------- */
uint32_t sim_debug_l2p(const sim_t *s, uint32_t lba);
uint32_t sim_debug_erase_count(const sim_t *s, uint32_t block);
int      sim_debug_block_state(const sim_t *s, uint32_t block);
uint32_t sim_debug_active_block(const sim_t *s);
int      sim_debug_consistency(const sim_t *s);
uint64_t sim_time_us(const sim_t *s);

#endif /* SSD_SIM_H */
