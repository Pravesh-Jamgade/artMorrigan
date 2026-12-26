// =============================================================================
// Seznec (N, P)-Decoupled Sectored STLB (ISCA 1994 / IEEE TC 1997)
// File: inc/seznec_decoupled_stlb.h
//
// Architectural Overview:
//   Implements Andre Seznec's canonical (N, P)-Decoupled Sectored architecture
//   adapted for a Second-Level TLB (STLB) as a state-of-the-art baseline to
//   compare against conventional fixed-width sectored STLBs and the SAFAR
//   Decoupled Variable-Width Sectored STLB.
//
//   Each of the `num_sets` (S) sets contains:
//     1. Tag Directory (N = num_tag_ways):
//          Stores sector address tags (valid + sector_tag [+ optional ASID]).
//          Decoupled from data ways: N can exceed K (ways per offset column).
//     2. Offset-Partitioned Data Array (P = sector_width columns x K ways/col):
//          Total data slots per set = P * K (default: 4 * 3 = 12 PTEs/set,
//          128 sets x 12 = 1,536 PTEs = 12 KiB, equal capacity to baseline/SAFAR).
//          A PTE at intra-sector offset j in [0, P-1] maps strictly to column j
//          (any of its K ways), unlike SAFAR's fully pooled cross-offset array.
//     3. Selection Tag Array (Back-Pointers):
//          Each data slot [set][offset][k] stores (valid + ceil(log2(N))-bit
//          sel_tag) pointing to its owning Tag Directory entry t in [0, N-1].
//
//   Lookup (parallel):
//     - Match sector_tag across N Tag Directory entries -> tag_way (or miss).
//     - Read K entries in column `offset`, comparing (valid && sel_tag == tag_way).
//
//   Replacement & Back-Invalidation:
//     - Column-level replacement (LRU or SRRIP) within column `offset` when a
//       data slot is needed; if a data eviction leaves an old tag with 0
//       remaining PTEs, that tag is cleanly reclaimed.
//     - Tag-level replacement (LRU or SRRIP) across N tags on sector miss when
//       the Tag Directory is full, triggering back-invalidation of all valid
//       data slots across all P columns whose `sel_tag == victim_tag`.
//
// Design Goals:
//   - Self-contained C++11 module with zero dependency on ChampSim CACHE internals.
//   - Configurable geometry, initial insertion width (1 = pure demand Seznec,
//     2..P = neighbor prefilling), independent (Tag, Data) LRU/SRRIP policies,
//     exact analytical hardware storage accounting, and full pollution tracking.
// =============================================================================

#ifndef SEZNEC_DECOUPLED_STLB_H
#define SEZNEC_DECOUPLED_STLB_H

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <unordered_set>
#include <vector>

// Reuse shared SAFAR RefillSource / LookupResult / FillOutcome / SpeculativeInsertPolicy
// enums where semantics are identical, or define clean Seznec-scoped aliases.
#include "decoupled_stlb.h"

namespace seznec {

static constexpr size_t INVALID_WAY = static_cast<size_t>(-1);

using RefillSource            = safar::RefillSource;
using LookupResult            = safar::LookupResult;
using FillOutcome             = safar::FillOutcome;
using SpeculativeInsertPolicy = safar::SpeculativeInsertPolicy;
using NeighborLookupFn        = safar::NeighborLookupFn;
using SectorAddress           = safar::SectorAddress;
using RefillSourceStats       = safar::RefillSourceStats;

/// Replacement policy for the Tag Directory (N ways/set) or Data Columns (K ways/col).
enum class ReplPolicy : uint8_t {
    LRU  = 0, ///< Exact monotonic-sequence Least Recently Used.
    RRIP = 1  ///< Static Re-Reference Interval Prediction (M-bit SRRIP).
};

const char *to_string(ReplPolicy p);
bool parse_repl_policy(const std::string &s, ReplPolicy &out);

// =============================================================================
// 1. Configuration & Analytical Hardware Storage Accounting
// =============================================================================

struct SeznecSTLBConfig {
    bool     enabled = false;
    uint32_t vpn_bits = 36;               ///< Logical VPN width (48-bit VA - 12-bit 4 KiB page).
    uint32_t num_sets = 128;              ///< Number of sets S (must be power of two).
    uint32_t num_tag_ways = 6;            ///< Tag Directory ways N per set (e.g., 6 or 8).
    uint32_t data_ways_per_offset = 3;    ///< Data ways K per offset column (P * K = 12 default).
    uint32_t sector_width = 4;            ///< Sector width P / number of offset columns (power of two).
    uint32_t initial_insertion_width = 1; ///< PTEs installed on sector miss (1 = pure Seznec, 2..P = prefill).
    uint32_t pte_payload_bytes = 8;       ///< Architectural PTE payload size in bytes (8B = 64b).
    uint32_t lookup_latency = 8;          ///< Configurable lookup latency in cycles.

