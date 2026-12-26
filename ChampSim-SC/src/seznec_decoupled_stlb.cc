// =============================================================================
// Seznec (N, P)-Decoupled Sectored STLB (ISCA 1994 / IEEE TC 1997)
// File: src/seznec_decoupled_stlb.cc
//
// Implements all operations for Seznec's canonical (N, P)-Decoupled Sectored
// STLB:
//   - Power-of-two address decomposition into (sector_tag, set_index, offset)
//   - Parallel Tag Directory (N ways) + Offset Column (K ways) selection-tag lookup
//   - Per-column replacement (LRU / SRRIP) with automatic orphan tag reclamation
//   - Tag-level replacement (LRU / SRRIP) with full cross-column back-invalidation
//   - Configurable initial insertion width (1 = pure demand Seznec, 2..P = prefill)
//   - Column fragmentation tracking (column_conflict_with_other_col_free)
//   - Direct speculative pollution & waste tracking
//   - Analytical hardware storage accounting & stdout/CSV statistics reporting
// =============================================================================

#include "seznec_decoupled_stlb.h"

#include <algorithm>
#include <cctype>
#include <iomanip>
#include <limits>
#include <sstream>

namespace seznec {

namespace {

inline bool is_power_of_two(uint32_t x) {
    return x != 0u && ((x & (x - 1u)) == 0u);
}

inline uint32_t exact_log2(uint32_t x) {
    assert(is_power_of_two(x));
    uint32_t bits = 0;
    while (x > 1u) {
        x >>= 1u;
        ++bits;
    }
    return bits;
}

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

inline std::string to_lower_copy(const std::string &s) {
    std::string out;
    out.reserve(s.size());
    for (char c : s) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
    }
    return out;
}

inline double safe_div(double num, double den) {
    return (den > 0.0) ? (num / den) : 0.0;
}

} // namespace

// =============================================================================
// String Conversion & Policy Parsing
// =============================================================================

const char *to_string(ReplPolicy p) {
    switch (p) {
        case ReplPolicy::LRU:  return "LRU";
        case ReplPolicy::RRIP: return "RRIP";
    }
    return "LRU";
}

bool parse_repl_policy(const std::string &s, ReplPolicy &out) {
    const std::string low = to_lower_copy(s);
    if (low == "lru" || low == "tag_lru" || low == "data_lru" || low == "sector_lru") {
        out = ReplPolicy::LRU;
        return true;
    }
    if (low == "rrip" || low == "srrip" || low == "tag_rrip" || low == "data_rrip" || low == "sector_rrip") {
        out = ReplPolicy::RRIP;
        return true;
    }
    return false;
}

// =============================================================================
// Configuration Validation & Stats Reset
// =============================================================================

bool SeznecSTLBConfig::validate(std::string *err_msg) const {
    auto fail = [&](const std::string &msg) -> bool {
        if (err_msg) *err_msg = msg;
        return false;
    };

    if (!is_power_of_two(num_sets))
        return fail("num_sets must be a power of two");
    if (!is_power_of_two(sector_width) || sector_width > 64u)
        return fail("sector_width (P) must be a power of two in [1, 64]");
    if (num_tag_ways == 0u || num_tag_ways > 65535u)
        return fail("num_tag_ways (N) must be in [1, 65535]");
    if (data_ways_per_offset == 0u)
        return fail("data_ways_per_offset (K) must be >= 1");
    if (initial_insertion_width == 0u || initial_insertion_width > sector_width)
        return fail("initial_insertion_width must be in [1, sector_width]");
    if (rrip_bits == 0u || rrip_bits > 7u)
        return fail("rrip_bits must be in [1, 7]");
    if (pte_payload_bytes == 0u)
        return fail("pte_payload_bytes must be >= 1");

    const uint32_t idx_bits = exact_log2(num_sets);
    const uint32_t off_bits = exact_log2(sector_width);
    if (vpn_bits <= idx_bits + off_bits)
        return fail("vpn_bits must exceed log2(num_sets) + log2(sector_width)");

    return true;
}

void SeznecSTLBStats::reset(uint32_t sector_width) {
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

    data_column_evictions = 0;
    tag_evictions = 0;
    back_invalidated_ptes = 0;
    tag_invalidations_due_to_last_pte_eviction = 0;
    tag_eviction_width_histogram.assign(sector_width + 1u, 0ULL);

    tag_pressure_events = 0;
    column_pressure_events = 0;
    combined_pressure_events = 0;
    column_conflict_with_other_col_free = 0;

    occupancy_samples = 0;
    sampled_valid_tags_sum = 0;
    sampled_valid_ptes_sum = 0;
    sampled_total_tag_slots_sum = 0;
    sampled_total_data_slots_sum = 0;
    resident_sector_occupancy_histogram.assign(sector_width + 1u, 0ULL);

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
}

// =============================================================================
// Lifecycle Methods
// =============================================================================

SeznecDecoupledSTLB::SeznecDecoupledSTLB() {
    init(SeznecSTLBConfig{});
}

SeznecDecoupledSTLB::SeznecDecoupledSTLB(const SeznecSTLBConfig &cfg) {
    init(cfg);
}

void SeznecDecoupledSTLB::init(const SeznecSTLBConfig &cfg) {
    std::string err;
    if (!cfg.validate(&err)) {
        std::cerr << "[SEZNEC_STLB_ERROR] Invalid configuration: " << err << std::endl;
        std::abort();
    }

    cfg_ = cfg;
    offset_bits_ = exact_log2(cfg_.sector_width);
    set_bits_ = exact_log2(cfg_.num_sets);
    offset_mask_ = static_cast<uint64_t>(cfg_.sector_width) - 1ULL;
    set_mask_ = static_cast<uint64_t>(cfg_.num_sets) - 1ULL;
    rrpv_max_ = static_cast<uint8_t>((1u << cfg_.rrip_bits) - 1u);
    rrpv_insert_long_ = (rrpv_max_ > 0u) ? static_cast<uint8_t>(rrpv_max_ - 1u) : 0u;

    sets_.resize(cfg_.num_sets);
    for (uint32_t s = 0; s < cfg_.num_sets; ++s) {
        sets_[s].tags.assign(cfg_.num_tag_ways, SeznecTagEntry{});
        sets_[s].columns.assign(cfg_.sector_width,
                                std::vector<SeznecDataSlot>(cfg_.data_ways_per_offset, SeznecDataSlot{}));
    }

    access_seq_ = 1ULL << 20;
    displaced_by_spec_.clear();
    stats_.reset(cfg_.sector_width);
}

