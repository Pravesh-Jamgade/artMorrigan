// =============================================================================
// SAFAR — Decoupled Variable-Width Sectored STLB
// File: inc/decoupled_stlb.h
//
// Architectural Overview:
//   Implements a decoupled variable-width sectored Second-Level TLB (STLB) that
//   separates sector-level tag identification & replacement (Tag Directory) from
//   individual PTE-level slot allocation & replacement (Auxiliary Directory and
//   Data Array).
//
//   Unlike a conventional fixed-width sectored STLB, installing a sector does
//   NOT reserve storage for all constituent PTEs. Instead, each set maintains:
//     1. Tag Directory  (num_tag_ways,  default 6):  sector tag + ownership bitmap
//     2. Aux Directory  (num_data_ways, default 12): valid bit + sector offset
//     3. Data Array     (num_data_ways, default 12): PTE payloads (1:1 with Aux)
//
//   Auxiliary entry A[i] implicitly maps to Data entry D[i] (no data pointer),
//   and reverse ownership lookup scans the Tag Directory ownership bitmaps
//   (no explicit reverse parent-tag pointer).
//
// Design Goals:
//   - Self-contained C++11 module with zero dependency on ChampSim CACHE internals
//     so it can be compiled and exhaustively unit-tested standalone.
//   - All architectural dimensions (sets, tag ways, data ways, sector width,
//     initial insertion width, replacement policies, lookup latency) are runtime
//     configurable without hardcoded geometry constants.
//   - Clear separation between architectural hardware fields and instrumentation-
//     only statistics/debug metadata.
// =============================================================================

#ifndef DECOUPLED_STLB_H
#define DECOUPLED_STLB_H

#include <array>
#include <cassert>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <iostream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace safar {

// =============================================================================
// 1. Constants & Policy Enumerations
// =============================================================================

/// Sentinel index indicating an invalid/unallocated tag or auxiliary way.
static constexpr size_t INVALID_WAY = static_cast<size_t>(-1);

/// Maximum supported data ways per set for the zero-allocation OwnershipBitmap.
/// Supports up to 256 data ways (4 x 64-bit words), well beyond the 64-way mark.
static constexpr size_t MAX_SUPPORTED_DATA_WAYS = 256;

/// Forward lookup outcome distinguishing exact PTE hit, partial sector hit, and
/// complete sector miss (Section 6).
enum class LookupResult : uint8_t {
    PTE_HIT = 0,             ///< Sector tag matched AND owning sector holds requested offset.
    SECTOR_HIT_PTE_MISS = 1, ///< Sector tag matched, but requested offset is not resident.
    SECTOR_MISS = 2          ///< No valid Tag Directory entry matched the requested sector.
};

/// Outcome of a fill (insertion or expansion) transaction.
enum class FillOutcome : uint8_t {
    INSERTED_NEW_SECTOR = 0, ///< Installed a new sector tag and 1..initial_width PTEs.
    EXPANDED_SECTOR = 1,     ///< Added a missing PTE offset to an already-resident sector.
    DUPLICATE_AVOIDED = 2,   ///< Requested sector+offset was already resident (concurrent fill).
    ALLOCATION_FAILED = 3    ///< Could not safely allocate slots under protection constraints.
};

/// Level-1 (PTE/Auxiliary-way) replacement policy.
enum class PTEReplacementPolicy : uint8_t {
    LRU  = 0, ///< Least-Recently-Used across auxiliary/data ways.
    RRIP = 1  ///< Static Re-Reference Interval Prediction (SRRIP, M-bit RRPV).
};

/// Level-2 (Sector/Tag-way) replacement policy (Section 11).
/// Modular dispatch allows combining Tag Directory (LRU/RRIP/...) independently
/// with Auxiliary/Data Directory (LRU/RRIP).
enum class SectorReplacementPolicy : uint8_t {
    SECTOR_LRU        = 0, ///< Independent sector-level LRU (default initial policy).
    OLDEST_PTE        = 1, ///< Evict sector whose oldest owned PTE is least recent.
    YOUNGEST_PTE      = 2, ///< Evict sector whose youngest owned PTE is least recent.
    AVERAGE_PTE_AGE   = 3, ///< Evict sector with lowest mean PTE last_access timestamp.
    MINIMUM_OCCUPANCY = 4, ///< Evict sector owning the fewest PTEs (LRU tie-break).
    SECTOR_RRIP       = 5  ///< Independent sector-level SRRIP (M-bit RRPV).
};

/// Insertion recency policy for speculatively prefilled neighboring PTEs (Section 11).
/// Demanded PTEs are always inserted at MRU; speculative neighbors are never
/// counted as demand accesses.
enum class SpeculativeInsertPolicy : uint8_t {
    DEMAND_MRU = 0,   ///< Insert neighbors near MRU (just behind demand PTE).
    BELOW_DEMAND = 1, ///< Insert neighbors below the demand PTE (default baseline).
    LRU_PRIORITY = 2  ///< Insert neighbors at LRU end so unused neighbors evict first.
};

/// Reverse ownership mapping strategy (Section 7).
enum class ReverseMappingMode : uint8_t {
    BITMAP_SCAN = 0 ///< Scan owning bit position across all valid Tag Directory entries.
};

