#include "info_progress.h"
#include <iostream>
#include <iomanip>
#include <sstream>
#include <cuda_runtime.h>

// Column formatter: right-pads label=value to COL_W
static void print_col(const std::string& s, int width, bool newline = false) {
    int padding = width - (int)s.size();
    if (padding < 0) padding = 0;
    std::cout << s << std::string(padding, ' ');
    if (newline) std::cout << "\n";
}

void print_info_progress(float percent,
                         double elapsed_seconds,
                         const Config& config,
                         const GPUHashTable* table,
                         Kangaroo* d_kangaroos,
                         int epoch,
                         unsigned long long cum_dps)
{
    std::cout << "--------------------------------------------------------------------------- INFO PROGRESS ----------------------------------------------------------------------\n";

    const int COL = 39;

    // Read hash table stats from device
    unsigned long long ht_size = 0;
    unsigned long long collisions_host = 0;

    cudaMemcpy(&ht_size, table->size, sizeof(unsigned long long), cudaMemcpyDeviceToHost);
    cudaMemcpy(&collisions_host, table->collision_count, sizeof(unsigned long long), cudaMemcpyDeviceToHost);

    double collision_rate = (ht_size > 0)
                            ? (double)collisions_host / (double)ht_size * 100.0
                            : 0.0;
    double fill_rate = ht_size / (elapsed_seconds + 1e-12);

    size_t entry_size = sizeof(HashEntry);
    double mem_used_mb = (ht_size * entry_size) / (1024.0 * 1024.0);

    // Read tame[0] and wild[0] from device
    Kangaroo k_tame, k_wild;
    cudaMemcpy(&k_tame, d_kangaroos, sizeof(Kangaroo), cudaMemcpyDeviceToHost);
    cudaMemcpy(&k_wild, d_kangaroos + config.num_tame, sizeof(Kangaroo), cudaMemcpyDeviceToHost);

    long long drift = (long long)k_tame.distance.limbs[0] - (long long)k_wild.distance.limbs[0];
    if (drift < 0) drift = -drift;

    // Row 1: explored / entries / coll / rate
    {
        std::ostringstream e;
        e << "explored=" << std::fixed << std::setprecision(8) << percent << "%";
        std::ostringstream n;
        n << "entries=" << ht_size;
        std::ostringstream c;
        c << "coll=" << std::fixed << std::setprecision(4) << collision_rate << "%";
        std::ostringstream r;
        r << "rate=" << (long long)fill_rate << "/s";

        print_col(e.str(), COL);
        print_col(n.str(), COL);
        print_col(c.str(), COL);
        print_col(r.str(), COL, true);
    }

    // Row 2: epoch / dp_mod / threshold / mem
    {
        std::ostringstream ep;
        ep << "epoch=" << epoch;
        std::ostringstream dp;
        dp << "dp_mod=" << config.dp_modulus;
        std::ostringstream th;
        th << "threshold=85%";
        std::ostringstream mm;
        mm << "mem=" << std::fixed << std::setprecision(1) << mem_used_mb << " MB";

        print_col(ep.str(), COL);
        print_col(dp.str(), COL);
        print_col(th.str(), COL);
        print_col(mm.str(), COL, true);
    }

    // Row 3: tame[0] / wild[0] / drift / cum_dps
    {
        std::ostringstream t;
        t << "tame[0]=" << k_tame.distance.limbs[0];
        std::ostringstream w;
        w << "wild[0]=" << k_wild.distance.limbs[0];
        std::ostringstream d;
        d << "drift=" << drift;
        std::ostringstream cd;
        cd << "cum_dps=" << cum_dps;

        print_col(t.str(), COL);
        print_col(w.str(), COL);
        print_col(d.str(), COL);
        print_col(cd.str(), COL, true);
    }
}
