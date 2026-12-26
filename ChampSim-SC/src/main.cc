#define _BSD_SOURCE

#include <getopt.h>
#include "ooo_cpu.h"
#include "uncore.h"
#include "config_params.h"
#include "lamp.h"
#include "stlb_miss_analysis.h"
#include <fstream>

uint8_t warmup_complete[NUM_CPUS], 
	simulation_complete[NUM_CPUS], 
	all_warmup_complete = 0, 
	all_simulation_complete = 0,
	MAX_INSTR_DESTINATIONS = NUM_INSTR_DESTINATIONS,
	knob_cloudsuite = 0,
	knob_low_bandwidth = 0,
	knob_traffic_only_packets = TRAFFIC_ONLY_PACKETS,
	knob_stlb_oracle = STLB_ORACLE,
	knob_flush_on_end = FLUSH_ON_END;

uint64_t warmup_instructions     = 1000000,
	 simulation_instructions = 10000000,
	 champsim_seed;

time_t start_time;


template <typename T>
void write_csv_scalar(ostream& csv, const string& key, const T& value)
{
	csv << key << ',' << value << '\n';
}

template <typename Labels, typename Values>
void write_csv_vector(ostream& csv, const string& key, const Labels& labels, const Values& values)
{
	csv << key;
	for (const auto& label : labels)
		csv << ',' << label;
	csv << '\n' << key;
	for (const auto& value : values)
		csv << ',' << value;
	csv << '\n';
}

struct EffectiveFootprintStats {
	double avg_ptes = 0.0;        // Average accessed PTEs per evicted block: sum(f * fp[f-1]) / evictions
	double slot_util_pct = 0.0;   // Effective footprint % of block capacity: 100 * avg_ptes / ptes_per_block
	double valid_util_pct = 0.0;  // Effective footprint % of valid PTEs: 100 * sum(f * fp[f-1]) / sum(v * valid[v])
};

static EffectiveFootprintStats compute_effective_footprint(
	const uint64_t *fp_hist, const uint64_t *valid_hist, uint64_t evictions, uint32_t ptes_per_block)
{
	EffectiveFootprintStats s;
	if (evictions == 0 || ptes_per_block == 0) return s;
	uint64_t total_accessed_ptes = 0;
	for (uint32_t f = 1; f <= ptes_per_block; ++f)
		total_accessed_ptes += static_cast<uint64_t>(f) * fp_hist[f - 1];
	uint64_t total_valid_ptes = 0;
	for (uint32_t v = 1; v <= ptes_per_block; ++v)
		total_valid_ptes += static_cast<uint64_t>(v) * valid_hist[v];

	s.avg_ptes = static_cast<double>(total_accessed_ptes) / static_cast<double>(evictions);
	s.slot_util_pct = 100.0 * s.avg_ptes / static_cast<double>(ptes_per_block);
	s.valid_util_pct = (total_valid_ptes == 0) ? 0.0 : (100.0 * static_cast<double>(total_accessed_ptes) / static_cast<double>(total_valid_ptes));
	return s;
}

void write_csv_stats()
{
	ostream& csv = cout;
	csv << "CSV_STATS_BEGIN\n";
	csv << fixed << setprecision(4);
	const vector<string> cache_labels{"1", "2", "3", "4", "5", "6", "7", "8"};
	const vector<string> footprint_names{"load", "rfo", "prefetch", "translation"};
	const vector<string> rrc_labels{"1", "2", "4", "8", "16", "32"};
	for (uint32_t cpu = 0; cpu < NUM_CPUS; ++cpu) {
		const string prefix = "Core_" + to_string(cpu) + '_';
		const double instructions = ooo_cpu[cpu].finish_sim_instr;
		const double accuracy = ooo_cpu[cpu].num_branch == 0 ? 0.0 :
			100.0 * (ooo_cpu[cpu].num_branch - ooo_cpu[cpu].branch_mispredictions) / ooo_cpu[cpu].num_branch;
		const double mpki = instructions == 0 ? 0.0 : 1000.0 * ooo_cpu[cpu].branch_mispredictions / instructions;

		write_csv_scalar(csv, prefix + "ipc", ooo_cpu[cpu].finish_sim_cycle == 0 ? 0.0 : instructions / ooo_cpu[cpu].finish_sim_cycle);
		write_csv_scalar(csv, prefix + "instructions", ooo_cpu[cpu].finish_sim_instr);
		write_csv_scalar(csv, prefix + "cycles", ooo_cpu[cpu].finish_sim_cycle);
		write_csv_scalar(csv, prefix + "branch_pred_accuracy", accuracy);
		write_csv_scalar(csv, prefix + "branch_pred_mpki", mpki);
		write_csv_vector(csv, prefix + "branch_types",
			vector<string>{"NOT_BRANCH", "BRANCH_DIRECT_JUMP", "BRANCH_INDIRECT", "BRANCH_CONDITIONAL",
				"BRANCH_DIRECT_CALL", "BRANCH_INDIRECT_CALL", "BRANCH_RETURN", "BRANCH_OTHER"},
			ooo_cpu[cpu].total_branch_types);

		const vector<string> access_type_labels{"load", "rfo", "prefetch", "writeback", "translation"};
		CACHE *reported_levels[] = {&ooo_cpu[cpu].L1D, &ooo_cpu[cpu].L1I, &ooo_cpu[cpu].L2C,
			&ooo_cpu[cpu].ITLB, &ooo_cpu[cpu].DTLB, &ooo_cpu[cpu].STLB, &uncore.LLC};
		for (CACHE *level : reported_levels) {
			uint64_t accesses = 0, hits = 0, misses = 0;
			for (uint32_t type = 0; type < NUM_TYPES; ++type) {
				accesses += level->roi_access[cpu][type];
				hits += level->roi_hit[cpu][type];
				misses += level->roi_miss[cpu][type];
			}

			csv << "cache,cpu,accesses,hits,misses,MPKI,miss_rate\n";
			csv << level->NAME << ',' << cpu << ',' << accesses << ',' << hits << ',' << misses << ','
				<< (instructions == 0 ? 0.0 : 1000.0 * misses / instructions) << ','
				<< (accesses == 0 ? 0.0 : 100.0 * misses / accesses) << '\n';
			write_csv_vector(csv, prefix + level->NAME + "_accesses_by_type", access_type_labels, level->roi_access[cpu]);
			write_csv_vector(csv, prefix + level->NAME + "_hits_by_type", access_type_labels, level->roi_hit[cpu]);
			write_csv_vector(csv, prefix + level->NAME + "_misses_by_type", access_type_labels, level->roi_miss[cpu]);
			const vector<string> trans_subtype_labels{"none", "ptw", "lamp"};
			write_csv_vector(csv, prefix + level->NAME + "_trans_accesses_by_subtype", trans_subtype_labels, level->roi_trans_access[cpu]);
			write_csv_vector(csv, prefix + level->NAME + "_trans_hits_by_subtype", trans_subtype_labels, level->roi_trans_hit[cpu]);
			write_csv_vector(csv, prefix + level->NAME + "_trans_misses_by_subtype", trans_subtype_labels, level->roi_trans_miss[cpu]);
			if (level->cache_type != IS_LLC)
				write_csv_vector(csv, prefix + level->NAME + "_rrc", rrc_labels, level->rrc);
		}

		CACHE *levels[] = {&ooo_cpu[cpu].L1D, &ooo_cpu[cpu].L2C};
		for (CACHE *level : levels)
			for (uint32_t type = 0; type < 4; ++type) {
				const string key = prefix + level->NAME + '_' + footprint_names[type];
				write_csv_scalar(csv, key + "_footprint_evictions", level->footprint_evictions[type]);
				write_csv_vector(csv, key + "_footprint", cache_labels, level->footprint[type]);
			}
		const string stlb_key_prefix = (stlb_block_mode == STLB_BLOCK_ANALYSIS ? "SHADOW_STLB" : "STLB");
		const string stlb_suffix = (stlb_block_mode == STLB_BLOCK_SEZNEC ? "_seznec" : (stlb_block_mode == STLB_BLOCK_DECOUPLED ? "_decoupled" : (stlb_block_mode == STLB_BLOCK_SPARSITY ? "_sparsity" : (stlb_block_mode == STLB_BLOCK_DETAIL ? "_detail" : (stlb_block_mode == STLB_BLOCK_ANALYSIS ? "" : "_default")))));
		write_csv_scalar(csv, prefix + stlb_key_prefix + "_hits" + stlb_suffix, ooo_cpu[cpu].STLB.stlb_block_hits);
		write_csv_scalar(csv, prefix + stlb_key_prefix + "_misses" + stlb_suffix, ooo_cpu[cpu].STLB.stlb_block_misses);
		string stlb_mode_prefix = "STLB";
		if (stlb_block_mode == STLB_BLOCK_ANALYSIS) stlb_mode_prefix = "SHADOW_STLB";
		else if (stlb_block_mode == STLB_BLOCK_SPARSITY) stlb_mode_prefix = "STLB_SPARSITY";
		else if (stlb_block_mode == STLB_BLOCK_DETAIL) stlb_mode_prefix = "STLB_DETAIL";
		else if (stlb_block_mode == STLB_BLOCK_DECOUPLED) stlb_mode_prefix = "STLB_DECOUPLED";
		else if (stlb_block_mode == STLB_BLOCK_SEZNEC) stlb_mode_prefix = "STLB_SEZNEC";
		
		write_csv_vector(csv, prefix + stlb_mode_prefix + "_rrc" + stlb_suffix, rrc_labels, ooo_cpu[cpu].STLB.shadow_stlb_rrc);
		write_csv_scalar(csv, prefix + stlb_mode_prefix + "_block_footprint_evictions", ooo_cpu[cpu].STLB.stlb_block_evictions);
		vector<string> stlb_footprint_labels;
		for (uint32_t ptes = 1; ptes <= STLB_PTES_PER_BLOCK; ++ptes)
			stlb_footprint_labels.push_back(to_string(ptes));
		write_csv_vector(csv, prefix + stlb_mode_prefix + "_block_footprint", stlb_footprint_labels,
			ooo_cpu[cpu].STLB.stlb_block_footprint);
		vector<string> stlb_valid_labels;
		for (uint32_t valid = 0; valid <= STLB_PTES_PER_BLOCK; ++valid)
			stlb_valid_labels.push_back(to_string(valid));
		write_csv_vector(csv, prefix + stlb_mode_prefix + "_valid_entries_on_eviction", stlb_valid_labels,
			ooo_cpu[cpu].STLB.stlb_valid_entries_on_eviction);
		{
			EffectiveFootprintStats ef = compute_effective_footprint(
				ooo_cpu[cpu].STLB.stlb_block_footprint,
				ooo_cpu[cpu].STLB.stlb_valid_entries_on_eviction,
				ooo_cpu[cpu].STLB.stlb_block_evictions,
				STLB_PTES_PER_BLOCK);
			write_csv_scalar(csv, prefix + stlb_mode_prefix + "_effective_footprint_ptes", ef.avg_ptes);
			write_csv_scalar(csv, prefix + stlb_mode_prefix + "_effective_footprint_pct", ef.slot_util_pct);
			write_csv_scalar(csv, prefix + stlb_mode_prefix + "_effective_footprint_vs_valid_pct", ef.valid_util_pct);
		}

		csv << stlb_mode_prefix << "_VALID_FOOTPRINT_MATRIX," << cpu << "\nvalid";
		for (uint32_t fp = 0; fp <= STLB_PTES_PER_BLOCK; ++fp) csv << ",fp" << fp;
		csv << "\n";
		for (uint32_t v = 0; v <= STLB_PTES_PER_BLOCK; ++v) {
			csv << v;
			for (uint32_t fp = 0; fp <= STLB_PTES_PER_BLOCK; ++fp)
				csv << ',' << ooo_cpu[cpu].STLB.stlb_valid_footprint_matrix[v][fp];
			csv << '\n';
		}
		if (stlb_block_mode == STLB_BLOCK_SPARSITY) {
			const vector<string> hit_where_labels{"pwc", "l1d", "l2c", "llc", "dram"};
			write_csv_scalar(csv, prefix + "STLB_sparsity_cross_subblock_count", ooo_cpu[cpu].STLB.stlb_sparsity_cross_subblock_count);
			write_csv_vector(csv, prefix + "STLB_sparsity_hit_where_filter", hit_where_labels, ooo_cpu[cpu].STLB.stlb_sparsity_hit_where);
			write_csv_scalar(csv, prefix + "STLB_sparsity_existing_way_choosen", ooo_cpu[cpu].STLB.stlb_sparsity_existing_way_count);
			write_csv_scalar(csv, prefix + "STLB_sparsity_invalid_way_choosen", ooo_cpu[cpu].STLB.stlb_sparsity_invalid_way_count);
			write_csv_scalar(csv, prefix + "STLB_sparsity_lru_way_choosen", ooo_cpu[cpu].STLB.stlb_sparsity_lru_way_count);
			write_csv_scalar(csv, prefix + "STLB_sparsity_random_pte_evictions", ooo_cpu[cpu].STLB.stlb_sparsity_random_pte_evictions);
			write_csv_scalar(csv, prefix + "STLB_sparsity_prefilled_ptes_total", ooo_cpu[cpu].STLB.stlb_sparsity_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "STLB_sparsity_prefilled_ptes_hit", ooo_cpu[cpu].STLB.stlb_sparsity_prefilled_ptes_hit);
			double prefilled_accuracy = (ooo_cpu[cpu].STLB.stlb_sparsity_prefilled_ptes_total == 0) ? 0.0 : (100.0 * ooo_cpu[cpu].STLB.stlb_sparsity_prefilled_ptes_hit / ooo_cpu[cpu].STLB.stlb_sparsity_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "STLB_sparsity_prefilled_accuracy_percent", prefilled_accuracy);
		}
		if (stlb_block_mode == STLB_BLOCK_DETAIL) {
			write_csv_scalar(csv, prefix + "STLB_detail_prefilled_ptes_total", ooo_cpu[cpu].STLB.stlb_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "STLB_detail_prefilled_ptes_hit", ooo_cpu[cpu].STLB.stlb_prefilled_ptes_hit);
			double detail_prefilled_accuracy = (ooo_cpu[cpu].STLB.stlb_prefilled_ptes_total == 0) ? 0.0 : (100.0 * ooo_cpu[cpu].STLB.stlb_prefilled_ptes_hit / ooo_cpu[cpu].STLB.stlb_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "STLB_detail_prefilled_accuracy_percent", detail_prefilled_accuracy);
		}
		if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			ooo_cpu[cpu].STLB.decoupled_stlb.print_csv_stats(csv, cpu);
		}
		if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
			ooo_cpu[cpu].STLB.seznec_stlb.print_csv_stats(csv, cpu);
		}
		if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
			write_csv_scalar(csv, prefix + "SHADOW_STLB_prefilled_ptes_total", ooo_cpu[cpu].STLB.shadow_stlb_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "SHADOW_STLB_prefilled_ptes_hit", ooo_cpu[cpu].STLB.shadow_stlb_prefilled_ptes_hit);
			double shadow_prefilled_accuracy = (ooo_cpu[cpu].STLB.shadow_stlb_prefilled_ptes_total == 0) ? 0.0 : (100.0 * ooo_cpu[cpu].STLB.shadow_stlb_prefilled_ptes_hit / ooo_cpu[cpu].STLB.shadow_stlb_prefilled_ptes_total);
			write_csv_scalar(csv, prefix + "SHADOW_STLB_prefilled_accuracy_percent", shadow_prefilled_accuracy);

			// Emit CSV stats for all 3 parallel shadow STLB block sizes (2, 4, and 8 PTEs/block)
			const char* stlb_bound_names_shadow[3] = {"L2_BOUND", "LLC_BOUND", "DRAM_BOUND"};
			const vector<string> stlb_rrc_labels_shadow{"0", "1", "2", "4", "8", "16", "32"};
			for (uint32_t k = 0; k < CACHE::NUM_SHADOW_STLB_CONFIGS; ++k) {
				const auto &sh = ooo_cpu[cpu].STLB.shadow_stlb_multi[k];
				const uint32_t N = sh.ptes_per_block;
				const string tag = "SHADOW_STLB_" + to_string(N) + "pte";
				write_csv_scalar(csv, prefix + tag + "_sets", sh.num_sets);
				write_csv_scalar(csv, prefix + tag + "_ways", sh.num_ways);
				write_csv_scalar(csv, prefix + tag + "_hits", sh.hits);
				write_csv_scalar(csv, prefix + tag + "_misses", sh.misses);
				write_csv_vector(csv, prefix + tag + "_rrc", rrc_labels, sh.rrc);
				write_csv_scalar(csv, prefix + tag + "_block_footprint_evictions", sh.evictions);

				csv << prefix + tag + "_block_footprint";
				for (uint32_t fp = 1; fp <= N; ++fp) csv << ',' << fp;
				csv << '\n' << prefix + tag + "_block_footprint";
				for (uint32_t fp = 0; fp < N; ++fp) csv << ',' << sh.footprint[fp];
				csv << '\n';

				csv << prefix + tag + "_valid_entries_on_eviction";
				for (uint32_t v = 0; v <= N; ++v) csv << ',' << v;
				csv << '\n' << prefix + tag + "_valid_entries_on_eviction";
				for (uint32_t v = 0; v <= N; ++v) csv << ',' << sh.valid_entries_on_eviction[v];
				csv << '\n';

				{
					EffectiveFootprintStats ef = compute_effective_footprint(
						sh.footprint, sh.valid_entries_on_eviction, sh.evictions, N);
					write_csv_scalar(csv, prefix + tag + "_effective_footprint_ptes", ef.avg_ptes);
					write_csv_scalar(csv, prefix + tag + "_effective_footprint_pct", ef.slot_util_pct);
					write_csv_scalar(csv, prefix + tag + "_effective_footprint_vs_valid_pct", ef.valid_util_pct);
				}

				csv << tag << "_VALID_FOOTPRINT_MATRIX," << cpu << "\nvalid";
				for (uint32_t fp = 0; fp <= N; ++fp) csv << ",fp" << fp;
				csv << "\n";
				for (uint32_t v = 0; v <= N; ++v) {
					csv << v;
					for (uint32_t fp = 0; fp <= N; ++fp)
						csv << ',' << sh.valid_footprint_matrix[v][fp];
					csv << '\n';
				}

				write_csv_scalar(csv, prefix + tag + "_prefilled_ptes_total", sh.prefilled_ptes_total);
				write_csv_scalar(csv, prefix + tag + "_prefilled_ptes_hit", sh.prefilled_ptes_hit);
				write_csv_scalar(csv, prefix + tag + "_prefilled_ptes_evicted_unused", sh.prefilled_ptes_evicted_unused);
				double acc = (sh.prefilled_ptes_total == 0) ? 0.0 : (100.0 * sh.prefilled_ptes_hit / sh.prefilled_ptes_total);
				double waste = (sh.prefilled_ptes_total == 0) ? 0.0 : (100.0 * sh.prefilled_ptes_evicted_unused / sh.prefilled_ptes_total);
				write_csv_scalar(csv, prefix + tag + "_prefilled_accuracy_percent", acc);
				write_csv_scalar(csv, prefix + tag + "_prefilled_waste_percent", waste);

				for (uint32_t b = 0; b < 3; ++b) {
					csv << "RRC_FOOTPRINT," << tag << "_NON_COMPULSORY_" << stlb_bound_names_shadow[b] << ",cpu," << cpu << '\n';
					csv << "rrc";
					for (uint32_t fp = 1; fp <= N; ++fp) csv << ',' << fp;
					csv << '\n';
					for (uint32_t r = 0; r < 7; ++r) {
						csv << "rrc" << stlb_rrc_labels_shadow[r];
						for (uint32_t fp = 0; fp < N; ++fp)
							csv << ',' << sh.non_compulsory_rrc_footprint[b][r][fp];
						csv << '\n';
					}
				}
			}
		}
		// Unified cross-design STLB pollution metrics (all STLB designs: baseline/P2TLB, detail, sparsity, decoupled, seznec)
		{
			if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
				ooo_cpu[cpu].STLB.stlb_pollution.sync_from_decoupled(ooo_cpu[cpu].STLB.decoupled_stlb.stats());
			} else if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
				ooo_cpu[cpu].STLB.stlb_pollution.sync_from_seznec(ooo_cpu[cpu].STLB.seznec_stlb.stats());
			}
			const auto &pol = ooo_cpu[cpu].STLB.stlb_pollution;
			const double induced_pct = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.induced_pollution_misses / pol.eval_misses);
			const double direct_pct  = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.direct_pollution_misses / pol.eval_misses);
			const double spec_acc    = (pol.spec_ptes_inserted == 0) ? 0.0 : (100.0 * pol.spec_ptes_hit / pol.spec_ptes_inserted);
			const double spec_waste  = (pol.spec_ptes_inserted == 0) ? 0.0 : (100.0 * pol.spec_ptes_evicted_unused / pol.spec_ptes_inserted);
			const double dead_pct    = (pol.demand_ptes_evicted == 0) ? 0.0 : (100.0 * pol.dead_demand_evictions / pol.demand_ptes_evicted);
			const double dead_mpct   = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.dead_entry_pollution_misses / pol.eval_misses);
			const int64_t net_saved  = static_cast<int64_t>(pol.saved_misses) - static_cast<int64_t>(pol.induced_pollution_misses);

			write_csv_scalar(csv, prefix + "STLB_pollution_ref_sets", pol.ref_num_sets);
			write_csv_scalar(csv, prefix + "STLB_pollution_ref_ways", pol.ref_num_ways);
			write_csv_scalar(csv, prefix + "STLB_pollution_demand_accesses", pol.demand_accesses);
			write_csv_scalar(csv, prefix + "STLB_pollution_eval_hits", pol.eval_hits);
			write_csv_scalar(csv, prefix + "STLB_pollution_eval_misses", pol.eval_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_baseline_hits", pol.baseline_hits);
			write_csv_scalar(csv, prefix + "STLB_pollution_baseline_misses", pol.baseline_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_induced_misses", pol.induced_pollution_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_saved_misses", pol.saved_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_net_misses_saved", net_saved);
			write_csv_scalar(csv, prefix + "STLB_pollution_induced_miss_pct", induced_pct);
			write_csv_scalar(csv, prefix + "STLB_pollution_direct_spec_displacements", pol.direct_spec_displacements);
			write_csv_scalar(csv, prefix + "STLB_pollution_direct_misses", pol.direct_pollution_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_direct_miss_pct", direct_pct);
			write_csv_scalar(csv, prefix + "STLB_pollution_spec_ptes_inserted", pol.spec_ptes_inserted);
			write_csv_scalar(csv, prefix + "STLB_pollution_spec_ptes_hit", pol.spec_ptes_hit);
			write_csv_scalar(csv, prefix + "STLB_pollution_spec_ptes_evicted_unused", pol.spec_ptes_evicted_unused);
			write_csv_scalar(csv, prefix + "STLB_pollution_spec_pte_accuracy_pct", spec_acc);
			write_csv_scalar(csv, prefix + "STLB_pollution_spec_pte_waste_pct", spec_waste);
			write_csv_scalar(csv, prefix + "STLB_pollution_demand_ptes_evicted", pol.demand_ptes_evicted);
			write_csv_scalar(csv, prefix + "STLB_pollution_dead_demand_evictions", pol.dead_demand_evictions);
			write_csv_scalar(csv, prefix + "STLB_pollution_dead_demand_eviction_pct", dead_pct);
			write_csv_scalar(csv, prefix + "STLB_pollution_dead_entry_displacements", pol.dead_entry_displacements);
			write_csv_scalar(csv, prefix + "STLB_pollution_dead_entry_misses", pol.dead_entry_pollution_misses);
			write_csv_scalar(csv, prefix + "STLB_pollution_dead_entry_miss_pct", dead_mpct);
		}
		write_csv_scalar(csv, prefix + "STLB_repl_policy", (stlb_repl_policy == STLB_REPL_RRIP ? "RRIP" : "LRU"));
		write_csv_scalar(csv, prefix + "STLB_rrip_bits", stlb_rrip_bits);
		write_csv_scalar(csv, prefix + "STLB_compulsory_misses", ooo_cpu[cpu].STLB.stlb_compulsory_misses);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_misses", ooo_cpu[cpu].STLB.stlb_non_compulsory_misses);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_leaf_l2_hits", ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_l2_hits);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_leaf_llc_hits", ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_llc_hits);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_leaf_dram_hits", ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_dram_hits);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_tracked", ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_tracked_dram_bound", ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked_dram_bound);
		write_csv_scalar(csv, prefix + "STLB_non_compulsory_tracked_llc_bound", ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked_llc_bound);
		double avg_ptw_cycles = (ooo_cpu[cpu].STLB.total_ptw_count == 0) ? 0.0 :
			((double)ooo_cpu[cpu].STLB.total_ptw_cycles / ooo_cpu[cpu].STLB.total_ptw_count);
		write_csv_scalar(csv, prefix + "STLB_total_ptw_cycles", ooo_cpu[cpu].STLB.total_ptw_cycles);
		write_csv_scalar(csv, prefix + "STLB_total_ptw_count", ooo_cpu[cpu].STLB.total_ptw_count);
		write_csv_scalar(csv, prefix + "STLB_avg_ptw_cycles", avg_ptw_cycles);

		const char* stlb_bound_names[3] = {"L2_BOUND", "LLC_BOUND", "DRAM_BOUND"};
		const vector<string> stlb_rrc_labels{"0", "1", "2", "4", "8", "16", "32"};
		for (uint32_t b = 0; b < 3; ++b) {
			csv << "RRC_FOOTPRINT,STLB_NON_COMPULSORY_" << stlb_bound_names[b] << ",cpu," << cpu << '\n';
			csv << "rrc";
			for (uint32_t ptes = 1; ptes <= STLB_PTES_PER_BLOCK; ++ptes)
				csv << ',' << ptes;
			csv << '\n';
			for (uint32_t r = 0; r < 7; ++r) {
				csv << "rrc" << stlb_rrc_labels[r];
				for (uint32_t fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp)
					csv << ',' << ooo_cpu[cpu].STLB.stlb_non_compulsory_rrc_footprint[b][r][fp];
				csv << '\n';
			}
		}

		ooo_cpu[cpu].STLB.sector_tracker.print_csv_stats(csv, cpu);

		uint64_t ptes_per_page = PAGE_SIZE / 8;
		uint64_t log2_ptes = lg2(ptes_per_page);
		int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;

		for (int page_level = 0; page_level < walk_depth; ++page_level) {
			string level_label = "level";
			if (page_level == walk_depth - 1) {
				level_label += "PT_hits";
			} else if (walk_depth == 4) {
				if (page_level == 0) level_label += "PML4_hits";
				else if (page_level == 1) level_label += "PDP_hits";
				else if (page_level == 2) level_label += "PD_hits";
			} else {
				level_label += to_string(walk_depth - 1 - page_level) + "_hits";
			}
			const uint64_t *hits = ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[page_level];
			csv << "PTW," << cpu << ',' << level_label << ",pwc,l1d,l1i,l2c,llc,dram\n";
			csv << "PTW," << cpu << ',' << level_label << ','
				<< ooo_cpu[cpu].STLB.pagetable_pwc_hits[page_level] << ',' << hits[0]
				<< ",0," << hits[1] << ',' << hits[2] << ',' << hits[3] << '\n';
		}

		write_csv_vector(csv, "L2C_translation_rrc", rrc_labels, ooo_cpu[cpu].L2C.rrc);
		vector<string> pte_valid_labels;
		for (uint32_t valid = 0; valid <= 8; ++valid)
			pte_valid_labels.push_back(to_string(valid));
		write_csv_vector(csv, prefix + "L2C_translation_valid_entries_on_eviction", pte_valid_labels,
			ooo_cpu[cpu].L2C.translation_valid_entries_on_eviction);
		write_csv_scalar(csv, prefix + "L2C_valid_count_zero_events", ooo_cpu[cpu].L2C.valid_count_zero_events);

		csv << "L2C_VALID_FOOTPRINT_MATRIX," << cpu << "\nvalid,fp0,fp1,fp2,fp3,fp4,fp5,fp6,fp7,fp8\n";
		for (uint32_t v = 0; v <= 8; ++v) {
			csv << v;
			for (uint32_t fp = 0; fp <= 8; ++fp)
				csv << ',' << ooo_cpu[cpu].L2C.translation_valid_footprint_matrix[v][fp];
			csv << '\n';
		}

		CACHE *translation_levels[] = {&ooo_cpu[cpu].L2C};
		for (CACHE *level : translation_levels) {
			csv << "RRC_FOOTPRINT," << level->NAME << ",cpu," << cpu << ",ptw_level,pt\n";
			csv << "rrc,1,2,3,4,5,6,7,8\n";
			for (uint32_t bucket = 0; bucket < 6; ++bucket) {
				csv << "rrc" << rrc_labels[bucket];
				for (uint32_t footprint = 0; footprint < 8; ++footprint)
					csv << ',' << level->translation_rrc_footprint[bucket][footprint];
				csv << '\n';
			}
		}
	}

	for (uint32_t type = 0; type < 4; ++type) {
		const string key = "LLC_" + footprint_names[type];
		write_csv_scalar(csv, key + "_footprint_evictions", uncore.LLC.footprint_evictions[type]);
		write_csv_vector(csv, key + "_footprint", cache_labels, uncore.LLC.footprint[type]);
	}

	write_csv_vector(csv, "LLC_translation_rrc", rrc_labels, uncore.LLC.rrc);
	vector<string> pte_valid_labels;
	for (uint32_t valid = 0; valid <= 8; ++valid)
		pte_valid_labels.push_back(to_string(valid));
	write_csv_vector(csv, "LLC_translation_valid_entries_on_eviction", pte_valid_labels,
		uncore.LLC.translation_valid_entries_on_eviction);
	write_csv_scalar(csv, "LLC_valid_count_zero_events", uncore.LLC.valid_count_zero_events);

	csv << "LLC_VALID_FOOTPRINT_MATRIX\nvalid,fp0,fp1,fp2,fp3,fp4,fp5,fp6,fp7,fp8\n";
	for (uint32_t v = 0; v <= 8; ++v) {
		csv << v;
		for (uint32_t fp = 0; fp <= 8; ++fp)
			csv << ',' << uncore.LLC.translation_valid_footprint_matrix[v][fp];
		csv << '\n';
	}
	
	{
		csv << "RRC_FOOTPRINT," << uncore.LLC.NAME << ",ptw_level,pt\n";
		csv << "rrc,1,2,3,4,5,6,7,8\n";
		for (uint32_t bucket = 0; bucket < 6; ++bucket) {
			csv << "rrc" << rrc_labels[bucket];
			for (uint32_t footprint = 0; footprint < 8; ++footprint)
				csv << ',' << uncore.LLC.translation_rrc_footprint[bucket][footprint];
			csv << '\n';
		}
	}

	csv << "LLC_reuse_dist_hist, 0, 1, 2-3, 4-7, 8-15, 16-31, 32-63, 64-127, 128-255, 256+\n";
	cout << "LLC_reuse_dist_hist";
	int more_than_256 = 0;
	for(int b=0; b< 32; b++){
		if(b<9)
		csv << ", " << uncore.LLC.collect_stats.hist_reuse_distance[b];
		else if(b>=9) more_than_256 += uncore.LLC.collect_stats.hist_reuse_distance[b];
	}
	csv  << ", " << more_than_256 << '\n';

	csv << "DRAM_reuse_dist_hist, 0, 1, 2-3, 4-7, 8-15, 16-31, 32-63, 64-127, 128-255, 256+\n";
	cout << "DRAM_reuse_dist_hist";
	more_than_256 = 0;
	for(int b=0; b< 32; b++){
		if(b<9)
		csv << ", " << uncore.DRAM.collect_stats.hist_reuse_distance[b];
		else if (b>=9) more_than_256 += uncore.DRAM.collect_stats.hist_reuse_distance[b];
	}
	csv << ", " << more_than_256 << '\n';

	auto print_offset_hist = [](CollectStats &collect_stats, string obj) {
		int hist_same_offset[32] = {0}, hist_diff_offset[32] = {0};
		for(auto &entry : collect_stats.line_history) {
			int a = entry.second.same_offset_touched;
			int bucket = -1;
			while(a > 0){
				a = a >> 1;
				bucket++;	
			}
			bucket++;
			hist_same_offset[bucket]++;

			int b = entry.second.diff_offset_touched;
			bucket = -1;
			while(b > 0){
				b = b >> 1;
				bucket++;	
			}
			bucket++;
			hist_diff_offset[bucket]++;
		}

		csv <<obj<<"_repitions_or_freqc, 1, 2-3, 4-7, 8-15, 16-31, 32-127, 128-255, 256-511, 512+\n";
		csv <<obj<<"_same_offset_blocks";
		int more_than_512 = 0;
		for(int b=1; b< 32; b++){
			if(b<9) 
				csv << ", " << hist_same_offset[b];
			else if(b>=9)
				more_than_512 += hist_same_offset[b];
		}
		csv << ", " << more_than_512 << '\n';

		csv << obj<<"_diff_offset_blocks";
		more_than_512 = 0;
		for(int b=1; b< 32; b++){
			if(b<9) 
				csv << ", " << hist_diff_offset[b];
			else if(b>=9)
				more_than_512 += hist_diff_offset[b];
		}
		csv <<", " << more_than_512 << '\n';
	};

	print_offset_hist(uncore.LLC.collect_stats, "LLC");
	print_offset_hist(uncore.DRAM.collect_stats, "DRAM");

	// LAMP: Emit structured LAMP CSV rows (LAMP,<cpu>,...) for every simulated core
	for (uint32_t i = 0; i < NUM_CPUS; i++) {
		lamp_system.print_csv_stats(csv, i);
	}

	csv << "CSV_STATS_END\n";
}

