// =============================================================================
// SAFAR — Decoupled Variable-Width Sectored STLB
// File: tests/test_decoupled_stlb.cc
//
// Deterministic standalone unit test suite verifying all 18 mandatory scenarios
// plus the explicit 6-tag / 12-aux replacement test (Section 18) and exact
// hardware storage accounting (Section 16).
//
// Build & Run:
//   make -C ChampSim-SC test-decoupled-stlb
// =============================================================================

#include "decoupled_stlb.h"

#include <cassert>
#include <cmath>
#include <iostream>
#include <map>
#include <random>
#include <unordered_map>
#include <vector>

using namespace safar;

namespace {

/// Helper macro for clear test failure diagnostics.
#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " (" << __func__              \
                      << "): condition failed: " #cond << std::endl;                               \
            std::abort();                                                                          \
        }                                                                                          \
    } while (0)

/// Build a canonical VPN from (sector_tag, set_index, sector_offset) using `stlb`.
uint64_t make_vpn(const DecoupledSTLB &stlb, uint64_t tag, uint32_t set, uint8_t off) {
    return stlb.compose_vpn(tag, set, off);
}

/// Helper: deterministic mock page table mapping VPN -> PPN (only returns true if present).
struct MockPageTable {
    std::unordered_map<uint64_t, uint64_t> entries;

    void map_vpn(uint64_t vpn, uint64_t ppn) { entries[vpn] = ppn; }

    void map_sector(const DecoupledSTLB &stlb, uint64_t tag, uint32_t set,
                    const std::vector<uint8_t> &offsets, uint64_t ppn_base) {
        for (uint8_t off : offsets) {
            map_vpn(make_vpn(stlb, tag, set, off), ppn_base + off);
        }
    }

    NeighborLookupFn callback() const {
        return [this](uint64_t vpn, uint64_t *out_ppn) -> bool {
            auto it = entries.find(vpn);
            if (it == entries.end()) return false;
            *out_ppn = it->second;
            return true;
        };
    }
};

/// Verify the lookup counter identities from Section 14.
void verify_lookup_identities(const DecoupledSTLB &stlb) {
    const auto &st = stlb.stats();
    CHECK(st.stlb_accesses == st.stlb_pte_hits + st.stlb_sector_hit_pte_misses + st.stlb_sector_misses);
    CHECK(st.stlb_sector_hits == st.stlb_pte_hits + st.stlb_sector_hit_pte_misses);
    CHECK(st.stlb_total_misses == st.stlb_sector_hit_pte_misses + st.stlb_sector_misses);
}

// =============================================================================
// Test 0: Default Hardware Storage Calculation (Section 16) & Address Decomposition
// =============================================================================
void test_00_storage_and_decomposition() {
    DecoupledSTLBConfig cfg; // Default: 128 sets, 6 tag ways, 12 data ways, W=4, 36-bit VPN, 8B PTE
    DecoupledSTLB stlb(cfg);

    const HardwareStorageBreakdown hw = stlb.compute_hardware_storage();
    CHECK(hw.offset_bits == 2);
    CHECK(hw.set_index_bits == 7);
    CHECK(hw.sector_tag_bits == 27);
    CHECK(hw.tag_directory_bits == 30720ULL);
    CHECK(hw.aux_directory_bits == 4608ULL);
    CHECK(hw.data_array_bits == 98304ULL);
    CHECK(hw.total_raw_bits == 133632ULL);
    CHECK(std::fabs(hw.total_raw_bytes() - 16704.0) < 1e-9);
    CHECK(std::fabs(hw.total_raw_kib() - 16.3125) < 1e-9);

    // Explicit Section 4 decomposition check: offset = vpn & 0x3, set = (vpn >> 2) & 0x7F, tag = vpn >> 9
    const uint64_t vpn = (0x123456ULL << 9) | (0x5AULL << 2) | 0x3ULL;
    const SectorAddress addr = stlb.decompose_address(vpn);
    CHECK(addr.sector_offset == 3);
    CHECK(addr.set_index == 0x5A);
    CHECK(addr.sector_tag == 0x123456ULL);
    CHECK(stlb.compose_vpn(addr.sector_tag, addr.set_index, addr.sector_offset) == vpn);
    std::cout << "[PASS] test_00_storage_and_decomposition" << std::endl;
}

// =============================================================================
// Test 1: Cold sector miss
// =============================================================================
void test_01_cold_sector_miss() {
    DecoupledSTLB stlb;
    const uint64_t vpn = make_vpn(stlb, 0x100, 5, 1);
    const LookupResponse r = stlb.lookup(vpn, 0, 10);
    CHECK(r.result == LookupResult::SECTOR_MISS);
    CHECK(r.tag_way == INVALID_WAY);
    CHECK(r.data_way == INVALID_WAY);
    CHECK(stlb.stats().stlb_accesses == 1);
    CHECK(stlb.stats().stlb_sector_misses == 1);
    CHECK(stlb.stats().stlb_total_misses == 1);
    verify_lookup_identities(stlb);
    stlb.validate_all();
    std::cout << "[PASS] test_01_cold_sector_miss" << std::endl;
}

