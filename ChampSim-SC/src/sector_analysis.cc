#include "cache.h"
#include "sector_analysis.h"
#include <algorithm>

uint32_t get_rrc_bucket_idx(uint64_t count)
{
    if (count == 0) return 0;
    uint32_t bucket = 0;
    uint64_t bound = 1;
    while (bound < count && bucket < 5) {
        bound <<= 1;
        bucket++;
    }
    // bucket is 0..5 (corresponding to 1, 2, 4, 8, 16, 32+)
    // Returns 1..6 so that index 0 is reserved for rrc0 (no re-reference)
    return bucket + 1;
}

// SAFAR Two-Level Cache-Cost Predictor Implementation
template<typename T>
static inline T clamp_val(T val, T min_val, T max_val) {
    if (val < min_val) return min_val;
    if (val > max_val) return max_val;
    return val;
}

SafarCostPredictor::SafarCostPredictor()
{
    full_reset();
}

void SafarCostPredictor::full_reset()
{
    for (int i = 0; i < SAFAR_STUDENT_SIZE; ++i) {
        student[i] = SAFAR_STUDENT_INIT; // 1 (weak cheap)
        student_last_sector[i] = 0xFFFFFFFFFFFFFFFFULL;
    }
    for (int r = 0; r < SAFAR_RRC_BUCKETS; ++r) {
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            teacher[r][fp] = SAFAR_TEACHER_INIT; // 128 (neutral)
        }
    }
    reset_evaluation_stats();
}

void SafarCostPredictor::reset_evaluation_stats()
{
    TP = FP = FN = TN = 0;
    l2_pred_cheap = l2_pred_costly = 0;
    llc_pred_cheap = llc_pred_costly = 0;
    dram_pred_cheap = dram_pred_costly = 0;

    student_increments = student_decrements = student_neutrals = 0;
    student_saturations_at_0 = student_saturations_at_3 = 0;

    teacher_updates = teacher_correct_no_update = 0;
    teacher_l2_decrements = teacher_llc_increments = teacher_dram_increments = 0;

    total_installations = total_eligible_evictions = total_evaluated = 0;
    skipped_invalid_source = skipped_empty = student_collisions = 0;
    residual_stats = ResidualStats();
}

bool SafarCostPredictor::predict(uint64_t sector_addr) const
{
    uint32_t index = hash_sector(sector_addr) % SAFAR_STUDENT_SIZE;
    uint8_t counter = student[index];
    return (counter >= 2);
}

void SafarCostPredictor::record_installation(bool valid, uint64_t sector_addr)
{
    if (valid) {
        total_installations++;
        uint32_t index = hash_sector(sector_addr) % SAFAR_STUDENT_SIZE;
        if (student_last_sector[index] != 0xFFFFFFFFFFFFFFFFULL && student_last_sector[index] != sector_addr) {
            student_collisions++;
        }
        student_last_sector[index] = sector_addr;
    } else {
        skipped_invalid_source++;
    }
}

void SafarCostPredictor::record_skipped_empty()
{
    skipped_empty++;
}

void SafarCostPredictor::train_and_evaluate(uint64_t sector_addr, bool predicted_costly, uint8_t leaf_source, uint32_t rrc_idx, uint32_t footprint)
{
    total_eligible_evictions++;
    if (leaf_source < 2 || leaf_source > 4) {
        skipped_invalid_source++;
        return;
    }
    total_evaluated++;

    // Ground truth: Cheap (0) is L2 (leaf_source == 2); Costly (1) is LLC or DRAM (leaf_source == 3 or 4)
    bool actual_costly = (leaf_source != 2);

    // 1. Confusion Matrix (Costly is Positive, Cheap is Negative)
    if (predicted_costly && actual_costly)
        TP++;
    else if (predicted_costly && !actual_costly)
        FP++;
    else if (!predicted_costly && actual_costly)
        FN++;
    else
        TN++;

    // Breakdown by source
    if (leaf_source == 2) {
        if (predicted_costly) l2_pred_costly++;
        else l2_pred_cheap++;
    } else if (leaf_source == 3) {
        if (predicted_costly) llc_pred_costly++;
        else llc_pred_cheap++;
    } else if (leaf_source == 4) {
        if (predicted_costly) dram_pred_costly++;
        else dram_pred_cheap++;
    }

    // 2. Teacher training: on all events (including matching predictions)
    uint32_t r = (rrc_idx < SAFAR_RRC_BUCKETS) ? rrc_idx : (SAFAR_RRC_BUCKETS - 1);
    uint32_t fp = (footprint >= 1 && footprint <= STLB_PTES_PER_BLOCK) ? (footprint - 1) : 0;

    int delta = 0;
    if (leaf_source == 2) {
        delta = -1;
        teacher_l2_decrements++;
    } else if (leaf_source == 3) {
        delta = +1;
        teacher_llc_increments++;
    } else if (leaf_source == 4) {
        delta = +2;
        teacher_dram_increments++;
    }
    int cur_t = teacher[r][fp];
    teacher[r][fp] = static_cast<uint8_t>(clamp_val<int>(cur_t + delta, 0, 255));
    teacher_updates++;

    // 3. Student update: guided by updated teacher value outside [128 - x, 128 + x]
    uint8_t teacher_value = teacher[r][fp];
    int u = 0;
    if (teacher_value > SAFAR_TEACHER_INIT + SAFAR_TEACHER_MARGIN_X)
        u = +1;
    else if (teacher_value < SAFAR_TEACHER_INIT - SAFAR_TEACHER_MARGIN_X)
        u = -1;
    else
        u = 0;

    uint32_t s_idx = hash_sector(sector_addr) % SAFAR_STUDENT_SIZE;
    uint8_t cur_s = student[s_idx];

    if (u == +1) {
        student_increments++;
        if (cur_s == 3) student_saturations_at_3++;
    } else if (u == -1) {
        student_decrements++;
        if (cur_s == 0) student_saturations_at_0++;
    } else {
        student_neutrals++;
    }

    student[s_idx] = static_cast<uint8_t>(clamp_val<int>(static_cast<int>(cur_s) + u, 0, 3));
}

