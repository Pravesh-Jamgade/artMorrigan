// =============================================================================
// SAFAR — Decoupled Variable-Width Sectored STLB
// File: src/decoupled_stlb.cc
//
// Implements all core operations for the decoupled variable-width sectored STLB:
//   - Configuration validation and policy string parsing/formatting
//   - Generalized power-of-two address decomposition and composition
//   - Parallel Tag Directory + Auxiliary Directory forward lookup
//   - Reverse ownership bitmap scan (zero explicit parent-tag pointers)
//   - Two-level LRU replacement (PTE-level LRU + modular Sector-level LRU)
//   - Explicit 6-case resource management (insertion & post-insertion expansion)
//   - Concurrent-fill rechecks and destination-sector victim protection
//   - 12-invariant debug set validation
//   - Exact analytical hardware storage accounting (no sizeof())
//   - Human-readable and ChampSim-SC CSV statistics reporting
// =============================================================================

#include "decoupled_stlb.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <iomanip>
#include <limits>
#include <sstream>

namespace safar {

// =============================================================================
// Internal Math & String Helpers
// =============================================================================

namespace {

/// Return true iff `x` is a strictly positive power of two.
inline bool is_power_of_two(uint32_t x) {
    return (x > 0u) && ((x & (x - 1u)) == 0u);
}

/// Exact base-2 logarithm for a power-of-two integer `x >= 1`.
inline uint32_t exact_log2(uint32_t x) {
    assert(is_power_of_two(x));
    uint32_t bits = 0;
    while (x > 1u) {
        x >>= 1u;
        ++bits;
    }
    return bits;
}

/// Ceiling base-2 logarithm for `x >= 1` (returns 0 for x <= 1).
/// Used for exact hardware replacement-metadata bit accounting.
inline uint32_t ceil_log2(uint32_t x) {
    if (x <= 1u) return 0u;
    uint32_t bits = 0;
    uint32_t v = x - 1u;
    while (v > 0u) {
        v >>= 1u;
        ++bits;
    }
    return bits;
}

/// Lowercase copy of a string for case-insensitive CLI/INI parsing.
std::string to_lower_copy(const std::string &in) {
    std::string out = in;
    for (char &ch : out) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

/// Safe double division returning 0.0 when denominator is zero.
inline double safe_div(double num, double den) {
    return (den > 0.0) ? (num / den) : 0.0;
}

} // namespace

// =============================================================================
// Policy Enum Conversion Helpers
// =============================================================================

const char *to_string(PTEReplacementPolicy policy) {
    switch (policy) {
        case PTEReplacementPolicy::LRU:  return "LRU";
        case PTEReplacementPolicy::RRIP: return "RRIP";
    }
    return "UNKNOWN";
}

const char *to_string(SectorReplacementPolicy policy) {
    switch (policy) {
        case SectorReplacementPolicy::SECTOR_LRU:        return "SECTOR_LRU";
        case SectorReplacementPolicy::OLDEST_PTE:        return "OLDEST_PTE";
        case SectorReplacementPolicy::YOUNGEST_PTE:      return "YOUNGEST_PTE";
        case SectorReplacementPolicy::AVERAGE_PTE_AGE:   return "AVERAGE_PTE_AGE";
        case SectorReplacementPolicy::MINIMUM_OCCUPANCY: return "MINIMUM_OCCUPANCY";
        case SectorReplacementPolicy::SECTOR_RRIP:       return "SECTOR_RRIP";
    }
    return "UNKNOWN";
}

const char *to_string(SpeculativeInsertPolicy policy) {
    switch (policy) {
        case SpeculativeInsertPolicy::DEMAND_MRU:   return "DEMAND_MRU";
        case SpeculativeInsertPolicy::BELOW_DEMAND: return "BELOW_DEMAND";
        case SpeculativeInsertPolicy::LRU_PRIORITY: return "LRU_PRIORITY";
    }
    return "UNKNOWN";
}

const char *to_string(ReverseMappingMode mode) {
    switch (mode) {
        case ReverseMappingMode::BITMAP_SCAN: return "bitmap_scan";
    }
    return "UNKNOWN";
}

const char *to_string(RefillSource src) {
    switch (src) {
        case RefillSource::OTHER: return "OTHER";
        case RefillSource::L2:    return "L2";
        case RefillSource::LLC:   return "LLC";
        case RefillSource::DRAM:  return "DRAM";
        default:                  return "UNKNOWN";
    }
}

bool parse_pte_replacement(const std::string &s, PTEReplacementPolicy &out) {
    const std::string low = to_lower_copy(s);
    if (low == "lru") {
        out = PTEReplacementPolicy::LRU;
        return true;
    }
    if (low == "rrip" || low == "srrip" || low == "pte_rrip" || low == "aux_rrip") {
        out = PTEReplacementPolicy::RRIP;
        return true;
    }
    return false;
}

bool parse_sector_replacement(const std::string &s, SectorReplacementPolicy &out) {
    const std::string low = to_lower_copy(s);
    if (low == "lru" || low == "sector_lru" || low == "tag_lru") {
        out = SectorReplacementPolicy::SECTOR_LRU;
        return true;
    }
    if (low == "rrip" || low == "srrip" || low == "sector_rrip" || low == "tag_rrip") {
        out = SectorReplacementPolicy::SECTOR_RRIP;
        return true;
    }
    if (low == "oldest_pte") {
        out = SectorReplacementPolicy::OLDEST_PTE;
        return true;
    }
    if (low == "youngest_pte") {
        out = SectorReplacementPolicy::YOUNGEST_PTE;
        return true;
    }
    if (low == "average_pte_age") {
        out = SectorReplacementPolicy::AVERAGE_PTE_AGE;
        return true;
    }
    if (low == "minimum_occupancy" || low == "min_occupancy") {
        out = SectorReplacementPolicy::MINIMUM_OCCUPANCY;
        return true;
    }
    return false;
}

bool parse_spec_insert_policy(const std::string &s, SpeculativeInsertPolicy &out) {
    const std::string low = to_lower_copy(s);
    if (low == "demand_mru" || low == "mru") {
        out = SpeculativeInsertPolicy::DEMAND_MRU;
        return true;
    }
    if (low == "below_demand" || low == "mid") {
        out = SpeculativeInsertPolicy::BELOW_DEMAND;
        return true;
    }
    if (low == "lru_priority" || low == "lru") {
        out = SpeculativeInsertPolicy::LRU_PRIORITY;
        return true;
    }
    return false;
}

bool parse_reverse_mapping(const std::string &s, ReverseMappingMode &out) {
    const std::string low = to_lower_copy(s);
    if (low == "bitmap_scan") {
        out = ReverseMappingMode::BITMAP_SCAN;
        return true;
    }
    return false;
}

// =============================================================================
// Configuration Validation (Section 3)
// =============================================================================

bool DecoupledSTLBConfig::validate(std::string *err_msg) const {
    auto fail = [&](const std::string &msg) -> bool {
        if (err_msg) *err_msg = msg;
        return false;
    };

    if (!is_power_of_two(num_sets))
        return fail("num_sets must be a positive power of two");
    if (!is_power_of_two(sector_width))
        return fail("sector_width must be a positive power of two");
    if (sector_width > 64u)
        return fail("sector_width must be <= 64 (for 64-bit accessed_offset_bitmap)");
    if (num_tag_ways == 0u)
        return fail("num_tag_ways must be >= 1");
    if (num_data_ways == 0u || num_data_ways > MAX_SUPPORTED_DATA_WAYS)
        return fail("num_data_ways must be in [1, MAX_SUPPORTED_DATA_WAYS]");
    if (sector_width > num_data_ways)
        return fail("sector_width cannot exceed num_data_ways");
    if (min_resident_occupancy == 0u || min_resident_occupancy > sector_width)
        return fail("min_resident_occupancy must be in [1, sector_width]");
    if (initial_insertion_width == 0u || initial_insertion_width > sector_width)
        return fail("initial_insertion_width must be in [1, sector_width]");
    if (min_initial_width > max_initial_width)
        return fail("min_initial_width cannot exceed max_initial_width");
    if (pte_payload_bytes == 0u)
        return fail("pte_payload_bytes must be >= 1");
    if (rrip_bits == 0u || rrip_bits > 7u)
        return fail("rrip_bits must be in [1, 7]");

    const uint32_t offset_b = exact_log2(sector_width);
    const uint32_t set_b = exact_log2(num_sets);
    if (vpn_bits <= offset_b + set_b)
        return fail("vpn_bits must exceed log2(num_sets) + log2(sector_width)");

    return true;
}

// =============================================================================
// Statistics Initialization & Reset
// =============================================================================

void DecoupledSTLBStats::reset(uint32_t sector_width, uint32_t num_tag_ways, uint32_t num_data_ways) {
    stlb_accesses = 0;
    stlb_pte_hits = 0;
    stlb_sector_hits = 0;
    stlb_sector_hit_pte_misses = 0;
    stlb_sector_misses = 0;
    stlb_total_misses = 0;

    sector_insertions = 0;
    sector_expansions = 0;
    requested_insertion_width_histogram.assign(sector_width + 1u, 0ULL);
    actual_insertion_width_histogram.assign(sector_width + 1u, 0ULL);
    partial_initial_fills = 0;
    duplicate_fill_avoided = 0;
    allocation_failures = 0;

    pte_level_evictions = 0;
    sector_level_evictions = 0;
    pte_evictions_due_to_sector_replacement = 0;
    sector_invalidations_due_to_last_pte_eviction = 0;
    sector_level_eviction_width_histogram.assign(sector_width + 1u, 0ULL);

    tag_pressure_events = 0;
    data_pressure_events = 0;
    combined_pressure_events = 0;

    additional_pte_evictions_after_sector_eviction = 0;
    reverse_owner_lookups = 0;

    occupancy_samples = 0;
    sampled_valid_tags_sum = 0;
    sampled_valid_ptes_sum = 0;
    sampled_total_tag_slots_sum = 0;
    sampled_total_data_slots_sum = 0;
    resident_sector_occupancy_histogram.assign(sector_width + 1u, 0ULL);

    free_pte_slots_at_tag_pressure_events = 0;
    free_pte_slots_at_tag_pressure_sum = 0;
    free_pte_slots_at_tag_pressure_hist.assign(num_data_ways + 1u, 0ULL);

    free_tag_slots_at_data_pressure_events = 0;
    free_tag_slots_at_data_pressure_sum = 0;
    free_tag_slots_at_data_pressure_hist.assign(num_tag_ways + 1u, 0ULL);

    completed_sectors = 0;
    sector_initial_width_sum = 0;
    sector_max_resident_width_sum = 0;
    sector_distinct_offsets_accessed_sum = 0;
    sector_expansion_count_sum = 0;
    sector_contraction_count_sum = 0;
    sector_lifetime_cycles_sum = 0;
    sector_distinct_offsets_accessed_hist.assign(sector_width + 1u, 0ULL);
    sector_max_resident_width_hist.assign(sector_width + 1u, 0ULL);

    for (auto &rs : refill_source_stats) {
        rs = RefillSourceStats{};
    }

    spec_ptes_inserted = 0;
    spec_ptes_hit = 0;
    spec_ptes_evicted_unused = 0;
    spec_displaced_ptes = 0;
    spec_displaced_demanded_ptes = 0;
    direct_pollution_misses = 0;

    demand_ptes_evicted = 0;
    dead_demand_evictions = 0;
    dead_entry_displacements = 0;
    dead_entry_pollution_misses = 0;
}

// =============================================================================
// DecoupledSTLB Lifecycle Methods
// =============================================================================

DecoupledSTLB::DecoupledSTLB() {
    init(DecoupledSTLBConfig{});
}

DecoupledSTLB::DecoupledSTLB(const DecoupledSTLBConfig &cfg) {
    init(cfg);
}

void DecoupledSTLB::init(const DecoupledSTLBConfig &cfg) {
    std::string err;
    if (!cfg.validate(&err)) {
        std::cerr << "[DECOUPLED_STLB_ERROR] Invalid configuration: " << err << std::endl;
        std::abort();
    }

    cfg_ = cfg;
    offset_bits_ = exact_log2(cfg_.sector_width);
    set_bits_ = exact_log2(cfg_.num_sets);
    offset_mask_ = static_cast<uint64_t>(cfg_.sector_width) - 1ULL;
    set_mask_ = static_cast<uint64_t>(cfg_.num_sets) - 1ULL;
    rrpv_max_ = static_cast<uint8_t>((1u << cfg_.rrip_bits) - 1u);
    rrpv_insert_long_ = (rrpv_max_ > 0u) ? static_cast<uint8_t>(rrpv_max_ - 1u) : 0u;

    // Allocate all sets with independent Tag, Auxiliary, and Data arrays.
    sets_.resize(cfg_.num_sets);
    for (uint32_t s = 0; s < cfg_.num_sets; ++s) {
        sets_[s].tags.assign(cfg_.num_tag_ways, SectorTagEntry{});
        sets_[s].aux.assign(cfg_.num_data_ways, AuxEntry{});
        sets_[s].data.assign(cfg_.num_data_ways, PTEDataEntry{});
    }

    // Start monotonic sequence counter high enough that speculative LRU_PRIORITY
    // timestamps can safely subtract without hitting 0.
    access_seq_ = 1ULL << 20;
    displaced_by_spec_.clear();
    next_demand_id_ = 1;
    live_victims_by_demand_id_.clear();
    live_evictor_by_victim_.clear();
    live_victim_misses_by_id_.clear();
    displaced_by_dead_.clear();
    stats_.reset(cfg_.sector_width, cfg_.num_tag_ways, cfg_.num_data_ways);
}

void DecoupledSTLB::reset_stats(uint64_t current_cycle) {
    stats_.reset(cfg_.sector_width, cfg_.num_tag_ways, cfg_.num_data_ways);
    displaced_by_spec_.clear();
    next_demand_id_ = 1;
    live_victims_by_demand_id_.clear();
    live_evictor_by_victim_.clear();
    live_victim_misses_by_id_.clear();
    displaced_by_dead_.clear();

    // Keep warm directory contents intact, but reset instrumentation-only
    // per-sector and pollution markers so ROI measurements exclude warmup activity.
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            SectorTagEntry &tag = sets_[s].tags[t];
            if (tag.valid) {
                const uint32_t occ = static_cast<uint32_t>(tag.ownership_bitmap.count());
                tag.stats_meta.reset();
                tag.stats_meta.install_cycle = current_cycle;
                tag.stats_meta.initial_width = occ;
                tag.stats_meta.max_resident_width = occ;
            }
        }
        for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
            sets_[s].data[d].spec_inserted = false;
            sets_[s].data[d].demand_id     = 0;
            sets_[s].data[d].demand_reused = false;
        }
    }
}