void record_line_history(uint64_t pte_address, CollectStats &collect_stats)
{
	long long int& current_access_number = collect_stats.current_access_number;
	auto& line_history = collect_stats.line_history;
	auto& reuse_bucket = collect_stats.hist_reuse_distance;

	uint64_t cl_addr = pte_address >> LOG2_BLOCK_SIZE;
	auto found = line_history.find(cl_addr);
	if (found == line_history.end()) {
		LineHistory new_history;
		new_history.used_footprint = 1u << ((pte_address >> 3) & 7);
		new_history.last_cache_access_count = ++current_access_number;
		line_history[cl_addr] = new_history;
	} else {
		LineHistory &history = found->second;
		uint8_t new_bit = 1u << ((pte_address >> 3) & 7);

		// if footprint is already used, check if same offset or different offset is touched
		if(history.used_footprint)
		{
			if (history.used_footprint & new_bit)
				history.same_offset_touched++;
			else
				history.diff_offset_touched++;
		}

		history.used_footprint |= new_bit;

		if(history.last_cache_access_count < 0) {
			history.last_cache_access_count = ++current_access_number;
			history.reuse_count++;
			return;
		}

		int distance = current_access_number - history.last_cache_access_count;
		int bucket =-1;
		while(distance > 0) {
			distance = distance >> 2;
			bucket++;
		}	
		bucket++;
		reuse_bucket[bucket]++;

		history.last_cache_access_count = ++current_access_number;
		history.reuse_count++;
	}		
}

// PAGE TABLE
uint32_t PAGE_TABLE_LATENCY = 0, SWAP_LATENCY = 0;
STLB_BLOCK_MODE stlb_block_mode = DEFAULT_DECOUPLED_STLB ? STLB_BLOCK_DECOUPLED : (DEFAULT_SEZNEC_STLB ? STLB_BLOCK_SEZNEC : DEFAULT_STLB_BLOCK_MODE);
STLB_REPL_POLICY stlb_repl_policy = DEFAULT_STLB_REPL_POLICY;
uint32_t stlb_rrip_bits = DEFAULT_STLB_RRIP_BITS;
// Runtime configuration for SAFAR Decoupled Variable-Width Sectored STLB
// (initialized from compile-time defaults and overridable via CLI flags).
static safar::DecoupledSTLBConfig g_decoupled_stlb_cfg;
static bool g_decoupled_latency_override = false;
// Runtime configuration for Seznec (N, P)-Decoupled Sectored STLB (ISCA 1994)
static seznec::SeznecSTLBConfig g_seznec_stlb_cfg;
static bool g_seznec_latency_override = false;
PTW_BOUND_MODE ptw_bound_mode = DEFAULT_PTW_BOUND_MODE;
PTW_LATENCY_MODE ptw_latency_mode = DEFAULT_PTW_LATENCY_MODE;
queue <uint64_t > page_queue;
map <uint64_t, uint64_t> page_table, inverse_table, recent_page, unique_cl[NUM_CPUS];
uint64_t previous_ppage, num_adjacent_page, num_cl[NUM_CPUS], allocated_pages, num_page[NUM_CPUS], minor_fault[NUM_CPUS], major_fault[NUM_CPUS];

bool lookup_allocated_pte(uint32_t cpu, uint64_t vpn, uint64_t *ppn)
{
	uint64_t high_bit_mask = rotr64(cpu, lg2(NUM_CPUS));
	auto found = page_table.find(vpn | high_bit_mask);
	if (found == page_table.end())
		return false;
	*ppn = found->second;
	return true;
}

void record_roi_stats(uint32_t cpu, CACHE *cache)
{
	for (uint32_t i=0; i<NUM_TYPES; i++) {
		cache->roi_access[cpu][i] = cache->sim_access[cpu][i];
		cache->roi_hit[cpu][i] = cache->sim_hit[cpu][i];
		cache->roi_miss[cpu][i] = cache->sim_miss[cpu][i];
	}
	for (uint32_t i=0; i<NUM_TRANS_SUBTYPES; i++) {
		cache->roi_trans_access[cpu][i] = cache->sim_trans_access[cpu][i];
		cache->roi_trans_hit[cpu][i] = cache->sim_trans_hit[cpu][i];
		cache->roi_trans_miss[cpu][i] = cache->sim_trans_miss[cpu][i];
	}
}

void print_roi_stats(uint32_t cpu, CACHE *cache)
{
	uint64_t TOTAL_ACCESS = 0, TOTAL_HIT = 0, TOTAL_MISS = 0;

	for (uint32_t i=0; i<NUM_TYPES; i++) {
		TOTAL_ACCESS += cache->roi_access[cpu][i];
		TOTAL_HIT += cache->roi_hit[cpu][i];
		TOTAL_MISS += cache->roi_miss[cpu][i];
	}

	cout << cache->NAME;
	cout << " TOTAL     ACCESS: " << setw(10) << TOTAL_ACCESS << "  HIT: " << setw(10) << TOTAL_HIT << "  MISS: " << setw(10) << TOTAL_MISS << endl;

	cout << cache->NAME;
	cout << " LOAD      ACCESS: " << setw(10) << cache->roi_access[cpu][0] << "  HIT: " << setw(10) << cache->roi_hit[cpu][0] << "  MISS: " << setw(10) << cache->roi_miss[cpu][0] << endl;

	cout << cache->NAME;
	cout << " RFO       ACCESS: " << setw(10) << cache->roi_access[cpu][1] << "  HIT: " << setw(10) << cache->roi_hit[cpu][1] << "  MISS: " << setw(10) << cache->roi_miss[cpu][1] << endl;

	cout << cache->NAME;
	cout << " PREFETCH  ACCESS: " << setw(10) << cache->roi_access[cpu][2] << "  HIT: " << setw(10) << cache->roi_hit[cpu][2] << "  MISS: " << setw(10) << cache->roi_miss[cpu][2] << endl;

	cout << cache->NAME;
	cout << " WRITEBACK ACCESS: " << setw(10) << cache->roi_access[cpu][3] << "  HIT: " << setw(10) << cache->roi_hit[cpu][3] << "  MISS: " << setw(10) << cache->roi_miss[cpu][3] << endl;

	cout << cache->NAME;
	cout << " TRANSLATION ACCESS: " << setw(8) << cache->roi_access[cpu][4] << "  HIT: " << setw(10) << cache->roi_hit[cpu][4] << "  MISS: " << setw(10) << cache->roi_miss[cpu][4] << endl;
	if (cache->roi_trans_access[cpu][TRANS_SUBTYPE_PTW] > 0 || cache->roi_trans_access[cpu][TRANS_SUBTYPE_LAMP] > 0) {
		cout << cache->NAME;
		cout << "   PTW       ACCESS: " << setw(8) << cache->roi_trans_access[cpu][TRANS_SUBTYPE_PTW] << "  HIT: " << setw(10) << cache->roi_trans_hit[cpu][TRANS_SUBTYPE_PTW] << "  MISS: " << setw(10) << cache->roi_trans_miss[cpu][TRANS_SUBTYPE_PTW] << endl;
		cout << cache->NAME;
		cout << "   LAMP      ACCESS: " << setw(8) << cache->roi_trans_access[cpu][TRANS_SUBTYPE_LAMP] << "  HIT: " << setw(10) << cache->roi_trans_hit[cpu][TRANS_SUBTYPE_LAMP] << "  MISS: " << setw(10) << cache->roi_trans_miss[cpu][TRANS_SUBTYPE_LAMP] << endl;
	}

	cout << cache->NAME;
	cout << " PREFETCH  REQUESTED: " << setw(10) << cache->pf_requested << "  ISSUED: " << setw(10) << cache->pf_issued;
	cout << "  USEFUL: " << setw(10) << cache->pf_useful << "  USELESS: " << setw(10) << cache->pf_useless << endl;

	cout << cache->NAME;
	cout << " AVERAGE MISS LATENCY: " << (1.0*(cache->total_miss_latency))/TOTAL_MISS << " cycles" << endl;
	if (cache->NAME == "STLB") {
		const string stlb_suffix = (stlb_block_mode == STLB_BLOCK_SEZNEC ? "seznec" : (stlb_block_mode == STLB_BLOCK_DECOUPLED ? "decoupled" : (stlb_block_mode == STLB_BLOCK_SPARSITY ? "sparsity" : (stlb_block_mode == STLB_BLOCK_DETAIL ? "detail" : "default"))));
		if (stlb_block_mode == STLB_BLOCK_ANALYSIS)
			cout << "SHADOW STLB BLOCK HITS: " << cache->stlb_block_hits << " SHADOW STLB BLOCK MISSES: " << cache->stlb_block_misses << endl;
		else
			cout << "STLB HITS_" << stlb_suffix << ": " << cache->stlb_block_hits << " MISSES_" << stlb_suffix << ": " << cache->stlb_block_misses << endl;
		cout << "SHADOW STLB BLOCK EVICTIONS: " << cache->stlb_block_evictions << endl;
		cout << "SHADOW STLB BLOCK FOOTPRINT (PTEs 1.." << STLB_PTES_PER_BLOCK << "):";
		for (int footprint = 0; footprint < STLB_PTES_PER_BLOCK; ++footprint)
			cout << ' ' << cache->stlb_block_footprint[footprint];
		cout << endl;
		{
			EffectiveFootprintStats ef = compute_effective_footprint(
				cache->stlb_block_footprint, cache->stlb_valid_entries_on_eviction,
				cache->stlb_block_evictions, STLB_PTES_PER_BLOCK);
			const string ef_label = (stlb_block_mode == STLB_BLOCK_DETAIL)
				? "STLB DETAIL EFFECTIVE FOOTPRINT"
				: ((stlb_block_mode == STLB_BLOCK_SPARSITY)
					? "STLB SPARSITY EFFECTIVE FOOTPRINT"
					: "SHADOW STLB BLOCK EFFECTIVE FOOTPRINT");
			cout << ef_label << ": " << ef.avg_ptes << " / " << STLB_PTES_PER_BLOCK
			     << " PTEs (" << ef.slot_util_pct << "% of block, " << ef.valid_util_pct << "% of valid)" << endl;
		}
		cout << "SHADOW STLB BLOCK VALID ENTRIES ON EVICTION (0.." << STLB_PTES_PER_BLOCK << "):";
		for (int valid = 0; valid <= STLB_PTES_PER_BLOCK; ++valid)
			cout << ' ' << cache->stlb_valid_entries_on_eviction[valid];
		cout << endl;
		cout << "SHADOW STLB BLOCK VALID x FOOTPRINT MATRIX (rows=valid 0.." << STLB_PTES_PER_BLOCK << ", cols=footprint 0.." << STLB_PTES_PER_BLOCK << "):" << endl;
		for (int valid = 0; valid <= STLB_PTES_PER_BLOCK; ++valid) {
			cout << "  valid " << valid << ":";
			for (int fp = 0; fp <= STLB_PTES_PER_BLOCK; ++fp)
				cout << ' ' << cache->stlb_valid_footprint_matrix[valid][fp];
			cout << endl;
		}
		if (stlb_block_mode == STLB_BLOCK_SPARSITY) {
			cout << "STLB SPARSITY CROSS SUBBLOCK COUNT: " << cache->stlb_sparsity_cross_subblock_count << endl;
			cout << "STLB SPARSITY HIT_WHERE FILTER HISTOGRAM (0=pwc 1=l1d 2=l2c 3=llc 4=dram):";
			for (int hw = 0; hw < 5; ++hw)
				cout << ' ' << cache->stlb_sparsity_hit_where[hw];
			cout << endl;
			cout << "STLB SPARSITY EXISTING WAY COUNT: " << cache->stlb_sparsity_existing_way_count << endl;
			cout << "STLB SPARSITY INVALID WAY COUNT: " << cache->stlb_sparsity_invalid_way_count << endl;
			cout << "STLB SPARSITY LRU WAY COUNT: " << cache->stlb_sparsity_lru_way_count << endl;
			cout << "STLB SPARSITY RANDOM PTE EVICTIONS: " << cache->stlb_sparsity_random_pte_evictions << endl;
			cout << "STLB SPARSITY PREFILLED PTES TOTAL: " << cache->stlb_sparsity_prefilled_ptes_total << endl;
			cout << "STLB SPARSITY PREFILLED PTES HIT: " << cache->stlb_sparsity_prefilled_ptes_hit << endl;
			double prefilled_acc = (cache->stlb_sparsity_prefilled_ptes_total == 0) ? 0.0 : (100.0 * cache->stlb_sparsity_prefilled_ptes_hit / cache->stlb_sparsity_prefilled_ptes_total);
			cout << "STLB SPARSITY PREFILLED HIT ACCURACY: " << prefilled_acc << "%" << endl;
		}
		if (stlb_block_mode == STLB_BLOCK_DETAIL) {
			cout << "STLB DETAIL PREFILLED PTES TOTAL: " << cache->stlb_prefilled_ptes_total << endl;
			cout << "STLB DETAIL PREFILLED PTES HIT: " << cache->stlb_prefilled_ptes_hit << endl;
			double detail_prefilled_acc = (cache->stlb_prefilled_ptes_total == 0) ? 0.0 : (100.0 * cache->stlb_prefilled_ptes_hit / cache->stlb_prefilled_ptes_total);
			cout << "STLB DETAIL PREFILLED HIT ACCURACY: " << detail_prefilled_acc << "%" << endl;
		}
		if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			cache->decoupled_stlb.print_stats(cout, cpu);
		}
		if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
			cache->seznec_stlb.print_stats(cout, cpu);
		}
		if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
			cout << "SHADOW STLB PREFILLED PTES TOTAL: " << cache->shadow_stlb_prefilled_ptes_total << endl;
			cout << "SHADOW STLB PREFILLED PTES HIT: " << cache->shadow_stlb_prefilled_ptes_hit << endl;
			double shadow_prefilled_acc = (cache->shadow_stlb_prefilled_ptes_total == 0) ? 0.0 : (100.0 * cache->shadow_stlb_prefilled_ptes_hit / cache->shadow_stlb_prefilled_ptes_total);
			cout << "SHADOW STLB PREFILLED HIT ACCURACY: " << shadow_prefilled_acc << "%" << endl;

			// Print all 3 parallel shadow STLB block sizes (2, 4, and 8 PTEs/block)
			for (uint32_t k = 0; k < CACHE::NUM_SHADOW_STLB_CONFIGS; ++k) {
				const auto &sh = cache->shadow_stlb_multi[k];
				const uint32_t N = sh.ptes_per_block;
				cout << "--- SHADOW STLB [" << N << " PTE/block, " << sh.num_sets << " sets x " << sh.num_ways << " ways] ---" << endl;
				cout << "SHADOW STLB (" << N << "PTE) HITS: " << sh.hits << " MISSES: " << sh.misses << endl;
				cout << "SHADOW STLB (" << N << "PTE) EVICTIONS: " << sh.evictions << endl;
				cout << "SHADOW STLB (" << N << "PTE) FOOTPRINT (PTEs 1.." << N << "):";
				for (uint32_t fp = 0; fp < N; ++fp) cout << ' ' << sh.footprint[fp];
				cout << endl;
				{
					EffectiveFootprintStats ef = compute_effective_footprint(
						sh.footprint, sh.valid_entries_on_eviction, sh.evictions, N);
					cout << "SHADOW STLB (" << N << "PTE) EFFECTIVE FOOTPRINT: " << ef.avg_ptes << " / " << N
					     << " PTEs (" << ef.slot_util_pct << "% of block, " << ef.valid_util_pct << "% of valid)" << endl;
				}
				cout << "SHADOW STLB (" << N << "PTE) VALID ENTRIES ON EVICTION (0.." << N << "):";
				for (uint32_t v = 0; v <= N; ++v) cout << ' ' << sh.valid_entries_on_eviction[v];
				cout << endl;
				cout << "SHADOW STLB (" << N << "PTE) VALID x FOOTPRINT MATRIX (rows=valid 0.." << N << ", cols=footprint 0.." << N << "):" << endl;
				for (uint32_t v = 0; v <= N; ++v) {
					cout << "  valid " << v << ":";
					for (uint32_t fp = 0; fp <= N; ++fp) cout << ' ' << sh.valid_footprint_matrix[v][fp];
					cout << endl;
				}
				cout << "SHADOW STLB (" << N << "PTE) PREFILLED PTES TOTAL: " << sh.prefilled_ptes_total << endl;
				cout << "SHADOW STLB (" << N << "PTE) PREFILLED PTES HIT: " << sh.prefilled_ptes_hit << endl;
				cout << "SHADOW STLB (" << N << "PTE) PREFILLED PTES EVICTED UNUSED: " << sh.prefilled_ptes_evicted_unused << endl;
				double acc = (sh.prefilled_ptes_total == 0) ? 0.0 : (100.0 * sh.prefilled_ptes_hit / sh.prefilled_ptes_total);
				double waste = (sh.prefilled_ptes_total == 0) ? 0.0 : (100.0 * sh.prefilled_ptes_evicted_unused / sh.prefilled_ptes_total);
				cout << "SHADOW STLB (" << N << "PTE) PREFILLED HIT ACCURACY: " << acc << "%  WASTE: " << waste << "%" << endl;
			}
		}
		// Unified cross-design STLB pollution summary (printed for ALL STLB designs)
		{
			if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
				cache->stlb_pollution.sync_from_decoupled(cache->decoupled_stlb.stats());
			} else if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
				cache->stlb_pollution.sync_from_seznec(cache->seznec_stlb.stats());
			}
			const auto &pol = cache->stlb_pollution;
			const double induced_pct = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.induced_pollution_misses / pol.eval_misses);
			const double direct_pct  = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.direct_pollution_misses / pol.eval_misses);
			const double spec_acc    = (pol.spec_ptes_inserted == 0) ? 0.0 : (100.0 * pol.spec_ptes_hit / pol.spec_ptes_inserted);
			const double spec_waste  = (pol.spec_ptes_inserted == 0) ? 0.0 : (100.0 * pol.spec_ptes_evicted_unused / pol.spec_ptes_inserted);
			const double dead_pct    = (pol.demand_ptes_evicted == 0) ? 0.0 : (100.0 * pol.dead_demand_evictions / pol.demand_ptes_evicted);
			const double dead_mpct   = (pol.eval_misses == 0) ? 0.0 : (100.0 * pol.dead_entry_pollution_misses / pol.eval_misses);
			const int64_t net_saved  = static_cast<int64_t>(pol.saved_misses) - static_cast<int64_t>(pol.induced_pollution_misses);

			cout << "STLB POLLUTION (ref demand-only 1-PTE LRU: " << pol.ref_num_sets << " sets x " << pol.ref_num_ways << " ways):" << endl;
			cout << "  DEMAND ACCESSES: " << pol.demand_accesses
			     << "  EVAL MISSES: " << pol.eval_misses
			     << "  BASELINE MISSES: " << pol.baseline_misses << endl;
			cout << "  INDUCED POLLUTION MISSES: " << pol.induced_pollution_misses
			     << " (" << induced_pct << "% of eval misses)"
			     << "  SAVED MISSES: " << pol.saved_misses
			     << "  NET SAVED: " << net_saved << endl;
			cout << "  DIRECT SPEC DISPLACEMENTS: " << pol.direct_spec_displacements
			     << "  DIRECT POLLUTION MISSES: " << pol.direct_pollution_misses
			     << " (" << direct_pct << "% of eval misses)" << endl;
			cout << "  SPEC PTES INSERTED: " << pol.spec_ptes_inserted
			     << "  USEFUL HIT: " << pol.spec_ptes_hit << " (" << spec_acc << "%)"
			     << "  EVICTED UNUSED: " << pol.spec_ptes_evicted_unused << " (" << spec_waste << "%)" << endl;
			cout << "  NORMAL (DEAD-DEMAND) EVICTIONS: " << pol.dead_demand_evictions
			     << " / " << pol.demand_ptes_evicted << " (" << dead_pct << "% dead-on-arrival)" << endl;
			cout << "  DEAD-ENTRY DISPLACEMENTS: " << pol.dead_entry_displacements
			     << "  DEAD-ENTRY POLLUTION MISSES: " << pol.dead_entry_pollution_misses
			     << " (" << dead_mpct << "% of eval misses)" << endl;
		}
		cout << "STLB COMPULSORY MISSES: " << cache->stlb_compulsory_misses << " NON-COMPULSORY MISSES: " << cache->stlb_non_compulsory_misses << endl;
		cout << "STLB NON-COMPULSORY LEAF L2 HITS: " << cache->stlb_non_compulsory_leaf_l2_hits
		     << " LLC HITS (LLC BOUND): " << cache->stlb_non_compulsory_leaf_llc_hits
		     << " DRAM HITS (DRAM BOUND): " << cache->stlb_non_compulsory_leaf_dram_hits << endl;
		cout << "STLB NON-COMPULSORY TRACKED TOTAL: " << cache->stlb_non_compulsory_tracked
		     << " DRAM BOUND TRACKED: " << cache->stlb_non_compulsory_tracked_dram_bound
		     << " LLC BOUND TRACKED: " << cache->stlb_non_compulsory_tracked_llc_bound << endl;
		double avg_ptw_cycles = (cache->total_ptw_count == 0) ? 0.0 : ((double)cache->total_ptw_cycles / cache->total_ptw_count);
		cout << "STLB TOTAL PAGE WALK CYCLES: " << cache->total_ptw_cycles
		     << " PAGE WALKS: " << cache->total_ptw_count
		     << " AVG PAGE WALK CYCLES: " << avg_ptw_cycles << endl;
		const char* stlb_bound_names[3] = {"L2 BOUND", "LLC BOUND", "DRAM BOUND"};
		const char* stlb_rrc_labels[7] = {"0", "1", "2", "4", "8", "16", "32"};
		for (int b = 0; b < 3; ++b) {
			cout << "STLB NON-COMPULSORY RRC x FOOTPRINT (" << stlb_bound_names[b] << ", cols=footprint 1.." << STLB_PTES_PER_BLOCK << "):" << endl;
			for (int r = 0; r < 7; ++r) {
				cout << "  rrc" << stlb_rrc_labels[r] << ":";
				for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp)
					cout << ' ' << cache->stlb_non_compulsory_rrc_footprint[b][r][fp];
				cout << endl;
			}
		}
		cache->sector_tracker.print_stats(cout, cpu);
	}
	if (cache->cache_type == IS_L1D || cache->cache_type == IS_L2C || cache->cache_type == IS_LLC) {
		cout << cache->NAME << " PT PTE BLOCK EVICTIONS: " << cache->footprint_evictions[3] << endl;
		cout << cache->NAME << " PT PTE BLOCK FOOTPRINT (8-byte entries 1..8):";
		for (int footprint = 0; footprint < 8; ++footprint)
			cout << ' ' << cache->footprint[3][footprint];
		cout << endl;
		cout << cache->NAME << " PT PTE BLOCK VALID ENTRIES ON EVICTION (8-byte entries 0..8):";
		for (int valid = 0; valid <= 8; ++valid)
			cout << ' ' << cache->translation_valid_entries_on_eviction[valid];
		cout << endl;
		cout << cache->NAME << " PT PTE BLOCK VALID x FOOTPRINT MATRIX (rows=valid 0..8, cols=footprint 0..8):" << endl;
		for (int valid = 0; valid <= 8; ++valid) {
			cout << "  valid " << valid << ":";
			for (int fp = 0; fp <= 8; ++fp)
				cout << ' ' << cache->translation_valid_footprint_matrix[valid][fp];
			cout << endl;
		}
		cout << cache->NAME << " PT PTE BLOCK VALID COUNT 0 EVENTS: " << cache->valid_count_zero_events << endl;
	}
	//cout << " AVERAGE MISS LATENCY: " << (cache->total_miss_latency)/TOTAL_MISS << " cycles " << cache->total_miss_latency << "/" << TOTAL_MISS<< endl;
}

