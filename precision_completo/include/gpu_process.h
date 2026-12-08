#pragma once
#include "types.h"
#include "input_parser.h"
#include "address_gen.h"
#include <vector>
#include <functional>

// GPU batch derivation: private keys -> AddressSet results
// progress_cb(done, total) called after each batch
// Returns true on success, false on CUDA error
bool gpu_process_privkeys(
    const std::vector<ParsedKey>& keys,
    std::vector<AddressSet>& results,
    std::function<void(int,int)> progress_cb = nullptr);