void DecoupledSTLB::clear_all() {
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) sets_[s].tags[t].clear();
        for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
            sets_[s].aux[d].clear();
            sets_[s].data[d].clear();
        }
    }
    access_seq_ = 1ULL << 20;
    stats_.reset(cfg_.sector_width, cfg_.num_tag_ways, cfg_.num_data_ways);
}

void DecoupledSTLB::flush_all(uint64_t current_cycle) {
    // Take one final occupancy sample before draining resident entries.
    sample_resident_occupancy();
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (sets_[s].tags[t].valid) {
                // Record completion metrics for residual sectors without inflating
                // conflict-replacement counters (analogous to flush_stat_counters).
                record_sector_completion(sets_[s].tags[t], current_cycle);
                const OwnershipBitmap bmp = sets_[s].tags[t].ownership_bitmap;
                for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                    if (bmp.test(d)) {
                        mark_demand_reused(sets_[s].data[d].demand_id);
                        sets_[s].aux[d].clear();
                        sets_[s].data[d].clear();
                    }
                }
                sets_[s].tags[t].clear();
            }
        }
    }
}

// =============================================================================
// Address Decomposition (Section 4)
// =============================================================================

SectorAddress DecoupledSTLB::decompose_address(uint64_t vpn, uint16_t asid) const {
    SectorAddress addr;
    addr.vpn           = vpn;
    addr.sector_offset = static_cast<uint8_t>(vpn & offset_mask_);
    addr.set_index     = static_cast<uint32_t>((vpn >> offset_bits_) & set_mask_);
    addr.sector_tag    = vpn >> (offset_bits_ + set_bits_);
    addr.asid          = cfg_.use_asid ? asid : 0u;
    return addr;
}

uint64_t DecoupledSTLB::compose_vpn(uint64_t sector_tag, uint32_t set_index, uint8_t sector_offset) const {
    assert(set_index < cfg_.num_sets);
    assert(sector_offset < cfg_.sector_width);
    return (sector_tag << (offset_bits_ + set_bits_)) |
           (static_cast<uint64_t>(set_index) << offset_bits_) |
           static_cast<uint64_t>(sector_offset);
}

// =============================================================================
// Private Set Search & Bitmap Helpers
// =============================================================================

size_t DecoupledSTLB::find_matching_tag_way(size_t set, uint64_t sector_tag, uint16_t asid) const {
    const auto &tags = sets_[set].tags;
    size_t match = INVALID_WAY;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (tag_matches(tags[t], sector_tag, asid)) {
            assert(match == INVALID_WAY && "Duplicate sector tag detected in set");
            match = t;
        }
    }
    return match;
}

size_t DecoupledSTLB::find_free_tag_way(size_t set) const {
    const auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid) return t;
    }
    return INVALID_WAY;
}

size_t DecoupledSTLB::count_free_aux_ways(size_t set) const {
    const auto &aux = sets_[set].aux;
    size_t free_count = 0;
    for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
        if (!aux[d].valid) ++free_count;
    }
    return free_count;
}

size_t DecoupledSTLB::count_free_tag_ways(size_t set) const {
    const auto &tags = sets_[set].tags;
    size_t free_count = 0;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid) ++free_count;
    }
    return free_count;
}

size_t DecoupledSTLB::find_free_aux_way(size_t set, const OwnershipBitmap &protected_aux_mask) const {
    const auto &aux = sets_[set].aux;
    for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
        if (!aux[d].valid && !protected_aux_mask.test(d)) return d;
    }
    return INVALID_WAY;
}

OwnershipBitmap DecoupledSTLB::build_offset_match_bitmap(size_t set, uint8_t requested_offset) const {
    // Stage 1 (parallel with Tag Directory read): compare requested sector offset
    // against every valid Auxiliary Directory entry to form offset_match_bitmap.
    OwnershipBitmap offset_match;
    const auto &aux = sets_[set].aux;
    for (size_t i = 0; i < cfg_.num_data_ways; ++i) {
        if (aux[i].valid && aux[i].sector_offset == requested_offset) {
            offset_match.set(i);
        }
    }
    return offset_match;
}

// =============================================================================
// Forward Lookup Mechanism (Section 6)
// =============================================================================

LookupResponse DecoupledSTLB::probe_readonly(uint64_t vpn, uint16_t asid) const {
    const SectorAddress addr = decompose_address(vpn, asid);
    const size_t set = addr.set_index;

    LookupResponse resp;
    resp.set_index = set;

    // Stage 1 (logically parallel):
    //   (a) Search all Tag Directory ways for matching sector identity.
    //   (b) Compare requested sector offset against all valid Auxiliary ways.
    const size_t tag_way = find_matching_tag_way(set, addr.sector_tag, addr.asid);
    const OwnershipBitmap offset_match_bitmap = build_offset_match_bitmap(set, addr.sector_offset);

    if (tag_way == INVALID_WAY) {
        // Case C: Sector miss.
        resp.result = LookupResult::SECTOR_MISS;
        return resp;
    }

    // Stage 2: Select matching sector's ownership bitmap and bitwise-AND with
    // offset_match_bitmap to isolate the matching PTE way (if resident).
    resp.tag_way = tag_way;
    const OwnershipBitmap hit_bitmap = sets_[set].tags[tag_way].ownership_bitmap & offset_match_bitmap;

    if (hit_bitmap.any()) {
        // Case A: Exact PTE hit. Invariant 7 guarantees at most one bit is set.
        assert(hit_bitmap.count() == 1u && "Hit bitmap must have exactly one set bit");
        const size_t data_way = hit_bitmap.first_set();

        // Stage 3: Read PTE payload from Data Array slot D[data_way] (1:1 with A[data_way]).
        resp.result   = LookupResult::PTE_HIT;
        resp.data_way = data_way;
        resp.ppn      = sets_[set].data[data_way].ppn;
        resp.stalls   = sets_[set].data[data_way].stalls;
    } else {
        // Case B: Sector tag matched, but requested PTE offset is not installed.
        // Never report a PTE hit solely because the sector tag matched.
        resp.result = LookupResult::SECTOR_HIT_PTE_MISS;
    }
    return resp;
}

LookupResponse DecoupledSTLB::lookup(uint64_t vpn, uint16_t asid, uint64_t /*current_cycle*/) {
    LookupResponse resp = probe_readonly(vpn, asid);
    const SectorAddress addr = decompose_address(vpn, asid);

    // Update demand lookup counters while maintaining exact algebraic identities:
    //   stlb_accesses     == stlb_pte_hits + stlb_sector_hit_pte_misses + stlb_sector_misses
    //   stlb_sector_hits  == stlb_pte_hits + stlb_sector_hit_pte_misses
    //   stlb_total_misses == stlb_sector_hit_pte_misses + stlb_sector_misses
    stats_.stlb_accesses++;

    switch (resp.result) {
        case LookupResult::PTE_HIT: {
            stats_.stlb_pte_hits++;
            stats_.stlb_sector_hits++;

            // Update BOTH PTE-level and Sector-level replacement state:
            //   - LRU: promote monotonic access sequence numbers.
            //   - SRRIP (Hit Priority): promote RRPV to 0 (near-immediate re-reference).
            const uint64_t seq = ++access_seq_;
            sets_[resp.set_index].aux[resp.data_way].last_access = seq;
            sets_[resp.set_index].aux[resp.data_way].rrpv        = 0u;
            sets_[resp.set_index].tags[resp.tag_way].last_access = seq;
            sets_[resp.set_index].tags[resp.tag_way].rrpv        = 0u;

            // Update instrumentation-only demand footprint, speculative-hit, & re-reference counters.
            PTEDataEntry &hit_data = sets_[resp.set_index].data[resp.data_way];
            if (hit_data.spec_inserted && !hit_data.was_demanded) {
                stats_.spec_ptes_hit++;
            }
            if (hit_data.demand_id != 0 && !hit_data.demand_reused) {
                hit_data.demand_reused = true;
                mark_demand_reused(hit_data.demand_id);
            }
            hit_data.was_demanded = true;
            const uint64_t hit_key = make_pollution_key(vpn, asid);
            displaced_by_spec_.erase(hit_key);
            clear_dead_tracking_for_key(hit_key);
            auto &meta = sets_[resp.set_index].tags[resp.tag_way].stats_meta;
            meta.accessed_offset_bitmap |= (1ULL << addr.sector_offset);
            meta.rereference_count++;
            break;
        }
        case LookupResult::SECTOR_HIT_PTE_MISS: {
            // Preserve existing sector; do NOT promote PTE LRU or report hit.
            stats_.stlb_sector_hits++;
            stats_.stlb_sector_hit_pte_misses++;
            stats_.stlb_total_misses++;
            const uint64_t miss_key = make_pollution_key(vpn, asid);
            if (displaced_by_spec_.erase(miss_key) > 0u) {
                stats_.direct_pollution_misses++;
            }
            record_miss_for_dead_tracking(miss_key);
            break;
        }
        case LookupResult::SECTOR_MISS: {
            stats_.stlb_sector_misses++;
            stats_.stlb_total_misses++;
            const uint64_t miss_key = make_pollution_key(vpn, asid);
            if (displaced_by_spec_.erase(miss_key) > 0u) {
                stats_.direct_pollution_misses++;
            }
            record_miss_for_dead_tracking(miss_key);
            break;
        }
    }

    // Periodically sample resident occupancy across all sets.
    if (cfg_.occupancy_sample_interval > 0u &&
        (stats_.stlb_accesses % cfg_.occupancy_sample_interval) == 0u) {
        sample_resident_occupancy();
    }

    return resp;
}