void SeznecDecoupledSTLB::reset_stats(uint64_t current_cycle) {
    stats_.reset(cfg_.sector_width);
    displaced_by_spec_.clear();

    // Preserve warm resident entries, but reset ROI instrumentation metadata
    // so warmup activity does not leak into ROI lifetime or waste counters.
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            SeznecTagEntry &tag = sets_[s].tags[t];
            if (tag.valid) {
                const uint32_t occ = static_cast<uint32_t>(count_ptes_for_tag(s, t));
                tag.stats_meta.reset();
                tag.stats_meta.install_cycle = current_cycle;
                tag.stats_meta.initial_width = occ;
                tag.stats_meta.max_resident_width = occ;
            }
        }
        for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
            for (uint32_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                sets_[s].columns[off][k].spec_inserted = false;
            }
        }
    }
}

void SeznecDecoupledSTLB::clear_all() {
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            sets_[s].tags[t].clear();
        }
        for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
            for (uint32_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                sets_[s].columns[off][k].clear();
            }
        }
    }
    displaced_by_spec_.clear();
}

void SeznecDecoupledSTLB::flush_all(uint64_t current_cycle) {
    sample_resident_occupancy();
    for (size_t s = 0; s < sets_.size(); ++s) {
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (sets_[s].tags[t].valid) {
                const uint32_t occ = static_cast<uint32_t>(count_ptes_for_tag(s, t));
                record_sector_completion(s, t, occ, current_cycle);
                sets_[s].tags[t].clear();
            }
        }
        for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
            for (uint32_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                sets_[s].columns[off][k].clear();
            }
        }
    }
}

// =============================================================================
// Address Decomposition & Set Helpers
// =============================================================================

SectorAddress SeznecDecoupledSTLB::decompose_address(uint64_t vpn, uint16_t asid) const {
    SectorAddress addr;
    addr.sector_offset = static_cast<uint8_t>(vpn & offset_mask_);
    addr.set_index     = static_cast<size_t>((vpn >> offset_bits_) & set_mask_);
    addr.sector_tag    = vpn >> (offset_bits_ + set_bits_);
    addr.asid          = cfg_.use_asid ? asid : 0u;
    return addr;
}

uint64_t SeznecDecoupledSTLB::compose_vpn(uint64_t sector_tag, size_t set_index, uint8_t sector_offset) const {
    return (sector_tag << (offset_bits_ + set_bits_)) |
           ((static_cast<uint64_t>(set_index) & set_mask_) << offset_bits_) |
           (static_cast<uint64_t>(sector_offset) & offset_mask_);
}

size_t SeznecDecoupledSTLB::find_matching_tag_way(size_t set, uint64_t sector_tag, uint16_t asid) const {
    const auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (tag_matches(tags[t], sector_tag, asid)) return t;
    }
    return INVALID_WAY;
}

size_t SeznecDecoupledSTLB::find_free_tag_way(size_t set) const {
    const auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid) return t;
    }
    return INVALID_WAY;
}

size_t SeznecDecoupledSTLB::find_free_col_way(size_t set, uint8_t offset_col) const {
    const auto &col = sets_[set].columns[offset_col];
    for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
        if (!col[k].valid) return k;
    }
    return INVALID_WAY;
}

bool SeznecDecoupledSTLB::any_other_column_has_free_slot(size_t set, uint8_t exclude_col) const {
    for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
        if (off == exclude_col) continue;
        if (find_free_col_way(set, static_cast<uint8_t>(off)) != INVALID_WAY) {
            return true;
        }
    }
    return false;
}

size_t SeznecDecoupledSTLB::count_ptes_for_tag(size_t set, size_t tag_way) const {
    size_t cnt = 0;
    for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
        const auto &col = sets_[set].columns[off];
        for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
            if (col[k].valid && col[k].sel_tag == tag_way) {
                ++cnt;
            }
        }
    }
    return cnt;
}

// =============================================================================
// Forward Lookup Mechanism (Parallel Tag Match + Selection-Tag Column Compare)
// =============================================================================

SeznecLookupResponse SeznecDecoupledSTLB::probe_readonly(uint64_t vpn, uint16_t asid) const {
    const SectorAddress addr = decompose_address(vpn, asid);
    const size_t set = addr.set_index;

    SeznecLookupResponse resp;
    resp.set_index  = set;
    resp.offset_col = addr.sector_offset;

    // Stage 1 (parallel): search N sector tags & read K entries in column `offset`.
    const size_t tag_way = find_matching_tag_way(set, addr.sector_tag, addr.asid);
    if (tag_way == INVALID_WAY) {
        resp.result = LookupResult::SECTOR_MISS;
        return resp;
    }

    resp.tag_way = tag_way;

    // Stage 2: compare `sel_tag == tag_way` across the K slots of column `offset`.
    const auto &col = sets_[set].columns[addr.sector_offset];
    size_t match_k = INVALID_WAY;
    size_t match_count = 0;
    for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
        if (col[k].valid && col[k].sel_tag == tag_way) {
            match_k = k;
            ++match_count;
        }
    }

    assert(match_count <= 1u && "At most one slot per column may point to a given tag_way");
    if (match_count == 1u) {
        resp.result  = LookupResult::PTE_HIT;
        resp.col_way = match_k;
        resp.ppn     = col[match_k].ppn;
        resp.stalls  = col[match_k].stalls;
    } else {
        resp.result = LookupResult::SECTOR_HIT_PTE_MISS;
    }
    return resp;
}