/// Canonical refill-source buckets derived from ChampSim PTW `hit_where` (Section 14).
enum class RefillSource : uint8_t {
    OTHER = 0, ///< Compulsory, PWC, L1D, or unknown source.
    L2    = 1, ///< Leaf PTE served by L2 cache (`hit_where == 2`).
    LLC   = 2, ///< Leaf PTE served by LLC (`hit_where == 3`).
    DRAM  = 3, ///< Leaf PTE served by DRAM (`hit_where == 4`).
    COUNT = 4
};

/// Helper to convert ChampSim's `hit_where` code (0=PWC, 1=L1D, 2=L2, 3=LLC, 4=DRAM)
/// into a canonical RefillSource enum value.
inline RefillSource refill_source_from_hit_where(uint8_t hit_where) {
    switch (hit_where) {
        case 2:  return RefillSource::L2;
        case 3:  return RefillSource::LLC;
        case 4:  return RefillSource::DRAM;
        default: return RefillSource::OTHER;
    }
}

/// Convert policy enums to human-readable strings for logging and CSV export.
const char *to_string(PTEReplacementPolicy policy);
const char *to_string(SectorReplacementPolicy policy);
const char *to_string(SpeculativeInsertPolicy policy);
const char *to_string(ReverseMappingMode mode);
const char *to_string(RefillSource src);

/// Parse policy enums from CLI/INI strings (case-insensitive). Returns false if unknown.
bool parse_pte_replacement(const std::string &s, PTEReplacementPolicy &out);
bool parse_sector_replacement(const std::string &s, SectorReplacementPolicy &out);
bool parse_spec_insert_policy(const std::string &s, SpeculativeInsertPolicy &out);
bool parse_reverse_mapping(const std::string &s, ReverseMappingMode &out);

// =============================================================================
// 2. Configurable Ownership Bitmap (supports up to 256 data ways per set)
// =============================================================================

/// Fixed-capacity, zero-heap-allocation bitmap used for sector ownership bitmaps,
/// forward lookup offset-match bitmaps, and protected-way masks.
/// Supports >64 data ways seamlessly while compiling to single-word operations
/// when num_data_ways <= 64.
struct OwnershipBitmap {
    static constexpr size_t NUM_WORDS = MAX_SUPPORTED_DATA_WAYS / 64;
    std::array<uint64_t, NUM_WORDS> words;

    OwnershipBitmap() { clear_all(); }

    /// Clear all bits to zero.
    inline void clear_all() {
        for (size_t w = 0; w < NUM_WORDS; ++w) words[w] = 0ULL;
    }

    /// Test whether bit `bit` is set.
    inline bool test(size_t bit) const {
        assert(bit < MAX_SUPPORTED_DATA_WAYS);
        return ((words[bit >> 6] >> (bit & 63)) & 1ULL) != 0ULL;
    }

    /// Set bit `bit` to 1.
    inline void set(size_t bit) {
        assert(bit < MAX_SUPPORTED_DATA_WAYS);
        words[bit >> 6] |= (1ULL << (bit & 63));
    }

    /// Clear bit `bit` to 0.
    inline void clear(size_t bit) {
        assert(bit < MAX_SUPPORTED_DATA_WAYS);
        words[bit >> 6] &= ~(1ULL << (bit & 63));
    }

    /// Return true if at least one bit is set.
    inline bool any() const {
        uint64_t acc = 0ULL;
        for (size_t w = 0; w < NUM_WORDS; ++w) acc |= words[w];
        return acc != 0ULL;
    }

    /// Return true if all bits are zero.
    inline bool none() const { return !any(); }

    /// Return total number of set bits (population count).
    inline size_t count() const {
        size_t total = 0;
        for (size_t w = 0; w < NUM_WORDS; ++w) {
            total += static_cast<size_t>(__builtin_popcountll(words[w]));
        }
        return total;
    }

    /// Return index of the lowest set bit, or INVALID_WAY if empty.
    inline size_t first_set() const {
        for (size_t w = 0; w < NUM_WORDS; ++w) {
            if (words[w] != 0ULL) {
                return (w << 6) + static_cast<size_t>(__builtin_ctzll(words[w]));
            }
        }
        return INVALID_WAY;
    }

    /// Return the lower 64 bits (useful for debugging and default <=64-way configs).
    inline uint64_t to_u64() const { return words[0]; }

    /// Bitwise AND of two bitmaps.
    inline OwnershipBitmap operator&(const OwnershipBitmap &rhs) const {
        OwnershipBitmap res;
        for (size_t w = 0; w < NUM_WORDS; ++w) res.words[w] = words[w] & rhs.words[w];
        return res;
    }

    /// Bitwise OR of two bitmaps.
    inline OwnershipBitmap operator|(const OwnershipBitmap &rhs) const {
        OwnershipBitmap res;
        for (size_t w = 0; w < NUM_WORDS; ++w) res.words[w] = words[w] | rhs.words[w];
        return res;
    }

    inline bool operator==(const OwnershipBitmap &rhs) const {
        return words == rhs.words;
    }
    inline bool operator!=(const OwnershipBitmap &rhs) const {
        return words != rhs.words;
    }
};

// =============================================================================
// 3. Architectural Configuration & Hardware Storage Accounting
// =============================================================================