    ReplPolicy              tag_replacement    = ReplPolicy::LRU;
    ReplPolicy              data_replacement   = ReplPolicy::LRU;
    uint32_t                rrip_bits          = 2; ///< M-bit RRPV width when RRIP is used (1..7).
    SpeculativeInsertPolicy spec_insert_policy = SpeculativeInsertPolicy::BELOW_DEMAND;

    bool     use_asid = false;
    uint32_t asid_bits = 0;

    uint64_t occupancy_sample_interval = 1000;
    bool     enable_debug_validation = false;

    uint32_t total_data_ways_per_set() const { return sector_width * data_ways_per_offset; }
    uint32_t total_pte_capacity() const { return num_sets * total_data_ways_per_set(); }

    bool validate(std::string *err_msg = nullptr) const;
};

/// Analytical hardware storage accounting (excludes simulator metadata & sizeof()).
struct SeznecHardwareStorage {
    uint32_t set_bits = 0;
    uint32_t offset_bits = 0;
    uint32_t sector_tag_bits = 0;
    uint32_t sel_tag_bits = 0; ///< ceil(log2(N)) selection tag bits per data slot.
    uint32_t data_entry_bits = 0;

    uint64_t tag_directory_bits = 0; ///< S * N * (sector_tag_bits + 1 valid)
    uint64_t sel_tag_array_bits = 0; ///< S * (P * K) * (1 valid + sel_tag_bits)
    uint64_t data_array_bits = 0;    ///< S * (P * K) * data_entry_bits
    uint64_t total_raw_bits = 0;

    uint32_t tag_repl_bits_per_way = 0;
    uint32_t data_repl_bits_per_way = 0;
    uint64_t replacement_meta_bits = 0;
    uint64_t asid_meta_bits = 0;
    uint64_t total_with_meta_bits = 0;

    double tag_directory_bytes() const { return static_cast<double>(tag_directory_bits) / 8.0; }
    double sel_tag_array_bytes() const { return static_cast<double>(sel_tag_array_bits) / 8.0; }
    double data_array_bytes() const { return static_cast<double>(data_array_bits) / 8.0; }
    double total_raw_bytes() const { return static_cast<double>(total_raw_bits) / 8.0; }
    double total_raw_kib() const { return total_raw_bytes() / 1024.0; }
    double replacement_meta_bytes() const { return static_cast<double>(replacement_meta_bits) / 8.0; }
    double asid_meta_bytes() const { return static_cast<double>(asid_meta_bits) / 8.0; }
    double total_with_meta_bytes() const { return static_cast<double>(total_with_meta_bits) / 8.0; }
    double total_with_meta_kib() const { return total_with_meta_bytes() / 1024.0; }
};

// =============================================================================
// 2. Directory Structures (Per-Set)
// =============================================================================

/// Instrumentation-only per-sector lifetime metadata (excluded from hardware area).
struct SeznecSectorMeta {
    uint64_t     install_cycle = 0;
    uint64_t     accessed_offset_bitmap = 0;
    uint32_t     initial_width = 0;
    uint32_t     max_resident_width = 0;
    uint32_t     expansion_count = 0;
    uint32_t     contraction_count = 0;
    uint64_t     rereference_count = 0;
    RefillSource refill_source = RefillSource::OTHER;

