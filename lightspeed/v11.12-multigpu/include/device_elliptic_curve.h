#ifndef DEVICE_ELLIPTIC_CURVE_H
#define DEVICE_ELLIPTIC_CURVE_H

#include "unified_types.h"

// Host-side function to initialize device-side constants
void init_device_constants(const uint256_t& secp256k1_n,
                           const CPUECPoint& secp256k1_g);

#endif // DEVICE_ELLIPTIC_CURVE_H