/// Complete architectural configuration for the Decoupled Variable-Width Sectored STLB.
/// Default values correspond to Section 3 of the SAFAR specification (12 KiB Data Array).
struct DecoupledSTLBConfig {
    bool     enabled = false;                  ///< Master enable switch.
    uint32_t vpn_bits = 36;                    ///< Logical VPN width in bits (e.g., 48 - LOG2_PAGE_SIZE).
    uint32_t num_sets = 128;                   ///< Number of STLB sets (must be power of 2).
    uint32_t num_tag_ways = 6;                 ///< Tag Directory associativity per set.
    uint32_t num_data_ways = 12;               ///< Auxiliary Directory & Data Array ways per set.
    uint32_t sector_width = 4;                 ///< Maximum PTEs per sector (must be power of 2).
    uint32_t initial_insertion_width = 2;      ///< Requested PTE count on cold sector insertion.
    uint32_t min_initial_width = 2;            ///< Configured lower bound on initial insertion width.
    uint32_t max_initial_width = 4;            ///< Configured upper bound on initial insertion width.
    uint32_t min_resident_occupancy = 1;       ///< Minimum PTEs before a sector tag is invalidated.
    uint32_t pte_payload_bytes = 8;            ///< Architectural PTE payload size in bytes.
    uint32_t lookup_latency = 8;               ///< Configurable STLB hit lookup latency in core cycles.
    bool     use_asid = false;                 ///< Include ASID/PCID in sector tag identity & matching.
    uint32_t asid_bits = 0;                    ///< Architectural ASID/PCID width (accounted separately).
    uint32_t occupancy_sample_interval = 1000; ///< Sample resident occupancy every N demand accesses.
    uint32_t rrip_bits = 2;                    ///< Bit width M of RRPV counters when RRIP is used (1..7, default 2 => RRPV_MAX=3).
    bool     enable_debug_validation = true;   ///< Run 12-invariant validate_set() on every mutation.

    PTEReplacementPolicy    pte_replacement    = PTEReplacementPolicy::LRU;
    SectorReplacementPolicy sector_replacement = SectorReplacementPolicy::SECTOR_LRU;
    SpeculativeInsertPolicy spec_insert_policy = SpeculativeInsertPolicy::BELOW_DEMAND;
    ReverseMappingMode      reverse_mapping    = ReverseMappingMode::BITMAP_SCAN;

    /// Validate all configuration constraints (power-of-two sets/sector width, bounds).
    /// Populates `err_msg` on failure and returns false.
    bool validate(std::string *err_msg = nullptr) const;
};

/// Exact architectural hardware storage calculation (Section 16).
/// Computed analytically from bit widths—NEVER uses C++ `sizeof()` and explicitly
/// separates replacement metadata and ASID metadata from core array storage.
struct HardwareStorageBreakdown {
    uint32_t offset_bits = 0;        ///< log2(sector_width)
    uint32_t set_index_bits = 0;     ///< log2(num_sets)
    uint32_t sector_tag_bits = 0;    ///< vpn_bits - set_index_bits - offset_bits

    // Core directory storage (bits and bytes)
    uint64_t tag_entry_bits = 0;     ///< sector_tag_bits + num_data_ways + 1 (valid)
    uint64_t tag_directory_bits = 0; ///< num_sets * num_tag_ways * tag_entry_bits
    uint64_t aux_entry_bits = 0;     ///< 1 (valid) + offset_bits
    uint64_t aux_directory_bits = 0; ///< num_sets * num_data_ways * aux_entry_bits
    uint64_t data_entry_bits = 0;    ///< pte_payload_bytes * 8
    uint64_t data_array_bits = 0;    ///< num_sets * num_data_ways * data_entry_bits
    uint64_t total_raw_bits = 0;     ///< tag + aux + data (excluding repl & ASID)

    // Separately reported architectural metadata (bits)
    uint32_t tag_lru_bits_per_way = 0;  ///< ceil(log2(num_tag_ways))
    uint32_t pte_lru_bits_per_way = 0;  ///< ceil(log2(num_data_ways))
    uint64_t replacement_meta_bits = 0; ///< Total Tag LRU + PTE LRU bits
    uint64_t asid_meta_bits = 0;        ///< num_sets * num_tag_ways * asid_bits
    uint64_t total_with_meta_bits = 0;  ///< total_raw_bits + replacement + asid

    // Convenience byte/KiB conversions
    double tag_directory_bytes() const { return static_cast<double>(tag_directory_bits) / 8.0; }
    double aux_directory_bytes() const { return static_cast<double>(aux_directory_bits) / 8.0; }
    double data_array_bytes() const { return static_cast<double>(data_array_bits) / 8.0; }
    double total_raw_bytes() const { return static_cast<double>(total_raw_bits) / 8.0; }
    double total_raw_kib() const { return total_raw_bytes() / 1024.0; }
    double replacement_meta_bytes() const { return static_cast<double>(replacement_meta_bits) / 8.0; }
    double asid_meta_bytes() const { return static_cast<double>(asid_meta_bits) / 8.0; }
    double total_with_meta_bytes() const { return static_cast<double>(total_with_meta_bits) / 8.0; }
    double total_with_meta_kib() const { return total_with_meta_bytes() / 1024.0; }
};