// =============================================================================
// Test 2: PTE hit
// =============================================================================
void test_02_pte_hit() {
    DecoupledSTLB stlb;
    MockPageTable pt;
    pt.map_sector(stlb, 0x200, 7, {0, 1}, 0xA000);

    const uint64_t vpn0 = make_vpn(stlb, 0x200, 7, 0);
    const uint64_t vpn1 = make_vpn(stlb, 0x200, 7, 1);

    const FillResult fr = stlb.fill(vpn0, 0xA000, 0, RefillSource::L2, 100, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(fr.actual_width == 2);

    const LookupResponse h0 = stlb.lookup(vpn0, 0, 105);
    CHECK(h0.result == LookupResult::PTE_HIT);
    CHECK(h0.ppn == 0xA000);

    const LookupResponse h1 = stlb.lookup(vpn1, 0, 110);
    CHECK(h1.result == LookupResult::PTE_HIT);
    CHECK(h1.ppn == 0xA001);

    CHECK(stlb.stats().stlb_pte_hits == 2);
    verify_lookup_identities(stlb);
    stlb.validate_set(7);
    std::cout << "[PASS] test_02_pte_hit" << std::endl;
}

// =============================================================================
// Test 3: Sector hit with missing PTE offset (must NOT report PTE hit)
// =============================================================================
void test_03_sector_hit_pte_miss() {
    DecoupledSTLB stlb;
    MockPageTable pt;
    pt.map_sector(stlb, 0x300, 3, {0, 1}, 0xB000);

    stlb.fill(make_vpn(stlb, 0x300, 3, 0), 0xB000, 0, RefillSource::LLC, 10, pt.callback());

    const LookupResponse m = stlb.lookup(make_vpn(stlb, 0x300, 3, 3), 0, 20);
    CHECK(m.result == LookupResult::SECTOR_HIT_PTE_MISS);
    CHECK(m.tag_way != INVALID_WAY);
    CHECK(m.data_way == INVALID_WAY);
    CHECK(stlb.stats().stlb_sector_hits == 1);
    CHECK(stlb.stats().stlb_sector_hit_pte_misses == 1);
    CHECK(stlb.stats().stlb_pte_hits == 0);
    CHECK(stlb.stats().stlb_total_misses == 1);
    verify_lookup_identities(stlb);
    stlb.validate_set(3);
    std::cout << "[PASS] test_03_sector_hit_pte_miss" << std::endl;
}

// =============================================================================
// Test 4: Noncontiguous auxiliary allocation
// =============================================================================
void test_04_noncontiguous_aux_allocation() {
    DecoupledSTLBConfig cfg;
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 0;

    // Install Sector A (slots 0,1), Sector B (slots 2,3), Sector C (slots 4,5)
    pt.map_sector(stlb, 1, s, {0, 1}, 0x100);
    pt.map_sector(stlb, 2, s, {0, 1}, 0x200);
    pt.map_sector(stlb, 3, s, {0, 1}, 0x300);
    stlb.fill(make_vpn(stlb, 1, s, 0), 0x100, 0, RefillSource::L2, 1, pt.callback());
    stlb.fill(make_vpn(stlb, 2, s, 0), 0x200, 0, RefillSource::L2, 2, pt.callback());
    stlb.fill(make_vpn(stlb, 3, s, 0), 0x300, 0, RefillSource::L2, 3, pt.callback());

    // Invalidate one PTE from Sector A (frees slot 0) and one from Sector C (frees slot 4)
    CHECK(stlb.invalidate_vpn(make_vpn(stlb, 1, s, 0), 0, 4));
    CHECK(stlb.invalidate_vpn(make_vpn(stlb, 3, s, 0), 0, 5));

    // Install Sector D (width 2): must allocate noncontiguous slots {0, 4}!
    pt.map_sector(stlb, 4, s, {2, 3}, 0x400);
    const FillResult fr = stlb.fill(make_vpn(stlb, 4, s, 2), 0x402, 0, RefillSource::DRAM, 6, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    const OwnershipBitmap bmp = stlb.get_set(s).tags[fr.tag_way].ownership_bitmap;
    CHECK(bmp.test(0) && bmp.test(4) && bmp.count() == 2);

    // Lookup both noncontiguous offsets of Sector D
    CHECK(stlb.lookup(make_vpn(stlb, 4, s, 2), 0, 7).ppn == 0x402);
    CHECK(stlb.lookup(make_vpn(stlb, 4, s, 3), 0, 8).ppn == 0x403);
    stlb.validate_set(s);
    std::cout << "[PASS] test_04_noncontiguous_aux_allocation" << std::endl;
}

// =============================================================================
// Test 5: Sector expansion from 2 to 4 PTEs
// =============================================================================
void test_05_sector_expansion_2_to_4() {
    DecoupledSTLBConfig cfg;
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 12;
    pt.map_sector(stlb, 0x55, s, {0, 1, 2, 3}, 0x5000);

    // Initial insert of offset 0 -> installs {0, 1}
    const FillResult f0 = stlb.fill(make_vpn(stlb, 0x55, s, 0), 0x5000, 0, RefillSource::L2, 10, pt.callback());
    CHECK(f0.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(f0.actual_width == 2);

    // Expand with offset 2 -> width becomes 3
    CHECK(stlb.lookup(make_vpn(stlb, 0x55, s, 2), 0, 11).result == LookupResult::SECTOR_HIT_PTE_MISS);
    const FillResult f2 = stlb.fill(make_vpn(stlb, 0x55, s, 2), 0x5002, 0, RefillSource::L2, 12, pt.callback());
    CHECK(f2.outcome == FillOutcome::EXPANDED_SECTOR);
    CHECK(f2.tag_way == f0.tag_way);
    CHECK(stlb.get_set(s).tags[f0.tag_way].ownership_bitmap.count() == 3);

    // Expand with offset 3 -> width becomes 4
    CHECK(stlb.lookup(make_vpn(stlb, 0x55, s, 3), 0, 13).result == LookupResult::SECTOR_HIT_PTE_MISS);
    const FillResult f3 = stlb.fill(make_vpn(stlb, 0x55, s, 3), 0x5003, 0, RefillSource::L2, 14, pt.callback());
    CHECK(f3.outcome == FillOutcome::EXPANDED_SECTOR);
    CHECK(f3.tag_way == f0.tag_way);
    CHECK(stlb.get_set(s).tags[f0.tag_way].ownership_bitmap.count() == 4);

    // All 4 offsets now hit with exact PPNs
    for (uint8_t off = 0; off < 4; ++off) {
        const LookupResponse h = stlb.lookup(make_vpn(stlb, 0x55, s, off), 0, 20 + off);
        CHECK(h.result == LookupResult::PTE_HIT);
        CHECK(h.ppn == 0x5000ULL + off);
    }
    CHECK(stlb.stats().sector_insertions == 1);
    CHECK(stlb.stats().sector_expansions == 2);
    verify_lookup_identities(stlb);
    stlb.validate_set(s);
    std::cout << "[PASS] test_05_sector_expansion_2_to_4" << std::endl;
}

// =============================================================================
// Tests 6, 7, 13 + Explicit Section 18 Replacement Scenario:
//   T0 owns A0, A1, A2
//   T1 owns A3, A4
//   T2 owns A5, A6
//   T3 owns A7, A8
//   T4 owns A9, A10
//   T5 owns A11
//   Evict A0  -> T0 remains valid, owns {A1, A2}, A0 free, no tag released.
//   Evict A11 -> T5 becomes invalid, A11 free, one tag slot released.
// =============================================================================
void test_06_07_13_explicit_section18_replacement() {
    DecoupledSTLBConfig cfg; // 128 sets, 6 tag ways, 12 data ways, W=4
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 1;

    // Build exact layout:
    //   T0 (tag 10): A0, A1 (initial 2), then expanded with A2 -> owns {0, 1, 2}
    pt.map_sector(stlb, 10, s, {0, 1, 2}, 0x1000);
    const FillResult r0 = stlb.fill(make_vpn(stlb, 10, s, 0), 0x1000, 0, RefillSource::L2, 1, pt.callback());
    CHECK(r0.tag_way == 0);
    stlb.fill(make_vpn(stlb, 10, s, 2), 0x1002, 0, RefillSource::L2, 2, pt.callback());

    //   T1 (tag 11): owns {3, 4}
    pt.map_sector(stlb, 11, s, {0, 1}, 0x1100);
    const FillResult r1 = stlb.fill(make_vpn(stlb, 11, s, 0), 0x1100, 0, RefillSource::L2, 3, pt.callback());
    CHECK(r1.tag_way == 1);

    //   T2 (tag 12): owns {5, 6}
    pt.map_sector(stlb, 12, s, {0, 1}, 0x1200);
    const FillResult r2 = stlb.fill(make_vpn(stlb, 12, s, 0), 0x1200, 0, RefillSource::L2, 4, pt.callback());
    CHECK(r2.tag_way == 2);

    //   T3 (tag 13): owns {7, 8}
    pt.map_sector(stlb, 13, s, {0, 1}, 0x1300);
    const FillResult r3 = stlb.fill(make_vpn(stlb, 13, s, 0), 0x1300, 0, RefillSource::L2, 5, pt.callback());
    CHECK(r3.tag_way == 3);

    //   T4 (tag 14): owns {9, 10}
    pt.map_sector(stlb, 14, s, {0, 1}, 0x1400);
    const FillResult r4 = stlb.fill(make_vpn(stlb, 14, s, 0), 0x1400, 0, RefillSource::L2, 6, pt.callback());
    CHECK(r4.tag_way == 4);

    //   T5 (tag 15): only offset 0 allocated (partial fill) -> owns {11}
    pt.map_sector(stlb, 15, s, {0}, 0x1500);
    const FillResult r5 = stlb.fill(make_vpn(stlb, 15, s, 0), 0x1500, 0, RefillSource::DRAM, 7, pt.callback());
    CHECK(r5.tag_way == 5);
    CHECK(r5.partial_fill);

    // Verify exact Section 18 starting layout & reverse ownership lookup (Test 13)
    const auto &st = stlb.get_set(s);
    CHECK(st.tags[0].ownership_bitmap.to_u64() == ((1ULL << 0) | (1ULL << 1) | (1ULL << 2)));
    CHECK(st.tags[1].ownership_bitmap.to_u64() == ((1ULL << 3) | (1ULL << 4)));
    CHECK(st.tags[2].ownership_bitmap.to_u64() == ((1ULL << 5) | (1ULL << 6)));
    CHECK(st.tags[3].ownership_bitmap.to_u64() == ((1ULL << 7) | (1ULL << 8)));
    CHECK(st.tags[4].ownership_bitmap.to_u64() == ((1ULL << 9) | (1ULL << 10)));
    CHECK(st.tags[5].ownership_bitmap.to_u64() == (1ULL << 11));

    CHECK(stlb.find_owner(s, 0)  == 0);
    CHECK(stlb.find_owner(s, 1)  == 0);
    CHECK(stlb.find_owner(s, 2)  == 0);
    CHECK(stlb.find_owner(s, 3)  == 1);
    CHECK(stlb.find_owner(s, 10) == 4);
    CHECK(stlb.find_owner(s, 11) == 5);
    stlb.validate_set(s);

    // Step A (Test 6): Evict A0 -> T0 remains valid, owns {A1, A2}, A0 free, no tag released.
    stlb.evict_pte(s, 0, 10);
    CHECK(st.tags[0].valid);
    CHECK(st.tags[0].ownership_bitmap.to_u64() == ((1ULL << 1) | (1ULL << 2)));
    CHECK(!st.aux[0].valid);
    CHECK(stlb.stats().sector_invalidations_due_to_last_pte_eviction == 0);
    stlb.validate_set(s);

    // Step B (Test 7): Evict A11 -> T5 becomes invalid, A11 free, one tag slot released.
    stlb.evict_pte(s, 11, 11);
    CHECK(!st.tags[5].valid);
    CHECK(st.tags[5].ownership_bitmap.none());
    CHECK(!st.aux[11].valid);
    CHECK(stlb.stats().sector_invalidations_due_to_last_pte_eviction == 1);
    stlb.validate_set(s);

    std::cout << "[PASS] test_06_07_13_explicit_section18_replacement" << std::endl;
}

// =============================================================================
// Test 8: Tag Directory full while PTE slots remain available (Case 5)
// =============================================================================
void test_08_tag_full_data_available() {
    DecoupledSTLBConfig cfg; // 6 tag ways, 12 data ways
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 2;

    // Install 6 single-PTE sectors (6 tags used, only 6 of 12 aux slots used -> 6 free PTEs!)
    for (uint64_t t = 0; t < 6; ++t) {
        pt.map_sector(stlb, 100 + t, s, {0}, 0x2000 + t * 16);
        stlb.fill(make_vpn(stlb, 100 + t, s, 0), 0x2000 + t * 16, 0, RefillSource::L2, 10 + t, pt.callback());
    }

    // Touch tags 1..5 so tag 0 (sector 100) is strictly Sector-LRU
    for (uint64_t t = 1; t < 6; ++t) {
        CHECK(stlb.lookup(make_vpn(stlb, 100 + t, s, 0), 0, 20 + t).result == LookupResult::PTE_HIT);
    }

    // Insert 7th sector (width 2): Tag full, 6 free PTEs >= 2 -> Case 5 (Sector replacement only!)
    pt.map_sector(stlb, 106, s, {0, 1}, 0x3000);
    const FillResult fr = stlb.fill(make_vpn(stlb, 106, s, 0), 0x3000, 0, RefillSource::LLC, 30, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(fr.sector_evictions == 1);
    CHECK(fr.pte_evictions == 0);
    CHECK(stlb.stats().tag_pressure_events == 1);
    CHECK(stlb.stats().free_pte_slots_at_tag_pressure_sum == 6);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 100, s, 0)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 106, s, 0)).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 106, s, 1)).result == LookupResult::PTE_HIT);
    stlb.validate_set(s);
    std::cout << "[PASS] test_08_tag_full_data_available" << std::endl;
}

