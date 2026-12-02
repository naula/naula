#ifndef NAULA_SHAPE_H
#define NAULA_SHAPE_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

/**
 * Zeroes a struct the caller sized, keeping its leading `size`: only the bytes `size` states, never more than `full`,
 * the struct as this build knows it, so a caller holding an earlier, smaller shape is never written past its end.
 */
static inline void naula_shape_clear(void *subject, size_t full) {
    uint32_t size = 0;
    memcpy(&size, subject, sizeof size);
    memset(subject, 0, size < full ? size : full);
    memcpy(subject, &size, sizeof size);
}

#endif
