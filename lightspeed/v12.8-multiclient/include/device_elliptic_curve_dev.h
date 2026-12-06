#ifndef DEVICE_ELLIPTIC_CURVE_DEV_H
#define DEVICE_ELLIPTIC_CURVE_DEV_H

#include "unified_types.h"
#include "device_math.h"

// Device-side functions for EC operations in Jacobian coordinates
__device__ Point_Device_Jacobian device_point_add(const Point_Device_Jacobian& p,
                                                  const Point_Device_Jacobian& q);

__device__ Point_Device_Jacobian device_point_mul(const uint256_t& k,
                                                  const Point_Device_Jacobian& point);

__device__ Point_Device_Jacobian device_point_double(const Point_Device_Jacobian& p);

#endif // DEVICE_ELLIPTIC_CURVE_DEV_H

