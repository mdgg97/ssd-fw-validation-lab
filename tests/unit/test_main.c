#include <string.h>

#include "unit.h"

int unit_failures;
const char *unit_current;

#define DECL(name) void name(void);
#define LIST(X)                                  \
    X(test_ecc_clean_roundtrip)                  \
    X(test_ecc_corrects_every_single_data_bit)   \
    X(test_ecc_corrects_parity_bit_errors)       \
    X(test_ecc_detects_all_double_bit_errors)    \
    X(test_ecc_buffer_counts_corrections)        \
    X(test_crc32_reference_vector)               \
    X(test_nand_erased_page_reads_ff)            \
    X(test_nand_program_read_and_no_overwrite)   \
    X(test_nand_factory_bad_blocks)              \
    X(test_nand_wears_out_at_endurance)          \
    X(test_nand_power_loss_injection)            \
    X(test_nand_injected_failures)               \
    X(test_ftl_unwritten_reads_zero)             \
    X(test_ftl_range_checks)                     \
    X(test_ftl_overwrite_with_gc_keeps_data)     \
    X(test_ftl_remount_rebuilds_mapping)         \
    X(test_ftl_program_fail_retires_block)       \
    X(test_ftl_trim_unmaps)                      \
    X(test_ftl_single_bit_error_corrected)

LIST(DECL)

#define ENTRY(name) { #name, name },
static const unit_case_t cases[] = { LIST(ENTRY) };

int main(int argc, char **argv)
{
    const char *filter = argc > 1 ? argv[1] : NULL;
    int run = 0, failed = 0;
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        if (filter && !strstr(cases[i].name, filter))
            continue;
        int before = unit_failures;
        unit_current = cases[i].name;
        cases[i].fn();
        run++;
        if (unit_failures != before) {
            failed++;
            printf("[FAIL] %s\n", cases[i].name);
        } else {
            printf("[ OK ] %s\n", cases[i].name);
        }
    }
    printf("\n%d tests, %d passed, %d failed\n", run, run - failed, failed);
    return failed ? 1 : 0;
}