// =============================================================================
// Test 9: Data Array full while Tag slots remain available (Case 4 & Case 2)
// =============================================================================
void test_09_data_full_tag_available() {
    DecoupledSTLBConfig cfg; // 6 tag ways, 12 data ways
    cfg.initial_insertion_width = 4;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 4;

    // Fill 3 sectors of 4 PTEs each -> 3 tags used (3 free tags!), all 12 data slots used (0 free PTEs!)
    for (uint64_t t = 0; t < 3; ++t) {
        pt.map_sector(stlb, 200 + t, s, {0, 1, 2, 3}, 0x4000 + t * 16);
        stlb.fill(make_vpn(stlb, 200 + t, s, 0), 0x4000 + t * 16, 0, RefillSource::L2, 10 + t, pt.callback());
    }

    // Insert 4th sector of width 2 -> free tag exists, 0 free PTEs -> Case 4 (2 PTE-level evictions, 0 sector evictions!)
    DecoupledSTLBConfig cfg2 = cfg;
    (void)cfg2;
    pt.map_sector(stlb, 203, s, {0, 1}, 0x5000);
    const FillResult fr = stlb.fill(make_vpn(stlb, 203, s, 0), 0x5000, 0, RefillSource::DRAM, 20, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(fr.actual_width == 2);
    CHECK(fr.sector_evictions == 0);
    CHECK(fr.pte_evictions == 2);
    CHECK(stlb.stats().data_pressure_events == 1);
    CHECK(stlb.stats().free_tag_slots_at_data_pressure_sum == 3);
    CHECK(stlb.stats().sector_level_evictions == 0);
    stlb.validate_set(s);
    std::cout << "[PASS] test_09_data_full_tag_available" << std::endl;
}

// =============================================================================
// Tests 10, 11: Both directories full; Sector eviction releases sufficient PTE slots
// =============================================================================
void test_10_11_both_full_sector_eviction_sufficient() {
    DecoupledSTLBConfig cfg; // 6 tags, 12 data ways
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 6;

    // Install 6 sectors x 2 PTEs each -> 6/6 tags full, 12/12 data slots full
    for (uint64_t t = 0; t < 6; ++t) {
        pt.map_sector(stlb, 300 + t, s, {0, 1}, 0x6000 + t * 16);
        stlb.fill(make_vpn(stlb, 300 + t, s, 0), 0x6000 + t * 16, 0, RefillSource::L2, 10 + t, pt.callback());
    }

    // Insert 7th sector of width 2 -> Case 6: evicts LRU sector (frees 2 slots >= 2 needed -> 0 extra PTE evictions!)
    pt.map_sector(stlb, 306, s, {0, 1}, 0x7000);
    const FillResult fr = stlb.fill(make_vpn(stlb, 306, s, 0), 0x7000, 0, RefillSource::LLC, 30, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(fr.sector_evictions == 1);
    CHECK(fr.pte_evictions == 0);
    CHECK(stlb.stats().combined_pressure_events == 1);
    CHECK(stlb.stats().additional_pte_evictions_after_sector_eviction == 0);
    CHECK(stlb.stats().pte_evictions_due_to_sector_replacement == 2);
    CHECK(stlb.stats().pte_level_evictions == 0);
    stlb.validate_set(s);
    std::cout << "[PASS] test_10_11_both_full_sector_eviction_sufficient" << std::endl;
}

// =============================================================================
// Test 12: Both directories full; Sector eviction requires additional PTE replacement
// =============================================================================
void test_12_both_full_sector_eviction_needs_extra_pte() {
    DecoupledSTLBConfig cfg; // 6 tags, 12 data ways
    cfg.initial_insertion_width = 4;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 8;

    // Make T0 hold only 1 PTE (oldest sector), T1..T4 hold 2 PTEs each, T5 hold 3 PTEs -> 1+8+3 = 12 PTEs, 6/6 tags!
    pt.map_sector(stlb, 400, s, {0}, 0x8000);
    stlb.fill(make_vpn(stlb, 400, s, 0), 0x8000, 0, RefillSource::L2, 1, pt.callback());
    for (uint64_t t = 1; t <= 4; ++t) {
        pt.map_sector(stlb, 400 + t, s, {0, 1}, 0x8000 + t * 16);
        stlb.fill(make_vpn(stlb, 400 + t, s, 0), 0x8000 + t * 16, 0, RefillSource::L2, 1 + t, pt.callback());
    }
    pt.map_sector(stlb, 405, s, {0, 1, 2}, 0x8050);
    stlb.fill(make_vpn(stlb, 405, s, 0), 0x8050, 0, RefillSource::L2, 6, pt.callback());

    // Now insert new 4-PTE sector (tag 406):
    //   1. Evicts LRU sector 400 -> frees only 1 PTE slot.
    //   2. Recalculates deficit: 4 - 1 = 3 additional PTE-level evictions required!
    pt.map_sector(stlb, 406, s, {0, 1, 2, 3}, 0x8060);
    const FillResult fr = stlb.fill(make_vpn(stlb, 406, s, 0), 0x8060, 0, RefillSource::DRAM, 10, pt.callback());
    CHECK(fr.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(fr.actual_width == 4);
    CHECK(fr.sector_evictions == 1);
    CHECK(fr.pte_evictions == 3);
    CHECK(stlb.stats().combined_pressure_events == 1);
    CHECK(stlb.stats().additional_pte_evictions_after_sector_eviction == 3);
    CHECK(stlb.stats().pte_evictions_due_to_sector_replacement == 1);
    CHECK(stlb.stats().pte_level_evictions == 3);
    stlb.validate_set(s);
    std::cout << "[PASS] test_12_both_full_sector_eviction_needs_extra_pte" << std::endl;
}

// =============================================================================
// Tests 14 & 15: Duplicate translation fill & Concurrent fills targeting same sector
// =============================================================================
void test_14_15_duplicate_and_concurrent_fills() {
    DecoupledSTLBConfig cfg;
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 9;
    pt.map_sector(stlb, 500, s, {0, 1, 2, 3}, 0x9000);

    // Simulate 3 concurrent misses issued to sector 500 (offsets 0, 1, 2) before any fill completes:
    CHECK(stlb.lookup(make_vpn(stlb, 500, s, 0), 0, 10).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.lookup(make_vpn(stlb, 500, s, 1), 0, 11).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.lookup(make_vpn(stlb, 500, s, 2), 0, 12).result == LookupResult::SECTOR_MISS);
    const uint64_t accesses_before_fills = stlb.stats().stlb_accesses;

    // Fill 1 (offset 0) installs sector 500 with offsets {0, 1}
    const FillResult f0 = stlb.fill(make_vpn(stlb, 500, s, 0), 0x9000, 0, RefillSource::L2, 50, pt.callback());
    CHECK(f0.outcome == FillOutcome::INSERTED_NEW_SECTOR);

    // Fill 2 (offset 1) arrives concurrently -> offset 1 already installed -> DUPLICATE_AVOIDED!
    const FillResult f1 = stlb.fill(make_vpn(stlb, 500, s, 1), 0x9001, 0, RefillSource::L2, 51, pt.callback());
    CHECK(f1.outcome == FillOutcome::DUPLICATE_AVOIDED);

    // Fill 3 (offset 0 again, exact duplicate) -> DUPLICATE_AVOIDED!
    const FillResult f0_dup = stlb.fill(make_vpn(stlb, 500, s, 0), 0x9000, 0, RefillSource::L2, 52, pt.callback());
    CHECK(f0_dup.outcome == FillOutcome::DUPLICATE_AVOIDED);

    // Fill 4 (offset 2) arrives concurrently -> sector already exists -> EXPANDED_SECTOR (no duplicate tag!)
    const FillResult f2 = stlb.fill(make_vpn(stlb, 500, s, 2), 0x9002, 0, RefillSource::L2, 53, pt.callback());
    CHECK(f2.outcome == FillOutcome::EXPANDED_SECTOR);
    CHECK(f2.tag_way == f0.tag_way);

    // Internal fill rechecks must NOT inflate demand lookup stats!
    CHECK(stlb.stats().stlb_accesses == accesses_before_fills);
    CHECK(stlb.stats().duplicate_fill_avoided == 2);
    CHECK(stlb.stats().sector_insertions == 1);
    CHECK(stlb.stats().sector_expansions == 1);
    stlb.validate_set(s);
    std::cout << "[PASS] test_14_15_duplicate_and_concurrent_fills" << std::endl;
}

// =============================================================================
// Test 16: Sector offset boundary conditions (offsets 0..W-1 & cross-sector neighbors)
// =============================================================================
void test_16_sector_offset_boundaries() {
    DecoupledSTLBConfig cfg;
    cfg.num_sets = 128;
    cfg.sector_width = 4;
    cfg.initial_insertion_width = 4;
    DecoupledSTLB stlb(cfg);

    // VPN 3 (offset 3 of set 0, tag 0) and VPN 4 (offset 0 of set 1, tag 0) are in DIFFERENT sectors/sets!
    const SectorAddress a3 = stlb.decompose_address(3);
    const SectorAddress a4 = stlb.decompose_address(4);
    CHECK(a3.sector_offset == 3 && a3.set_index == 0 && a3.sector_tag == 0);
    CHECK(a4.sector_offset == 0 && a4.set_index == 1 && a4.sector_tag == 0);

    // Wrap around set_index = 127 -> 0 increments sector_tag!
    const uint64_t last_vpn_tag0 = (127ULL << 2) | 3ULL;
    const uint64_t first_vpn_tag1 = last_vpn_tag0 + 1ULL;
    const SectorAddress b0 = stlb.decompose_address(last_vpn_tag0);
    const SectorAddress b1 = stlb.decompose_address(first_vpn_tag1);
    CHECK(b0.sector_tag == 0 && b0.set_index == 127 && b0.sector_offset == 3);
    CHECK(b1.sector_tag == 1 && b1.set_index == 0 && b1.sector_offset == 0);

    // Map only offsets 0 and 3 of sector (tag=0, set=0) and offset 0 of next sector (vpn=4)
    MockPageTable pt;
    pt.map_vpn(0, 0x100);
    pt.map_vpn(3, 0x103);
    pt.map_vpn(4, 0x104); // Must NOT be pulled into sector 0!

    const FillResult fr = stlb.fill(3, 0x103, 0, RefillSource::L2, 10, pt.callback());
    CHECK(fr.actual_width == 2); // Only VPN 3 and VPN 0 (within sector 0)
    CHECK(fr.partial_fill);
    CHECK(stlb.probe_readonly(0).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(3).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(1).result == LookupResult::SECTOR_HIT_PTE_MISS);
    CHECK(stlb.probe_readonly(4).result == LookupResult::SECTOR_MISS);
    stlb.validate_all();
    std::cout << "[PASS] test_16_sector_offset_boundaries" << std::endl;
}

// =============================================================================
// Test 17: Address-space separation (ASID/PCID) and invalidation
// =============================================================================
void test_17_asid_separation_and_invalidation() {
    DecoupledSTLBConfig cfg;
    cfg.use_asid = true;
    cfg.asid_bits = 9;
    cfg.initial_insertion_width = 2;
    DecoupledSTLB stlb(cfg);

    const uint64_t vpn0 = make_vpn(stlb, 0x42, 10, 0);
    const uint64_t vpn1 = make_vpn(stlb, 0x42, 10, 1);

    MockPageTable pt_asid1, pt_asid2;
    pt_asid1.map_vpn(vpn0, 0x1110);
    pt_asid1.map_vpn(vpn1, 0x1111);
    pt_asid2.map_vpn(vpn0, 0x2220);
    pt_asid2.map_vpn(vpn1, 0x2221);

    // Same VPN in ASID 1 and ASID 2 must coexist as distinct sectors in the same set!
    const FillResult f1 = stlb.fill(vpn0, 0x1110, /*asid=*/1, RefillSource::L2, 10, pt_asid1.callback());
    const FillResult f2 = stlb.fill(vpn0, 0x2220, /*asid=*/2, RefillSource::L2, 11, pt_asid2.callback());
    CHECK(f1.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(f2.outcome == FillOutcome::INSERTED_NEW_SECTOR);
    CHECK(f1.tag_way != f2.tag_way);

    // Lookup returns distinct translations per ASID, and misses on ASID 3
    CHECK(stlb.lookup(vpn0, 1, 12).ppn == 0x1110);
    CHECK(stlb.lookup(vpn1, 2, 13).ppn == 0x2221);
    CHECK(stlb.lookup(vpn0, 3, 14).result == LookupResult::SECTOR_MISS);

    // Invalidate ASID 1 -> only ASID 1 flushed; ASID 2 still hits
    CHECK(stlb.invalidate_asid(1, 20) == 1);
    CHECK(stlb.probe_readonly(vpn0, 1).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(vpn0, 2).result == LookupResult::PTE_HIT);

    // Check ASID hardware storage reported separately
    const HardwareStorageBreakdown hw = stlb.compute_hardware_storage();
    CHECK(hw.asid_meta_bits == static_cast<uint64_t>(cfg.num_sets) * cfg.num_tag_ways * 9ULL);
    stlb.validate_all();
    std::cout << "[PASS] test_17_asid_separation_and_invalidation" << std::endl;
}

// =============================================================================
// Test 18: Randomized insertion, expansion, invalidation, & eviction stress test
//          with 12-invariant validation after every single operation
// =============================================================================
void test_18_randomized_stress_with_invariants() {
    const std::vector<uint32_t> tag_way_configs = {3, 4, 6, 8, 12};
    const std::vector<uint32_t> init_widths     = {2, 3, 4};

    for (uint32_t tw : tag_way_configs) {
        for (uint32_t iw : init_widths) {
            DecoupledSTLBConfig cfg;
            cfg.num_sets                = 4; // Small set count concentrates pressure intensely
            cfg.num_tag_ways            = tw;
            cfg.num_data_ways           = 12;
            cfg.sector_width            = 4;
            cfg.initial_insertion_width = iw;
            cfg.use_asid                = true;
            cfg.asid_bits               = 4;
            cfg.enable_debug_validation = true; // Validates all 12 invariants on EVERY fill/inval

            DecoupledSTLB stlb(cfg);
            std::mt19937_64 rng(0x5AF40000ULL + tw * 100 + iw);

            // Create a sparse page table over 128 VPNs x 2 ASIDs (~70% populated)
            std::map<std::pair<uint16_t, uint64_t>, uint64_t> pt;
            for (uint16_t asid = 0; asid < 2; ++asid) {
                for (uint64_t vpn = 0; vpn < 128; ++vpn) {
                    if ((rng() % 10) < 7) {
                        pt[{asid, vpn}] = (static_cast<uint64_t>(asid) << 32) | (0x100000ULL + vpn);
                    }
                }
            }

            for (uint64_t step = 1; step <= 2000; ++step) {
                const uint16_t asid = static_cast<uint16_t>(rng() % 2);
                const uint64_t vpn  = rng() % 128;
                const uint64_t op   = rng() % 100;

                if (op < 5) {
                    // Random single-VPN invalidation
                    stlb.invalidate_vpn(vpn, asid, step);
                } else if (op == 5) {
                    // Random ASID flush
                    stlb.invalidate_asid(asid, step);
                } else {
                    const LookupResponse resp = stlb.lookup(vpn, asid, step);
                    if (resp.result == LookupResult::PTE_HIT) {
                        const uint64_t expected = (static_cast<uint64_t>(asid) << 32) | (0x100000ULL + vpn);
                        CHECK(resp.ppn == expected);
                    } else {
                        // Ensure demanded VPN is mapped in PT and fill
                        const uint64_t ppn = (static_cast<uint64_t>(asid) << 32) | (0x100000ULL + vpn);
                        pt[{asid, vpn}] = ppn;
                        const RefillSource src = static_cast<RefillSource>(1 + (rng() % 3));
                        NeighborLookupFn cb = [&](uint64_t nvpn, uint64_t *out_ppn) -> bool {
                            auto it = pt.find({asid, nvpn});
                            if (it == pt.end()) return false;
                            *out_ppn = it->second;
                            return true;
                        };
                        const FillResult fr = stlb.fill(vpn, ppn, asid, src, step, cb);
                        CHECK(fr.outcome != FillOutcome::ALLOCATION_FAILED);
                        // Demanded VPN must now be resident!
                        const LookupResponse check = stlb.probe_readonly(vpn, asid);
                        CHECK(check.result == LookupResult::PTE_HIT);
                        CHECK(check.ppn == ppn);
                    }
                }
            }

            verify_lookup_identities(stlb);
            stlb.validate_all();
            stlb.flush_all(3000);
            stlb.validate_all();
        }
    }
    std::cout << "[PASS] test_18_randomized_stress_with_invariants (15 configs x 2000 ops)" << std::endl;
}

// =============================================================================
// Test 19: Aux/PTE-level SRRIP (2-bit) insertion, hit promotion, & aging
// =============================================================================
void test_19_aux_rrip_behavior() {
    DecoupledSTLBConfig cfg;
    cfg.num_sets                = 4;
    cfg.num_tag_ways            = 6;
    cfg.num_data_ways           = 4; // Small data pool to exercise PTE SRRIP cleanly
    cfg.sector_width            = 4;
    cfg.initial_insertion_width = 2;
    cfg.sector_replacement      = SectorReplacementPolicy::SECTOR_LRU;
    cfg.pte_replacement         = PTEReplacementPolicy::RRIP;
    cfg.rrip_bits               = 2; // RRPV in [0..3], demand insert = 2, spec = 3
    cfg.spec_insert_policy      = SpeculativeInsertPolicy::BELOW_DEMAND;

    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 0;

    // Install Sector 1 (offsets 0 demand -> rrpv=2, 1 spec -> rrpv=3) and
    // Sector 2 (offsets 0 demand -> rrpv=2, 1 spec -> rrpv=3). Data ways [0..3] full.
    pt.map_sector(stlb, 1, s, {0, 1}, 0x1000);
    pt.map_sector(stlb, 2, s, {0, 1}, 0x2000);
    stlb.fill(make_vpn(stlb, 1, s, 0), 0x1000, 0, RefillSource::L2, 1, pt.callback());
    stlb.fill(make_vpn(stlb, 2, s, 0), 0x2000, 0, RefillSource::L2, 2, pt.callback());

    const auto &st = stlb.get_set(s);
    CHECK(st.aux[0].rrpv == 2); // Sector 1 demand
    CHECK(st.aux[1].rrpv == 3); // Sector 1 speculative neighbor
    CHECK(st.aux[2].rrpv == 2); // Sector 2 demand
    CHECK(st.aux[3].rrpv == 3); // Sector 2 speculative neighbor

    // Hit Sector 1 offset 1 (speculative neighbor) -> promotes RRPV from 3 to 0!
    CHECK(stlb.lookup(make_vpn(stlb, 1, s, 1), 0, 3).result == LookupResult::PTE_HIT);
    CHECK(st.aux[1].rrpv == 0);

    // Insert Sector 3 (partial fill: only offset 0 mapped, needed=1):
    //   Must evict aux[3] (RRPV=3, unhit speculative neighbor of Sector 2), NOT aux[0] or aux[1]!
    pt.map_sector(stlb, 3, s, {0}, 0x3000);
    stlb.fill(make_vpn(stlb, 3, s, 0), 0x3000, 0, RefillSource::LLC, 4, pt.callback());
    CHECK(stlb.probe_readonly(make_vpn(stlb, 2, s, 1)).result == LookupResult::SECTOR_HIT_PTE_MISS);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 1, s, 0)).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 1, s, 1)).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 3, s, 0)).result == LookupResult::PTE_HIT);

    // Now aux RRPVs are: aux[0]=2, aux[1]=0, aux[2]=2, aux[3]=2 (none at 3!).
    // Insert Sector 4 (needed=1): SRRIP must age all valid aux by delta=1 -> (3, 1, 3, 3)
    // and evict aux[0] (first way at 3), keeping aux[1] (now aged to 1) alive!
    pt.map_sector(stlb, 4, s, {0}, 0x4000);
    stlb.fill(make_vpn(stlb, 4, s, 0), 0x4000, 0, RefillSource::DRAM, 5, pt.callback());
    CHECK(stlb.probe_readonly(make_vpn(stlb, 1, s, 0)).result == LookupResult::SECTOR_HIT_PTE_MISS);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 1, s, 1)).result == LookupResult::PTE_HIT);
    CHECK(st.aux[1].rrpv == 1);
    stlb.validate_set(s);
    std::cout << "[PASS] test_19_aux_rrip_behavior" << std::endl;
}