// =============================================================================
// Reverse Ownership Lookup (Section 7)
// =============================================================================

size_t DecoupledSTLB::find_owner_const(size_t set, size_t aux_way) const {
    assert(set < cfg_.num_sets);
    assert(aux_way < cfg_.num_data_ways);

    size_t owner = INVALID_WAY;
    size_t owner_count = 0;

    // Reverse lookup via ownership-bitmap scan across all Tag Directory ways.
    // Modeled as a parallel bit-column check across num_tag_ways tags, not a
    // multi-cycle sequential hardware stall.
    const auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (tags[t].valid && tags[t].ownership_bitmap.test(aux_way)) {
            owner = t;
            ++owner_count;
        }
    }

    assert(owner_count == 1u && "Valid auxiliary entry must have exactly one owning sector");
    return owner;
}

size_t DecoupledSTLB::find_owner(size_t set, size_t aux_way, bool record_stat) {
    if (record_stat) {
        stats_.reverse_owner_lookups++;
    }
    return find_owner_const(set, aux_way);
}

// =============================================================================
// Two-Level Replacement Policy (Sections 8 & 11)
// =============================================================================

size_t DecoupledSTLB::select_pte_victim(size_t set,
                                        const OwnershipBitmap &protected_aux_mask,
                                        size_t protected_tag_way,
                                        bool prefer_invalid) {
    assert(set < cfg_.num_sets);

    // Step 1: When allocating a single slot, prefer an invalid (free) auxiliary slot.
    if (prefer_invalid) {
        const size_t free_way = find_free_aux_way(set, protected_aux_mask);
        if (free_way != INVALID_WAY) {
            return free_way;
        }
    }

    // Step 2: Build combined protection mask: explicitly protected aux slots
    // PLUS all aux slots currently owned by the protected destination sector.
    OwnershipBitmap combined_protected = protected_aux_mask;
    if (protected_tag_way != INVALID_WAY &&
        protected_tag_way < cfg_.num_tag_ways &&
        sets_[set].tags[protected_tag_way].valid) {
        combined_protected = combined_protected | sets_[set].tags[protected_tag_way].ownership_bitmap;
    }

    auto &aux = sets_[set].aux;

    // Step 3: Policy-specific victim selection across valid unprotected aux ways.
    if (cfg_.pte_replacement == PTEReplacementPolicy::RRIP) {
        // SRRIP (Static RRIP): find maximum RRPV among eligible valid victims.
        // If none is at rrpv_max_, age all valid aux entries in the set by
        // delta = (rrpv_max_ - max_rrpv), clamped to rrpv_max_, then select the
        // first eligible way at rrpv_max_.
        bool any_eligible = false;
        uint8_t max_rrpv = 0;
        for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
            if (!aux[d].valid || combined_protected.test(d)) continue;
            if (!any_eligible || aux[d].rrpv > max_rrpv) {
                max_rrpv = aux[d].rrpv;
                any_eligible = true;
            }
        }
        if (!any_eligible) {
            return INVALID_WAY;
        }
        if (max_rrpv < rrpv_max_) {
            const uint8_t delta = static_cast<uint8_t>(rrpv_max_ - max_rrpv);
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (!aux[d].valid) continue;
                const uint32_t aged = static_cast<uint32_t>(aux[d].rrpv) + delta;
                aux[d].rrpv = (aged > rrpv_max_) ? rrpv_max_ : static_cast<uint8_t>(aged);
            }
        }
        for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
            if (!aux[d].valid || combined_protected.test(d)) continue;
            if (aux[d].rrpv == rrpv_max_) {
                return d;
            }
        }
        return INVALID_WAY;
    }

    // Default Level-1 policy: exact LRU (minimum monotonic last_access).
    size_t victim = INVALID_WAY;
    uint64_t oldest_seq = std::numeric_limits<uint64_t>::max();

    for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
        if (!aux[d].valid) continue;
        if (combined_protected.test(d)) continue;
        if (aux[d].last_access < oldest_seq) {
            oldest_seq = aux[d].last_access;
            victim = d;
        }
    }

    return victim;
}

uint64_t DecoupledSTLB::compute_sector_victim_key(size_t set, size_t tag_way, uint32_t &tie_occ) const {
    const SectorTagEntry &tag = sets_[set].tags[tag_way];
    const auto &aux = sets_[set].aux;
    tie_occ = static_cast<uint32_t>(tag.ownership_bitmap.count());

    switch (cfg_.sector_replacement) {
        case SectorReplacementPolicy::SECTOR_LRU:
            // Primary baseline policy: independent sector-level LRU.
            return tag.last_access;

        case SectorReplacementPolicy::OLDEST_PTE: {
            uint64_t oldest = std::numeric_limits<uint64_t>::max();
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (tag.ownership_bitmap.test(d) && aux[d].last_access < oldest) {
                    oldest = aux[d].last_access;
                }
            }
            return oldest;
        }

        case SectorReplacementPolicy::YOUNGEST_PTE: {
            uint64_t youngest = 0;
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (tag.ownership_bitmap.test(d) && aux[d].last_access > youngest) {
                    youngest = aux[d].last_access;
                }
            }
            return youngest;
        }

        case SectorReplacementPolicy::AVERAGE_PTE_AGE: {
            uint64_t sum = 0;
            uint32_t cnt = 0;
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (tag.ownership_bitmap.test(d)) {
                    sum += aux[d].last_access;
                    ++cnt;
                }
            }
            return (cnt > 0u) ? (sum / cnt) : 0ULL;
        }

        case SectorReplacementPolicy::MINIMUM_OCCUPANCY:
            // Keyed primarily by occupancy (smaller = preferred victim),
            // with sector LRU as tie-breaker handled by caller.
            return static_cast<uint64_t>(tie_occ);

        case SectorReplacementPolicy::SECTOR_RRIP:
            // Handled directly by SRRIP aging path in select_sector_victim().
            return tag.last_access;
    }
    return tag.last_access;
}

size_t DecoupledSTLB::select_sector_victim(size_t set, size_t protected_tag_way) {
    assert(set < cfg_.num_sets);

    // Step 1: Prefer an invalid (free) tag slot.
    auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid && t != protected_tag_way) {
            return t;
        }
    }

    // Step 2A: Independent Sector-level SRRIP (with in-place aging).
    if (cfg_.sector_replacement == SectorReplacementPolicy::SECTOR_RRIP) {
        bool any_eligible = false;
        uint8_t max_rrpv = 0;
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (!tags[t].valid || t == protected_tag_way) continue;
            if (!any_eligible || tags[t].rrpv > max_rrpv) {
                max_rrpv = tags[t].rrpv;
                any_eligible = true;
            }
        }
        if (!any_eligible) {
            return INVALID_WAY;
        }
        if (max_rrpv < rrpv_max_) {
            const uint8_t delta = static_cast<uint8_t>(rrpv_max_ - max_rrpv);
            for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
                if (!tags[t].valid) continue;
                const uint32_t aged = static_cast<uint32_t>(tags[t].rrpv) + delta;
                tags[t].rrpv = (aged > rrpv_max_) ? rrpv_max_ : static_cast<uint8_t>(aged);
            }
        }
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (!tags[t].valid || t == protected_tag_way) continue;
            if (tags[t].rrpv == rrpv_max_) {
                return t;
            }
        }
        return INVALID_WAY;
    }

    // Step 2B: Select a valid victim tag according to LRU / PTE-derived SectorReplacementPolicy.
    size_t victim = INVALID_WAY;
    uint64_t best_key = std::numeric_limits<uint64_t>::max();
    uint64_t best_lru_tie = std::numeric_limits<uint64_t>::max();

    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid || t == protected_tag_way) continue;
        uint32_t occ = 0;
        const uint64_t key = compute_sector_victim_key(set, t, occ);
        const uint64_t lru_tie = tags[t].last_access;
        if (key < best_key || (key == best_key && lru_tie < best_lru_tie)) {
            best_key = key;
            best_lru_tie = lru_tie;
            victim = t;
        }
    }

    return victim;
}

void DecoupledSTLB::record_sector_completion(const SectorTagEntry &tag_entry, uint64_t current_cycle) {
    // Capture final sector occupancy (for last-PTE contraction, occupancy just
    // before final contraction is 1, clamped to [1, sector_width]).
    uint32_t occ = static_cast<uint32_t>(tag_entry.ownership_bitmap.count());
    if (occ == 0u) occ = 1u;
    if (occ > cfg_.sector_width) occ = cfg_.sector_width;

    const auto &meta = tag_entry.stats_meta;
    const uint32_t distinct_accessed = static_cast<uint32_t>(__builtin_popcountll(meta.accessed_offset_bitmap));
    const uint32_t max_w = std::min(meta.max_resident_width, cfg_.sector_width);
    const uint64_t lifetime = (current_cycle >= meta.install_cycle)
                                  ? (current_cycle - meta.install_cycle)
                                  : 0ULL;

    stats_.completed_sectors++;
    stats_.sector_initial_width_sum += meta.initial_width;
    stats_.sector_max_resident_width_sum += max_w;
    stats_.sector_distinct_offsets_accessed_sum += distinct_accessed;
    stats_.sector_expansion_count_sum += meta.expansion_count;
    stats_.sector_contraction_count_sum += meta.contraction_count;
    stats_.sector_lifetime_cycles_sum += lifetime;

    if (distinct_accessed <= cfg_.sector_width) {
        stats_.sector_distinct_offsets_accessed_hist[distinct_accessed]++;
    }
    if (max_w <= cfg_.sector_width) {
        stats_.sector_max_resident_width_hist[max_w]++;
    }

    // Categorize eviction & re-reference metrics by initial PTW refill source.
    const size_t src_idx = static_cast<size_t>(meta.refill_source);
    if (src_idx < static_cast<size_t>(RefillSource::COUNT)) {
        auto &rs = stats_.refill_source_stats[src_idx];
        rs.sector_evictions++;
        rs.evicted_sector_rereference_sum += meta.rereference_count;
        rs.evicted_sector_occupancy_sum += occ;
        rs.evicted_sector_accessed_offsets_sum += distinct_accessed;
    }
}

uint64_t DecoupledSTLB::victim_key_for_aux(size_t set, size_t aux_way) const {
    assert(set < cfg_.num_sets);
    assert(aux_way < cfg_.num_data_ways);
    assert(sets_[set].aux[aux_way].valid);

    // Const reverse lookup avoids inflating reverse_owner_lookups.
    const size_t owner = find_owner_const(set, aux_way);
    const SectorTagEntry &owner_tag = sets_[set].tags[owner];
    const uint64_t victim_vpn = compose_vpn(owner_tag.sector_tag, set, sets_[set].aux[aux_way].sector_offset);
    return make_pollution_key(victim_vpn, owner_tag.asid);
}

uint64_t DecoupledSTLB::register_demand_install(const std::vector<uint64_t> &evicted_victim_keys) {
    const uint64_t id = next_demand_id_++;
    if (!evicted_victim_keys.empty()) {
        std::vector<uint64_t> &vlist = live_victims_by_demand_id_[id];
        vlist.reserve(evicted_victim_keys.size());
        for (uint64_t vk : evicted_victim_keys) {
            displaced_by_dead_.erase(vk);
            live_evictor_by_victim_[vk] = id;
            vlist.push_back(vk);
        }
    }
    return id;
}