    void reset() {
        install_cycle = 0;
        accessed_offset_bitmap = 0;
        initial_width = 0;
        max_resident_width = 0;
        expansion_count = 0;
        contraction_count = 0;
        rereference_count = 0;
        refill_source = RefillSource::OTHER;
    }
};

/// Tag Directory entry (N ways per set).
struct SeznecTagEntry {
    bool             valid = false;
    uint64_t         sector_tag = 0;
    uint16_t         asid = 0;
    uint64_t         last_access = 0; ///< Monotonic access sequence for exact Tag LRU.
    uint8_t          rrpv = 0;        ///< M-bit RRPV for Tag SRRIP.
    SeznecSectorMeta stats_meta;      ///< Simulator-only lifetime stats.

    void clear() {
        valid = false;
        sector_tag = 0;
        asid = 0;
        last_access = 0;
        rrpv = 0;
        stats_meta.reset();
    }
};

/// Data + Selection Tag entry inside offset column `offset` (K ways per column).
/// Logical hardware metadata: | Valid (1 bit) | Selection Tag (ceil(log2(N)) bits) |.
struct SeznecDataSlot {
    bool         valid = false;
    uint16_t     sel_tag = 0;         ///< Back-pointer to owning Tag Directory way in [0, N-1].
    uint64_t     ppn = 0;             ///< Translated Physical Page Number (8-byte PTE payload).
    uint64_t     stalls = 0;          ///< ChampSim stall metadata compatibility.
    RefillSource refill_source = RefillSource::OTHER;
    uint64_t     last_access = 0;     ///< Monotonic access sequence for exact Column LRU.
    uint8_t      rrpv = 0;            ///< M-bit RRPV for Column SRRIP.
    bool         was_demanded = false;  ///< Instrumentation: true if demanded or hit.
    bool         spec_inserted = false; ///< Instrumentation: true if installed speculatively in ROI.

    void clear() {
        valid = false;
        sel_tag = 0;
        ppn = 0;
        stalls = 0;
        refill_source = RefillSource::OTHER;
        last_access = 0;
        rrpv = 0;
        was_demanded = false;
        spec_inserted = false;
    }
};

/// Per-set container: N sector tags + P offset-partitioned columns of K slots each.
struct SeznecSTLBSet {
    std::vector<SeznecTagEntry>               tags;    ///< Size = num_tag_ways (N).
    std::vector<std::vector<SeznecDataSlot>>  columns; ///< [offset 0..P-1][way 0..K-1].
};

// =============================================================================
// 3. Lookup & Fill Return Structures
// =============================================================================

struct SeznecLookupResponse {
    LookupResult result = LookupResult::SECTOR_MISS;
    size_t       set_index = 0;
    size_t       tag_way = INVALID_WAY;   ///< Valid on PTE_HIT and SECTOR_HIT_PTE_MISS.
    uint8_t      offset_col = 0;          ///< Intra-sector offset column [0..P-1].
    size_t       col_way = INVALID_WAY;   ///< Valid on PTE_HIT only ([0..K-1]).
    uint64_t     ppn = 0;
    uint64_t     stalls = 0;
};

struct SeznecFillResult {
    FillOutcome outcome = FillOutcome::ALLOCATION_FAILED;
    size_t      set_index = 0;
    size_t      tag_way = INVALID_WAY;
    size_t      demand_col_way = INVALID_WAY;
    uint32_t    requested_width = 0;
    uint32_t    actual_width = 0;
    uint32_t    tag_evictions = 0;
    uint32_t    back_invalidated_ptes = 0;
    uint32_t    data_column_evictions = 0;
    bool        partial_fill = false;
};

// =============================================================================
// 4. Comprehensive Statistics Structure
// =============================================================================

struct SeznecSTLBStats {
    // --- Lookup statistics ---
    // Identities:
    //   stlb_accesses     == stlb_pte_hits + stlb_sector_hit_pte_misses + stlb_sector_misses
    //   stlb_sector_hits  == stlb_pte_hits + stlb_sector_hit_pte_misses
    //   stlb_total_misses == stlb_sector_hit_pte_misses + stlb_sector_misses
    uint64_t stlb_accesses = 0;
    uint64_t stlb_pte_hits = 0;
    uint64_t stlb_sector_hits = 0;
    uint64_t stlb_sector_hit_pte_misses = 0;
    uint64_t stlb_sector_misses = 0;
    uint64_t stlb_total_misses = 0;