void print_sim_stats(uint32_t cpu, CACHE *cache)
{
	uint64_t TOTAL_ACCESS = 0, TOTAL_HIT = 0, TOTAL_MISS = 0;

	for (uint32_t i=0; i<NUM_TYPES; i++) {
		TOTAL_ACCESS += cache->sim_access[cpu][i];
		TOTAL_HIT += cache->sim_hit[cpu][i];
		TOTAL_MISS += cache->sim_miss[cpu][i];
	}

	cout << cache->NAME;
	cout << " TOTAL     ACCESS: " << setw(10) << TOTAL_ACCESS << "  HIT: " << setw(10) << TOTAL_HIT << "  MISS: " << setw(10) << TOTAL_MISS << endl;

	cout << cache->NAME;
	cout << " LOAD      ACCESS: " << setw(10) << cache->sim_access[cpu][0] << "  HIT: " << setw(10) << cache->sim_hit[cpu][0] << "  MISS: " << setw(10) << cache->sim_miss[cpu][0] << endl;

	cout << cache->NAME;
	cout << " RFO       ACCESS: " << setw(10) << cache->sim_access[cpu][1] << "  HIT: " << setw(10) << cache->sim_hit[cpu][1] << "  MISS: " << setw(10) << cache->sim_miss[cpu][1] << endl;

	cout << cache->NAME;
	cout << " PREFETCH  ACCESS: " << setw(10) << cache->sim_access[cpu][2] << "  HIT: " << setw(10) << cache->sim_hit[cpu][2] << "  MISS: " << setw(10) << cache->sim_miss[cpu][2] << endl;

	cout << cache->NAME;
	cout << " WRITEBACK ACCESS: " << setw(10) << cache->sim_access[cpu][3] << "  HIT: " << setw(10) << cache->sim_hit[cpu][3] << "  MISS: " << setw(10) << cache->sim_miss[cpu][3] << endl;

	cout << cache->NAME;
	cout << " TRANSLATION ACCESS: " << setw(8) << cache->sim_access[cpu][4] << "  HIT: " << setw(10) << cache->sim_hit[cpu][4] << "  MISS: " << setw(10) << cache->sim_miss[cpu][4] << endl;
	if (cache->sim_trans_access[cpu][TRANS_SUBTYPE_PTW] > 0 || cache->sim_trans_access[cpu][TRANS_SUBTYPE_LAMP] > 0) {
		cout << cache->NAME;
		cout << "   PTW       ACCESS: " << setw(8) << cache->sim_trans_access[cpu][TRANS_SUBTYPE_PTW] << "  HIT: " << setw(10) << cache->sim_trans_hit[cpu][TRANS_SUBTYPE_PTW] << "  MISS: " << setw(10) << cache->sim_trans_miss[cpu][TRANS_SUBTYPE_PTW] << endl;
		cout << cache->NAME;
		cout << "   LAMP      ACCESS: " << setw(8) << cache->sim_trans_access[cpu][TRANS_SUBTYPE_LAMP] << "  HIT: " << setw(10) << cache->sim_trans_hit[cpu][TRANS_SUBTYPE_LAMP] << "  MISS: " << setw(10) << cache->sim_trans_miss[cpu][TRANS_SUBTYPE_LAMP] << endl;
	}
}

void print_branch_stats()
{
	for (uint32_t i=0; i<NUM_CPUS; i++) {
		cout << endl << "CPU " << i << " Branch Prediction Accuracy: ";
		cout << (100.0*(ooo_cpu[i].num_branch - ooo_cpu[i].branch_mispredictions)) / ooo_cpu[i].num_branch;
		cout << "% MPKI: " << (1000.0*ooo_cpu[i].branch_mispredictions)/(ooo_cpu[i].num_retired - ooo_cpu[i].warmup_instructions);
		cout << " Average ROB Occupancy at Mispredict: " << (1.0*ooo_cpu[i].total_rob_occupancy_at_branch_mispredict)/ooo_cpu[i].branch_mispredictions << endl << endl;

		cout << "Branch types" << endl;
		cout << "NOT_BRANCH: " << ooo_cpu[i].total_branch_types[0] << " " << (100.0*ooo_cpu[i].total_branch_types[0])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_DIRECT_JUMP: " << ooo_cpu[i].total_branch_types[1] << " " << (100.0*ooo_cpu[i].total_branch_types[1])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_INDIRECT: " << ooo_cpu[i].total_branch_types[2] << " " << (100.0*ooo_cpu[i].total_branch_types[2])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_CONDITIONAL: " << ooo_cpu[i].total_branch_types[3] << " " << (100.0*ooo_cpu[i].total_branch_types[3])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_DIRECT_CALL: " << ooo_cpu[i].total_branch_types[4] << " " << (100.0*ooo_cpu[i].total_branch_types[4])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_INDIRECT_CALL: " << ooo_cpu[i].total_branch_types[5] << " " << (100.0*ooo_cpu[i].total_branch_types[5])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_RETURN: " << ooo_cpu[i].total_branch_types[6] << " " << (100.0*ooo_cpu[i].total_branch_types[6])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl;
		cout << "BRANCH_OTHER: " << ooo_cpu[i].total_branch_types[7] << " " << (100.0*ooo_cpu[i].total_branch_types[7])/(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) << "%" << endl << endl;
	}
}

void print_dram_stats()
{
	cout << endl;
	cout << "DRAM Statistics" << endl;
	for (uint32_t i=0; i<DRAM_CHANNELS; i++) {
		cout << " CHANNEL " << i << endl;
		cout << " RQ ROW_BUFFER_HIT: " << setw(10) << uncore.DRAM.RQ[i].ROW_BUFFER_HIT << "  ROW_BUFFER_MISS: " << setw(10) << uncore.DRAM.RQ[i].ROW_BUFFER_MISS << endl;
		cout << " DBUS_CONGESTED: " << setw(10) << uncore.DRAM.dbus_congested[NUM_TYPES][NUM_TYPES] << endl; 
		cout << " WQ ROW_BUFFER_HIT: " << setw(10) << uncore.DRAM.WQ[i].ROW_BUFFER_HIT << "  ROW_BUFFER_MISS: " << setw(10) << uncore.DRAM.WQ[i].ROW_BUFFER_MISS;
		cout << "  FULL: " << setw(10) << uncore.DRAM.WQ[i].FULL << endl; 
		cout << endl;
	}

	uint64_t total_congested_cycle = 0;
	for (uint32_t i=0; i<DRAM_CHANNELS; i++)
		total_congested_cycle += uncore.DRAM.dbus_cycle_congested[i];
	if (uncore.DRAM.dbus_congested[NUM_TYPES][NUM_TYPES])
		cout << " AVG_CONGESTED_CYCLE: " << (total_congested_cycle / uncore.DRAM.dbus_congested[NUM_TYPES][NUM_TYPES]) << endl;
	else
		cout << " AVG_CONGESTED_CYCLE: -" << endl;
}

void reset_collect_stats(CollectStats &collect_stats)
{
	collect_stats.current_access_number = 0;
	collect_stats.line_history.clear();
	for (int i=0; i<32; i++) {
		collect_stats.hist_reuse_distance[i] = 0;
	}
}

void reset_cache_stats(uint32_t cpu, CACHE *cache)
{
	reset_collect_stats(cache->collect_stats);
	for (uint32_t i=0; i<NUM_TYPES; i++) {
		cache->ACCESS[i] = 0;
		cache->HIT[i] = 0;
		cache->MISS[i] = 0;
		cache->MSHR_MERGED[i] = 0;
		cache->STALL[i] = 0;

		cache->sim_access[cpu][i] = 0;
		cache->sim_hit[cpu][i] = 0;
		cache->sim_miss[cpu][i] = 0;
	}
	for (uint32_t i=0; i<NUM_TRANS_SUBTYPES; i++) {
		cache->sim_trans_access[cpu][i] = 0;
		cache->sim_trans_hit[cpu][i] = 0;
		cache->sim_trans_miss[cpu][i] = 0;
		cache->roi_trans_access[cpu][i] = 0;
		cache->roi_trans_hit[cpu][i] = 0;
		cache->roi_trans_miss[cpu][i] = 0;
	}

	cache->total_miss_latency = 0;
	for (int type = 0; type < 4; ++type) {
		cache->footprint_evictions[type] = 0;
		for (int entry_count = 0; entry_count < 8; ++entry_count)
			cache->footprint[type][entry_count] = 0;
	}
	for (int i = 0; i < 9; ++i) {
		cache->translation_valid_entries_on_eviction[i] = 0;
		for (int j = 0; j < 9; ++j) cache->translation_valid_footprint_matrix[i][j] = 0;
	}
	cache->valid_count_zero_events = 0;
	for (int bucket = 0; bucket < 6; ++bucket) {
		cache->rrc[bucket] = 0;
		cache->shadow_stlb_rrc[bucket] = 0;
		for (int footprint = 0; footprint < 8; ++footprint)
			cache->translation_rrc_footprint[bucket][footprint] = 0;
	}
	for (uint32_t set = 0; set < cache->NUM_SET; ++set)
		for (uint32_t way = 0; way < cache->NUM_WAY; ++way)
		{
			cache->block[set][way].rereference_count = 0;
			cache->block[set][way].ptw_level = UINT8_MAX;
			cache->block[set][way].translation_footprint = 0;
			cache->block[set][way].translation_rereference_count = 0;
			for (int type = 0; type < 3; ++type)
				cache->block[set][way].access_footprint[type] = 0;
		}

	cache->RQ.ACCESS = 0;
	cache->RQ.MERGED = 0;
	cache->RQ.TO_CACHE = 0;

	cache->WQ.ACCESS = 0;
	cache->WQ.MERGED = 0;
	cache->WQ.TO_CACHE = 0;
	cache->WQ.FORWARD = 0;
	cache->WQ.FULL = 0;


	if(cache->NAME == "STLB"){
		cache->pf_total_pq = 0;
		cache->pf_hits_pq  = 0;
		cache->pf_misses_pq = 0;
		cache->pf_swap = 0;
		cache->pf_dupli = 0;
		cache->pf_free = 0;
		cache->pf_real = 0;
		cache->fctb_hits = 0;
		cache->fctb_misses = 0;
		cache->issued_prefetches_lad = 0;
		cache->hit_prefetches_lad = 0;
		for(int mmu=0; mmu<4; mmu++){
			cache->mmu_cache_demand_hits[mmu] = 0;
			cache->mmu_cache_prefetch_hits[mmu] = 0;
		}
		for(int mmu=0; mmu<14; mmu++){
			cache->free_hits[mmu] = 0;
		}
		cache->rfhits[0] = 0;
		cache->rfhits[1] = 0;

		for(int ii=0; ii<4; ii++){
			cache->pagetable_pwc_hits[ii] = 0;
			for(int jj=0; jj<4; jj++){
				cache->pagetable_mr_hit_ratio[ii][jj] = 0;
			}
		}

		cache->stlb_misses[0] = 0;
		cache->stlb_misses[1] = 0;
		cache->stlb_block_hits = 0;
		cache->stlb_block_misses = 0;
		cache->stlb_block_evictions = 0;
		cache->stlb_sparsity_cross_subblock_count = 0;
		for (int i = 0; i < 5; ++i) cache->stlb_sparsity_hit_where[i] = 0;
		cache->stlb_sparsity_existing_way_count = 0;
		cache->stlb_sparsity_invalid_way_count = 0;
		cache->stlb_sparsity_lru_way_count = 0;
		cache->stlb_sparsity_random_pte_evictions = 0;
		cache->stlb_sparsity_prefilled_ptes_total = 0;
		cache->stlb_sparsity_prefilled_ptes_hit = 0;
		cache->stlb_prefilled_ptes_total = 0;
		cache->stlb_prefilled_ptes_hit = 0;
		cache->shadow_stlb_prefilled_ptes_total = 0;
		cache->shadow_stlb_prefilled_ptes_hit = 0;
		cache->stlb_compulsory_misses = 0;
		cache->stlb_non_compulsory_misses = 0;
		cache->stlb_non_compulsory_leaf_l2_hits = 0;
		cache->stlb_non_compulsory_leaf_llc_hits = 0;
		cache->stlb_non_compulsory_leaf_dram_hits = 0;
		cache->stlb_non_compulsory_tracked = 0;
		cache->stlb_non_compulsory_tracked_dram_bound = 0;
		cache->stlb_non_compulsory_tracked_llc_bound = 0;
		cache->total_ptw_cycles = 0;
		cache->total_ptw_count = 0;
		cache->sector_tracker.reset();
		for (int b = 0; b < 3; ++b)
			for (int r = 0; r < 7; ++r)
				for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp)
					cache->stlb_non_compulsory_rrc_footprint[b][r][fp] = 0;
		for (int footprint = 0; footprint < STLB_PTES_PER_BLOCK; ++footprint)
			cache->stlb_block_footprint[footprint] = 0;
		for (int i = 0; i <= STLB_PTES_PER_BLOCK; ++i) {
			cache->stlb_valid_entries_on_eviction[i] = 0;
			for (int j = 0; j <= STLB_PTES_PER_BLOCK; ++j) cache->stlb_valid_footprint_matrix[i][j] = 0;
		}
		for (uint32_t set = 0; set < cache->NUM_SET; ++set)
			for (uint32_t way = 0; way < cache->NUM_WAY; ++way) {
				cache->block[set][way].stlb_poll_spec = 0;
				cache->block[set][way].stlb_poll_demand_id = 0;
				cache->block[set][way].stlb_poll_demand_reused = 0;
				cache->stlb_block[set][way].accessed_mask = 0;
				cache->stlb_block[set][way].pollution_spec_mask = 0;
				cache->stlb_block[set][way].demand_reused_mask = 0;
				for (int s = 0; s < STLB_PTES_PER_BLOCK; ++s) cache->stlb_block[set][way].demand_id[s] = 0;
				cache->stlb_block[set][way].rereference_count = 0;
				cache->stlb_block[set][way].non_compulsory_hit_where = 0;
			}
		cache->stlb_pollution.reset_stats();
		for (uint32_t k = 0; k < CACHE::NUM_SHADOW_STLB_CONFIGS; ++k) {
			cache->shadow_stlb_multi[k].reset_stats();
		}
		if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			cache->decoupled_stlb.reset_stats(current_core_cycle[cpu]);
		}
		if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
			cache->seznec_stlb.reset_stats(current_core_cycle[cpu]);
		}

		cache->bpbp[0] = 0;
		cache->bpbp[1] = 0;
		cache->bpbp[2] = 0;
		cache->bpbp[3] = 0;
		cache->bpbp[4] = 0;

		cache->morrigan_filter_hits = 0;
		//cache->vtb_hits = 0;
		//cache->vtb_misses = 0;
	}

}

void finish_warmup()
{
	uint64_t elapsed_second = (uint64_t)(time(NULL) - start_time),
		 elapsed_minute = elapsed_second / 60,
		 elapsed_hour = elapsed_minute / 60;
	elapsed_minute -= elapsed_hour*60;
	elapsed_second -= (elapsed_hour*3600 + elapsed_minute*60);

	// reset core latency
	// note: since re-ordering he function calls in the main simulation loop, it's no longer necessary to add
	//       extra latency for scheduling and execution, unless you want these steps to take longer than 1 cycle.
	SCHEDULING_LATENCY = 0;
	EXEC_LATENCY = 0;
	DECODE_LATENCY = 2;
	PAGE_TABLE_LATENCY = 100;
	SWAP_LATENCY = 100000;

	cout << endl;
	for (uint32_t i=0; i<NUM_CPUS; i++) {
		cout << "Warmup complete CPU " << i << " instructions: " << ooo_cpu[i].num_retired << " cycles: " << current_core_cycle[i];
		cout << " (Simulation time: " << elapsed_hour << " hr " << elapsed_minute << " min " << elapsed_second << " sec) " << endl;

		ooo_cpu[i].begin_sim_cycle = current_core_cycle[i]; 
		ooo_cpu[i].begin_sim_instr = ooo_cpu[i].num_retired;

		// reset branch stats
		ooo_cpu[i].num_branch = 0;
		ooo_cpu[i].branch_mispredictions = 0;
		ooo_cpu[i].total_rob_occupancy_at_branch_mispredict = 0;

		for(uint32_t j=0; j<8; j++)
		{
			ooo_cpu[i].total_branch_types[j] = 0;
		}

		reset_cache_stats(i, &ooo_cpu[i].L1I);
		reset_cache_stats(i, &ooo_cpu[i].L1D);
		reset_cache_stats(i, &ooo_cpu[i].L2C);
		reset_cache_stats(i, &ooo_cpu[i].STLB);
		reset_cache_stats(i, &ooo_cpu[i].DTLB);
		reset_cache_stats(i, &ooo_cpu[i].ITLB);
		reset_cache_stats(i, &uncore.LLC);
	}
	// LAMP: Reset all LAMP and baseline core translation statistics at the end of warmup
	lamp_system.reset_stats();
	stlb_miss_analyzer.reset_stats();
	cout << endl;

	// reset DRAM stats
	for (uint32_t i=0; i<DRAM_CHANNELS; i++) {
		uncore.DRAM.RQ[i].ROW_BUFFER_HIT = 0;
		uncore.DRAM.RQ[i].ROW_BUFFER_MISS = 0;
		uncore.DRAM.WQ[i].ROW_BUFFER_HIT = 0;
		uncore.DRAM.WQ[i].ROW_BUFFER_MISS = 0;
	}

	reset_collect_stats(uncore.DRAM.collect_stats);
	
	// set actual cache latency
	for (uint32_t i=0; i<NUM_CPUS; i++) {
		ooo_cpu[i].ITLB.LATENCY = ITLB_LATENCY;
		ooo_cpu[i].DTLB.LATENCY = DTLB_LATENCY;
		ooo_cpu[i].STLB.LATENCY = STLB_LATENCY;
		ooo_cpu[i].L1I.LATENCY  = L1I_LATENCY;
		ooo_cpu[i].L1D.LATENCY  = L1D_LATENCY;
		ooo_cpu[i].L2C.LATENCY  = L2C_LATENCY;
	}
	uncore.LLC.LATENCY = LLC_LATENCY;
}