// =============================================================================
// 4. Address Decomposition & Directory Entry Structures (Sections 4 & 5)
// =============================================================================

/// Decomposed VPN fields generalized for configurable set count & sector width.
struct SectorAddress {
    uint64_t vpn = 0;           ///< Full virtual page number (VA >> LOG2_PAGE_SIZE).
    uint64_t sector_tag = 0;    ///< Upper tag bits: vpn >> (offset_bits + set_bits).
    uint32_t set_index = 0;     ///< Set index: (vpn >> offset_bits) & (num_sets - 1).
    uint8_t  sector_offset = 0; ///< Intra-sector offset: vpn & (sector_width - 1).
    uint16_t asid = 0;          ///< Address-space / PCID identifier (when modeled).
};

/// Instrumentation-only per-sector lifetime metadata.
/// Explicitly separated from architectural hardware fields and excluded from
/// hardware storage accounting (Section 14 & Section 16).
struct SectorInstrumentation {
    uint64_t install_cycle = 0;          ///< Core cycle when sector tag was allocated.
    uint64_t accessed_offset_bitmap = 0; ///< Distinct sector offsets hit by demand lookups.
    uint32_t initial_width = 0;          ///< Number of PTEs installed on initial allocation.
    uint32_t max_resident_width = 0;     ///< Peak simultaneous PTEs owned by this sector.
    uint32_t expansion_count = 0;        ///< Number of post-insertion PTE additions.
    uint32_t contraction_count = 0;      ///< Number of PTE-level evictions shrinking sector.
    uint64_t rereference_count = 0;      ///< Number of demand PTE hits during this residency.
    RefillSource refill_source = RefillSource::OTHER; ///< Leaf PTW source on initial install.
    bool     is_non_compulsory = false;  ///< Whether initial install was non-compulsory.

    void reset() {
        install_cycle = 0;
        accessed_offset_bitmap = 0;
        initial_width = 0;
        max_resident_width = 0;
        expansion_count = 0;
        contraction_count = 0;
        rereference_count = 0;
        refill_source = RefillSource::OTHER;
        is_non_compulsory = false;
    }
};

/// Tag Directory entry (Section 5.1).
/// Architectural fields: valid (1b), sector_tag (27b default), ownership_bitmap
/// (12b default), optional ASID, plus independent sector-level LRU recency.
struct SectorTagEntry {
    bool            valid = false;
    uint64_t        sector_tag = 0;
    uint16_t        asid = 0;
    OwnershipBitmap ownership_bitmap; ///< Bit i == 1 iff this sector owns Aux[i] & Data[i].
    uint64_t        last_access = 0;  ///< Monotonic access sequence for exact Sector LRU.
    uint8_t         rrpv = 0;         ///< M-bit Re-Reference Prediction Value for Sector SRRIP.

    /// Simulator-only lifetime/footprint tracking (excluded from hardware area).
    SectorInstrumentation stats_meta;

    void clear() {
        valid = false;
        sector_tag = 0;
        asid = 0;
        ownership_bitmap.clear_all();
        last_access = 0;
        rrpv = 0;
        stats_meta.reset();
    }
};

/// Auxiliary Directory entry (Section 5.2).
/// Logical hardware encoding: | Valid (1 bit) | Sector Offset (log2(W) bits) |.
///   0xx : Invalid
///   100..111 : Valid with sector offset 0..3 (for W=4)
/// Auxiliary entry A[i] always corresponds 1:1 with Data entry D[i].
/// No explicit data pointer and no explicit reverse parent-tag pointer are stored.
struct AuxEntry {
    bool     valid = false;
    uint8_t  sector_offset = 0; ///< Intra-sector offset in [0, sector_width - 1].
    uint64_t last_access = 0;   ///< Monotonic access sequence for exact PTE-level LRU.
    uint8_t  rrpv = 0;          ///< M-bit Re-Reference Prediction Value for PTE-level SRRIP.

    void clear() {
        valid = false;
        sector_offset = 0;
        last_access = 0;
        rrpv = 0;
    }
};

/// Data Array entry (Section 5.3).
/// Stores ChampSim's translated PPN and associated translation metadata.
/// Validity of D[i] is governed solely by Aux[i].valid.
struct PTEDataEntry {
    uint64_t     ppn = 0;                           ///< Physical Page Number (8-byte PTE payload).
    uint64_t     stalls = 0;                        ///< Optional prefetch stall metadata (ChampSim compat).
    RefillSource refill_source = RefillSource::OTHER; ///< PTW source that brought this PTE in.
    bool         was_demanded = false;              ///< Instrumentation: true if demanded or hit.
    bool         spec_inserted = false;             ///< Instrumentation: true if installed as speculative neighbor in current ROI.
    uint64_t     demand_id = 0;                     ///< Instrumentation: non-zero ID for ROI-installed demanded PTEs.
    bool         demand_reused = false;             ///< Instrumentation: true if demanded PTE got >=1 subsequent demand hit.

    void clear() {
        ppn = 0;
        stalls = 0;
        refill_source = RefillSource::OTHER;
        was_demanded = false;
        spec_inserted = false;
        demand_id = 0;
        demand_reused = false;
    }
};