SeznecLookupResponse SeznecDecoupledSTLB::lookup(uint64_t vpn, uint16_t asid, uint64_t /*current_cycle*/) {
    SeznecLookupResponse resp = probe_readonly(vpn, asid);
    const SectorAddress addr = decompose_address(vpn, asid);

    stats_.stlb_accesses++;

    switch (resp.result) {
        case LookupResult::PTE_HIT: {
            stats_.stlb_pte_hits++;
            stats_.stlb_sector_hits++;

            const uint64_t seq = ++access_seq_;
            SeznecTagEntry &tag = sets_[resp.set_index].tags[resp.tag_way];
            SeznecDataSlot &slot = sets_[resp.set_index].columns[resp.offset_col][resp.col_way];

            tag.last_access  = seq;
            tag.rrpv         = 0u;
            slot.last_access = seq;
            slot.rrpv        = 0u;

            if (slot.spec_inserted && !slot.was_demanded) {
                stats_.spec_ptes_hit++;
            }
            slot.was_demanded = true;
            displaced_by_spec_.erase(make_pollution_key(vpn, asid));

            tag.stats_meta.accessed_offset_bitmap |= (1ULL << addr.sector_offset);
            tag.stats_meta.rereference_count++;
            break;
        }
        case LookupResult::SECTOR_HIT_PTE_MISS: {
            stats_.stlb_sector_hits++;
            stats_.stlb_sector_hit_pte_misses++;
            stats_.stlb_total_misses++;
            if (displaced_by_spec_.erase(make_pollution_key(vpn, asid)) > 0u) {
                stats_.direct_pollution_misses++;
            }
            break;
        }
        case LookupResult::SECTOR_MISS: {
            stats_.stlb_sector_misses++;
            stats_.stlb_total_misses++;
            if (displaced_by_spec_.erase(make_pollution_key(vpn, asid)) > 0u) {
                stats_.direct_pollution_misses++;
            }
            break;
        }
    }

    if (cfg_.occupancy_sample_interval > 0u &&
        (stats_.stlb_accesses % cfg_.occupancy_sample_interval) == 0u) {
        sample_resident_occupancy();
    }

    return resp;
}

// =============================================================================
// Replacement Policies (Independent Tag-Level & Column-Level LRU / SRRIP)
// =============================================================================

size_t SeznecDecoupledSTLB::select_tag_victim(size_t set) {
    auto &tags = sets_[set].tags;
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (!tags[t].valid) return t;
    }

    if (cfg_.tag_replacement == ReplPolicy::RRIP) {
        uint8_t max_rrpv = 0;
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (tags[t].rrpv > max_rrpv) max_rrpv = tags[t].rrpv;
        }
        if (max_rrpv < rrpv_max_) {
            const uint8_t delta = static_cast<uint8_t>(rrpv_max_ - max_rrpv);
            for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
                const uint32_t aged = static_cast<uint32_t>(tags[t].rrpv) + delta;
                tags[t].rrpv = (aged > rrpv_max_) ? rrpv_max_ : static_cast<uint8_t>(aged);
            }
        }
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (tags[t].rrpv == rrpv_max_) return t;
        }
        return 0u;
    }

    // Exact Tag-level LRU
    size_t victim = 0;
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        if (tags[t].last_access < oldest) {
            oldest = tags[t].last_access;
            victim = t;
        }
    }
    return victim;
}

size_t SeznecDecoupledSTLB::select_col_victim(size_t set, uint8_t offset_col, size_t protected_tag_way) {
    auto &col = sets_[set].columns[offset_col];
    for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
        if (!col[k].valid) return k;
    }

    if (cfg_.data_replacement == ReplPolicy::RRIP) {
        bool any_eligible = false;
        uint8_t max_rrpv = 0;
        for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
            if (protected_tag_way != INVALID_WAY && col[k].sel_tag == protected_tag_way) continue;
            if (!any_eligible || col[k].rrpv > max_rrpv) {
                max_rrpv = col[k].rrpv;
                any_eligible = true;
            }
        }
        if (!any_eligible) return INVALID_WAY;
        if (max_rrpv < rrpv_max_) {
            const uint8_t delta = static_cast<uint8_t>(rrpv_max_ - max_rrpv);
            for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                const uint32_t aged = static_cast<uint32_t>(col[k].rrpv) + delta;
                col[k].rrpv = (aged > rrpv_max_) ? rrpv_max_ : static_cast<uint8_t>(aged);
            }
        }
        for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
            if (protected_tag_way != INVALID_WAY && col[k].sel_tag == protected_tag_way) continue;
            if (col[k].rrpv == rrpv_max_) return k;
        }
        return INVALID_WAY;
    }

    // Exact Column-level LRU
    size_t victim = INVALID_WAY;
    uint64_t oldest = std::numeric_limits<uint64_t>::max();
    for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
        if (protected_tag_way != INVALID_WAY && col[k].sel_tag == protected_tag_way) continue;
        if (col[k].last_access < oldest) {
            oldest = col[k].last_access;
            victim = k;
        }
    }
    return victim;
}

void SeznecDecoupledSTLB::record_sector_completion(size_t set, size_t tag_way,
                                                   uint32_t final_occ, uint64_t current_cycle) {
    const SeznecTagEntry &tag = sets_[set].tags[tag_way];
    uint32_t occ = final_occ;
    if (occ == 0u) occ = 1u;
    if (occ > cfg_.sector_width) occ = cfg_.sector_width;

    const auto &meta = tag.stats_meta;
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

    const size_t src_idx = static_cast<size_t>(meta.refill_source);
    if (src_idx < static_cast<size_t>(RefillSource::COUNT)) {
        auto &rs = stats_.refill_source_stats[src_idx];
        rs.sector_evictions++;
        rs.evicted_sector_rereference_sum += meta.rereference_count;
        rs.evicted_sector_occupancy_sum += occ;
        rs.evicted_sector_accessed_offsets_sum += distinct_accessed;
    }
}