void print_deadlock(uint32_t i)
{
	cout << "DEADLOCK! CPU " << i << " instr_id: " << ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].instr_id;
	cout << " translated: " << +ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].translated;
	cout << " fetched: " << +ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].fetched;
	cout << " scheduled: " << +ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].scheduled;
	cout << " executed: " << +ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].executed;
	cout << " is_memory: " << +ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].is_memory;
	cout << " event: " << ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].event_cycle;
	cout << " current: " << current_core_cycle[i] << endl;

	// print LQ entry
	cout << endl << "Load Queue Entry" << endl;
	for (uint32_t j=0; j<LQ_SIZE; j++) {
		cout << "[LQ] entry: " << j << " instr_id: " << ooo_cpu[i].LQ.entry[j].instr_id << " address: " << hex << ooo_cpu[i].LQ.entry[j].physical_address << dec << " translated: " << +ooo_cpu[i].LQ.entry[j].translated << " fetched: " << +ooo_cpu[i].LQ.entry[i].fetched << endl;
	}

	// print SQ entry
	cout << endl << "Store Queue Entry" << endl;
	for (uint32_t j=0; j<SQ_SIZE; j++) {
		cout << "[SQ] entry: " << j << " instr_id: " << ooo_cpu[i].SQ.entry[j].instr_id << " address: " << hex << ooo_cpu[i].SQ.entry[j].physical_address << dec << " translated: " << +ooo_cpu[i].SQ.entry[j].translated << " fetched: " << +ooo_cpu[i].SQ.entry[i].fetched << endl;
	}

	// print L1D MSHR entry
	PACKET_QUEUE *queue;
	queue = &ooo_cpu[i].L1D.MSHR;
	cout << endl << queue->NAME << " Entry" << endl;
	for (uint32_t j=0; j<queue->SIZE; j++) {
		cout << "[" << queue->NAME << "] entry: " << j << " instr_id: " << queue->entry[j].instr_id << " rob_index: " << queue->entry[j].rob_index;
		cout << " address: " << hex << queue->entry[j].address << " full_addr: " << queue->entry[j].full_addr << dec << " type: " << +queue->entry[j].type;
		cout << " fill_level: " << queue->entry[j].fill_level << " lq_index: " << queue->entry[j].lq_index << " sq_index: " << queue->entry[j].sq_index << endl; 
	}

	PACKET_QUEUE *dtlb_queues[] = {&ooo_cpu[i].DTLB.RQ, &ooo_cpu[i].DTLB.MSHR, &ooo_cpu[i].DTLB.PROCESSED,
	                               &ooo_cpu[i].STLB.RQ, &ooo_cpu[i].STLB.MSHR, &ooo_cpu[i].STLB.PROCESSED};
	for (auto q : dtlb_queues) {
		cout << endl << q->NAME << " Entry (occupancy: " << q->occupancy << ")" << endl;
		for (uint32_t j=0; j<q->SIZE; j++) {
			if (q->entry[j].instr_id != 0 || q->entry[j].address != 0) {
				cout << "[" << q->NAME << "] entry: " << j << " instr_id: " << q->entry[j].instr_id << " rob_index: " << q->entry[j].rob_index
				     << " address: " << hex << q->entry[j].address << " full_addr: " << q->entry[j].full_addr << dec << " type: " << +q->entry[j].type
				     << " event_cycle: " << q->entry[j].event_cycle << " returned: " << +q->entry[j].returned
				     << " fill_level: " << q->entry[j].fill_level << " lq_index: " << q->entry[j].lq_index << " sq_index: " << q->entry[j].sq_index << endl;
			}
		}
	}

	assert(0);
}

void dump_packet(const string &q_name, uint32_t slot, const PACKET &pkt, uint64_t current_cycle)
{
	cout << "  [" << q_name << " slot " << slot << "]"
	     << " instr_id: " << pkt.instr_id
	     << " | type: " << get_packet_type_name(pkt)
	     << " (" << (int)pkt.type << ")"
	     << " | addr: 0x" << hex << (pkt.address << LOG2_BLOCK_SIZE)
	     << " | full_addr: 0x" << (pkt.full_addr ? pkt.full_addr : (pkt.address << LOG2_BLOCK_SIZE))
	     << " | ip: 0x" << pkt.ip << dec
	     << " | cpu: " << pkt.cpu
	     << " | enq: " << pkt.cycle_enqueued
	     << " | event: " << pkt.event_cycle;
	if (pkt.event_cycle != 0) {
		int64_t delta = (int64_t)current_cycle - (int64_t)pkt.event_cycle;
		cout << " (age: " << delta << " cyc)";
	}
	cout << " | fill_lvl: " << pkt.fill_level
	     << " | ret: " << (pkt.returned == 1 ? "INFLIGHT" : (pkt.returned == 2 ? "COMPLETED" : to_string((int)pkt.returned)));

	if (pkt.rob_index != -1 || pkt.lq_index != UINT32_MAX || pkt.sq_index != UINT32_MAX) {
		cout << " | rob: " << pkt.rob_index
		     << " | lq: " << (int)pkt.lq_index
		     << " | sq: " << (int)pkt.sq_index;
	}

	if (pkt.trans_id != 0 || pkt.trans_sub_type != 0 || pkt.is_ptw || pkt.is_lamp) {
		cout << " | trans_id: " << pkt.trans_id
		     << " | sub_type: " << (pkt.trans_sub_type == TRANS_SUBTYPE_PTW ? "PTW" : (pkt.trans_sub_type == TRANS_SUBTYPE_LAMP ? "LAMP" : to_string((int)pkt.trans_sub_type)))
		     << " | flags:[is_ptw=" << (int)pkt.is_ptw
		     << ", is_lamp=" << (int)pkt.is_lamp
		     << ", cnl=" << (int)pkt.canceled
		     << ", lose=" << (int)pkt.is_losing_path
		     << ", nodram=" << (int)pkt.lamp_no_dram << "]";
	} else {
		cout << " | flags:[is_ptw=" << (int)pkt.is_ptw
		     << ", is_data=" << (int)pkt.is_data
		     << ", instr=" << (int)pkt.instruction
		     << ", fill_l1i=" << (int)pkt.fill_l1i
		     << ", fill_l1d=" << (int)pkt.fill_l1d << "]";
	}
	cout << "\n";
}

void dump_packet_queue(const string &q_name, PACKET_QUEUE &q, uint64_t current_cycle)
{
	uint32_t active_count = 0;
	for (uint32_t i = 0; i < q.SIZE; i++) {
		if (q.entry[i].address != 0 || q.entry[i].full_addr != 0) {
			active_count++;
		}
	}

	cout << "--- " << q_name << " (occupancy: " << q.occupancy
	     << ", valid_entries: " << active_count
	     << ", SIZE: " << q.SIZE
	     << ", head: " << q.head
	     << ", tail: " << q.tail << ") ---\n";

	if (active_count == 0 && q.occupancy == 0) {
		cout << "  <empty>\n";
		return;
	}

	for (uint32_t i = 0; i < q.SIZE; i++) {
		if (q.entry[i].address != 0 || q.entry[i].full_addr != 0) {
			dump_packet(q_name, i, q.entry[i], current_cycle);
		}
	}
}

