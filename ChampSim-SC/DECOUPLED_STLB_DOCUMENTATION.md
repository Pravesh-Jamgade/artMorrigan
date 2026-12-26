# SAFAR — Decoupled Variable-Width Sectored STLB Documentation

## 1. Overview

The **SAFAR Decoupled Variable-Width Sectored STLB** separates **sector-level tag management** from **individual PTE-level slot allocation and replacement** within each STLB set.

Unlike a conventional fixed-width sectored STLB (which reserves storage for all $W$ constituent PTEs whenever a sector tag is allocated), this design allocates individual PTE slots dynamically from a shared per-set pool:

- Sectors can be inserted with configurable initial width (e.g., 2, 3, or 4 PTEs) without reserving unused slots.
- Resident sectors can **expand** on demand (`SECTOR_HIT_PTE_MISS` $\rightarrow$ allocate 1 slot) up to `sector_width`.
- Resident sectors can **contract** individually under PTE-level LRU pressure ($4 \to 3 \to 2 \to 1$), releasing their tag only when their last owned PTE is evicted.
- Allocated PTE slots for a sector do **not** need to be contiguous in the set's Data Array.

All core logic is implemented as a standalone, self-contained C++11 module (`safar::DecoupledSTLB`) integrated into ChampSim-SC via thin, guarded hooks that leave baseline `analysis`, `detail`, and `sparsity` modes completely unchanged.

---

## 2. Code Map

| File | Responsibility |
|---|---|
| `inc/decoupled_stlb.h` | Public API, `OwnershipBitmap`, `DecoupledSTLBConfig`, `HardwareStorageBreakdown`, directory structs (`SectorTagEntry`, `AuxEntry`, `PTEDataEntry`, `DecoupledSTLBSet`), `DecoupledSTLBStats`, policy enums, and `DecoupledSTLB` class. |
| `src/decoupled_stlb.cc` | Address decomposition, parallel tag+aux forward lookup, reverse ownership bitmap scan, two-level replacement, 6-case fill/expansion engine, 12-invariant `validate_set()`, analytical hardware storage accounting, and stdout/CSV reporters. |
| `tests/test_decoupled_stlb.cc` | Deterministic standalone unit test suite (all 18 mandatory tests + explicit `T0..T5` / `A0..A11` replacement test + randomized 15-config stress test). |
| `inc/cache.h` / `src/cache.cc` | `STLB_BLOCK_DECOUPLED` enum, `extract_stlb_vpn_and_asid()`, and guarded integration hooks in `check_hit()`, `handle_read()`, `fill_cache()`, `invalidate_entry()`, and `flush_stat_counters()`. |
| `src/main.cc` | Runtime CLI flags, per-core initialization + configurable `STLB.LATENCY`, warmup `reset_stats()`, ROI `print_stats()`, and `CSV_STATS` export. |
| `configure_binary.py` / `configs/default.ini` / `configs/decoupled_stlb/*.ini` | INI configuration schema (`[decoupled_stlb]`) and compile-time macro patching. |

---

## 3. Architectural Configuration & Address Decomposition

### 3.1 Default Configuration (12 KiB Data Array)

| Parameter | Default | Description |
|---|---:|---|
| `vpn_bits` | 36 | Logical VPN width (`48 - LOG2_PAGE_SIZE`, page-size aware) |
| `num_sets` | 128 | Number of STLB sets (power of 2; 7 index bits) |
| `sector_width` ($W$) | 4 | Max PTEs per sector (power of 2; 2 offset bits) |
| `sector_tag_bits` | 27 | `vpn_bits - log2(num_sets) - log2(sector_width)` |
| `num_tag_ways` | 6 | Tag Directory associativity per set |
| `num_data_ways` | 12 | Auxiliary Directory & Data Array ways per set |
| `initial_insertion_width` | 2 | Requested PTEs on cold sector miss (configurable: 2, 3, 4) |
| `min_resident_occupancy` | 1 | Minimum PTEs before a sector tag is invalidated |
| `pte_payload_bytes` | 8 | Architectural PTE size (`128 × 12 × 8 B = 12 KiB`) |
| `lookup_latency` | 8 | Configurable STLB hit latency in core cycles |

### 3.2 Generalized Address Decomposition (`decompose_address`, `src/decoupled_stlb.cc:385`)

For any power-of-two `num_sets` and `sector_width` (with `offset_bits = log2(sector_width)`, `set_bits = log2(num_sets)`):