void SeznecDecoupledSTLB::evict_data_slot(size_t set, uint8_t offset_col, size_t col_way, uint64_t current_cycle) {
    SeznecDataSlot &slot = sets_[set].columns[offset_col][col_way];
    assert(slot.valid && "Cannot evict an invalid data slot");

    const size_t owner_tag_way = slot.sel_tag;
    assert(owner_tag_way < cfg_.num_tag_ways && sets_[set].tags[owner_tag_way].valid);

    const size_t pte_src = static_cast<size_t>(slot.refill_source);
    if (pte_src < static_cast<size_t>(RefillSource::COUNT)) {
        stats_.refill_source_stats[pte_src].pte_evictions++;
    }
    if (slot.spec_inserted && !slot.was_demanded) {
        stats_.spec_ptes_evicted_unused++;
    }

    slot.clear();
    sets_[set].tags[owner_tag_way].stats_meta.contraction_count++;
    stats_.data_column_evictions++;

    // Clean tag reclamation: if the owning tag has zero remaining PTEs across
    // all P columns, invalidate the tag so it can be reused without back-invalidation.
    if (count_ptes_for_tag(set, owner_tag_way) == 0u) {
        record_sector_completion(set, owner_tag_way, 1u, current_cycle);
        sets_[set].tags[owner_tag_way].clear();
        stats_.tag_invalidations_due_to_last_pte_eviction++;
    }
}

size_t SeznecDecoupledSTLB::evict_tag_with_back_invalidation(size_t set, size_t tag_way, uint64_t current_cycle) {
    assert(tag_way < cfg_.num_tag_ways && sets_[set].tags[tag_way].valid);

    // Count owned PTEs before clearing so sector completion & width histogram are exact.
    const uint32_t owned_before = static_cast<uint32_t>(count_ptes_for_tag(set, tag_way));
    record_sector_completion(set, tag_way, owned_before, current_cycle);

    // Back-invalidation across all P offset columns: invalidate every valid slot
    // whose selection tag points to `tag_way`.
    size_t back_inval = 0;
    for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
        auto &col = sets_[set].columns[off];
        for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
            if (col[k].valid && col[k].sel_tag == tag_way) {
                if (col[k].spec_inserted && !col[k].was_demanded) {
                    stats_.spec_ptes_evicted_unused++;
                }
                col[k].clear();
                ++back_inval;
                stats_.back_invalidated_ptes++;
            }
        }
    }

    sets_[set].tags[tag_way].clear();
    stats_.tag_evictions++;
    if (back_inval <= cfg_.sector_width) {
        stats_.tag_eviction_width_histogram[back_inval]++;
    }
    return back_inval;
}

// =============================================================================
// Speculative Recency Helpers (when initial_insertion_width > 1)
// =============================================================================

uint64_t SeznecDecoupledSTLB::compute_speculative_timestamp(size_t set, uint8_t offset_col, uint64_t demand_seq) const {
    const auto &col = sets_[set].columns[offset_col];
    switch (cfg_.spec_insert_policy) {
        case SpeculativeInsertPolicy::DEMAND_MRU:
            return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;

        case SpeculativeInsertPolicy::BELOW_DEMAND: {
            uint64_t oldest = demand_seq;
            bool any_valid = false;
            for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                if (col[k].valid && (!any_valid || col[k].last_access < oldest)) {
                    oldest = col[k].last_access;
                    any_valid = true;
                }
            }
            if (!any_valid) return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
            uint64_t mid = oldest + (demand_seq - oldest) / 2ULL;
            if (mid >= demand_seq && demand_seq > 1ULL) mid = demand_seq - 1ULL;
            return mid;
        }

        case SpeculativeInsertPolicy::LRU_PRIORITY: {
            uint64_t oldest = demand_seq;
            bool any_valid = false;
            for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                if (col[k].valid && (!any_valid || col[k].last_access < oldest)) {
                    oldest = col[k].last_access;
                    any_valid = true;
                }
            }
            if (!any_valid) return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
            return (oldest > 1ULL) ? (oldest - 1ULL) : 0ULL;
        }
    }
    return (demand_seq > 1ULL) ? (demand_seq - 1ULL) : 1ULL;
}

uint8_t SeznecDecoupledSTLB::compute_speculative_rrpv() const {
    if (cfg_.spec_insert_policy == SpeculativeInsertPolicy::DEMAND_MRU) {
        return rrpv_insert_long_;
    }
    return rrpv_max_;
}

// =============================================================================
// Fill Engine: Sector Insertion, Expansion & Back-Invalidation
// =============================================================================

