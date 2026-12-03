#include "stlb_miss_analysis.h"
#include "champsim.h"
#include <algorithm>
#include <cmath>
#include <sstream>

StlbMissStreamAnalyzer stlb_miss_analyzer;

// =============================================================================
// Helper Functions for Entropy, Bit-Plane Analysis, and Boolean Cube Merging
// =============================================================================
namespace {

// Safely computes the unsigned magnitude |v| of a signed 64-bit integer.
inline uint64_t abs_int64(int64_t v) {
    if (v >= 0) return static_cast<uint64_t>(v);
    return static_cast<uint64_t>(-(v + 1)) + 1ULL;
}

// Counts how many bits are set to '1' in a 64-bit integer (Brian Kernighan's trick).
// Example: if x = 0b10110 (binary), popcount64(x) returns 3 because three bits are 1.
// We use this on active_mag_bits_mask to count how many magnitude bit positions ever turned on.
inline uint32_t popcount64(uint64_t x) {
    uint32_t c = 0;
    while (x) {
        x &= (x - 1); // Clears the lowest set '1' bit on each iteration
        c++;
    }
    return c;
}

// Formats a signed delta with an explicit '+' sign for positive numbers (e.g., "+1", "-8", "0").
inline std::string format_signed_delta(int64_t d) {
    std::ostringstream oss;
    if (d > 0) oss << "+" << d;
    else oss << d;
    return oss.str();
}

// -----------------------------------------------------------------------------
// ACTIVE-BIT COMPRESSION HELPER:
// -----------------------------------------------------------------------------
// Why do we need this?
// A full 64-bit signed delta has 64 bit positions, most of which are always 0
// for a given instruction (PC). For example, if a PC only ever jumps by +1 or +5:
//   +1 in binary = 0b000...000101 (bit 0 is 1)
//   +5 in binary = 0b000...000101 (bit 0 and bit 2 are 1)
// Here, only bit 0 and bit 2 are ever active (`active_mag_mask = 0b101`).
//
// `compress_delta_to_active_bits` squeezes out all the unused 0 bits and packs
// ONLY the active bits of `delta` (plus 1 sign bit if the PC mixes + and - deltas)
// into a tiny K-bit binary vector (`code`).
// These K bits are the exact binary input literals that a Boolean clause inspects!
uint64_t compress_delta_to_active_bits(int64_t delta, uint64_t active_mag_mask, bool sign_varies) {
    uint64_t code = 0;
    uint32_t bit_pos = 0;

    // If this PC produces both positive and negative deltas, reserve bit 0 for the sign bit (1 = negative)
    if (sign_varies) {
        if (delta < 0) code |= 1ULL;
        bit_pos++;
    }

    // Extract each active bit from |delta| and pack it consecutively into `code`
    uint64_t mag = abs_int64(delta);
    uint64_t mask = active_mag_mask;
    while (mask && bit_pos < 63) {
        uint64_t lsb = mask & (~mask + 1ULL); // Isolate the lowest active bit position in mask
        if (mag & lsb) {
            code |= (1ULL << bit_pos);        // Copy that bit into the packed code
        }
        mask &= (mask - 1ULL);                // Move to the next active bit position
        bit_pos++;
    }
    return code;
}

// -----------------------------------------------------------------------------
// BOOLEAN CLAUSE / CUBE MERGING HELPER (Quine-McCluskey Style Reduction):
// -----------------------------------------------------------------------------
// Suppose two different history states (State A = 0b1010 and State B = 0b1011)
// both lead to the EXACT SAME next VPN delta (e.g., +1).
//   - A Conventional Correlation Table must store 2 separate rows:
//       Row 1: if history == 0b1010 -> predict +1
//       Row 2: if history == 0b1011 -> predict +1
//   - A Boolean Clause notices that State A and State B only differ in their last
//     bit (0 vs 1), so that last bit doesn't matter ("don't-care", written '*').
//     It merges both rows into 1 shorter Boolean AND-clause:
//       Clause 1: if history matches 0b101* (i.e. bit3==1 AND bit2==0 AND bit1==1) -> predict +1
//
// `count_merged_boolean_clauses` takes all history state bit-vectors that predict
// the same next delta, merges pairs that differ in 1 bit into a clause with a
// don't-care bit (`dc_mask`), and returns how many Boolean clauses remain.
struct BooleanCube {
    uint64_t bits;    // Concrete 0/1 bit values
    uint64_t dc_mask; // 1 at bit positions that have been merged into "don't-care" ('*')
    bool operator==(const BooleanCube &o) const {
        return bits == o.bits && dc_mask == o.dc_mask;
    }
    bool operator<(const BooleanCube &o) const {
        if (dc_mask != o.dc_mask) return dc_mask < o.dc_mask;
        return bits < o.bits;
    }
};

uint64_t count_merged_boolean_clauses(const std::vector<uint64_t> &state_codes) {
    if (state_codes.size() <= 1) return state_codes.size();

    // Fast greedy Hamming-distance-1 pass when a PC has > 256 states for the same target delta
    if (state_codes.size() > 256) {
        std::vector<BooleanCube> cubes;
        cubes.reserve(state_codes.size());
        for (uint64_t c : state_codes) cubes.push_back({c, 0ULL});
        std::sort(cubes.begin(), cubes.end());
        cubes.erase(std::unique(cubes.begin(), cubes.end()), cubes.end());
        uint64_t merged_count = 0;
        std::vector<bool> used(cubes.size(), false);
        for (size_t i = 0; i < cubes.size(); ++i) {
            if (used[i]) continue;
            used[i] = true;
            for (size_t j = i + 1; j < cubes.size() && j < i + 32; ++j) {
                if (!used[j] && cubes[i].dc_mask == cubes[j].dc_mask) {
                    uint64_t diff = cubes[i].bits ^ cubes[j].bits;
                    // `(diff & (diff - 1)) == 0` checks if `diff` is a power of 2 (i.e., differs in exactly 1 bit)
                    if (diff != 0 && (diff & (diff - 1ULL)) == 0) {
                        used[j] = true;
                        break;
                    }
                }
            }
            merged_count++;
        }
        return merged_count;
    }

    std::vector<BooleanCube> current;
    current.reserve(state_codes.size());
    for (uint64_t c : state_codes) current.push_back({c, 0ULL});
    std::sort(current.begin(), current.end());
    current.erase(std::unique(current.begin(), current.end()), current.end());

    // Iteratively merge cubes that differ in exactly 1 bit position (up to 4 reduction passes)
    for (int pass = 0; pass < 4; ++pass) {
        std::vector<BooleanCube> next_gen;
        std::vector<bool> merged(current.size(), false);
        bool any_merged = false;

        for (size_t i = 0; i < current.size(); ++i) {
            for (size_t j = i + 1; j < current.size(); ++j) {
                // Two cubes can merge if they have the same don't-care positions
                // and their remaining concrete bits differ in only 1 bit position
                if (current[i].dc_mask == current[j].dc_mask) {
                    uint64_t diff = current[i].bits ^ current[j].bits;
                    if (diff != 0 && (diff & (diff - 1ULL)) == 0) {
                        merged[i] = true;
                        merged[j] = true;
                        any_merged = true;
                        // Create merged clause with the differing bit moved into `dc_mask`
                        next_gen.push_back({current[i].bits & ~diff, current[i].dc_mask | diff});
                    }
                }
            }
        }
        for (size_t i = 0; i < current.size(); ++i) {
            if (!merged[i]) next_gen.push_back(current[i]);
        }
        std::sort(next_gen.begin(), next_gen.end());
        next_gen.erase(std::unique(next_gen.begin(), next_gen.end()), next_gen.end());
        current.swap(next_gen);
        if (!any_merged || current.size() <= 1) break;
    }
    return current.size();
}

} // anonymous namespace

