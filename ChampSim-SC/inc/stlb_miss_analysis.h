#ifndef STLB_MISS_ANALYSIS_H
#define STLB_MISS_ANALYSIS_H

#include <cstdint>
#include <iostream>
#include <iomanip>
#include <map>
#include <unordered_map>
#include <vector>
#include <string>
#include <utility>

// =============================================================================
// Modular Per-PC STLB Miss Stream & Signed VPN Delta Analysis Framework
// =============================================================================
//
// BEGINNER'S GUIDE TO KEY CONCEPTS IN THIS FILE:
//
// 1. Virtual Page Number (VPN) & Signed VPN Delta:
//    - When a program accesses memory, the CPU translates a Virtual Address (VA)
//      into a Physical Address (PA) at page granularity (e.g., 4 KB pages).
//    - The Virtual Page Number is: VPN = VA >> 12 (for 4 KB pages).
//    - When an instruction at Program Counter (PC) misses in the STLB on page
//      VPN_prev and later misses on page VPN_curr, the "Signed VPN Delta" is the
//      jump distance in pages between consecutive misses:
//          Delta = VPN_curr - VPN_prev
//      For example, Delta = +1 means the program stepped forward to the very
//      next contiguous virtual page; Delta = -8 means it stepped backward 8 pages.
//
// 2. Top-K Delta Coverage (Top-4, Top-8, Top-16):
//    - A single instruction (PC) might theoretically jump by hundreds of different
//      delta values over a run, but in practice a few dominant strides usually
//      account for almost all misses.
//    - "Top-K Coverage" is the percentage of all delta transitions for a PC that
//      are captured by its K most frequent delta values:
//          Top-K Coverage (%) = 100 * (Sum of counts of top K deltas) / (Total deltas)
//    - Example: If Top-4 coverage is 96%, a prefetcher or predictor that only
//      knows the 4 most common deltas for that PC can cover 96% of its misses!
//
// 3. Active Bits (Bit-Plane Sparsity):
//    - A full VPN is 36+ bits wide, so a raw delta stored in a standard table
//      normally reserves 36 to 64 bits.
//    - However, if a PC only ever produces small deltas like {+1, +2, +3}, only
//      the lowest 2 magnitude bits (bit 0 for value 1, bit 1 for value 2) ever
//      turn on (become 1). The upper 60+ bits are permanently 0!
//    - "Active Bits" counts how many bit positions in |Delta| (plus 1 sign bit if
//      the PC mixes positive and negative deltas) EVER change for that PC.
//    - Fewer active bits mean a Boolean logic circuit (or Tsetlin Machine clause)
//      needs far fewer input/output literals than a full-width table.
//
// 4. Shannon Entropy in Bits (H0, H1, H2):
//    - Entropy measures the "randomness" or "unpredictability" of the delta stream,
//      expressed as the minimum average number of binary yes/no questions (bits)
//      needed to guess the next delta:
//          H = - Sum_over_all_deltas [ P(delta) * log2( P(delta) ) ]
//      where P(delta) = (count of delta) / (total deltas).
//    - Intuition for Entropy values:
//        * H = 0.000 bits -> 100% deterministic! The PC always jumps by the exact
//                            same delta (e.g., always +1). Zero uncertainty.
//        * H = 1.000 bit  -> Equivalent to a fair coin toss between 2 equally
//                            likely deltas (e.g., 50% +1 and 50% +2).
//        * H = 2.000 bits -> Equivalent to choosing uniformly among 2^2 = 4 deltas.
//        * H = K bits     -> Equivalent to choosing uniformly among 2^K deltas.
//    - Conditional Entropy (H1 and H2):
//        * H0 = H(Delta_t | PC):
//               Uncertainty when we only know WHICH instruction (PC) missed.
//        * H1 = H(Delta_t | PC, Delta_{t-1}):
//               Remaining uncertainty when we ALSO know the PC's previous delta.
//        * H2 = H(Delta_t | PC, Delta_{t-2}, Delta_{t-1}):
//               Remaining uncertainty when we know the PC's last TWO deltas.
//      If H0 is high (e.g., 3.8 bits) but H2 drops to 0.0 bits, it proves the
//      PC follows a repeating multi-delta cycle (a learnable sequence pattern!).
// =============================================================================