SeznecFillResult SeznecDecoupledSTLB::fill(uint64_t vpn,
                                           uint64_t ppn,
                                           uint16_t asid,
                                           RefillSource refill_source,
                                           uint64_t current_cycle,
                                           const NeighborLookupFn &neighbor_lookup,
                                           uint64_t stalls) {
    const SectorAddress addr = decompose_address(vpn, asid);
    const size_t set = addr.set_index;

    SeznecFillResult result;
    result.set_index = set;

    // Concurrent fill recheck (does not touch demand lookup counters).
    const SeznecLookupResponse current = probe_readonly(vpn, asid);
    if (current.result == LookupResult::PTE_HIT) {
        stats_.duplicate_fill_avoided++;
        result.outcome        = FillOutcome::DUPLICATE_AVOIDED;
        result.tag_way        = current.tag_way;
        result.demand_col_way = current.col_way;
        result.requested_width = 1;
        result.actual_width    = 0;
        if (cfg_.enable_debug_validation) validate_set(set);
        return result;
    }

    // -------------------------------------------------------------------------
    // Path A: Existing Sector Expansion (Tag Hit, PTE Miss in column `offset`)
    // -------------------------------------------------------------------------
    if (current.result == LookupResult::SECTOR_HIT_PTE_MISS) {
        const size_t dest_tag = current.tag_way;
        const uint8_t col_idx = addr.sector_offset;
        assert(dest_tag != INVALID_WAY && sets_[set].tags[dest_tag].valid);

        result.requested_width = 1;
        size_t alloc_k = find_free_col_way(set, col_idx);
        if (alloc_k == INVALID_WAY) {
            stats_.column_pressure_events++;
            if (any_other_column_has_free_slot(set, col_idx)) {
                stats_.column_conflict_with_other_col_free++;
            }
            const size_t victim_k = select_col_victim(set, col_idx, dest_tag);
            assert(victim_k != INVALID_WAY);
            evict_data_slot(set, col_idx, victim_k, current_cycle);
            result.data_column_evictions++;
            alloc_k = victim_k;
        }

        const uint64_t seq = ++access_seq_;
        SeznecDataSlot &slot = sets_[set].columns[col_idx][alloc_k];
        slot.valid         = true;
        slot.sel_tag       = static_cast<uint16_t>(dest_tag);
        slot.ppn           = ppn;
        slot.stalls        = stalls;
        slot.refill_source = refill_source;
        slot.last_access   = seq;
        slot.rrpv          = rrpv_insert_long_;
        slot.was_demanded  = true;
        slot.spec_inserted = false;
        displaced_by_spec_.erase(make_pollution_key(vpn, asid));

        SeznecTagEntry &tag = sets_[set].tags[dest_tag];
        tag.last_access = seq;
        tag.rrpv        = 0u; // Sector-level hit promotion.
        const uint32_t new_occ = static_cast<uint32_t>(count_ptes_for_tag(set, dest_tag));
        tag.stats_meta.accessed_offset_bitmap |= (1ULL << col_idx);
        tag.stats_meta.expansion_count++;
        if (new_occ > tag.stats_meta.max_resident_width) {
            tag.stats_meta.max_resident_width = new_occ;
        }

        stats_.sector_expansions++;
        result.outcome        = FillOutcome::EXPANDED_SECTOR;
        result.tag_way        = dest_tag;
        result.demand_col_way = alloc_k;
        result.actual_width   = 1;

        if (cfg_.enable_debug_validation) validate_set(set);
        return result;
    }

    // -------------------------------------------------------------------------
    // Path B: New Sector Insertion (Sector Miss)
    // -------------------------------------------------------------------------
    struct CandidatePTE {
        uint8_t  offset;
        uint64_t ppn;
        bool     is_demand;
    };

    const uint32_t requested_width = std::min(cfg_.initial_insertion_width, cfg_.sector_width);
    std::vector<CandidatePTE> candidates;
    candidates.reserve(requested_width);
    candidates.push_back(CandidatePTE{addr.sector_offset, ppn, true});

    if (requested_width > 1u && neighbor_lookup) {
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
    result.requested_width = requested_width;
    result.partial_fill    = (needed < requested_width);
    stats_.requested_insertion_width_histogram[requested_width]++;
    if (result.partial_fill) {
        stats_.partial_initial_fills++;
    }

    // Step 1: Allocate a Tag Directory entry (prefer free tag; else evict tag
    //         with cross-column back-invalidation).
    size_t tag_way = find_free_tag_way(set);
    const bool demand_col_has_free_before = (find_free_col_way(set, addr.sector_offset) != INVALID_WAY);
    if (tag_way == INVALID_WAY) {
        if (demand_col_has_free_before) {
            stats_.tag_pressure_events++;
        } else {
            stats_.combined_pressure_events++;
        }
        const size_t victim_tag = select_tag_victim(set);
        const size_t back_inval = evict_tag_with_back_invalidation(set, victim_tag, current_cycle);
        result.tag_evictions++;
        result.back_invalidated_ptes += static_cast<uint32_t>(back_inval);
        tag_way = victim_tag;
    }

    const uint64_t demand_seq = ++access_seq_;
    SeznecTagEntry &new_tag = sets_[set].tags[tag_way];
    new_tag.clear();
    new_tag.valid       = true;
    new_tag.sector_tag  = addr.sector_tag;
    new_tag.asid        = addr.asid;
    new_tag.last_access = demand_seq;
    new_tag.rrpv        = rrpv_insert_long_;

    // Step 2: Install demanded PTE + any valid speculative neighbors into their
    //         respective offset columns `columns[cand.offset]`.
    size_t demand_col_way = INVALID_WAY;
    const uint8_t spec_rrpv = compute_speculative_rrpv();

    for (size_t idx = 0; idx < candidates.size(); ++idx) {
        const CandidatePTE &cand = candidates[idx];
        const uint8_t col_idx = cand.offset;
        size_t alloc_k = find_free_col_way(set, col_idx);

        if (alloc_k == INVALID_WAY) {
            stats_.column_pressure_events++;
            if (any_other_column_has_free_slot(set, col_idx)) {
                stats_.column_conflict_with_other_col_free++;
            }
            const size_t victim_k = select_col_victim(set, col_idx, tag_way);
            assert(victim_k != INVALID_WAY);

            // If this column eviction is solely for a speculative neighbor, record
            // the victim VPN in the direct speculative pollution filter.
            if (!cand.is_demand) {
                const SeznecDataSlot &vslot = sets_[set].columns[col_idx][victim_k];
                const SeznecTagEntry &vtag  = sets_[set].tags[vslot.sel_tag];
                const uint64_t victim_vpn   = compose_vpn(vtag.sector_tag, set, col_idx);
                stats_.spec_displaced_ptes++;
                if (vslot.was_demanded) {
                    stats_.spec_displaced_demanded_ptes++;
                }
                displaced_by_spec_.insert(make_pollution_key(victim_vpn, vtag.asid));
            }

            evict_data_slot(set, col_idx, victim_k, current_cycle);
            result.data_column_evictions++;
            alloc_k = victim_k;
        }

        const uint64_t slot_seq = cand.is_demand
                                      ? demand_seq
                                      : compute_speculative_timestamp(set, col_idx, demand_seq);
        SeznecDataSlot &slot = sets_[set].columns[col_idx][alloc_k];
        slot.valid         = true;
        slot.sel_tag       = static_cast<uint16_t>(tag_way);
        slot.ppn           = cand.ppn;
        slot.stalls        = stalls;
        slot.refill_source = refill_source;
        slot.last_access   = slot_seq;
        slot.rrpv          = cand.is_demand ? rrpv_insert_long_ : spec_rrpv;
        slot.was_demanded  = cand.is_demand;
        slot.spec_inserted = !cand.is_demand;

        const uint64_t installed_vpn = compose_vpn(addr.sector_tag, addr.set_index, col_idx);
        displaced_by_spec_.erase(make_pollution_key(installed_vpn, addr.asid));
        if (!cand.is_demand) {
            stats_.spec_ptes_inserted++;
        } else {
            demand_col_way = alloc_k;
        }
    }

    // Initialize sector lifetime metadata
    new_tag.stats_meta.install_cycle          = current_cycle;
    new_tag.stats_meta.accessed_offset_bitmap = (1ULL << addr.sector_offset);
    new_tag.stats_meta.initial_width          = static_cast<uint32_t>(needed);
    new_tag.stats_meta.max_resident_width     = static_cast<uint32_t>(needed);
    new_tag.stats_meta.expansion_count        = 0;
    new_tag.stats_meta.contraction_count      = 0;
    new_tag.stats_meta.rereference_count      = 0;
    new_tag.stats_meta.refill_source          = refill_source;

    stats_.sector_insertions++;
    stats_.actual_insertion_width_histogram[needed]++;
    const size_t src_idx = static_cast<size_t>(refill_source);
    if (src_idx < static_cast<size_t>(RefillSource::COUNT)) {
        stats_.refill_source_stats[src_idx].sector_installs++;
    }

    result.outcome        = FillOutcome::INSERTED_NEW_SECTOR;
    result.tag_way        = tag_way;
    result.demand_col_way = demand_col_way;
    result.actual_width   = static_cast<uint32_t>(needed);

    if (cfg_.enable_debug_validation) validate_set(set);
    return result;
}

// =============================================================================
// Invalidations
// =============================================================================

bool SeznecDecoupledSTLB::invalidate_vpn(uint64_t vpn, uint16_t asid, uint64_t current_cycle) {
    const SeznecLookupResponse found = probe_readonly(vpn, asid);
    if (found.result != LookupResult::PTE_HIT) {
        return false;
    }

    sets_[found.set_index].columns[found.offset_col][found.col_way].clear();
    if (count_ptes_for_tag(found.set_index, found.tag_way) == 0u) {
        record_sector_completion(found.set_index, found.tag_way, 1u, current_cycle);
        sets_[found.set_index].tags[found.tag_way].clear();
    }

    if (cfg_.enable_debug_validation) validate_set(found.set_index);
    return true;
}

size_t SeznecDecoupledSTLB::invalidate_asid(uint16_t asid, uint64_t current_cycle) {
    size_t invalidated_sectors = 0;
    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        bool mutated = false;
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (sets_[s].tags[t].valid && (!cfg_.use_asid || sets_[s].tags[t].asid == asid)) {
                const uint32_t occ = static_cast<uint32_t>(count_ptes_for_tag(s, t));
                record_sector_completion(s, t, occ, current_cycle);
                for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
                    for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                        if (sets_[s].columns[off][k].valid && sets_[s].columns[off][k].sel_tag == t) {
                            sets_[s].columns[off][k].clear();
                        }
                    }
                }
                sets_[s].tags[t].clear();
                ++invalidated_sectors;
                mutated = true;
            }
        }
        if (mutated && cfg_.enable_debug_validation) validate_set(s);
    }
    return invalidated_sectors;
}