void DecoupledSTLB::mark_demand_reused(uint64_t demand_id) {
    if (demand_id == 0) return;
    auto vit = live_victims_by_demand_id_.find(demand_id);
    if (vit != live_victims_by_demand_id_.end()) {
        for (uint64_t vk : vit->second) {
            auto eit = live_evictor_by_victim_.find(vk);
            if (eit != live_evictor_by_victim_.end() && eit->second == demand_id) {
                live_evictor_by_victim_.erase(eit);
            }
        }
        live_victims_by_demand_id_.erase(vit);
    }
    live_victim_misses_by_id_.erase(demand_id);
}

void DecoupledSTLB::finalize_demand_eviction(uint64_t demand_id, bool was_reused) {
    if (demand_id == 0) return;
    stats_.demand_ptes_evicted++;
    if (was_reused) {
        mark_demand_reused(demand_id);
        return;
    }

    // Confirmed dead-on-arrival (0-reuse) demand PTE eviction.
    stats_.dead_demand_evictions++;

    // Case 2A: victims that already suffered a demand miss while this entry sat untouched.
    auto mit = live_victim_misses_by_id_.find(demand_id);
    if (mit != live_victim_misses_by_id_.end()) {
        stats_.dead_entry_displacements    += mit->second;
        stats_.dead_entry_pollution_misses += mit->second;
        live_victim_misses_by_id_.erase(mit);
    }

    // Case 2B: victims that haven't missed yet -> promote to displaced_by_dead_.
    auto vit = live_victims_by_demand_id_.find(demand_id);
    if (vit != live_victims_by_demand_id_.end()) {
        for (uint64_t vk : vit->second) {
            auto eit = live_evictor_by_victim_.find(vk);
            if (eit != live_evictor_by_victim_.end() && eit->second == demand_id) {
                live_evictor_by_victim_.erase(eit);
                displaced_by_dead_.insert(vk);
                stats_.dead_entry_displacements++;
            }
        }
        live_victims_by_demand_id_.erase(vit);
    }
}

void DecoupledSTLB::clear_dead_tracking_for_key(uint64_t key) {
    displaced_by_dead_.erase(key);
    live_evictor_by_victim_.erase(key);
}

void DecoupledSTLB::record_miss_for_dead_tracking(uint64_t key) {
    if (displaced_by_dead_.erase(key) > 0u) {
        stats_.dead_entry_pollution_misses++;
        return;
    }
    auto it = live_evictor_by_victim_.find(key);
    if (it != live_evictor_by_victim_.end()) {
        live_victim_misses_by_id_[it->second]++;
        live_evictor_by_victim_.erase(it);
    }
}

void DecoupledSTLB::record_spec_displacement_before_evict(size_t set, size_t aux_way) {
    const uint64_t key = victim_key_for_aux(set, aux_way);
    stats_.spec_displaced_ptes++;
    if (sets_[set].data[aux_way].was_demanded) {
        stats_.spec_displaced_demanded_ptes++;
    }
    displaced_by_spec_.insert(key);
}

void DecoupledSTLB::evict_pte(size_t set, size_t aux_way, uint64_t current_cycle) {
    assert(set < cfg_.num_sets);
    assert(aux_way < cfg_.num_data_ways);
    assert(sets_[set].aux[aux_way].valid && "Cannot evict an already-invalid auxiliary entry");

    // Step 1: Reverse ownership lookup to locate the owning Tag Directory entry.
    const size_t owner = find_owner(set, aux_way, /*record_stat=*/true);
    SectorTagEntry &owner_tag = sets_[set].tags[owner];

    // Record per-refill-source PTE-level eviction & speculative/normal pollution stats.
    const size_t pte_src = static_cast<size_t>(sets_[set].data[aux_way].refill_source);
    if (pte_src < static_cast<size_t>(RefillSource::COUNT)) {
        stats_.refill_source_stats[pte_src].pte_evictions++;
    }
    if (sets_[set].data[aux_way].spec_inserted && !sets_[set].data[aux_way].was_demanded) {
        stats_.spec_ptes_evicted_unused++;
    }
    finalize_demand_eviction(sets_[set].data[aux_way].demand_id, sets_[set].data[aux_way].demand_reused);

    // Step 2: Clear ownership bit and invalidate Auxiliary + Data slot.
    owner_tag.ownership_bitmap.clear(aux_way);
    sets_[set].aux[aux_way].clear();
    sets_[set].data[aux_way].clear();

    owner_tag.stats_meta.contraction_count++;
    stats_.pte_level_evictions++;

    // Step 3: If this was the sector's last remaining PTE (below min occupancy),
    // invalidate the parent sector tag and release it back to the Tag Directory.
    if (owner_tag.ownership_bitmap.count() < cfg_.min_resident_occupancy) {
        // Evict any residual slots if min_resident_occupancy > 1 (always 0 for default = 1).
        if (owner_tag.ownership_bitmap.any()) {
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (owner_tag.ownership_bitmap.test(d)) {
                    if (sets_[set].data[d].spec_inserted && !sets_[set].data[d].was_demanded) {
                        stats_.spec_ptes_evicted_unused++;
                    }
                    finalize_demand_eviction(sets_[set].data[d].demand_id, sets_[set].data[d].demand_reused);
                    sets_[set].aux[d].clear();
                    sets_[set].data[d].clear();
                }
            }
            owner_tag.ownership_bitmap.clear_all();
        }
        record_sector_completion(owner_tag, current_cycle);
        owner_tag.clear();
        stats_.sector_invalidations_due_to_last_pte_eviction++;
    }
}

size_t DecoupledSTLB::evict_sector(size_t set, size_t tag_way, uint64_t current_cycle) {
    assert(set < cfg_.num_sets);
    assert(tag_way < cfg_.num_tag_ways);
    assert(sets_[set].tags[tag_way].valid && "Cannot evict an already-invalid sector tag");

    SectorTagEntry &tag = sets_[set].tags[tag_way];
    const OwnershipBitmap bitmap = tag.ownership_bitmap;

    // Record sector lifetime, occupancy, and refill-source metrics before clearing.
    record_sector_completion(tag, current_cycle);

    // Release all auxiliary/data slots owned by this sector.
    // Counted separately from PTE-level evictions per Section 14.
    size_t freed_slots = 0;
    for (size_t i = 0; i < cfg_.num_data_ways; ++i) {
        if (bitmap.test(i)) {
            assert(sets_[set].aux[i].valid && "Owned auxiliary slot must be valid");
            if (sets_[set].data[i].spec_inserted && !sets_[set].data[i].was_demanded) {
                stats_.spec_ptes_evicted_unused++;
            }
            finalize_demand_eviction(sets_[set].data[i].demand_id, sets_[set].data[i].demand_reused);
            sets_[set].aux[i].clear();
            sets_[set].data[i].clear();
            ++freed_slots;
            stats_.pte_evictions_due_to_sector_replacement++;
        }
    }

    tag.clear();
    stats_.sector_level_evictions++;
    if (freed_slots <= cfg_.sector_width) {
        stats_.sector_level_eviction_width_histogram[freed_slots]++;
    }
    return freed_slots;
}

// =============================================================================
// Speculative Neighbor Insertion Recency Policy (Section 11)
// =============================================================================

uint64_t DecoupledSTLB::compute_speculative_timestamp(size_t set, uint64_t demand_seq) const {
    const auto &aux = sets_[set].aux;

    switch (cfg_.spec_insert_policy) {
        case SpeculativeInsertPolicy::DEMAND_MRU:
            // Placed just behind the demanded PTE near MRU.
            return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;

        case SpeculativeInsertPolicy::BELOW_DEMAND: {
            // Default baseline: placed at the midpoint between the oldest valid
            // PTE in the set and the demanded PTE's sequence number, so unused
            // speculative neighbors age out faster than demanded entries without
            // being immediately discarded ahead of ancient cold entries.
            uint64_t oldest = demand_seq;
            bool any_valid = false;
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (aux[d].valid) {
                    if (!any_valid || aux[d].last_access < oldest) {
                        oldest = aux[d].last_access;
                        any_valid = true;
                    }
                }
            }
            if (!any_valid) {
                return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
            }
            uint64_t mid = oldest + (demand_seq - oldest) / 2ULL;
            if (mid >= demand_seq && demand_seq > 1ULL) mid = demand_seq - 1ULL;
            return mid;
        }

        case SpeculativeInsertPolicy::LRU_PRIORITY: {
            // Placed strictly at the LRU tail so unaccessed speculative neighbors
            // are selected first if PTE-level eviction occurs before they are hit.
            uint64_t oldest = demand_seq;
            bool any_valid = false;
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (aux[d].valid) {
                    if (!any_valid || aux[d].last_access < oldest) {
                        oldest = aux[d].last_access;
                        any_valid = true;
                    }
                }
            }
            if (!any_valid) {
                return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
            }
            return (oldest > 1ULL) ? (oldest - 1ULL) : 0ULL;
        }
    }
    return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
}

uint8_t DecoupledSTLB::compute_speculative_rrpv() const {
    // Under SRRIP, demanded PTEs install at long re-reference (rrpv_max_ - 1).
    // Speculative neighbors install at:
    //   - DEMAND_MRU: same long re-reference tier (rrpv_max_ - 1).
    //   - BELOW_DEMAND / LRU_PRIORITY: distant re-reference (rrpv_max_) so
    //     unused prefetched neighbors are evicted first unless promoted by a hit.
    if (cfg_.spec_insert_policy == SpeculativeInsertPolicy::DEMAND_MRU) {
        return rrpv_insert_long_;
    }
    return rrpv_max_;
}

// =============================================================================
// Fill Engine: Sector Insertion & Post-Insertion Expansion (Sections 9, 10, 12)
// =============================================================================