```cpp
sector_offset = vpn & ((1ULL << offset_bits) - 1);
set_index     = (vpn >> offset_bits) & ((1ULL << set_bits) - 1);
sector_tag    = vpn >> (offset_bits + set_bits);
```

For the default 36-bit VPN, 128 sets, $W=4$:

```text
| Sector Tag (27 bits) | Set Index (7 bits) | Sector Offset (2 bits) |
```

VPN extraction in `CACHE::extract_stlb_vpn_and_asid()` always uses the configured `LOG2_PAGE_SIZE` (never hardcodes 4 KiB). When `knob_cloudsuite == 1`, `asid` is extracted cleanly from `packet->asid[]` and matched explicitly in `SectorTagEntry::asid` instead of polluting `sector_offset` or `set_index`.

---

## 4. Directory Organization (Per Set)

Each `DecoupledSTLBSet` holds three logically separate structures:

1. **Tag Directory (`tags[0..num_tag_ways-1]`, default 6 ways):**
   - Architectural fields: `valid` (1 bit), `sector_tag`, `ownership_bitmap` (`num_data_ways` bits; supports up to 256 data ways via zero-heap `OwnershipBitmap`), optional `asid`, and `last_access` (monotonic sequence number for Sector LRU).
   - Bit `i` of `ownership_bitmap` is `1` iff this sector owns Auxiliary entry `A[i]` and Data entry `D[i]`.
   - Instrumentation-only fields (`stats_meta`) are kept in a separate `SectorInstrumentation` struct and excluded from hardware storage accounting.

2. **Auxiliary Directory (`aux[0..num_data_ways-1]`, default 12 ways):**
   - Logical hardware entry is `1 + log2(W)` bits (`3` bits for $W=4$): `0xx` = invalid, `100..111` = valid with offset `0..3`.
   - `A[i]` implicitly corresponds 1:1 with `D[i]` (no data pointer stored).
   - No explicit reverse parent-tag pointer is stored.
   - `last_access` stores a monotonic sequence number for PTE-level LRU.

3. **Data Array (`data[0..num_data_ways-1]`, default 12 ways):**
   - Stores ChampSim's translated `ppn` (8-byte architectural PTE payload) and refill metadata.
   - Validity of `D[i]` is governed solely by `A[i].valid`.

---

## 5. Lookup & Reverse Ownership Mechanisms

### 5.1 Three-Stage Forward Lookup (`probe_readonly` / `lookup`, `src/decoupled_stlb.cc:470-562`)

1. **Stage 1 (Parallel):**
   - Search `tags[0..num_tag_ways-1]` for `valid && sector_tag == req_tag && (!use_asid || asid == req_asid)`.
   - Compare `requested_offset` against all valid `aux[0..num_data_ways-1]` to generate `offset_match_bitmap`.
2. **Stage 2:**
   - If tag matched (`tag_way`), compute `hit_bitmap = tags[tag_way].ownership_bitmap & offset_match_bitmap`.
3. **Stage 3 (Outcome):**
   - **`PTE_HIT`** (`tag_hit && hit_bitmap != 0`): Asserts `popcount(hit_bitmap) == 1`, reads `D[first_set(hit_bitmap)]`, promotes **both** `aux[data_way].last_access` and `tags[tag_way].last_access` to `++access_seq_`, updates demand stats.
   - **`SECTOR_HIT_PTE_MISS`** (`tag_hit && hit_bitmap == 0`): Issues/merges a PTW; preserves existing sector; never reports a PTE hit solely from a tag match.
   - **`SECTOR_MISS`** (`!tag_hit`): Issues/merges a PTW for cold sector allocation.

*ChampSim MSHR-stall accuracy:* `CACHE::check_hit()` calls side-effect-free `probe_readonly()`. Demand stats and LRU updates are committed inside `CACHE::handle_read()` only once a hit or non-stalled miss is accepted, preventing double-counting when a miss stalls on a full MSHR.

### 5.2 Reverse Ownership Lookup (`find_owner`, `src/decoupled_stlb.cc:589`)

During PTE-level eviction or single-VPN invalidation, the owning tag of valid auxiliary slot `aux_way` is recovered by scanning bit `aux_way` across `tags[0..num_tag_ways-1].ownership_bitmap` and asserting `owner_count == 1`. Modeled as a single parallel bit-column check rather than a multi-cycle sequential search.

---

## 6. Two-Level Replacement Policy

Two independent replacement granularities are maintained using a monotonically increasing `access_seq_` counter:

### Level 1 — Fine-Grained PTE-Level LRU (`select_pte_victim` / `evict_pte`, `src/decoupled_stlb.cc:600, 761`)
- Prefers invalid auxiliary slots when `prefer_invalid == true`; otherwise selects the valid auxiliary way with the smallest `aux[d].last_access` while **excluding**:
  - slots already allocated in the current transaction (`protected_aux_mask`), and
  - slots owned by the destination sector being expanded (`protected_tag_way`).
- `evict_pte()` calls `find_owner()`, clears the ownership bit and `aux[victim]`/`data[victim]`, increments `pte_level_evictions` and `contraction_count`.
- **Last-PTE rule:** If `ownership_bitmap` drops below `min_resident_occupancy` (0 for default `1`), the parent sector tag is invalidated (`sector_invalidations_due_to_last_pte_eviction++`).

### Level 2 — Coarse-Grained Sector-Level LRU (`select_sector_victim` / `evict_sector`, `src/decoupled_stlb.cc:690, 803`)
- Prefers invalid tag slots first; otherwise dispatches via `compute_sector_victim_key()` (`SECTOR_LRU` default; modular support for `OLDEST_PTE`, `YOUNGEST_PTE`, `AVERAGE_PTE_AGE`, `MINIMUM_OCCUPANCY`).
- `evict_sector()` invalidates **all** auxiliary/data slots owned by the victim tag (counted separately under `pte_evictions_due_to_sector_replacement`), clears the tag, and returns the exact count of freed PTE slots.

### Speculative Neighbor Insertion Recency (`compute_speculative_timestamp`, `src/decoupled_stlb.cc:836`)
On cold sector insertion, the demanded PTE and sector tag always receive MRU (`demand_seq = ++access_seq_`). Speculatively prefilled neighboring PTEs are **never** counted as demand accesses and receive configurable recency:
- `BELOW_DEMAND` *(default)*: midpoint between the oldest valid PTE in the set and `demand_seq`.
- `DEMAND_MRU`: `demand_seq - 1` (just behind demand).
- `LRU_PRIORITY`: `oldest - 1` (evicted first if never hit).

---

## 7. Resource Allocation & Sector Insertion / Expansion (`fill`, `src/decoupled_stlb.cc:893-1231`)

### 7.1 Concurrent Fill Recheck & Neighbor Selection
1. **Concurrent recheck:** `fill()` first runs `probe_readonly()`. If `(sector, offset)` is already resident (from an overlapping concurrent PTW), it increments `duplicate_fill_avoided` and returns without mutating directory state or demand stats.
2. **Neighbor selection (new sector):** Always includes the demanded PTE first, then checks up to `initial_insertion_width - 1` neighboring offsets within the same sector `[0..W-1]` (aligned 2-PTE buddy `req_offset ^ 1` first, then remaining offsets by distance). Only neighbors confirmed allocated by `lookup_allocated_pte()` are installed (never fabricated). If fewer than `initial_insertion_width` are valid, `partial_initial_fills++` is recorded.

### 7.2 Explicit 6-Case Resource Management

| Case | Request Type | Free Tag? | Free PTEs $\ge$ Needed? | Action |
|---|---|---|---|---|
| **1** | Existing sector expansion | N/A | Yes | Allocate 1 free aux/data slot, set ownership bit. |
| **2** | Existing sector expansion | N/A | No | `data_pressure_events++`; Level-1 evict 1 LRU PTE (protecting destination sector). |
| **3** | New sector | Yes | Yes | Allocate 1 free tag + `needed` free aux/data slots. |
| **4** | New sector | Yes | No | `data_pressure_events++`; Level-1 evict exact `needed - free_aux` LRU PTEs (`prefer_invalid=false`). |
| **5** | New sector | No | Yes | `tag_pressure_events++`; Level-2 evict 1 LRU sector tag (and its owned PTEs). |
| **6** | New sector | No | No | `combined_pressure_events++`; **Level-2 evict 1 sector FIRST**, recalculate `free_aux`, then **Level-1 evict only the remaining deficit** (`additional_pte_evictions_after_sector_eviction++`). |

---

### 7.3 Worked Walkthrough: $W = 4$, `initial_insertion_width = 2`, `num_tag_ways == num_data_ways`, and 0 Free Data Ways

Consider a configuration where Tag Directory ways equal Data Array ways (e.g., `12` tag ways and `12` data ways), $W = 4$, `initial_insertion_width = 2` (so a new sector requests `needed = 2` PTEs, or `1` on a partial fill), and **all 12 data/auxiliary ways are currently occupied (`free_aux == 0`)**.