// =============================================================================
// Architectural Invariant Validation
// =============================================================================

void SeznecDecoupledSTLB::validate_set(size_t set) const {
    assert(set < cfg_.num_sets);
    const SeznecSTLBSet &st = sets_[set];
    std::vector<uint32_t> tag_ref_counts(cfg_.num_tag_ways, 0u);

    // 1. Validate every offset column: valid slots point to valid tags,
    //    unique sel_tag within each column, and valid RRPV bounds.
    for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
        std::vector<bool> seen_tag_in_col(cfg_.num_tag_ways, false);
        for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
            const SeznecDataSlot &slot = st.columns[off][k];
            if (!slot.valid) continue;
            assert(slot.sel_tag < cfg_.num_tag_ways && "Selection tag out of bounds");
            assert(st.tags[slot.sel_tag].valid && "Valid data slot points to invalid tag");
            assert(!seen_tag_in_col[slot.sel_tag] && "Duplicate sel_tag within same offset column");
            assert(slot.rrpv <= rrpv_max_ && "Column slot RRPV exceeds rrpv_max_");
            seen_tag_in_col[slot.sel_tag] = true;
            tag_ref_counts[slot.sel_tag]++;
        }
    }

    // 2. Validate every tag: valid tags have [1..P] referencing PTEs, no duplicate
    //    (sector_tag, asid) identities, and valid RRPV bounds.
    for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
        const SeznecTagEntry &tag = st.tags[t];
        if (!tag.valid) {
            assert(tag_ref_counts[t] == 0u && "Invalid tag still referenced by valid data slot");
            continue;
        }
        assert(tag_ref_counts[t] >= 1u && "Valid tag must have at least one valid PTE (no orphan tags)");
        assert(tag_ref_counts[t] <= cfg_.sector_width && "Tag references more PTEs than sector_width");
        assert(tag.rrpv <= rrpv_max_ && "Tag RRPV exceeds rrpv_max_");

        for (size_t t2 = t + 1; t2 < cfg_.num_tag_ways; ++t2) {
            if (st.tags[t2].valid) {
                const bool same_tag = (tag.sector_tag == st.tags[t2].sector_tag);
                const bool same_asid = (!cfg_.use_asid) || (tag.asid == st.tags[t2].asid);
                assert(!(same_tag && same_asid) && "Duplicate valid sector tag identity in set");
            }
        }
    }
}

void SeznecDecoupledSTLB::validate_all() const {
    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        validate_set(s);
    }
}

// =============================================================================
// Occupancy Sampling & Analytical Hardware Storage Accounting
// =============================================================================

void SeznecDecoupledSTLB::sample_resident_occupancy() {
    stats_.occupancy_samples++;
    stats_.sampled_total_tag_slots_sum += static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways;
    stats_.sampled_total_data_slots_sum += static_cast<uint64_t>(cfg_.num_sets) * cfg_.total_data_ways_per_set();

    for (size_t s = 0; s < cfg_.num_sets; ++s) {
        std::vector<uint32_t> tag_occ(cfg_.num_tag_ways, 0u);
        for (uint32_t off = 0; off < cfg_.sector_width; ++off) {
            for (size_t k = 0; k < cfg_.data_ways_per_offset; ++k) {
                const SeznecDataSlot &slot = sets_[s].columns[off][k];
                if (slot.valid) {
                    stats_.sampled_valid_ptes_sum++;
                    tag_occ[slot.sel_tag]++;
                }
            }
        }
        for (size_t t = 0; t < cfg_.num_tag_ways; ++t) {
            if (sets_[s].tags[t].valid) {
                stats_.sampled_valid_tags_sum++;
                const uint32_t occ = tag_occ[t];
                if (occ >= 1u && occ <= cfg_.sector_width) {
                    stats_.resident_sector_occupancy_histogram[occ]++;
                }
            }
        }
    }
}