FillResult DecoupledSTLB::fill(uint64_t vpn,
                               uint64_t ppn,
                               uint16_t asid,
                               RefillSource refill_source,
                               uint64_t current_cycle,
                               const NeighborLookupFn &neighbor_lookup,
                               uint64_t stalls) {
    const SectorAddress addr = decompose_address(vpn, asid);
    const size_t set = addr.set_index;

    FillResult result;
    result.set_index = set;

    // -------------------------------------------------------------------------
    // Step 1 (Section 12 - Concurrent Fill Recheck):
    //   Re-probe the set atomically at fill time without affecting demand stats.
    //   Another concurrent PTW targeting the same sector or VPN may have filled
    //   between miss issue and PTW completion.
    // -------------------------------------------------------------------------
    const LookupResponse current = probe_readonly(vpn, asid);

    if (current.result == LookupResult::PTE_HIT) {
        // Requested sector + offset is ALREADY installed -> avoid duplicate entry.
        stats_.duplicate_fill_avoided++;
        result.outcome         = FillOutcome::DUPLICATE_AVOIDED;
        result.tag_way         = current.tag_way;
        result.demand_data_way = current.data_way;
        result.requested_width = 1;
        result.actual_width    = 0;
        if (cfg_.enable_debug_validation) validate_set(set);
        return result;
    }

    // -------------------------------------------------------------------------
    // Path A: Existing Sector Expansion (Section 9, Cases 1 & 2)
    //   The parent sector tag is already resident, but `addr.sector_offset` is
    //   missing. Allocate 1 auxiliary/data slot while protecting the parent sector.
    // -------------------------------------------------------------------------
    if (current.result == LookupResult::SECTOR_HIT_PTE_MISS) {
        const size_t dest_tag = current.tag_way;
        assert(dest_tag != INVALID_WAY && sets_[set].tags[dest_tag].valid);
        assert(sets_[set].tags[dest_tag].ownership_bitmap.count() < cfg_.sector_width &&
               "Full sector cannot miss on a valid offset");

        result.requested_width = 1;
        OwnershipBitmap protected_aux; // No newly allocated slots yet.

        // Check for a free auxiliary slot (Case 1 vs Case 2).
        std::vector<uint64_t> demand_evicted_victims;
        size_t alloc_way = find_free_aux_way(set, protected_aux);
        if (alloc_way == INVALID_WAY) {
            // Case 2: Existing sector expansion, no free PTE slots -> PTE-level replacement.
            const size_t free_tags = count_free_tag_ways(set);
            stats_.data_pressure_events++;
            stats_.free_tag_slots_at_data_pressure_events++;
            stats_.free_tag_slots_at_data_pressure_sum += free_tags;
            if (free_tags < stats_.free_tag_slots_at_data_pressure_hist.size()) {
                stats_.free_tag_slots_at_data_pressure_hist[free_tags]++;
            }

            // Select an LRU PTE victim while protecting `dest_tag` from eviction.
            const size_t victim_aux = select_pte_victim(set, protected_aux, dest_tag);
            if (victim_aux == INVALID_WAY) {
                // Defensive handling: cannot evict without harming protected destination.
                stats_.allocation_failures++;
                result.outcome = FillOutcome::ALLOCATION_FAILED;
                if (cfg_.enable_debug_validation) validate_set(set);
                return result;
            }
            demand_evicted_victims.push_back(victim_key_for_aux(set, victim_aux));
            evict_pte(set, victim_aux, current_cycle);
            result.pte_evictions++;
            alloc_way = victim_aux;
        }

        // Install the demanded PTE into `alloc_way` and attach it to `dest_tag`.
        const uint64_t seq = ++access_seq_;
        sets_[set].aux[alloc_way].valid         = true;
        sets_[set].aux[alloc_way].sector_offset = addr.sector_offset;
        sets_[set].aux[alloc_way].last_access   = seq;
        sets_[set].aux[alloc_way].rrpv          = rrpv_insert_long_;

        sets_[set].data[alloc_way].ppn           = ppn;
        sets_[set].data[alloc_way].stalls        = stalls;
        sets_[set].data[alloc_way].refill_source = refill_source;
        sets_[set].data[alloc_way].was_demanded  = true;
        sets_[set].data[alloc_way].spec_inserted = false;
        sets_[set].data[alloc_way].demand_reused = false;
        const uint64_t exp_key = make_pollution_key(vpn, asid);
        displaced_by_spec_.erase(exp_key);
        clear_dead_tracking_for_key(exp_key);
        sets_[set].data[alloc_way].demand_id     = register_demand_install(demand_evicted_victims);

        SectorTagEntry &tag = sets_[set].tags[dest_tag];
        tag.ownership_bitmap.set(alloc_way);
        tag.last_access = seq;
        tag.rrpv        = 0u; // Expanding an existing sector is a sector-level hit -> promote RRPV to 0.

        // Update sector instrumentation metadata.
        const uint32_t new_occ = static_cast<uint32_t>(tag.ownership_bitmap.count());
        tag.stats_meta.accessed_offset_bitmap |= (1ULL << addr.sector_offset);
        tag.stats_meta.expansion_count++;
        if (new_occ > tag.stats_meta.max_resident_width) {
            tag.stats_meta.max_resident_width = new_occ;
        }

        stats_.sector_expansions++;
        result.outcome         = FillOutcome::EXPANDED_SECTOR;
        result.tag_way         = dest_tag;
        result.demand_data_way = alloc_way;
        result.actual_width    = 1;

        if (cfg_.enable_debug_validation) validate_set(set);
        return result;
    }

    // -------------------------------------------------------------------------
    // Path B: New Sector Insertion (Section 9, Cases 3, 4, 5, 6)
    //   Assemble demanded PTE + available valid neighbors up to requested width.
    //   NEVER fabricate neighboring PPNs; only install neighbors confirmed valid
    //   by `neighbor_lookup`.
    // -------------------------------------------------------------------------
    struct CandidatePTE {
        uint8_t  offset;
        uint64_t ppn;
        bool     is_demand;
    };

    const uint32_t requested_width = std::min(cfg_.initial_insertion_width, cfg_.sector_width);
    std::vector<CandidatePTE> candidates;
    candidates.reserve(requested_width);

    // Candidate 0 is ALWAYS the demanded translation.
    candidates.push_back(CandidatePTE{addr.sector_offset, ppn, true});

    if (requested_width > 1u && neighbor_lookup) {
        // Deterministic spatial neighbor ordering within the sector [0..W-1]:
        //   1. Aligned 2-PTE buddy (req_offset ^ 1) first (natural sub-block pair).
        //   2. Remaining offsets ordered by distance |off - req_offset|, tie-broken
        //      by ascending offset.
        std::vector<uint8_t> neighbor_order;
        neighbor_order.reserve(cfg_.sector_width);
        const uint8_t buddy = static_cast<uint8_t>(addr.sector_offset ^ 1u);
        if (buddy < cfg_.sector_width && buddy != addr.sector_offset) {
            neighbor_order.push_back(buddy);
        }
        for (uint32_t dist = 1; dist < cfg_.sector_width; ++dist) {
            if (addr.sector_offset >= dist) {
                const uint8_t lo = static_cast<uint8_t>(addr.sector_offset - dist);
                if (lo != buddy) neighbor_order.push_back(lo);
            }
            if (addr.sector_offset + dist < cfg_.sector_width) {
                const uint8_t hi = static_cast<uint8_t>(addr.sector_offset + dist);
                if (hi != buddy) neighbor_order.push_back(hi);
            }
        }

        for (uint8_t off : neighbor_order) {
            if (candidates.size() >= requested_width) break;
            const uint64_t neighbor_vpn = compose_vpn(addr.sector_tag, addr.set_index, off);
            uint64_t neighbor_ppn = 0;
            if (neighbor_lookup(neighbor_vpn, &neighbor_ppn)) {
                candidates.push_back(CandidatePTE{off, neighbor_ppn, false});
            }
        }
    }

    const size_t needed = candidates.size();
    const bool is_partial = (needed < requested_width);

    result.requested_width = requested_width;
    result.partial_fill    = is_partial;
    stats_.requested_insertion_width_histogram[requested_width]++;
    if (is_partial) {
        stats_.partial_initial_fills++;
    }

    // -------------------------------------------------------------------------
    // Explicit 4-case resource check for new sector allocation (Section 9):
    //   Case 3: Free tag == YES, Free PTEs >= needed -> allocate directly.
    //   Case 4: Free tag == YES, Free PTEs <  needed -> PTE-level replacement.
    //   Case 5: Free tag == NO,  Free PTEs >= needed -> Sector-level replacement.
    //   Case 6: Free tag == NO,  Free PTEs <  needed -> Sector-level replacement
    //           FIRST, recalculate free PTEs, then PTE-level replacement only if
    //           still insufficient.
    // -------------------------------------------------------------------------
    size_t tag_way = find_free_tag_way(set);
    const bool has_free_tag = (tag_way != INVALID_WAY);
    size_t free_aux = count_free_aux_ways(set);
    const bool enough_free_ptes = (free_aux >= needed);

    OwnershipBitmap protected_aux; // No slots allocated for this sector yet.
    std::vector<uint64_t> demand_evicted_victims;

    if (has_free_tag && enough_free_ptes) {
        // Case 3: Both a tag slot and sufficient PTE slots are already free.
    } else if (has_free_tag && !enough_free_ptes) {
        // Case 4: Free tag exists, but data/aux pool needs additional free slots.
        const size_t free_tags = count_free_tag_ways(set);
        stats_.data_pressure_events++;
        stats_.free_tag_slots_at_data_pressure_events++;
        stats_.free_tag_slots_at_data_pressure_sum += free_tags;
        if (free_tags < stats_.free_tag_slots_at_data_pressure_hist.size()) {
            stats_.free_tag_slots_at_data_pressure_hist[free_tags]++;
        }

        const size_t deficit = needed - free_aux;
        // Only 1 slot is strictly required for the demanded PTE; any additional
        // PTE evictions beyond `demand_deficit` are caused purely by speculative
        // neighboring PTE insertions.
        const size_t demand_deficit = (free_aux == 0u) ? 1u : 0u;
        for (size_t k = 0; k < deficit; ++k) {
            const size_t victim_aux = select_pte_victim(set, protected_aux, INVALID_WAY, /*prefer_invalid=*/false);
            if (victim_aux == INVALID_WAY) {
                stats_.allocation_failures++;
                result.outcome = FillOutcome::ALLOCATION_FAILED;
                if (cfg_.enable_debug_validation) validate_set(set);
                return result;
            }
            if (k >= demand_deficit) {
                record_spec_displacement_before_evict(set, victim_aux);
            } else {
                demand_evicted_victims.push_back(victim_key_for_aux(set, victim_aux));
            }
            evict_pte(set, victim_aux, current_cycle);
            result.pte_evictions++;
        }
        // Re-fetch a free tag (guaranteed present since has_free_tag was true).
        tag_way = find_free_tag_way(set);
    } else if (!has_free_tag && enough_free_ptes) {
        // Case 5: Tag Directory full while sufficient PTE slots remain free.
        // Record free PTE slack at tag-pressure event (key metric for 6-tag study).
        stats_.tag_pressure_events++;
        stats_.free_pte_slots_at_tag_pressure_events++;
        stats_.free_pte_slots_at_tag_pressure_sum += free_aux;
        if (free_aux < stats_.free_pte_slots_at_tag_pressure_hist.size()) {
            stats_.free_pte_slots_at_tag_pressure_hist[free_aux]++;
        }

        const size_t victim_tag = select_sector_victim(set, INVALID_WAY);
        if (victim_tag == INVALID_WAY) {
            stats_.allocation_failures++;
            result.outcome = FillOutcome::ALLOCATION_FAILED;
            if (cfg_.enable_debug_validation) validate_set(set);
            return result;
        }
        {
            const SectorTagEntry &vtag = sets_[set].tags[victim_tag];
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (vtag.ownership_bitmap.test(d)) {
                    const uint64_t vvpn = compose_vpn(vtag.sector_tag, set, sets_[set].aux[d].sector_offset);
                    demand_evicted_victims.push_back(make_pollution_key(vvpn, vtag.asid));
                }
            }
        }
        evict_sector(set, victim_tag, current_cycle);
        result.sector_evictions++;
        tag_way = victim_tag;
    } else {
        // Case 6: Both Tag Directory and Data Array are exhausted.
        // Perform sector-level replacement FIRST, then recalculate available
        // PTE slots before deciding whether any additional PTE evictions are needed.
        stats_.combined_pressure_events++;
        stats_.free_pte_slots_at_tag_pressure_events++;
        stats_.free_pte_slots_at_tag_pressure_sum += free_aux;
        if (free_aux < stats_.free_pte_slots_at_tag_pressure_hist.size()) {
            stats_.free_pte_slots_at_tag_pressure_hist[free_aux]++;
        }

        const size_t victim_tag = select_sector_victim(set, INVALID_WAY);
        if (victim_tag == INVALID_WAY) {
            stats_.allocation_failures++;
            result.outcome = FillOutcome::ALLOCATION_FAILED;
            if (cfg_.enable_debug_validation) validate_set(set);
            return result;
        }
        {
            const SectorTagEntry &vtag = sets_[set].tags[victim_tag];
            for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                if (vtag.ownership_bitmap.test(d)) {
                    const uint64_t vvpn = compose_vpn(vtag.sector_tag, set, sets_[set].aux[d].sector_offset);
                    demand_evicted_victims.push_back(make_pollution_key(vvpn, vtag.asid));
                }
            }
        }
        evict_sector(set, victim_tag, current_cycle);
        result.sector_evictions++;
        tag_way = victim_tag;

        // Recalculate free PTE slots after sector eviction; evict only the
        // exact remaining deficit (never evict more entries than required).
        // Since evict_sector() always frees >= 1 slot for the demanded PTE,
        // every extra PTE eviction here is caused purely by speculative neighbors.
        free_aux = count_free_aux_ways(set);
        if (free_aux < needed) {
            const size_t extra_deficit = needed - free_aux;
            for (size_t k = 0; k < extra_deficit; ++k) {
                const size_t victim_aux = select_pte_victim(set, protected_aux, INVALID_WAY, /*prefer_invalid=*/false);
                if (victim_aux == INVALID_WAY) {
                    stats_.allocation_failures++;
                    result.outcome = FillOutcome::ALLOCATION_FAILED;
                    if (cfg_.enable_debug_validation) validate_set(set);
                    return result;
                }
                record_spec_displacement_before_evict(set, victim_aux);
                evict_pte(set, victim_aux, current_cycle);
                result.pte_evictions++;
                stats_.additional_pte_evictions_after_sector_eviction++;
            }
        }
    }

    assert(tag_way != INVALID_WAY && !sets_[set].tags[tag_way].valid);
    assert(count_free_aux_ways(set) >= needed);

    // -------------------------------------------------------------------------
    // Step 2: Allocate `needed` (possibly noncontiguous) auxiliary/data slots
    //         and populate Tag, Auxiliary, and Data entries atomically.
    // -------------------------------------------------------------------------
    const uint64_t demand_seq = ++access_seq_;
    const uint64_t spec_seq   = compute_speculative_timestamp(set, demand_seq);
    const uint8_t  spec_rrpv  = compute_speculative_rrpv();

    SectorTagEntry &new_tag = sets_[set].tags[tag_way];
    new_tag.clear();
    new_tag.valid       = true;
    new_tag.sector_tag  = addr.sector_tag;
    new_tag.asid        = addr.asid;
    new_tag.last_access = demand_seq;
    new_tag.rrpv        = rrpv_insert_long_; // Standard SRRIP long re-reference insertion.

    size_t demand_way = INVALID_WAY;
    for (size_t idx = 0; idx < candidates.size(); ++idx) {
        const CandidatePTE &cand = candidates[idx];
        const size_t slot = find_free_aux_way(set, protected_aux);
        assert(slot != INVALID_WAY && "Sufficient free auxiliary slots must exist");

        // Protect newly allocated slot for the remainder of this transaction.
        protected_aux.set(slot);

        sets_[set].aux[slot].valid         = true;
        sets_[set].aux[slot].sector_offset = cand.offset;
        sets_[set].aux[slot].last_access   = cand.is_demand ? demand_seq : spec_seq;
        sets_[set].aux[slot].rrpv          = cand.is_demand ? rrpv_insert_long_ : spec_rrpv;

        sets_[set].data[slot].ppn           = cand.ppn;
        sets_[set].data[slot].stalls        = stalls;
        sets_[set].data[slot].refill_source = refill_source;
        sets_[set].data[slot].was_demanded  = cand.is_demand;
        sets_[set].data[slot].spec_inserted = !cand.is_demand;
        sets_[set].data[slot].demand_reused = false;

        const uint64_t installed_vpn = compose_vpn(addr.sector_tag, addr.set_index, cand.offset);
        const uint64_t installed_key = make_pollution_key(installed_vpn, addr.asid);
        displaced_by_spec_.erase(installed_key);
        clear_dead_tracking_for_key(installed_key);
        if (cand.is_demand) {
            sets_[set].data[slot].demand_id = register_demand_install(demand_evicted_victims);
        } else {
            sets_[set].data[slot].demand_id = 0;
            stats_.spec_ptes_inserted++;
        }

        new_tag.ownership_bitmap.set(slot);
        if (cand.is_demand) {
            demand_way = slot;
        }
    }

    // Initialize sector instrumentation metadata:
    //   Only the demanded offset is marked in `accessed_offset_bitmap`.
    //   Speculative neighbors are NOT counted as demand accesses until hit.
    new_tag.stats_meta.install_cycle          = current_cycle;
    new_tag.stats_meta.accessed_offset_bitmap = (1ULL << addr.sector_offset);
    new_tag.stats_meta.initial_width          = static_cast<uint32_t>(needed);
    new_tag.stats_meta.max_resident_width     = static_cast<uint32_t>(needed);
    new_tag.stats_meta.expansion_count        = 0;
    new_tag.stats_meta.contraction_count      = 0;
    new_tag.stats_meta.rereference_count      = 0;
    new_tag.stats_meta.refill_source          = refill_source;

    // Update allocation & refill-source install statistics.
    stats_.sector_insertions++;
    stats_.actual_insertion_width_histogram[needed]++;
    const size_t src_idx = static_cast<size_t>(refill_source);
    if (src_idx < static_cast<size_t>(RefillSource::COUNT)) {
        stats_.refill_source_stats[src_idx].sector_installs++;
    }

    result.outcome         = FillOutcome::INSERTED_NEW_SECTOR;
    result.tag_way         = tag_way;
    result.demand_data_way = demand_way;
    result.actual_width    = static_cast<uint32_t>(needed);

    if (cfg_.enable_debug_validation) validate_set(set);
    return result;
}