// =============================================================================
// Test 20: Tag/Sector-level SRRIP (2-bit) aging, hit preservation & storage bits
// =============================================================================
void test_20_tag_rrip_and_storage() {
    DecoupledSTLBConfig cfg;
    cfg.num_sets                = 128;
    cfg.num_tag_ways            = 6;
    cfg.num_data_ways           = 12;
    cfg.sector_width            = 4;
    cfg.initial_insertion_width = 2;
    cfg.sector_replacement      = SectorReplacementPolicy::SECTOR_RRIP;
    cfg.pte_replacement         = PTEReplacementPolicy::RRIP;
    cfg.rrip_bits               = 2;

    DecoupledSTLB stlb(cfg);

    // Check analytical replacement metadata bits reflect 2-bit RRIP for both tag & aux
    const HardwareStorageBreakdown hw = stlb.compute_hardware_storage();
    CHECK(hw.tag_lru_bits_per_way == 2);
    CHECK(hw.pte_lru_bits_per_way == 2);
    CHECK(hw.replacement_meta_bits == 128ULL * (6ULL * 2ULL + 12ULL * 2ULL)); // 4,608 bits

    MockPageTable pt;
    const uint32_t s = 3;

    // Install 6 single-PTE sectors (fills all 6 tag ways with rrpv=2, 6 free data ways remain)
    for (uint64_t t = 0; t < 6; ++t) {
        pt.map_sector(stlb, 50 + t, s, {0}, 0x5000 + t * 16);
        stlb.fill(make_vpn(stlb, 50 + t, s, 0), 0x5000 + t * 16, 0, RefillSource::L2, 1 + t, pt.callback());
        CHECK(stlb.get_set(s).tags[t].rrpv == 2);
    }

    // Hit sector 50 (tag way 0) -> promotes tag[0].rrpv from 2 to 0!
    // Under LRU, tag[0] would remain oldest only if untouched, here tag[0] is hit -> rrpv=0,
    // while tag[1..5] remain at rrpv=2.
    CHECK(stlb.lookup(make_vpn(stlb, 50, s, 0), 0, 10).result == LookupResult::PTE_HIT);
    CHECK(stlb.get_set(s).tags[0].rrpv == 0);

    // Insert 7th sector (tag 56): Tag full (Case 5).
    // SRRIP ages all tags by delta=1 -> tag[0]=1, tag[1..5]=3 -> evicts tag[1] (sector 51), preserving tag[0]!
    pt.map_sector(stlb, 56, s, {0}, 0x5600);
    const FillResult fr = stlb.fill(make_vpn(stlb, 56, s, 0), 0x5600, 0, RefillSource::LLC, 11, pt.callback());
    CHECK(fr.sector_evictions == 1);
    CHECK(fr.tag_way == 1);
    CHECK(stlb.get_set(s).tags[0].rrpv == 1);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 50, s, 0)).result == LookupResult::PTE_HIT);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 51, s, 0)).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.probe_readonly(make_vpn(stlb, 56, s, 0)).result == LookupResult::PTE_HIT);
    stlb.validate_set(s);
    std::cout << "[PASS] test_20_tag_rrip_and_storage" << std::endl;
}