SeznecHardwareStorage SeznecDecoupledSTLB::compute_hardware_storage() const {
    SeznecHardwareStorage hw;
    hw.set_bits        = set_bits_;
    hw.offset_bits     = offset_bits_;
    hw.sector_tag_bits = cfg_.vpn_bits - set_bits_ - offset_bits_;
    hw.sel_tag_bits    = ceil_log2(cfg_.num_tag_ways);
    hw.data_entry_bits = cfg_.pte_payload_bytes * 8u;

    const uint64_t total_tags = static_cast<uint64_t>(cfg_.num_sets) * cfg_.num_tag_ways;
    const uint64_t total_data = static_cast<uint64_t>(cfg_.num_sets) * cfg_.total_data_ways_per_set();

    hw.tag_directory_bits = total_tags * (static_cast<uint64_t>(hw.sector_tag_bits) + 1ULL);
    hw.sel_tag_array_bits = total_data * (1ULL + static_cast<uint64_t>(hw.sel_tag_bits));
    hw.data_array_bits    = total_data * static_cast<uint64_t>(hw.data_entry_bits);
    hw.total_raw_bits     = hw.tag_directory_bits + hw.sel_tag_array_bits + hw.data_array_bits;

    hw.tag_repl_bits_per_way = (cfg_.tag_replacement == ReplPolicy::RRIP)
                                   ? cfg_.rrip_bits
                                   : ceil_log2(cfg_.num_tag_ways);
    hw.data_repl_bits_per_way = (cfg_.data_replacement == ReplPolicy::RRIP)
                                    ? cfg_.rrip_bits
                                    : ceil_log2(cfg_.data_ways_per_offset);
    hw.replacement_meta_bits =
        total_tags * hw.tag_repl_bits_per_way +
        total_data * hw.data_repl_bits_per_way;

    hw.asid_meta_bits = cfg_.use_asid ? (total_tags * cfg_.asid_bits) : 0ULL;
    hw.total_with_meta_bits = hw.total_raw_bits + hw.replacement_meta_bits + hw.asid_meta_bits;
    return hw;
}

// =============================================================================
// Console & CSV Statistics Reporting
// =============================================================================

void SeznecDecoupledSTLB::print_stats(std::ostream &out, uint32_t cpu) const {
    const SeznecHardwareStorage hw = compute_hardware_storage();
    const double tag_util_pct = 100.0 * safe_div(static_cast<double>(stats_.sampled_valid_tags_sum),
                                                 static_cast<double>(stats_.sampled_total_tag_slots_sum));
    const double data_util_pct = 100.0 * safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                                                  static_cast<double>(stats_.sampled_total_data_slots_sum));
    const double avg_ptes_per_res = safe_div(static_cast<double>(stats_.sampled_valid_ptes_sum),
                                             static_cast<double>(stats_.sampled_valid_tags_sum));

    assert(stats_.stlb_accesses == stats_.stlb_pte_hits + stats_.stlb_sector_hit_pte_misses + stats_.stlb_sector_misses);
    assert(stats_.stlb_sector_hits == stats_.stlb_pte_hits + stats_.stlb_sector_hit_pte_misses);
    assert(stats_.stlb_total_misses == stats_.stlb_sector_hit_pte_misses + stats_.stlb_sector_misses);

    out << "\n=== CPU " << cpu << " SEZNEC (N, P)-DECOUPLED SECTORED STLB (ISCA'94) ===" << std::endl;
    out << "CONFIG: sets=" << cfg_.num_sets
        << " tag_ways(N)=" << cfg_.num_tag_ways
        << " sector_width(P)=" << cfg_.sector_width
        << " data_ways_per_col(K)=" << cfg_.data_ways_per_offset
        << " total_data_ways=" << cfg_.total_data_ways_per_set()
        << " init_width=" << cfg_.initial_insertion_width
        << " lookup_latency=" << cfg_.lookup_latency
        << " tag_repl=" << to_string(cfg_.tag_replacement)
        << " data_repl=" << to_string(cfg_.data_replacement)
        << " rrip_bits=" << cfg_.rrip_bits
        << " use_asid=" << (cfg_.use_asid ? 1 : 0) << std::endl;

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
        << " duplicate_fill_avoided=" << stats_.duplicate_fill_avoided << std::endl;

    out << "REPLACEMENT:"
        << " data_column_evictions=" << stats_.data_column_evictions
        << " tag_evictions=" << stats_.tag_evictions
        << " back_invalidated_ptes=" << stats_.back_invalidated_ptes
        << " tag_inval_due_to_last_pte=" << stats_.tag_invalidations_due_to_last_pte_eviction << std::endl;

    out << "  TAG_EVICTION_WIDTH_HIST (1.." << cfg_.sector_width << "):";
    for (uint32_t w = 1; w <= cfg_.sector_width; ++w)
        out << ' ' << stats_.tag_eviction_width_histogram[w];
    out << std::endl;

    out << "PRESSURE:"
        << " tag_pressure=" << stats_.tag_pressure_events
        << " column_pressure=" << stats_.column_pressure_events
        << " combined_pressure=" << stats_.combined_pressure_events
        << " col_conflict_with_other_col_free=" << stats_.column_conflict_with_other_col_free << std::endl;

    out << "POLLUTION & SPECULATIVE WASTE:"
        << " spec_ptes_inserted=" << stats_.spec_ptes_inserted
        << " spec_ptes_hit=" << stats_.spec_ptes_hit
        << " spec_ptes_evicted_unused=" << stats_.spec_ptes_evicted_unused
        << " spec_acc=" << (100.0 * safe_div(static_cast<double>(stats_.spec_ptes_hit),
                                             static_cast<double>(stats_.spec_ptes_inserted))) << "%"
        << " spec_waste=" << (100.0 * safe_div(static_cast<double>(stats_.spec_ptes_evicted_unused),
                                               static_cast<double>(stats_.spec_ptes_inserted))) << "%"
        << " spec_displaced_ptes=" << stats_.spec_displaced_ptes
        << " direct_pollution_misses=" << stats_.direct_pollution_misses << std::endl;

    out << "OCCUPANCY (samples=" << stats_.occupancy_samples << "):"
        << " tag_util=" << tag_util_pct << "%"
        << " data_util=" << data_util_pct << "%"
        << " avg_ptes_per_resident_sector=" << avg_ptes_per_res << std::endl;

    out << "HARDWARE_STORAGE (analytical, excludes simulator metadata):" << std::endl;
    out << "  Tag Directory:  " << cfg_.num_sets << " x " << cfg_.num_tag_ways << " x ("
        << hw.sector_tag_bits << " tag + 1 valid) = "
        << hw.tag_directory_bits << " bits (" << hw.tag_directory_bytes() << " bytes)" << std::endl;
    out << "  Sel-Tag Array:  " << cfg_.num_sets << " x " << cfg_.total_data_ways_per_set() << " x (1 valid + "
        << hw.sel_tag_bits << " sel_tag) = "
        << hw.sel_tag_array_bits << " bits (" << hw.sel_tag_array_bytes() << " bytes)" << std::endl;
    out << "  Data Array:     " << cfg_.num_sets << " x " << cfg_.total_data_ways_per_set() << " x "
        << hw.data_entry_bits << " = "
        << hw.data_array_bits << " bits (" << hw.data_array_bytes() << " bytes)" << std::endl;
    out << "  Total Raw:      " << hw.total_raw_bits << " bits (" << hw.total_raw_bytes()
        << " bytes = " << hw.total_raw_kib() << " KiB)" << std::endl;
    out << "  Repl Metadata:  " << hw.replacement_meta_bits << " bits (" << hw.replacement_meta_bytes()
        << " bytes; " << hw.tag_repl_bits_per_way << "b/tag_way, " << hw.data_repl_bits_per_way << "b/data_way)" << std::endl;
    out << "  Total w/ Meta:  " << hw.total_with_meta_bits << " bits (" << hw.total_with_meta_bytes()
        << " bytes = " << hw.total_with_meta_kib() << " KiB)" << std::endl;
}