    // --- Allocation statistics ---
    uint64_t sector_insertions = 0;
    uint64_t sector_expansions = 0;
    std::vector<uint64_t> requested_insertion_width_histogram; ///< [0..P]
    std::vector<uint64_t> actual_insertion_width_histogram;    ///< [0..P]
    uint64_t partial_initial_fills = 0;
    uint64_t duplicate_fill_avoided = 0;

    // --- Replacement & Back-Invalidation statistics ---
    uint64_t data_column_evictions = 0;                     ///< Per-column evictions due to column overflow.
    uint64_t tag_evictions = 0;                             ///< Tag Directory evictions on sector miss.
    uint64_t back_invalidated_ptes = 0;                     ///< Valid PTEs back-invalidated on tag eviction.
    uint64_t tag_invalidations_due_to_last_pte_eviction = 0;///< Tags cleanly reclaimed after last PTE evicted.
    /// Histogram [0..P] (bins 1..P populated) of how many PTEs were back-invalidated
    /// per Tag Directory eviction. Sum(1..P) == tag_evictions; Sum(w*hist[w]) == back_invalidated_ptes.
    std::vector<uint64_t> tag_eviction_width_histogram;

    uint64_t tag_pressure_events = 0;      ///< New sector: tag full, demanded column has a free slot.
    uint64_t column_pressure_events = 0;   ///< Expansion or new sector w/ free tag: target column full.
    uint64_t combined_pressure_events = 0; ///< New sector: both tag full AND demanded column full.
    /// Column overflow when AT LEAST ONE other offset column in the same set had a free slot!
    /// Directly quantifies Seznec's per-offset column fragmentation vs. SAFAR's cross-offset pool.
    uint64_t column_conflict_with_other_col_free = 0;

    // --- Occupancy statistics ---
    uint64_t occupancy_samples = 0;
    uint64_t sampled_valid_tags_sum = 0;
    uint64_t sampled_valid_ptes_sum = 0;
    uint64_t sampled_total_tag_slots_sum = 0;
    uint64_t sampled_total_data_slots_sum = 0;
    std::vector<uint64_t> resident_sector_occupancy_histogram; ///< [0..P], 1..P populated.

    // --- Sector lifetime statistics ---
    uint64_t completed_sectors = 0;
    uint64_t sector_initial_width_sum = 0;
    uint64_t sector_max_resident_width_sum = 0;
    uint64_t sector_distinct_offsets_accessed_sum = 0;
    uint64_t sector_expansion_count_sum = 0;
    uint64_t sector_contraction_count_sum = 0;
    uint64_t sector_lifetime_cycles_sum = 0;
    std::vector<uint64_t> sector_distinct_offsets_accessed_hist; ///< [0..P]
    std::vector<uint64_t> sector_max_resident_width_hist;        ///< [0..P]

    // --- Translation refill cost statistics ---
    std::array<RefillSourceStats, static_cast<size_t>(RefillSource::COUNT)> refill_source_stats;

    // --- Pollution & speculative waste statistics ---
    uint64_t spec_ptes_inserted = 0;
    uint64_t spec_ptes_hit = 0;
    uint64_t spec_ptes_evicted_unused = 0;
    uint64_t spec_displaced_ptes = 0;
    uint64_t spec_displaced_demanded_ptes = 0;
    uint64_t direct_pollution_misses = 0;

    void reset(uint32_t sector_width);
};

// =============================================================================
// 5. SeznecDecoupledSTLB Class
// =============================================================================

class SeznecDecoupledSTLB {
public:
    SeznecDecoupledSTLB();
    explicit SeznecDecoupledSTLB(const SeznecSTLBConfig &cfg);

    void init(const SeznecSTLBConfig &cfg);
    void reset_stats(uint64_t current_cycle = 0);
    void clear_all();
    void flush_all(uint64_t current_cycle = 0);

