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
    // Hash using fingerprint (Fibonacci hashing)
    uint64_t h = dp.fingerprint * 0x9E3779B97F4A7C15ULL;
    size_t idx = (size_t)(h % capacity_);

    for (size_t probe = 0; probe < 4096; probe++) {
        CPUDPEntry& slot = entries_[idx];

        if (!slot.occupied) {
            // Empty slot — insert
            slot.fingerprint = dp.fingerprint;
            slot.dist_lo     = dp.dist_lo;
            slot.dist_hi     = dp.dist_hi;
            slot.is_wild     = dp.is_wild;
            slot.gpu_id      = dp.gpu_id;
            slot.occupied     = true;
            count_++;
            return -1;  // inserted, no collision
        }

        // Slot occupied — check for fingerprint match
        if (slot.fingerprint == dp.fingerprint) {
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
            e.fingerprint = entries_[i].fingerprint;
            e.dist_lo     = entries_[i].dist_lo;
            e.dist_hi     = entries_[i].dist_hi;
            e.is_wild     = entries_[i].is_wild;
            e.gpu_id      = entries_[i].gpu_id;
            out.push_back(e);
        }
    }
}