// =============================================================================
// Invalidation & Address-Space Isolation (Sections 4 & 12)
// =============================================================================

bool DecoupledSTLB::invalidate_vpn(uint64_t vpn, uint16_t asid, uint64_t current_cycle) {
    const LookupResponse found = probe_readonly(vpn, asid);
    if (found.result != LookupResult::PTE_HIT) {
        return false;
    }

    // Reverse ownership check verifies consistency before removing the PTE.
    const size_t owner = find_owner(found.set_index, found.data_way, /*record_stat=*/true);
    assert(owner == found.tag_way && "Reverse ownership must match forward lookup tag way");

    SectorTagEntry &owner_tag = sets_[found.set_index].tags[owner];
    mark_demand_reused(sets_[found.set_index].data[found.data_way].demand_id);
    owner_tag.ownership_bitmap.clear(found.data_way);
    sets_[found.set_index].aux[found.data_way].clear();
    sets_[found.set_index].data[found.data_way].clear();

    if (owner_tag.ownership_bitmap.none()) {
        record_sector_completion(owner_tag, current_cycle);
        owner_tag.clear();
    }

    if (cfg_.enable_debug_validation) validate_set(found.set_index);
    return true;
}

size_t DecoupledSTLB::invalidate_asid(uint16_t asid, uint64_t current_cycle) {
    size_t invalidated_sectors = 0;
    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        bool mutated = false;
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            SectorTagEntry &tag = sets_[s].tags[t];
            if (tag.valid && (!cfg_.use_asid || tag.asid == asid)) {
                record_sector_completion(tag, current_cycle);
                const OwnershipBitmap bmp = tag.ownership_bitmap;
                for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
                    if (bmp.test(d)) {
                        mark_demand_reused(sets_[s].data[d].demand_id);
                        sets_[s].aux[d].clear();
                        sets_[s].data[d].clear();
                    }
                }
                tag.clear();
                ++invalidated_sectors;
                mutated = true;
            }
        }
        if (mutated && cfg_.enable_debug_validation) {
            validate_set(s);
        }
    }
    return invalidated_sectors;
}

// =============================================================================
// Architectural Invariant Validation (Section 13)
// =============================================================================

void DecoupledSTLB::validate_set(size_t set) const {
    assert(set < cfg_.num_sets);
    const DecoupledSTLBSet &st = sets_[set];
    assert(st.tags.size() == cfg_.num_tag_ways);
    assert(st.aux.size()  == cfg_.num_data_ways);
    assert(st.data.size() == cfg_.num_data_ways);

    std::vector<size_t> aux_owner_counts(cfg_.num_data_ways, 0u);
    size_t valid_tag_count = 0;
    size_t total_bitmap_bits = 0;

    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        const SectorTagEntry &tag = st.tags[t];

        if (!tag.valid) {
            // Invariant 5: Every invalid sector has a zero ownership bitmap.
            assert(tag.ownership_bitmap.none() && "Invariant 5 violated: invalid sector has non-zero bitmap");
            continue;
        }

        ++valid_tag_count;
        assert(tag.rrpv <= rrpv_max_ && "Tag RRPV exceeds rrpv_max_");

        // Invariant 8: No two valid tags represent the same sector identity within a set.
        for (size_t t2 = t + 1; t2 < cfg_.num_tag_ways; ++t2) {
            if (st.tags[t2].valid) {
                const bool same_tag  = (st.tags[t2].sector_tag == tag.sector_tag);
                const bool same_asid = (!cfg_.use_asid) || (st.tags[t2].asid == tag.asid);
                assert(!(same_tag && same_asid) && "Invariant 8 violated: duplicate valid sector tag in set");
            }
        }

        // Check no bits set outside [0, num_data_ways).
        size_t owned_in_range = 0;
        uint64_t seen_offsets_mask = 0ULL;

        for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
            if (tag.ownership_bitmap.test(d)) {
                ++owned_in_range;
                ++aux_owner_counts[d];

                // Invariant 3: Every ownership bit references a valid auxiliary entry.
                assert(st.aux[d].valid && "Invariant 3 violated: ownership bit references invalid aux entry");

                // Invariant 9: Every valid auxiliary offset is within configured sector width.
                const uint8_t off = st.aux[d].sector_offset;
                assert(off < cfg_.sector_width && "Invariant 9 violated: auxiliary offset >= sector_width");

                // Invariant 7: No sector contains duplicate PTE offsets.
                const uint64_t off_bit = 1ULL << off;
                assert((seen_offsets_mask & off_bit) == 0ULL && "Invariant 7 violated: duplicate offset in sector");
                seen_offsets_mask |= off_bit;
            }
        }

        // Ensure no stray bits beyond num_data_ways are set.
        assert(tag.ownership_bitmap.count() == owned_in_range && "Stray ownership bit >= num_data_ways");

        // Invariant 4: Every valid sector owns at least one PTE (>= min_resident_occupancy).
        assert(owned_in_range >= cfg_.min_resident_occupancy &&
               "Invariant 4 violated: valid sector owns fewer than min_resident_occupancy PTEs");

        // Invariant 6: No sector owns more PTEs than the maximum sector width.
        assert(owned_in_range <= cfg_.sector_width &&
               "Invariant 6 violated: sector owns more PTEs than sector_width");

        total_bitmap_bits += owned_in_range;
    }

    size_t valid_aux_count = 0;
    for (size_t d = 0; d < cfg_.num_data_ways; ++d) {
        if (st.aux[d].valid) {
            ++valid_aux_count;
            assert(st.aux[d].rrpv <= rrpv_max_ && "Aux RRPV exceeds rrpv_max_");
            // Invariant 1: Every valid auxiliary entry has exactly one owning sector.
            assert(aux_owner_counts[d] == 1u && "Invariant 1 violated: valid aux entry owner_count != 1");
            // Invariant 9 (double-check): offset within configured sector width.
            assert(st.aux[d].sector_offset < cfg_.sector_width && "Invariant 9 violated: aux offset out of bounds");
        } else {
            // Invariant 2: Every invalid auxiliary entry has zero owners.
            assert(aux_owner_counts[d] == 0u && "Invariant 2 violated: invalid aux entry has owner");
        }
    }

    // Invariant 10: Total occupied PTE slots do not exceed data associativity.
    assert(valid_aux_count <= cfg_.num_data_ways && "Invariant 10 violated: valid aux > num_data_ways");

    // Invariant 11: Total occupied tags do not exceed tag associativity.
    assert(valid_tag_count <= cfg_.num_tag_ways && "Invariant 11 violated: valid tags > num_tag_ways");

    // Invariant 12: Sum of sector bitmap popcounts equals number of valid aux entries.
    assert(total_bitmap_bits == valid_aux_count &&
           "Invariant 12 violated: sum(popcount(bitmaps)) != valid aux count");
}

void DecoupledSTLB::validate_all() const {
    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        validate_set(s);
    }
}

// =============================================================================
// Periodic Resident Occupancy Sampling (Section 14)
// =============================================================================

void DecoupledSTLB::sample_resident_occupancy() {
    stats_.occupancy_samples++;
    stats_.sampled_total_tag_slots_sum  += static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways;
    stats_.sampled_total_data_slots_sum += static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_data_ways;

    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (sets_[s].tags[t].valid) {
                const size_t occ = sets_[s].tags[t].ownership_bitmap.count();
                stats_.sampled_valid_tags_sum++;
                stats_.sampled_valid_ptes_sum += occ;
                if (occ <= cfg_.sector_width) {
                    stats_.resident_sector_occupancy_histogram[occ]++;
                }
            }
        }
    }
}