// =============================================================================
// PCVpnDeltaTracker Implementation
// =============================================================================

void PCVpnDeltaTracker::record_vpn(uint64_t vpn, bool is_instruction) {
    total_misses++;
    if (is_instruction) instr_misses++;
    else data_misses++;

    // On the very first STLB miss for this PC, we record `last_vpn` but cannot
    // compute a delta yet because a delta requires two consecutive misses.
    if (!has_last_vpn) {
        has_last_vpn = true;
        last_vpn = vpn;
        return;
    }

    // Signed VPN Delta = (Current Miss VPN) - (Previous Miss VPN for this same PC)
    int64_t delta = static_cast<int64_t>(vpn) - static_cast<int64_t>(last_vpn);
    last_vpn = vpn;
    total_deltas++;

    // 1. Increment how many times this specific signed delta has occurred for this PC
    delta_freq[delta]++;

    // 2. Classify direction: Positive (forward jump), Negative (backward jump), or Zero (same page)
    if (delta > 0) {
        pos_delta_count++;
        has_positive_delta = true;
    } else if (delta < 0) {
        neg_delta_count++;
        has_negative_delta = true;
    } else {
        zero_delta_count++;
    }

    // 3. Classify into coarse magnitude bucket (e.g., +1, +[2..7], +[8..63], etc.)
    VpnDeltaBucket b = StlbMissStreamAnalyzer::classify_delta_bucket(delta);
    bucket_counts[b]++;

    // 4. Track active magnitude bits:
    // Bitwise-OR `|delta|` into `active_mag_bits_mask`. Any bit position that is 1
    // in `|delta|` becomes permanently 1 in `active_mag_bits_mask`, allowing us to
    // count at the end how many bit positions were actually used by this PC.
    active_mag_bits_mask |= abs_int64(delta);

    // 5. Record sequence transitions:
    //    - Order-1 records: given previous delta `prev_delta1`, what was current `delta`?
    //    - Order-2 records: given previous two deltas `(prev_delta2, prev_delta1)`, what was current `delta`?
    if (has_prev_delta1) {
        order1_transitions[prev_delta1][delta]++;
        if (has_prev_delta2) {
            order2_transitions[{prev_delta2, prev_delta1}][delta]++;
        }
        has_prev_delta2 = true;
        prev_delta2 = prev_delta1;
    }
    has_prev_delta1 = true;
    prev_delta1 = delta;
}