Because every valid sector must own at least 1 PTE (Invariant 4) and the sum of owned PTEs across all valid sectors is 12 (Invariant 12), **exactly two set states are possible**:

#### Sub-case A: At least one resident sector owns $\ge 2$ PTEs $\Rightarrow$ Free Tag(s) Exist (**Case 4 — Data Pressure**)
Example: 6 sectors own 2 PTEs each (`6/12` tags used, `6` tags free, `12/12` data ways full).
1. `fill()` sees `has_free_tag == true` and `free_aux == 0 < needed (2)` $\rightarrow$ enters **Case 4** (`data_pressure_events++`).
2. Computes exact deficit: `deficit = needed - free_aux = 2 - 0 = 2`.
3. Runs Level-1 PTE-level LRU (`select_pte_victim(..., prefer_invalid=false)` $\rightarrow$ `evict_pte()`) **twice**:
   - Each call scans `ownership_bitmap` via `find_owner()` to locate the victim PTE's owner, clears that bit, and frees the aux/data slot.
   - Multi-PTE owners shrink ($2 \to 1$ or $3 \to 2$) and stay valid.
   - If a victim happened to be a 1-PTE sector's last PTE, its tag is also invalidated (`sector_invalidations_due_to_last_pte_eviction++`).
4. Allocates a free tag (`find_free_tag_way()` — guaranteed available) and the 2 newly freed (possibly noncontiguous) data/aux slots.
5. **Result:** `0` sector-level evictions, `2` PTE-level evictions. *(In practice, when `tag_ways == data_ways` and `init_width >= 2`, nearly 100% of replacements take this path.)*

#### Sub-case B: All 12 resident sectors own exactly 1 PTE each $\Rightarrow$ Both Tags & Data Full (**Case 6 — Combined Pressure**)
Example: 12 sectors own 1 PTE each (`12/12` tags used, `0` tags free, `12/12` data ways full).
1. `fill()` sees `has_free_tag == false` and `free_aux == 0 < needed (2)` $\rightarrow$ enters **Case 6** (`combined_pressure_events++`, records `free_pte_slots_at_tag_pressure = 0`).
2. **Sector-level replacement FIRST:** `select_sector_victim()` + `evict_sector()` evicts the Sector-LRU tag.
   - Frees **1 tag slot** (`victim_tag`) and **1 data/aux slot** (`sector_level_evictions++`, `pte_evictions_due_to_sector_replacement += 1`).
3. **Recalculates free PTE slots:** `free_aux` is now `1`.
   - If `needed == 1` (partial initial fill): `free_aux (1) >= needed (1)` $\rightarrow$ **no additional PTE evictions**!
   - If `needed == 2`: `extra_deficit = 2 - 1 = 1`.
4. **Additional Level-1 PTE eviction for exact deficit (`1` PTE):**
   - Calls `select_pte_victim(..., prefer_invalid=false)` $\rightarrow$ `evict_pte()` once (`additional_pte_evictions_after_sector_eviction++`, `pte_level_evictions++`).
   - Because all remaining 11 sectors each own only 1 PTE, evicting that LRU PTE leaves its owner with `ownership_bitmap == 0`, so `evict_pte()` invalidates that second sector's tag (`sector_invalidations_due_to_last_pte_eviction++`).
   - Now `free_aux == 2` (and 2 tags are free).
5. Reuses `victim_tag` and installs the new 2-PTE sector into the 2 freed aux/data slots, then runs `validate_set()`.
6. **Result (for `needed = 2`):** `1` sector-level eviction (1 PTE) + `1` additional PTE-level eviction (which invalidates a second 1-PTE tag) = **exact 2 PTE slots freed**, never evicting more entries than required.

---

## 8. Architectural Invariants (`validate_set`, `src/decoupled_stlb.cc:1293`)

Verified automatically after every insertion, expansion, replacement, and invalidation when `enable_debug_validation == true` (enabled under `SANITY_CHECK` and in unit tests):