// =============================================================================
// Analytical Hardware Storage Accounting (Section 16 — NO sizeof())
// =============================================================================

HardwareStorageBreakdown DecoupledSTLB::compute_hardware_storage() const {
    HardwareStorageBreakdown hw;
    hw.offset_bits     = offset_bits_;
    hw.set_index_bits  = set_bits_;
    hw.sector_tag_bits = cfg_.vpn_bits - hw.set_index_bits - hw.offset_bits;

    // Tag Directory: num_sets x num_tag_ways x (sector_tag_bits + ownership_bitmap_bits + valid_bit)
    hw.tag_entry_bits     = static_cast<uint64_t>(hw.sector_tag_bits) + cfg_.num_data_ways + 1ULL;
    hw.tag_directory_bits = static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways * hw.tag_entry_bits;

    // Auxiliary Directory: num_sets x num_data_ways x (valid_bit + offset_bits)
    // Logical 3-bit entry for default W=4; no data pointer, no parent-tag pointer.
    hw.aux_entry_bits     = 1ULL + static_cast<uint64_t>(hw.offset_bits);
    hw.aux_directory_bits = static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_data_ways * hw.aux_entry_bits;

    // Data Array: num_sets x num_data_ways x (pte_payload_bytes * 8)
    hw.data_entry_bits = static_cast<uint64_t>(cfg_.pte_payload_bytes) * 8ULL;
    hw.data_array_bits = static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_data_ways * hw.data_entry_bits;

    hw.total_raw_bits = hw.tag_directory_bits + hw.aux_directory_bits + hw.data_array_bits;

    // Replacement metadata reported separately:
    //   - LRU:   ceil(log2(ways)) bits per way
    //   - SRRIP: rrip_bits (M) per way
    hw.tag_lru_bits_per_way = (cfg_.sector_replacement == SectorReplacementPolicy::SECTOR_RRIP)
                                  ? cfg_.rrip_bits
                                  : ceil_log2(cfg_.num_tag_ways);
    hw.pte_lru_bits_per_way = (cfg_.pte_replacement == PTEReplacementPolicy::RRIP)
                                  ? cfg_.rrip_bits
                                  : ceil_log2(cfg_.num_data_ways);
    hw.replacement_meta_bits =
        static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways * hw.tag_lru_bits_per_way +
        static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_data_ways * hw.pte_lru_bits_per_way;

    // ASID/PCID metadata reported separately.
    hw.asid_meta_bits = cfg_.use_asid
                            ? (static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways * cfg_.asid_bits)
                            : 0ULL;

    hw.total_with_meta_bits = hw.total_raw_bits + hw.replacement_meta_bits + hw.asid_meta_bits;
    return hw;
}

// =============================================================================
// Console & CSV Statistics Reporting (Sections 14 & 16)
// =============================================================================

void DecoupledSTLB::print_stats(std::ostream &out, uint32_t cpu) const {
    const HardwareStorageBreakdown hw = compute_hardware_storage();
    const double tag_util_pct = 100.0 * safe_div(static_cast<double>(stats_.sampled_valid_tags_sum),
                                                 static_cast<double>(stats_.sampled_total_tag_slots_sum));
    const double data_util_pct = 100.0 * safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                                                  static_cast<double>(stats_.sampled_total_data_slots_sum));
    const double avg_ptes_per_res_sector = safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                                                    static_cast<double>(stats_.sampled_valid_tags_sum));
    const double avg_free_ptes_at_tag_p = safe_div(static_cast<double>(stats_.free_pte_slots_at_tag_pressure_sum),
                                                   static_cast<double>(stats_.free_pte_slots_at_tag_pressure_events));
    const double avg_free_tags_at_data_p = safe_div(static_cast<double>(stats_.free_tag_slots_at_data_pressure_sum),
                                                    static_cast<double>(stats_.free_tag_slots_at_data_pressure_events));

    out << "\n=== CPU " << cpu << " SAFAR DECOUPLED VARIABLE-WIDTH SECTORED STLB ===" << std::endl;
    out << "CONFIG: sets=" << cfg_.num_sets
        << " tag_ways=" << cfg_.num_tag_ways
        << " data_ways=" << cfg_.num_data_ways
        << " sector_width=" << cfg_.sector_width
        << " init_width=" << cfg_.initial_insertion_width
        << " lookup_latency=" << cfg_.lookup_latency
        << " pte_repl=" << to_string(cfg_.pte_replacement)
        << " sector_repl=" << to_string(cfg_.sector_replacement)
        << " rrip_bits=" << cfg_.rrip_bits
        << " spec_recency=" << to_string(cfg_.spec_insert_policy)
        << " reverse_map=" << to_string(cfg_.reverse_mapping)
        << " use_asid=" << (cfg_.use_asid ? 1 : 0) << std::endl;

    // Verify lookup accounting identities defensively.
    assert(stats_.stlb_accesses == stats_.stlb_pte_hits + stats_.stlb_sector_hit_pte_misses + stats_.stlb_sector_misses);
    assert(stats_.stlb_sector_hits == stats_.stlb_pte_hits + stats_.stlb_sector_hit_pte_misses);
    assert(stats_.stlb_total_misses == stats_.stlb_sector_hit_pte_misses + stats_.stlb_sector_misses);

    out << "LOOKUP:"
        << " accesses=" << stats_.stlb_accesses
        << " pte_hits=" << stats_.stlb_pte_hits
        << " sector_hits=" << stats_.stlb_sector_hits
        << " sector_hit_pte_misses=" << stats_.stlb_sector_hit_pte_misses
        << " sector_misses=" << stats_.stlb_sector_misses
        << " total_misses=" << stats_.stlb_total_misses
        << " pte_hit_rate=" << std::fixed << std::setprecision(4)
        << (100.0 * safe_div(static_cast<double>(stats_.stlb_pte_hits), static_cast<double>(stats_.stlb_accesses)))
        << "%" << std::endl;

    out << "ALLOCATION:"
        << " sector_insertions=" << stats_.sector_insertions
        << " sector_expansions=" << stats_.sector_expansions
        << " partial_initial_fills=" << stats_.partial_initial_fills
        << " duplicate_fill_avoided=" << stats_.duplicate_fill_avoided
        << " allocation_failures=" << stats_.allocation_failures << std::endl;

    out << "  REQUESTED_INSERT_WIDTH_HIST (1.." << cfg_.sector_width << "):";
    for (uint32_t w = 1; w <= cfg_.sector_width; ++w)
        out << ' ' << stats_.requested_insertion_width_histogram[w];
    out << std::endl;

    out << "  ACTUAL_INSERT_WIDTH_HIST (1.." << cfg_.sector_width << "):";
    for (uint32_t w = 1; w <= cfg_.sector_width; ++w)
        out << ' ' << stats_.actual_insertion_width_histogram[w];
    out << std::endl;

    out << "REPLACEMENT:"
        << " pte_level_evictions=" << stats_.pte_level_evictions
        << " sector_level_evictions=" << stats_.sector_level_evictions
        << " pte_evictions_due_to_sector_repl=" << stats_.pte_evictions_due_to_sector_replacement
        << " sector_inval_due_to_last_pte=" << stats_.sector_invalidations_due_to_last_pte_eviction
        << " reverse_owner_lookups=" << stats_.reverse_owner_lookups << std::endl;

    out << "  SECTOR_LEVEL_EVICTION_WIDTH_HIST (1.." << cfg_.sector_width << "):";
    for (uint32_t w = 1; w <= cfg_.sector_width; ++w)
        out << ' ' << stats_.sector_level_eviction_width_histogram[w];
    out << std::endl;

    out << "PRESSURE:"
        << " tag_pressure=" << stats_.tag_pressure_events
        << " data_pressure=" << stats_.data_pressure_events
        << " combined_pressure=" << stats_.combined_pressure_events
        << " addl_pte_evict_after_sector_evict=" << stats_.additional_pte_evictions_after_sector_eviction << std::endl;

    out << "POLLUTION & SPECULATIVE WASTE:"
        << " spec_ptes_inserted=" << stats_.spec_ptes_inserted
        << " spec_ptes_hit=" << stats_.spec_ptes_hit
        << " spec_ptes_evicted_unused=" << stats_.spec_ptes_evicted_unused
        << " spec_acc=" << (100.0 * safe_div(static_cast<double>(stats_.spec_ptes_hit),
                                             static_cast<double>(stats_.spec_ptes_inserted))) << "%"
        << " spec_waste=" << (100.0 * safe_div(static_cast<double>(stats_.spec_ptes_evicted_unused),
                                               static_cast<double>(stats_.spec_ptes_inserted))) << "%"
        << " spec_displaced_ptes=" << stats_.spec_displaced_ptes
        << " spec_displaced_demanded=" << stats_.spec_displaced_demanded_ptes
        << " direct_pollution_misses=" << stats_.direct_pollution_misses
        << " direct_pollution_pct=" << (100.0 * safe_div(static_cast<double>(stats_.direct_pollution_misses),
                                                         static_cast<double>(stats_.stlb_total_misses))) << "%"
        << std::endl;
    out << "  NORMAL (DEAD-DEMAND) POLLUTION:"
        << " demand_ptes_evicted=" << stats_.demand_ptes_evicted
        << " dead_demand_evictions=" << stats_.dead_demand_evictions
        << " dead_demand_pct=" << (100.0 * safe_div(static_cast<double>(stats_.dead_demand_evictions),
                                                    static_cast<double>(stats_.demand_ptes_evicted))) << "%"
        << " dead_entry_displacements=" << stats_.dead_entry_displacements
        << " dead_entry_pollution_misses=" << stats_.dead_entry_pollution_misses
        << " dead_entry_pollution_pct=" << (100.0 * safe_div(static_cast<double>(stats_.dead_entry_pollution_misses),
                                                             static_cast<double>(stats_.stlb_total_misses))) << "%"
        << std::endl;

    out << "OCCUPANCY (sampled every " << cfg_.occupancy_sample_interval << " accesses + end, samples="
        << stats_.occupancy_samples << "):"
        << " tag_util=" << tag_util_pct << "%"
        << " data_util=" << data_util_pct << "%"
        << " avg_ptes_per_resident_sector=" << avg_ptes_per_res_sector
        << " avg_free_ptes_at_tag_pressure=" << avg_free_ptes_at_tag_p
        << " avg_free_tags_at_data_pressure=" << avg_free_tags_at_data_p << std::endl;

    out << "  RESIDENT_SECTOR_OCCUPANCY_HIST (1.." << cfg_.sector_width << "):";
    for (uint32_t w = 1; w <= cfg_.sector_width; ++w)
        out << ' ' << stats_.resident_sector_occupancy_histogram[w];
    out << std::endl;

    const double comp = static_cast<double>(stats_.completed_sectors);
    out << "SECTOR_LIFETIME (completed=" << stats_.completed_sectors << "):"
        << " avg_init_width=" << safe_div(static_cast<double>(stats_.sector_initial_width_sum), comp)
        << " avg_max_resident_width=" << safe_div(static_cast<double>(stats_.sector_max_resident_width_sum), comp)
        << " avg_distinct_offsets_accessed=" << safe_div(static_cast<double>(stats_.sector_distinct_offsets_accessed_sum), comp)
        << " avg_expansions=" << safe_div(static_cast<double>(stats_.sector_expansion_count_sum), comp)
        << " avg_contractions=" << safe_div(static_cast<double>(stats_.sector_contraction_count_sum), comp)
        << " avg_lifetime_cycles=" << safe_div(static_cast<double>(stats_.sector_lifetime_cycles_sum), comp)
        << std::endl;

    out << "REFILL_SOURCE_BREAKDOWN (installs / sector_evict / pte_evict / avg_rrc / avg_occ / avg_accessed):" << std::endl;
    for (size_t i = 0; i < static_cast<size_t>(RefillSource::COUNT); ++i) {
        const auto &rs = stats_.refill_source_stats[i];
        out << "  " << std::setw(5) << to_string(static_cast<RefillSource>(i)) << ": "
            << rs.sector_installs << " / " << rs.sector_evictions << " / " << rs.pte_evictions
            << " / " << safe_div(static_cast<double>(rs.evicted_sector_rereference_sum), static_cast<double>(rs.sector_evictions))
            << " / " << safe_div(static_cast<double>(rs.evicted_sector_occupancy_sum), static_cast<double>(rs.sector_evictions))
            << " / " << safe_div(static_cast<double>(rs.evicted_sector_accessed_offsets_sum), static_cast<double>(rs.sector_evictions))
            << std::endl;
    }

    out << "HARDWARE_STORAGE (analytical, excludes simulator metadata):" << std::endl;
    out << "  Tag Directory:  " << cfg_.num_sets << " x " << cfg_.num_tag_ways << " x ("
        << hw.sector_tag_bits << " tag + " << cfg_.num_data_ways << " bitmap + 1 valid) = "
        << hw.tag_directory_bits << " bits (" << hw.tag_directory_bytes() << " bytes)" << std::endl;
    out << "  Aux Directory:  " << cfg_.num_sets << " x " << cfg_.num_data_ways << " x (1 valid + "
        << hw.offset_bits << " offset) = "
        << hw.aux_directory_bits << " bits (" << hw.aux_directory_bytes() << " bytes)" << std::endl;
    out << "  Data Array:     " << cfg_.num_sets << " x " << cfg_.num_data_ways << " x "
        << hw.data_entry_bits << " = "
        << hw.data_array_bits << " bits (" << hw.data_array_bytes() << " bytes)" << std::endl;
    out << "  Total Raw:      " << hw.total_raw_bits << " bits (" << hw.total_raw_bytes()
        << " bytes = " << hw.total_raw_kib() << " KiB)" << std::endl;
    out << "  Repl Metadata:  " << hw.replacement_meta_bits << " bits (" << hw.replacement_meta_bytes()
        << " bytes; " << hw.tag_lru_bits_per_way << "b/tag_way, " << hw.pte_lru_bits_per_way << "b/data_way)" << std::endl;
    out << "  ASID Metadata:  " << hw.asid_meta_bits << " bits (" << hw.asid_meta_bytes() << " bytes)" << std::endl;
    out << "  Total w/ Meta:  " << hw.total_with_meta_bits << " bits (" << hw.total_with_meta_bytes()
        << " bytes = " << hw.total_with_meta_kib() << " KiB)" << std::endl;
}