    // Address decomposition / recomposition
    SectorAddress decompose_address(uint64_t vpn, uint16_t asid = 0) const;
    uint64_t      compose_vpn(uint64_t sector_tag, size_t set_index, uint8_t sector_offset) const;

    // Forward lookup (side-effect-free probe vs. committed demand lookup)
    SeznecLookupResponse probe_readonly(uint64_t vpn, uint16_t asid = 0) const;
    SeznecLookupResponse lookup(uint64_t vpn, uint16_t asid = 0, uint64_t current_cycle = 0);

    // Fill / insertion / expansion (with concurrent fill recheck & back-invalidation)
    SeznecFillResult fill(uint64_t vpn,
                          uint64_t ppn,
                          uint16_t asid = 0,
                          RefillSource refill_source = RefillSource::OTHER,
                          uint64_t current_cycle = 0,
                          const NeighborLookupFn &neighbor_lookup = NeighborLookupFn(),
                          uint64_t stalls = 0);

    // Invalidations
    bool   invalidate_vpn(uint64_t vpn, uint16_t asid = 0, uint64_t current_cycle = 0);
    size_t invalidate_asid(uint16_t asid, uint64_t current_cycle = 0);

    // Invariant validation (1..6)
    void validate_set(size_t set) const;
    void validate_all() const;

    // Occupancy sampling, storage accounting, and reporting
    void                  sample_resident_occupancy();
    SeznecHardwareStorage compute_hardware_storage() const;
    void                  print_stats(std::ostream &out, uint32_t cpu = 0) const;
    void                  print_csv_stats(std::ostream &csv, uint32_t cpu = 0) const;

    // Accessors
    const SeznecSTLBConfig &config() const { return cfg_; }
    const SeznecSTLBStats  &stats() const { return stats_; }
    const SeznecSTLBSet    &get_set(size_t set) const { return sets_.at(set); }

private:
    SeznecSTLBConfig           cfg_;
    std::vector<SeznecSTLBSet> sets_;
    SeznecSTLBStats            stats_;

    uint32_t offset_bits_ = 2;
    uint32_t set_bits_ = 7;
    uint64_t offset_mask_ = 0x3ULL;
    uint64_t set_mask_ = 0x7FULL;

    uint8_t  rrpv_max_ = 3;
    uint8_t  rrpv_insert_long_ = 2;
    uint64_t access_seq_ = 0;

    std::unordered_set<uint64_t> displaced_by_spec_;

    inline uint64_t make_pollution_key(uint64_t vpn, uint16_t asid) const {
        return cfg_.use_asid
                   ? ((static_cast<uint64_t>(asid) << 48) | (vpn & ((1ULL << 48) - 1ULL)))
                   : vpn;
    }

    inline bool tag_matches(const SeznecTagEntry &entry, uint64_t sector_tag, uint16_t asid) const {
        if (!entry.valid) return false;
        if (entry.sector_tag != sector_tag) return false;
        if (cfg_.use_asid && entry.asid != asid) return false;
        return true;
    }

    size_t find_matching_tag_way(size_t set, uint64_t sector_tag, uint16_t asid) const;
    size_t find_free_tag_way(size_t set) const;
    size_t find_free_col_way(size_t set, uint8_t offset_col) const;
    bool   any_other_column_has_free_slot(size_t set, uint8_t exclude_col) const;
    size_t count_ptes_for_tag(size_t set, size_t tag_way) const;

    size_t select_tag_victim(size_t set);
    size_t select_col_victim(size_t set, uint8_t offset_col, size_t protected_tag_way = INVALID_WAY);

    void   evict_data_slot(size_t set, uint8_t offset_col, size_t col_way, uint64_t current_cycle);
    size_t evict_tag_with_back_invalidation(size_t set, size_t tag_way, uint64_t current_cycle);

    uint64_t compute_speculative_timestamp(size_t set, uint8_t offset_col, uint64_t demand_seq) const;
    uint8_t  compute_speculative_rrpv() const;
    void     record_sector_completion(size_t set, size_t tag_way, uint32_t final_occ, uint64_t current_cycle);
};

} // namespace seznec

#endif // SEZNEC_DECOUPLED_STLB_H