void SafarCostPredictor::print_stats(std::ostream &out, uint32_t cpu) const
{
    double accuracy = (total_evaluated > 0) ? (double)(TP + TN) / (double)total_evaluated : 0.0;
    double precision = (TP + FP > 0) ? (double)TP / (double)(TP + FP) : 0.0;
    double recall = (TP + FN > 0) ? (double)TP / (double)(TP + FN) : 0.0;
    double f1 = (precision + recall > 0.0) ? (2.0 * precision * recall) / (precision + recall) : 0.0;
    double fpr = (FP + TN > 0) ? (double)FP / (double)(FP + TN) : 0.0;
    double fnr = (FN + TP > 0) ? (double)FN / (double)(FN + TP) : 0.0;

    uint32_t s_states[4] = {0, 0, 0, 0};
    for (int i = 0; i < SAFAR_STUDENT_SIZE; ++i) {
        if (student[i] <= 3) s_states[student[i]]++;
    }

    uint32_t t_below = 0, t_equal = 0, t_above = 0;
    for (int r = 0; r < SAFAR_RRC_BUCKETS; ++r) {
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            if (teacher[r][fp] < SAFAR_TEACHER_INIT) t_below++;
            else if (teacher[r][fp] == SAFAR_TEACHER_INIT) t_equal++;
            else t_above++;
        }
    }

    const char *rrc_labels[7] = {"0", "1", "2", "4", "8", "16", "32"};

    out << "\n=== SAFAR TWO-LEVEL CACHE-COST PREDICTOR (CPU " << cpu << ") ===\n";
    out << "Note: Evictions during the measurement interval may evaluate sectors installed during warmup.\n";
    out << "--- Confusion Matrix (Positive = Costly [LLC/DRAM], Negative = Cheap [L2]) ---\n";
    out << "Total Evaluated Predictions: " << total_evaluated << "\n";
    out << "True Positives  (TP): " << TP << "\n";
    out << "False Positives (FP): " << FP << "\n";
    out << "False Negatives (FN): " << FN << "\n";
    out << "True Negatives  (TN): " << TN << "\n";
    out << std::fixed << std::setprecision(4);
    out << "Accuracy:  " << accuracy << "\n";
    out << "Precision: " << precision << "\n";
    out << "Recall:    " << recall << "\n";
    out << "F1 Score:  " << f1 << "\n";
    out << "FPR:       " << fpr << "\n";
    out << "FNR:       " << fnr << "\n";

    out << "\n--- Leaf-PTE Source Breakdown ---\n";
    out << "L2   (Cheap)  - Total: " << (l2_pred_cheap + l2_pred_costly)
        << ", Predicted Cheap (TN): " << l2_pred_cheap
        << ", Predicted Costly (FP): " << l2_pred_costly << "\n";
    out << "LLC  (Costly) - Total: " << (llc_pred_cheap + llc_pred_costly)
        << ", Predicted Cheap (FN): " << llc_pred_cheap
        << ", Predicted Costly (TP): " << llc_pred_costly << "\n";
    out << "DRAM (Costly) - Total: " << (dram_pred_cheap + dram_pred_costly)
        << ", Predicted Cheap (FN): " << dram_pred_cheap
        << ", Predicted Costly (TP): " << dram_pred_costly << "\n";

    out << "\n--- Student Table Statistics (Size: " << SAFAR_STUDENT_SIZE << ") ---\n";
    out << "Entries in State 0 (Strong Cheap): " << s_states[0] << "\n";
    out << "Entries in State 1 (Weak Cheap):   " << s_states[1] << "\n";
    out << "Entries in State 2 (Weak Costly):  " << s_states[2] << "\n";
    out << "Entries in State 3 (Strong Costly):" << s_states[3] << "\n";
    out << "Total Increments:         " << student_increments << "\n";
    out << "Total Decrements:         " << student_decrements << "\n";
    out << "Neutral Updates:          " << student_neutrals << "\n";
    out << "Saturations at 0:         " << student_saturations_at_0 << "\n";
    out << "Saturations at 3:         " << student_saturations_at_3 << "\n";
    out << "Index Collisions:         " << student_collisions << "\n";

    out << "\n--- Teacher Table Statistics (Dimensions: 7 x " << STLB_PTES_PER_BLOCK << ") ---\n";
    out << "Confidence Deadband [128 - x, 128 + x]: [" << (SAFAR_TEACHER_INIT - SAFAR_TEACHER_MARGIN_X)
        << ", " << (SAFAR_TEACHER_INIT + SAFAR_TEACHER_MARGIN_X) << "] (x = " << SAFAR_TEACHER_MARGIN_X << ")\n";
    out << "Total Teacher Updates:    " << teacher_updates << "\n";
    out << "Correct Predictions (No Update): " << teacher_correct_no_update << "\n";
    out << "L2-Driven Decrements:     " << teacher_l2_decrements << "\n";
    out << "LLC-Driven Increments:    " << teacher_llc_increments << "\n";
    out << "DRAM-Driven Increments:   " << teacher_dram_increments << "\n";
    out << "Entries < 128 (Cheap):    " << t_below << "\n";
    out << "Entries = 128 (Neutral):  " << t_equal << "\n";
    out << "Entries > 128 (Costly):   " << t_above << "\n";

    out << "Teacher Matrix (RRC x Footprint):\n";
    out << std::setw(12) << "RRC \\ FP";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) {
        out << std::setw(6) << ("fp" + std::to_string(fp));
    }
    out << "\n";
    for (int r = 0; r < SAFAR_RRC_BUCKETS; ++r) {
        out << std::setw(12) << ("rrc" + std::string(rrc_labels[r]));
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            out << std::setw(6) << (uint32_t)teacher[r][fp];
        }
        out << "\n";
    }

    out << "\n--- Lifecycle & Population Statistics ---\n";
    out << "Total Installations (Valid): " << total_installations << "\n";
    out << "Total Eligible Evictions:    " << total_eligible_evictions << "\n";
    out << "Total Evaluated Predictions: " << total_evaluated << "\n";
    out << "Skipped (Invalid Source):    " << skipped_invalid_source << "\n";
    out << "Skipped (Empty Footprint):   " << skipped_empty << "\n";
    out << "Residual Resident Population: " << residual_stats.total << "\n";
    out << "  Residual Predicted Cheap:  " << residual_stats.pred_cheap << "\n";
    out << "  Residual Predicted Costly: " << residual_stats.pred_costly << "\n";
    out << "  Residual Leaf L2:          " << residual_stats.leaf_l2 << "\n";
    out << "  Residual Leaf LLC:         " << residual_stats.leaf_llc << "\n";
    out << "  Residual Leaf DRAM:        " << residual_stats.leaf_dram << "\n";
}