void dump_all_packet_queues(int signal)
{
	uint64_t curr = current_core_cycle[0];
	cout << "\n================================================================================\n";
	cout << "ALL PACKETS DUMP ON SIGNAL " << signal;
	if (signal == SIGABRT) cout << " (SIGABRT / abort / assertion failure)";
	else if (signal == SIGSEGV) cout << " (SIGSEGV / segmentation fault)";
	else if (signal == SIGINT) cout << " (SIGINT / interrupt)";
	else if (signal == SIGTERM) cout << " (SIGTERM / terminate)";
	cout << " AT CYCLE " << curr << "\n";
	cout << "================================================================================\n";

	for (uint32_t cpu = 0; cpu < NUM_CPUS; cpu++) {
		uint64_t c_curr = current_core_cycle[cpu];
		cout << "\n>>> CORE " << cpu << " (current_cycle: " << c_curr << ") <<<\n";

		// ITLB
		dump_packet_queue("cpu" + to_string(cpu) + "_ITLB_MSHR", ooo_cpu[cpu].ITLB.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_ITLB_RQ", ooo_cpu[cpu].ITLB.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_ITLB_WQ", ooo_cpu[cpu].ITLB.WQ, c_curr);

		// DTLB
		dump_packet_queue("cpu" + to_string(cpu) + "_DTLB_MSHR", ooo_cpu[cpu].DTLB.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_DTLB_RQ", ooo_cpu[cpu].DTLB.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_DTLB_WQ", ooo_cpu[cpu].DTLB.WQ, c_curr);

		// STLB
		dump_packet_queue("cpu" + to_string(cpu) + "_STLB_MSHR", ooo_cpu[cpu].STLB.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_STLB_RQ", ooo_cpu[cpu].STLB.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_STLB_WQ", ooo_cpu[cpu].STLB.WQ, c_curr);

		// L1I
		dump_packet_queue("cpu" + to_string(cpu) + "_L1I_MSHR", ooo_cpu[cpu].L1I.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L1I_RQ", ooo_cpu[cpu].L1I.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L1I_WQ", ooo_cpu[cpu].L1I.WQ, c_curr);

		// L1D
		dump_packet_queue("cpu" + to_string(cpu) + "_L1D_MSHR", ooo_cpu[cpu].L1D.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L1D_RQ", ooo_cpu[cpu].L1D.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L1D_WQ", ooo_cpu[cpu].L1D.WQ, c_curr);

		// L2C
		dump_packet_queue("cpu" + to_string(cpu) + "_L2C_MSHR", ooo_cpu[cpu].L2C.MSHR, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L2C_RQ", ooo_cpu[cpu].L2C.RQ, c_curr);
		dump_packet_queue("cpu" + to_string(cpu) + "_L2C_WQ", ooo_cpu[cpu].L2C.WQ, c_curr);
	}

	// Uncore LLC
	cout << "\n>>> UNCORE LLC <<<\n";
	dump_packet_queue("LLC_MSHR", uncore.LLC.MSHR, curr);
	dump_packet_queue("LLC_RQ", uncore.LLC.RQ, curr);
	dump_packet_queue("LLC_WQ", uncore.LLC.WQ, curr);

	// Uncore DRAM
	cout << "\n>>> UNCORE DRAM <<<\n";
	for (uint32_t ch = 0; ch < DRAM_CHANNELS; ch++) {
		dump_packet_queue("DRAM_RQ_ch" + to_string(ch), uncore.DRAM.RQ[ch], curr);
		dump_packet_queue("DRAM_WQ_ch" + to_string(ch), uncore.DRAM.WQ[ch], curr);
	}

	// PTW / LAMP Active Transactions
	cout << "\n>>> PTW / LAMP ACTIVE TRANSACTIONS (count: " << lamp_system.active_transactions.size() << ") <<<\n";
	if (lamp_system.active_transactions.empty()) {
		cout << "  <none>\n";
	} else {
		for (auto &pair : lamp_system.active_transactions) {
			auto &tx = pair.second;
			cout << "  [trans_id " << tx.trans_id << "]"
			     << " cpu=" << tx.cpu
			     << " instr_id=" << tx.instr_id
			     << " state=" << (tx.state == STATE_PENDING ? "PENDING" : (tx.state == STATE_COMPLETED_BY_LAMP ? "COMPLETED_LAMP" : "COMPLETED_PTW"))
			     << " is_itlb=" << tx.is_instruction
			     << " vpn=0x" << hex << tx.vpn
			     << " va=0x" << tx.va << dec
			     << " current_ptw_lvl=" << tx.current_ptw_lvl
			     << " ptw_inflight=" << tx.ptw_pkt_inflight
			     << " lamp_inflight=" << tx.lamp_pkt_inflight
			     << " ptw_needs_issue=" << tx.ptw_needs_issue
			     << " lamp_needs_issue=" << tx.lamp_needs_issue
			     << " trigger_cycle=" << tx.trigger_cycle
			     << " (age: " << (curr >= tx.trigger_cycle ? (curr - tx.trigger_cycle) : 0) << " cyc)\n";
		}
	}

	cout << "================================================================================\n" << endl;
	cout.flush();
}

void signal_handler(int signal) 
{
	static volatile sig_atomic_t already_handling = 0;
	if (already_handling) {
		_exit(128 + signal);
	}
	already_handling = 1;

	dump_all_packet_queues(signal);
	exit(1);
}

// log base 2 function from efectiu
int lg2(int n)
{
	int i, m = n, c = -1;
	for (i=0; m; i++) {
		m /= 2;
		c++;
	}
	return c;
}

uint64_t rotl64 (uint64_t n, unsigned int c)
{
	const unsigned int mask = (CHAR_BIT*sizeof(n)-1);

	assert ( (c<=mask) &&"rotate by type width or more");
	c &= mask;  // avoid undef behaviour with NDEBUG.  0 overhead for most types / compilers
	return (n<<c) | (n>>( (-c)&mask ));
}

uint64_t rotr64 (uint64_t n, unsigned int c)
{
	const unsigned int mask = (CHAR_BIT*sizeof(n)-1);

	assert ( (c<=mask) &&"rotate by type width or more");
	c &= mask;  // avoid undef behaviour with NDEBUG.  0 overhead for most types / compilers
	return (n>>c) | (n<<( (-c)&mask ));
}

RANDOM champsim_rand(champsim_seed);

uint64_t allocate_or_lookup_pte_oracle(uint32_t cpu, uint64_t va, uint64_t unique_vpage)
{
	uint64_t high_bit_mask = rotr64(cpu, lg2(NUM_CPUS));
	uint64_t unique_va = va | high_bit_mask;
	uint64_t vpage = unique_vpage | high_bit_mask;

	auto cl_check = unique_cl[cpu].find(unique_va >> LOG2_BLOCK_SIZE);
	if (cl_check == unique_cl[cpu].end()) {
		unique_cl[cpu].insert(make_pair(unique_va >> LOG2_BLOCK_SIZE, 0));
		num_cl[cpu]++;
	} else {
		cl_check->second++;
	}

	auto pr = page_table.find(vpage);
	if (pr != page_table.end())
		return pr->second;

	uint8_t swap = 0;
	if (allocated_pages >= DRAM_PAGES) {
		uint64_t NRU_vpage = 0;
		for (pr = page_table.begin(); pr != page_table.end(); pr++) {
			NRU_vpage = pr->first;
			if (recent_page.find(NRU_vpage) == recent_page.end())
				break;
		}
		uint64_t mapped_ppage = pr->second;
		page_table.erase(pr);
		page_table.insert(make_pair(vpage, mapped_ppage));
		auto ppage_check = inverse_table.find(mapped_ppage);
		if (ppage_check != inverse_table.end())
			ppage_check->second = vpage;
		page_queue.pop();
		page_queue.push(vpage);
		swap = 1;
	} else {
		uint8_t fragmented = 0;
		uint64_t random_ppage;
		if (num_adjacent_page > 0)
			random_ppage = ++previous_ppage;
		else {
			random_ppage = champsim_rand.draw_rand();
			fragmented = 1;
		}
		while (inverse_table.find(random_ppage) != inverse_table.end()) {
			if (num_adjacent_page > 0)
				fragmented = 1;
			random_ppage = champsim_rand.draw_rand();
		}
		page_table.insert(make_pair(vpage, random_ppage));
		inverse_table.insert(make_pair(random_ppage, vpage));
		page_queue.push(vpage);
		previous_ppage = random_ppage;
		num_adjacent_page--;
		num_page[cpu]++;
		allocated_pages++;
		if (fragmented)
			num_adjacent_page = 1 << (rand() % 10);
	}

	if (swap)
		major_fault[cpu]++;
	else
		minor_fault[cpu]++;

	return page_table.find(vpage)->second;
}

void issue_ptw_dram_read(uint32_t cpu, uint64_t address, uint64_t instr_id, uint64_t ip,
	uint8_t type, uint8_t ptw_level)
{
	PACKET packet;
	packet.address = address >> LOG2_BLOCK_SIZE;
	packet.full_addr = address;
	packet.cpu = cpu;
	packet.instr_id = instr_id;
	packet.ip = ip;
	packet.type = type;
	packet.is_data = 0;
	packet.is_ptw = 1;
	packet.ptw_level = ptw_level;
	packet.fill_level = FILL_DRAM;
	packet.event_cycle = current_core_cycle[cpu];

	if (uncore.DRAM.get_occupancy(1, packet.address) < uncore.DRAM.get_size(1, packet.address))
		uncore.DRAM.add_rq(&packet);
	else
		uncore.DRAM.RQ[uncore.DRAM.dram_get_channel(packet.address)].FULL++;
}

void issue_ptw_traffic_packet(uint32_t cpu, uint64_t address, uint64_t instr_id, uint64_t ip,
	uint8_t type, uint8_t ptw_level, int target_fill_level)
{
	if (target_fill_level <= 0)
		return;

	PACKET packet;
	packet.address = address >> LOG2_BLOCK_SIZE;
	packet.full_addr = address;
	packet.cpu = cpu;
	packet.instr_id = instr_id;
	packet.ip = ip;
	packet.type = type;
	packet.is_data = 0;
	packet.instruction = 0;
	packet.is_ptw = 1;
	packet.traffic_only = 1;
	packet.traffic_target_fill_level = target_fill_level;
	packet.ptw_level = ptw_level;
	packet.fill_level = (knob_ptw_start_level == 1) ? FILL_L1 : FILL_L2;
	packet.fill_l1d = (knob_ptw_start_level == 1) ? 1 : 0;
	packet.event_cycle = current_core_cycle[cpu];

	CACHE &start_cache = (knob_ptw_start_level == 1) ? ooo_cpu[cpu].L1D : ooo_cpu[cpu].L2C;
	start_cache.add_rq(&packet);
}

uint64_t resolve_page_table_mapping(uint32_t cpu, uint64_t unique_va, uint64_t vpage, uint64_t voffset, uint8_t &swap)
{
	swap = 0;
	// check unique cache line footprint
	map <uint64_t, uint64_t>::iterator cl_check = unique_cl[cpu].find(unique_va >> LOG2_BLOCK_SIZE);
	if (cl_check == unique_cl[cpu].end()) { // we've never seen this cache line before
		unique_cl[cpu].insert(make_pair(unique_va >> LOG2_BLOCK_SIZE, 0));
		num_cl[cpu]++;
	} else {
		cl_check->second++;
	}

	map <uint64_t, uint64_t>::iterator pr = page_table.find(vpage);
	if (pr == page_table.end()) { // no VA => PA translation found 
		uint64_t high_bit_mask = rotr64(cpu, lg2(NUM_CPUS));
		if (allocated_pages >= DRAM_PAGES) { // not enough memory
			uint8_t  found_NRU = 0;
			uint64_t NRU_vpage = 0;
			for (pr = page_table.begin(); pr != page_table.end(); pr++) {
				NRU_vpage = pr->first;
				if (recent_page.find(NRU_vpage) == recent_page.end()) {
					found_NRU = 1;
					break;
				}
			}
#ifdef SANITY_CHECK
			if (found_NRU == 0 || pr == page_table.end())
				assert(0);
#endif
			DP ( if (warmup_complete[cpu]) {
					cout << "[SWAP] update page table NRU_vpage: " << hex << pr->first << " new_vpage: " << vpage << " ppage: " << pr->second << dec << endl; });

			uint64_t mapped_ppage = pr->second;
			page_table.erase(pr);
			page_table.insert(make_pair(vpage, mapped_ppage));

			map <uint64_t, uint64_t>::iterator ppage_check = inverse_table.find(mapped_ppage);
#ifdef SANITY_CHECK
			if (ppage_check == inverse_table.end())
				assert(0);
#endif
			ppage_check->second = vpage;

			DP ( if (warmup_complete[cpu]) {
					cout << "[SWAP] update inverse table NRU_vpage: " << hex << NRU_vpage << " new_vpage: ";
					cout << ppage_check->second << " ppage: " << ppage_check->first << dec << endl; });

			page_queue.pop();
			page_queue.push(vpage);

			for (uint32_t i=0; i<BLOCK_SIZE; i++) {
				uint64_t cl_addr = (mapped_ppage << LOG2_BLOCK_SIZE) | i;
				uint64_t tlb_claddr = (NRU_vpage << LOG2_BLOCK_SIZE) | i;
				ooo_cpu[cpu].ITLB.invalidate_entry(NRU_vpage, tlb_claddr);
				ooo_cpu[cpu].DTLB.invalidate_entry(NRU_vpage, tlb_claddr);
				ooo_cpu[cpu].STLB.invalidate_entry(NRU_vpage, tlb_claddr);

				ooo_cpu[cpu].L1I.invalidate_entry(cl_addr, cl_addr);
				ooo_cpu[cpu].L1D.invalidate_entry(cl_addr, cl_addr);
				ooo_cpu[cpu].L2C.invalidate_entry(cl_addr, cl_addr);
				uncore.LLC.invalidate_entry(cl_addr, cl_addr);
			}

			// LAMP: Invalidate the swapped-out virtual page's leaf-PTE slot in L2C and LLC
			lamp_system.invalidate_leaf_cache(cpu, NRU_vpage & ~high_bit_mask);
			swap = 1;
		} else {
			uint64_t random_ppage;
			uint8_t fragmented = 0;
			if (num_adjacent_page > 0)
				random_ppage = ++previous_ppage;
			else {
				random_ppage = champsim_rand.draw_rand();
				fragmented = 1;
			}

			while (1) { 
				map <uint64_t, uint64_t>::iterator ppage_check = inverse_table.find(random_ppage); 
				if (ppage_check != inverse_table.end()) { 
					DP ( if (warmup_complete[cpu]) {
							cout << "vpage: " << hex << ppage_check->first << " is already mapped to ppage: " << random_ppage << dec << endl; }); 
					if (num_adjacent_page > 0)
						fragmented = 1;
					random_ppage = champsim_rand.draw_rand();
				} else {
					break;
				}
			}

			page_table.insert(make_pair(vpage, random_ppage));
			inverse_table.insert(make_pair(random_ppage, vpage));
			page_queue.push(vpage);
			previous_ppage = random_ppage;
			num_adjacent_page--;
			num_page[cpu]++;
			allocated_pages++;

			if (fragmented) {
				num_adjacent_page = 1 << (rand() % 10);
				DP ( if (warmup_complete[cpu]) {
						cout << "Recalculate num_adjacent_page: " << num_adjacent_page << endl; });
			}
		}

		if (swap)
			major_fault[cpu]++;
		else
			minor_fault[cpu]++;
	}

	pr = page_table.find(vpage);
#ifdef SANITY_CHECK
	if (pr == page_table.end())
		assert(0);
#endif
	uint64_t ppage = pr->second;
	uint64_t pa = (ppage << LOG2_PAGE_SIZE) | voffset;
	return pa;
}


VA_TO_PA_RESULT va_to_pa(uint32_t cpu, uint64_t instr_id, uint64_t va, uint64_t unique_vpage, uint64_t ip, int type, int iflag, bool magic)
{
#ifdef SANITY_CHECK
	if (va == 0) 
		assert(0);
#endif
	uint64_t cstall = 2;
	uint8_t  swap = 0;
	PACKET search_packet;
	search_packet.hit_where = 0;
	uint64_t high_bit_mask = rotr64(cpu, lg2(NUM_CPUS)),
		 unique_va = va | high_bit_mask;
	//uint64_t vpage = unique_va >> LOG2_PAGE_SIZE,
	uint64_t vpage = unique_vpage | high_bit_mask,
		 voffset = unique_va & ((1<<LOG2_PAGE_SIZE) - 1);

	bool is_non_compulsory = false;
	if (!magic) {
		if (ooo_cpu[cpu].STLB.vpn_history.find(unique_vpage) != ooo_cpu[cpu].STLB.vpn_history.end()) {
			is_non_compulsory = true;
			ooo_cpu[cpu].STLB.stlb_non_compulsory_misses++;
		} else {
			ooo_cpu[cpu].STLB.vpn_history.insert(unique_vpage);
			ooo_cpu[cpu].STLB.stlb_compulsory_misses++;
		}
		ooo_cpu[cpu].STLB.sector_tracker.record_miss(unique_vpage, is_non_compulsory, ip);
	}

	uint64_t pa = resolve_page_table_mapping(cpu, unique_va, vpage, voffset, swap);

	DP ( if (warmup_complete[cpu]) {
			cout << "[PAGE_TABLE] instr_id: " << instr_id << " vpage: " << hex << vpage;
			cout << " => ppage: " << (pa >> LOG2_PAGE_SIZE) << " vadress: " << unique_va << " paddress: " << pa << dec << endl; });

	int mmu_hit[3] = {0,0,0};
	uint64_t compare_pml4 = 0, compare_pdp = 0, compare_pd = 0;

	uint64_t ptes_per_page = PAGE_SIZE / 8;
	uint64_t log2_ptes = lg2(ptes_per_page);
	int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;
	if (walk_depth >= 2)
		compare_pml4 = vpage >> ((walk_depth - 1) * log2_ptes);
	if (walk_depth >= 3)
		compare_pdp  = vpage >> ((walk_depth - 2) * log2_ptes);
	if (walk_depth >= 4)
		compare_pd   = vpage >> ((walk_depth - 3) * log2_ptes);

	ooo_cpu[cpu].STLB.mmu_timer++;

	if (walk_depth >= 2)
		mmu_hit[0] = ooo_cpu[cpu].STLB.search_pml4(compare_pml4);
	if (walk_depth >= 3)
		mmu_hit[1] = ooo_cpu[cpu].STLB.search_pdp(compare_pdp);
	if (walk_depth >= 4)
		mmu_hit[2] = ooo_cpu[cpu].STLB.search_pd(compare_pd);

	if (mmu_hit[2] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_demand_hits[2]++;
	else if (mmu_hit[1] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_demand_hits[1]++;
	else if (mmu_hit[0] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_demand_hits[0]++;
	else if (iflag)
		ooo_cpu[cpu].STLB.mmu_cache_demand_hits[3]++;
	else 
		int hw = 0;

	if (walk_depth >= 2)
		ooo_cpu[cpu].STLB.lru_pml4(ooo_cpu[cpu].STLB.mmu_timer, compare_pml4);

	if (walk_depth >= 3)
		ooo_cpu[cpu].STLB.lru_pdp(ooo_cpu[cpu].STLB.mmu_timer, compare_pdp);

	if (walk_depth >= 4)
		ooo_cpu[cpu].STLB.lru_pd(ooo_cpu[cpu].STLB.mmu_timer, compare_pd);

	bool is_itlb = (iflag != 0);
	LampSideStats &stats_side = is_itlb ? lamp_system.stats[cpu].itlb : lamp_system.stats[cpu].dtlb;
	if (!magic) {
		// Count every demand translation walk triggered on ITLB or DTLB
		stats_side.triggers++;
	}

	if (swap){
		if(magic != 2)
			stall_cycle[cpu] = current_core_cycle[cpu] + SWAP_LATENCY;
		if (!magic) {
			stats_side.ptw_wins++;
			stats_side.ptw_tlb_fills++;
			stats_side.hist_ptw_translation_latency.record(SWAP_LATENCY);
			stats_side.load_translation_latency_sum += SWAP_LATENCY;
			stats_side.load_translation_count++;
		}
	}
	else{
		for (uint32_t level = 0; level < 3; ++level)
			if (mmu_hit[level])
				ooo_cpu[cpu].STLB.pagetable_pwc_hits[level]++;

		uint64_t cr3 = 0x200000;
		uint64_t pte_mask = ptes_per_page - 1;

		uint64_t level_addrs[10];
		for (int i = 0; i < walk_depth; i++) {
			uint64_t offset = 0;
			for (int j = i + 1; j < walk_depth; j++) {
				uint64_t multiplier = 1;
				for (int k = 0; k < walk_depth - j; k++) multiplier *= ptes_per_page;
				offset += multiplier * 8;
			}
			uint64_t index_offset = 0;
			for (int j = i; j < walk_depth; j++) {
				uint64_t idx = (vpage >> (j * log2_ptes)) & pte_mask;
				uint64_t multiplier = 1;
				for (int k = 0; k < j - i; k++) multiplier *= ptes_per_page;
				index_offset += idx * multiplier * 8;
			}
			level_addrs[i] = cr3 + offset + index_offset;
		}

		cstall = 2;
		uint64_t arch_ptw_cstall = 2;                                              // Un-canceled architectural PTW latency (starts at 2 cycles for PWC lookup)
		uint32_t set, way_fill;
		int way_read;
		int debug = 0;
		if (debug) cout << "\nNEW PAGE WALK " << endl;

		int asap = ASAP;
		int ideal = iflag * IDEAL;

		// =====================================================================
		// LAMP Parallel Direct Leaf-PTE Lookup (Launched at cycle 0 when knob_lamp == 1)
		// =====================================================================
		TranslationTransaction *tx = nullptr;
		bool lamp_found = false;
		uint64_t lamp_ppn = 0;
		uint8_t lamp_hit_where = 0;
		uint64_t lamp_arch_lat = UINT64_MAX;
		uint64_t l1_probe_lat = (knob_ptw_start_level == 1) ? L1D_LATENCY : 0;          // L1D probe latency paid when PTW starts from L1
		bool ptw_canceled_early = false;                                           // True if LAMP completes and cancels an upper PTW level (lvl >= 1)
		int ptw_cancel_lvl = -1;                                                   // Upper PTW level (3=PML4, 2=PDP, 1=PD) where PTW was canceled

		// Helper lambda: Records a PTW or LAMP cache access in the TRANSLATION type bucket
		// (keeping the packet/replacement type as LOAD so prefetchers are never disturbed)
		auto record_translation_cache_access = [&](CACHE &cache, bool is_hit) {
			if (!magic) {
				cache.sim_access[cpu][TRANSLATION]++;
				cache.ACCESS[TRANSLATION]++;
				if (is_hit) {
					cache.sim_hit[cpu][TRANSLATION]++;
					cache.HIT[TRANSLATION]++;
				} else {
					cache.sim_miss[cpu][TRANSLATION]++;
					cache.MISS[TRANSLATION]++;
				}
			}
		};

		if (knob_lamp && !magic && !asap && ideal != 1) {
			// Instantiate shared transaction linking LAMP_PATH and PTW_PATH
			tx = lamp_system.start_transaction(cpu, instr_id, va, unique_vpage, ip, type, is_itlb,
				knob_stlb ? IS_STLB : (is_itlb ? IS_ITLB : IS_DTLB));
			// Probe leaf PTE (lvl == 0) in L1D (if knob_ptw_start_level == 1), L2C, and LLC (never DRAM)
			lamp_found = lamp_system.lookup_leaf_cache(cpu, unique_vpage, lamp_ppn, lamp_hit_where);
			if (lamp_found) {
				if (lamp_hit_where == 1) {
					stats_side.lamp_l1_hit++;                                      // Direct leaf-PTE hit in L1D
					lamp_arch_lat = L1D_LATENCY;                                   // Architectural latency of L1D leaf-PTE lookup
				} else if (lamp_hit_where == 2) {
					stats_side.lamp_l2_hit++;                                      // Direct leaf-PTE hit in L2C
					lamp_arch_lat = l1_probe_lat + L2C_LATENCY;                    // Architectural latency of L2C leaf-PTE lookup
				} else if (lamp_hit_where == 3) {
					stats_side.lamp_llc_hit++;                                     // Direct leaf-PTE hit in LLC
					lamp_arch_lat = l1_probe_lat + L2C_LATENCY + LLC_LATENCY;      // Architectural latency of LLC leaf-PTE lookup
				}
				tx->lamp_usable = true;                                            // Mark LAMP lookup result usable
				tx->translated_ppn = (lamp_ppn != 0) ? lamp_ppn : (pa >> LOG2_PAGE_SIZE);
				tx->lamp_hit_where = lamp_hit_where;                               // Record cache level that served the leaf PTE
				tx->lamp_ready_cycle = tx->trigger_cycle + lamp_arch_lat;          // Absolute cycle when LAMP finishes
			} else {
				if (lamp_hit_where == 0xFF)
					stats_side.lamp_hit_unusable++;                                // Leaf-PTE block present, but target PTE offset invalidated
				else
					stats_side.lamp_miss++;                                        // Leaf-PTE block absent from L1D/L2C/LLC (stops at LLC, never DRAM)
				tx->lamp_usable = false;
				tx->lamp_ready_cycle = UINT64_MAX;
				// Record LAMP's cycle-0 parallel probe misses across L1D (if knob_ptw_start_level == 1), L2C, and LLC
				// (the subsequent PTW walk to DRAM will record PTW's own lvl == 0 accesses below)
				if (knob_ptw_start_level == 1)
					record_translation_cache_access(ooo_cpu[cpu].L1D, false);
				record_translation_cache_access(ooo_cpu[cpu].L2C, false);
				record_translation_cache_access(uncore.LLC, false);
			}
		}

		if (!asap && ideal != 1) {
			int level_target_fill[10] = {0};
			for (int lvl = walk_depth - 1; lvl >= 0; --lvl) {
				int mapped_mmu_idx = -1;
				if (lvl > 0 && lvl >= walk_depth - 3) {
					mapped_mmu_idx = (walk_depth - 1) - lvl;
				}
				
				bool hit = false;
				if (mapped_mmu_idx >= 0 && mapped_mmu_idx < 3) {
					hit = mmu_hit[mapped_mmu_idx];
				}

				int stat_idx = (walk_depth - 1) - lvl;

				if (!hit) {
					uint64_t addr = level_addrs[lvl];
					search_packet.address = addr >> LOG2_BLOCK_SIZE;
					search_packet.full_addr = addr;
					search_packet.cpu = cpu;

					// ---------------------------------------------------------
					// LAMP Upper-Level PTW Cancellation Check (for lvl > 0)
					// ---------------------------------------------------------
					// If LAMP's direct leaf-PTE lookup has already completed before
					// this upper PTW level (PML4, PDP, or PD) starts or while an
					// earlier upper level was stalled, cancel this upper PTW level so
					// it does not issue cache fills, evictions, or DRAM requests.
					if (lvl > 0 && knob_lamp && !magic && lamp_found && arch_ptw_cstall >= lamp_arch_lat) {
						if (!ptw_canceled_early) {
							ptw_canceled_early = true;
							ptw_cancel_lvl = lvl;
						}
						// Compute what this upper level's latency would have been (read-only) for PTW latency histograms
						int ro_l1 = (knob_ptw_start_level == 1) ? ooo_cpu[cpu].L1D.check_hit(&search_packet) : -1;
						if (ro_l1 >= 0) {
							arch_ptw_cstall += l1_probe_lat;
						} else {
							arch_ptw_cstall += l1_probe_lat + L2C_LATENCY;
							if (ooo_cpu[cpu].L2C.check_hit(&search_packet) < 0) {
								arch_ptw_cstall += LLC_LATENCY;
								if (uncore.LLC.check_hit(&search_packet) < 0)
									arch_ptw_cstall += 200;
							}
						}
						continue;
					}

					set = ooo_cpu[cpu].L1D.get_set(addr >> LOG2_BLOCK_SIZE);
					way_read = knob_ptw_start_level == 1 ? ooo_cpu[cpu].L1D.check_hit(&search_packet) : -1;

					if (way_read >= 0) {
						record_translation_cache_access(ooo_cpu[cpu].L1D, true);
						if (lvl == 0) search_packet.hit_where = 1;
						level_target_fill[lvl] = FILL_L1;
						ooo_cpu[cpu].L1D.mark_translation_access(set, way_read, addr, stat_idx);
						ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][0]++;
						if (!magic) {
							ooo_cpu[cpu].L1D.update_replacement_state(cpu, set, way_read, ooo_cpu[cpu].L1D.block[set][way_read].full_addr, ip, (lvl==0)?type:0, type, 1);
							ooo_cpu[cpu].L1D.block[set][way_read].used = 1;
						}
						cstall += l1_probe_lat;
						arch_ptw_cstall += l1_probe_lat;
					} else {
						if (knob_ptw_start_level == 1)
							record_translation_cache_access(ooo_cpu[cpu].L1D, false);
						cstall += l1_probe_lat;
						arch_ptw_cstall += l1_probe_lat;

						// If an upper PTW level (lvl > 0) missed in L1D and LAMP already completed during the L1D probe, cancel before L2C
						if (lvl > 0 && knob_lamp && !magic && lamp_found && arch_ptw_cstall >= lamp_arch_lat) {
							if (!ptw_canceled_early) {
								ptw_canceled_early = true;
								ptw_cancel_lvl = lvl;
							}
							arch_ptw_cstall += L2C_LATENCY;
							if (ooo_cpu[cpu].L2C.check_hit(&search_packet) < 0) {
								arch_ptw_cstall += LLC_LATENCY;
								if (uncore.LLC.check_hit(&search_packet) < 0)
									arch_ptw_cstall += 200;
							}
							continue;
						}

						if (!magic && knob_ptw_start_level == 1) {
							uint32_t l1_set = set;
							way_fill = ooo_cpu[cpu].L1D.find_victim(cpu, instr_id, l1_set, ooo_cpu[cpu].L1D.block[l1_set], ip, addr, type);
							// LAMP: If a leaf-PTE cache line fill (lvl == 0) in L1D (when PTW_START_LEVEL == 1) displaces a valid non-PTE data block,
							// increment the core's data-line displacement counter (lamp_data_evictions) and record the displaced data tag
							if (lvl == 0 && ooo_cpu[cpu].L1D.block[l1_set][way_fill].valid && !ooo_cpu[cpu].L1D.block[l1_set][way_fill].is_leaf_pte && ooo_cpu[cpu].L1D.block[l1_set][way_fill].ptw_level == UINT8_MAX) {
								if (cpu < lamp_system.stats.size()) {
									lamp_system.stats[cpu].lamp_data_evictions++;
									lamp_system.stats[cpu].displaced_data_l1d.insert(ooo_cpu[cpu].L1D.block[l1_set][way_fill].address);
								}
							}
							ooo_cpu[cpu].L1D.record_footprint_on_eviction(l1_set, way_fill);
							ooo_cpu[cpu].L1D.update_replacement_state(cpu, l1_set, way_fill, addr, ip, (lvl==0)?ooo_cpu[cpu].L1D.block[l1_set][way_fill].full_addr:0, type, 0);

							if (ooo_cpu[cpu].L1D.block[l1_set][way_fill].valid == 0) ooo_cpu[cpu].L1D.block[l1_set][way_fill].valid = 1;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].dirty = 0;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].prefetch = 0;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].used = 0;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].tag = addr >> LOG2_BLOCK_SIZE;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].address = addr >> LOG2_BLOCK_SIZE;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].full_addr = addr;
							ooo_cpu[cpu].L1D.mark_translation_access(l1_set, way_fill, addr, stat_idx, false);
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].data = 55;
							ooo_cpu[cpu].L1D.block[l1_set][way_fill].cpu = cpu;
						}

						set = ooo_cpu[cpu].L2C.get_set(addr >> LOG2_BLOCK_SIZE);
						way_read = ooo_cpu[cpu].L2C.check_hit(&search_packet);

						if (way_read >= 0) {
							record_translation_cache_access(ooo_cpu[cpu].L2C, true);
							if (lvl == 0) {
								search_packet.hit_where = 2;
								if (is_non_compulsory)
									ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_l2_hits++;
							}
							level_target_fill[lvl] = FILL_L2;
							ooo_cpu[cpu].L2C.mark_translation_access(set, way_read, addr, stat_idx);
							ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][1]++;
							if (!magic) {
								ooo_cpu[cpu].L2C.update_replacement_state(cpu, set, way_read, ooo_cpu[cpu].L2C.block[set][way_read].full_addr, ip, (lvl==0)?type:0, type, 1);
								ooo_cpu[cpu].L2C.block[set][way_read].used = 1;
							}
							cstall += L2C_LATENCY;
							arch_ptw_cstall += L2C_LATENCY;
						} else {
							record_translation_cache_access(ooo_cpu[cpu].L2C, false);
							cstall += L2C_LATENCY;
							arch_ptw_cstall += L2C_LATENCY;

							// If an upper PTW level (lvl > 0) missed in L2C and LAMP already completed during the L2C probe,
							// cancel before allocating an L2C victim or probing LLC/DRAM
							if (lvl > 0 && knob_lamp && !magic && lamp_found && arch_ptw_cstall >= lamp_arch_lat) {
								if (!ptw_canceled_early) {
									ptw_canceled_early = true;
									ptw_cancel_lvl = lvl;
								}
								arch_ptw_cstall += LLC_LATENCY;
								if (uncore.LLC.check_hit(&search_packet) < 0)
									arch_ptw_cstall += 200;
								continue;
							}

							if (!magic) {
								way_fill = ooo_cpu[cpu].L2C.find_victim(cpu, instr_id, set, ooo_cpu[cpu].L2C.block[set], ip, addr, type);
								// LAMP: If a leaf-PTE cache line fill (lvl == 0) in L2C displaces a valid non-PTE data block,
								// increment the core's data-line displacement counter (lamp_data_evictions) and record the displaced data tag
								if (lvl == 0 && ooo_cpu[cpu].L2C.block[set][way_fill].valid && !ooo_cpu[cpu].L2C.block[set][way_fill].is_leaf_pte && ooo_cpu[cpu].L2C.block[set][way_fill].ptw_level == UINT8_MAX) {
									if (cpu < lamp_system.stats.size()) {
										lamp_system.stats[cpu].lamp_data_evictions++;
										lamp_system.stats[cpu].displaced_data_l2c.insert(ooo_cpu[cpu].L2C.block[set][way_fill].address);
									}
								}
								ooo_cpu[cpu].L2C.record_footprint_on_eviction(set, way_fill);
								ooo_cpu[cpu].L2C.update_replacement_state(cpu, set, way_fill, addr, ip, (lvl==0)?ooo_cpu[cpu].L2C.block[set][way_fill].full_addr:0, type, 0);

								if (ooo_cpu[cpu].L2C.block[set][way_fill].valid == 0) ooo_cpu[cpu].L2C.block[set][way_fill].valid = 1;
								ooo_cpu[cpu].L2C.block[set][way_fill].dirty = 0;
								ooo_cpu[cpu].L2C.block[set][way_fill].prefetch = 0;
								ooo_cpu[cpu].L2C.block[set][way_fill].used = 0;
								ooo_cpu[cpu].L2C.block[set][way_fill].tag = addr >> LOG2_BLOCK_SIZE;
								ooo_cpu[cpu].L2C.block[set][way_fill].address = addr >> LOG2_BLOCK_SIZE;
								ooo_cpu[cpu].L2C.block[set][way_fill].full_addr = addr;
								ooo_cpu[cpu].L2C.mark_translation_access(set, way_fill, addr, stat_idx, false);
								ooo_cpu[cpu].L2C.block[set][way_fill].data = 55;
								ooo_cpu[cpu].L2C.block[set][way_fill].cpu = cpu;
							}

							set = uncore.LLC.get_set(addr >> LOG2_BLOCK_SIZE);
							way_read = uncore.LLC.check_hit(&search_packet);

							if (way_read >= 0) {
								record_translation_cache_access(uncore.LLC, true);
								if (lvl == 0) 
								{
									search_packet.hit_where = 3;
									record_line_history(addr, uncore.LLC.collect_stats);
									if (is_non_compulsory)
										ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_llc_hits++;
								}
								level_target_fill[lvl] = FILL_LLC;
								uncore.LLC.mark_translation_access(set, way_read, addr, stat_idx);
								ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][2]++;
								if (!magic) {
									uncore.LLC.llc_update_replacement_state(cpu, set, way_read, uncore.LLC.block[set][way_read].full_addr, ip, 0, type, 1);
									uncore.LLC.block[set][way_read].used = 1;
								}
								cstall += LLC_LATENCY;
								arch_ptw_cstall += LLC_LATENCY;
							} else {
								record_translation_cache_access(uncore.LLC, false);
								// If an upper PTW level (lvl > 0) missed in LLC and LAMP already completed during the LLC probe,
								// cancel before allocating an LLC victim or issuing a 200-cycle DRAM read
								if (lvl > 0 && knob_lamp && !magic && lamp_found && (arch_ptw_cstall + LLC_LATENCY) >= lamp_arch_lat) {
									if (!ptw_canceled_early) {
										ptw_canceled_early = true;
										ptw_cancel_lvl = lvl;
									}
									arch_ptw_cstall += LLC_LATENCY + 200;
									continue;
								}

								if (lvl == 0) 
								{
									search_packet.hit_where = 4;
									record_line_history(addr, uncore.DRAM.collect_stats);
									if (is_non_compulsory)
										ooo_cpu[cpu].STLB.stlb_non_compulsory_leaf_dram_hits++;
								}
								level_target_fill[lvl] = FILL_DRAM;

								if (!magic) {
									way_fill = uncore.LLC.llc_find_victim(cpu, instr_id, set, uncore.LLC.block[set], ip, addr, type);
									// LAMP: If a leaf-PTE cache line fill (lvl == 0) in LLC displaces a valid non-PTE data block,
									// increment the core's data-line displacement counter (lamp_data_evictions) and record the displaced data tag
									if (lvl == 0 && uncore.LLC.block[set][way_fill].valid && !uncore.LLC.block[set][way_fill].is_leaf_pte && uncore.LLC.block[set][way_fill].ptw_level == UINT8_MAX) {
										if (cpu < lamp_system.stats.size()) {
											lamp_system.stats[cpu].lamp_data_evictions++;
											lamp_system.stats[cpu].displaced_data_llc.insert(uncore.LLC.block[set][way_fill].address);
										}
									}
									uncore.LLC.record_footprint_on_eviction(set, way_fill);
									uncore.LLC.llc_update_replacement_state(cpu, set, way_fill, addr, ip, (lvl==0)?uncore.LLC.block[set][way_fill].full_addr:0, type, 0);

									if (uncore.LLC.block[set][way_fill].valid == 0) uncore.LLC.block[set][way_fill].valid = 1;
									uncore.LLC.block[set][way_fill].dirty = 0;
									uncore.LLC.block[set][way_fill].prefetch = 0;
									uncore.LLC.block[set][way_fill].used = 0;
									uncore.LLC.block[set][way_fill].tag = addr >> LOG2_BLOCK_SIZE;
									uncore.LLC.block[set][way_fill].address = addr >> LOG2_BLOCK_SIZE;
									uncore.LLC.block[set][way_fill].full_addr = addr;
									uncore.LLC.mark_translation_access(set, way_fill, addr, stat_idx, false);
									uncore.LLC.block[set][way_fill].data = 55;
									uncore.LLC.block[set][way_fill].cpu = cpu;
								}

								ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][3]++;
								if (!knob_traffic_only_packets)
									issue_ptw_dram_read(cpu, addr, instr_id, ip, type, stat_idx);
								cstall += LLC_LATENCY + 200;
								arch_ptw_cstall += LLC_LATENCY + 200;
							}
						}
					}
				}
			}

			// =================================================================
			// LAMP vs PTW Winner Arbitration & Cancellation Accounting
			// =================================================================
			if (knob_lamp && !magic && tx != nullptr) {
				tx->ptw_ready_cycle = tx->trigger_cycle + arch_ptw_cstall;
				tx->ptw_leaf_ready_cycle = tx->ptw_ready_cycle;

				if (tx->lamp_usable && (lamp_arch_lat < arch_ptw_cstall)) {
					// LAMP WINS: Direct leaf-PTE lookup completed ahead of the multi-level PTW walk
					tx->winner = WINNER_LAMP;
					tx->state = STATE_COMPLETED_BY_LAMP;
					stats_side.lamp_wins++;
					stats_side.lamp_tlb_fills++;

					// Set architectural translation latency to LAMP's leaf-PTE lookup latency
					cstall = lamp_arch_lat;

					// Attribute PTW cancellation stage and avoided downstream PTW requests
					stats_side.ptw_cancel_count++;
					if (ptw_canceled_early) {
						if (ptw_cancel_lvl == 3) {
							stats_side.ptw_cancel_pml4++;
							stats_side.ptw_requests_avoided += 3;
							tx->ptw_cancel_stage = PTW_STAGE_PML4;
						} else if (ptw_cancel_lvl == 2) {
							stats_side.ptw_cancel_pdp++;
							stats_side.ptw_requests_avoided += 2;
							tx->ptw_cancel_stage = PTW_STAGE_PDP;
						} else {
							stats_side.ptw_cancel_pd++;
							stats_side.ptw_requests_avoided += 1;
							tx->ptw_cancel_stage = PTW_STAGE_PD;
						}
					} else if (lamp_arch_lat <= l1_probe_lat + L2C_LATENCY) {
						stats_side.ptw_cancel_pml4++;
						stats_side.ptw_requests_avoided += 3;
						tx->ptw_cancel_stage = PTW_STAGE_PML4;
					} else {
						stats_side.ptw_cancel_leaf++;
						stats_side.ptw_requests_avoided += 1;
						tx->ptw_cancel_stage = PTW_STAGE_LEAF;
					}
					stats_side.ptw_inflight_wasted++;
					stats_side.outstanding_uncancelable++;

					// Record architectural timing distributions: LAMP lookup latency, PTW latency, lead time, and advancement
					stats_side.hist_lamp_lookup_latency.record(lamp_arch_lat);
					stats_side.hist_ptw_translation_latency.record(arch_ptw_cstall);
					int64_t lead = (int64_t)arch_ptw_cstall - (int64_t)lamp_arch_lat;
					stats_side.hist_lamp_lead_over_ptw.record(lead);
					stats_side.hist_physical_access_advancement.record(lead);
					stats_side.load_translation_latency_sum += lamp_arch_lat;
					stats_side.load_translation_count++;

					// Early physical data access tracking
					stats_side.early_data_requests++;
					if (tx->lamp_hit_where == 1) stats_side.early_data_l1_hit++;
					else if (tx->lamp_hit_where == 2) stats_side.early_data_l2_hit++;
					else if (tx->lamp_hit_where == 3) stats_side.early_data_llc_hit++;
					stats_side.early_data_useful++;
				} else {
					// PTW WINS: LAMP missed in L1D/L2C/LLC (leaf PTE was in DRAM)
					tx->winner = WINNER_PTW;
					tx->state = STATE_COMPLETED_BY_PTW;
					stats_side.ptw_wins++;
					stats_side.ptw_tlb_fills++;

					if (tx->lamp_usable && lamp_arch_lat >= arch_ptw_cstall) {
						stats_side.lamp_cancel_count++;
						stats_side.lamp_late_hit++;
						int64_t lead = (int64_t)arch_ptw_cstall - (int64_t)lamp_arch_lat;
						stats_side.hist_lamp_lead_over_ptw.record(lead);
					}
					stats_side.hist_ptw_translation_latency.record(arch_ptw_cstall);
					stats_side.load_translation_latency_sum += arch_ptw_cstall;
					stats_side.load_translation_count++;
				}

				lamp_system.completed_trans_history[tx->trans_id] = current_core_cycle[cpu];
				tx->tlb_filled = true;
				tx->mshr_released = true;
			} else if (!knob_lamp && !magic) {
				// Baseline PTW accounting (when knob_lamp == 0)
				stats_side.ptw_wins++;
				stats_side.ptw_tlb_fills++;
				stats_side.hist_ptw_translation_latency.record(arch_ptw_cstall);
				stats_side.load_translation_latency_sum += arch_ptw_cstall;
				stats_side.load_translation_count++;
			}

			// =================================================================
			// Apply Non-Compulsory Leaf PTE Bound & Latency Mode (bound / latency knobs)
			// =================================================================
			if (search_packet.hit_where == 3 && is_non_compulsory && (ptw_bound_mode & PTW_BOUND_LLC)) {
				ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked++;
				ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked_llc_bound++;
				if (ptw_latency_mode == PTW_LATENCY_STLB) {
					cstall = 0; // Only STLB_LATENCY (already paid in STLB RQ)
					level_target_fill[0] = 0;
				} else if (ptw_latency_mode == PTW_LATENCY_L2) {
					cstall = (cstall > LLC_LATENCY) ? (cstall - LLC_LATENCY) : 0;
					level_target_fill[0] = FILL_L2;
				}
			} else if (search_packet.hit_where == 4 && is_non_compulsory && (ptw_bound_mode & PTW_BOUND_DRAM)) {
				ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked++;
				ooo_cpu[cpu].STLB.stlb_non_compulsory_tracked_dram_bound++;
				if (ptw_latency_mode == PTW_LATENCY_STLB) {
					cstall = 0; // Only STLB_LATENCY (already paid in STLB RQ)
					level_target_fill[0] = 0;
				} else if (ptw_latency_mode == PTW_LATENCY_L2) {
					cstall = (cstall > (LLC_LATENCY + 200)) ? (cstall - (LLC_LATENCY + 200)) : 0;
					level_target_fill[0] = FILL_L2;
				} else if (ptw_latency_mode == PTW_LATENCY_L2_LLC) {
					cstall = (cstall > 200) ? (cstall - 200) : 0;
					level_target_fill[0] = FILL_LLC;
				}
			}

			if (knob_traffic_only_packets && !magic && cstall > 0) {
				for (int lvl = walk_depth - 1; lvl >= 0; --lvl) {
					if (level_target_fill[lvl] > 0) {
						issue_ptw_traffic_packet(cpu, level_addrs[lvl], instr_id, ip, type, (walk_depth - 1) - lvl, level_target_fill[lvl]);
					}
				}
			}
		}
		if (PAGE_TABLE_LATENCY != 0){
			if(magic != 2 && ideal != 1)
				stall_cycle[cpu] = current_core_cycle[cpu] + cstall;

		}
		if (!magic) {
			ooo_cpu[cpu].STLB.total_ptw_cycles += cstall;
			ooo_cpu[cpu].STLB.total_ptw_count++;
			if (search_packet.hit_where >= 2 && search_packet.hit_where <= 4) {
				ooo_cpu[cpu].STLB.sector_tracker.record_fill_source(unique_vpage, search_packet.hit_where);
			}
		}
		// LAMP: Always tag the leaf-PTE cache line installed in L1D (when PTW_START_LEVEL == 1), L2C, and LLC with VA-group metadata
		lamp_system.fill_leaf_cache(cpu, unique_vpage, pa >> LOG2_PAGE_SIZE, search_packet.hit_where);
	}
	VA_TO_PA_RESULT res;
	res.pa = pa;
	res.cstall = cstall;
	res.hit_where = search_packet.hit_where;
	res.is_non_compulsory = is_non_compulsory ? 1 : 0;
	return res;
}