void SeznecDecoupledSTLB::print_csv_stats(std::ostream &csv, uint32_t cpu) const {
    const std::string p = "Core_" + std::to_string(cpu) + "_SEZNEC_STLB_";
    const SeznecHardwareStorage hw = compute_hardware_storage();

    auto emit = [&](const std::string &k, uint64_t v) { csv << p << k << ',' << v << '\n'; };
    auto emit_d = [&](const std::string &k, double v) { csv << p << k << ',' << v << '\n'; };
    auto emit_hist = [&](const std::string &k, const std::vector<uint64_t> &h, size_t start) {
        csv << p << k;
        for (size_t i = start; i < h.size(); ++i) csv << ',' << i;
        csv << '\n' << p << k;
        for (size_t i = start; i < h.size(); ++i) csv << ',' << h[i];
        csv << '\n';
    };

    emit("num_sets", cfg_.num_sets);
    emit("num_tag_ways", cfg_.num_tag_ways);
    emit("data_ways_per_offset", cfg_.data_ways_per_offset);
    emit("total_data_ways", cfg_.total_data_ways_per_set());
    emit("sector_width", cfg_.sector_width);
    emit("initial_insertion_width", cfg_.initial_insertion_width);
    emit("lookup_latency", cfg_.lookup_latency);
    emit("rrip_bits", cfg_.rrip_bits);

    emit("accesses", stats_.stlb_accesses);
    emit("pte_hits", stats_.stlb_pte_hits);
    emit("sector_hits", stats_.stlb_sector_hits);
    emit("sector_hit_pte_misses", stats_.stlb_sector_hit_pte_misses);
    emit("sector_misses", stats_.stlb_sector_misses);
    emit("total_misses", stats_.stlb_total_misses);

    emit("sector_insertions", stats_.sector_insertions);
    emit("sector_expansions", stats_.sector_expansions);
    emit("partial_initial_fills", stats_.partial_initial_fills);
    emit("duplicate_fill_avoided", stats_.duplicate_fill_avoided);
    emit_hist("requested_insertion_width_hist", stats_.requested_insertion_width_histogram, 1);
    emit_hist("actual_insertion_width_hist", stats_.actual_insertion_width_histogram, 1);

    emit("data_column_evictions", stats_.data_column_evictions);
    emit("tag_evictions", stats_.tag_evictions);
    emit("back_invalidated_ptes", stats_.back_invalidated_ptes);
    emit("tag_invalidations_due_to_last_pte_eviction", stats_.tag_invalidations_due_to_last_pte_eviction);
    emit_hist("tag_eviction_width_hist", stats_.tag_eviction_width_histogram, 1);

    emit("tag_pressure_events", stats_.tag_pressure_events);
    emit("column_pressure_events", stats_.column_pressure_events);
    emit("combined_pressure_events", stats_.combined_pressure_events);
    emit("column_conflict_with_other_col_free", stats_.column_conflict_with_other_col_free);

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
    emit_hist("resident_sector_occupancy_hist", stats_.resident_sector_occupancy_histogram, 1);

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

    emit("hw_tag_directory_bits", hw.tag_directory_bits);
    emit("hw_sel_tag_array_bits", hw.sel_tag_array_bits);
    emit("hw_data_array_bits", hw.data_array_bits);
    emit("hw_total_raw_bits", hw.total_raw_bits);
    emit_d("hw_total_raw_bytes", hw.total_raw_bytes());
    emit_d("hw_total_raw_kib", hw.total_raw_kib());
    emit("hw_replacement_meta_bits", hw.replacement_meta_bits);
    emit("hw_asid_meta_bits", hw.asid_meta_bits);
    emit("hw_total_with_meta_bits", hw.total_with_meta_bits);
}

} // namespace seznec