void SafarCostPredictor::print_csv_stats(std::ostream &csv, uint32_t cpu) const
{
    double accuracy = (total_evaluated > 0) ? (double)(TP + TN) / (double)total_evaluated : 0.0;
    double precision = (TP + FP > 0) ? (double)TP / (double)(TP + FP) : 0.0;
    double recall = (TP + FN > 0) ? (double)TP / (double)(TP + FN) : 0.0;
    double f1 = (precision + recall > 0.0) ? (2.0 * precision * recall) / (precision + recall) : 0.0;
    double fpr = (FP + TN > 0) ? (double)FP / (double)(FP + TN) : 0.0;
    double fnr = (FN + TP > 0) ? (double)FN / (double)(FN + TP) : 0.0;

    uint32_t s_states[4] = {0, 0, 0, 0};
    for (int i = 0; i < SAFAR_STUDENT_SIZE; ++i) {
        if (student[i] <= 3) s_states[student[i]]++;
    }

    uint32_t t_below = 0, t_equal = 0, t_above = 0;
    for (int r = 0; r < SAFAR_RRC_BUCKETS; ++r) {
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            if (teacher[r][fp] < SAFAR_TEACHER_INIT) t_below++;
            else if (teacher[r][fp] == SAFAR_TEACHER_INIT) t_equal++;
            else t_above++;
        }
    }

    const char *rrc_labels[7] = {"0", "1", "2", "4", "8", "16", "32"};

    csv << "SAFAR_PREDICTOR_EVALUATED,cpu," << cpu << "," << total_evaluated << "\n";
    csv << "SAFAR_PREDICTOR_TP,cpu," << cpu << "," << TP << "\n";
    csv << "SAFAR_PREDICTOR_FP,cpu," << cpu << "," << FP << "\n";
    csv << "SAFAR_PREDICTOR_FN,cpu," << cpu << "," << FN << "\n";
    csv << "SAFAR_PREDICTOR_TN,cpu," << cpu << "," << TN << "\n";

    csv << std::fixed << std::setprecision(4);
    csv << "SAFAR_PREDICTOR_ACCURACY,cpu," << cpu << "," << accuracy << "\n";
    csv << "SAFAR_PREDICTOR_PRECISION,cpu," << cpu << "," << precision << "\n";
    csv << "SAFAR_PREDICTOR_RECALL,cpu," << cpu << "," << recall << "\n";
    csv << "SAFAR_PREDICTOR_F1,cpu," << cpu << "," << f1 << "\n";
    csv << "SAFAR_PREDICTOR_FPR,cpu," << cpu << "," << fpr << "\n";
    csv << "SAFAR_PREDICTOR_FNR,cpu," << cpu << "," << fnr << "\n";

    csv << "SAFAR_PREDICTOR_L2_TOTAL,cpu," << cpu << "," << (l2_pred_cheap + l2_pred_costly) << "\n";
    csv << "SAFAR_PREDICTOR_L2_PRED_CHEAP,cpu," << cpu << "," << l2_pred_cheap << "\n";
    csv << "SAFAR_PREDICTOR_L2_PRED_COSTLY,cpu," << cpu << "," << l2_pred_costly << "\n";
    csv << "SAFAR_PREDICTOR_LLC_TOTAL,cpu," << cpu << "," << (llc_pred_cheap + llc_pred_costly) << "\n";
    csv << "SAFAR_PREDICTOR_LLC_PRED_CHEAP,cpu," << cpu << "," << llc_pred_cheap << "\n";
    csv << "SAFAR_PREDICTOR_LLC_PRED_COSTLY,cpu," << cpu << "," << llc_pred_costly << "\n";
    csv << "SAFAR_PREDICTOR_DRAM_TOTAL,cpu," << cpu << "," << (dram_pred_cheap + dram_pred_costly) << "\n";
    csv << "SAFAR_PREDICTOR_DRAM_PRED_CHEAP,cpu," << cpu << "," << dram_pred_cheap << "\n";
    csv << "SAFAR_PREDICTOR_DRAM_PRED_COSTLY,cpu," << cpu << "," << dram_pred_costly << "\n";

    csv << "SAFAR_PREDICTOR_STUDENT_STATE_0,cpu," << cpu << "," << s_states[0] << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_STATE_1,cpu," << cpu << "," << s_states[1] << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_STATE_2,cpu," << cpu << "," << s_states[2] << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_STATE_3,cpu," << cpu << "," << s_states[3] << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_INCREMENTS,cpu," << cpu << "," << student_increments << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_DECREMENTS,cpu," << cpu << "," << student_decrements << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_NEUTRALS,cpu," << cpu << "," << student_neutrals << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_SAT_0,cpu," << cpu << "," << student_saturations_at_0 << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_SAT_3,cpu," << cpu << "," << student_saturations_at_3 << "\n";
    csv << "SAFAR_PREDICTOR_STUDENT_COLLISIONS,cpu," << cpu << "," << student_collisions << "\n";

    csv << "SAFAR_PREDICTOR_TEACHER_MARGIN_X,cpu," << cpu << "," << SAFAR_TEACHER_MARGIN_X << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_UPDATES,cpu," << cpu << "," << teacher_updates << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_CORRECT_NO_UPDATE,cpu," << cpu << "," << teacher_correct_no_update << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_L2_DECREMENTS,cpu," << cpu << "," << teacher_l2_decrements << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_LLC_INCREMENTS,cpu," << cpu << "," << teacher_llc_increments << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_DRAM_INCREMENTS,cpu," << cpu << "," << teacher_dram_increments << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_BELOW_128,cpu," << cpu << "," << t_below << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_EQUAL_128,cpu," << cpu << "," << t_equal << "\n";
    csv << "SAFAR_PREDICTOR_TEACHER_ABOVE_128,cpu," << cpu << "," << t_above << "\n";

    csv << "SAFAR_PREDICTOR_INSTALLATIONS,cpu," << cpu << "," << total_installations << "\n";
    csv << "SAFAR_PREDICTOR_ELIGIBLE_EVICTIONS,cpu," << cpu << "," << total_eligible_evictions << "\n";
    csv << "SAFAR_PREDICTOR_SKIPPED_INVALID_SOURCE,cpu," << cpu << "," << skipped_invalid_source << "\n";
    csv << "SAFAR_PREDICTOR_SKIPPED_EMPTY,cpu," << cpu << "," << skipped_empty << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_RESIDENT,cpu," << cpu << "," << residual_stats.total << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_PRED_CHEAP,cpu," << cpu << "," << residual_stats.pred_cheap << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_PRED_COSTLY,cpu," << cpu << "," << residual_stats.pred_costly << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_LEAF_L2,cpu," << cpu << "," << residual_stats.leaf_l2 << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_LEAF_LLC,cpu," << cpu << "," << residual_stats.leaf_llc << "\n";
    csv << "SAFAR_PREDICTOR_RESIDUAL_LEAF_DRAM,cpu," << cpu << "," << residual_stats.leaf_dram << "\n";

    csv << "SAFAR_PREDICTOR_TEACHER_MATRIX,cpu," << cpu << "\n";
    csv << "rrc";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) csv << ",fp" << fp;
    csv << "\n";
    for (int r = 0; r < SAFAR_RRC_BUCKETS; ++r) {
        csv << "rrc" << rrc_labels[r];
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            csv << "," << (uint32_t)teacher[r][fp];
        }
        csv << "\n";
    }
}

