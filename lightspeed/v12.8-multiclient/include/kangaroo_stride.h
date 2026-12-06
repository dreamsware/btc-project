#pragma once
#include "unified_types.h"

// Calcolo automatico dello stride (STRIDE=AUTO)
uint256_t compute_stride_auto(const Config& config,
                              const uint256_t& range_low,
                              const uint256_t& range_size);

// Calcolo dello stride da configurazione (STRIDE=XXX)
uint256_t compute_stride_from_config(const Config& config);

// Funzione unica che decide quale usare
uint256_t resolve_stride(const Config& config,
                         const uint256_t& range_low,
                         const uint256_t& range_size);
