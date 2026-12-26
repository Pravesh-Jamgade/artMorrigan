// =============================================================================
// Seznec (N, P)-Decoupled Sectored STLB — Standalone Deterministic Unit Tests
// File: tests/test_seznec_stlb.cc
// =============================================================================

#include "seznec_decoupled_stlb.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <random>
#include <unordered_map>
#include <vector>

using namespace seznec;

namespace {

#define CHECK(cond)                                                                      \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__                        \
                      << " assertion failed: " #cond << std::endl;                       \
            std::abort();                                                                \
        }                                                                                \
    } while (0)

struct MockPageTable {
    std::unordered_map<uint64_t, uint64_t> entries;

    void map(uint64_t vpn, uint64_t ppn) { entries[vpn] = ppn; }

    void map_sector(const SeznecDecoupledSTLB &stlb, uint64_t tag, size_t set,
                    const std::vector<uint8_t> &offsets, uint64_t ppn_base) {
        for (uint8_t off : offsets) {
            map(stlb.compose_vpn(tag, set, off), ppn_base + off);
        }
    }

    NeighborLookupFn callback() const {
        return [this](uint64_t vpn, uint64_t *out) -> bool {
            auto it = entries.find(vpn);
            if (it == entries.end()) return false;
            *out = it->second;
            return true;
        };
    }
};

void verify_identities(const SeznecDecoupledSTLB &stlb) {
    const auto &st = stlb.stats();
    CHECK(st.stlb_accesses == st.stlb_pte_hits + st.stlb_sector_hit_pte_misses + st.stlb_sector_misses);
    CHECK(st.stlb_sector_hits == st.stlb_pte_hits + st.stlb_sector_hit_pte_misses);
    CHECK(st.stlb_total_misses == st.stlb_sector_hit_pte_misses + st.stlb_sector_misses);

    uint64_t hist_tags = 0, hist_ptes = 0;
    for (uint32_t w = 1; w <= stlb.config().sector_width; ++w) {
        hist_tags += st.tag_eviction_width_histogram[w];
        hist_ptes += static_cast<uint64_t>(w) * st.tag_eviction_width_histogram[w];
    }
    CHECK(hist_tags == st.tag_evictions);
    CHECK(hist_ptes == st.back_invalidated_ptes);
    CHECK(st.spec_ptes_hit + st.spec_ptes_evicted_unused <= st.spec_ptes_inserted);
}

// Test 1: Hardware storage accounting (N=6 and N=8 iso-storage) & address decomposition
void test_01_storage_and_decomposition() {
    SeznecSTLBConfig cfg6;
    cfg6.num_sets = 128;
    cfg6.num_tag_ways = 6;
    cfg6.data_ways_per_offset = 3;
    cfg6.sector_width = 4;
    SeznecDecoupledSTLB stlb6(cfg6);

    const SeznecHardwareStorage hw6 = stlb6.compute_hardware_storage();
    CHECK(hw6.sector_tag_bits == 27);
    CHECK(hw6.sel_tag_bits == 3); // ceil(log2(6)) = 3
    CHECK(hw6.tag_directory_bits == 128ULL * 6ULL * 28ULL); // 21,504 bits
    CHECK(hw6.sel_tag_array_bits == 128ULL * 12ULL * 4ULL); //  6,144 bits
    CHECK(hw6.data_array_bits    == 128ULL * 12ULL * 64ULL);// 98,304 bits
    CHECK(hw6.total_raw_bits     == 125952ULL);             // 15,744 B = 15.375 KiB
    CHECK(std::abs(hw6.total_raw_kib() - 15.375) < 1e-9);

    SeznecSTLBConfig cfg8 = cfg6;
    cfg8.num_tag_ways = 8; // Iso-storage vs SAFAR (16.25 KiB vs 16.3125 KiB)
    SeznecDecoupledSTLB stlb8(cfg8);
    const SeznecHardwareStorage hw8 = stlb8.compute_hardware_storage();
    CHECK(hw8.sel_tag_bits == 3); // ceil(log2(8)) = 3
    CHECK(std::abs(hw8.total_raw_kib() - 16.25) < 1e-9);

    const uint64_t vpn = (0x12345ULL << 9) | (0x2AULL << 2) | 3ULL;
    const SectorAddress addr = stlb6.decompose_address(vpn);
    CHECK(addr.sector_tag == 0x12345ULL);
    CHECK(addr.set_index == 0x2AULL);
    CHECK(addr.sector_offset == 3u);
    CHECK(stlb6.compose_vpn(addr.sector_tag, addr.set_index, addr.sector_offset) == vpn);
    std::cout << "[PASS] test_01_storage_and_decomposition" << std::endl;
}