SectorTracker::SectorTracker()
{
    cost_predictor.full_reset();
    reset();
}

void SectorTracker::init_sets(uint32_t num_sets)
{
    set_trackers.resize(num_sets);
    for (auto &st : set_trackers) {
        st.reset();
    }
}

void SectorTracker::record_sector_access(uint32_t set, uint64_t sector_tag, uint8_t hit_where)
{
    if (set >= set_trackers.size()) return;
    SetSectorRDTracker &st = set_trackers[set];

    // Source index: 0 = All, 1 = L2 (hit_where == 2), 2 = LLC (hit_where == 3), 3 = DRAM (hit_where == 4)
    int src_idx = -1;
    if (hit_where == 2) src_idx = 1;
    else if (hit_where == 3) src_idx = 2;
    else if (hit_where == 4) src_idx = 3;

    // 1. Normal Per-Set Reuse Distance
    // Search for sector_tag in unbounded lru_stack
    auto it = std::find(st.lru_stack.begin(), st.lru_stack.end(), sector_tag);
    if (it != st.lru_stack.end()) {
        uint64_t normal_dist = std::distance(st.lru_stack.begin(), it);
        int bin = 0;
        if (normal_dist <= 5) {
            bin = static_cast<int>(normal_dist); // 0, 1, 2, 3, 4, 5
        } else if (normal_dist <= 7) {
            bin = 6;
        } else if (normal_dist <= 15) {
            bin = 7;
        } else if (normal_dist <= 31) {
            bin = 8;
        } else if (normal_dist <= 63) {
            bin = 9;
        } else {
            bin = 10;
        }

        normal_rd_hist[0][bin]++;
        if (src_idx != -1) {
            normal_rd_hist[src_idx][bin]++;
        }

        st.lru_stack.erase(it);
    }
    // Sector is now accessed, move to top (MRU) of lru_stack
    st.lru_stack.insert(st.lru_stack.begin(), sector_tag);

    // 2. Post-Eviction Reuse Distance
    // Check if this sector was previously evicted and has an active evict_seq
    auto ev_it = st.evict_seq.find(sector_tag);
    if (ev_it != st.evict_seq.end()) {
        uint64_t te = ev_it->second;
        // Count distinct same-set sectors accessed since eviction time te
        // (these are sectors whose last_seen_seq > te, starting from the second element in stack
        // since the top element is sector_tag itself)
        uint64_t post_dist = 0;
        for (size_t i = 1; i < st.lru_stack.size(); ++i) {
            uint64_t other_tag = st.lru_stack[i];
            auto l_it = st.last_seen_seq.find(other_tag);
            if (l_it != st.last_seen_seq.end() && l_it->second > te) {
                post_dist++;
            }
        }

        int bin = 0;
        if (post_dist == 0) bin = 0;
        else if (post_dist == 1) bin = 1;
        else if (post_dist == 2) bin = 2;
        else if (post_dist <= 4) bin = 3;
        else if (post_dist <= 8) bin = 4;
        else if (post_dist <= 16) bin = 5;
        else if (post_dist <= 32) bin = 6;
        else if (post_dist <= 64) bin = 7;
        else bin = 8;

        post_evict_rd_hist[0][bin]++;
        if (src_idx != -1) {
            post_evict_rd_hist[src_idx][bin]++;
        }

        st.evict_seq.erase(ev_it);
    }

    // Update monotonic counter and last_seen_seq
    st.set_access_counter++;
    st.last_seen_seq[sector_tag] = st.set_access_counter;
}

void SectorTracker::record_sector_eviction(uint32_t set, uint64_t sector_tag)
{
    if (set >= set_trackers.size()) return;
    SetSectorRDTracker &st = set_trackers[set];
    st.evict_seq[sector_tag] = st.set_access_counter;
}