// -----------------------------------------------------------------------------
// characterize_deltas:
// Computes the 5 foundational characterization metrics for a PC's delta stream:
//   (1) Number of unique deltas
//   (2) Most frequent delta and its frequency (%)
//   (3) Top-4, Top-8, and Top-16 delta coverage (%)
//   (4) Positive vs. Negative (and Zero) delta distribution (%)
//   (5) Shannon Delta Entropy H(Delta | PC) in bits
// -----------------------------------------------------------------------------
PCDeltaCharacterization PCVpnDeltaTracker::characterize_deltas(
    std::vector<std::pair<int64_t, uint64_t>> *out_sorted_deltas) const
{
    PCDeltaCharacterization c;

    // Metric (1): Number of distinct signed delta values seen for this PC
    c.unique_deltas = delta_freq.size();

    // Metric (4) raw counts: Positive, Negative, and Zero deltas
    c.pos_count = pos_delta_count;
    c.neg_count = neg_delta_count;
    c.zero_count = zero_delta_count;

    if (total_deltas == 0) {
        if (out_sorted_deltas) out_sorted_deltas->clear();
        return c;
    }

    // Metric (4) percentages: convert Positive / Negative / Zero counts into percentages of total_deltas
    c.pos_pct  = 100.0 * static_cast<double>(pos_delta_count)  / static_cast<double>(total_deltas);
    c.neg_pct  = 100.0 * static_cast<double>(neg_delta_count)  / static_cast<double>(total_deltas);
    c.zero_pct = 100.0 * static_cast<double>(zero_delta_count) / static_cast<double>(total_deltas);

    // Copy all (delta, count) pairs into a vector and sort them from MOST frequent to LEAST frequent
    std::vector<std::pair<int64_t, uint64_t>> sorted_deltas(delta_freq.begin(), delta_freq.end());
    std::sort(sorted_deltas.begin(), sorted_deltas.end(),
              [](const std::pair<int64_t, uint64_t> &a, const std::pair<int64_t, uint64_t> &b) {
                  if (a.second != b.second) return a.second > b.second; // Higher count comes first
                  uint64_t ma = abs_int64(a.first), mb = abs_int64(b.first);
                  if (ma != mb) return ma < mb;                         // Tie-break: smaller magnitude first
                  return a.first < b.first;
              });

    // Metric (2): Most frequent delta is now at index 0 of `sorted_deltas`
    if (!sorted_deltas.empty()) {
        c.most_freq_delta = sorted_deltas[0].first;
        c.most_freq_count = sorted_deltas[0].second;
        // Frequency (%) = 100 * (occurrences of most common delta) / (total deltas for this PC)
        c.most_freq_pct   = 100.0 * static_cast<double>(c.most_freq_count) / static_cast<double>(total_deltas);
    }

    // Metric (3) & Metric (5):
    // Loop over all sorted deltas to simultaneously accumulate:
    //   - Top-4, Top-8, and Top-16 counts (sum of counts of the first 4, 8, and 16 entries)
    //   - Shannon Entropy H(Delta | PC) = - Sum [ p * log2(p) ], where p = cnt / total_deltas
    double h = 0.0;
    for (size_t i = 0; i < sorted_deltas.size(); ++i) {
        uint64_t cnt = sorted_deltas[i].second;

        // Accumulate Top-K counts for coverage calculation
        if (i < 4)  c.top4_count  += cnt; // Sum of the 4 most frequent deltas
        if (i < 8)  c.top8_count  += cnt; // Sum of the 8 most frequent deltas
        if (i < 16) c.top16_count += cnt; // Sum of the 16 most frequent deltas

        // Probability p of seeing this delta on this PC
        double p = static_cast<double>(cnt) / static_cast<double>(total_deltas);
        // Each delta contributes -p * log2(p) bits of uncertainty to Shannon entropy.
        // Special case: if p == 1.0 (only 1 unique delta ever occurs), log2(1.0) = 0, so entropy = 0.0 bits.
        if (p > 0.0) h -= p * std::log2(p);
    }

    // Convert Top-4, Top-8, and Top-16 counts into coverage percentages (0% to 100%):
    // Example: if total_deltas = 1000 and top4_count = 960, top4_coverage_pct = 96.0%.
    c.top4_coverage_pct  = 100.0 * static_cast<double>(c.top4_count)  / static_cast<double>(total_deltas);
    c.top8_coverage_pct  = 100.0 * static_cast<double>(c.top8_count)  / static_cast<double>(total_deltas);
    c.top16_coverage_pct = 100.0 * static_cast<double>(c.top16_count) / static_cast<double>(total_deltas);
    c.delta_entropy = h;

    if (out_sorted_deltas) {
        *out_sorted_deltas = std::move(sorted_deltas);
    }
    return c;
}