// Test 2: Cold miss, PTE hit, sector hit / PTE miss, expansion across columns
void test_02_lookup_and_expansion() {
    SeznecSTLBConfig cfg;
    cfg.initial_insertion_width = 1; // Pure Seznec demand-only
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    const uint64_t vpn0 = stlb.compose_vpn(77, 5, 0);
    const uint64_t vpn2 = stlb.compose_vpn(77, 5, 2);

    CHECK(stlb.lookup(vpn0, 0, 1).result == LookupResult::SECTOR_MISS);
    const SeznecFillResult f0 = stlb.fill(vpn0, 0xAAAA, 0, RefillSource::L2, 2);
    CHECK(f0.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(f0.actual_width == 1);

    const SeznecLookupResponse h0 = stlb.lookup(vpn0, 0, 3);
    CHECK(h0.result == LookupResult::PTE_HIT);
    CHECK(h0.ppn == 0xAAAA);

    // Offset 2 in same sector -> SECTOR_HIT_PTE_MISS -> expansion into column 2
    CHECK(stlb.lookup(vpn2, 0, 4).result == LookupResult::SECTOR_HIT_PTE_MISS);
    const SeznecFillResult f2 = stlb.fill(vpn2, 0xBBBB, 0, RefillSource::L2, 5);
    CHECK(f2.outcome == FillOutcome::EXPANDED_SECTOR);
    CHECK(f2.tag_way == f0.tag_way);
    CHECK(stlb.lookup(vpn2, 0, 6).ppn == 0xBBBB);

    // Duplicate fill avoided
    CHECK(stlb.fill(vpn2, 0xBBBB, 0, RefillSource::L2, 7).outcome == FillOutcome::DUPLICATE_AVOIDED);
    CHECK(stlb.stats().duplicate_fill_avoided == 1);

    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_02_lookup_and_expansion" << std::endl;
}

// Test 3: Disjoint-offset sharing across N=6 tags with K=3 ways/column (zero conflicts!)
void test_03_disjoint_offset_sharing() {
    SeznecSTLBConfig cfg;
    cfg.num_tag_ways = 6;
    cfg.data_ways_per_offset = 3;
    cfg.sector_width = 4;
    cfg.initial_insertion_width = 1;
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    const size_t s = 10;
    // 3 sectors at offset 0 + 3 sectors at offset 1 = 6 distinct sectors, ZERO evictions!
    for (uint64_t i = 0; i < 3; ++i) {
        stlb.fill(stlb.compose_vpn(100 + i, s, 0), 0x1000 + i, 0, RefillSource::L2, 1 + i);
        stlb.fill(stlb.compose_vpn(200 + i, s, 1), 0x2000 + i, 0, RefillSource::L2, 10 + i);
    }
    CHECK(stlb.stats().tag_evictions == 0);
    CHECK(stlb.stats().data_column_evictions == 0);
    for (uint64_t i = 0; i < 3; ++i) {
        CHECK(stlb.lookup(stlb.compose_vpn(100 + i, s, 0), 0, 20 + i).result == LookupResult::PTE_HIT);
        CHECK(stlb.lookup(stlb.compose_vpn(200 + i, s, 1), 0, 30 + i).result == LookupResult::PTE_HIT);
    }
    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_03_disjoint_offset_sharing" << std::endl;
}

// Test 4: Column overflow when other columns are empty + orphan tag reclamation
void test_04_column_fragmentation_and_tag_reclaim() {
    SeznecSTLBConfig cfg;
    cfg.num_tag_ways = 6;
    cfg.data_ways_per_offset = 3;
    cfg.sector_width = 4;
    cfg.initial_insertion_width = 1;
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    const size_t s = 2;
    // Fill 3 sectors all using offset 0 -> column 0 is full (3/3), columns 1..3 are empty (0/9), tags 3/6.
    for (uint64_t i = 0; i < 3; ++i) {
        stlb.fill(stlb.compose_vpn(10 + i, s, 0), 0x3000 + i, 0, RefillSource::L2, 1 + i);
    }
    // 4th sector at offset 0: tag is free, BUT column 0 overflows even though columns 1..3 are free!
    // Victim in column 0 is sector 10 (offset 0), which was sector 10's ONLY PTE -> tag 10 reclaimed!
    const SeznecFillResult f4 = stlb.fill(stlb.compose_vpn(13, s, 0), 0x3003, 0, RefillSource::L2, 10);
    CHECK(f4.tag_evictions == 0);
    CHECK(f4.data_column_evictions == 1);
    CHECK(stlb.stats().column_conflict_with_other_col_free == 1);
    CHECK(stlb.stats().tag_invalidations_due_to_last_pte_eviction == 1);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(10, s, 0)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(13, s, 0)).result == LookupResult::PTE_HIT);

    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_04_column_fragmentation_and_tag_reclaim" << std::endl;
}