// =============================================================================
// Test 21: All 4 (Tag, Aux) policy combinations: (LRU,LRU), (LRU,RRIP),
//          (RRIP,LRU), (RRIP,RRIP) randomized invariant stress test
// =============================================================================
void test_21_all_four_policy_combinations() {
    const std::vector<std::pair<SectorReplacementPolicy, PTEReplacementPolicy>> combos = {
        {SectorReplacementPolicy::SECTOR_LRU,  PTEReplacementPolicy::LRU},
        {SectorReplacementPolicy::SECTOR_LRU,  PTEReplacementPolicy::RRIP},
        {SectorReplacementPolicy::SECTOR_RRIP, PTEReplacementPolicy::LRU},
        {SectorReplacementPolicy::SECTOR_RRIP, PTEReplacementPolicy::RRIP},
    };

    for (size_t idx = 0; idx < combos.size(); ++idx) {
        DecoupledSTLBConfig cfg;
        cfg.num_sets                = 4;
        cfg.num_tag_ways            = 4; // Tight tag ways so both tag and aux eviction paths fire heavily
        cfg.num_data_ways           = 8;
        cfg.sector_width            = 4;
        cfg.initial_insertion_width = 2;
        cfg.sector_replacement      = combos[idx].first;
        cfg.pte_replacement         = combos[idx].second;
        cfg.rrip_bits               = 2;
        cfg.enable_debug_validation = true;

        DecoupledSTLB stlb(cfg);
        std::mt19937_64 rng(0x77190000ULL + idx);

        std::unordered_map<uint64_t, uint64_t> pt;
        for (uint64_t vpn = 0; vpn < 160; ++vpn) {
            if ((rng() % 10) < 7) pt[vpn] = 0x200000ULL + vpn;
        }

        for (uint64_t step = 1; step <= 2500; ++step) {
            const uint64_t vpn = rng() % 160;
            if ((rng() % 40) == 0) {
                stlb.invalidate_vpn(vpn, 0, step);
                continue;
            }
            const LookupResponse r = stlb.lookup(vpn, 0, step);
            if (r.result == LookupResult::PTE_HIT) {
                CHECK(r.ppn == 0x200000ULL + vpn);
            } else {
                pt[vpn] = 0x200000ULL + vpn;
                NeighborLookupFn cb = [&](uint64_t nv, uint64_t *out) -> bool {
                    auto it = pt.find(nv);
                    if (it == pt.end()) return false;
                    *out = it->second;
                    return true;
                };
                const FillResult fr = stlb.fill(vpn, pt[vpn], 0, RefillSource::L2, step, cb);
                CHECK(fr.outcome != FillOutcome::ALLOCATION_FAILED);
                CHECK(stlb.probe_readonly(vpn, 0).ppn == pt[vpn]);
            }
        }

        // Confirm both eviction levels were exercised under tight (4 tag, 8 data) geometry
        CHECK(stlb.stats().pte_level_evictions > 0);
        CHECK(stlb.stats().sector_level_evictions > 0);
        // Verify sector_level_eviction_width_histogram exact accounting identities
        uint64_t hist_sectors = 0;
        uint64_t hist_ptes = 0;
        for (uint32_t w = 1; w <= cfg.sector_width; ++w) {
            hist_sectors += stlb.stats().sector_level_eviction_width_histogram[w];
            hist_ptes    += static_cast<uint64_t>(w) * stlb.stats().sector_level_eviction_width_histogram[w];
        }
        CHECK(hist_sectors == stlb.stats().sector_level_evictions);
        CHECK(hist_ptes == stlb.stats().pte_evictions_due_to_sector_replacement);
        verify_lookup_identities(stlb);
        stlb.validate_all();
    }
    std::cout << "[PASS] test_21_all_four_policy_combinations ((LRU/RRIP) x (LRU/RRIP))" << std::endl;
}

