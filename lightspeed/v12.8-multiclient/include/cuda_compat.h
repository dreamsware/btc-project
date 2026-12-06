// File: include/usr/local/cuda-13.0/targets/x86_64-linux/include/cuda_compat.h

#ifndef CUDA_COMPAT_H
#define CUDA_COMPAT_H

// The nvcc compiler defines the __NVCC__ macro.
// If this macro is not defined, it means we are using a standard
// C++ compiler like g++ or clang.

#ifndef __NVCC__
    // If using a standard C++ compiler, define CUDA keywords to be empty.
    // This makes them effectively disappear from the code.
    #define __host__
    #define __device__
    #define __constant__
    #define __global__
#else
    // If using nvcc, include the necessary CUDA runtime header.
    #include </usr/local/cuda-13.0/targets/x86_64-linux/include/cuda_runtime.h>
#endif

#endif // CUDA_COMPAT_H
