/*
 * ecc.h - Hamming(72,64) SECDED error correction.
 *
 * Every 8 data bytes get one parity byte: single-bit errors are
 * corrected, double-bit errors are detected.
 */
#ifndef SSD_ECC_H
#define SSD_ECC_H

#include <stddef.h>
#include <stdint.h>

#define ECC_WORD_BYTES 8u
#define ECC_PARITY_BYTES(len) ((len) / ECC_WORD_BYTES)

typedef enum {
    ECC_CLEAN = 0,
    ECC_CORRECTED = 1,
    ECC_UNCORRECTABLE = -1
} ecc_result_t;

uint8_t      ecc_encode_word(uint64_t data);
ecc_result_t ecc_decode_word(uint64_t *data, uint8_t parity);

/* len must be a multiple of 8. parity must hold len/8 bytes. */
void         ecc_encode(const uint8_t *buf, size_t len, uint8_t *parity);
/* Corrects buf in place. *corrected_bits is incremented per fixed bit. */
ecc_result_t ecc_decode(uint8_t *buf, size_t len, const uint8_t *parity,
                        uint32_t *corrected_bits);

#endif /* SSD_ECC_H */