// Test 5: Tag Directory eviction with multi-column back-invalidation
void test_05_tag_eviction_and_back_invalidation() {
    SeznecSTLBConfig cfg;
    cfg.num_tag_ways = 2; // Tight tags to trigger immediate tag eviction
    cfg.data_ways_per_offset = 3;
    cfg.sector_width = 4;
    cfg.initial_insertion_width = 1;
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    const size_t s = 4;
    // Sector 50 installs 3 offsets (0, 1, 2)
    stlb.fill(stlb.compose_vpn(50, s, 0), 0x500, 0, RefillSource::L2, 1);
    stlb.fill(stlb.compose_vpn(50, s, 1), 0x501, 0, RefillSource::L2, 2);
    stlb.fill(stlb.compose_vpn(50, s, 2), 0x502, 0, RefillSource::L2, 3);
    // Sector 51 installs 1 offset (3) -> now 2/2 tags occupied, sector 50 is LRU tag.
    stlb.fill(stlb.compose_vpn(51, s, 3), 0x513, 0, RefillSource::LLC, 4);

    // Sector 52 arrives -> evicts LRU tag (sector 50) and MUST back-invalidate all 3 PTEs of sector 50!
    const SeznecFillResult f52 = stlb.fill(stlb.compose_vpn(52, s, 0), 0x520, 0, RefillSource::DRAM, 5);
    CHECK(f52.tag_evictions == 1);
    CHECK(f52.back_invalidated_ptes == 3);
    CHECK(stlb.stats().tag_evictions == 1);
    CHECK(stlb.stats().back_invalidated_ptes == 3);
    CHECK(stlb.stats().tag_eviction_width_histogram[3] == 1);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(50, s, 0)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(50, s, 1)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(50, s, 2)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(51, s, 3)).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(stlb.compose_vpn(52, s, 0)).result == LookupResult::PTE_HIT);

    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_05_tag_eviction_and_back_invalidation" << std::endl;
}

// Test 6: Prefilling (init=2), direct speculative pollution, and reset_stats()
void test_06_prefill_pollution_and_reset() {
    SeznecSTLBConfig cfg;
    cfg.num_sets = 4;
    cfg.num_tag_ways = 6;
    cfg.data_ways_per_offset = 2; // Column overflows on 3rd sector
    cfg.sector_width = 4;
    cfg.initial_insertion_width = 2;
    cfg.spec_insert_policy = SpeculativeInsertPolicy::LRU_PRIORITY;
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    MockPageTable pt;
    const size_t s = 1;
    pt.map_sector(stlb, 10, s, {0, 1}, 0x1000);
    pt.map_sector(stlb, 11, s, {0, 1}, 0x1100);
    pt.map_sector(stlb, 12, s, {0, 1}, 0x1200);

    stlb.fill(stlb.compose_vpn(10, s, 0), 0x1000, 0, RefillSource::L2, 1, pt.callback());
    // Hit speculative neighbor (sector 10, offset 1)
    CHECK(stlb.lookup(stlb.compose_vpn(10, s, 1), 0, 2).result == LookupResult::PTE_HIT);
    CHECK(stlb.stats().spec_ptes_inserted == 1);
    CHECK(stlb.stats().spec_ptes_hit == 1);

    stlb.fill(stlb.compose_vpn(11, s, 0), 0x1100, 0, RefillSource::L2, 3, pt.callback());
    // Sector 12 demands offset 0 (evicts sector 10 offset 0) and spec-fills offset 1 (evicts victim in col 1!)
    // In column 1, sector 11 offset 1 was spec-inserted with BELOW_DEMAND (older than sector 10 offset 1's hit at seq),
    // so sector 11 offset 1 is evicted unused AND recorded as a spec_displaced_pte!
    stlb.fill(stlb.compose_vpn(12, s, 0), 0x1200, 0, RefillSource::L2, 4, pt.callback());
    CHECK(stlb.stats().spec_ptes_inserted == 3);
    CHECK(stlb.stats().spec_displaced_ptes == 1);
    CHECK(stlb.stats().spec_ptes_evicted_unused == 1);

    // Demand lookup on the displaced VPN (sector 11, offset 1) -> direct_pollution_misses == 1!
    CHECK(stlb.lookup(stlb.compose_vpn(11, s, 1), 0, 5).result == LookupResult::SECTOR_HIT_PTE_MISS);
    CHECK(stlb.stats().direct_pollution_misses == 1);

    // Reset stats preserves warm state but clears ROI counters & warm spec flags
    stlb.reset_stats(100);
    CHECK(stlb.stats().spec_ptes_inserted == 0);
    CHECK(stlb.lookup(stlb.compose_vpn(12, s, 1), 0, 101).result == LookupResult::PTE_HIT);
    CHECK(stlb.stats().spec_ptes_hit == 0);

    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_06_prefill_pollution_and_reset" << std::endl;
}