void add_stall_prefetch(int cycles, uint32_t cpu){
	stall_cycle[cpu] = current_core_cycle[cpu] + cycles;
}

uint64_t va_to_pa_prefetch(uint32_t cpu, uint64_t va, uint64_t unique_vpage){
#ifdef SANITY_CHECK
	if (va == 0)
		assert(0);
#endif
	uint64_t high_bit_mask = rotr64(cpu, lg2(NUM_CPUS)),
		 unique_va = va | high_bit_mask;
	uint64_t vpage = unique_vpage | high_bit_mask,
		 voffset = unique_va & ((1<<LOG2_PAGE_SIZE) - 1);

	uint64_t random_ppage;

	map <uint64_t, uint64_t>::iterator pr = page_table.begin();
	map <uint64_t, uint64_t>::iterator ppage_check = inverse_table.begin();


	map <uint64_t, uint64_t>::iterator cl_check = unique_cl[cpu].find(unique_va >> LOG2_BLOCK_SIZE);
	if (cl_check == unique_cl[cpu].end()) { 
		unique_cl[cpu].insert(make_pair(unique_va >> LOG2_BLOCK_SIZE, 0));
		num_cl[cpu]++;
	}
	else
		cl_check->second++;

	pr = page_table.find(vpage);
	if (pr == page_table.end()){
		return 0;
	}
	else{
		uint64_t ppage = pr->second;
		uint64_t pa = ppage << LOG2_PAGE_SIZE;
		pa |= voffset;
		return pa;
	}
} 

int mmu_cache_prefetch_search(uint32_t cpu, uint64_t vpage, int swap, uint64_t instr_id, uint64_t ip, int type, int iflag){

	int mmu_hit[3] = {0,0,0};
	uint64_t compare_pml4 = 0, compare_pdp = 0, compare_pd = 0;
	uint64_t ptes_per_page = PAGE_SIZE / 8;
	uint64_t log2_ptes = lg2(ptes_per_page);
	int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;
	if (walk_depth >= 2)
		compare_pml4 = vpage >> ((walk_depth - 1) * log2_ptes);
	if (walk_depth >= 3)
		compare_pdp  = vpage >> ((walk_depth - 2) * log2_ptes);
	if (walk_depth >= 4)
		compare_pd   = vpage >> ((walk_depth - 3) * log2_ptes);

	uint64_t cstall = 2;
	ooo_cpu[cpu].STLB.mmu_timer++;

	if (walk_depth >= 2)
		mmu_hit[0] = ooo_cpu[cpu].STLB.search_pml4(compare_pml4);
	if (walk_depth >= 3)
		mmu_hit[1] = ooo_cpu[cpu].STLB.search_pdp(compare_pdp);
	if (walk_depth >= 4)
		mmu_hit[2] = ooo_cpu[cpu].STLB.search_pd(compare_pd);

	if (mmu_hit[2] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_prefetch_hits[2]++;
	else if (mmu_hit[1] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_prefetch_hits[1]++;
	else if (mmu_hit[0] && iflag)
		ooo_cpu[cpu].STLB.mmu_cache_prefetch_hits[0]++;
	else if (iflag)
		ooo_cpu[cpu].STLB.mmu_cache_prefetch_hits[3]++;
	else
		int unknown = 0;

	if (swap == 0){
		if (walk_depth >= 2)
			ooo_cpu[cpu].STLB.lru_pml4(ooo_cpu[cpu].STLB.mmu_timer, compare_pml4);
		if (walk_depth >= 3)
			ooo_cpu[cpu].STLB.lru_pdp(ooo_cpu[cpu].STLB.mmu_timer, compare_pdp);
		if (walk_depth >= 4)
			ooo_cpu[cpu].STLB.lru_pd(ooo_cpu[cpu].STLB.mmu_timer, compare_pd);

		uint64_t cr3 = 0x200000;
		uint64_t pte_mask = ptes_per_page - 1;

		uint64_t level_addrs[10];
		for (int i = 0; i < walk_depth; i++) {
			uint64_t offset = 0;
			for (int j = i + 1; j < walk_depth; j++) {
				uint64_t multiplier = 1;
				for (int k = 0; k < walk_depth - j; k++) multiplier *= ptes_per_page;
				offset += multiplier * 8;
			}
			uint64_t index_offset = 0;
			for (int j = i; j < walk_depth; j++) {
				uint64_t idx = (vpage >> (j * log2_ptes)) & pte_mask;
				uint64_t multiplier = 1;
				for (int k = 0; k < j - i; k++) multiplier *= ptes_per_page;
				index_offset += idx * multiplier * 8;
			}
			level_addrs[i] = cr3 + offset + index_offset;
		}

		cstall = 2;
		uint32_t set;
		int way_read;
		PACKET search_packet;

		auto record_translation_cache_access = [&](CACHE &cache, bool is_hit) {
			cache.sim_access[cpu][TRANSLATION]++;
			cache.ACCESS[TRANSLATION]++;
			if (is_hit) {
				cache.sim_hit[cpu][TRANSLATION]++;
				cache.HIT[TRANSLATION]++;
			} else {
				cache.sim_miss[cpu][TRANSLATION]++;
				cache.MISS[TRANSLATION]++;
			}
		};

		for (int lvl = walk_depth - 1; lvl >= 0; --lvl) {
			int mapped_mmu_idx = -1;
			if (lvl > 0 && lvl >= walk_depth - 3) {
				mapped_mmu_idx = (walk_depth - 1) - lvl;
			}
			
			bool hit = false;
			if (mapped_mmu_idx >= 0 && mapped_mmu_idx < 3) {
				hit = mmu_hit[mapped_mmu_idx];
			}

			int stat_idx = (walk_depth - 1) - lvl;

			if (!hit) {
				uint64_t addr = level_addrs[lvl];
				search_packet.address = addr >> LOG2_BLOCK_SIZE;
				search_packet.full_addr = addr;
				search_packet.cpu = cpu;

				set = ooo_cpu[cpu].L1D.get_set(addr >> LOG2_BLOCK_SIZE);
				way_read = knob_ptw_start_level == 1 ? ooo_cpu[cpu].L1D.check_hit(&search_packet) : -1;

				if (way_read >= 0) {
					record_translation_cache_access(ooo_cpu[cpu].L1D, true);
					ooo_cpu[cpu].L1D.mark_translation_access(set, way_read, addr, stat_idx);
					if (lvl != 0 || iflag) ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][0]++;
					cstall += knob_ptw_start_level == 1 ? L1D_LATENCY : 0;
				} else {
					if (knob_ptw_start_level == 1)
						record_translation_cache_access(ooo_cpu[cpu].L1D, false);
					cstall += knob_ptw_start_level == 1 ? L1D_LATENCY : 0;
					
					set = ooo_cpu[cpu].L2C.get_set(addr >> LOG2_BLOCK_SIZE);
					way_read = ooo_cpu[cpu].L2C.check_hit(&search_packet);

					if (way_read >= 0) {
						record_translation_cache_access(ooo_cpu[cpu].L2C, true);
						ooo_cpu[cpu].L2C.mark_translation_access(set, way_read, addr, stat_idx);
						if (lvl != 0 || iflag) ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][1]++;
						cstall += L2C_LATENCY;
					} else {
						record_translation_cache_access(ooo_cpu[cpu].L2C, false);
						cstall += L2C_LATENCY;

						set = uncore.LLC.get_set(addr >> LOG2_BLOCK_SIZE);
						way_read = uncore.LLC.check_hit(&search_packet);

						if (way_read >= 0) {
							record_translation_cache_access(uncore.LLC, true);
							uncore.LLC.mark_translation_access(set, way_read, addr, stat_idx);
							if (lvl != 0 || iflag) ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][2]++;
							cstall += LLC_LATENCY;
						} else {
							record_translation_cache_access(uncore.LLC, false);
							cstall += LLC_LATENCY;
							cstall += 200;
							if (lvl != 0 || iflag) ooo_cpu[cpu].STLB.pagetable_mr_hit_ratio[stat_idx][3]++;
							issue_ptw_dram_read(cpu, addr, 0, ip, 0, stat_idx);
						}
					}
				}
			}
		}
	}

	return cstall;
}

void cpu_l1i_prefetcher_cache_operate(uint32_t cpu_num, uint64_t v_addr, uint8_t cache_hit, uint8_t prefetch_hit)
{
	ooo_cpu[cpu_num].l1i_prefetcher_cache_operate(v_addr, cache_hit, prefetch_hit);
}

void cpu_l1i_prefetcher_cache_fill(uint32_t cpu_num, uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr)
{
	ooo_cpu[cpu_num].l1i_prefetcher_cache_fill(addr, set, way, prefetch, evicted_addr);
}