// -----------------------------------------------------------------------------
// evaluate_learnability_and_clauses:
// Evaluates sequence predictability (Order-0, Order-1, Order-2) and compares
// the hardware bit-storage cost of a Conventional Correlation Table against
// compressed Conjunctive Boolean Clauses.
// -----------------------------------------------------------------------------
ClauseVsTableMetrics PCVpnDeltaTracker::evaluate_learnability_and_clauses() const {
    ClauseVsTableMetrics m;
    if (total_deltas == 0) return m;

    m.unique_target_deltas = delta_freq.size();

    // Count how many bits actually vary across all deltas of this PC:
    //   - `mag_bits` = number of bit positions in |delta| that were ever 1
    //   - `sign_varies` = true if the PC produces both positive and negative (or negative and zero) deltas
    bool sign_varies = (has_positive_delta && has_negative_delta) || (has_negative_delta && delta_freq.count(0));
    uint32_t mag_bits = popcount64(active_mag_bits_mask);
    m.active_output_bits = mag_bits + (sign_varies ? 1 : 0);
    if (m.active_output_bits == 0 && !delta_freq.empty()) m.active_output_bits = 1;

    // -------------------------------------------------------------------------
    // 1. Order-0 Entropy H(Delta_t | PC) & Dominant-Delta Accuracy:
    //    How predictable is the next delta if we ONLY know the PC (no delta history)?
    // -------------------------------------------------------------------------
    uint64_t max_o0_count = 0;
    double h0 = 0.0;
    for (const auto &kv : delta_freq) {
        if (kv.second > max_o0_count) max_o0_count = kv.second;
        double p = static_cast<double>(kv.second) / static_cast<double>(total_deltas);
        if (p > 0.0) h0 -= p * std::log2(p);
    }
    m.entropy_order0 = h0;
    m.order0_accuracy = 100.0 * static_cast<double>(max_o0_count) / static_cast<double>(total_deltas);

    // -------------------------------------------------------------------------
    // 2. Order-1 Conditional Entropy H(Delta_t | PC, Delta_{t-1}), Accuracy,
    //    and Boolean Clause Compression:
    //    For each previous delta `prev_d1`:
    //      - Find the most frequent next delta `best_target` (gives Order-1 accuracy).
    //      - Compute the entropy of the next delta given `prev_d1`, and take the
    //        probability-weighted average across all `prev_d1` states.
    // -------------------------------------------------------------------------
    m.distinct_order1_states = order1_transitions.size();
    uint64_t total_o1_samples = 0;
    uint64_t correct_o1_samples = 0;
    double h1_weighted_sum = 0.0;

    std::unordered_map<int64_t, std::vector<uint64_t>> target_to_o1_state_codes;
    for (const auto &s_kv : order1_transitions) {
        int64_t prev_d1 = s_kv.first;
        const auto &next_map = s_kv.second;

        uint64_t state_total = 0;
        uint64_t state_max = 0;
        int64_t best_target = 0;
        for (const auto &n_kv : next_map) {
            state_total += n_kv.second;
            if (n_kv.second > state_max) {
                state_max = n_kv.second;
                best_target = n_kv.first;
            }
        }
        total_o1_samples += state_total;
        correct_o1_samples += state_max;

        // Shannon entropy within this specific history state `prev_d1`
        double state_h = 0.0;
        for (const auto &n_kv : next_map) {
            double p = static_cast<double>(n_kv.second) / static_cast<double>(state_total);
            if (p > 0.0) state_h -= p * std::log2(p);
        }
        h1_weighted_sum += static_cast<double>(state_total) * state_h;

        // Compress `prev_d1` to its active bits and group states that predict the same `best_target`
        uint64_t code = compress_delta_to_active_bits(prev_d1, active_mag_bits_mask, sign_varies);
        target_to_o1_state_codes[best_target].push_back(code);
    }

    if (total_o1_samples > 0) {
        m.entropy_order1 = h1_weighted_sum / static_cast<double>(total_o1_samples);
        m.order1_accuracy = 100.0 * static_cast<double>(correct_o1_samples) / static_cast<double>(total_o1_samples);
    }

    uint64_t total_merged_o1_clauses = 0;
    for (const auto &t_kv : target_to_o1_state_codes) {
        total_merged_o1_clauses += count_merged_boolean_clauses(t_kv.second);
    }
    m.merged_boolean_clauses_o1 = total_merged_o1_clauses;

    // -------------------------------------------------------------------------
    // 3. Order-2 Conditional Entropy H(Delta_t | PC, Delta_{t-2}, Delta_{t-1}),
    //    Accuracy, and Clause Compression:
    //    Same as Order-1, but conditioned on the last TWO consecutive deltas.
    // -------------------------------------------------------------------------
    m.distinct_order2_states = order2_transitions.size();
    uint64_t total_o2_samples = 0;
    uint64_t correct_o2_samples = 0;
    double h2_weighted_sum = 0.0;

    std::unordered_map<int64_t, std::vector<uint64_t>> target_to_o2_state_codes;
    uint32_t shift_bits = std::min<uint32_t>(m.active_output_bits, 30);

    for (const auto &s_kv : order2_transitions) {
        int64_t prev_d2 = s_kv.first.first;
        int64_t prev_d1 = s_kv.first.second;
        const auto &next_map = s_kv.second;

        uint64_t state_total = 0;
        uint64_t state_max = 0;
        int64_t best_target = 0;
        for (const auto &n_kv : next_map) {
            state_total += n_kv.second;
            if (n_kv.second > state_max) {
                state_max = n_kv.second;
                best_target = n_kv.first;
            }
        }
        total_o2_samples += state_total;
        correct_o2_samples += state_max;

        double state_h = 0.0;
        for (const auto &n_kv : next_map) {
            double p = static_cast<double>(n_kv.second) / static_cast<double>(state_total);
            if (p > 0.0) state_h -= p * std::log2(p);
        }
        h2_weighted_sum += static_cast<double>(state_total) * state_h;

        uint64_t c1 = compress_delta_to_active_bits(prev_d1, active_mag_bits_mask, sign_varies);
        uint64_t c2 = compress_delta_to_active_bits(prev_d2, active_mag_bits_mask, sign_varies);
        uint64_t combined_code = (c2 << shift_bits) | c1;
        target_to_o2_state_codes[best_target].push_back(combined_code);
    }

    if (total_o2_samples > 0) {
        m.entropy_order2 = h2_weighted_sum / static_cast<double>(total_o2_samples);
        m.order2_accuracy = 100.0 * static_cast<double>(correct_o2_samples) / static_cast<double>(total_o2_samples);
    }

    uint64_t total_merged_o2_clauses = 0;
    for (const auto &t_kv : target_to_o2_state_codes) {
        total_merged_o2_clauses += count_merged_boolean_clauses(t_kv.second);
    }
    m.merged_boolean_clauses_o2 = total_merged_o2_clauses;

    // -------------------------------------------------------------------------
    // 4. Hardware Bit-Storage Cost Comparison:
    //    - Conventional Correlation Table:
    //        Stores a fixed full-width entry for every distinct state:
    //        16-bit PC tag + 36-bit history delta(s) + 36-bit target delta + 4-bit metadata
    //        -> Order-1 = 92 bits/state; Order-2 = 128 bits/state.
    //    - Conjunctive Boolean Clauses:
    //        Only encodes the `active_output_bits` (K bits) that actually vary for this PC!
    //        Each input literal needs 2 bits (include positive, include negated, or don't-care)
    //        plus K bits for the predicted active output bits:
    //        -> Order-1 = 3 * K bits/clause (+ 16-bit PC header once)
    //        -> Order-2 = 5 * K bits/clause (+ 16-bit PC header once)
    // -------------------------------------------------------------------------
    m.conv_table_bits_o1 = m.distinct_order1_states * 92ULL;
    m.conv_table_bits_o2 = m.distinct_order2_states * 128ULL;
    m.boolean_clause_bits_o1 = (m.merged_boolean_clauses_o1 > 0) ? (16ULL + m.merged_boolean_clauses_o1 * (3ULL * m.active_output_bits)) : 0ULL;
    m.boolean_clause_bits_o2 = (m.merged_boolean_clauses_o2 > 0) ? (16ULL + m.merged_boolean_clauses_o2 * (5ULL * m.active_output_bits)) : 0ULL;

    return m;
}