// Signed VPN delta magnitude bucket categories for coarse distribution overview
enum VpnDeltaBucket {
    DELTA_BUCKET_ZERO = 0,       // delta == 0 (same VPN repeat miss)
    DELTA_BUCKET_POS_1,          // delta == +1 (next sequential page)
    DELTA_BUCKET_NEG_1,          // delta == -1 (previous sequential page)
    DELTA_BUCKET_POS_2_7,        // +2 <= delta <= +7 (within same 8-PTE cache line group)
    DELTA_BUCKET_NEG_2_7,        // -7 <= delta <= -2
    DELTA_BUCKET_POS_8_63,       // +8 <= delta <= +63
    DELTA_BUCKET_NEG_8_63,       // -63 <= delta <= -8
    DELTA_BUCKET_POS_64_511,     // +64 <= delta <= +511 (within single page-table page)
    DELTA_BUCKET_NEG_64_511,     // -511 <= delta <= -64
    DELTA_BUCKET_POS_LARGE,      // delta >= +512 (large forward jump across PT pages)
    DELTA_BUCKET_NEG_LARGE,      // delta <= -512 (large backward jump across PT pages)
    NUM_VPN_DELTA_BUCKETS
};

// Core Per-PC Signed VPN Delta Characterization Metrics
struct PCDeltaCharacterization {
    uint64_t unique_deltas = 0;         // 1. Number of distinct signed VPN deltas observed for this PC
    int64_t  most_freq_delta = 0;       // 2. The single most common signed VPN delta for this PC
    uint64_t most_freq_count = 0;       //    How many times that most common delta occurred
    double   most_freq_pct = 0.0;       //    Percentage of this PC's deltas equal to most_freq_delta (= Top-1 coverage)
    uint64_t top4_count = 0;            // 3. Cumulative occurrences of the 4, 8, and 16 most frequent deltas
    uint64_t top8_count = 0;
    uint64_t top16_count = 0;
    double   top4_coverage_pct = 0.0;   //    Percentage of all deltas covered by the Top-4 most frequent deltas
    double   top8_coverage_pct = 0.0;   //    Percentage of all deltas covered by the Top-8 most frequent deltas
    double   top16_coverage_pct = 0.0;  //    Percentage of all deltas covered by the Top-16 most frequent deltas
    uint64_t pos_count = 0;             // 4. Direction breakdown: count of positive (delta > 0),
    uint64_t neg_count = 0;             //    negative (delta < 0), and zero (delta == 0) page jumps
    uint64_t zero_count = 0;
    double   pos_pct = 0.0;             //    Percentage of deltas that are > 0 (forward page jumps)
    double   neg_pct = 0.0;             //    Percentage of deltas that are < 0 (backward page jumps)
    double   zero_pct = 0.0;            //    Percentage of deltas that are == 0 (same page repeat misses)
    double   delta_entropy = 0.0;       // 5. Shannon entropy H(Delta | PC) in bits (0 = completely predictable)
};

// Summary metrics comparing Conventional Correlation Tables vs. Boolean Clauses
struct ClauseVsTableMetrics {
    uint64_t distinct_order1_states = 0;      // Number of unique (PC, delta_{t-1}) table rows needed
    uint64_t distinct_order2_states = 0;      // Number of unique (PC, delta_{t-2}, delta_{t-1}) table rows needed
    uint64_t unique_target_deltas = 0;        // Number of unique next-delta outcomes
    uint32_t active_output_bits = 0;          // Count of bit positions in delta that actually vary for this PC
    uint64_t merged_boolean_clauses_o1 = 0;   // Number of Boolean AND-clauses after merging states with don't-care bits (Order-1)
    uint64_t merged_boolean_clauses_o2 = 0;   // Number of Boolean AND-clauses after merging states with don't-care bits (Order-2)
    uint64_t conv_table_bits_o1 = 0;          // Total memory bits for a conventional Order-1 correlation table
    uint64_t conv_table_bits_o2 = 0;          // Total memory bits for a conventional Order-2 correlation table
    uint64_t boolean_clause_bits_o1 = 0;      // Total memory bits for compressed Order-1 Boolean clauses
    uint64_t boolean_clause_bits_o2 = 0;      // Total memory bits for compressed Order-2 Boolean clauses
    double   order0_accuracy = 0.0;           // Prediction accuracy (%) if we always guess the PC's most frequent delta
    double   order1_accuracy = 0.0;           // Prediction accuracy (%) if we guess the most frequent delta after (PC, delta_{t-1})
    double   order2_accuracy = 0.0;           // Prediction accuracy (%) if we guess the most frequent delta after (PC, delta_{t-2}, delta_{t-1})
    double   entropy_order0 = 0.0;            // H(Delta_t | PC) in bits
    double   entropy_order1 = 0.0;            // H(Delta_t | PC, Delta_{t-1}) in bits
    double   entropy_order2 = 0.0;            // H(Delta_t | PC, Delta_{t-2}, Delta_{t-1}) in bits
};