int main(int argc, char** argv)
{
	cout << "Source commit: " << CHAMPSIM_GIT_COMMIT << '\n'
	     << "Source branch: " << CHAMPSIM_GIT_BRANCH << '\n';
	// signal handlers for interrupt, abort, and fatal signals
	struct sigaction sigHandler;
	sigHandler.sa_handler = signal_handler;
	sigemptyset(&sigHandler.sa_mask);
	sigHandler.sa_flags = 0;
	sigaction(SIGINT, &sigHandler, NULL);
	sigaction(SIGABRT, &sigHandler, NULL);
	sigaction(SIGSEGV, &sigHandler, NULL);
	sigaction(SIGTERM, &sigHandler, NULL);

	cout << endl << "*** ChampSim Multicore Out-of-Order Simulator ***" << endl << endl;

	// initialize knobs
	uint8_t show_heartbeat = 1;

	uint32_t seed_number = 0;

	// Populate Decoupled STLB configuration from compile-time defaults before CLI overrides.
	g_decoupled_stlb_cfg.enabled                 = (stlb_block_mode == STLB_BLOCK_DECOUPLED);
	g_decoupled_stlb_cfg.vpn_bits                = (48u > LOG2_PAGE_SIZE) ? (48u - LOG2_PAGE_SIZE) : 36u;
	g_decoupled_stlb_cfg.num_sets                = DEFAULT_DECOUPLED_SETS;
	g_decoupled_stlb_cfg.num_tag_ways            = DEFAULT_DECOUPLED_TAG_WAYS;
	g_decoupled_stlb_cfg.num_data_ways           = DEFAULT_DECOUPLED_DATA_WAYS;
	g_decoupled_stlb_cfg.sector_width            = DEFAULT_DECOUPLED_SECTOR_WIDTH;
	g_decoupled_stlb_cfg.initial_insertion_width = DEFAULT_DECOUPLED_INIT_WIDTH;
	g_decoupled_stlb_cfg.lookup_latency          = DEFAULT_DECOUPLED_STLB_LATENCY;
	g_decoupled_stlb_cfg.rrip_bits               = DEFAULT_DECOUPLED_RRIP_BITS;
	safar::parse_pte_replacement(DEFAULT_DECOUPLED_PTE_REPL, g_decoupled_stlb_cfg.pte_replacement);
	safar::parse_sector_replacement(DEFAULT_DECOUPLED_SECTOR_REPL, g_decoupled_stlb_cfg.sector_replacement);
	safar::parse_spec_insert_policy(DEFAULT_DECOUPLED_SPEC_RECENCY, g_decoupled_stlb_cfg.spec_insert_policy);
	safar::parse_reverse_mapping(DEFAULT_DECOUPLED_REVERSE_MAP, g_decoupled_stlb_cfg.reverse_mapping);
#ifdef SANITY_CHECK
	g_decoupled_stlb_cfg.enable_debug_validation = true;
#else
	g_decoupled_stlb_cfg.enable_debug_validation = false;
#endif

	// Populate Seznec (N, P)-Decoupled STLB configuration from compile-time defaults.
	g_seznec_stlb_cfg.enabled                 = (stlb_block_mode == STLB_BLOCK_SEZNEC);
	g_seznec_stlb_cfg.vpn_bits                = (48u > LOG2_PAGE_SIZE) ? (48u - LOG2_PAGE_SIZE) : 36u;
	g_seznec_stlb_cfg.num_sets                = DEFAULT_SEZNEC_SETS;
	g_seznec_stlb_cfg.num_tag_ways            = DEFAULT_SEZNEC_TAG_WAYS;
	g_seznec_stlb_cfg.data_ways_per_offset    = DEFAULT_SEZNEC_DATA_WAYS_PER_OFFSET;
	g_seznec_stlb_cfg.sector_width            = DEFAULT_SEZNEC_SECTOR_WIDTH;
	g_seznec_stlb_cfg.initial_insertion_width = DEFAULT_SEZNEC_INIT_WIDTH;
	g_seznec_stlb_cfg.lookup_latency          = DEFAULT_SEZNEC_STLB_LATENCY;
	g_seznec_stlb_cfg.rrip_bits               = DEFAULT_SEZNEC_RRIP_BITS;
	seznec::parse_repl_policy(DEFAULT_SEZNEC_TAG_REPL, g_seznec_stlb_cfg.tag_replacement);
	seznec::parse_repl_policy(DEFAULT_SEZNEC_DATA_REPL, g_seznec_stlb_cfg.data_replacement);
	safar::parse_spec_insert_policy(DEFAULT_SEZNEC_SPEC_RECENCY, g_seznec_stlb_cfg.spec_insert_policy);
#ifdef SANITY_CHECK
	g_seznec_stlb_cfg.enable_debug_validation = true;
#else
	g_seznec_stlb_cfg.enable_debug_validation = false;
#endif

	enum DecoupledOptCodes {
		OPT_DECOUPLED_ENABLE = 1000,
		OPT_DECOUPLED_SETS,
		OPT_DECOUPLED_TAG_WAYS,
		OPT_DECOUPLED_DATA_WAYS,
		OPT_DECOUPLED_SECTOR_WIDTH,
		OPT_DECOUPLED_INIT_WIDTH,
		OPT_DECOUPLED_LATENCY,
		OPT_DECOUPLED_PTE_REPL,
		OPT_DECOUPLED_SECTOR_REPL,
		OPT_DECOUPLED_RRIP_BITS,
		OPT_DECOUPLED_SPEC_RECENCY,
		OPT_DECOUPLED_REVERSE_MAP,
		OPT_STLB_REPL,
		OPT_STLB_RRIP_BITS,
		OPT_SEZNEC_ENABLE,
		OPT_SEZNEC_SETS,
		OPT_SEZNEC_TAG_WAYS,
		OPT_SEZNEC_DATA_WAYS_PER_OFFSET,
		OPT_SEZNEC_SECTOR_WIDTH,
		OPT_SEZNEC_INIT_WIDTH,
		OPT_SEZNEC_LATENCY,
		OPT_SEZNEC_TAG_REPL,
		OPT_SEZNEC_DATA_REPL,
		OPT_SEZNEC_RRIP_BITS,
		OPT_SEZNEC_SPEC_RECENCY
	};

	// check to see if knobs changed using getopt_long()
	int c;
	while (1) {
		static struct option long_options[] =
		{
			{"warmup_instructions", required_argument, 0, 'w'},
			{"simulation_instructions", required_argument, 0, 'i'},
			{"hide_heartbeat", no_argument, 0, 'h'},
			{"cloudsuite", no_argument, 0, 'c'},
			{"low_bandwidth",  no_argument, 0, 'b'},
			{"traces",  no_argument, 0, 't'},
			{"stlb_mode", required_argument, 0, 'S'},
			{"bound", required_argument, 0, 'B'},
			{"ptw_bound", required_argument, 0, 'B'},
			{"latency", required_argument, 0, 'L'},
			{"latency_mode", required_argument, 0, 'L'},
			{"ptw_latency", required_argument, 0, 'L'},
			{"traffic_only_packets", required_argument, 0, 'T'},
			{"ptw_traffic_packets", required_argument, 0, 'T'},
			{"stlb_oracle", required_argument, 0, 'O'},
			{"flush_on_end", required_argument, 0, 'F'},
			{"page_size", required_argument, 0, 'p'},
			// LAMP & STLB CLI configuration options:
			{"lamp", optional_argument, 0, 'M'},        // -lamp or --lamp[=0|1]: enable/disable LAMP parallel leaf-PTE lookup
			{"enable_lamp", no_argument, 0, 'M'},       // --enable_lamp: explicitly enable LAMP
			{"disable_lamp", no_argument, 0, 'm'},      // --disable_lamp: explicitly disable LAMP
			{"stlb", optional_argument, 0, 'Z'},        // -stlb or --stlb[=0|1]: enable/disable Second-Level TLB (STLB)
			{"enable_stlb", no_argument, 0, 'Z'},       // --enable_stlb: explicitly enable STLB
			{"disable_stlb", no_argument, 0, 'z'},      // --disable_stlb: explicitly disable STLB
			// Realistic PTW CLI configuration options:
			{"realistic_ptw", optional_argument, 0, 'R'}, // --realistic_ptw[=0|1]
			{"enable_realistic_ptw", no_argument, 0, 'R'},
			{"disable_realistic_ptw", no_argument, 0, 'r'},
			{"ptw_start_level", required_argument, 0, 'P'},
			{"ptw_start_lvl", required_argument, 0, 'P'},
			{"debug_ptw", optional_argument, 0, 'D'},
			{"debug_packet", optional_argument, 0, 'D'},
			{"debug_cache", optional_argument, 0, 'C'},
			// SAFAR Decoupled Variable-Width Sectored STLB CLI options:
			{"decoupled_stlb", optional_argument, 0, OPT_DECOUPLED_ENABLE},
			{"decoupled_sets", required_argument, 0, OPT_DECOUPLED_SETS},
			{"decoupled_tag_ways", required_argument, 0, OPT_DECOUPLED_TAG_WAYS},
			{"decoupled_data_ways", required_argument, 0, OPT_DECOUPLED_DATA_WAYS},
			{"decoupled_sector_width", required_argument, 0, OPT_DECOUPLED_SECTOR_WIDTH},
			{"decoupled_init_width", required_argument, 0, OPT_DECOUPLED_INIT_WIDTH},
			{"decoupled_stlb_latency", required_argument, 0, OPT_DECOUPLED_LATENCY},
			{"decoupled_pte_repl", required_argument, 0, OPT_DECOUPLED_PTE_REPL},
			{"decoupled_aux_repl", required_argument, 0, OPT_DECOUPLED_PTE_REPL},
			{"decoupled_sector_repl", required_argument, 0, OPT_DECOUPLED_SECTOR_REPL},
			{"decoupled_tag_repl", required_argument, 0, OPT_DECOUPLED_SECTOR_REPL},
			{"decoupled_rrip_bits", required_argument, 0, OPT_DECOUPLED_RRIP_BITS},
			{"decoupled_spec_recency", required_argument, 0, OPT_DECOUPLED_SPEC_RECENCY},
			{"decoupled_reverse_map", required_argument, 0, OPT_DECOUPLED_REVERSE_MAP},
			// Non-decoupled STLB replacement policy CLI options (analysis/baseline/detail/sparsity/shadow):
			{"stlb_repl", required_argument, 0, OPT_STLB_REPL},
			{"stlb_replacement", required_argument, 0, OPT_STLB_REPL},
			{"stlb_rrip_bits", required_argument, 0, OPT_STLB_RRIP_BITS},
			// Seznec (N, P)-Decoupled Sectored STLB CLI options:
			{"seznec_stlb", optional_argument, 0, OPT_SEZNEC_ENABLE},
			{"seznec_sets", required_argument, 0, OPT_SEZNEC_SETS},
			{"seznec_tag_ways", required_argument, 0, OPT_SEZNEC_TAG_WAYS},
			{"seznec_data_ways_per_offset", required_argument, 0, OPT_SEZNEC_DATA_WAYS_PER_OFFSET},
			{"seznec_sector_width", required_argument, 0, OPT_SEZNEC_SECTOR_WIDTH},
			{"seznec_init_width", required_argument, 0, OPT_SEZNEC_INIT_WIDTH},
			{"seznec_stlb_latency", required_argument, 0, OPT_SEZNEC_LATENCY},
			{"seznec_tag_repl", required_argument, 0, OPT_SEZNEC_TAG_REPL},
			{"seznec_data_repl", required_argument, 0, OPT_SEZNEC_DATA_REPL},
			{"seznec_rrip_bits", required_argument, 0, OPT_SEZNEC_RRIP_BITS},
			{"seznec_spec_recency", required_argument, 0, OPT_SEZNEC_SPEC_RECENCY},
			{0, 0, 0, 0}      
		};

		int option_index = 0;

		c = getopt_long_only(argc, argv, "wihsbp", long_options, &option_index);

		// no more option characters
		if (c == -1)
			break;

		int traces_encountered = 0;

		switch(c) {
			case 'w':
				warmup_instructions = atol(optarg);
				break;
			case 'i':
				simulation_instructions = atol(optarg);
				break;
			case 'h':
				show_heartbeat = 0;
				break;
			case 'c':
				knob_cloudsuite = 1;
				MAX_INSTR_DESTINATIONS = NUM_INSTR_DESTINATIONS_SPARC;
				break;
			case 'b':
				knob_low_bandwidth = 1;
				break;
			case 't':
				traces_encountered = 1;
				break;
			case 'S':
				if (strcmp(optarg, "analysis") == 0)
					stlb_block_mode = STLB_BLOCK_ANALYSIS;
				else if (strcmp(optarg, "detail") == 0)
					stlb_block_mode = STLB_BLOCK_DETAIL;
				else if (strcmp(optarg, "sparsity") == 0)
					stlb_block_mode = STLB_BLOCK_SPARSITY;
				else if (strcmp(optarg, "decoupled") == 0) {
					stlb_block_mode = STLB_BLOCK_DECOUPLED;
					g_decoupled_stlb_cfg.enabled = true;
				} else if (strcmp(optarg, "seznec") == 0) {
					stlb_block_mode = STLB_BLOCK_SEZNEC;
					g_seznec_stlb_cfg.enabled = true;
				} else {
					cerr << "Invalid --stlb_mode (expected analysis, detail, sparsity, decoupled, or seznec): " << optarg << endl;
					return 1;
				}
				break;
			case 'B': {
				char *arg_copy = strdup(optarg);
				char *token = strtok(arg_copy, ",+ \t");
				int parsed_bound = 0;
				bool valid = true;
				while (token != NULL) {
					if (strcasecmp(token, "none") == 0) {
						// no-op or clear if alone
					} else if (strcasecmp(token, "dram") == 0) {
						parsed_bound |= PTW_BOUND_DRAM;
					} else if (strcasecmp(token, "llc") == 0) {
						parsed_bound |= PTW_BOUND_LLC;
					} else if (strcasecmp(token, "all") == 0) {
						parsed_bound |= PTW_BOUND_ALL;
					} else {
						cerr << "Invalid --bound token (expected none, dram, llc, or combination like llc,dram): " << token << endl;
						valid = false;
						break;
					}
					token = strtok(NULL, ",+ \t");
				}
				free(arg_copy);
				if (!valid) return 1;
				ptw_bound_mode = (PTW_BOUND_MODE)parsed_bound;
				break;
			}
			case 'L':
				if (strcasecmp(optarg, "none") == 0)
					ptw_latency_mode = PTW_LATENCY_NONE;
				else if (strcasecmp(optarg, "stlb") == 0)
					ptw_latency_mode = PTW_LATENCY_STLB;
				else if (strcasecmp(optarg, "l2") == 0)
					ptw_latency_mode = PTW_LATENCY_L2;
				else if (strcasecmp(optarg, "l2_llc") == 0 || strcasecmp(optarg, "l2+llc") == 0)
					ptw_latency_mode = PTW_LATENCY_L2_LLC;
				else {
					cerr << "Invalid --latency (expected none, stlb, l2, l2_llc, or l2+llc): " << optarg << endl;
					return 1;
				}
				break;
			case 'T':
				knob_traffic_only_packets = (strcasecmp(optarg, "true") == 0 || strcasecmp(optarg, "on") == 0 || strcasecmp(optarg, "yes") == 0) ? 1 : atoi(optarg);
				break;
			case 'O':
				knob_stlb_oracle = (strcasecmp(optarg, "true") == 0 || strcasecmp(optarg, "on") == 0 || strcasecmp(optarg, "yes") == 0) ? 1 : atoi(optarg);
				break;
			case 'F':
				knob_flush_on_end = atoi(optarg);
				break;
			case 'M': // LAMP enable/value flag (-lamp, --lamp, --enable_lamp)
				if (optarg) knob_lamp = (atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					knob_lamp = (atoi(argv[optind++]) != 0);
				else knob_lamp = 1;
				break;
			case 'm': // LAMP disable flag (--disable_lamp)
				knob_lamp = 0;
				break;
			case 'Z': // STLB enable/value flag (-stlb, --stlb, --enable_stlb)
				if (optarg) knob_stlb = (atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					knob_stlb = (atoi(argv[optind++]) != 0);
				else knob_stlb = 1;
				break;
			case 'z': // STLB disable flag (--disable_stlb)
				knob_stlb = 0;
				break;
			case 'R': // Realistic PTW enable/value flag (-realistic_ptw, --realistic_ptw)
				if (optarg) knob_realistic_ptw = (atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					knob_realistic_ptw = (atoi(argv[optind++]) != 0);
				else knob_realistic_ptw = 1;
				break;
			case 'r': // Realistic PTW disable flag (--disable_realistic_ptw)
				knob_realistic_ptw = 0;
				break;
			case 'P': // PTW & LAMP start cache level (-ptw_start_level, --ptw_start_level, -ptw_start_lvl)
				if (strcasecmp(optarg, "l1") == 0 || strcasecmp(optarg, "l1d") == 0 || strcmp(optarg, "1") == 0)
					knob_ptw_start_level = 1;
				else if (strcasecmp(optarg, "l2") == 0 || strcasecmp(optarg, "l2c") == 0 || strcmp(optarg, "2") == 0)
					knob_ptw_start_level = 2;
				else {
					cerr << "Invalid --ptw_start_level (expected 1, 2, l1, or l2): " << optarg << endl;
					return 1;
				}
				break;
			case 'D': // Debug PTW & packet tracing flag (--debug_ptw)
				if (optarg) knob_debug_ptw = (atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					knob_debug_ptw = (atoi(argv[optind++]) != 0);
				else knob_debug_ptw = 1;
				break;

			case 'C': // Debug full cache activity flag (--debug_cache)
				if (optarg) knob_debug_cache = (atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					knob_debug_cache = (atoi(argv[optind++]) != 0);
				else knob_debug_cache = 1;
				break;

			case OPT_DECOUPLED_ENABLE: {
				bool en = true;
				if (optarg) en = (strcasecmp(optarg, "true") == 0 || strcasecmp(optarg, "on") == 0 || atoi(optarg) != 0);
				else if (optind < argc && (strcmp(argv[optind], "0") == 0 || strcmp(argv[optind], "1") == 0))
					en = (atoi(argv[optind++]) != 0);
				g_decoupled_stlb_cfg.enabled = en;
				if (en) stlb_block_mode = STLB_BLOCK_DECOUPLED;
				else if (stlb_block_mode == STLB_BLOCK_DECOUPLED) stlb_block_mode = DEFAULT_STLB_BLOCK_MODE;
				break;
			}
			case OPT_DECOUPLED_SETS:
				g_decoupled_stlb_cfg.num_sets = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_TAG_WAYS:
				g_decoupled_stlb_cfg.num_tag_ways = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_DATA_WAYS:
				g_decoupled_stlb_cfg.num_data_ways = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_SECTOR_WIDTH:
				g_decoupled_stlb_cfg.sector_width = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_INIT_WIDTH:
				g_decoupled_stlb_cfg.initial_insertion_width = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_LATENCY:
				g_decoupled_stlb_cfg.lookup_latency = static_cast<uint32_t>(atoi(optarg));
				g_decoupled_latency_override = true;
				break;
			case OPT_DECOUPLED_PTE_REPL:
				if (!safar::parse_pte_replacement(optarg, g_decoupled_stlb_cfg.pte_replacement)) {
					cerr << "Invalid --decoupled_pte_repl / --decoupled_aux_repl (expected LRU or RRIP): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_DECOUPLED_SECTOR_REPL:
				if (!safar::parse_sector_replacement(optarg, g_decoupled_stlb_cfg.sector_replacement)) {
					cerr << "Invalid --decoupled_sector_repl / --decoupled_tag_repl (expected LRU, RRIP, OLDEST_PTE, YOUNGEST_PTE, AVERAGE_PTE_AGE, or MINIMUM_OCCUPANCY): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_DECOUPLED_RRIP_BITS:
				g_decoupled_stlb_cfg.rrip_bits = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_DECOUPLED_SPEC_RECENCY:
				if (!safar::parse_spec_insert_policy(optarg, g_decoupled_stlb_cfg.spec_insert_policy)) {
					cerr << "Invalid --decoupled_spec_recency (expected DEMAND_MRU, BELOW_DEMAND, or LRU_PRIORITY): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_DECOUPLED_REVERSE_MAP:
				if (!safar::parse_reverse_mapping(optarg, g_decoupled_stlb_cfg.reverse_mapping)) {
					cerr << "Invalid --decoupled_reverse_map (expected bitmap_scan): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_STLB_REPL: {
				string val(optarg);
				for (char &ch : val) ch = static_cast<char>(tolower(static_cast<unsigned char>(ch)));
				if (val == "lru") {
					stlb_repl_policy = STLB_REPL_LRU;
				} else if (val == "rrip" || val == "srrip") {
					stlb_repl_policy = STLB_REPL_RRIP;
				} else {
					cerr << "Invalid --stlb_repl (expected LRU or RRIP): " << optarg << endl;
					return 1;
				}
				break;
			}
			case OPT_STLB_RRIP_BITS: {
				int bits = atoi(optarg);
				if (bits < 1 || bits > 7) {
					cerr << "Invalid --stlb_rrip_bits (expected 1..7): " << optarg << endl;
					return 1;
				}
				stlb_rrip_bits = static_cast<uint32_t>(bits);
				break;
			}
			case OPT_SEZNEC_ENABLE: {
				bool en = true;
				if (optarg != NULL) {
					en = (atoi(optarg) != 0);
				} else if (optind < argc && argv[optind] && argv[optind][0] != '-') {
					en = (atoi(argv[optind++]) != 0);
				}
				g_seznec_stlb_cfg.enabled = en;
				if (en) stlb_block_mode = STLB_BLOCK_SEZNEC;
				else if (stlb_block_mode == STLB_BLOCK_SEZNEC) stlb_block_mode = DEFAULT_STLB_BLOCK_MODE;
				break;
			}
			case OPT_SEZNEC_SETS:
				g_seznec_stlb_cfg.num_sets = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_TAG_WAYS:
				g_seznec_stlb_cfg.num_tag_ways = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_DATA_WAYS_PER_OFFSET:
				g_seznec_stlb_cfg.data_ways_per_offset = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_SECTOR_WIDTH:
				g_seznec_stlb_cfg.sector_width = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_INIT_WIDTH:
				g_seznec_stlb_cfg.initial_insertion_width = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_LATENCY:
				g_seznec_stlb_cfg.lookup_latency = static_cast<uint32_t>(atoi(optarg));
				g_seznec_latency_override = true;
				break;
			case OPT_SEZNEC_TAG_REPL:
				if (!seznec::parse_repl_policy(optarg, g_seznec_stlb_cfg.tag_replacement)) {
					cerr << "Invalid --seznec_tag_repl (expected LRU or RRIP): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_SEZNEC_DATA_REPL:
				if (!seznec::parse_repl_policy(optarg, g_seznec_stlb_cfg.data_replacement)) {
					cerr << "Invalid --seznec_data_repl (expected LRU or RRIP): " << optarg << endl;
					return 1;
				}
				break;
			case OPT_SEZNEC_RRIP_BITS:
				g_seznec_stlb_cfg.rrip_bits = static_cast<uint32_t>(atoi(optarg));
				break;
			case OPT_SEZNEC_SPEC_RECENCY:
				if (!safar::parse_spec_insert_policy(optarg, g_seznec_stlb_cfg.spec_insert_policy)) {
					cerr << "Invalid --seznec_spec_recency (expected DEMAND_MRU, BELOW_DEMAND, or LRU_PRIORITY): " << optarg << endl;
					return 1;
				}
				break;

			default:
				abort();
		}

		if (traces_encountered == 1)
			break;
	}

	if ((ptw_bound_mode & PTW_BOUND_DRAM) && ptw_latency_mode != PTW_LATENCY_STLB && ptw_latency_mode != PTW_LATENCY_L2 && ptw_latency_mode != PTW_LATENCY_L2_LLC) {
		cerr << "Invalid configuration: when bound includes DRAM, latency must be STLB, L2, or L2+LLC" << endl;
		return 1;
	}
	if ((ptw_bound_mode & PTW_BOUND_LLC) && !(ptw_bound_mode & PTW_BOUND_DRAM) && ptw_latency_mode != PTW_LATENCY_STLB && ptw_latency_mode != PTW_LATENCY_L2) {
		cerr << "Invalid configuration: when bound is only LLC, latency must be STLB or L2" << endl;
		return 1;
	}

	// consequences of knobs & print all configuration key-values
	print_config_file_params();
	cout << "=== SIMULATION CONFIGURATION ===" << endl;
	cout << "warmup_instructions: " << warmup_instructions << endl;
	cout << "simulation_instructions: " << simulation_instructions << endl;
	cout << "num_cpus: " << NUM_CPUS << endl;
	cout << "cpu_freq: " << CPU_FREQ << " MHz" << endl;
	cout << "dram_io_freq: " << DRAM_IO_FREQ << " MHz" << endl;
	cout << "page_size: " << PAGE_SIZE << endl;
	cout << "log2_page_size: " << LOG2_PAGE_SIZE << endl;
	cout << "block_size: " << BLOCK_SIZE << endl;
	cout << "log2_block_size: " << LOG2_BLOCK_SIZE << endl;
	cout << "ptw_start_level: " << (uint32_t)knob_ptw_start_level << endl;
	cout << "itlb_set: " << ITLB_SET << endl;
	cout << "itlb_way: " << ITLB_WAY << endl;
	cout << "itlb_latency: " << ITLB_LATENCY << endl;
	cout << "dtlb_set: " << DTLB_SET << endl;
	cout << "dtlb_way: " << DTLB_WAY << endl;
	cout << "dtlb_latency: " << DTLB_LATENCY << endl;
	cout << "stlb_set: " << STLB_SET << endl;
	cout << "stlb_way: " << STLB_WAY << endl;
	cout << "stlb_latency: " << STLB_LATENCY << endl;
	cout << "stlb_ptes_per_block: " << STLB_PTES_PER_BLOCK << endl;
	cout << "stlb_block_mode: " << (stlb_block_mode == STLB_BLOCK_SEZNEC ? "seznec" : (stlb_block_mode == STLB_BLOCK_DECOUPLED ? "decoupled" : (stlb_block_mode == STLB_BLOCK_SPARSITY ? "sparsity" : (stlb_block_mode == STLB_BLOCK_DETAIL ? "detail" : (stlb_block_mode == STLB_BLOCK_ANALYSIS ? "analysis" : "default"))))) << endl;
	cout << "stlb_repl_policy: " << (stlb_repl_policy == STLB_REPL_RRIP ? "RRIP" : "LRU")
	     << " (rrip_bits=" << stlb_rrip_bits << ")" << endl;
	if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
		g_decoupled_stlb_cfg.enabled   = true;
		g_decoupled_stlb_cfg.use_asid  = (knob_cloudsuite != 0);
		g_decoupled_stlb_cfg.asid_bits = knob_cloudsuite ? 9u : 0u;
		string cfg_err;
		if (!g_decoupled_stlb_cfg.validate(&cfg_err)) {
			cerr << "[ERROR] Invalid decoupled STLB config: " << cfg_err << endl;
			return 1;
		}
		cout << "decoupled_stlb: 1"
		     << " (sets=" << g_decoupled_stlb_cfg.num_sets
		     << ", tag_ways=" << g_decoupled_stlb_cfg.num_tag_ways
		     << ", data_ways=" << g_decoupled_stlb_cfg.num_data_ways
		     << ", sector_width=" << g_decoupled_stlb_cfg.sector_width
		     << ", init_width=" << g_decoupled_stlb_cfg.initial_insertion_width
		     << ", lookup_latency=" << g_decoupled_stlb_cfg.lookup_latency
		     << ", pte_repl=" << safar::to_string(g_decoupled_stlb_cfg.pte_replacement)
		     << ", sector_repl=" << safar::to_string(g_decoupled_stlb_cfg.sector_replacement)
		     << ", spec_recency=" << safar::to_string(g_decoupled_stlb_cfg.spec_insert_policy)
		     << ", reverse_map=" << safar::to_string(g_decoupled_stlb_cfg.reverse_mapping) << ")" << endl;
	}
	if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
		g_seznec_stlb_cfg.enabled   = true;
		g_seznec_stlb_cfg.use_asid  = (knob_cloudsuite != 0);
		g_seznec_stlb_cfg.asid_bits = knob_cloudsuite ? 9u : 0u;
		string cfg_err;
		if (!g_seznec_stlb_cfg.validate(&cfg_err)) {
			cerr << "[ERROR] Invalid Seznec STLB config: " << cfg_err << endl;
			return 1;
		}
		cout << "seznec_stlb: 1"
		     << " (sets=" << g_seznec_stlb_cfg.num_sets
		     << ", tag_ways=" << g_seznec_stlb_cfg.num_tag_ways
		     << ", data_ways_per_offset=" << g_seznec_stlb_cfg.data_ways_per_offset
		     << ", sector_width=" << g_seznec_stlb_cfg.sector_width
		     << ", init_width=" << g_seznec_stlb_cfg.initial_insertion_width
		     << ", lookup_latency=" << g_seznec_stlb_cfg.lookup_latency
		     << ", tag_repl=" << seznec::to_string(g_seznec_stlb_cfg.tag_replacement)
		     << ", data_repl=" << seznec::to_string(g_seznec_stlb_cfg.data_replacement)
		     << ", rrip_bits=" << g_seznec_stlb_cfg.rrip_bits << ")" << endl;
	}
	string bound_str = "none";
	if ((ptw_bound_mode & PTW_BOUND_DRAM) && (ptw_bound_mode & PTW_BOUND_LLC))
		bound_str = "llc,dram";
	else if (ptw_bound_mode & PTW_BOUND_DRAM)
		bound_str = "dram";
	else if (ptw_bound_mode & PTW_BOUND_LLC)
		bound_str = "llc";
	cout << "bound: " << bound_str << endl;
	cout << "latency: " << (ptw_latency_mode == PTW_LATENCY_L2_LLC ? "l2+llc" : (ptw_latency_mode == PTW_LATENCY_L2 ? "l2" : (ptw_latency_mode == PTW_LATENCY_STLB ? "stlb" : "none"))) << endl;
	cout << "traffic_only_packets: " << +knob_traffic_only_packets << endl;
	cout << "stlb_oracle: " << +knob_stlb_oracle << endl;
	cout << "l1i_set: " << L1I_SET << endl;
	cout << "l1i_way: " << L1I_WAY << endl;
	cout << "l1i_latency: " << L1I_LATENCY << endl;
	cout << "l1d_set: " << L1D_SET << endl;
	cout << "l1d_way: " << L1D_WAY << endl;
	cout << "l1d_latency: " << L1D_LATENCY << endl;
	cout << "l2c_set: " << L2C_SET << endl;
	cout << "l2c_way: " << L2C_WAY << endl;
	cout << "l2c_latency: " << L2C_LATENCY << endl;
	cout << "llc_set: " << LLC_SET << endl;
	cout << "llc_way: " << LLC_WAY << endl;
	cout << "llc_latency: " << LLC_LATENCY << endl;
	cout << "dram_channels: " << DRAM_CHANNELS << endl;
	cout << "dram_ranks: " << DRAM_RANKS << endl;
	cout << "dram_banks: " << DRAM_BANKS << endl;
	cout << "dram_rows: " << DRAM_ROWS << endl;
	cout << "dram_columns: " << DRAM_COLUMNS << endl;
	cout << "dram_channel_width: " << (8 * DRAM_CHANNEL_WIDTH) << "-bit" << endl;
	cout << "cloudsuite: " << (uint32_t)knob_cloudsuite << endl;
	cout << "low_bandwidth: " << (uint32_t)knob_low_bandwidth << endl;
	cout << "flush_on_end: " << (uint32_t)knob_flush_on_end << endl;
	// LAMP: Print active lamp and stlb knob values and the resulting B0/B1/L0/L1 configuration
	cout << "lamp: " << (uint32_t)knob_lamp << endl;
	cout << "realistic_ptw: " << (uint32_t)knob_realistic_ptw << " (PTW Mode: " << (knob_realistic_ptw ? "REALISTIC [Queue-based]" : "LOOKUP [Direct array]") << ")" << endl;
	cout << "stlb: " << (uint32_t)knob_stlb << " (Configuration: "
	     << (!knob_stlb && !knob_lamp ? "B0 [STLB OFF, LAMP OFF]" :
	        (knob_stlb && !knob_lamp ? "B1 [STLB ON, LAMP OFF]" :
	        (!knob_stlb && knob_lamp ? "L0 [STLB OFF, LAMP ON]" :
	                                   "L1 [STLB ON, LAMP ON]")))
	     << ")" << endl;
	cout << "================================" << endl;
	// LAMP: Print detailed LAMP & translation configuration block to terminal output
	lamp_system.print_config(cout);

	if (knob_low_bandwidth)
		DRAM_MTPS = DRAM_IO_FREQ/4;
	else
		DRAM_MTPS = DRAM_IO_FREQ;

	// DRAM access latency
	tRP  = (uint32_t)((1.0 * tRP_DRAM_NANOSECONDS  * CPU_FREQ) / 1000); 
	tRCD = (uint32_t)((1.0 * tRCD_DRAM_NANOSECONDS * CPU_FREQ) / 1000); 
	tCAS = (uint32_t)((1.0 * tCAS_DRAM_NANOSECONDS * CPU_FREQ) / 1000); 

	// default: 16 = (64 / 8) * (3200 / 1600)
	// it takes 16 CPU cycles to tranfser 64B cache block on a 8B (64-bit) bus 
	// note that dram burst length = BLOCK_SIZE/DRAM_CHANNEL_WIDTH
	DRAM_DBUS_RETURN_TIME = (BLOCK_SIZE / DRAM_CHANNEL_WIDTH) * (CPU_FREQ / DRAM_MTPS);

	printf("Off-chip DRAM Size: %u MB Channels: %u Width: %u-bit Data Rate: %u MT/s\n",
			DRAM_SIZE, DRAM_CHANNELS, 8*DRAM_CHANNEL_WIDTH, DRAM_MTPS);

	// end consequence of knobs

	// search through the argv for "-traces"
	int found_traces = 0;
	int count_traces = 0;
	cout << endl;
	for (int i=0; i<argc; i++) {
		if (found_traces)
		{
			printf("CPU %d runs %s\n", count_traces, argv[i]);

			sprintf(ooo_cpu[count_traces].trace_string, "%s", argv[i]);

			std::string full_name(argv[i]);
			std::string last_dot = full_name.substr(full_name.find_last_of("."));

			std::string fmtstr;
			std::string decomp_program;
			if (full_name.substr(0,4) == "http")
			{
				// Check file exists
				char testfile_command[4096];
				sprintf(testfile_command, "wget -q --spider %s", argv[i]);
				FILE *testfile = popen(testfile_command, "r");
				if (pclose(testfile))
				{
					std::cerr << "TRACE FILE NOT FOUND" << std::endl;
					assert(0);
				}
				fmtstr = "wget -qO- %2$s | %1$s -dc";
			}
			else
			{
				std::ifstream testfile(argv[i]);
				if (!testfile.good())
				{
					std::cerr << "TRACE FILE NOT FOUND" << std::endl;
					assert(0);
				}
				fmtstr = "%1$s -dc %2$s";
			}

			if (last_dot[1] == 'g') // gzip format
				decomp_program = "gzip";
			else if (last_dot[1] == 'x') // xz
				decomp_program = "xz";
			else {
				std::cout << "ChampSim does not support traces other than gz or xz compression!" << std::endl;
				assert(0);
			}

			sprintf(ooo_cpu[count_traces].gunzip_command, fmtstr.c_str(), decomp_program.c_str(), argv[i]);

			char *pch[100];
			int count_str = 0;
			pch[0] = strtok (argv[i], " /,.-");
			while (pch[count_str] != NULL) {
				//printf ("%s %d\n", pch[count_str], count_str);
				count_str++;
				pch[count_str] = strtok (NULL, " /,.-");
			}

			//printf("max count_str: %d\n", count_str);
			//printf("application: %s\n", pch[count_str-3]);

			int j = 0;
			while (pch[count_str-3][j] != '\0') {
				seed_number += pch[count_str-3][j];
				//printf("%c %d %d\n", pch[count_str-3][j], j, seed_number);
				j++;
			}

			ooo_cpu[count_traces].trace_file = popen(ooo_cpu[count_traces].gunzip_command, "r");
			if (ooo_cpu[count_traces].trace_file == NULL) {
				printf("\n*** Trace file not found: %s ***\n\n", argv[i]);
				assert(0);
			}

			count_traces++;
			if (count_traces > NUM_CPUS) {
				printf("\n*** Too many traces for the configured number of cores ***\n\n");
				assert(0);
			}
		}
		else if(strcmp(argv[i],"-traces") == 0) {
			found_traces = 1;
		}
	}

	if (count_traces != NUM_CPUS) {
		printf("\n*** Not enough traces for the configured number of cores ***\n\n");
		assert(0);
	}
	// end trace file setup

	// TODO: can we initialize these variables from the class constructor?
	srand(seed_number);
	champsim_seed = seed_number;
	// LAMP: Initialize per-core LAMP transaction tables and statistics before simulation starts
	lamp_system.init(NUM_CPUS);
	for (int i=0; i<NUM_CPUS; i++) {

		ooo_cpu[i].cpu = i; 
		ooo_cpu[i].warmup_instructions = warmup_instructions;
		ooo_cpu[i].simulation_instructions = simulation_instructions;
		ooo_cpu[i].begin_sim_cycle = 0; 
		ooo_cpu[i].begin_sim_instr = warmup_instructions;

		// ROB
		ooo_cpu[i].ROB.cpu = i;

		// BRANCH PREDICTOR
		ooo_cpu[i].initialize_branch_predictor();

		// TLBs
		ooo_cpu[i].ITLB.cpu = i;
		ooo_cpu[i].ITLB.cache_type = IS_ITLB;
		ooo_cpu[i].ITLB.MAX_READ = 1;
		ooo_cpu[i].ITLB.fill_level = FILL_L1;
		ooo_cpu[i].ITLB.extra_interface = &ooo_cpu[i].L1I;

		ooo_cpu[i].DTLB.cpu = i;
		ooo_cpu[i].DTLB.cache_type = IS_DTLB;
		ooo_cpu[i].DTLB.MAX_READ = (2 > MAX_READ_PER_CYCLE) ? MAX_READ_PER_CYCLE : 2;
		//ooo_cpu[i].DTLB.MAX_READ = 2;
		ooo_cpu[i].DTLB.fill_level = FILL_L1;
		ooo_cpu[i].DTLB.extra_interface = &ooo_cpu[i].L1D;

		// LAMP: Connect or bypass the Second-Level TLB (STLB) based on knob_stlb:
		// - knob_stlb == 1 (B1 / L1): L1 ITLB and DTLB miss into STLB; STLB misses trigger PTW/LAMP
		// - knob_stlb == 0 (B0 / L0): L1 ITLB and DTLB bypass STLB; L1 TLB misses directly trigger PTW/LAMP
		if (knob_stlb) {
			ooo_cpu[i].ITLB.lower_level = &ooo_cpu[i].STLB;
			ooo_cpu[i].DTLB.lower_level = &ooo_cpu[i].STLB;
			ooo_cpu[i].STLB.upper_level_icache[i] = &ooo_cpu[i].ITLB;
			ooo_cpu[i].STLB.upper_level_dcache[i] = &ooo_cpu[i].DTLB;
		} else {
			ooo_cpu[i].ITLB.lower_level = NULL;
			ooo_cpu[i].DTLB.lower_level = NULL;
			ooo_cpu[i].STLB.upper_level_icache[i] = NULL;
			ooo_cpu[i].STLB.upper_level_dcache[i] = NULL;
		}

		ooo_cpu[i].STLB.cpu = i;
		ooo_cpu[i].STLB.cache_type = IS_STLB;
		ooo_cpu[i].STLB.MAX_READ = 1;
		ooo_cpu[i].STLB.fill_level = FILL_L2;
		if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			ooo_cpu[i].STLB.decoupled_stlb.init(g_decoupled_stlb_cfg);
			if (g_decoupled_latency_override || DEFAULT_DECOUPLED_STLB_LATENCY != STLB_LATENCY) {
				ooo_cpu[i].STLB.LATENCY = g_decoupled_stlb_cfg.lookup_latency;
			}
		}
		if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
			ooo_cpu[i].STLB.seznec_stlb.init(g_seznec_stlb_cfg);
			if (g_seznec_latency_override || DEFAULT_SEZNEC_STLB_LATENCY != STLB_LATENCY) {
				ooo_cpu[i].STLB.LATENCY = g_seznec_stlb_cfg.lookup_latency;
			}
		}
		ooo_cpu[i].STLB.init_stlb_pollution();
		ooo_cpu[i].STLB.stlb_prefetcher_initialize();

		// PRIVATE CACHE
		ooo_cpu[i].L1I.cpu = i;
		ooo_cpu[i].L1I.cache_type = IS_L1I;
		//ooo_cpu[i].L1I.MAX_READ = (FETCH_WIDTH > MAX_READ_PER_CYCLE) ? MAX_READ_PER_CYCLE : FETCH_WIDTH;
		ooo_cpu[i].L1I.MAX_READ = 2;
		ooo_cpu[i].L1I.fill_level = FILL_L1;
		ooo_cpu[i].L1I.lower_level = &ooo_cpu[i].L2C; 
		ooo_cpu[i].l1i_prefetcher_initialize();
		ooo_cpu[i].L1I.l1i_prefetcher_cache_operate = cpu_l1i_prefetcher_cache_operate;
		ooo_cpu[i].L1I.l1i_prefetcher_cache_fill = cpu_l1i_prefetcher_cache_fill;

		ooo_cpu[i].L1D.cpu = i;
		ooo_cpu[i].L1D.cache_type = IS_L1D;
		ooo_cpu[i].L1D.MAX_READ = (2 > MAX_READ_PER_CYCLE) ? MAX_READ_PER_CYCLE : 2;
		ooo_cpu[i].L1D.fill_level = FILL_L1;
		ooo_cpu[i].L1D.lower_level = &ooo_cpu[i].L2C; 
		ooo_cpu[i].L1D.l1d_prefetcher_initialize();

		ooo_cpu[i].L2C.cpu = i;
		ooo_cpu[i].L2C.cache_type = IS_L2C;
		ooo_cpu[i].L2C.fill_level = FILL_L2;
		ooo_cpu[i].L2C.upper_level_icache[i] = &ooo_cpu[i].L1I;
		ooo_cpu[i].L2C.upper_level_dcache[i] = &ooo_cpu[i].L1D;
		ooo_cpu[i].L2C.lower_level = &uncore.LLC;
		ooo_cpu[i].L2C.l2c_prefetcher_initialize();

		// SHARED CACHE
		uncore.LLC.cache_type = IS_LLC;
		uncore.LLC.fill_level = FILL_LLC;
		uncore.LLC.MAX_READ = NUM_CPUS;
		uncore.LLC.upper_level_icache[i] = &ooo_cpu[i].L2C;
		uncore.LLC.upper_level_dcache[i] = &ooo_cpu[i].L2C;
		uncore.LLC.lower_level = &uncore.DRAM;

		// OFF-CHIP DRAM
		uncore.DRAM.fill_level = FILL_DRAM;
		uncore.DRAM.upper_level_icache[i] = &uncore.LLC;
		uncore.DRAM.upper_level_dcache[i] = &uncore.LLC;
		for (uint32_t i=0; i<DRAM_CHANNELS; i++) {
			uncore.DRAM.RQ[i].is_RQ = 1;
			uncore.DRAM.WQ[i].is_WQ = 1;
		}

		warmup_complete[i] = 0;
		//all_warmup_complete = NUM_CPUS;
		simulation_complete[i] = 0;
		current_core_cycle[i] = 0;
		stall_cycle[i] = 0;

		previous_ppage = 0;
		num_adjacent_page = 0;
		num_cl[i] = 0;
		allocated_pages = 0;
		num_page[i] = 0;
		minor_fault[i] = 0;
		major_fault[i] = 0;
	}

	uncore.LLC.llc_initialize_replacement();
	uncore.LLC.llc_prefetcher_initialize();

	// simulation entry point
	start_time = time(NULL);
	uint8_t run_simulation = 1;
	while (run_simulation) {

		uint64_t elapsed_second = (uint64_t)(time(NULL) - start_time),
			 elapsed_minute = elapsed_second / 60,
			 elapsed_hour = elapsed_minute / 60;
		elapsed_minute -= elapsed_hour*60;
		elapsed_second -= (elapsed_hour*3600 + elapsed_minute*60);

		for (int i=0; i<NUM_CPUS; i++) {
			// proceed one cycle
			current_core_cycle[i]++;

			if (knob_realistic_ptw) {
				lamp_system.operate_ptw(i);
			}

			// -----------------------------------------------------------------
			// ROB-Head Stall Attribution Sampling (Every Core Cycle)
			// -----------------------------------------------------------------
			// Analyzes the instruction at the head of the ROB. If uncompleted and
			// waiting on memory, classifies whether it is waiting strictly for:
			// 1. Translation only (waiting_trans && !waiting_data)
			// 2. Demand data only (!waiting_trans && waiting_data)
			// 3. Both translation and data (waiting_trans && waiting_data)
			// Mutually exclusive accounting avoids overlapping double attribution.
			if (ooo_cpu[i].ROB.occupancy > 0) {
				uint32_t head = ooo_cpu[i].ROB.head;
				if (ooo_cpu[i].ROB.entry[head].executed != COMPLETED) {
					bool waiting_trans = false;
					bool waiting_data = false;
					if (ooo_cpu[i].ROB.entry[head].is_memory) {
						// Check load queue dependencies
						for (uint32_t s = 0; s < NUM_INSTR_SOURCES; s++) {
							uint32_t lq_idx = ooo_cpu[i].ROB.entry[head].lq_index[s];
							if (lq_idx < LQ_SIZE && ooo_cpu[i].LQ.entry[lq_idx].virtual_address != 0) {
								if (ooo_cpu[i].LQ.entry[lq_idx].translated != COMPLETED) {
									waiting_trans = true;
								} else if (ooo_cpu[i].LQ.entry[lq_idx].fetched != COMPLETED) {
									waiting_data = true;
								}
							}
						}
						// Check store queue dependencies
						for (uint32_t d = 0; d < MAX_INSTR_DESTINATIONS; d++) {
							uint32_t sq_idx = ooo_cpu[i].ROB.entry[head].sq_index[d];
							if (sq_idx < SQ_SIZE && ooo_cpu[i].SQ.entry[sq_idx].virtual_address != 0) {
								if (ooo_cpu[i].SQ.entry[sq_idx].translated != COMPLETED) {
									waiting_trans = true;
								} else if (ooo_cpu[i].SQ.entry[sq_idx].fetched != COMPLETED) {
									waiting_data = true;
								}
							}
						}
					}
					lamp_system.record_rob_head_stall(i, waiting_trans, waiting_data);
				}
			}

			// -----------------------------------------------------------------
			// Frontend Starvation & Fetch Stall Sampling
			// -----------------------------------------------------------------
			// Tracks cycles where:
			// - IFETCH_BUFFER is empty (frontend starvation)
			// - Oldest fetch entry is blocked on ITLB translation
			// - Oldest fetch entry is blocked on L1-I cache fill
			bool ifetch_empty = (ooo_cpu[i].IFETCH_BUFFER.occupancy == 0);
			bool ifetch_itlb_wait = false;
			bool ifetch_l1i_wait = false;
			if (!ifetch_empty) {
				uint32_t if_head = ooo_cpu[i].IFETCH_BUFFER.head;
				if (ooo_cpu[i].IFETCH_BUFFER.entry[if_head].translated != COMPLETED)
					ifetch_itlb_wait = true;
				else if (ooo_cpu[i].IFETCH_BUFFER.entry[if_head].fetched != COMPLETED)
					ifetch_l1i_wait = true;
			}
			lamp_system.record_frontend_starvation(i, ifetch_empty, ifetch_itlb_wait, ifetch_l1i_wait);

			// -----------------------------------------------------------------
			// Resource Occupancy Sampling
			// -----------------------------------------------------------------
			// Samples active PTW walker count (1 if core is stalled on walk, else 0),
			// L2 MSHR occupancy, and LLC MSHR occupancy.
			uint32_t ptw_occ = knob_realistic_ptw ? lamp_system.get_active_trans_count(i) : ((stall_cycle[i] > current_core_cycle[i]) ? 1 : 0);
			lamp_system.record_occupancy(i, ooo_cpu[i].L2C.MSHR.occupancy, uncore.LLC.MSHR.occupancy, ptw_occ);

			//cout << "Trying to process instr_id: " << ooo_cpu[i].instr_unique_id << " fetch_stall: " << +ooo_cpu[i].fetch_stall;
			//cout << " stall_cycle: " << stall_cycle[i] << " current: " << current_core_cycle[i] << endl;

			// core might be stalled due to page fault or branch misprediction
			if (stall_cycle[i] <= current_core_cycle[i]) {

				// retire
				if ((ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].executed == COMPLETED) && (ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].event_cycle <= current_core_cycle[i]))
					ooo_cpu[i].retire_rob();

				// complete 
				ooo_cpu[i].update_rob();

				// schedule
				uint32_t schedule_index = ooo_cpu[i].ROB.next_schedule;
				if ((ooo_cpu[i].ROB.entry[schedule_index].scheduled == 0) && (ooo_cpu[i].ROB.entry[schedule_index].event_cycle <= current_core_cycle[i]))
					ooo_cpu[i].schedule_instruction();
				// execute
				ooo_cpu[i].execute_instruction();

				ooo_cpu[i].update_rob();

				// memory operation
				ooo_cpu[i].schedule_memory_instruction();
				ooo_cpu[i].execute_memory_instruction();

				ooo_cpu[i].update_rob();

				// decode
				if(ooo_cpu[i].DECODE_BUFFER.occupancy > 0)
				{
					ooo_cpu[i].decode_and_dispatch();
				}

				// fetch
				ooo_cpu[i].fetch_instruction();

				// read from trace
				if ((ooo_cpu[i].IFETCH_BUFFER.occupancy < ooo_cpu[i].IFETCH_BUFFER.SIZE) && (ooo_cpu[i].fetch_stall == 0))
				{
					ooo_cpu[i].read_from_trace();
				}
			}

			// heartbeat information
			if (show_heartbeat && (ooo_cpu[i].num_retired >= ooo_cpu[i].next_print_instruction)) {
				float cumulative_ipc;
				if (warmup_complete[i])
					cumulative_ipc = (1.0*(ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr)) / (current_core_cycle[i] - ooo_cpu[i].begin_sim_cycle);
				else
					cumulative_ipc = (1.0*ooo_cpu[i].num_retired) / current_core_cycle[i];
				float heartbeat_ipc = (1.0*ooo_cpu[i].num_retired - ooo_cpu[i].last_sim_instr) / (current_core_cycle[i] - ooo_cpu[i].last_sim_cycle);

				cout << "Heartbeat CPU " << i << " instructions: " << ooo_cpu[i].num_retired << " cycles: " << current_core_cycle[i];
				cout << " heartbeat IPC: " << heartbeat_ipc << " cumulative IPC: " << cumulative_ipc; 
				cout << " (Simulation time: " << elapsed_hour << " hr " << elapsed_minute << " min " << elapsed_second << " sec) " << endl;
				ooo_cpu[i].next_print_instruction += STAT_PRINTING_PERIOD;

				ooo_cpu[i].last_sim_instr = ooo_cpu[i].num_retired;
				ooo_cpu[i].last_sim_cycle = current_core_cycle[i];
			}

			// check for deadlock
			if (ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].ip && (ooo_cpu[i].ROB.entry[ooo_cpu[i].ROB.head].event_cycle + DEADLOCK_CYCLE) <= current_core_cycle[i])
				print_deadlock(i);

			// check for warmup
			// warmup complete
			if ((warmup_complete[i] == 0) && (ooo_cpu[i].num_retired > warmup_instructions)) {
				warmup_complete[i] = 1;
				all_warmup_complete++;
			}
			if (all_warmup_complete == NUM_CPUS) { // this part is called only once when all cores are warmed up
				all_warmup_complete++;
				finish_warmup();
			}

			/*
			   if (all_warmup_complete == 0) { 
			   all_warmup_complete = 1;
			   finish_warmup();
			   }
			   if (ooo_cpu[1].num_retired > 0)
			   warmup_complete[1] = 1;
			   */

			// simulation complete
			if ((all_warmup_complete > NUM_CPUS) && (simulation_complete[i] == 0) && (ooo_cpu[i].num_retired >= (ooo_cpu[i].begin_sim_instr + ooo_cpu[i].simulation_instructions))) {
				simulation_complete[i] = 1;
				ooo_cpu[i].finish_sim_instr = ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr;
				ooo_cpu[i].finish_sim_cycle = current_core_cycle[i] - ooo_cpu[i].begin_sim_cycle;

				cout << "Finished CPU " << i << " instructions: " << ooo_cpu[i].finish_sim_instr << " cycles: " << ooo_cpu[i].finish_sim_cycle;
				cout << " cumulative IPC: " << ((float) ooo_cpu[i].finish_sim_instr / ooo_cpu[i].finish_sim_cycle);
				cout << " (Simulation time: " << elapsed_hour << " hr " << elapsed_minute << " min " << elapsed_second << " sec) " << endl;

				record_roi_stats(i, &ooo_cpu[i].ITLB);
				record_roi_stats(i, &ooo_cpu[i].DTLB);
				record_roi_stats(i, &ooo_cpu[i].L1D);
				record_roi_stats(i, &ooo_cpu[i].L1I);
				record_roi_stats(i, &ooo_cpu[i].L2C);
				record_roi_stats(i, &ooo_cpu[i].STLB);
				record_roi_stats(i, &uncore.LLC);

				all_simulation_complete++;
			}

			if (all_simulation_complete == NUM_CPUS)
				run_simulation = 0;
		}

		// TODO: should it be backward?
		uncore.DRAM.operate();
		uncore.LLC.operate();
	}

	uint64_t elapsed_second = (uint64_t)(time(NULL) - start_time),
		 elapsed_minute = elapsed_second / 60,
		 elapsed_hour = elapsed_minute / 60;
	elapsed_minute -= elapsed_hour*60;
	elapsed_second -= (elapsed_hour*3600 + elapsed_minute*60);

	cout << endl << "ChampSim completed all CPUs" << endl;
	for (uint32_t i = 0; i < NUM_CPUS; i++) {
		ooo_cpu[i].STLB.record_residual_stats();
	}
	if (knob_flush_on_end) {
		for (uint32_t i = 0; i < NUM_CPUS; i++) {
			ooo_cpu[i].L1D.flush_stat_counters();
			ooo_cpu[i].L1I.flush_stat_counters();
			ooo_cpu[i].L2C.flush_stat_counters();
			ooo_cpu[i].ITLB.flush_stat_counters();
			ooo_cpu[i].DTLB.flush_stat_counters();
			ooo_cpu[i].STLB.flush_stat_counters();
		}
		uncore.LLC.flush_stat_counters();
	}
	if (NUM_CPUS > 1) {
		cout << endl << "Total Simulation Statistics (not including warmup)" << endl;
		for (uint32_t i=0; i<NUM_CPUS; i++) {
			cout << endl << "CPU " << i << " cumulative IPC: " << (float) (ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr) / (current_core_cycle[i] - ooo_cpu[i].begin_sim_cycle); 
			cout << " instructions: " << ooo_cpu[i].num_retired - ooo_cpu[i].begin_sim_instr << " cycles: " << current_core_cycle[i] - ooo_cpu[i].begin_sim_cycle << endl;
#ifndef CRC2_COMPILE
			print_sim_stats(i, &ooo_cpu[i].L1D);
			print_sim_stats(i, &ooo_cpu[i].L1I);
			print_sim_stats(i, &ooo_cpu[i].L2C);
			print_sim_stats(i, &ooo_cpu[i].STLB);
			ooo_cpu[i].l1i_prefetcher_final_stats();
			ooo_cpu[i].L1D.l1d_prefetcher_final_stats();
			ooo_cpu[i].L2C.l2c_prefetcher_final_stats();
			ooo_cpu[i].STLB.stlb_prefetcher_final_stats(ooo_cpu[i].STLB.pf_total_pq, ooo_cpu[i].STLB.pf_hits_pq, ooo_cpu[i].STLB.pf_misses_pq, ooo_cpu[i].STLB.pf_swap, ooo_cpu[i].STLB.pf_dupli, ooo_cpu[i].STLB.pf_free, ooo_cpu[i].STLB.pf_real, ooo_cpu[i].STLB.mmu_cache_demand_hits, ooo_cpu[i].STLB.mmu_cache_prefetch_hits, ooo_cpu[i].STLB.rfhits, ooo_cpu[i].STLB.free_hits, ooo_cpu[i].STLB.pagetable_mr_hit_ratio, ooo_cpu[i].STLB.stlb_misses);
#endif
			print_sim_stats(i, &uncore.LLC);
		}
		uncore.LLC.llc_prefetcher_final_stats();
	}

	cout << endl << "Region of Interest Statistics" << endl;
	for (uint32_t i=0; i<NUM_CPUS; i++) {
		cout << endl << "CPU " << i << " cumulative IPC: " << ((float) ooo_cpu[i].finish_sim_instr / ooo_cpu[i].finish_sim_cycle); 
		cout << " instructions: " << ooo_cpu[i].finish_sim_instr << " cycles: " << ooo_cpu[i].finish_sim_cycle << endl;
#ifndef CRC2_COMPILE
		print_roi_stats(i, &ooo_cpu[i].L1D);
		print_roi_stats(i, &ooo_cpu[i].L1I);
		print_roi_stats(i, &ooo_cpu[i].L2C);
		print_roi_stats(i, &ooo_cpu[i].ITLB);
		print_roi_stats(i, &ooo_cpu[i].DTLB);
		print_roi_stats(i, &ooo_cpu[i].STLB);
#endif
		print_roi_stats(i, &uncore.LLC);
		cout << "Major fault: " << major_fault[i] << " Minor fault: " << minor_fault[i] << endl;
		// LAMP: Print comprehensive ROI report for this core (LAMP stats when knob_lamp=1, Baseline Core stats when knob_lamp=0)
		lamp_system.print_stats(cout, i);
	}

	for (uint32_t i=0; i<NUM_CPUS; i++) {
		ooo_cpu[i].l1i_prefetcher_final_stats();
		ooo_cpu[i].L1D.l1d_prefetcher_final_stats();
		ooo_cpu[i].L2C.l2c_prefetcher_final_stats();
		ooo_cpu[i].STLB.stlb_prefetcher_final_stats(ooo_cpu[i].STLB.pf_total_pq, ooo_cpu[i].STLB.pf_hits_pq, ooo_cpu[i].STLB.pf_misses_pq, ooo_cpu[i].STLB.pf_swap, ooo_cpu[i].STLB.pf_dupli, ooo_cpu[i].STLB.pf_free, ooo_cpu[i].STLB.pf_real, ooo_cpu[i].STLB.mmu_cache_demand_hits, ooo_cpu[i].STLB.mmu_cache_prefetch_hits, ooo_cpu[i].STLB.rfhits, ooo_cpu[i].STLB.free_hits, ooo_cpu[i].STLB.pagetable_mr_hit_ratio, ooo_cpu[i].STLB.stlb_misses);
	}

	uncore.LLC.llc_prefetcher_final_stats();

#ifndef CRC2_COMPILE
	uncore.LLC.llc_replacement_final_stats();
	print_dram_stats();
	print_branch_stats();
#endif
	write_csv_stats();
	stlb_miss_analyzer.print_report(cout);

	return 0;
}