void SectorTracker::reset()
{
    cost_predictor.reset_evaluation_stats();
    history_table.clear();
    for (auto &st : set_trackers) {
        st.reset();
    }
    for (int s = 0; s < 4; ++s) {
        for (int b = 0; b < NUM_NORMAL_RD_BINS; ++b) {
            normal_rd_hist[s][b] = 0;
        }
        for (int b = 0; b < NUM_POST_EVICT_RD_BINS; ++b) {
            post_evict_rd_hist[s][b] = 0;
        }
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            eviction_footprint_all[s][fp] = 0;
            for (int r = 0; r < 2; ++r) {
                eviction_footprint_repeated[r][s][fp] = 0;
            }
        }
    }
    total_sector_misses = 0;
    total_repeated_sector_miss_events = 0;
    repeated_sectors_llc_events = 0;
    repeated_sectors_dram_events = 0;

    total_same_offset_repeat_misses = 0;
    total_diff_offset_repeat_misses = 0;
    pc_stats.clear();
}

void SectorTracker::record_miss(uint64_t vpn, bool is_non_compulsory, uint64_t ip)
{
    uint64_t sector_id = get_sector_id(vpn);
    SectorHistory &sh = history_table[sector_id];

    sh.total_misses++;
    total_sector_misses++;

    bool is_sector_repeat = (sh.total_misses >= 2);
    if (is_sector_repeat) {
        total_repeated_sector_miss_events++;
    }

    if (ip != 0) {
        pc_stats[ip].total_misses++;
        if (is_non_compulsory || is_sector_repeat) {
            pc_stats[ip].repeat_misses++;
        }
    }

    if (is_non_compulsory) {
        sh.noncompulsory_misses++;
    }

    // Offset analysis within sector
    uint32_t offset = vpn % STLB_PTES_PER_BLOCK;
    if (sh.missed_offset_bitmap & (1u << offset)) {
        sh.same_offset_repeat_misses++;
        total_same_offset_repeat_misses++;
    } else {
        if (sh.missed_offset_bitmap != 0) {
            sh.diff_offset_repeat_misses++;
            total_diff_offset_repeat_misses++;
        }
        sh.missed_offset_bitmap |= (1u << offset);
    }
}

void SectorTracker::record_fill_source(uint64_t vpn, uint8_t hit_where)
{
    if (hit_where < 2 || hit_where > 4) return; // Only L2, LLC, DRAM
    uint64_t sector_id = get_sector_id(vpn);
    SectorHistory &sh = history_table[sector_id];

    if (hit_where == 2) {
        sh.l2_bound_misses++;
    } else if (hit_where == 3) {
        sh.llc_bound_misses++;
        sh.expensive_misses++;
    } else if (hit_where == 4) {
        sh.dram_bound_misses++;
        sh.expensive_misses++;
    }

    if (sh.total_misses >= 2) {
        if (hit_where == 3) repeated_sectors_llc_events++;
        else if (hit_where == 4) repeated_sectors_dram_events++;
    }
}

void SectorTracker::record_eviction_footprint(uint64_t sector_tag, uint8_t leaf_source, uint32_t footprint, uint64_t ip)
{
    if (footprint < 1 || footprint > STLB_PTES_PER_BLOCK) return;
    uint32_t fp_idx = footprint - 1;

    int src_idx = 0; // 0 = All/Other
    if (leaf_source == 2) src_idx = 1;      // L2
    else if (leaf_source == 3) src_idx = 2; // LLC
    else if (leaf_source == 4) src_idx = 3; // DRAM

    if (ip != 0) {
        pc_stats[ip].total_evictions++;
        pc_stats[ip].fill_level_evictions[0]++;
        pc_stats[ip].fp_by_fill_level[0][fp_idx]++;
        if (src_idx > 0) {
            pc_stats[ip].fill_level_evictions[src_idx]++;
            pc_stats[ip].fp_by_fill_level[src_idx][fp_idx]++;
        }
    }

    // Overall eviction footprint by fill source
    eviction_footprint_all[0][fp_idx]++;
    if (src_idx > 0) {
        eviction_footprint_all[src_idx][fp_idx]++;
    }

    // Check repeat misses for this sector in history_table
    auto it = history_table.find(sector_tag);
    if (it != history_table.end()) {
        uint64_t m = it->second.total_misses;
        // Cumulative repeated sectors for >=2 and >=3
        // Index 0: >= 2, Index 1: >= 3
        if (m >= 2) {
            eviction_footprint_repeated[0][0][fp_idx]++;
            if (src_idx > 0) eviction_footprint_repeated[0][src_idx][fp_idx]++;
        }
        if (m >= 3) {
            eviction_footprint_repeated[1][0][fp_idx]++;
            if (src_idx > 0) eviction_footprint_repeated[1][src_idx][fp_idx]++;
        }
    }
}

