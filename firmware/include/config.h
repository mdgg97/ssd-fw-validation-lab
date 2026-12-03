/*
 * config.h - Geometry and tuning parameters of the simulated SSD.
 *
 * The geometry is intentionally small so that full-device tests
 * (fill, GC storms, wear-out) run in seconds on a CI runner.
 */
#ifndef SSD_CONFIG_H
#define SSD_CONFIG_H

/* ---- NAND geometry ---------------------------------------------------- */
#define NAND_PAGE_SIZE        512u   /* user data bytes per page            */
#define NAND_OOB_SIZE         96u    /* spare area bytes per page           */
#define NAND_PAGES_PER_BLOCK  32u
#define NAND_NUM_BLOCKS       64u
#define NAND_TOTAL_PAGES      (NAND_PAGES_PER_BLOCK * NAND_NUM_BLOCKS)

/* ---- NAND timing model (simulated microseconds) ----------------------- */
#define NAND_T_READ_US        50u
#define NAND_T_PROG_US        400u
#define NAND_T_ERASE_US       3000u
#define CTRL_T_CMD_US         5u     /* controller overhead per command     */

/* ---- FTL -------------------------------------------------------------- */
#define FTL_LBA_SIZE          NAND_PAGE_SIZE
#define FTL_NUM_LBAS          1536u  /* 48 blocks of user capacity          */
#define FTL_USER_BLOCKS       (FTL_NUM_LBAS / NAND_PAGES_PER_BLOCK)
#define FTL_GC_LOW_WATERMARK  3u     /* start GC below this many free blks  */
#define FTL_MIN_SPARE_BLOCKS  4u     /* fewer spares -> read-only mode      */
#define FTL_READ_RECLAIM_BITS 3u     /* corrected bits that trigger refresh */
#define FTL_WL_CHECK_INTERVAL 8u     /* block allocations between WL checks */
#define FTL_WL_THRESHOLD      12u    /* max-min erase count before WL moves */
#define FTL_ERASED_MAX_ZEROS  8u     /* bit errors tolerated in erased page */

/* ---- NVMe front end --------------------------------------------------- */
#define NVME_MDTS_BLOCKS      64u    /* max blocks per I/O command          */
#define NVME_NSID             1u

#define FW_REVISION           "1.3.0"
#define FW_MODEL              "SB-SIM NVMe 768K"

#endif /* SSD_CONFIG_H */
