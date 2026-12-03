/*
 * nvme.h - NVMe-style host interface of the simulated SSD.
 *
 * A simplified subset of NVMe 1.4: one namespace, an admin and an I/O
 * command path, NVMe status codes (SCT/SC), Identify and the SMART /
 * Health Information log page. Commands are processed synchronously.
 */
#ifndef SSD_NVME_H
#define SSD_NVME_H

#include <stdint.h>

/* ---- opcodes --------------------------------------------------------- */
#define NVME_ADMIN_GET_LOG_PAGE  0x02
#define NVME_ADMIN_IDENTIFY      0x06

#define NVME_IO_FLUSH            0x00
#define NVME_IO_WRITE            0x01
#define NVME_IO_READ             0x02
#define NVME_IO_DSM              0x09   /* Dataset Management (deallocate) */

#define NVME_CNS_NAMESPACE       0x00
#define NVME_CNS_CONTROLLER      0x01
#define NVME_LOG_SMART           0x02

/* ---- status = (SCT << 8) | SC ---------------------------------------- */
#define NVME_SC_SUCCESS              0x0000
#define NVME_SC_INVALID_OPCODE       0x0001
#define NVME_SC_INVALID_FIELD        0x0002
#define NVME_SC_INTERNAL             0x0006
#define NVME_SC_ABORT_POWER_LOSS     0x0005
#define NVME_SC_INVALID_NS           0x000B
#define NVME_SC_NS_WRITE_PROTECTED   0x0020
#define NVME_SC_LBA_OUT_OF_RANGE     0x0080
#define NVME_SC_CAPACITY_EXCEEDED    0x0081
#define NVME_SC_NS_NOT_READY         0x0082
#define NVME_SC_WRITE_FAULT          0x0280  /* SCT 2: media error */
#define NVME_SC_UNRECOVERED_READ     0x0281

/* ---- commands / completions ------------------------------------------ */
typedef struct {
    uint8_t  opcode;
    uint8_t  rsvd;
    uint16_t cid;        /* command identifier, echoed in completion   */
    uint32_t nsid;
    uint64_t slba;       /* starting LBA                               */
    uint32_t nlb;        /* number of logical blocks, 0's based        */
    uint32_t cdw10;      /* CNS / log id / DSM range count (0's based) */
    void    *buf;        /* host data buffer                           */
    uint32_t buf_len;
    uint32_t rsvd2;
} nvme_cmd_t;

typedef struct {
    uint32_t result;
    uint16_t cid;
    uint16_t status;
} nvme_cpl_t;

typedef struct {
    uint32_t cattr;
    uint32_t nlb;        /* number of blocks (1's based, like NVMe)    */
    uint64_t slba;
} nvme_dsm_range_t;

/* Simplified Identify Controller data structure. */
typedef struct {
    char     sn[20];
    char     mn[40];
    char     fr[8];
    uint32_t nn;         /* number of namespaces                       */
    uint32_t mdts_blocks;
    uint8_t  vwc;        /* volatile write cache present               */
    uint8_t  rsvd[3];
} nvme_id_ctrl_t;

/* Simplified Identify Namespace data structure. */
typedef struct {
    uint64_t nsze;
    uint64_t ncap;
    uint64_t nuse;
    uint32_t lba_size;
    uint32_t rsvd;
} nvme_id_ns_t;

/* SMART / Health log. Standard fields first, then vendor specific. */
typedef struct {
    uint8_t  critical_warning;   /* bit0 spare, bit2 reliability, bit3 RO */
    uint8_t  available_spare;    /* percent                                */
    uint8_t  available_spare_threshold;
    uint8_t  percentage_used;
    uint32_t rsvd;
    uint64_t data_units_read;    /* in 1000 * 512 byte units               */
    uint64_t data_units_written;
    uint64_t host_read_commands;
    uint64_t host_write_commands;
    uint64_t power_cycles;
    uint64_t unsafe_shutdowns;
    uint64_t media_errors;
    /* vendor specific */
    uint64_t nand_page_writes;
    uint64_t host_page_writes;
    uint64_t gc_runs;
    uint64_t wl_runs;
    uint64_t read_reclaims;
    uint64_t ecc_corrected_bits;
    uint64_t grown_bad_blocks;
    uint64_t bad_blocks_total;
    uint32_t erase_count_min;
    uint32_t erase_count_max;
    uint32_t erase_count_avg;
    uint32_t rsvd2;
} nvme_smart_log_t;

#endif /* SSD_NVME_H */