PCAnalysisResults SectorTracker::analyze_pc_stats() const
{
    PCAnalysisResults res;
    res.all_pc_list.reserve(pc_stats.size());

    for (const auto &kv : pc_stats) {
        LocalPCRecord rec;
        rec.pc = kv.first;
        rec.total_misses = kv.second.total_misses;
        rec.repeat_misses = kv.second.repeat_misses;
        rec.total_evictions = kv.second.total_evictions;
        for (int s = 0; s < 4; ++s) {
            rec.fill_level_evictions[s] = kv.second.fill_level_evictions[s];
            uint64_t max_ev = 0;
            for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                rec.fp_by_fill_level[s][fp] = kv.second.fp_by_fill_level[s][fp];
                if (rec.fp_by_fill_level[s][fp] > max_ev) {
                    max_ev = rec.fp_by_fill_level[s][fp];
                    rec.dominant_fp[s] = fp + 1;
                }
            }
        }
        res.all_pc_list.push_back(rec);
    }

    for (const auto &rec : res.all_pc_list) {
        if (rec.total_misses >= 2 || rec.repeat_misses >= 1) {
            res.repeating_pc_list.push_back(rec);
        }
    }

    std::sort(res.repeating_pc_list.begin(), res.repeating_pc_list.end(), [](const LocalPCRecord &a, const LocalPCRecord &b) {
        if (a.repeat_misses != b.repeat_misses)
            return a.repeat_misses > b.repeat_misses;
        if (a.total_misses != b.total_misses)
            return a.total_misses > b.total_misses;
        if (a.total_evictions != b.total_evictions)
            return a.total_evictions > b.total_evictions;
        return a.pc < b.pc;
    });

    size_t n_rep = res.repeating_pc_list.size();
    res.n10 = std::min((size_t)10, n_rep);
    res.n15 = std::min((size_t)15, n_rep);
    res.n30 = std::min((size_t)30, n_rep);

    auto compute_cat_stats = [&](const std::string &name, const std::vector<LocalPCRecord> &list, size_t count) -> PCCatStats {
        PCCatStats cs;
        cs.name = name;
        cs.total_pcs = count;
        for (size_t i = 0; i < count; ++i) {
            const auto &rec = list[i];
            for (int s = 0; s < 4; ++s) {
                if (rec.fill_level_evictions[s] > 0) cs.pcs_with_source[s]++;
                cs.total_events[s] += rec.fill_level_evictions[s];
                for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                    if (rec.fp_by_fill_level[s][fp] > 0) cs.pcs_obs_fp[s][fp]++;
                    cs.events_fp[s][fp] += rec.fp_by_fill_level[s][fp];
                }
            }
        }
        return cs;
    };

    res.cat_list.push_back(compute_cat_stats("All PCs", res.all_pc_list, res.all_pc_list.size()));
    res.cat_list.push_back(compute_cat_stats("All Repeating PCs", res.repeating_pc_list, n_rep));
    res.cat_list.push_back(compute_cat_stats("Top 10 Repeating PCs", res.repeating_pc_list, res.n10));
    res.cat_list.push_back(compute_cat_stats("Top 15 Repeating PCs", res.repeating_pc_list, res.n15));
    res.cat_list.push_back(compute_cat_stats("Top 30 Repeating PCs", res.repeating_pc_list, res.n30));

    return res;
}

void SectorTracker::print_stats(std::ostream &out, uint32_t cpu) const
{
    uint64_t unique_sectors = history_table.size();
    uint64_t sectors_miss_ge2 = 0;
    uint64_t sectors_miss_ge3 = 0;
    uint64_t sectors_expensive_ge2 = 0;
    uint64_t sectors_expensive_ge3 = 0;

    // Histogram bins: 1, 2, 3-4, 5-8, 9-16, 17-32, 33+
    uint64_t hist_unique[7] = {0};
    uint64_t hist_l2[7] = {0};
    uint64_t hist_llc[7] = {0};
    uint64_t hist_dram[7] = {0};

    auto get_bin = [](uint64_t m) -> int {
        if (m <= 1) return 0;
        if (m == 2) return 1;
        if (m <= 4) return 2;
        if (m <= 8) return 3;
        if (m <= 16) return 4;
        if (m <= 32) return 5;
        return 6;
    };

    for (const auto &kv : history_table) {
        const SectorHistory &sh = kv.second;
        if (sh.total_misses >= 2) sectors_miss_ge2++;
        if (sh.total_misses >= 3) sectors_miss_ge3++;
        if (sh.expensive_misses >= 2) sectors_expensive_ge2++;
        if (sh.expensive_misses >= 3) sectors_expensive_ge3++;

        int bin = get_bin(sh.total_misses);
        hist_unique[bin]++;
        hist_l2[bin] += sh.l2_bound_misses;
        hist_llc[bin] += sh.llc_bound_misses;
        hist_dram[bin] += sh.dram_bound_misses;
    }

    out << "\n=== SAFAR SECTOR-LEVEL MISS REPEATABILITY & PERSISTENCE (CPU " << cpu << ") ===\n";
    out << "sector_repeat_unique_sectors: " << unique_sectors << "\n";
    out << "sector_repeat_sectors_with_ge2_misses: " << sectors_miss_ge2 << "\n";
    out << "sector_repeat_sectors_with_ge3_misses: " << sectors_miss_ge3 << "\n";
    out << "sector_repeat_total_miss_events_repeated_sectors: " << total_repeated_sector_miss_events << "\n";
    out << "sector_repeat_llc_events_repeated_sectors: " << repeated_sectors_llc_events << "\n";
    out << "sector_repeat_dram_events_repeated_sectors: " << repeated_sectors_dram_events << "\n";
    out << "sector_repeat_sectors_with_ge2_expensive_refills: " << sectors_expensive_ge2 << "\n";
    out << "sector_repeat_sectors_with_ge3_expensive_refills: " << sectors_expensive_ge3 << "\n";
    out << "sector_repeat_same_offset_repeat_misses: " << total_same_offset_repeat_misses << "\n";
    out << "sector_repeat_diff_offset_repeat_misses: " << total_diff_offset_repeat_misses << "\n";

    out << "\nOffline Retrospective Analysis - Sector Miss-Frequency Histogram:\n";
    out << std::setw(15) << "Miss Episodes" << std::setw(15) << "Unique Sectors"
        << std::setw(15) << "L2 Events" << std::setw(15) << "LLC Events" << std::setw(15) << "DRAM Events" << "\n";
    const char *bin_names[7] = {"1", "2", "3-4", "5-8", "9-16", "17-32", "33+"};
    for (int i = 0; i < 7; ++i) {
        out << std::setw(15) << bin_names[i]
            << std::setw(15) << hist_unique[i]
            << std::setw(15) << hist_l2[i]
            << std::setw(15) << hist_llc[i]
            << std::setw(15) << hist_dram[i] << "\n";
    }

    // Normal Per-Set Reuse Distance Histogram Table
    const char *norm_bin_labels[NUM_NORMAL_RD_BINS] = {
        "0", "1", "2", "3", "4", "5", "6-7", "8-15", "16-31", "32-63", "64+"
    };
    out << "\nNormal Per-Set Reuse Distance (Unbounded LRU Stack):\n";
    out << std::setw(12) << "Distance"
        << std::setw(15) << "All_Sectors"
        << std::setw(15) << "L2_Cheap"
        << std::setw(15) << "LLC_Costly"
        << std::setw(15) << "DRAM_Costly" << "\n";
    for (int i = 0; i < NUM_NORMAL_RD_BINS; ++i) {
        out << std::setw(12) << norm_bin_labels[i]
            << std::setw(15) << normal_rd_hist[0][i]
            << std::setw(15) << normal_rd_hist[1][i]
            << std::setw(15) << normal_rd_hist[2][i]
            << std::setw(15) << normal_rd_hist[3][i] << "\n";
    }

    // Post-Eviction Reuse Distance Histogram Table
    const char *post_bin_labels[NUM_POST_EVICT_RD_BINS] = {
        "0", "1", "2", "3-4", "5-8", "9-16", "17-32", "33-64", "65+"
    };
    out << "\nPost-Eviction Per-Set Reuse Distance:\n";
    out << std::setw(12) << "Distance"
        << std::setw(15) << "All_Sectors"
        << std::setw(15) << "L2_Cheap"
        << std::setw(15) << "LLC_Costly"
        << std::setw(15) << "DRAM_Costly" << "\n";
    for (int i = 0; i < NUM_POST_EVICT_RD_BINS; ++i) {
        out << std::setw(12) << post_bin_labels[i]
            << std::setw(15) << post_evict_rd_hist[0][i]
            << std::setw(15) << post_evict_rd_hist[1][i]
            << std::setw(15) << post_evict_rd_hist[2][i]
            << std::setw(15) << post_evict_rd_hist[3][i] << "\n";
    }

    // STLB Eviction Footprint by Refill Source Table
    const char* repeat_titles[2] = {
        ">=2 Repeated Sectors", ">=3 Repeated Sectors"
    };

    auto print_fp_table = [&](const string &title, const uint64_t mat[4][STLB_PTES_PER_BLOCK]) {
        out << "\n" << title << ":\n";
        out << std::setw(12) << "Footprint"
            << std::setw(15) << "All_Sectors"
            << std::setw(15) << "L2_Cheap"
            << std::setw(15) << "LLC_Costly"
            << std::setw(15) << "DRAM_Costly" << "\n";
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            out << std::setw(12) << (fp + 1)
                << std::setw(15) << mat[0][fp]
                << std::setw(15) << mat[1][fp]
                << std::setw(15) << mat[2][fp]
                << std::setw(15) << mat[3][fp] << "\n";
        }
    };

    print_fp_table("STLB Eviction Footprint by Refill Source (All Evictions)", eviction_footprint_all);
    for (int r = 0; r < 2; ++r) {
        print_fp_table(string("STLB Eviction Footprint by Refill Source (") + repeat_titles[r] + ")", eviction_footprint_repeated[r]);
    }

    // -------------------------------------------------------------
    // Combined PC, Fill-Level, and Footprint Characterization
    // -------------------------------------------------------------
    auto pca = analyze_pc_stats();
    const char* src_labels[4] = {"ALL", "L2", "LLC", "DRAM"};

    out << "\nHistogram of Count of PCs Observing Particular Footprint (by Fill Level):\n";
    out << std::left << std::setw(24) << "Category"
        << std::setw(8) << "Source" << std::right
        << std::setw(12) << "PCs_w_Src";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) {
        out << std::setw(10) << ("Obs_FP" + std::to_string(fp));
    }
    out << "\n";
    for (const auto &cs : pca.cat_list) {
        for (int s = 0; s < 4; ++s) {
            out << std::left << std::setw(24) << (s == 0 ? cs.name : "")
                << std::setw(8) << src_labels[s] << std::right
                << std::setw(12) << cs.pcs_with_source[s];
            for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                out << std::setw(10) << cs.pcs_obs_fp[s][fp];
            }
            out << "\n";
        }
    }

    out << "\nAggregate Eviction Footprint Events by PC Category (by Fill Level):\n";
    out << std::left << std::setw(24) << "Category"
        << std::setw(8) << "Source" << std::right
        << std::setw(16) << "Total_Evictions";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) {
        out << std::setw(12) << ("FP" + std::to_string(fp) + "_Events");
    }
    out << "\n";
    for (const auto &cs : pca.cat_list) {
        for (int s = 0; s < 4; ++s) {
            out << std::left << std::setw(24) << (s == 0 ? cs.name : "")
                << std::setw(8) << src_labels[s] << std::right
                << std::setw(16) << cs.total_events[s];
            for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                out << std::setw(12) << cs.events_fp[s][fp];
            }
            out << "\n";
        }
    }

    cost_predictor.print_stats(out, cpu);
}

