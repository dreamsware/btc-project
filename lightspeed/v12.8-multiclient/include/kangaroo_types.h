#ifndef KANGAROO_TYPES_H
#define KANGAROO_TYPES_H

#include "unified_types.h"

// Kangaroo type: 0 = tame, 1 = wild+, 2 = wild- (negated symmetry)
enum KangarooType {
    TAME     = 0,
    WILD     = 1,
    WILD_NEG = 2
};

// Struttura allineata a 8 byte, coerente con Point_Device_Jacobian (104 bytes)
struct alignas(8) Kangaroo {
    Point_Device_Jacobian current_point;  // 104 bytes
    uint256_t distance;                   // 32 bytes
    uint32_t  is_wild;                    // 4 bytes
    uint8_t   inv_flag;                   // 1 byte: SOTA negation state (0 or 1)
    uint8_t   _pad;                       // 1 byte padding
    uint16_t  prev_jump;                  // 2 bytes: loop detection (previous jump index, max 511)
};

// Verifica che la struct sia multipla di 8 byte
static_assert(sizeof(Kangaroo) % 8 == 0, "Kangaroo must be 8-byte aligned");

#endif // KANGAROO_TYPES_H