1. Every valid auxiliary entry has **exactly one** owning sector.
2. Every invalid auxiliary entry has **zero** owners.
3. Every set ownership bit references a **valid** auxiliary entry within `[0, num_data_ways)`.
4. Every valid sector owns at least `min_resident_occupancy` ($\ge 1$) PTEs.
5. Every invalid sector has a **zero** ownership bitmap.
6. No sector owns more than `sector_width` PTEs.
7. No sector contains duplicate PTE offsets.
8. No two valid tags represent the same `(sector_tag, asid)` identity in a set.
9. Every valid auxiliary offset is `< sector_width`.
10. Total valid auxiliary entries $\le$ `num_data_ways`.
11. Total valid tags $\le$ `num_tag_ways`.
12. Sum of all sector `popcount(ownership_bitmap)` equals total valid auxiliary entries.

---

## 9. Statistics & Hardware Storage Reference

### Key Metrics (`Core_<cpu>_DECOUPLED_STLB_*`)
- **Lookup identities:**
  - `accesses == pte_hits + sector_hit_pte_misses + sector_misses`
  - `sector_hits == pte_hits + sector_hit_pte_misses`
  - `total_misses == sector_hit_pte_misses + sector_misses`
- **Allocation:** `sector_insertions`, `sector_expansions`, `partial_initial_fills`, `duplicate_fill_avoided`, `requested_insertion_width_hist`, `actual_insertion_width_hist`.
- **Replacement & Pressure:** `pte_level_evictions`, `sector_level_evictions`, `pte_evictions_due_to_sector_replacement`, `sector_invalidations_due_to_last_pte_eviction`, `tag_pressure_events`, `data_pressure_events`, `combined_pressure_events`, `additional_pte_evictions_after_sector_eviction`, `reverse_owner_lookups`.
- **Occupancy (sampled every 1,000 demand accesses + ROI end):** `tag_directory_utilization_pct`, `data_array_utilization_pct`, `average_ptes_per_resident_sector`, `resident_sector_occupancy_hist`, `avg_free_pte_slots_at_tag_pressure`, `avg_free_tag_slots_at_data_pressure`.
- **Sector Lifetime (across entire residency, including expansions and surviving partial contractions):**
  - `avg_sector_distinct_offsets_accessed` & `sector_distinct_offsets_accessed_hist` — overall demand footprint (`popcount(accessed_offset_bitmap)`).
  - `avg_sector_max_resident_width` & `sector_max_resident_width_hist` — peak simultaneous resident PTEs.
  - `avg_sector_initial_width`, `avg_sector_expansion_count`, `avg_sector_contraction_count`, `avg_sector_lifetime_cycles`.
- **Refill-Source Breakdown:** `refill_{L2,LLC,DRAM,OTHER}_{installs,sector_evictions,pte_evictions,evicted_rereference_sum,avg_evicted_rereference,avg_evicted_occupancy}`.

### Analytical Hardware Storage (Default 36-bit VPN, 128 sets, 6 tag ways, 12 data ways, $W=4$)
- **Tag Directory:** $128 \times 6 \times (27 + 12 + 1) = 30{,}720\text{ bits} = 3{,}840\text{ B}$
- **Auxiliary Directory:** $128 \times 12 \times (1 + 2) = 4{,}608\text{ bits} = 576\text{ B}$
- **Data Array:** $128 \times 12 \times 64 = 98{,}304\text{ bits} = 12{,}288\text{ B}$
- **Total Raw Storage:** $133{,}632\text{ bits} = 16{,}704\text{ B} = \mathbf{16.3125\text{ KiB}}$
- **Replacement Metadata *(reported separately)*:** $128 \times (6 \times 3 + 12 \times 4) = 8{,}448\text{ bits} = 1{,}056\text{ B}$
- **ASID Metadata *(reported separately)*:** $128 \times 6 \times \text{asid\_bits}$

---

## 10. Build, Test, and Usage

```bash
# Run all 18 mandatory unit tests
make -C ChampSim-SC test-decoupled-stlb

# Build via INI config
python3 ChampSim-SC/configure_binary.py ChampSim-SC/configs/decoupled_stlb/12kb_t6_d12_w4_init2.ini

# Run with runtime CLI overrides (example: tag_ways == data_ways == 12, W=4, init_width=2)
./ChampSim-SC/bin/no64nofp_decoupled_12kb_t6_d12_w4_i2-hashed_perceptron-next_line-next_line-spp_dev-lru-1core \
  -warmup_instructions 500000 -simulation_instructions 5000000 \
  -stlb_mode decoupled -decoupled_sets 128 -decoupled_tag_ways 12 -decoupled_data_ways 12 \
  -decoupled_sector_width 4 -decoupled_init_width 2 -decoupled_stlb_latency 8 \
  -traces /path/to/trace.trace.gz
```
