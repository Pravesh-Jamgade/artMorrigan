# ChampSim-SC Complete Metrics Documentation

This document is the single master reference for **every performance, cache, TLB, PTW, sectoring, pollution, LAMP, and miss-stream metric** emitted by ChampSim-SC (both stdout and CSV).

## Table of Contents
1. [CSV Output Conventions & Warmup Semantics](#1-csv-output-conventions--warmup-semantics)
2. [Core Performance & Branch Prediction Metrics](#2-core-performance--branch-prediction-metrics)
3. [Cache & TLB Hierarchy Metrics](#3-cache--tlb-hierarchy-metrics)
4. [Page Table Walk (PTW) & Compulsory / Non-Compulsory STLB Metrics](#4-page-table-walk-ptw--compulsory--non-compulsory-stlb-metrics)
5. [STLB Block Modes (`analysis`, `detail`, `sparsity`) & Parallel Shadow STLBs](#5-stlb-block-modes-analysis-detail-sparsity--parallel-shadow-stlbs)
6. [SAFAR Decoupled Variable-Width Sectored STLB (`DECOUPLED_STLB`) Metrics](#6-safar-decoupled-variable-width-sectored-stlb-decoupled_stlb-metrics)
7. [Unified Cross-Design STLB Pollution Metrics (All 4 Pillars)](#7-unified-cross-design-stlb-pollution-metrics-all-4-pillars)
8. [Sector Repeat, Reuse Distance, PC Footprint & SAFAR Cost Predictor Metrics](#8-sector-repeat-reuse-distance-pc-footprint--safar-cost-predictor-metrics)
9. [LAMP & Pipeline Translation Stall Metrics](#9-lamp--pipeline-translation-stall-metrics)
10. [STLB Miss Stream & VPN Delta Learnability Metrics](#10-stlb-miss-stream--vpn-delta-learnability-metrics)
11. [Master Algebraic Validation Checklist & Source Code Map](#11-master-algebraic-validation-checklist--source-code-map)

---

## 1. CSV Output Conventions & Warmup Semantics

ChampSim-SC prints two machine-parseable CSV blocks to stdout at simulation end:

1. **`CSV_STATS_BEGIN` ... `CSV_STATS_END`** (`write_csv_stats()` in `src/main.cc`) — main ROI metrics for CPU, caches, TLBs, PTW, STLB modes, pollution, sector tracker, SAFAR predictor, and LAMP.
2. **`STLB_MISS_STREAM_CSV_BEGIN` ... `STLB_MISS_STREAM_CSV_END`** (`stlb_miss_analyzer` in `src/stlb_miss_analysis.cc`) — VPN delta entropy, signed delta histograms, and Order-0/1/2 learnability.

### Row Formats
- **Scalar**: `key,value`
- **2-row Vector**:
  ```csv
  key,label_1,label_2,...
  key,val_1,val_2,...
  ```
- **2D Matrix / Named Table**: Header line naming the table and CPU (e.g., `STLB_DETAIL_VALID_FOOTPRINT_MATRIX,0` or `RRC_FOOTPRINT,L2C,cpu,0,ptw_level,pt`), followed by column headers and rows.

### Warmup & ROI Boundaries
- All ROI counters are reset in `reset_misc_stats()` (`src/main.cc`) when warmup completes (`warmup_complete[cpu] == 1`), **without** flushing warm resident entries from caches/TLBs.
- Instrumentation flags for ROI-only attribution (speculative prefill markers, dead-demand `demand_id`s, per-sector lifetime metadata) are reset at warmup end so warmup activity does not skew ROI percentages.
- When `FLUSH_ON_END == 1`, `flush_stat_counters()` drains resident entries at ROI end to capture residual footprints/lifetimes while setting `in_flush_on_end = true` so end-of-run drains do **not** inflate replacement eviction or pollution counters.

---

## 2. Core Performance & Branch Prediction Metrics

Prefix: `Core_<cpu>_` (`src/main.cc:write_csv_stats`).

| CSV Key | Type | Formula / Description |
|---|---|---|
| `Core_<cpu>_ipc` | scalar | `finish_sim_instr / finish_sim_cycle` (ROI instructions per cycle) |
| `Core_<cpu>_instructions` | scalar | Total retired ROI instructions |
| `Core_<cpu>_cycles` | scalar | Total ROI core cycles |
| `Core_<cpu>_branch_pred_accuracy` | scalar | `100.0 * (num_branch - branch_mispredictions) / num_branch` |
| `Core_<cpu>_branch_pred_mpki` | scalar | `1000.0 * branch_mispredictions / instructions` |
| `Core_<cpu>_branch_types` | vector | Counts across `NOT_BRANCH`, `BRANCH_DIRECT_JUMP`, `BRANCH_INDIRECT`, `BRANCH_CONDITIONAL`, `BRANCH_DIRECT_CALL`, `BRANCH_INDIRECT_CALL`, `BRANCH_RETURN`, `BRANCH_OTHER` |

---

## 3. Cache & TLB Hierarchy Metrics

Reported for every level `<LVL>` in `{L1D, L1I, L2C, ITLB, DTLB, STLB, LLC}` (`src/main.cc`).

### 3.1 Summary & Per-Type Accesses
| CSV Key / Table | Format | Description |
|---|---|---|
| `cache,cpu,accesses,hits,misses,MPKI,miss_rate` | 2-row table | Total ROI accesses, hits, misses, `1000*misses/instr`, `100*misses/accesses` per level |
| `Core_<cpu>_<LVL>_accesses_by_type` | vector | Breakdown over `load,rfo,prefetch,writeback,translation` |
| `Core_<cpu>_<LVL>_hits_by_type` | vector | Hits over `load,rfo,prefetch,writeback,translation` |
| `Core_<cpu>_<LVL>_misses_by_type` | vector | Misses over `load,rfo,prefetch,writeback,translation` |
| `Core_<cpu>_<LVL>_trans_accesses_by_subtype` | vector | Translation breakdown over `none,ptw,lamp` |
| `Core_<cpu>_<LVL>_trans_hits_by_subtype` | vector | Translation hits over `none,ptw,lamp` |
| `Core_<cpu>_<LVL>_trans_misses_by_subtype` | vector | Translation misses over `none,ptw,lamp` |
| `Core_<cpu>_<LVL>_rrc` | vector (`L1D,L1I,L2C,ITLB,DTLB,STLB`) | Re-Reference Count (RRC) histogram on eviction across buckets `1,2,4,8,16,32` (32+ in last bin; excludes 0-reuse entries) |

> **Prefetcher summary (stdout only per cache):** `PREFETCH REQUESTED`, `ISSUED`, `USEFUL`, `USELESS`, `AVERAGE MISS LATENCY`.

### 3.2 8-Entry Line Footprint & Leaf-PTE Translation Matrices (`L1D`, `L2C`, `LLC`)
Each 64-byte cache line holds eight 8-byte slots (`(byte_addr >> 3) & 7`). For `<TYPE>` in `{load, rfo, prefetch, translation}`:

| CSV Key / Table | Levels | Description |
|---|---|---|
| `Core_<cpu>_<LVL>_<TYPE>_footprint_evictions` (`LLC_<TYPE>_footprint_evictions`) | `L1D`, `L2C`, `LLC` | Number of evicted lines with non-zero `<TYPE>` footprint |
| `Core_<cpu>_<LVL>_<TYPE>_footprint` (`LLC_<TYPE>_footprint`) | `L1D`, `L2C`, `LLC` | Histogram of distinct 8-byte slots accessed (`1..8`) on eviction |
| `L2C_translation_rrc` / `LLC_translation_rrc` | `L2C`, `LLC` | RRC histogram (`1,2,4,8,16,32+`) for evicted leaf-PTE cache lines |
| `Core_<cpu>_L2C_translation_valid_entries_on_eviction` / `LLC_translation_valid_entries_on_eviction` | `L2C`, `LLC` | Number of allocated (valid) PTEs (`0..8`) present in evicted leaf-PTE cache lines |
| `Core_<cpu>_L2C_valid_count_zero_events` / `LLC_valid_count_zero_events` | `L2C`, `LLC` | Sanity counter: evicted leaf-PTE blocks with `translation_footprint > 0` yet `valid_count == 0` |
| `L2C_VALID_FOOTPRINT_MATRIX,<cpu>` / `LLC_VALID_FOOTPRINT_MATRIX` | `L2C`, `LLC` | 9×9 joint matrix of `(valid 0..8) × (accessed fp0..fp8)` on leaf-PTE eviction |
| `RRC_FOOTPRINT,L2C,cpu,<cpu>,ptw_level,pt` / `RRC_FOOTPRINT,LLC,ptw_level,pt` | `L2C`, `LLC` | 6×8 joint matrix of `rrc{1,2,4,8,16,32}` × `footprint 1..8` for leaf-PTE lines |

### 3.3 LLC & DRAM Leaf-PTE Reuse Distance & Offset Locality
| CSV Key | Bins / Description |
|---|---|
| `LLC_reuse_dist_hist` / `DRAM_reuse_dist_hist` | Unique intervening leaf-PTE cache-line accesses between reuses: `0, 1, 2-3, 4-7, 8-15, 16-31, 32-63, 64-127, 128-255, 256+` |
| `LLC_same_offset_blocks` / `DRAM_same_offset_blocks` | Frequency histogram (`1, 2-3, ..., 512+`) of repeated accesses hitting the **same** 8-byte PTE offset in a leaf PT line |
| `LLC_diff_offset_blocks` / `DRAM_diff_offset_blocks` | Frequency histogram (`1, 2-3, ..., 512+`) of repeated accesses hitting a **different** 8-byte PTE offset in a leaf PT line |

---

## 4. Page Table Walk (PTW) & Compulsory / Non-Compulsory STLB Metrics

| CSV Key / Table | Description |
|---|---|
| `PTW,<cpu>,level<PML4\|PDP\|PD\|PT>_hits` | Per-level PTW hit distribution across `pwc, l1d, l1i, l2c, llc, dram` |
| `Core_<cpu>_STLB_compulsory_misses` | First-ever STLB misses for a VPN not yet present in `vpn_history` |
| `Core_<cpu>_STLB_non_compulsory_misses` | STLB misses for a VPN previously seen in `vpn_history` |
| `Core_<cpu>_STLB_non_compulsory_leaf_l2_hits` | Non-compulsory STLB misses whose leaf PTE hit in L2C (L2-bound) |
| `Core_<cpu>_STLB_non_compulsory_leaf_llc_hits` | Non-compulsory STLB misses whose leaf PTE hit in LLC (LLC-bound) |
| `Core_<cpu>_STLB_non_compulsory_leaf_dram_hits` | Non-compulsory STLB misses whose leaf PTE missed LLC and went to DRAM (DRAM-bound) |
| `Core_<cpu>_STLB_non_compulsory_tracked` | Non-compulsory STLB misses matching the configured `ptw_bound_mode` filter |
| `Core_<cpu>_STLB_non_compulsory_tracked_dram_bound` | Subset of tracked non-compulsory misses that were DRAM-bound |
| `Core_<cpu>_STLB_non_compulsory_tracked_llc_bound` | Subset of tracked non-compulsory misses that were LLC-bound |
| `Core_<cpu>_STLB_total_ptw_cycles` | Sum of page walk latency cycles across all completed walks |
| `Core_<cpu>_STLB_total_ptw_count` | Number of completed page walks |
| `Core_<cpu>_STLB_avg_ptw_cycles` | `total_ptw_cycles / total_ptw_count` |
| `RRC_FOOTPRINT,STLB_NON_COMPULSORY_<L2\|LLC\|DRAM>_BOUND,cpu,<cpu>` | 7×W matrix of `rrc{0,1,2,4,8,16,32}` × `footprint 1..STLB_PTES_PER_BLOCK` for non-compulsory STLB evictions |

---

## 5. STLB Block Modes (`analysis`, `detail`, `sparsity`) & Parallel Shadow STLBs

Let `<MODE_PREFIX>` be:
- `SHADOW_STLB` (`analysis` mode, suffix `""`)
- `STLB_DETAIL` (`detail` mode, suffix `_detail`)
- `STLB_SPARSITY` (`sparsity` mode, suffix `_sparsity`)
- `STLB_DECOUPLED` (`decoupled` mode, suffix `_decoupled`)

### 5.1 Core Block & Effective Footprint Metrics
| CSV Key / Table | Formula / Description |
|---|---|
| `Core_<cpu>_<SHADOW_STLB\|STLB>_hits<suffix>` / `_misses<suffix>` | STLB block lookup hits & misses |
| `Core_<cpu>_<MODE_PREFIX>_rrc<suffix>` | Evicted sector RRC histogram (`1, 2, 4, 8, 16, 32+`) |
| `Core_<cpu>_<MODE_PREFIX>_block_footprint_evictions` | Evicted blocks with `accessed_mask != 0` |
| `Core_<cpu>_<MODE_PREFIX>_block_footprint` | Histogram (`1..W`) of distinct accessed PTEs per evicted block |
| `Core_<cpu>_<MODE_PREFIX>_valid_entries_on_eviction` | Histogram (`0..W`) of valid PTEs per evicted block |
| `Core_<cpu>_<MODE_PREFIX>_effective_footprint_ptes` | Average accessed PTEs per evicted block: $\frac{\sum_{f=1}^{W} f \cdot \text{fp}[f]}{\text{evictions}}$ |
| `Core_<cpu>_<MODE_PREFIX>_effective_footprint_pct` | Slot utilization: $100 \times \frac{\text{effective\_footprint\_ptes}}{W}$ |
| `Core_<cpu>_<MODE_PREFIX>_effective_footprint_vs_valid_pct` | Valid-entry utilization: $100 \times \frac{\sum_{f=1}^{W} f \cdot \text{fp}[f]}{\sum_{v=1}^{W} v \cdot \text{valid}[v]}$ |
| `<MODE_PREFIX>_VALID_FOOTPRINT_MATRIX,<cpu>` | `(W+1)×(W+1)` joint matrix of `(valid 0..W) × (fp0..fpW)` |

### 5.2 Mode-Specific Prefill & Sparsity Counters
- **`detail` mode**:
  - `Core_<cpu>_STLB_detail_prefilled_ptes_total`
  - `Core_<cpu>_STLB_detail_prefilled_ptes_hit`
  - `Core_<cpu>_STLB_detail_prefilled_accuracy_percent`
- **`sparsity` mode**:
  - `Core_<cpu>_STLB_sparsity_cross_subblock_count` — non-contiguous PTEs pulled across sub-block boundaries within the 8-PTE leaf PT line
  - `Core_<cpu>_STLB_sparsity_hit_where_filter` — vector over `pwc, l1d, l2c, llc, dram` showing which cache supplied the footprint filter
  - `Core_<cpu>_STLB_sparsity_existing_way_choosen` / `_invalid_way_choosen` / `_lru_way_choosen` — way-selection breakdown
  - `Core_<cpu>_STLB_sparsity_random_pte_evictions` — intra-sector random slot evictions when all slots were valid and accessed
  - `Core_<cpu>_STLB_sparsity_prefilled_ptes_total` / `_hit` / `_accuracy_percent`
- **`analysis` mode (Parallel Shadow STLBs for `N ∈ {2, 4, 8}` PTEs/block at equal total PTE capacity `sets = NUM_SET / N`)**:
  - Legacy shadow: `Core_<cpu>_SHADOW_STLB_prefilled_ptes_total`, `_hit`, `_accuracy_percent`
  - Per-size (`tag = SHADOW_STLB_<N>pte`):
    - `Core_<cpu>_<tag>_sets`, `_ways`, `_hits`, `_misses`, `_rrc`, `_block_footprint_evictions`
    - `Core_<cpu>_<tag>_block_footprint` (`1..N`), `_valid_entries_on_eviction` (`0..N`)
    - `Core_<cpu>_<tag>_effective_footprint_ptes`, `_pct`, `_vs_valid_pct`
    - `<tag>_VALID_FOOTPRINT_MATRIX,<cpu>`
    - `Core_<cpu>_<tag>_prefilled_ptes_total`, `_prefilled_ptes_hit`, `_prefilled_ptes_evicted_unused`, `_prefilled_accuracy_percent`, `_prefilled_waste_percent`
    - `RRC_FOOTPRINT,<tag>_NON_COMPULSORY_<L2|LLC|DRAM>_BOUND,cpu,<cpu>`

---

## 6. SAFAR Decoupled Variable-Width Sectored STLB (`DECOUPLED_STLB`) Metrics

Emitted when `stlb_block_mode == STLB_BLOCK_DECOUPLED` (`src/decoupled_stlb.cc:print_csv_stats`).
Prefix: `Core_<cpu>_DECOUPLED_STLB_`

### 6.1 Configuration Scalars
`num_sets`, `num_tag_ways`, `num_data_ways`, `sector_width`, `initial_insertion_width`, `lookup_latency`, `rrip_bits`.

### 6.2 Lookup Statistics
| Key | Description |
|---|---|
| `accesses` | Total committed demand lookups (`pte_hits + sector_hit_pte_misses + sector_misses`) |
| `pte_hits` | Both sector tag and requested PTE offset matched |
| `sector_hits` | Sector tag matched (`pte_hits + sector_hit_pte_misses`) |
| `sector_hit_pte_misses` | Sector tag matched, but requested PTE offset was absent (triggers sector expansion) |
| `sector_misses` | Sector tag absent (triggers new sector insertion) |
| `total_misses` | `sector_hit_pte_misses + sector_misses` |

### 6.3 Allocation & Insertion Width Statistics
| Key | Description |
|---|---|
| `sector_insertions` | New sectors installed (Path B) |
| `sector_expansions` | Existing sectors expanded with a newly demanded PTE offset (Path A) |
| `partial_initial_fills` | New sector insertions where fewer than `initial_insertion_width` valid PTEs existed in the page table |
| `duplicate_fill_avoided` | Concurrent fills avoided because the VPN was already installed on recheck |
| `allocation_failures` | Defensive counter (should always be `0`) |
| `requested_insertion_width_hist` (`1..W`) | Histogram of configured requested width on sector insertion |
| `actual_insertion_width_hist` (`1..W`) | Histogram of actual number of valid PTEs installed on sector insertion |

### 6.4 Two-Level Replacement & Pressure Statistics
| Key | Description |
|---|---|
| `pte_level_evictions` | Level-1 fine-grained single-PTE evictions (`evict_pte()`) |
| `sector_level_evictions` | Level-2 Tag-Directory-triggered sector evictions (`evict_sector()`); equals `tag_pressure_events + combined_pressure_events` |
| `pte_evictions_due_to_sector_replacement` | Total resident PTEs invalidated as part of `evict_sector()` |
| `sector_invalidations_due_to_last_pte_eviction` | Sectors whose tag was automatically invalidated when their final remaining PTE was evicted via `evict_pte()` |
| `sector_level_eviction_width_hist` (`1..W`) | Histogram of how many valid PTEs (`1..W`) were wiped out on each `evict_sector()` call (excludes last-PTE contractions and end-of-ROI flushes; bin `W` = full-width sectors wiped out by tag eviction) |
| `tag_pressure_events` | Case 5: Tag Directory full while sufficient free data slots exist |
| `data_pressure_events` | Case 2 & Case 4: Data/Aux pool exhausted while no tag eviction is needed |
| `combined_pressure_events` | Case 6: Both Tag Directory and Data/Aux pool exhausted |
| `additional_pte_evictions_after_sector_eviction` | Extra `evict_pte()` calls needed in Case 6 after `evict_sector()` |
| `reverse_owner_lookups` | Bitmap-column reverse owner scans invoked during `evict_pte()` and `invalidate_vpn()` |

### 6.5 Occupancy & Pressure-Point Slack Statistics
Sampled periodically every `occupancy_sample_interval` (default `1,000`) demand accesses plus ROI end:

| Key | Description |
|---|---|
| `occupancy_samples` | Total occupancy snapshots taken |
| `tag_directory_utilization_pct` | `100.0 * sampled_valid_tags_sum / sampled_total_tag_slots_sum` |
| `data_array_utilization_pct` | `100.0 * sampled_valid_ptes_sum / sampled_total_data_slots_sum` |
| `average_ptes_per_resident_sector` | `sampled_valid_ptes_sum / sampled_valid_tags_sum` |
| `resident_sector_occupancy_hist` (`1..W`) | Snapshot distribution of resident sector widths (`1..W`) |
| `avg_free_pte_slots_at_tag_pressure` / `free_pte_slots_at_tag_pressure_hist` (`0..D`) | Free data slots remaining when Tag Directory is full (Cases 5 & 6) |
| `avg_free_tag_slots_at_data_pressure` / `free_tag_slots_at_data_pressure_hist` (`0..T`) | Free tag slots remaining when Data Array triggers PTE replacement (Cases 2 & 4) |

### 6.6 Sector Lifetime & Demand-Access Footprint Statistics
Recorded when a sector completes its lifetime (tag eviction, last-PTE contraction, invalidation, or ROI-end flush):

| Key | Description |
|---|---|
| `completed_sectors` | Total sectors whose lifetime completed |
| `avg_sector_initial_width` | Mean initial installed PTE width |
| `avg_sector_max_resident_width` / `sector_max_resident_width_hist` (`1..W`) | Peak simultaneously resident PTE count across sector lifetime |
| `avg_sector_distinct_offsets_accessed` / `sector_distinct_offsets_accessed_hist` (`0..W`) | Distinct intra-sector offsets ever demanded before eviction (accounts for expansions & contractions; `0` only for warm-carryover sectors unhit in ROI) |
| `avg_sector_expansion_count` | Mean post-insertion expansions per sector |
| `avg_sector_contraction_count` | Mean PTE-level contractions per sector |
| `avg_sector_lifetime_cycles` | Mean cycles from install (or ROI start) to eviction |

### 6.7 Per-Refill-Source Breakdown (`<SRC> ∈ {OTHER, L2, LLC, DRAM}`)
For each `<SRC>`:
- `refill_<SRC>_installs`
- `refill_<SRC>_sector_evictions`
- `refill_<SRC>_pte_evictions`
- `refill_<SRC>_evicted_rereference_sum`
- `refill_<SRC>_avg_evicted_rereference`
- `refill_<SRC>_avg_evicted_occupancy`

### 6.8 Analytical Hardware Storage Accounting (Excludes Simulator Metadata & `sizeof()`)
- `hw_tag_directory_bits` = `sets × tag_ways × (sector_tag_bits + data_ways + 1)`
- `hw_aux_directory_bits` = `sets × data_ways × (1 + log2(sector_width))`
- `hw_data_array_bits` = `sets × data_ways × pte_payload_bits`
- `hw_total_raw_bits`, `hw_total_raw_bytes`, `hw_total_raw_kib`
- `hw_replacement_meta_bits` (`ceil(log2(ways))` per way for LRU, `rrip_bits` per way for SRRIP)
- `hw_asid_meta_bits` (`sets × tag_ways × asid_bits` if ASID enabled, else `0`)
- `hw_total_with_meta_bits`

### 6.9 Decoupled Pollution Keys
Emitted both under `Core_<cpu>_DECOUPLED_STLB_*` and mirrored into the unified `Core_<cpu>_STLB_pollution_*` section (see Section 7):
`spec_ptes_inserted`, `spec_ptes_hit`, `spec_ptes_evicted_unused`, `spec_pte_accuracy_pct`, `spec_pte_waste_pct`, `spec_displaced_ptes`, `spec_displaced_demanded_ptes`, `direct_pollution_misses`, `direct_pollution_miss_pct`, `demand_ptes_evicted`, `dead_demand_evictions`, `dead_demand_eviction_pct`, `dead_entry_displacements`, `dead_entry_pollution_misses`, `dead_entry_pollution_miss_pct`.

---

## 7. Unified Cross-Design STLB Pollution Metrics (All 4 Pillars)

Tracked by `CACHE::StlbPollutionTracker` (`inc/cache.h`, `src/cache.cc`) and emitted under **`Core_<cpu>_STLB_pollution_`** across **ALL** STLB designs (`analysis`/baseline/`P2TLB`, `detail`, `sparsity`, `decoupled`).

### 7.1 Pillar 1 — Direct Speculative Displacement Filter (Srinath HPCA'07 Style)
Tracks valid PTEs `B` **directly evicted purely to make room for a speculative entry**, and counts how many later suffer a demand miss:
- **Prefetched STLB (`P2TLB=1` / `PREFETCH` fills into `STLB.block[][]`)**: A prefetch overwrites a valid entry `B` (`tag != pf_addr`).
- **Decoupled STLB (`init_width > 1`)**:
  - In **Case 4** (free tag, `free_aux < needed`): the demanded PTE requires `demand_deficit = (free_aux == 0 ? 1 : 0)` eviction — that first eviction is unavoidable normal demand replacement and is **not** counted as speculative. Every subsequent eviction (`k >= demand_deficit`) exists solely for speculative neighbors and **is** counted.
  - In **Case 6** (tag & data full): `evict_sector()` frees the tag and $\ge 1$ slot for the demanded PTE, so **every** extra `evict_pte()` call after `evict_sector()` is counted.
- Erased from the tracking set on first demand miss (prevents MSHR double-counting) or on re-insertion/hit before missing.
- *(For fixed-width `detail`/`sparsity` modes, whole sector ways are evicted on demand tag misses rather than per-neighbor evictions, so Pillar 1 is `0` while Pillars 2 & 3 capture their pollution.)*

### 7.2 Pillar 2 — Speculative PTE Waste (Unused Residency)
Tracks every speculative (prefetched / prefilled) PTE installed during ROI:
- `spec_ptes_inserted`: total speculative PTEs installed.
- `spec_ptes_hit`: speculative PTEs that received $\ge 1$ demand hit before eviction (counted once per PTE).
- `spec_ptes_evicted_unused`: speculative PTEs evicted during ROI without ever receiving a demand hit (excludes end-of-ROI flush).
- `spec_pte_accuracy_pct = 100.0 * spec_ptes_hit / spec_ptes_inserted`.
- `spec_pte_waste_pct = 100.0 * spec_ptes_evicted_unused / spec_ptes_inserted`.

### 7.3 Pillar 3 — Counterfactual Pollution vs. Equal-PTE-Capacity Demand-Only 1-PTE LRU STLB
Runs a synchronized shadow reference STLB (1 PTE/entry, plain LRU, demand-only, **same total PTE capacity** as the evaluated STLB, e.g. `256 × 6 = 1,536` PTEs) on the exact same committed demand STLB access stream:

| Evaluated STLB | Shadow Demand-Only Baseline | Outcome |
|---|---|---|
| HIT | HIT | Normal hit in both |
| MISS | MISS | Normal miss in both (reference fills on PTW return in `fill_cache()`) |
| **HIT** | **MISS** | **`saved_misses++`** (reference immediately inserts VPN so future hits aren't double-counted) |
| **MISS** | **HIT** | **`induced_misses++`** (miss caused by design's pollution/fragmentation/policy vs. plain equal-capacity baseline) |

- On the plain 1-PTE baseline (`analysis`, `no` pref, `P2TLB=0`), both STLBs are bit-for-bit identical, giving exact **`induced_misses == 0`** and **`saved_misses == 0`** (sanity check).
- Captures **both** direct speculative evictions and **indirect** pollution (unused speculative PTEs occupying slots, fixed-sector tag conflicts, or tag-pressure evictions), while ignoring displacements whose victim would have been evicted by the plain baseline anyway.

### 7.4 Pillar 4 — Normal (Demand-Side / Dead-on-Arrival) Pollution
Measures **non-speculative pollution** (active on the plain 1-PTE baseline as well as all sectored/prefetched designs) where one-time-use / streaming **demanded** pages kick out reusable pages for nothing:

- Every ROI-installed demanded PTE `X` gets a unique `demand_id > 0` and records the valid victim VPN(s) `V` it evicted upon arrival (speculative PTEs have `demand_id = 0` — zero overlap with Pillars 1–2).
- If `X` receives $\ge 1$ subsequent demand hit (`demand_reused = true`): `X` proved useful; all its victim tracking is discarded (zero false positives).
- If `X` is evicted with **0 subsequent demand hits** (excluding end-of-ROI flush):
  - `dead_demand_evictions++`.
  - **Sub-case A (victim missed while `X` was live & untouched)**: credited now to `dead_entry_displacements` and `dead_entry_misses`.
  - **Sub-case B (victim hasn't missed yet)**: promoted to `displaced_by_dead_vpns` and credited to `dead_entry_displacements`; if `V` later suffers a demand STLB miss, `dead_entry_misses++` and `V` is erased.

### 7.5 Complete Pollution CSV Key Table (`Core_<cpu>_STLB_pollution_*`)

| CSV Key | Pillar | Formula / Meaning |
|---|---|---|
| `ref_sets`, `ref_ways` | 3 | Geometry of equal-PTE-capacity demand-only reference STLB |
| `demand_accesses` | 3 | Committed demand STLB accesses (`eval_hits + eval_misses`) |
| `eval_hits`, `eval_misses` | 3 | Evaluated STLB demand hits & misses |
| `baseline_hits`, `baseline_misses` | 3 | Reference demand-only 1-PTE LRU baseline hits & misses |
| `induced_misses` | 3 | `(eval MISS && baseline HIT)` |
| `saved_misses` | 3 | `(eval HIT && baseline MISS)` |
| `net_misses_saved` | 3 | `saved_misses - induced_misses` (`== baseline_misses - eval_misses`) |
| `induced_miss_pct` | 3 | `100.0 * induced_misses / eval_misses` |
| `direct_spec_displacements` | 1 | Valid PTEs directly evicted by speculative fills |
| `direct_misses` | 1 | Demand STLB misses on speculatively displaced VPNs |
| `direct_miss_pct` | 1 | `100.0 * direct_misses / eval_misses` |
| `spec_ptes_inserted` | 2 | Total speculative PTEs installed in ROI |
| `spec_ptes_hit` | 2 | Speculative PTEs hit by $\ge 1$ demand lookup |
| `spec_ptes_evicted_unused` | 2 | Speculative PTEs evicted unused (excludes flush) |
| `spec_pte_accuracy_pct` | 2 | `100.0 * spec_ptes_hit / spec_ptes_inserted` |
| `spec_pte_waste_pct` | 2 | `100.0 * spec_ptes_evicted_unused / spec_ptes_inserted` |
| `demand_ptes_evicted` | 4 | ROI-installed demanded PTEs evicted (excludes flush) |
| `dead_demand_evictions` | 4 | Demanded PTEs evicted with 0 subsequent demand hits |
| `dead_demand_eviction_pct` | 4 | `100.0 * dead_demand_evictions / demand_ptes_evicted` |
| `dead_entry_displacements` | 4 | Valid PTEs displaced by demanded PTEs that died with 0 hits |
| `dead_entry_misses` | 4 | Demand misses on PTEs displaced by dead demand entries |
| `dead_entry_miss_pct` | 4 | `100.0 * dead_entry_misses / eval_misses` |

### 7.6 Sample Verified Pollution Results (`bc-0.trace.gz`, 500k Warmup + 3M ROI)

| STLB Design | Eval Misses | Base Misses | Induced Misses (% eval) | Saved Misses | Net Saved | Direct Spec Misses | Spec Acc / Waste | Dead-Demand Evictions (%) | Dead-Entry Misses (% eval) |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| **Baseline 1-PTE** (`analysis`, `no` pref) | 19,800 | 19,800 | **0 (0.00%)** | 0 | 0 | 0 (0.00%) | — | 1,387 / 18,265 (7.59%) | **1,319 (6.66%)** |
| **Decoupled `init=2`** `(LRU, LRU)` | 16,263 | 19,800 | 1,016 (6.25%) | 4,553 | +3,537 | 839 (5.16%) | 89.76% / 10.07% | 1,030 / 15,047 (6.85%) | **910 (5.60%)** |
| **Decoupled `init=4`** `(RRIP, RRIP)` | 11,461 | 19,800 | 883 (7.70%) | 9,222 | +8,339 | 2,413 (21.05%) | 88.66% / 11.22% | 1,076 / 10,740 (10.02%) | **837 (7.30%)** |

---

## 8. Sector Repeat, Reuse Distance, PC Footprint & SAFAR Cost Predictor Metrics

Emitted by `SectorTracker::print_csv_stats()` and `SafarCostPredictor::print_csv_stats()` (`src/sector_analysis.cc`).

### 8.1 Sector Repeatability Scalars (`Core_<cpu>_sector_repeat_*`)
- `unique_sectors`: distinct sector tags that suffered $\ge 1$ STLB miss
- `sectors_with_ge2_misses`, `sectors_with_ge3_misses`: sectors missing $\ge 2$ or $\ge 3$ times
- `total_miss_events_repeated_sectors`, `llc_events_repeated_sectors`, `dram_events_repeated_sectors`
- `sectors_with_ge2_expensive_refills`, `sectors_with_ge3_expensive_refills` (LLC/DRAM-bound)
- `same_offset_repeat_misses`, `diff_offset_repeat_misses`: whether repeat misses target the same or different intra-sector offset

### 8.2 Sector Histograms & PC Characterization Tables
| Table Name | Columns / Description |
|---|---|
| `SECTOR_MISS_FREQUENCY_HISTOGRAM,cpu,<cpu>` | `episodes (1,2,3-4,5-8,9-16,17-32,33+), unique_sectors, l2_events, llc_events, dram_events` |
| `SECTOR_NORMAL_SET_REUSE_DISTANCE,cpu,<cpu>` | Per-set reuse distance bins (`0..64+`) across `all_sectors, l2_cheap, llc_costly, dram_costly` |
| `SECTOR_POST_EVICTION_SET_REUSE_DISTANCE,cpu,<cpu>` | Post-eviction set reuse distance bins (`0..65+`) by refill source |
| `STLB_EVICTION_FOOTPRINT_BY_SOURCE_ALL,cpu,<cpu>` | Eviction footprint (`1..W`) by refill source (all evictions) |
| `STLB_EVICTION_FOOTPRINT_BY_SOURCE_REPEAT_GE2` / `_GE3` | Same breakdown restricted to sectors with $\ge 2$ / $\ge 3$ misses |
| `PC_FILL_LEVEL_FOOTPRINT_HISTOGRAM_UNIQUE_PCS,cpu,<cpu>` | Unique PC counts per category (`All_PCs`, `All_Repeating_PCs`, `Top_10/15/30_Repeating`) × source (`ALL,L2,LLC,DRAM`) × `fp1..fpW` |
| `PC_FILL_LEVEL_FOOTPRINT_HISTOGRAM_EVENTS,cpu,<cpu>` | Aggregate eviction event counts for the same PC categories × source × `fp1..fpW` |

### 8.3 SAFAR Cost Predictor Metrics (`SAFAR_PREDICTOR_*,cpu,<cpu>,<val>`)
- **Confusion matrix & rates**: `EVALUATED`, `TP`, `FP`, `FN`, `TN`, `ACCURACY`, `PRECISION`, `RECALL`, `F1`, `FPR`, `FNR`
- **Per-source prediction breakdown**: `<L2|LLC|DRAM>_TOTAL`, `_PRED_CHEAP`, `_PRED_COSTLY`
- **Student table dynamics**: `STUDENT_STATE_<0..3>`, `STUDENT_INCREMENTS`, `STUDENT_DECREMENTS`, `STUDENT_NEUTRALS`, `STUDENT_SAT_0`, `STUDENT_SAT_3`, `STUDENT_COLLISIONS`
- **Teacher table dynamics**: `TEACHER_MARGIN_X`, `TEACHER_UPDATES`, `TEACHER_CORRECT_NO_UPDATE`, `TEACHER_L2_DECREMENTS`, `TEACHER_LLC_INCREMENTS`, `TEACHER_DRAM_INCREMENTS`, `TEACHER_BELOW_128`, `TEACHER_EQUAL_128`, `TEACHER_ABOVE_128`
- **Accounting & residual**: `INSTALLATIONS`, `ELIGIBLE_EVICTIONS`, `SKIPPED_INVALID_SOURCE`, `SKIPPED_EMPTY`, `RESIDUAL_RESIDENT`, `RESIDUAL_PRED_CHEAP`, `RESIDUAL_PRED_COSTLY`, `RESIDUAL_LEAF_<L2|LLC|DRAM>`

---

## 9. LAMP & Pipeline Translation Stall Metrics

Emitted by `LampSystem::print_csv_stats()` (`src/lamp.cc`). Prefix: `Core_<cpu>_` (and per-side `Core_<cpu>_<ITLB|DTLB>_`).

### 9.1 Configuration Scalars
`lamp_config` (`B0`, `B1`, `L0`, `L1`), `lamp_enabled`, `stlb_enabled`, `realistic_ptw`, `ptw_start_level`, `lamp_start_level`.

### 9.2 Per-Side (`ITLB`, `DTLB`) & Core-Combined Translation Metrics
| CSV Key | Description |
|---|---|
| `tlb_filled_by_lamp` / `tlb_filled_by_ptw` / `tlb_fill_source` | Translations satisfied by LAMP vs. conventional PTW (`lamp, ptw, total`) |
| `lamp_hit_where` | Vector over `l1, l2, llc, miss` showing where speculative LAMP probes hit |
| `walks_canceled_by_lamp` | In-flight PTWs canceled because LAMP returned first |
| `ptw_requests_avoided` | Radix walk memory requests eliminated via cancellation |
| `ptw_cancel_stage` | Per-side vector over `PML4, PDP, PD, Leaf` showing walk stage at cancellation |
| `avg_tlb_miss_service_latency` | End-to-end L1 TLB miss service latency (includes STLB latency when STLB is enabled) |
| `avg_walk_service_latency` | Mean latency of completed walks / LAMP lookups |
| `avg_lamp_lookup_latency` / `avg_ptw_walk_latency` | Per-side mean LAMP lookup vs. PTW walk latency |

### 9.3 LAMP Data-Cache Pollution & Pipeline Stalls
| CSV Key | Description |
|---|---|
| `leaf_pte_data_evictions` | Data cache lines displaced by LAMP leaf-PTE lines |
| `leaf_pte_evictions` | LAMP leaf-PTE lines evicted from the cache hierarchy |
| `leaf_pte_pollution_misses` | Subsequent demand data misses on lines displaced by LAMP leaf-PTEs |
| `rob_head_translation_wait_cycles` | Cycles the ROB head stalled waiting on address translation |
| `rob_head_data_wait_cycles` | Cycles the ROB head stalled waiting on data |
| `rob_head_translation_and_data_wait_cycles` | Cycles the ROB head waited on both translation and data |
| `frontend_starvation_cycles` | Cycles frontend fetch starved |
| `ifetch_translation_stall_cycles` / `ifetch_data_stall_cycles` | Frontend stall cycles due to instruction translation vs. I-cache data |

---

## 10. STLB Miss Stream & VPN Delta Learnability Metrics

Emitted inside `STLB_MISS_STREAM_CSV_BEGIN` ... `STLB_MISS_STREAM_CSV_END` (`src/stlb_miss_analysis.cc`).
Prefix: `Core_<cpu>_stlb_miss_stream_`

### 10.1 Section 1 — Overview, Coverage & Entropy
- **Counts**: `total_misses`, `unique_pcs`, `active_pcs_ge2_misses`, `global_total_deltas`, `per_pc_total_deltas`
- **Unique deltas**: `global_unique_deltas`, `per_pc_unique_deltas_sum`, `per_pc_unique_deltas_avg`, `per_pc_unique_deltas_max`
- **Dominant delta & Top-K coverage**: `global_most_freq_<delta|count|pct>`, `per_pc_dominant_<delta|count|pct>`, `per_pc_top1_cov_pct`, `{global,per_pc}_top{4,8,16}_cov_pct`
- **Sign distribution**: `{global,per_pc}_{pos,neg,zero}_{count,pct}`
- **Conditional entropies (bits)**: `global_entropy_bits` $H(\Delta)$, `per_pc_entropy_o0_bits` $H(\Delta \mid \text{PC})$, `per_pc_entropy_o1_bits` $H(\Delta \mid \text{PC}, \Delta_1)$, `per_pc_entropy_o2_bits` $H(\Delta \mid \text{PC}, \Delta_2, \Delta_1)$

### 10.2 Section 2 — Signed VPN Delta Bucket Distributions (2-row vectors)
Keys: `delta_bucket_global_count`, `delta_bucket_global_pct`, `delta_bucket_per_pc_count`, `delta_bucket_per_pc_pct`.
Buckets: `0`, `+1`, `-1`, `+[2..7]`, `-[2..7]`, `+[8..63]`, `-[8..63]`, `+[64..511]`, `-[64..511]`, `>=[+512]`, `<=[-512]`.

### 10.3 Section 3 — Learnability & Boolean Clause Compression
- **Predictability**: `predictability_o0_pct` (PC), `predictability_o1_pct` (PC + $\Delta_1$), `predictability_o2_pct` (PC + $\Delta_2, \Delta_1$)
- **Order-1 & Order-2 table vs. Boolean clause storage**: `o{1,2}_states`, `o{1,2}_clauses`, `o{1,2}_rule_compression`, `o{1,2}_conv_table_bits`, `o{1,2}_boolean_clause_bits`, `o{1,2}_bit_savings`

---

## 11. Master Algebraic Validation Checklist & Source Code Map

### Key Invariants for Automated Verification
1. **Decoupled STLB lookup identities**:
   - `accesses == pte_hits + sector_hit_pte_misses + sector_misses`
   - `sector_hits == pte_hits + sector_hit_pte_misses`
   - `total_misses == sector_hit_pte_misses + sector_misses`
2. **Decoupled STLB tag eviction width identities**:
   - $\sum_{w=1}^{W} \text{sector\_level\_eviction\_width\_hist}[w] == \text{sector\_level\_evictions} == \text{tag\_pressure\_events} + \text{combined\_pressure\_events}$
   - $\sum_{w=1}^{W} w \cdot \text{sector\_level\_eviction\_width\_hist}[w] == \text{pte\_evictions\_due\_to\_sector\_replacement}$
3. **Unified STLB pollution identities (all designs)**:
   - `demand_accesses == eval_hits + eval_misses == baseline_hits + baseline_misses`
   - `baseline_misses - eval_misses == saved_misses - induced_misses == net_misses_saved`
   - `spec_ptes_hit + spec_ptes_evicted_unused <= spec_ptes_inserted`
   - `direct_misses <= direct_spec_displacements`
   - `dead_demand_evictions <= demand_ptes_evicted`
   - `dead_entry_misses <= dead_entry_displacements`
   - Plain 1-PTE baseline (`analysis`, `no` pref, `P2TLB=0`): `induced_misses == 0`, `saved_misses == 0`, `direct_misses == 0`, `spec_ptes_inserted == 0`.

### Source Code Map
| File | Metrics Implemented |
|---|---|
| `src/main.cc` | Core/branch, cache/TLB hierarchy, PTW, STLB block/shadow/effective-footprint, unified pollution stdout & CSV orchestration |
| `inc/block.h`, `inc/cache.h`, `src/cache.cc` | Cache/TLB footprints, RRC, `ShadowStlbBlock` (2/4/8 PTEs), `STLB_BLOCK_DETAIL`, `STLB_BLOCK_SPARSITY`, `StlbPollutionTracker` (all 4 pillars) |
| `inc/decoupled_stlb.h`, `src/decoupled_stlb.cc` | Full SAFAR Decoupled STLB engine, lookup/allocation/replacement/occupancy/lifetime/refill/storage/pollution stats |
| `inc/sector_analysis.h`, `src/sector_analysis.cc` | `SectorTracker` repeatability, reuse distances, PC footprint tables, `SafarCostPredictor` |
| `inc/lamp.h`, `src/lamp.cc` | LAMP fills, cancellations, service latencies, leaf-PTE cache pollution, ROB & frontend stalls |
| `inc/stlb_miss_analysis.h`, `src/stlb_miss_analysis.cc` | STLB miss stream VPN delta distributions, entropies, Order-0/1/2 predictability & clause compression |
| `tests/test_decoupled_stlb.cc` | 22 deterministic unit tests verifying Decoupled STLB invariants, LRU/RRIP policies, eviction-width histograms, and pollution tracking |
