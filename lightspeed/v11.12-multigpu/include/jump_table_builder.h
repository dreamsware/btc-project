#ifndef JUMP_TABLE_BUILDER_H
#define JUMP_TABLE_BUILDER_H

#include "unified_types.h"

// --- FIX: Only the function DECLARATION should be in the header ---
void build_jump_table_host(Point_Jacobian* h_jump_table, uint256_t* h_jump_distances);

// Declaration for the host-side function to set up the jump table on the GPU
void setup_jump_table_on_device();

#endif // JUMP_TABLE_BUILDER_H