void DecoupledSTLB::print_csv_stats(std::ostream &csv, uint32_t cpu) const {
    const std::string p = "Core_" + std::to_string(cpu) + "_DECOUPLED_STLB_";
    const HardwareStorageBreakdown hw = compute_hardware_storage();

    auto emit = [&](const std::string &k, uint64_t v) { csv << p << k << ',' << v << '\n'; };
    auto emit_d = [&](const std::string &k, double v) { csv << p << k << ',' << v << '\n'; };
    auto emit_hist = [&](const std::string &k, const std::vector<uint64_t> &h, size_t start) {
        csv << p << k;
        for (size_t i = start; i < h.size(); ++i) csv << ',' << i;
        csv << '\n' << p << k;
        for (size_t i = start; i < h.size(); ++i) csv << ',' << h[i];
        csv << '\n';
    };

    // Config scalars
    emit("num_sets", cfg_.num_sets);
    emit("num_tag_ways", cfg_.num_tag_ways);
    emit("num_data_ways", cfg_.num_data_ways);
    emit("sector_width", cfg_.sector_width);
    emit("initial_insertion_width", cfg_.initial_insertion_width);
    emit("lookup_latency", cfg_.lookup_latency);
    emit("rrip_bits", cfg_.rrip_bits);

    // Lookup stats
    emit("accesses", stats_.stlb_accesses);
    emit("pte_hits", stats_.stlb_pte_hits);
    emit("sector_hits", stats_.stlb_sector_hits);
    emit("sector_hit_pte_misses", stats_.stlb_sector_hit_pte_misses);
    emit("sector_misses", stats_.stlb_sector_misses);
    emit("total_misses", stats_.stlb_total_misses);

    // Allocation stats
    emit("sector_insertions", stats_.sector_insertions);
    emit("sector_expansions", stats_.sector_expansions);
    emit("partial_initial_fills", stats_.partial_initial_fills);
    emit("duplicate_fill_avoided", stats_.duplicate_fill_avoided);
    emit("allocation_failures", stats_.allocation_failures);
    emit_hist("requested_insertion_width_hist", stats_.requested_insertion_width_histogram, 1);
    emit_hist("actual_insertion_width_hist", stats_.actual_insertion_width_histogram, 1);

    // Replacement & pressure stats
    emit("pte_level_evictions", stats_.pte_level_evictions);
    emit("sector_level_evictions", stats_.sector_level_evictions);
    emit("pte_evictions_due_to_sector_replacement", stats_.pte_evictions_due_to_sector_replacement);
    emit("sector_invalidations_due_to_last_pte_eviction", stats_.sector_invalidations_due_to_last_pte_eviction);
    emit_hist("sector_level_eviction_width_hist", stats_.sector_level_eviction_width_histogram, 1);
    emit("tag_pressure_events", stats_.tag_pressure_events);
    emit("data_pressure_events", stats_.data_pressure_events);
    emit("combined_pressure_events", stats_.combined_pressure_events);
    emit("additional_pte_evictions_after_sector_eviction", stats_.additional_pte_evictions_after_sector_eviction);
    emit("reverse_owner_lookups", stats_.reverse_owner_lookups);

    // Pollution & speculative waste stats
    emit("spec_ptes_inserted", stats_.spec_ptes_inserted);
    emit("spec_ptes_hit", stats_.spec_ptes_hit);
    emit("spec_ptes_evicted_unused", stats_.spec_ptes_evicted_unused);
    emit_d("spec_pte_accuracy_pct",
           100.0 * safe_div(static_cast<double>(stats_.spec_ptes_hit),
                            static_cast<double>(stats_.spec_ptes_inserted)));
    emit_d("spec_pte_waste_pct",
           100.0 * safe_div(static_cast<double>(stats_.spec_ptes_evicted_unused),
                            static_cast<double>(stats_.spec_ptes_inserted)));
    emit("spec_displaced_ptes", stats_.spec_displaced_ptes);
    emit("spec_displaced_demanded_ptes", stats_.spec_displaced_demanded_ptes);
    emit("direct_pollution_misses", stats_.direct_pollution_misses);
    emit_d("direct_pollution_miss_pct",
           100.0 * safe_div(static_cast<double>(stats_.direct_pollution_misses),
                            static_cast<double>(stats_.stlb_total_misses)));
    emit("demand_ptes_evicted", stats_.demand_ptes_evicted);
    emit("dead_demand_evictions", stats_.dead_demand_evictions);
    emit_d("dead_demand_eviction_pct",
           100.0 * safe_div(static_cast<double>(stats_.dead_demand_evictions),
                            static_cast<double>(stats_.demand_ptes_evicted)));
    emit("dead_entry_displacements", stats_.dead_entry_displacements);
    emit("dead_entry_pollution_misses", stats_.dead_entry_pollution_misses);
    emit_d("dead_entry_pollution_miss_pct",
           100.0 * safe_div(static_cast<double>(stats_.dead_entry_pollution_misses),
                            static_cast<double>(stats_.stlb_total_misses)));

    // Occupancy stats
    emit("occupancy_samples", stats_.occupancy_samples);
    emit_d("tag_directory_utilization_pct",
           100.0 * safe_div(static_cast<double>(stats_.sampled_valid_tags_sum),
                            static_cast<double>(stats_.sampled_total_tag_slots_sum)));
    emit_d("data_array_utilization_pct",
           100.0 * safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                            static_cast<double>(stats_.sampled_total_data_slots_sum)));
    emit_d("average_ptes_per_resident_sector",
           safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                    static_cast<double>(stats_.sampled_valid_tags_sum)));
    emit_d("avg_free_pte_slots_at_tag_pressure",
           safe_div(static_cast<double>(stats_.free_pte_slots_at_tag_pressure_sum),
                    static_cast<double>(stats_.free_pte_slots_at_tag_pressure_events)));
    emit_d("avg_free_tag_slots_at_data_pressure",
           safe_div(static_cast<double>(stats_.free_tag_slots_at_data_pressure_sum),
                    static_cast<double>(stats_.free_tag_slots_at_data_pressure_events)));
    emit_hist("resident_sector_occupancy_hist", stats_.resident_sector_occupancy_histogram, 1);
    emit_hist("free_pte_slots_at_tag_pressure_hist", stats_.free_pte_slots_at_tag_pressure_hist, 0);
    emit_hist("free_tag_slots_at_data_pressure_hist", stats_.free_tag_slots_at_data_pressure_hist, 0);

    // Lifetime stats
    const double comp = static_cast<double>(stats_.completed_sectors);
    emit("completed_sectors", stats_.completed_sectors);
    emit_d("avg_sector_initial_width", safe_div(static_cast<double>(stats_.sector_initial_width_sum), comp));
    emit_d("avg_sector_max_resident_width", safe_div(static_cast<double>(stats_.sector_max_resident_width_sum), comp));
    emit_d("avg_sector_distinct_offsets_accessed", safe_div(static_cast<double>(stats_.sector_distinct_offsets_accessed_sum), comp));
    emit_d("avg_sector_expansion_count", safe_div(static_cast<double>(stats_.sector_expansion_count_sum), comp));
    emit_d("avg_sector_contraction_count", safe_div(static_cast<double>(stats_.sector_contraction_count_sum), comp));
    emit_d("avg_sector_lifetime_cycles", safe_div(static_cast<double>(stats_.sector_lifetime_cycles_sum), comp));
    emit_hist("sector_distinct_offsets_accessed_hist", stats_.sector_distinct_offsets_accessed_hist, 0);
    emit_hist("sector_max_resident_width_hist", stats_.sector_max_resident_width_hist, 1);

    // Refill-source breakdown
    for (size_t i = 0; i < static_cast<size_t>(RefillSource::COUNT); ++i) {
        const std::string sname = to_string(static_cast<RefillSource>(i));
        const auto &rs = stats_.refill_source_stats[i];
        emit("refill_" + sname + "_installs", rs.sector_installs);
        emit("refill_" + sname + "_sector_evictions", rs.sector_evictions);
        emit("refill_" + sname + "_pte_evictions", rs.pte_evictions);
        emit("refill_" + sname + "_evicted_rereference_sum", rs.evicted_sector_rereference_sum);
        emit_d("refill_" + sname + "_avg_evicted_rereference",
               safe_div(static_cast<double>(rs.evicted_sector_rereference_sum), static_cast<double>(rs.sector_evictions)));
        emit_d("refill_" + sname + "_avg_evicted_occupancy",
               safe_div(static_cast<double>(rs.evicted_sector_occupancy_sum), static_cast<double>(rs.sector_evictions)));
    }

    // Hardware storage accounting
    emit("hw_tag_directory_bits", hw.tag_directory_bits);
    emit("hw_aux_directory_bits", hw.aux_directory_bits);
    emit("hw_data_array_bits", hw.data_array_bits);
    emit("hw_total_raw_bits", hw.total_raw_bits);
    emit_d("hw_total_raw_bytes", hw.total_raw_bytes());
    emit_d("hw_total_raw_kib", hw.total_raw_kib());
    emit("hw_replacement_meta_bits", hw.replacement_meta_bits);
    emit("hw_asid_meta_bits", hw.asid_meta_bits);
    emit("hw_total_with_meta_bits", hw.total_with_meta_bits);
}

} // namespace safar