// =============================================================================
// StlbMissStreamAnalyzer Implementation
// =============================================================================

StlbMissStreamAnalyzer::StlbMissStreamAnalyzer() {
    init(NUM_CPUS);
}

void StlbMissStreamAnalyzer::CoreMissStream::reset() {
    total_stlb_misses = 0;
    total_global_deltas = 0;
    global_pos_deltas = 0;
    global_neg_deltas = 0;
    global_zero_deltas = 0;
    has_global_last_vpn = false;
    global_last_vpn = 0;
    for (int i = 0; i < NUM_VPN_DELTA_BUCKETS; ++i) global_bucket_counts[i] = 0;
    global_delta_freq.clear();
    pc_trackers.clear();
}

void StlbMissStreamAnalyzer::init(uint32_t num_cpus) {
    cores.clear();
    cores.resize(num_cpus);
    for (auto &c : cores) c.reset();
}

void StlbMissStreamAnalyzer::reset_stats() {
    for (auto &c : cores) c.reset();
}

VpnDeltaBucket StlbMissStreamAnalyzer::classify_delta_bucket(int64_t delta) {
    if (delta == 0) return DELTA_BUCKET_ZERO;
    if (delta == 1) return DELTA_BUCKET_POS_1;
    if (delta == -1) return DELTA_BUCKET_NEG_1;
    if (delta >= 2 && delta <= 7) return DELTA_BUCKET_POS_2_7;
    if (delta <= -2 && delta >= -7) return DELTA_BUCKET_NEG_2_7;
    if (delta >= 8 && delta <= 63) return DELTA_BUCKET_POS_8_63;
    if (delta <= -8 && delta >= -63) return DELTA_BUCKET_NEG_8_63;
    if (delta >= 64 && delta <= 511) return DELTA_BUCKET_POS_64_511;
    if (delta <= -64 && delta >= -511) return DELTA_BUCKET_NEG_64_511;
    if (delta >= 512) return DELTA_BUCKET_POS_LARGE;
    return DELTA_BUCKET_NEG_LARGE;
}

const char* StlbMissStreamAnalyzer::get_bucket_name(VpnDeltaBucket b) {
    switch (b) {
        case DELTA_BUCKET_ZERO:        return "0";
        case DELTA_BUCKET_POS_1:       return "+1";
        case DELTA_BUCKET_NEG_1:       return "-1";
        case DELTA_BUCKET_POS_2_7:     return "+[2..7]";
        case DELTA_BUCKET_NEG_2_7:     return "-[2..7]";
        case DELTA_BUCKET_POS_8_63:    return "+[8..63]";
        case DELTA_BUCKET_NEG_8_63:    return "-[8..63]";
        case DELTA_BUCKET_POS_64_511:  return "+[64..511]";
        case DELTA_BUCKET_NEG_64_511:  return "-[64..511]";
        case DELTA_BUCKET_POS_LARGE:   return ">=[+512]";
        case DELTA_BUCKET_NEG_LARGE:   return "<=[-512]";
        default:                       return "unknown";
    }
}

void StlbMissStreamAnalyzer::record_stlb_miss(uint32_t cpu, uint64_t pc, uint64_t vpn, bool is_instruction) {
    if (cpu >= cores.size()) return;
    CoreMissStream &cm = cores[cpu];
    cm.total_stlb_misses++;

    // 1. Update global (PC-agnostic) VPN delta stream:
    //    Measures deltas between consecutive STLB misses regardless of which PC caused them.
    if (!cm.has_global_last_vpn) {
        cm.has_global_last_vpn = true;
        cm.global_last_vpn = vpn;
    } else {
        int64_t g_delta = static_cast<int64_t>(vpn) - static_cast<int64_t>(cm.global_last_vpn);
        cm.global_last_vpn = vpn;
        cm.total_global_deltas++;
        if (g_delta > 0) cm.global_pos_deltas++;
        else if (g_delta < 0) cm.global_neg_deltas++;
        else cm.global_zero_deltas++;
        cm.global_delta_freq[g_delta]++;
        cm.global_bucket_counts[classify_delta_bucket(g_delta)]++;
    }

    // 2. Update modular Per-PC VPN delta tracker:
    //    Each unique instruction address (`pc`) gets its own independent delta stream tracker.
    PCVpnDeltaTracker &pt = cm.pc_trackers[pc];
    pt.pc = pc;
    pt.record_vpn(vpn, is_instruction);
}