/// Logical per-set container holding the three decoupled arrays (Section 5.4).
struct DecoupledSTLBSet {
    std::vector<SectorTagEntry> tags; ///< Tag Directory ways (size = num_tag_ways).
    std::vector<AuxEntry>       aux;  ///< Auxiliary Directory ways (size = num_data_ways).
    std::vector<PTEDataEntry>   data; ///< Data Array slots (size = num_data_ways, 1:1 with aux).
};

// =============================================================================
// 5. Lookup & Fill Return Structures
// =============================================================================

/// Result of a forward lookup (demand or read-only probe).
struct LookupResponse {
    LookupResult result = LookupResult::SECTOR_MISS;
    size_t       set_index = 0;
    size_t       tag_way = INVALID_WAY;  ///< Valid on PTE_HIT and SECTOR_HIT_PTE_MISS.
    size_t       data_way = INVALID_WAY; ///< Valid on PTE_HIT only.
    uint64_t     ppn = 0;                ///< Translated PPN on PTE_HIT.
    uint64_t     stalls = 0;             ///< Associated stall cycle metadata on PTE_HIT.
};

/// Detailed result of a fill (insertion or expansion) operation.
struct FillResult {
    FillOutcome outcome = FillOutcome::ALLOCATION_FAILED;
    size_t      set_index = 0;
    size_t      tag_way = INVALID_WAY;
    size_t      demand_data_way = INVALID_WAY;
    uint32_t    requested_width = 0;
    uint32_t    actual_width = 0;
    uint32_t    sector_evictions = 0;
    uint32_t    pte_evictions = 0;
    bool        partial_fill = false;
};

/// Callback supplied by the simulator/caller to query whether a neighboring VPN
/// in the same sector has an already-allocated, valid physical translation.
/// Must return true and write `*out_ppn` ONLY if a valid translation exists.
using NeighborLookupFn = std::function<bool(uint64_t neighbor_vpn, uint64_t *out_ppn)>;

// =============================================================================
// 6. Comprehensive Statistics Structure (Section 14)
// =============================================================================

/// Per-refill-source breakdown for evictions and re-references (L2, LLC, DRAM, Other).
struct RefillSourceStats {
    uint64_t sector_installs = 0;
    uint64_t sector_evictions = 0;
    uint64_t pte_evictions = 0;
    uint64_t evicted_sector_rereference_sum = 0;
    uint64_t evicted_sector_occupancy_sum = 0;
    uint64_t evicted_sector_accessed_offsets_sum = 0;
};

/// Complete statistics for the Decoupled Variable-Width Sectored STLB.
struct DecoupledSTLBStats {
    // --- Lookup statistics (Section 14.1) ---
    // Invariants:
    //   stlb_accesses      == stlb_pte_hits + stlb_sector_hit_pte_misses + stlb_sector_misses
    //   stlb_sector_hits   == stlb_pte_hits + stlb_sector_hit_pte_misses
    //   stlb_total_misses  == stlb_sector_hit_pte_misses + stlb_sector_misses
    uint64_t stlb_accesses = 0;
    uint64_t stlb_pte_hits = 0;
    uint64_t stlb_sector_hits = 0;
    uint64_t stlb_sector_hit_pte_misses = 0;
    uint64_t stlb_sector_misses = 0;
    uint64_t stlb_total_misses = 0;

    // --- Allocation statistics (Section 14.2) ---
    uint64_t sector_insertions = 0;
    uint64_t sector_expansions = 0;
    std::vector<uint64_t> requested_insertion_width_histogram; ///< Indexed by width [0..sector_width].
    std::vector<uint64_t> actual_insertion_width_histogram;    ///< Indexed by width [0..sector_width].
    uint64_t partial_initial_fills = 0;
    uint64_t duplicate_fill_avoided = 0;
    uint64_t allocation_failures = 0;

    // --- Replacement statistics (Section 14.3) ---
    uint64_t pte_level_evictions = 0;
    uint64_t sector_level_evictions = 0;
    uint64_t pte_evictions_due_to_sector_replacement = 0;
    uint64_t sector_invalidations_due_to_last_pte_eviction = 0;
    /// Histogram [0..sector_width] (bins 1..W populated) of how many valid PTEs
    /// were invalidated when a Tag Directory replacement invoked evict_sector().
    /// Excludes last-PTE contractions and end-of-ROI flushes; bin W counts
    /// tag evictions that wiped out a full W-PTE sector.
    std::vector<uint64_t> sector_level_eviction_width_histogram;

    uint64_t tag_pressure_events = 0;      ///< New sector: tag full, PTE slots sufficient.
    uint64_t data_pressure_events = 0;     ///< Expansion or new sector w/ free tag: PTE slots full.
    uint64_t combined_pressure_events = 0; ///< New sector: both tag & PTE slots exhausted.

    uint64_t additional_pte_evictions_after_sector_eviction = 0;
    uint64_t reverse_owner_lookups = 0;

    // --- Occupancy statistics (Section 14.4) ---
    // Sampled periodically every `occupancy_sample_interval` demand accesses + ROI end.
    uint64_t occupancy_samples = 0;
    uint64_t sampled_valid_tags_sum = 0;
    uint64_t sampled_valid_ptes_sum = 0;
    uint64_t sampled_total_tag_slots_sum = 0;
    uint64_t sampled_total_data_slots_sum = 0;
    std::vector<uint64_t> resident_sector_occupancy_histogram; ///< [0..sector_width], 1..W populated.

