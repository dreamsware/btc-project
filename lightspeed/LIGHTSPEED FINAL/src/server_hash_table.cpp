#include "server_hash_table.h"
#include <cstdio>
#include <cstring>

static const uint32_t CKPT_MAGIC = 0x4C53434B;  // "LSCK"
static const uint32_t CKPT_VER   = 2;

ServerHashTable::ServerHashTable(size_t capacity)
    : capacity_(capacity)
{
    entries_.assign(capacity_, ServerDPEntry{});
}

bool ServerHashTable::insert_and_check(const DPExportNetEntry& dp, CollisionInfo& info)
{
    total_inserts++;
    uint64_t h = (dp.fp_lo ^ (dp.fp_hi * 0x9E3779B97F4A7C15ULL)) * 0x9E3779B97F4A7C15ULL;
    size_t idx = (size_t)(h % capacity_);

    std::lock_guard<std::mutex> lk(mtx_);
    for (size_t probe = 0; probe < 4096; probe++) {
        ServerDPEntry& s = entries_[idx];
        if (!s.occupied) {
            s.fp_lo = dp.fp_lo; s.fp_hi = dp.fp_hi;
            for (int i = 0; i < 4; i++) s.dist[i] = dp.dist[i];
            s.is_wild = dp.is_wild; s.gpu_id = dp.gpu_id;
            s.occupied = true;
            count_++;
            return false;
        }
        if (s.fp_lo == dp.fp_lo && s.fp_hi == dp.fp_hi) {
            if ((s.is_wild & 0x03) == (dp.is_wild & 0x03)) return false;  // same type
            for (int i = 0; i < 4; i++) { info.ex_dist[i] = s.dist[i]; info.in_dist[i] = dp.dist[i]; }
            info.ex_is_wild = s.is_wild; info.ex_gpu_id = s.gpu_id;
            info.in_is_wild = dp.is_wild; info.in_gpu_id = dp.gpu_id;
            total_collisions++;
            return true;
        }
        idx = (idx + 1) % capacity_;
    }
    total_dropped++;
    return false;
}

bool ServerHashTable::save_checkpoint(const std::string& filepath) const
{
    std::string tmp = filepath + ".tmp";
    FILE* f = fopen(tmp.c_str(), "wb");
    if (!f) return false;
    std::lock_guard<std::mutex> lk(mtx_);
    uint64_t n = count_.load();
    bool ok = fwrite(&CKPT_MAGIC, 4, 1, f) == 1 && fwrite(&CKPT_VER, 4, 1, f) == 1 &&
              fwrite(&n, 8, 1, f) == 1;
    for (size_t i = 0; ok && i < capacity_; i++) {
        if (!entries_[i].occupied) continue;
        DPExportNetEntry e;
        e.fp_lo = entries_[i].fp_lo; e.fp_hi = entries_[i].fp_hi;
        for (int k = 0; k < 4; k++) e.dist[k] = entries_[i].dist[k];
        e.is_wild = entries_[i].is_wild; e.gpu_id = entries_[i].gpu_id;
        ok = fwrite(&e, sizeof(e), 1, f) == 1;
    }
    ok = (fclose(f) == 0) && ok;
    if (!ok) { remove(tmp.c_str()); return false; }
    return rename(tmp.c_str(), filepath.c_str()) == 0;   // atomic replace
}

bool ServerHashTable::load_checkpoint(const std::string& filepath)
{
    FILE* f = fopen(filepath.c_str(), "rb");
    if (!f) return false;
    uint32_t magic = 0, ver = 0; uint64_t n = 0;
    if (fread(&magic, 4, 1, f) != 1 || fread(&ver, 4, 1, f) != 1 || fread(&n, 8, 1, f) != 1 ||
        magic != CKPT_MAGIC || ver != CKPT_VER) { fclose(f); return false; }
    DPExportNetEntry e; CollisionInfo ci; uint64_t got = 0;
    while (got < n && fread(&e, sizeof(e), 1, f) == 1) { insert_and_check(e, ci); got++; }
    fclose(f);
    total_inserts = 0; total_collisions = 0;
    return got == n;
}
