#include "cpu_hash_table.h"
#include <cstring>

CPUHashTable::CPUHashTable(size_t capacity)
    : capacity_(capacity), count_(0)
{
    entries_.resize(capacity_);
    clear();
}

void CPUHashTable::clear()
{
    count_ = 0;
    for (size_t i = 0; i < capacity_; i++) {
        entries_[i].occupied = false;
    }
}

int CPUHashTable::insert_and_check(const DPExportEntry& dp)
{
    // Hash over the full 128-bit fingerprint (Fibonacci hashing, both words)
    uint64_t h = (dp.fp_lo ^ (dp.fp_hi * 0x9E3779B97F4A7C15ULL)) * 0x9E3779B97F4A7C15ULL;
    size_t idx = (size_t)(h % capacity_);

    for (size_t probe = 0; probe < 4096; probe++) {
        CPUDPEntry& slot = entries_[idx];

        if (!slot.occupied) {
            // Empty slot — insert
            slot.fp_lo   = dp.fp_lo;
            slot.fp_hi   = dp.fp_hi;
            slot.dist[0] = dp.dist[0];
            slot.dist[1] = dp.dist[1];
            slot.dist[2] = dp.dist[2];
            slot.dist[3] = dp.dist[3];
            slot.is_wild = dp.is_wild;
            slot.gpu_id  = dp.gpu_id;
            slot.occupied = true;
            count_++;
            return -1;  // inserted, no collision
        }

        // Slot occupied — check for full 128-bit fingerprint match
        if (slot.fp_lo == dp.fp_lo && slot.fp_hi == dp.fp_hi) {
            // Compare type only (bits 0-1), ignoring inv_flag (bit 2)
            int type_existing = slot.is_wild & 0x03;
            int type_new      = dp.is_wild & 0x03;
            if (type_existing == type_new)
                return -1;  // same type, ignore

            // Cross-type collision found! Preserve full packed is_wild (with inv_flag)
            collision_entry_ = slot;
            return slot.gpu_id;
        }

        idx = (idx + 1) % capacity_;
    }

    // Table full or too many probes — should not happen with proper sizing
    return -1;
}

void CPUHashTable::get_occupied_entries(std::vector<DPExportEntry>& out) const
{
    out.clear();
    out.reserve(count_);
    for (size_t i = 0; i < capacity_; i++) {
        if (entries_[i].occupied) {
            DPExportEntry e;
            e.fp_lo   = entries_[i].fp_lo;
            e.fp_hi   = entries_[i].fp_hi;
            e.dist[0] = entries_[i].dist[0];
            e.dist[1] = entries_[i].dist[1];
            e.dist[2] = entries_[i].dist[2];
            e.dist[3] = entries_[i].dist[3];
            e.is_wild = entries_[i].is_wild;
            e.gpu_id  = entries_[i].gpu_id;
            out.push_back(e);
        }
    }
}