    // Pressure-point slack distributions
    uint64_t free_pte_slots_at_tag_pressure_events = 0;
    uint64_t free_pte_slots_at_tag_pressure_sum = 0;
    std::vector<uint64_t> free_pte_slots_at_tag_pressure_hist; ///< [0..num_data_ways]

    uint64_t free_tag_slots_at_data_pressure_events = 0;
    uint64_t free_tag_slots_at_data_pressure_sum = 0;
    std::vector<uint64_t> free_tag_slots_at_data_pressure_hist; ///< [0..num_tag_ways]

    // --- Sector lifetime statistics (Section 14.5) ---
    uint64_t completed_sectors = 0; ///< Sectors evicted or invalidated due to last-PTE eviction.
    uint64_t sector_initial_width_sum = 0;
    uint64_t sector_max_resident_width_sum = 0;
    uint64_t sector_distinct_offsets_accessed_sum = 0;
    uint64_t sector_expansion_count_sum = 0;
    uint64_t sector_contraction_count_sum = 0;
    uint64_t sector_lifetime_cycles_sum = 0;
    std::vector<uint64_t> sector_distinct_offsets_accessed_hist; ///< [0..sector_width]
    std::vector<uint64_t> sector_max_resident_width_hist;        ///< [0..sector_width]

    // --- Translation refill cost statistics (Section 14.6) ---
    std::array<RefillSourceStats, static_cast<size_t>(RefillSource::COUNT)> refill_source_stats;

    // --- Pollution & speculative waste statistics ---
    uint64_t spec_ptes_inserted = 0;           ///< Speculative neighboring PTEs installed.
    uint64_t spec_ptes_hit = 0;                ///< Speculative PTEs hit by >=1 demand lookup before eviction.
    uint64_t spec_ptes_evicted_unused = 0;     ///< Speculative PTEs evicted without ever being demanded.
    uint64_t spec_displaced_ptes = 0;          ///< Valid PTEs directly evicted to make room for speculative neighbors.
    uint64_t spec_displaced_demanded_ptes = 0; ///< Subset of spec_displaced_ptes whose victim had been demanded/hit.
    uint64_t direct_pollution_misses = 0;      ///< Demand misses whose VPN was directly displaced by a speculative fill.

    // --- Normal (demand-side / zero-reuse) pollution statistics ---
    uint64_t demand_ptes_evicted = 0;          ///< Demanded PTEs evicted during ROI (excludes flush).
    uint64_t dead_demand_evictions = 0;        ///< Demanded PTEs evicted with 0 subsequent demand hits.
    uint64_t dead_entry_displacements = 0;     ///< Valid PTEs evicted by a demanded PTE that later died with 0 hits.
    uint64_t dead_entry_pollution_misses = 0;  ///< Demand misses on PTEs displaced by a dead (0-reuse) demanded PTE.

    void reset(uint32_t sector_width, uint32_t num_tag_ways, uint32_t num_data_ways);
};

// =============================================================================
// 7. DecoupledSTLB Class
// =============================================================================

/// Core implementation of the SAFAR Decoupled Variable-Width Sectored STLB.
///
/// Thread-safety: Single-core / per-core instance (matches ChampSim's per-core
/// `O3_CPU::STLB` ownership model). Every directory mutation is logically atomic.
class DecoupledSTLB {
public:
    DecoupledSTLB();
    explicit DecoupledSTLB(const DecoupledSTLBConfig &cfg);

    /// Initialize (or re-initialize) directory arrays and derived bitmasks from `cfg`.
    /// Aborts with diagnostic error if `cfg.validate()` fails.
    void init(const DecoupledSTLBConfig &cfg);

    /// Reset all ROI statistics without clearing warm resident translations.
    /// Also resets per-sector instrumentation counters on currently resident tags
    /// so ROI lifetime measurements are not polluted by warmup activity.
    void reset_stats(uint64_t current_cycle = 0);

    /// Clear all directory state AND statistics (cold start).
    void clear_all();

    /// Flush all resident sectors at end of simulation to account for residual
    /// lifetime/occupancy statistics (analogous to ChampSim's flush_stat_counters).
    void flush_all(uint64_t current_cycle);

    // -------------------------------------------------------------------------
    // Address Decomposition (Section 4)
    // -------------------------------------------------------------------------

    /// Decompose a VPN (already shifted by LOG2_PAGE_SIZE) into sector_tag,
    /// set_index, and sector_offset using configured power-of-two geometry.
    SectorAddress decompose_address(uint64_t vpn, uint16_t asid = 0) const;

    /// Reconstruct a VPN from its decomposed sector components.
    uint64_t compose_vpn(uint64_t sector_tag, uint32_t set_index, uint8_t sector_offset) const;

    // -------------------------------------------------------------------------
    // Forward Lookup (Section 6)
    // -------------------------------------------------------------------------

    /// Perform a demand STLB lookup:
    ///   - Parallel Tag Directory comparison + Auxiliary offset-match bitmap
    ///   - Bitwise AND of ownership_bitmap & offset_match_bitmap
    ///   - Updates demand lookup statistics and (on PTE_HIT) both PTE & Sector LRU
    ///   - Periodically samples resident occupancy statistics
    LookupResponse lookup(uint64_t vpn, uint16_t asid, uint64_t current_cycle);