void SectorTracker::print_csv_stats(std::ostream &csv, uint32_t cpu) const
{
    const string prefix = "Core_" + std::to_string(cpu) + "_";
    uint64_t unique_sectors = history_table.size();
    uint64_t sectors_miss_ge2 = 0;
    uint64_t sectors_miss_ge3 = 0;
    uint64_t sectors_expensive_ge2 = 0;
    uint64_t sectors_expensive_ge3 = 0;

    uint64_t hist_unique[7] = {0};
    uint64_t hist_l2[7] = {0};
    uint64_t hist_llc[7] = {0};
    uint64_t hist_dram[7] = {0};

    auto get_bin = [](uint64_t m) -> int {
        if (m <= 1) return 0;
        if (m == 2) return 1;
        if (m <= 4) return 2;
        if (m <= 8) return 3;
        if (m <= 16) return 4;
        if (m <= 32) return 5;
        return 6;
    };

    for (const auto &kv : history_table) {
        const SectorHistory &sh = kv.second;
        if (sh.total_misses >= 2) sectors_miss_ge2++;
        if (sh.total_misses >= 3) sectors_miss_ge3++;
        if (sh.expensive_misses >= 2) sectors_expensive_ge2++;
        if (sh.expensive_misses >= 3) sectors_expensive_ge3++;

        int bin = get_bin(sh.total_misses);
        hist_unique[bin]++;
        hist_l2[bin] += sh.l2_bound_misses;
        hist_llc[bin] += sh.llc_bound_misses;
        hist_dram[bin] += sh.dram_bound_misses;
    }

    csv << prefix << "sector_repeat_unique_sectors," << unique_sectors << "\n";
    csv << prefix << "sector_repeat_sectors_with_ge2_misses," << sectors_miss_ge2 << "\n";
    csv << prefix << "sector_repeat_sectors_with_ge3_misses," << sectors_miss_ge3 << "\n";
    csv << prefix << "sector_repeat_total_miss_events_repeated_sectors," << total_repeated_sector_miss_events << "\n";
    csv << prefix << "sector_repeat_llc_events_repeated_sectors," << repeated_sectors_llc_events << "\n";
    csv << prefix << "sector_repeat_dram_events_repeated_sectors," << repeated_sectors_dram_events << "\n";
    csv << prefix << "sector_repeat_sectors_with_ge2_expensive_refills," << sectors_expensive_ge2 << "\n";
    csv << prefix << "sector_repeat_sectors_with_ge3_expensive_refills," << sectors_expensive_ge3 << "\n";
    csv << prefix << "sector_repeat_same_offset_repeat_misses," << total_same_offset_repeat_misses << "\n";
    csv << prefix << "sector_repeat_diff_offset_repeat_misses," << total_diff_offset_repeat_misses << "\n";

    // Sector miss-frequency histogram table
    csv << "SECTOR_MISS_FREQUENCY_HISTOGRAM,cpu," << cpu << "\n";
    csv << "episodes,unique_sectors,l2_events,llc_events,dram_events\n";
    const char *bin_names[7] = {"1", "2", "3-4", "5-8", "9-16", "17-32", "33+"};
    for (int i = 0; i < 7; ++i) {
        csv << bin_names[i] << "," << hist_unique[i] << "," << hist_l2[i] << "," << hist_llc[i] << "," << hist_dram[i] << "\n";
    }

    // Normal Per-Set Reuse Distance CSV Table
    const char *norm_bin_labels[NUM_NORMAL_RD_BINS] = {
        "0", "1", "2", "3", "4", "5", "6-7", "8-15", "16-31", "32-63", "64+"
    };
    csv << "SECTOR_NORMAL_SET_REUSE_DISTANCE,cpu," << cpu << "\n";
    csv << "distance,all_sectors,l2_cheap,llc_costly,dram_costly\n";
    for (int i = 0; i < NUM_NORMAL_RD_BINS; ++i) {
        csv << norm_bin_labels[i] << "," << normal_rd_hist[0][i] << "," << normal_rd_hist[1][i]
            << "," << normal_rd_hist[2][i] << "," << normal_rd_hist[3][i] << "\n";
    }

    // Post-Eviction Reuse Distance CSV Table
    const char *post_bin_labels[NUM_POST_EVICT_RD_BINS] = {
        "0", "1", "2", "3-4", "5-8", "9-16", "17-32", "33-64", "65+"
    };
    csv << "SECTOR_POST_EVICTION_SET_REUSE_DISTANCE,cpu," << cpu << "\n";
    csv << "distance,all_sectors,l2_cheap,llc_costly,dram_costly\n";
    for (int i = 0; i < NUM_POST_EVICT_RD_BINS; ++i) {
        csv << post_bin_labels[i] << "," << post_evict_rd_hist[0][i] << "," << post_evict_rd_hist[1][i]
            << "," << post_evict_rd_hist[2][i] << "," << post_evict_rd_hist[3][i] << "\n";
    }

    // STLB Eviction Footprint by Refill Source CSV Tables
    csv << "STLB_EVICTION_FOOTPRINT_BY_SOURCE_ALL,cpu," << cpu << "\n";
    csv << "footprint,all_sectors,l2_cheap,llc_costly,dram_costly\n";
    for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
        csv << (fp + 1) << "," << eviction_footprint_all[0][fp] << "," << eviction_footprint_all[1][fp]
            << "," << eviction_footprint_all[2][fp] << "," << eviction_footprint_all[3][fp] << "\n";
    }

    const char* repeat_csv_tags[2] = {
        "REPEAT_GE2", "REPEAT_GE3"
    };
    for (int r = 0; r < 2; ++r) {
        csv << "STLB_EVICTION_FOOTPRINT_BY_SOURCE_" << repeat_csv_tags[r] << ",cpu," << cpu << "\n";
        csv << "footprint,all_sectors,l2_cheap,llc_costly,dram_costly\n";
        for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
            csv << (fp + 1) << "," << eviction_footprint_repeated[r][0][fp] << "," << eviction_footprint_repeated[r][1][fp]
                << "," << eviction_footprint_repeated[r][2][fp] << "," << eviction_footprint_repeated[r][3][fp] << "\n";
        }
    }

    // -------------------------------------------------------------
    // PC, Fill-Level, and Footprint CSV Tables
    // -------------------------------------------------------------
    auto pca = analyze_pc_stats();
    const char* src_labels[4] = {"ALL", "L2", "LLC", "DRAM"};
    const char* cat_csv_names[5] = {
        "All_PCs", "All_Repeating_PCs", "Top_10_Repeating", "Top_15_Repeating", "Top_30_Repeating"
    };

    csv << "PC_FILL_LEVEL_FOOTPRINT_HISTOGRAM_UNIQUE_PCS,cpu," << cpu << "\n";
    csv << "category,source,pcs_with_source";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) csv << ",fp" << fp;
    csv << "\n";
    for (size_t c = 0; c < pca.cat_list.size(); ++c) {
        for (int s = 0; s < 4; ++s) {
            csv << cat_csv_names[c] << "," << src_labels[s] << "," << pca.cat_list[c].pcs_with_source[s];
            for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                csv << "," << pca.cat_list[c].pcs_obs_fp[s][fp];
            }
            csv << "\n";
        }
    }

    csv << "PC_FILL_LEVEL_FOOTPRINT_HISTOGRAM_EVENTS,cpu," << cpu << "\n";
    csv << "category,source,total_events";
    for (int fp = 1; fp <= STLB_PTES_PER_BLOCK; ++fp) csv << ",fp" << fp;
    csv << "\n";
    for (size_t c = 0; c < pca.cat_list.size(); ++c) {
        for (int s = 0; s < 4; ++s) {
            csv << cat_csv_names[c] << "," << src_labels[s] << "," << pca.cat_list[c].total_events[s];
            for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp) {
                csv << "," << pca.cat_list[c].events_fp[s][fp];
            }
            csv << "\n";
        }
    }

    cost_predictor.print_csv_stats(csv, cpu);
}