// Per-PC Signed VPN Delta Stream Tracker (Modular Component 1)
struct PCVpnDeltaTracker {
    uint64_t pc = 0;
    uint64_t total_misses = 0;
    uint64_t total_deltas = 0;
    uint64_t instr_misses = 0;
    uint64_t data_misses = 0;

    // Positive vs. Negative vs. Zero signed delta counters
    uint64_t pos_delta_count = 0;
    uint64_t neg_delta_count = 0;
    uint64_t zero_delta_count = 0;

    bool     has_last_vpn = false;
    uint64_t last_vpn = 0;

    bool     has_prev_delta1 = false;
    int64_t  prev_delta1 = 0;

    bool     has_prev_delta2 = false;
    int64_t  prev_delta2 = 0;

    // Bitmask of active magnitude bit positions:
    // Every time we see a delta, we bitwise-OR its absolute value |delta| into this mask.
    // Any bit position i that is 1 in active_mag_bits_mask means bit i of |delta| was non-zero at least once.
    uint64_t active_mag_bits_mask = 0;
    bool     has_positive_delta = false;
    bool     has_negative_delta = false;

    // Coarse bucket histogram for this PC
    uint64_t bucket_counts[NUM_VPN_DELTA_BUCKETS] = {0};

    // Exact frequency distribution of signed VPN deltas: maps (signed_delta) -> (occurrence_count)
    std::unordered_map<int64_t, uint64_t> delta_freq;

    // 1st-order delta transition table: maps prev_delta1 -> (curr_delta -> count)
    // Used to compute conditional entropy H(Delta_t | PC, Delta_{t-1}) and Order-1 predictability.
    std::unordered_map<int64_t, std::unordered_map<int64_t, uint64_t>> order1_transitions;

    // 2nd-order delta transition table: maps (prev_delta2, prev_delta1) -> (curr_delta -> count)
    // Used to compute conditional entropy H(Delta_t | PC, Delta_{t-2}, Delta_{t-1}) and Order-2 predictability.
    std::map<std::pair<int64_t, int64_t>, std::unordered_map<int64_t, uint64_t>> order2_transitions;

    void record_vpn(uint64_t vpn, bool is_instruction);
    PCDeltaCharacterization characterize_deltas(
        std::vector<std::pair<int64_t, uint64_t>> *out_sorted_deltas = nullptr) const;
    ClauseVsTableMetrics evaluate_learnability_and_clauses() const;
};

// Top-level per-core and multi-core STLB Miss Stream Analysis Manager
class StlbMissStreamAnalyzer {
public:
    struct CoreMissStream {
        uint64_t total_stlb_misses = 0;
        uint64_t total_global_deltas = 0;
        uint64_t global_pos_deltas = 0;
        uint64_t global_neg_deltas = 0;
        uint64_t global_zero_deltas = 0;
        bool     has_global_last_vpn = false;
        uint64_t global_last_vpn = 0;

        uint64_t global_bucket_counts[NUM_VPN_DELTA_BUCKETS] = {0};
        std::unordered_map<int64_t, uint64_t> global_delta_freq;

        // Modular per-PC trackers indexed by instruction pointer (PC)
        std::unordered_map<uint64_t, PCVpnDeltaTracker> pc_trackers;

        void reset();
    };

    std::vector<CoreMissStream> cores;

    StlbMissStreamAnalyzer();
    void init(uint32_t num_cpus);
    void reset_stats();

    // Hook called on every STLB miss
    void record_stlb_miss(uint32_t cpu, uint64_t pc, uint64_t vpn, bool is_instruction);

    // Helper for bucket classification
    static VpnDeltaBucket classify_delta_bucket(int64_t delta);
    static const char* get_bucket_name(VpnDeltaBucket b);

    // Final report printer (isolated by blank lines above and below at the end of output)
    void print_report(std::ostream &out) const;
};

extern StlbMissStreamAnalyzer stlb_miss_analyzer;

#endif // STLB_MISS_ANALYSIS_H