    /// Side-effect-free lookup for internal fill rechecks and non-demand probes.
    /// Does NOT modify demand lookup statistics or LRU state.
    LookupResponse probe_readonly(uint64_t vpn, uint16_t asid = 0) const;

    // -------------------------------------------------------------------------
    // Fill: Sector Insertion & Post-Insertion Expansion (Sections 9, 10, 12)
    // -------------------------------------------------------------------------

    /// Install a completed translation (and optionally available neighbors within
    /// the same sector) into the decoupled STLB.
    ///
    /// Handles:
    ///   - Concurrent-fill rechecks (duplicate avoidance)
    ///   - Existing-sector expansion (Cases 1 & 2)
    ///   - New-sector variable-width insertion (Cases 3, 4, 5, 6)
    ///   - Partial initial fills when neighboring PTEs are not allocated
    ///   - Destination sector & newly-allocated slot protection during eviction
    FillResult fill(uint64_t vpn,
                    uint64_t ppn,
                    uint16_t asid,
                    RefillSource refill_source,
                    uint64_t current_cycle,
                    const NeighborLookupFn &neighbor_lookup = nullptr,
                    uint64_t stalls = 0);

    // -------------------------------------------------------------------------
    // Reverse Ownership Lookup & Two-Level Replacement (Sections 7 & 8)
    // -------------------------------------------------------------------------

    /// Recover the owning Tag Directory way for a valid Auxiliary way `aux_way`
    /// by scanning `ownership_bitmap` across all valid tags in `set`.
    /// Asserts that exactly one valid sector owns `aux_way`.
    size_t find_owner(size_t set, size_t aux_way, bool record_stat = true);

    /// Const overload of reverse ownership lookup (for validation/read-only queries).
    size_t find_owner_const(size_t set, size_t aux_way) const;

    /// Level-1 victim selection: select an auxiliary/data way to allocate/evict.
    /// When `prefer_invalid` is true (default), prefers invalid slots first;
    /// otherwise selects a valid victim using PTEReplacementPolicy (LRU or SRRIP,
    /// performing SRRIP aging in-place when needed) while excluding any way in
    /// `protected_aux_mask` or owned by `protected_tag_way`.
    size_t select_pte_victim(size_t set,
                             const OwnershipBitmap &protected_aux_mask,
                             size_t protected_tag_way = INVALID_WAY,
                             bool prefer_invalid = true);

    /// Level-2 victim selection: select a Tag Directory way to allocate/evict.
    /// Prefers invalid tags; otherwise applies the configured SectorReplacementPolicy
    /// (SECTOR_LRU, SECTOR_RRIP with in-place aging, etc.) excluding `protected_tag_way`.
    size_t select_sector_victim(size_t set, size_t protected_tag_way = INVALID_WAY);

    /// Evict a single valid PTE slot via reverse ownership lookup.
    /// Shrinks the parent sector; invalidates the parent sector tag if its last
    /// owned PTE is removed.
    void evict_pte(size_t set, size_t aux_way, uint64_t current_cycle);

    /// Evict an entire valid sector tag and all of its owned PTE slots.
    /// Returns the number of PTE slots freed.
    size_t evict_sector(size_t set, size_t tag_way, uint64_t current_cycle);

    // -------------------------------------------------------------------------
    // Invalidation & Address-Space Isolation (Sections 4 & 12)
    // -------------------------------------------------------------------------

    /// Invalidate a single VPN (and ASID if `use_asid` is enabled).
    /// Removes the PTE from its owning sector and invalidates the sector tag if
    /// that was its last resident PTE. Returns true if an entry was invalidated.
    bool invalidate_vpn(uint64_t vpn, uint16_t asid, uint64_t current_cycle);

    /// Invalidate all sectors belonging to `asid` (context switch / ASID flush).
    /// Returns the number of sectors invalidated.
    size_t invalidate_asid(uint16_t asid, uint64_t current_cycle);

    // -------------------------------------------------------------------------
    // Architectural Invariant Validation (Section 13)
    // -------------------------------------------------------------------------

    /// Verify all 12 architectural invariants on `set`. Aborts with diagnostic
    /// message if any invariant is violated.
    void validate_set(size_t set) const;

    /// Verify all 12 architectural invariants across all sets.
    void validate_all() const;

    // -------------------------------------------------------------------------
    // Sampling, Storage Accounting, & Reporting (Sections 14 & 16)
    // -------------------------------------------------------------------------

    /// Take one snapshot sample of resident tag/data utilization and occupancy.
    void sample_resident_occupancy();

    /// Compute exact architectural hardware storage (no sizeof(), metadata separate).
    HardwareStorageBreakdown compute_hardware_storage() const;

    /// Print human-readable statistics and hardware storage summary.
    void print_stats(std::ostream &out, uint32_t cpu) const;

    /// Export machine-readable CSV scalars and 2-row histograms/vectors matching
    /// ChampSim-SC's `CSV_STATS_BEGIN..END` schema.
    void print_csv_stats(std::ostream &csv, uint32_t cpu) const;

    // -------------------------------------------------------------------------
    // Accessors (primarily for unit tests and inspection)
    // -------------------------------------------------------------------------