// =============================================================================
// Test 22: Deterministic TLB pollution & speculative waste tracking
// =============================================================================
void test_22_pollution_tracking() {
    DecoupledSTLBConfig cfg;
    cfg.num_sets                = 4;
    cfg.num_tag_ways            = 6;
    cfg.num_data_ways           = 4; // Small data pool to force Case 4 speculative displacements
    cfg.sector_width            = 4;
    cfg.initial_insertion_width = 2; // 1 demand + 1 speculative neighbor
    cfg.spec_insert_policy      = SpeculativeInsertPolicy::DEMAND_MRU;
    cfg.enable_debug_validation = true;

    DecoupledSTLB stlb(cfg);
    MockPageTable pt;
    const uint32_t s = 1;

    // 1) Insert sector 10 (offsets 0=demand, 1=spec) -> 2 slots used, 2 free.
    pt.map_sector(stlb, 10, s, {0, 1}, 0x1000);
    stlb.fill(make_vpn(stlb, 10, s, 0), 0x1000, 0, RefillSource::L2, 1, pt.callback());
    CHECK(stlb.stats().spec_ptes_inserted == 1);
    CHECK(stlb.stats().spec_ptes_hit == 0);
    CHECK(stlb.stats().spec_displaced_ptes == 0);

    // Hit the speculative neighbor (offset 1) -> becomes useful!
    CHECK(stlb.lookup(make_vpn(stlb, 10, s, 1), 0, 2).result == LookupResult::PTE_HIT);
    CHECK(stlb.stats().spec_ptes_hit == 1);
    // Second hit to same PTE must NOT double-count spec_ptes_hit.
    CHECK(stlb.lookup(make_vpn(stlb, 10, s, 1), 0, 3).result == LookupResult::PTE_HIT);
    CHECK(stlb.stats().spec_ptes_hit == 1);

    // 2) Insert sector 11 (offsets 0=demand, 1=spec) -> fills remaining 2 free slots (4/4 full).
    pt.map_sector(stlb, 11, s, {0, 1}, 0x1100);
    stlb.fill(make_vpn(stlb, 11, s, 0), 0x1100, 0, RefillSource::L2, 4, pt.callback());
    CHECK(stlb.stats().spec_ptes_inserted == 2);
    CHECK(stlb.stats().spec_displaced_ptes == 0);

    // 3) Insert sector 12 (offsets 0=demand, 1=spec):
    //    Case 4: free tag exists (3/6 used), free_aux == 0, needed == 2 -> deficit = 2.
    //    demand_deficit = 1 (first eviction is for the demand PTE: sector 10 offset 0).
    //    second eviction (k == 1 >= demand_deficit) is purely for the speculative neighbor!
    //    Oldest remaining PTE is sector 10 offset 1 (was_demanded == true) -> displaced by spec!
    pt.map_sector(stlb, 12, s, {0, 1}, 0x1200);
    const FillResult fr12 = stlb.fill(make_vpn(stlb, 12, s, 0), 0x1200, 0, RefillSource::L2, 5, pt.callback());
    CHECK(fr12.pte_evictions == 2);
    CHECK(stlb.stats().spec_ptes_inserted == 3);
    CHECK(stlb.stats().spec_displaced_ptes == 1);
    CHECK(stlb.stats().spec_displaced_demanded_ptes == 1);
    CHECK(stlb.stats().direct_pollution_misses == 0);

    // 4) Now demand-lookup the displaced VPN (sector 10 offset 1) -> MISS + direct_pollution_misses == 1!
    CHECK(stlb.lookup(make_vpn(stlb, 10, s, 1), 0, 6).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.stats().direct_pollution_misses == 1);
    // Repeated lookup before fill must NOT double-count direct_pollution_misses.
    CHECK(stlb.lookup(make_vpn(stlb, 10, s, 1), 0, 7).result == LookupResult::SECTOR_MISS);
    CHECK(stlb.stats().direct_pollution_misses == 1);

    // 5) Evict sector 11's unaccessed speculative neighbor (offset 1) by filling sector 13 (1 PTE only).
    //    Sector 11 offset 1 has spec_seq < demand_seq of sector 11 offset 0, so it is the LRU victim.
    pt.map_sector(stlb, 13, s, {0}, 0x1300);
    const FillResult fr13 = stlb.fill(make_vpn(stlb, 13, s, 0), 0x1300, 0, RefillSource::L2, 8, pt.callback());
    CHECK(fr13.pte_evictions == 1);
    CHECK(stlb.stats().spec_ptes_evicted_unused == 1);
    CHECK(stlb.stats().spec_ptes_hit + stlb.stats().spec_ptes_evicted_unused <= stlb.stats().spec_ptes_inserted);

    // 6) Verify normal (dead-demand) pollution tracking in demand-only mode (init=1):
    //    Case 2A (victim misses while dead evictor is still live) + Case 2B (victim misses after dead evictor dies)
    //    + reused evictor (must NOT count as dead pollution).
    {
        DecoupledSTLBConfig dcfg;
        dcfg.num_sets                = 4;
        dcfg.num_tag_ways            = 6;
        dcfg.num_data_ways           = 2; // Tiny 2-slot set to trigger deterministic demand evictions
        dcfg.sector_width            = 2;
        dcfg.initial_insertion_width = 1; // Pure demand-only (0 speculation)
        dcfg.enable_debug_validation = true;

        DecoupledSTLB dstlb(dcfg);
        MockPageTable dpt;
        const uint32_t ds = 2;

        // Fill slots with A (tag 1) and B (tag 2)
        dpt.map_sector(dstlb, 1, ds, {0}, 0x100);
        dpt.map_sector(dstlb, 2, ds, {0}, 0x200);
        dstlb.fill(make_vpn(dstlb, 1, ds, 0), 0x100, 0, RefillSource::L2, 1, dpt.callback());
        dstlb.fill(make_vpn(dstlb, 2, ds, 0), 0x200, 0, RefillSource::L2, 2, dpt.callback());

        // Hit A once so A is reused (not dead); B remains untouched (0 hits -> dead when evicted)
        CHECK(dstlb.lookup(make_vpn(dstlb, 1, ds, 0), 0, 3).result == LookupResult::PTE_HIT);

        // Install C (tag 3): evicts LRU=B (which had 0 hits -> dead_demand_evictions == 1, demand_ptes_evicted == 1)
        dpt.map_sector(dstlb, 3, ds, {0}, 0x300);
        dstlb.fill(make_vpn(dstlb, 3, ds, 0), 0x300, 0, RefillSource::L2, 4, dpt.callback());
        CHECK(dstlb.stats().demand_ptes_evicted == 1);
        CHECK(dstlb.stats().dead_demand_evictions == 1);
        CHECK(dstlb.stats().dead_entry_pollution_misses == 0);

        // Case 2A: B misses while C is still live & untouched!
        CHECK(dstlb.lookup(make_vpn(dstlb, 2, ds, 0), 0, 5).result == LookupResult::SECTOR_MISS);
        // Not credited yet because C could still be hit before eviction!
        CHECK(dstlb.stats().dead_entry_pollution_misses == 0);

        // Install D (tag 4): evicts LRU=A (which WAS reused -> dead_demand_evictions stays 1)
        dpt.map_sector(dstlb, 4, ds, {0}, 0x400);
        dstlb.fill(make_vpn(dstlb, 4, ds, 0), 0x400, 0, RefillSource::L2, 6, dpt.callback());
        CHECK(dstlb.stats().demand_ptes_evicted == 2);
        CHECK(dstlb.stats().dead_demand_evictions == 1);

        // Install E (tag 5): evicts LRU=C (which had 0 hits -> confirmed DEAD! Credits B's Case 2A miss!)
        dpt.map_sector(dstlb, 5, ds, {0}, 0x500);
        dstlb.fill(make_vpn(dstlb, 5, ds, 0), 0x500, 0, RefillSource::L2, 7, dpt.callback());
        CHECK(dstlb.stats().demand_ptes_evicted == 3);
        CHECK(dstlb.stats().dead_demand_evictions == 2);
        CHECK(dstlb.stats().dead_entry_displacements == 1);
        CHECK(dstlb.stats().dead_entry_pollution_misses == 1);

        // Install F (tag 6): evicts LRU=D (0 hits -> dead! D had evicted A -> Case 2B promotes A to displaced_by_dead_)
        dpt.map_sector(dstlb, 6, ds, {0}, 0x600);
        dstlb.fill(make_vpn(dstlb, 6, ds, 0), 0x600, 0, RefillSource::L2, 8, dpt.callback());
        CHECK(dstlb.stats().dead_demand_evictions == 3);
        CHECK(dstlb.stats().dead_entry_displacements == 2);
        CHECK(dstlb.stats().dead_entry_pollution_misses == 1);

        // Case 2B: A misses AFTER D died with 0 hits -> credits dead_entry_pollution_misses == 2!
        CHECK(dstlb.lookup(make_vpn(dstlb, 1, ds, 0), 0, 9).result == LookupResult::SECTOR_MISS);
        CHECK(dstlb.stats().dead_entry_pollution_misses == 2);
        CHECK(dstlb.stats().spec_displaced_ptes == 0);
        CHECK(dstlb.stats().direct_pollution_misses == 0);
        dstlb.validate_all();
    }

    // 7) Verify reset_stats() clears ROI counters and warm spec_inserted/demand_id markers cleanly.
    stlb.reset_stats(100);
    CHECK(stlb.stats().spec_ptes_inserted == 0);
    CHECK(stlb.stats().spec_ptes_hit == 0);
    CHECK(stlb.stats().spec_ptes_evicted_unused == 0);
    CHECK(stlb.stats().spec_displaced_ptes == 0);
    CHECK(stlb.stats().direct_pollution_misses == 0);
    CHECK(stlb.stats().demand_ptes_evicted == 0);
    CHECK(stlb.stats().dead_demand_evictions == 0);
    CHECK(stlb.stats().dead_entry_displacements == 0);
    CHECK(stlb.stats().dead_entry_pollution_misses == 0);
    // Hitting warm sector 12 offset 1 after reset_stats() must NOT inflate ROI spec_ptes_hit.
    CHECK(stlb.lookup(make_vpn(stlb, 12, s, 1), 0, 101).result == LookupResult::PTE_HIT);
    CHECK(stlb.stats().spec_ptes_hit == 0);

    stlb.validate_all();
    std::cout << "[PASS] test_22_pollution_tracking" << std::endl;
}

} // namespace

int main() {
    std::cout << "=== Running SAFAR Decoupled STLB Mandatory Unit Tests ===" << std::endl;
    test_00_storage_and_decomposition();
    test_01_cold_sector_miss();
    test_02_pte_hit();
    test_03_sector_hit_pte_miss();
    test_04_noncontiguous_aux_allocation();
    test_05_sector_expansion_2_to_4();
    test_06_07_13_explicit_section18_replacement();
    test_08_tag_full_data_available();
    test_09_data_full_tag_available();
    test_10_11_both_full_sector_eviction_sufficient();
    test_12_both_full_sector_eviction_needs_extra_pte();
    test_14_15_duplicate_and_concurrent_fills();
    test_16_sector_offset_boundaries();
    test_17_asid_separation_and_invalidation();
    test_18_randomized_stress_with_invariants();
    test_19_aux_rrip_behavior();
    test_20_tag_rrip_and_storage();
    test_21_all_four_policy_combinations();
    test_22_pollution_tracking();
    std::cout << "=== ALL 22 UNIT TESTS PASSED ===" << std::endl;
    return 0;
}