void StlbMissStreamAnalyzer::print_report(std::ostream &out) const {
    // Generous vertical spacing (6 blank lines) above to clearly separate from rest of simulation output
    out << "\n\n\n\n\n\n";
    out << "====================================================================================================\n";
    out << "                     STLB MISS STREAM & PER-PC SIGNED VPN DELTA CHARACTERIZATION                    \n";
    out << "====================================================================================================\n";

    for (uint32_t cpu = 0; cpu < cores.size(); ++cpu) {
        const CoreMissStream &cm = cores[cpu];

        // Sort PCs in descending order of total STLB misses
        std::vector<const PCVpnDeltaTracker*> sorted_pcs;
        sorted_pcs.reserve(cm.pc_trackers.size());
        uint64_t total_pc_deltas = 0;
        uint64_t total_pc_pos = 0, total_pc_neg = 0, total_pc_zero = 0;
        uint64_t total_pc_top4 = 0, total_pc_top8 = 0, total_pc_top16 = 0;
        uint64_t pc_bucket_totals[NUM_VPN_DELTA_BUCKETS] = {0};

        for (const auto &kv : cm.pc_trackers) {
            sorted_pcs.push_back(&kv.second);
            total_pc_deltas += kv.second.total_deltas;
            total_pc_pos    += kv.second.pos_delta_count;
            total_pc_neg    += kv.second.neg_delta_count;
            total_pc_zero   += kv.second.zero_delta_count;
            for (int b = 0; b < NUM_VPN_DELTA_BUCKETS; ++b) {
                pc_bucket_totals[b] += kv.second.bucket_counts[b];
            }
        }
        std::sort(sorted_pcs.begin(), sorted_pcs.end(),
                  [](const PCVpnDeltaTracker *a, const PCVpnDeltaTracker *b) {
                      if (a->total_misses != b->total_misses) return a->total_misses > b->total_misses;
                      return a->pc < b->pc;
                  });

        // Compute Global Delta Characterization (Entropy, Most Frequent, Top-4/8/16 Coverage, Pos vs. Neg)
        std::vector<std::pair<int64_t, uint64_t>> global_sorted_deltas(cm.global_delta_freq.begin(), cm.global_delta_freq.end());
        std::sort(global_sorted_deltas.begin(), global_sorted_deltas.end(),
                  [](const std::pair<int64_t, uint64_t> &a, const std::pair<int64_t, uint64_t> &b) {
                      if (a.second != b.second) return a.second > b.second;
                      uint64_t ma = abs_int64(a.first), mb = abs_int64(b.first);
                      if (ma != mb) return ma < mb;
                      return a.first < b.first;
                  });
        double global_entropy = 0.0;
        uint64_t g_top4 = 0, g_top8 = 0, g_top16 = 0;
        int64_t g_most_freq_d = global_sorted_deltas.empty() ? 0 : global_sorted_deltas[0].first;
        uint64_t g_most_freq_c = global_sorted_deltas.empty() ? 0 : global_sorted_deltas[0].second;
        for (size_t i = 0; i < global_sorted_deltas.size(); ++i) {
            uint64_t cnt = global_sorted_deltas[i].second;
            if (i < 4)  g_top4  += cnt;
            if (i < 8)  g_top8  += cnt;
            if (i < 16) g_top16 += cnt;
            double p = (cm.total_global_deltas > 0) ? (static_cast<double>(cnt) / cm.total_global_deltas) : 0.0;
            if (p > 0.0) global_entropy -= p * std::log2(p);
        }

        // Compute aggregate PC-conditioned metrics across all PCs:
        // Each PC's entropy (H0, H1, H2) and accuracy is weighted by how many deltas that PC generated.
        double weighted_h0 = 0.0, weighted_h1 = 0.0, weighted_h2 = 0.0;
        double weighted_acc0 = 0.0, weighted_acc1 = 0.0, weighted_acc2 = 0.0;
        uint64_t agg_o1_states = 0, agg_o2_states = 0;
        uint64_t agg_o1_clauses = 0, agg_o2_clauses = 0;
        uint64_t agg_conv_bits_o1 = 0, agg_conv_bits_o2 = 0;
        uint64_t agg_clause_bits_o1 = 0, agg_clause_bits_o2 = 0;
        uint64_t sum_pc_unique_deltas = 0, max_pc_unique_deltas = 0, active_pcs_with_deltas = 0;
        uint64_t total_pc_top1 = 0;
        std::unordered_map<int64_t, uint64_t> pooled_pc_delta_freq;

        for (const PCVpnDeltaTracker *pt : sorted_pcs) {
            if (pt->total_deltas == 0) continue;
            active_pcs_with_deltas++;
            PCDeltaCharacterization dc = pt->characterize_deltas();
            sum_pc_unique_deltas += dc.unique_deltas;
            if (dc.unique_deltas > max_pc_unique_deltas) max_pc_unique_deltas = dc.unique_deltas;
            total_pc_top1  += dc.most_freq_count;
            total_pc_top4  += dc.top4_count;
            total_pc_top8  += dc.top8_count;
            total_pc_top16 += dc.top16_count;
            for (const auto &dkv : pt->delta_freq) {
                pooled_pc_delta_freq[dkv.first] += dkv.second;
            }

            ClauseVsTableMetrics m = pt->evaluate_learnability_and_clauses();
            double w = static_cast<double>(pt->total_deltas);
            weighted_h0 += w * m.entropy_order0;
            weighted_h1 += w * m.entropy_order1;
            weighted_h2 += w * m.entropy_order2;
            weighted_acc0 += w * m.order0_accuracy;
            weighted_acc1 += w * m.order1_accuracy;
            weighted_acc2 += w * m.order2_accuracy;

            agg_o1_states += m.distinct_order1_states;
            agg_o2_states += m.distinct_order2_states;
            agg_o1_clauses += m.merged_boolean_clauses_o1;
            agg_o2_clauses += m.merged_boolean_clauses_o2;
            agg_conv_bits_o1 += m.conv_table_bits_o1;
            agg_conv_bits_o2 += m.conv_table_bits_o2;
            agg_clause_bits_o1 += m.boolean_clause_bits_o1;
            agg_clause_bits_o2 += m.boolean_clause_bits_o2;
        }

        if (total_pc_deltas > 0) {
            weighted_h0 /= total_pc_deltas;
            weighted_h1 /= total_pc_deltas;
            weighted_h2 /= total_pc_deltas;
            weighted_acc0 /= total_pc_deltas;
            weighted_acc1 /= total_pc_deltas;
            weighted_acc2 /= total_pc_deltas;
        }

        int64_t pc_most_freq_d = 0;
        uint64_t pc_most_freq_c = 0;
        for (const auto &pkv : pooled_pc_delta_freq) {
            if (pkv.second > pc_most_freq_c) {
                pc_most_freq_c = pkv.second;
                pc_most_freq_d = pkv.first;
            }
        }
        double avg_unique_deltas_per_pc = (active_pcs_with_deltas > 0)
            ? (static_cast<double>(sum_pc_unique_deltas) / active_pcs_with_deltas) : 0.0;
        double pc_most_freq_pct = (total_pc_deltas > 0) ? (100.0 * pc_most_freq_c / total_pc_deltas) : 0.0;
        double pc_top1_cov_pct  = (total_pc_deltas > 0) ? (100.0 * total_pc_top1 / total_pc_deltas) : 0.0;

        double g_most_pct = (cm.total_global_deltas > 0) ? (100.0 * g_most_freq_c / cm.total_global_deltas) : 0.0;
        double g_t4_pct   = (cm.total_global_deltas > 0) ? (100.0 * g_top4 / cm.total_global_deltas) : 0.0;
        double g_t8_pct   = (cm.total_global_deltas > 0) ? (100.0 * g_top8 / cm.total_global_deltas) : 0.0;
        double g_t16_pct  = (cm.total_global_deltas > 0) ? (100.0 * g_top16 / cm.total_global_deltas) : 0.0;
        double g_pos_pct  = (cm.total_global_deltas > 0) ? (100.0 * cm.global_pos_deltas / cm.total_global_deltas) : 0.0;
        double g_neg_pct  = (cm.total_global_deltas > 0) ? (100.0 * cm.global_neg_deltas / cm.total_global_deltas) : 0.0;
        double g_zero_pct = (cm.total_global_deltas > 0) ? (100.0 * cm.global_zero_deltas / cm.total_global_deltas) : 0.0;

        double pc_t4_pct   = (total_pc_deltas > 0) ? (100.0 * total_pc_top4 / total_pc_deltas) : 0.0;
        double pc_t8_pct   = (total_pc_deltas > 0) ? (100.0 * total_pc_top8 / total_pc_deltas) : 0.0;
        double pc_t16_pct  = (total_pc_deltas > 0) ? (100.0 * total_pc_top16 / total_pc_deltas) : 0.0;
        double pc_pos_pct  = (total_pc_deltas > 0) ? (100.0 * total_pc_pos / total_pc_deltas) : 0.0;
        double pc_neg_pct  = (total_pc_deltas > 0) ? (100.0 * total_pc_neg / total_pc_deltas) : 0.0;
        double pc_zero_pct = (total_pc_deltas > 0) ? (100.0 * total_pc_zero / total_pc_deltas) : 0.0;

        // ---------------------------------------------------------------------
        // SECTION 1: Core Overview & Global vs. Per-PC Localization Summary
        // ---------------------------------------------------------------------
        out << "\n[CORE " << cpu << " — SECTION 1: STLB MISS STREAM & VPN DELTA CHARACTERIZATION OVERVIEW]\n";
        out << "  Total STLB Misses:                        " << cm.total_stlb_misses << "\n";
        out << "  Unique Miss-Generating PCs:               " << sorted_pcs.size()
            << " (PCs with >=2 misses: " << active_pcs_with_deltas << ")\n";
        out << "  Total Global Consecutive VPN Deltas:      " << cm.total_global_deltas << "\n";
        out << "  Total Per-PC Consecutive VPN Deltas:      " << total_pc_deltas << "\n";
        out << std::fixed << std::setprecision(2);
        out << "  1. Unique Signed VPN Deltas:              Global=" << cm.global_delta_freq.size()
            << " | Per-PC Sum=" << sum_pc_unique_deltas
            << " (Avg/PC=" << avg_unique_deltas_per_pc << ", Max/PC=" << max_pc_unique_deltas << ")\n";
        out << "  2. Most Frequent Delta & Frequency:       Global=" << format_signed_delta(g_most_freq_d)
            << " (" << g_most_freq_c << " / " << g_most_pct << "%)"
            << " | Per-PC Dominant=" << format_signed_delta(pc_most_freq_d)
            << " (" << pc_most_freq_c << " / " << pc_most_freq_pct << "%, Per-PC Top-1 Cov=" << pc_top1_cov_pct << "%)\n";
        out << "  3. Global Top-4 / Top-8 / Top-16 Cov:     " << g_t4_pct << "% / " << g_t8_pct << "% / " << g_t16_pct << "%\n";
        out << "     Per-PC Top-4 / Top-8 / Top-16 Cov:     " << pc_t4_pct << "% / " << pc_t8_pct << "% / " << pc_t16_pct << "%\n";
        out << "  4. Global Pos / Neg / Zero Distribution:  "
            << "Pos=" << cm.global_pos_deltas << " (" << g_pos_pct << "%), "
            << "Neg=" << cm.global_neg_deltas << " (" << g_neg_pct << "%), "
            << "Zero=" << cm.global_zero_deltas << " (" << g_zero_pct << "%)\n";
        out << "     Per-PC Pos / Neg / Zero Distribution:  "
            << "Pos=" << total_pc_pos << " (" << pc_pos_pct << "%), "
            << "Neg=" << total_pc_neg << " (" << pc_neg_pct << "%), "
            << "Zero=" << total_pc_zero << " (" << pc_zero_pct << "%)\n";
        out << std::fixed << std::setprecision(3);
        out << "  5. Global Unconditioned Entropy H(Delta): " << global_entropy << " bits\n";
        out << "     Per-PC Order-0 Entropy H(Delta | PC):  " << weighted_h0 << " bits\n";
        out << "     Per-PC Order-1 Entropy H(Delta|PC,d1): " << weighted_h1 << " bits\n";
        out << "     Per-PC Order-2 Entropy H(Delta|PC,d2,d1): " << weighted_h2 << " bits\n";

        // ---------------------------------------------------------------------
        // SECTION 2: Coarse Signed VPN Delta Bucket Distribution
        // ---------------------------------------------------------------------
        out << "\n[CORE " << cpu << " — SECTION 2: SIGNED VPN DELTA BUCKET DISTRIBUTION (GLOBAL vs. PER-PC)]\n";
        out << "  Bucket_Range      Global_Count   Global_Pct     PerPC_Count    PerPC_Pct\n";
        out << "  ------------------------------------------------------------------------\n";
        for (int b = 0; b < NUM_VPN_DELTA_BUCKETS; ++b) {
            VpnDeltaBucket vb = static_cast<VpnDeltaBucket>(b);
            double g_pct = (cm.total_global_deltas > 0) ? (100.0 * cm.global_bucket_counts[b] / cm.total_global_deltas) : 0.0;
            double p_pct = (total_pc_deltas > 0) ? (100.0 * pc_bucket_totals[b] / total_pc_deltas) : 0.0;
            out << "  " << std::left << std::setw(16) << get_bucket_name(vb)
                << std::right << std::setw(12) << cm.global_bucket_counts[b]
                << std::setw(12) << std::fixed << std::setprecision(2) << g_pct << "%"
                << std::setw(15) << pc_bucket_totals[b]
                << std::setw(12) << std::fixed << std::setprecision(2) << p_pct << "%\n";
        }

        // ---------------------------------------------------------------------
        // SECTION 3: Pattern Learnability — Boolean Clauses vs. Correlation Tables
        // ---------------------------------------------------------------------
        double state_to_clause_ratio_o1 = (agg_o1_clauses > 0) ? (static_cast<double>(agg_o1_states) / agg_o1_clauses) : 1.0;
        double state_to_clause_ratio_o2 = (agg_o2_clauses > 0) ? (static_cast<double>(agg_o2_states) / agg_o2_clauses) : 1.0;
        double bit_compression_o1 = (agg_clause_bits_o1 > 0) ? (static_cast<double>(agg_conv_bits_o1) / agg_clause_bits_o1) : 1.0;
        double bit_compression_o2 = (agg_clause_bits_o2 > 0) ? (static_cast<double>(agg_conv_bits_o2) / agg_clause_bits_o2) : 1.0;

        out << "\n[CORE " << cpu << " — SECTION 3: LEARNABILITY & BOOLEAN CLAUSE vs. CORRELATION TABLE EFFICIENCY]\n";
        out << "  Order-0 Predictability (PC Most-Frequent Delta):          " << std::setprecision(2) << weighted_acc0 << "%\n";
        out << "  Order-1 Predictability (PC + Prev_Delta_1):               " << std::setprecision(2) << weighted_acc1 << "%\n";
        out << "  Order-2 Predictability (PC + Prev_Delta_2, Prev_Delta_1): " << std::setprecision(2) << weighted_acc2 << "%\n";
        out << "  --------------------------------------------------------------------------------------------\n";
        out << "  Order-1 Correlation Table Entries vs. Boolean Clauses:    " << agg_o1_states << " states -> "
            << agg_o1_clauses << " clauses (" << std::setprecision(2) << state_to_clause_ratio_o1 << "x rule compression)\n";
        out << "  Order-1 Storage Footprint (Conv Table vs. Boolean Clauses): " << agg_conv_bits_o1 << " bits vs. "
            << agg_clause_bits_o1 << " bits (" << std::setprecision(2) << bit_compression_o1 << "x bit savings)\n";
        out << "  Order-2 Correlation Table Entries vs. Boolean Clauses:    " << agg_o2_states << " states -> "
            << agg_o2_clauses << " clauses (" << std::setprecision(2) << state_to_clause_ratio_o2 << "x rule compression)\n";
        out << "  Order-2 Storage Footprint (Conv Table vs. Boolean Clauses): " << agg_conv_bits_o2 << " bits vs. "
            << agg_clause_bits_o2 << " bits (" << std::setprecision(2) << bit_compression_o2 << "x bit savings)\n";
    }

    out << "====================================================================================================\n";
    out << "                   END OF STLB MISS STREAM & PER-PC SIGNED VPN DELTA CHARACTERIZATION               \n";
    out << "====================================================================================================\n";
    // Generous vertical spacing (6 blank lines) below as requested
    out << "\n\n\n\n\n\n";
}