// Test 7: ASID separation and invalidation
void test_07_asid_isolation() {
    SeznecSTLBConfig cfg;
    cfg.use_asid = true;
    cfg.asid_bits = 9;
    cfg.initial_insertion_width = 1;
    cfg.enable_debug_validation = true;
    SeznecDecoupledSTLB stlb(cfg);

    const uint64_t vpn = stlb.compose_vpn(99, 7, 2);
    stlb.fill(vpn, 0xA1, 1, RefillSource::L2, 1);
    stlb.fill(vpn, 0xA2, 2, RefillSource::L2, 2);

    CHECK(stlb.lookup(vpn, 1, 3).ppn == 0xA1);
    CHECK(stlb.lookup(vpn, 2, 4).ppn == 0xA2);
    CHECK(stlb.invalidate_asid(1, 5) == 1);
    CHECK(stlb.lookup(vpn, 1, 6).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.lookup(vpn, 2, 7).ppn == 0xA2);

    verify_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_07_asid_isolation" << std::endl;
}

// Test 8: All 4 (Tag, Data) replacement combos (LRU/RRIP x LRU/RRIP) randomized stress
void test_08_all_four_repl_combos_stress() {
    const std::vector<std::pair<ReplPolicy, ReplPolicy>> combos = {
        {ReplPolicy::LRU,  ReplPolicy::LRU},
        {ReplPolicy::LRU,  ReplPolicy::RRIP},
        {ReplPolicy::RRIP, ReplPolicy::LRU},
        {ReplPolicy::RRIP, ReplPolicy::RRIP},
    };

    for (size_t idx = 0; idx < combos.size(); ++idx) {
        for (uint32_t init_w : {1u, 2u, 4u}) {
            SeznecSTLBConfig cfg;
            cfg.num_sets = 4;
            cfg.num_tag_ways = 4;
            cfg.data_ways_per_offset = 2;
            cfg.sector_width = 4;
            cfg.initial_insertion_width = init_w;
            cfg.tag_replacement = combos[idx].first;
            cfg.data_replacement = combos[idx].second;
            cfg.rrip_bits = 2;
            cfg.enable_debug_validation = true;

            SeznecDecoupledSTLB stlb(cfg);
            std::mt19937_64 rng(0x5E2EC000ULL + idx * 10 + init_w);
            std::unordered_map<uint64_t, uint64_t> pt;
            for (uint64_t v = 0; v < 160; ++v) {
                if ((rng() % 10) < 7) pt[v] = 0x900000ULL + v;
            }

            for (uint64_t step = 1; step <= 2000; ++step) {
                const uint64_t vpn = rng() % 160;
                if ((rng() % 50) == 0) {
                    stlb.invalidate_vpn(vpn, 0, step);
                    continue;
                }
                const SeznecLookupResponse r = stlb.lookup(vpn, 0, step);
                if (r.result == LookupResult::PTE_HIT) {
                    CHECK(r.ppn == 0x900000ULL + vpn);
                } else {
                    pt[vpn] = 0x900000ULL + vpn;
                    NeighborLookupFn cb = [&](uint64_t nv, uint64_t *out) -> bool {
                        auto it = pt.find(nv);
                        if (it == pt.end()) return false;
                        *out = it->second;
                        return true;
                    };
                    const SeznecFillResult fr = stlb.fill(vpn, pt[vpn], 0, RefillSource::L2, step, cb);
                    CHECK(fr.outcome != FillOutcome::ALLOCATION_FAILED);
                    CHECK(stlb.probe_readonly(vpn, 0).ppn == pt[vpn]);
                }
            }

            CHECK(stlb.stats().tag_evictions > 0);
            CHECK(stlb.stats().data_column_evictions > 0);
            verify_identities(stlb);
            stlb.validate_all();
        }
    }
    std::cout << "[PASS] test_08_all_four_repl_combos_stress (4 policy combos x 3 init widths)" << std::endl;
}

} // namespace

int main() {
    std::cout << "=== Running Seznec (N, P)-Decoupled Sectored STLB Unit Tests ===" << std::endl;
    test_01_storage_and_decomposition();
    test_02_lookup_and_expansion();
    test_03_disjoint_offset_sharing();
    test_04_column_fragmentation_and_tag_reclaim();
    test_05_tag_eviction_and_back_invalidation();
    test_06_prefill_pollution_and_reset();
    test_07_asid_isolation();
    test_08_all_four_repl_combos_stress();
    std::cout << "=== ALL 8 SEZNEC UNIT TESTS PASSED ===" << std::endl;
    return 0;
}