    const DecoupledSTLBConfig &config() const { return cfg_; }
    const DecoupledSTLBStats  &stats() const { return stats_; }
    const DecoupledSTLBSet    &get_set(size_t set) const { return sets_[set]; }
    uint64_t                   access_sequence() const { return access_seq_; }
    uint32_t                   offset_bits() const { return offset_bits_; }
    uint32_t                   set_bits() const { return set_bits_; }

private:
    DecoupledSTLBConfig           cfg_;
    std::vector<DecoupledSTLBSet> sets_;
    DecoupledSTLBStats            stats_;

    // Derived bit-manipulation parameters (precomputed in init())
    uint32_t offset_bits_ = 2;
    uint32_t set_bits_ = 7;
    uint64_t offset_mask_ = 0x3ULL;
    uint64_t set_mask_ = 0x7FULL;

    // Derived RRIP saturation bounds (precomputed in init() from cfg_.rrip_bits)
    uint8_t  rrpv_max_ = 3;         ///< (1 << rrip_bits) - 1 (distant re-reference)
    uint8_t  rrpv_insert_long_ = 2; ///< rrpv_max_ - 1 (standard SRRIP long insertion)

    // Monotonically increasing access sequence number for unambiguous exact LRU
    // ordering even when multiple accesses occur in the same simulator cycle.
    uint64_t access_seq_ = 0;

    // Instrumentation-only direct pollution filter: VPNs (with ASID when enabled)
    // evicted specifically to create room for speculative neighboring PTEs.
    std::unordered_set<uint64_t> displaced_by_spec_;

    // Instrumentation-only normal (dead-on-arrival demand) pollution tracker:
    // tracks victims evicted by ROI-installed demanded PTEs and credits
    // dead_entry_pollution_misses iff the evicting demanded PTE dies with 0 hits.
    uint64_t next_demand_id_ = 1;
    std::unordered_map<uint64_t, std::vector<uint64_t>> live_victims_by_demand_id_;
    std::unordered_map<uint64_t, uint64_t>              live_evictor_by_victim_;
    std::unordered_map<uint64_t, uint32_t>              live_victim_misses_by_id_;
    std::unordered_set<uint64_t>                        displaced_by_dead_;

    inline uint64_t make_pollution_key(uint64_t vpn, uint16_t asid) const {
        return cfg_.use_asid
                   ? ((static_cast<uint64_t>(asid) << 48) | (vpn & ((1ULL << 48) - 1ULL)))
                   : vpn;
    }

    // Helper: record victim VPN in direct pollution filter before a speculative-
    // driven PTE eviction (Cases 4 & 6 in fill()). Does not affect hardware state.
    void record_spec_displacement_before_evict(size_t set, size_t aux_way);

    // Helpers for normal (dead-on-arrival demand) pollution tracking:
    uint64_t register_demand_install(const std::vector<uint64_t> &evicted_victim_keys);
    void     mark_demand_reused(uint64_t demand_id);
    void     finalize_demand_eviction(uint64_t demand_id, bool was_reused);
    void     clear_dead_tracking_for_key(uint64_t key);
    void     record_miss_for_dead_tracking(uint64_t key);
    uint64_t victim_key_for_aux(size_t set, size_t aux_way) const;

    // Helper: check whether tag entry `t` in `set` matches (sector_tag, asid).
    inline bool tag_matches(const SectorTagEntry &entry, uint64_t sector_tag, uint16_t asid) const {
        if (!entry.valid) return false;
        if (entry.sector_tag != sector_tag) return false;
        if (cfg_.use_asid && entry.asid != asid) return false;
        return true;
    }

    // Helper: find matching Tag Directory way in `set`, or INVALID_WAY.
    size_t find_matching_tag_way(size_t set, uint64_t sector_tag, uint16_t asid) const;

    // Helper: find first invalid Tag Directory way in `set`, or INVALID_WAY.
    size_t find_free_tag_way(size_t set) const;

    // Helper: count invalid auxiliary/data ways in `set`.
    size_t count_free_aux_ways(size_t set) const;

    // Helper: count invalid tag ways in `set`.
    size_t count_free_tag_ways(size_t set) const;

    // Helper: find first invalid auxiliary way not in `protected_aux_mask`, or INVALID_WAY.
    size_t find_free_aux_way(size_t set, const OwnershipBitmap &protected_aux_mask) const;

    // Helper: build the auxiliary offset-match bitmap for `requested_offset` in `set`.
    OwnershipBitmap build_offset_match_bitmap(size_t set, uint8_t requested_offset) const;

    // Helper: compute recency timestamp for a newly installed speculative neighbor PTE (LRU).
    uint64_t compute_speculative_timestamp(size_t set, uint64_t demand_seq) const;

    // Helper: compute initial RRPV for a newly installed speculative neighbor PTE (SRRIP).
    uint8_t compute_speculative_rrpv() const;

    // Helper: record lifetime, occupancy, and refill-source metrics when a sector leaves.
    void record_sector_completion(const SectorTagEntry &tag_entry, uint64_t current_cycle);

    // Helper: compute modular sector victim score (lower = more preferred victim).
    uint64_t compute_sector_victim_key(size_t set, size_t tag_way, uint32_t &tie_occ) const;
};

} // namespace safar

#endif // DECOUPLED_STLB_H
