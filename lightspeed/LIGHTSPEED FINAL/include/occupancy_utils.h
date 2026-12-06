#pragma once

// batch_K = KANGAROOS_PER_THREAD: serve a interrogare lo STESSO kernel che il
// dispatcher di main.cu lancia davvero. Fino alla v11.12 questa funzione
// misurava sempre launch_kangaroo_mega_kernel, che con K>=8 non viene mai
// lanciato e ha SHARED:0 — mentre i kernel rcstyle portano 40 KB di shared
// statica, ed e' quella a fissare il tetto di blocchi per SM.
double compute_sm_occupancy(int device_id, int block_size, int batch_K);
int get_kernel_register_usage();
