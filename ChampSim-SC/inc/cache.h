#ifndef CACHE_H
#define CACHE_H

#include "memory_class.h"
#include "lamp.h"
#include "decoupled_stlb.h"
#include "seznec_decoupled_stlb.h"
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <iterator>

class UNCORE;
extern UNCORE uncore;

// PAGE
extern uint32_t PAGE_TABLE_LATENCY, SWAP_LATENCY;

enum STLB_BLOCK_MODE { STLB_BLOCK_ANALYSIS, STLB_BLOCK_DETAIL, STLB_BLOCK_SPARSITY, STLB_BLOCK_DECOUPLED, STLB_BLOCK_SEZNEC };
#define DEFAULT_STLB_BLOCK_MODE STLB_BLOCK_ANALYSIS
// Replacement policy for non-decoupled STLB designs (analysis/baseline/P2TLB,
// detail, sparsity, and shadow STLBs). Patched by configure_binary.py and
// overridable at runtime via --stlb_repl and --stlb_rrip_bits.
enum STLB_REPL_POLICY { STLB_REPL_LRU = 0, STLB_REPL_RRIP = 1 };
#define DEFAULT_STLB_REPL_POLICY STLB_REPL_LRU
#define DEFAULT_STLB_RRIP_BITS 2
// Compile-time defaults for SAFAR Decoupled Variable-Width Sectored STLB
// (patched by configure_binary.py and overridable at runtime via CLI flags).
#define DEFAULT_DECOUPLED_STLB 0
#define DEFAULT_DECOUPLED_SETS 128
#define DEFAULT_DECOUPLED_TAG_WAYS 6
#define DEFAULT_DECOUPLED_DATA_WAYS 12
#define DEFAULT_DECOUPLED_SECTOR_WIDTH 4
#define DEFAULT_DECOUPLED_INIT_WIDTH 2
#define DEFAULT_DECOUPLED_STLB_LATENCY STLB_LATENCY
#define DEFAULT_DECOUPLED_PTE_REPL "LRU"
#define DEFAULT_DECOUPLED_SECTOR_REPL "SECTOR_LRU"
#define DEFAULT_DECOUPLED_RRIP_BITS 2
#define DEFAULT_DECOUPLED_SPEC_RECENCY "BELOW_DEMAND"
#define DEFAULT_DECOUPLED_REVERSE_MAP "bitmap_scan"
// Compile-time defaults for Seznec (N, P)-Decoupled Sectored STLB (ISCA 1994)
// (patched by configure_binary.py and overridable at runtime via CLI flags).
#define DEFAULT_SEZNEC_STLB 0
#define DEFAULT_SEZNEC_SETS 128
#define DEFAULT_SEZNEC_TAG_WAYS 6
#define DEFAULT_SEZNEC_DATA_WAYS_PER_OFFSET 3
#define DEFAULT_SEZNEC_SECTOR_WIDTH 4
#define DEFAULT_SEZNEC_INIT_WIDTH 1
#define DEFAULT_SEZNEC_STLB_LATENCY STLB_LATENCY
#define DEFAULT_SEZNEC_TAG_REPL "LRU"
#define DEFAULT_SEZNEC_DATA_REPL "LRU"
#define DEFAULT_SEZNEC_RRIP_BITS 2
#define DEFAULT_SEZNEC_SPEC_RECENCY "BELOW_DEMAND"
enum PTW_BOUND_MODE { PTW_BOUND_NONE = 0, PTW_BOUND_DRAM = 1, PTW_BOUND_LLC = 2, PTW_BOUND_ALL = 3 };
enum PTW_LATENCY_MODE { PTW_LATENCY_NONE, PTW_LATENCY_STLB, PTW_LATENCY_L2, PTW_LATENCY_L2_LLC };
#define DEFAULT_PTW_BOUND_MODE PTW_BOUND_NONE
#define DEFAULT_PTW_LATENCY_MODE PTW_LATENCY_L2
#define TRAFFIC_ONLY_PACKETS 0
#define STLB_ORACLE 0
#define FLUSH_ON_END 1
#define DEFAULT_LAMP 0 // Compile-time default for knob_lamp (0 = LAMP disabled, 1 = LAMP enabled; patched by configure_binary.py)
#define DEFAULT_STLB 1 // Compile-time default for knob_stlb (1 = STLB enabled, 0 = STLB disabled; patched by configure_binary.py)
#define DEFAULT_REALISTIC_PTW 0 // Compile-time default for knob_realistic_ptw (0 = lookup PTW, 1 = realistic queue-based PTW; patched by configure_binary.py)
extern STLB_BLOCK_MODE stlb_block_mode;
extern STLB_REPL_POLICY stlb_repl_policy;
extern uint32_t stlb_rrip_bits;
extern PTW_BOUND_MODE ptw_bound_mode;

// Derived SRRIP saturation bounds for non-decoupled STLB designs (1..7 bits).
inline uint8_t stlb_rrip_max() {
    const uint32_t bits = (stlb_rrip_bits >= 1u && stlb_rrip_bits <= 7u) ? stlb_rrip_bits : 2u;
    return static_cast<uint8_t>((1u << bits) - 1u);
}
inline uint8_t stlb_rrip_insert_long() {
    const uint8_t rmax = stlb_rrip_max();
    return (rmax > 0u) ? static_cast<uint8_t>(rmax - 1u) : 0u;
}
extern PTW_LATENCY_MODE ptw_latency_mode;
extern uint8_t knob_traffic_only_packets;
extern uint8_t knob_stlb_oracle;
bool lookup_allocated_pte(uint32_t cpu, uint64_t vpn, uint64_t *ppn);
uint64_t allocate_or_lookup_pte_oracle(uint32_t cpu, uint64_t va, uint64_t unique_vpage);

inline std::string get_packet_type_name(const PACKET &p) {
    if (p.trans_sub_type == TRANS_SUBTYPE_PTW) return "PTW";
    if (p.trans_sub_type == TRANS_SUBTYPE_LAMP) return "LAMP";
    if (p.is_ptw) return "PTW";
    if (p.is_lamp) return "LAMP";
    switch (p.type) {
        case LOAD: return "LOAD";
        case RFO: return "RFO";
        case PREFETCH: return "PREFETCH";
        case WRITEBACK: return "WRITEBACK";
        case TRANSLATION: return "TRANSLATION";
        default: return "LOAD";
    }
}

inline std::string get_cache_name(const std::string &name, uint8_t cache_type, uint32_t cpu) {
    if (cache_type == 6) return "LLC"; // IS_LLC = 6
    return "cpu" + std::to_string(cpu) + "_" + name;
}

inline void print_cache_activity(uint64_t cycle, uint64_t curr_cycle, const std::string &cache_name,
                                 const std::string &event, int miss, uint32_t mshr_occ, uint32_t queue_occ,
                                 uint64_t addr, uint64_t vaddr, uint64_t instrid, const std::string &packet_type)
{
    std::cout << cycle << ", "
              << curr_cycle << ", "
              << cache_name << ", "
              << event << ", "
              << miss << ", "
              << mshr_occ << ", "
              << queue_occ << ", 0x"
              << std::hex << addr << ", 0x"
              << vaddr << std::dec << ", "
              << instrid << ", "
              << packet_type << "\n";
}

inline void print_cache_return(uint64_t cycle, uint64_t curr_cycle, const std::string &cache_name,
                               uint64_t addr, uint64_t vaddr, uint64_t instrid, const std::string &packet_type,
                               const std::string &event = "completed")
{
    std::cout << cycle << ", "
              << curr_cycle << ", "
              << cache_name << ", "
              << event << ", 0x"
              << std::hex << addr << ", 0x"
              << vaddr << std::dec << ", "
              << instrid << ", "
              << packet_type << "\n";
}

void dump_all_packet_queues(int signal = 0);

#define P2TLB 0
#define PTW_START_LEVEL 2 // 1: L1D, 2: L2C

// Free Prefetching

// flag for demand page walks
#define ENABLE_FP 0

// flag for prefetch page walks
#define ENABLE_PREF_FP 0

// Lookahead Depth (0:disable)
#define LA_DEPTH 0

// Replacement Policy for Markov's prediction table --> [ 0:LRU, 1:LFU, 2:RANDOM, 3:... ]
#define RP_MP 0

// Number of prediction table entries you randomly select from for eviction in LFU replacement policy for the Markov instruction TLB prefetcher
#define LLIMIT 5

// Number of bits for the confidence counters of the RP_SUC_MP replacement policy
#define CNF_BITS 3

// Number of successors of Markov I-TLB Prefetcher
#define SUCCESSORS 2

// Replacement Policy for the successors of Markov's prediction table --> [ 0:FIFO, 1:RANDOM, 2:CUSTOM, 3:... ]
#define RP_SUC_MP 0

// Number of STLB instruction misses to reset frequency field of Markov Prefetcher used for the LFU policy
#define RESET_FREQ 5000

#define PML4_SET 2
#define PDP_SET 4
#define PD_SET 16

#define PML4_WAY 1
#define PDP_WAY 1
#define PD_WAY 2

// CloudSuite
#define CLOUD_SUITE 0

#define FCTB_SIZE 4

// CACHE TYPE
#define IS_ITLB 0
#define IS_DTLB 1
#define IS_STLB 2
#define IS_L1I  3
#define IS_L1D  4
#define IS_L2C  5
#define IS_LLC  6

// INSTRUCTION TLB
#define ITLB_SET 16
#define ITLB_WAY 8
#define ITLB_RQ_SIZE 16
#define ITLB_WQ_SIZE 16
#define ITLB_PQ_SIZE 0
#define ITLB_MSHR_SIZE 4
#define ITLB_LATENCY 1

// DATA TLB
#define DTLB_SET 16
#define DTLB_WAY 4
#define DTLB_RQ_SIZE 16
#define DTLB_WQ_SIZE 16
#define DTLB_PQ_SIZE 0
#define DTLB_MSHR_SIZE 4
#define DTLB_LATENCY 1

// SECOND LEVEL TLB
#define STLB_SET 256
#define STLB_WAY 6
#define STLB_RQ_SIZE 32
#define STLB_WQ_SIZE 32
#define STLB_PQ_SIZE 64
#define STLB_MSHR_SIZE 4
#define STLB_LATENCY 8
// Number of adjacent page-table entries represented by one detail-mode STLB
// block. Supported values are powers of two so VPN decomposition is cheap.
#define STLB_PTES_PER_BLOCK 1

#include "sector_analysis.h"

// L1 INSTRUCTION CACHE
#define L1I_SET 64
#define L1I_WAY 8
#define L1I_RQ_SIZE 64
#define L1I_WQ_SIZE 64 
#define L1I_PQ_SIZE 32
#define L1I_MSHR_SIZE 8
#define L1I_LATENCY 4

// L1 DATA CACHE
#define L1D_SET 64
#define L1D_WAY 8
#define L1D_RQ_SIZE 64
#define L1D_WQ_SIZE 64 
#define L1D_PQ_SIZE 8
#define L1D_MSHR_SIZE 16 //8 //16
#define L1D_LATENCY 4

// L2 CACHE
#define L2C_SET 1024 //512
#define L2C_WAY 8
#define L2C_RQ_SIZE 32
#define L2C_WQ_SIZE 32
#define L2C_PQ_SIZE 32
#define L2C_MSHR_SIZE 32 //16 //32
#define L2C_LATENCY 8  // 4/5 (L1I or L1D) + 10 = 14/15 cycles

// LAST LEVEL CACHE
#define LLC_SET NUM_CPUS*2048
#define LLC_WAY 16
#define LLC_RQ_SIZE 48//NUM_CPUS*L2C_MSHR_SIZE //48
#define LLC_WQ_SIZE 48//NUM_CPUS*L2C_MSHR_SIZE //48
#define LLC_PQ_SIZE NUM_CPUS*64//1
#define LLC_MSHR_SIZE NUM_CPUS*64//32
#define LLC_LATENCY 10 //10  // 4/5 (L1I or L1D) + 10 + 20 = 34/35 cycles

class CACHE : public MEMORY {
	public:

		CollectStats collect_stats;

		// STLB block entry supporting standard (consecutive) and sparse (footprint-driven) modes
		struct STLB_BLOCK_ENTRY {
			uint64_t tag, pte[STLB_PTES_PER_BLOCK];
			uint64_t demand_id[STLB_PTES_PER_BLOCK];
			// stlb_sparsity: Stores the 3-bit offset (0..7 within 8-PTE PT block) for each sector slot
			uint8_t entry_offset_in_block[STLB_PTES_PER_BLOCK];
			uint32_t lru, rereference_count;
			uint8_t rrpv;
			uint8_t valid_mask, accessed_mask, prefilled_mask, pollution_spec_mask, demand_reused_mask;
			uint8_t non_compulsory_hit_where; // 0 = compulsory or L1D/PWC, 2 = L2C, 3 = LLC, 4 = DRAM
			uint8_t predicted_costly : 1;
			uint8_t prediction_valid : 1;
			uint8_t leaf_source; // 2: L2, 3: LLC, 4: DRAM
			uint64_t ip;
			STLB_BLOCK_ENTRY() : tag(0), lru(0), rereference_count(0), rrpv(3), valid_mask(0), accessed_mask(0), prefilled_mask(0), pollution_spec_mask(0), demand_reused_mask(0), non_compulsory_hit_where(0),
			                     predicted_costly(0), prediction_valid(0), leaf_source(0), ip(0) {
				for (int i = 0; i < STLB_PTES_PER_BLOCK; ++i) {
					pte[i] = 0;
					demand_id[i] = 0;
					entry_offset_in_block[i] = 0;
				}
			}
		};

		// Self-contained shadow STLB supporting runtime-configured 2, 4, or 8 PTEs/block
		// Used in STLB_BLOCK_ANALYSIS mode to evaluate all three block sizes simultaneously
		// at constant total PTE capacity (sets = NUM_SET / ptes_per_block, same NUM_WAY).
		struct ShadowStlbEntry {
			uint64_t tag;
			uint64_t pte[8];
			uint8_t  entry_offset_in_block[8];
			uint32_t lru;
			uint8_t  rrpv;
			uint32_t rereference_count;
			uint8_t  valid_mask;
			uint8_t  accessed_mask;
			uint8_t  prefilled_mask;
			uint8_t  roi_prefilled_mask;
			uint8_t  non_compulsory_hit_where;
			ShadowStlbEntry() : tag(0), lru(0), rrpv(3), rereference_count(0), valid_mask(0), accessed_mask(0), prefilled_mask(0), roi_prefilled_mask(0), non_compulsory_hit_where(0) {
				for (int i = 0; i < 8; ++i) {
					pte[i] = 0;
					entry_offset_in_block[i] = 0;
				}
			}
		};

		struct ShadowStlbBlock {
			uint32_t ptes_per_block = 0;
			uint32_t num_sets = 0;
			uint32_t num_ways = 0;
			std::vector<std::vector<ShadowStlbEntry>> sets;

			uint64_t hits = 0;
			uint64_t misses = 0;
			uint64_t evictions = 0;
			uint64_t footprint[8] = {0};
			uint64_t valid_entries_on_eviction[9] = {0};
			uint64_t valid_footprint_matrix[9][9] = {{0}};
			uint64_t prefilled_ptes_total = 0;
			uint64_t prefilled_ptes_hit = 0;
			uint64_t prefilled_ptes_evicted_unused = 0;
			uint64_t rrc[6] = {0};
			uint64_t non_compulsory_rrc_footprint[3][7][8] = {{{0}}};

			void init(uint32_t base_sets, uint32_t ways, uint32_t ptes);
			void reset_stats();
			bool lookup(uint64_t vpn, bool update_lru = true);
			void fill_if_missing(uint32_t owner_cpu, uint64_t vpn, uint8_t hit_where = 0, uint8_t is_non_compulsory = 0);
			void invalidate(uint64_t vpn);
			void evict(ShadowStlbEntry &entry, bool is_flush = false);
			void flush_all();
		};
		static constexpr uint32_t NUM_SHADOW_STLB_CONFIGS = 3;
		static constexpr uint32_t SHADOW_STLB_PTE_SIZES[3] = {2, 4, 8};
		ShadowStlbBlock shadow_stlb_multi[NUM_SHADOW_STLB_CONFIGS];

		// =====================================================================
		// Unified Cross-Design STLB Pollution Tracker
		// Works identically across ALL STLB architectures in ChampSim-SC:
		//   - Conventional 1-PTE STLB (baseline / no prefetcher / PQ / P2TLB)
		//   - Conventional Fixed-Width Sectored STLB (detail: 1, 2, 4, 8 PTEs)
		//   - Footprint-Driven Sparsity Sectored STLB (sparsity)
		//   - SAFAR Decoupled Variable-Width Sectored STLB (decoupled)
		//
		// Tracks three complementary pillars:
		//   1. Counterfactual Pollution vs. Equal-PTE-Capacity Demand-Only 1-PTE LRU STLB:
		//        induced_pollution_misses (eval MISS while baseline HIT)
		//        saved_misses             (eval HIT  while baseline MISS)
		//        Identity: eval_misses - baseline_misses == induced_pollution_misses - saved_misses
		//   2. Direct Speculative Displacement Filter (Srinath HPCA'07 style):
		//        direct_spec_displacements & direct_pollution_misses
		//   3. Speculative PTE Waste (unused prefetched / prefilled PTEs):
		//        spec_ptes_inserted, spec_ptes_hit, spec_ptes_evicted_unused
		// =====================================================================
		struct StlbPollutionTracker {
			struct RefEntry {
				bool valid = false;
				uint64_t tag = 0;
				uint32_t lru = 0;
			};

			uint32_t ref_num_sets = 0;
			uint32_t ref_num_ways = 0;
			uint32_t ref_set_mask = 0;
			std::vector<std::vector<RefEntry>> ref_sets;

			std::unordered_set<uint64_t> displaced_by_spec_vpns;

			// Normal (demand-side / zero-reuse) pollution tracking state
			uint64_t next_demand_id = 1;
			std::unordered_map<uint64_t, std::vector<uint64_t>> live_victims_by_demand_id;
			std::unordered_map<uint64_t, uint64_t>              live_evictor_by_victim;
			std::unordered_map<uint64_t, uint32_t>              live_victim_misses_by_id;
			std::unordered_set<uint64_t>                        displaced_by_dead_vpns;

			// Pillar 3: Counterfactual pollution vs equal-PTE-capacity demand-only LRU STLB
			uint64_t demand_accesses = 0;
			uint64_t eval_hits = 0;
			uint64_t eval_misses = 0;
			uint64_t baseline_hits = 0;
			uint64_t baseline_misses = 0;
			uint64_t induced_pollution_misses = 0;
			uint64_t saved_misses = 0;

			// Pillar 1: Direct speculative displacement filter
			uint64_t direct_spec_displacements = 0;
			uint64_t direct_pollution_misses = 0;

			// Pillar 2: Speculative PTE waste
			uint64_t spec_ptes_inserted = 0;
			uint64_t spec_ptes_hit = 0;
			uint64_t spec_ptes_evicted_unused = 0;

			// Pillar 4: Normal (dead-on-arrival demand) pollution — works on baseline & all designs
			uint64_t demand_ptes_evicted = 0;
			uint64_t dead_demand_evictions = 0;
			uint64_t dead_entry_displacements = 0;
			uint64_t dead_entry_pollution_misses = 0;

			void init(uint32_t sets, uint32_t ways);
			void reset_stats();
			void on_demand_access(uint64_t vpn_key, bool eval_hit);
			void on_demand_fill(uint64_t vpn_key);
			void on_invalidate(uint64_t vpn_key);
			void record_direct_spec_displacement(uint64_t victim_vpn_key);
			void clear_displaced(uint64_t vpn_key);
			void record_spec_pte_inserted(uint64_t n = 1);
			void record_spec_pte_hit(uint64_t n = 1);
			void record_spec_pte_evicted_unused(uint64_t n = 1);
			uint64_t on_demand_pte_installed(const std::vector<uint64_t> &evicted_victim_vpns);
			void on_demand_pte_reused(uint64_t demand_id);
			void on_demand_pte_evicted(uint64_t demand_id, bool was_reused);
			void on_demand_pte_invalidated(uint64_t demand_id);
			void sync_from_decoupled(const safar::DecoupledSTLBStats &ds);
			void sync_from_seznec(const seznec::SeznecSTLBStats &ss);

		private:
			inline uint32_t ref_set_index(uint64_t key) const {
				return static_cast<uint32_t>(key & ref_set_mask);
			}
			bool ref_lookup_and_touch(uint64_t key);
			void ref_insert(uint64_t key);
		};
		StlbPollutionTracker stlb_pollution;
		void init_stlb_pollution();

		// SAFAR Decoupled Variable-Width Sectored STLB (active when stlb_block_mode == STLB_BLOCK_DECOUPLED).
		safar::DecoupledSTLB decoupled_stlb;
		// Seznec (N, P)-Decoupled Sectored STLB (active when stlb_block_mode == STLB_BLOCK_SEZNEC).
		seznec::SeznecDecoupledSTLB seznec_stlb;
		void extract_stlb_vpn_and_asid(const PACKET *packet, uint64_t &vpn, uint16_t &asid) const;
		uint32_t cpu;
		const string NAME;
		const uint32_t NUM_SET, NUM_WAY, NUM_LINE, WQ_SIZE, RQ_SIZE, PQ_SIZE, MSHR_SIZE;
		uint32_t LATENCY;
		BLOCK **block;
		STLB_BLOCK_ENTRY **stlb_block;
		uint64_t stlb_block_hits, stlb_block_misses;
		uint64_t stlb_block_footprint[STLB_PTES_PER_BLOCK], stlb_block_evictions;
		uint64_t stlb_valid_entries_on_eviction[STLB_PTES_PER_BLOCK + 1];
		uint64_t stlb_valid_footprint_matrix[STLB_PTES_PER_BLOCK + 1][STLB_PTES_PER_BLOCK + 1]; // [valid][footprint] (footprint: 0..4)
		// Sparsity mode histograms: PTE offsets inserted (0..7) and hit_where filter source (0=PWC, 1=L1D, 2=L2C, 3=LLC, 4=DRAM)
		uint64_t stlb_sparsity_cross_subblock_count;
		uint64_t stlb_sparsity_hit_where[5];
		uint64_t stlb_sparsity_existing_way_count;
		uint64_t stlb_sparsity_invalid_way_count;
		uint64_t stlb_sparsity_lru_way_count;
		uint64_t stlb_sparsity_random_pte_evictions;
		uint64_t stlb_sparsity_prefilled_ptes_total;
		uint64_t stlb_sparsity_prefilled_ptes_hit;
		uint64_t stlb_prefilled_ptes_total;
		uint64_t stlb_prefilled_ptes_hit;
		uint64_t shadow_stlb_prefilled_ptes_total;
		uint64_t shadow_stlb_prefilled_ptes_hit;
		std::unordered_set<uint64_t> vpn_history;
		uint64_t stlb_compulsory_misses;
		uint64_t stlb_non_compulsory_misses;
		uint64_t stlb_non_compulsory_leaf_l2_hits;
		uint64_t stlb_non_compulsory_leaf_llc_hits;
		uint64_t stlb_non_compulsory_leaf_dram_hits;
		uint64_t stlb_non_compulsory_tracked;
		uint64_t stlb_non_compulsory_tracked_dram_bound;
		uint64_t stlb_non_compulsory_tracked_llc_bound;
		uint64_t total_ptw_cycles;
		uint64_t total_ptw_count;
		// [bound: 0=L2, 1=LLC, 2=DRAM][rrc: 0=rrc0, 1..6=rrc1..32+][footprint - 1: 0..STLB_PTES_PER_BLOCK-1]
		uint64_t stlb_non_compulsory_rrc_footprint[3][7][STLB_PTES_PER_BLOCK];
		SectorTracker sector_tracker;
		uint64_t translation_valid_entries_on_eviction[9];
		uint64_t translation_valid_footprint_matrix[9][9]; // [valid][footprint] (footprint: 0..8)
		uint64_t valid_count_zero_events; // Evicted leaf-PTE blocks where translation_entries > 0 but valid_count == 0
		// Histograms are indexed by footprint - 1. Cache lines contain eight
		// independently tracked 8-byte entries.
		uint64_t footprint[4][8], footprint_evictions[4];
		// Re-reference counts are bucketed at 1, 2, 4, 8, 16, and 32+.
		uint64_t rrc[6], translation_rrc_footprint[6][8];
		uint64_t shadow_stlb_rrc[6];
		int fill_level;
		uint32_t MAX_READ, MAX_FILL;
		uint32_t reads_available_this_cycle;
		uint8_t cache_type;

		uint64_t fctb[FCTB_SIZE][4];

		uint64_t timer;

		int selector;

		map<uint64_t, uint64_t> code_footprint;
		map<uint64_t, uint64_t>::iterator it;

		// prefetch stats
		uint64_t pf_requested,
			 pf_issued,
			 pf_useful,
			 pf_useless,
			 pf_fill,
			 pf_hits_pq,
			 pf_misses_pq,
			 pf_swap,
			 pf_dupli,
			 pf_free,
			 pf_real,
			 previous_iva,
			 previous_ip,
			 fctb_hits,
			 fctb_misses, 
			 hit_prefetches_lad,
			 issued_prefetches_lad,
			 pf_total_pq,
			 morrigan_filter_hits,
			 irip_hits,
			 sdp_hits,
			 bpbp[5]; // 0: # instruction prefetches 1: portion of instruction prefetches that are in the same page 2: portion of beyond page boundaries instruction prefetches 3: beyond page boundaries prefetches that hit in the TLB hierarchy 4: beyond page boundaries prefetches that miss in the TLB

		// queues
		PACKET_QUEUE WQ{NAME + "_WQ", WQ_SIZE}, // write queue
			     RQ{NAME + "_RQ", RQ_SIZE}, // read queue
			     PQ{NAME + "_PQ", PQ_SIZE}, // prefetch queue
			     MSHR{NAME + "_MSHR", MSHR_SIZE}, // MSHR
			     PROCESSED{NAME + "_PROCESSED", ROB_SIZE}; // processed queue

		uint64_t sim_access[NUM_CPUS][NUM_TYPES],
		sim_hit[NUM_CPUS][NUM_TYPES],
		sim_miss[NUM_CPUS][NUM_TYPES],
		roi_access[NUM_CPUS][NUM_TYPES],
		roi_hit[NUM_CPUS][NUM_TYPES],
		roi_miss[NUM_CPUS][NUM_TYPES];

		// TRANSLATION sub-type breakdown (index: TRANS_SUBTYPE_PTW / TRANS_SUBTYPE_LAMP).
		// The totals of these equal the TRANSLATION bucket of sim_access/sim_hit/sim_miss.
		uint64_t sim_trans_access[NUM_CPUS][NUM_TRANS_SUBTYPES],
		sim_trans_hit[NUM_CPUS][NUM_TRANS_SUBTYPES],
		sim_trans_miss[NUM_CPUS][NUM_TRANS_SUBTYPES],
		roi_trans_access[NUM_CPUS][NUM_TRANS_SUBTYPES],
		roi_trans_hit[NUM_CPUS][NUM_TRANS_SUBTYPES],
		roi_trans_miss[NUM_CPUS][NUM_TRANS_SUBTYPES];

		// Stats bucket for a packet: realistic-mode translation packets (PTW / LAMP) are
		// LOAD packets for the hierarchy but are reported under TRANSLATION.
		inline uint32_t stat_type(const PACKET &p) const {
			return p.trans_sub_type ? TRANSLATION : p.type;
		}
		// Records one translation access (with sub-type) into all TRANSLATION counters.
		inline void record_translation_stat(uint32_t c, uint8_t sub_type, bool is_hit) {
			if (sub_type >= NUM_TRANS_SUBTYPES) sub_type = TRANS_SUBTYPE_PTW;
			sim_access[c][TRANSLATION]++;
			ACCESS[TRANSLATION]++;
			sim_trans_access[c][sub_type]++;
			if (is_hit) {
				sim_hit[c][TRANSLATION]++;
				HIT[TRANSLATION]++;
				sim_trans_hit[c][sub_type]++;
			} else {
				sim_miss[c][TRANSLATION]++;
				MISS[TRANSLATION]++;
				sim_trans_miss[c][sub_type]++;
			}
		}

		uint64_t free_distance_table[14];

		uint64_t pml4[PML4_SET][PML4_WAY], pdp[PDP_SET][PDP_WAY], pd[PD_SET][PD_WAY];
		uint64_t pml4_lru[PML4_SET][PML4_WAY], pdp_lru[PDP_SET][PDP_WAY], pd_lru[PD_SET][PD_WAY];
		uint64_t mmu_cache_demand_hits[10], mmu_cache_prefetch_hits[10];
		uint64_t mmu_timer;

		uint64_t pagetable_mr_hit_ratio[10][4];
		uint64_t pagetable_pwc_hits[10];
		uint64_t rfhits[2];
		uint64_t free_hits[14];

		uint64_t decay_timer;
		uint64_t decay_conf_timer;

		uint64_t stlb_misses[2]; // 0 is data, 1 is instruction

		uint64_t total_miss_latency;

		// constructor
		CACHE(string v1, uint32_t v2, int v3, uint32_t v4, uint32_t v5, uint32_t v6, uint32_t v7, uint32_t v8) 
			: NAME(v1), NUM_SET(v2), NUM_WAY(v3), NUM_LINE(v4), WQ_SIZE(v5), RQ_SIZE(v6), PQ_SIZE(v7), MSHR_SIZE(v8) {

				LATENCY = 0;

				// cache block
				block = new BLOCK* [NUM_SET];
				stlb_block = new STLB_BLOCK_ENTRY* [NUM_SET];
				for (uint32_t i=0; i<NUM_SET; i++) {
					block[i] = new BLOCK[NUM_WAY]; 
					stlb_block[i] = new STLB_BLOCK_ENTRY[NUM_WAY];

					for (uint32_t j=0; j<NUM_WAY; j++) {
						block[i][j].lru = j;
						stlb_block[i][j].lru = j;
					}
				}

				sector_tracker.init_sets(NUM_SET);

				if (NAME == "STLB") {
					const uint32_t pte_sizes[NUM_SHADOW_STLB_CONFIGS] = {2, 4, 8};
					for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
						shadow_stlb_multi[k].init(NUM_SET, NUM_WAY, pte_sizes[k]);
					}
					stlb_pollution.init(NUM_SET, NUM_WAY);
				}

				// fctb initialization loop
				for (uint32_t j=0; j<FCTB_SIZE; j++) {
					fctb[j][0] = 0;
					fctb[j][1] = 0;
					fctb[j][2] = 0;
					fctb[j][3] = 0;
				}

				for (int i=0; i<PML4_SET; i++){
					for(int j=0; j<PML4_WAY; j++){
						pml4[i][j] = 0;
						pml4_lru[i][j] = 0;
					}
				}

				for (int i=0; i<PDP_SET; i++){
					for(int j=0; j<PDP_WAY; j++){
						pdp[i][j] = 0;
						pdp_lru[i][j] = 0;
					}
				}

				for (int i=0; i<PD_SET; i++){
					for(int j=0; j<PD_WAY; j++){
						pd[i][j] = 0;
						pd_lru[i][j] = 0;
					}
				}

				mmu_timer = 0;
				for (int type = 0; type < 4; ++type) {
					footprint_evictions[type] = 0;
					for (int i = 0; i < 8; ++i) footprint[type][i] = 0;
				}
				stlb_block_evictions = 0;
				for (int i = 0; i < STLB_PTES_PER_BLOCK; ++i) stlb_block_footprint[i] = 0;
				for (int i = 0; i <= STLB_PTES_PER_BLOCK; ++i) {
					stlb_valid_entries_on_eviction[i] = 0;
					for (int j = 0; j <= STLB_PTES_PER_BLOCK; ++j) stlb_valid_footprint_matrix[i][j] = 0;
				}
				stlb_sparsity_cross_subblock_count = 0;
				for (int i = 0; i < 5; ++i) stlb_sparsity_hit_where[i] = 0;
				stlb_sparsity_existing_way_count = 0;
				stlb_sparsity_invalid_way_count = 0;
				stlb_sparsity_lru_way_count = 0;
				stlb_sparsity_random_pte_evictions = 0;
				stlb_sparsity_prefilled_ptes_total = 0;
				stlb_sparsity_prefilled_ptes_hit = 0;
				stlb_prefilled_ptes_total = 0;
				stlb_prefilled_ptes_hit = 0;
				shadow_stlb_prefilled_ptes_total = 0;
				shadow_stlb_prefilled_ptes_hit = 0;
				stlb_compulsory_misses = 0;
				stlb_non_compulsory_misses = 0;
				stlb_non_compulsory_leaf_l2_hits = 0;
				stlb_non_compulsory_leaf_llc_hits = 0;
				stlb_non_compulsory_leaf_dram_hits = 0;
				stlb_non_compulsory_tracked = 0;
				stlb_non_compulsory_tracked_dram_bound = 0;
				stlb_non_compulsory_tracked_llc_bound = 0;
				total_ptw_cycles = 0;
				total_ptw_count = 0;
				sector_tracker.reset();
				for (int b = 0; b < 3; ++b)
					for (int r = 0; r < 7; ++r)
						for (int fp = 0; fp < STLB_PTES_PER_BLOCK; ++fp)
							stlb_non_compulsory_rrc_footprint[b][r][fp] = 0;
				for (int i = 0; i < 9; ++i) {
					translation_valid_entries_on_eviction[i] = 0;
					for (int j = 0; j < 9; ++j) translation_valid_footprint_matrix[i][j] = 0;
				}
				valid_count_zero_events = 0;
				for (int i = 0; i < 6; ++i) {
					rrc[i] = 0;
					shadow_stlb_rrc[i] = 0;
					for (int j = 0; j < 8; ++j) translation_rrc_footprint[i][j] = 0;
				}

				for(int i=0; i<10; i++){
					mmu_cache_demand_hits[i] = 0;
					mmu_cache_prefetch_hits[i] = 0;
				}

				for(int i=0; i<10; i++){
					pagetable_pwc_hits[i] = 0;
					for(int j=0; j<4; j++){
						pagetable_mr_hit_ratio[i][j] = 0;
					}
				}

				for(int i=0; i<14; i++){
					free_hits[i] = 0;
				}

				rfhits[0] = 0;
				rfhits[1] = 0;
				decay_timer = 0;
				timer = 0;

				pf_hits_pq = 0;
				pf_misses_pq = 0;
				pf_swap = 0;
				pf_dupli = 0;
				pf_free = 0;
				pf_real = 0;
				previous_iva = 0;
				previous_ip = 0;
				stlb_misses[0] = 0;
				stlb_misses[1] = 0;
				fctb_hits = 0;
				fctb_misses = 0;
				issued_prefetches_lad = 0;
				hit_prefetches_lad = 0;
				pf_total_pq = 0;

				selector = 0;

				irip_hits = 0;
				sdp_hits = 0;

				bpbp[0] = 0;
				bpbp[1] = 0;
				bpbp[2] = 0;
				bpbp[3] = 0;
				bpbp[4] = 0;

				morrigan_filter_hits = 0;

				for (uint32_t i=0; i<NUM_CPUS; i++) {
					upper_level_icache[i] = NULL;
					upper_level_dcache[i] = NULL;

					for (uint32_t j=0; j<NUM_TYPES; j++) {
						sim_access[i][j] = 0;
						sim_hit[i][j] = 0;
						sim_miss[i][j] = 0;
						roi_access[i][j] = 0;
						roi_hit[i][j] = 0;
						roi_miss[i][j] = 0;
					}
					for (uint32_t j=0; j<NUM_TRANS_SUBTYPES; j++) {
						sim_trans_access[i][j] = sim_trans_hit[i][j] = sim_trans_miss[i][j] = 0;
						roi_trans_access[i][j] = roi_trans_hit[i][j] = roi_trans_miss[i][j] = 0;
					}
				}

				total_miss_latency = 0;
				stlb_block_hits = stlb_block_misses = 0;

				lower_level = NULL;
				extra_interface = NULL;
				fill_level = -1;
				MAX_READ = 1;
				MAX_FILL = 1;

				pf_requested = 0;
				pf_issued = 0;
				pf_useful = 0;
				pf_useless = 0;
				pf_fill = 0;
			};

		// destructor
		~CACHE() {
			for (uint32_t i=0; i<NUM_SET; i++)
				delete[] block[i];
			for (uint32_t i=0; i<NUM_SET; i++)
				delete[] stlb_block[i];
			delete[] block;
			delete[] stlb_block;
		};

		// functions
		pair<int, int> check_hit_stlb_pq(uint64_t vpn);
		bool stlb_block_lookup(uint64_t vpn, uint64_t full_addr, uint64_t *ppn, bool update_lru = true);
		void stlb_block_fill(uint32_t owner_cpu, uint64_t vpn, uint64_t full_addr, uint8_t hit_where = 0, uint8_t is_non_compulsory = 0, uint64_t ip = 0);
		void stlb_block_invalidate(uint64_t vpn, uint64_t full_addr=0);
		void evict_stlb_block(STLB_BLOCK_ENTRY &entry);
		uint32_t stlb_block_select_victim(uint32_t set, int invalid_way, int lru_way);
		void stlb_block_update_repl(uint32_t set, uint32_t way, bool is_hit);
		bool in_flush_on_end = false;
		ResidualStats get_residual_stlb_stats() const;
		void record_residual_stats();

		int  add_rq(PACKET *packet),
		     add_wq(PACKET *packet),
		     add_pq(PACKET *packet);

		void return_data(PACKET *packet),
		     operate(),
		     increment_WQ_FULL(uint64_t address);

		uint32_t get_occupancy(uint8_t queue_type, uint64_t address),
			 get_size(uint8_t queue_type, uint64_t address);

		int  check_hit(PACKET *packet),
		     invalidate_entry(uint64_t inval_addr, uint64_t full_addr),
		     check_mshr(PACKET *packet),
		     prefetch_line(uint64_t ip, uint64_t base_addr, uint64_t pf_addr, int prefetch_fill_level, uint32_t prefetch_metadata),
		     kpc_prefetch_line(uint64_t base_addr, uint64_t pf_addr, int prefetch_fill_level, int delta, int depth, int signature, int confidence, uint32_t prefetch_metadata),
		     prefetch_page(uint64_t ip, uint64_t base_addr, uint64_t pf_addr, int fill_level, int pq_id, int free, int update_free, int free_distance, uint64_t id, int type, int iflag, int lad, int confidence, int irip);

		void handle_fill(),
		     handle_writeback(),
		     handle_read(),
		     handle_prefetch(),
		     handle_translation_miss(uint32_t index);

		void add_mshr(PACKET *packet),
		     update_fill_cycle(),
		     llc_initialize_replacement(),
		     update_replacement_state(uint32_t cpu, uint32_t set, uint32_t way, uint64_t full_addr, uint64_t ip, uint64_t victim_addr, uint32_t type, uint8_t hit),
		     llc_update_replacement_state(uint32_t cpu, uint32_t set, uint32_t way, uint64_t full_addr, uint64_t ip, uint64_t victim_addr, uint32_t type, uint8_t hit),
		     lru_update(uint32_t set, uint32_t way),
		     fill_cache(uint32_t set, uint32_t way, PACKET *packet),
		     replacement_final_stats(),
		     llc_replacement_final_stats(),
		     //prefetcher_initialize(),
		     l1d_prefetcher_initialize(),
		     l2c_prefetcher_initialize(),
		     llc_prefetcher_initialize(),
		     stlb_prefetcher_initialize(),
		     prefetcher_operate(uint64_t addr, uint64_t ip, uint8_t cache_hit, uint8_t type),
		     l1d_prefetcher_operate(uint64_t addr, uint64_t ip, uint8_t cache_hit, uint8_t type),
		     prefetcher_cache_fill(uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr),
		     stlb_prefetcher_cache_fill(uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr),
		     l1d_prefetcher_cache_fill(uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr, uint32_t metadata_in),
		     //prefetcher_final_stats(),
		     l1d_prefetcher_final_stats(),
		     l2c_prefetcher_final_stats(),
		     llc_prefetcher_final_stats(),
		     stlb_prefetcher_operate(uint64_t addr, uint64_t ip, uint8_t cache_hit, uint8_t type, int answer, int warmup, int * free_indexes, uint64_t instr_id, int iflag),
		     stlb_prefetcher_final_stats(uint64_t prefetches, uint64_t hits, uint64_t misses, uint64_t swap, uint64_t dupli, uint64_t free, uint64_t real, uint64_t *mmu_cache_demand_hits, uint64_t * mmu_cache_prefetch_hits, uint64_t * rfhits, uint64_t * free_hits, uint64_t mr[4][4], uint64_t stlb_misses[2]);

		int  search_pml4(uint64_t address), search_pdp(uint64_t address), search_pd(uint64_t address);
		void lru_pml4(uint64_t timer, uint64_t address), lru_pdp(uint64_t timer, uint64_t address), lru_pd(uint64_t timer, uint64_t address);
		void print_pml4(), print_pdp(), print_pd();
		void free_prefetching(uint64_t ip, uint64_t addr, int cache_line_position_n, uint64_t pf_addr, int * free_indexes, uint64_t instr_id, int type, int iflag);

		// lookahead prefetching for Markov I-TLB Prefetcher
		void lookahead_prefetching(uint64_t ip, uint64_t addr, uint64_t pf_addr, uint64_t instr_id, int type, int iflag, int depth);

		// FCTB functions
		int fctb_replacement_policy(), search_fctb(uint64_t current_vpn);
		void print_fctb(), refresh_fctb(uint64_t current_cycle);

		void (*l1i_prefetcher_cache_operate)(uint32_t, uint64_t, uint8_t, uint8_t);
		void (*l1i_prefetcher_cache_fill)(uint32_t, uint64_t, uint32_t, uint32_t, uint8_t, uint64_t);

		uint32_t l2c_prefetcher_operate(uint64_t addr, uint64_t ip, uint8_t cache_hit, uint8_t type, uint32_t metadata_in),
			 llc_prefetcher_operate(uint64_t addr, uint64_t ip, uint8_t cache_hit, uint8_t type, uint32_t metadata_in),
			 l2c_prefetcher_cache_fill(uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr, uint32_t metadata_in),
			 llc_prefetcher_cache_fill(uint64_t addr, uint32_t set, uint32_t way, uint8_t prefetch, uint64_t evicted_addr, uint32_t metadata_in);

		uint32_t get_set(uint64_t address),
			 get_way(uint64_t address, uint32_t set),
			 find_victim(uint32_t cpu, uint64_t instr_id, uint32_t set, const BLOCK *current_set, uint64_t ip, uint64_t full_addr, uint32_t type),
			 llc_find_victim(uint32_t cpu, uint64_t instr_id, uint32_t set, const BLOCK *current_set, uint64_t ip, uint64_t full_addr, uint32_t type),
			 lru_victim(uint32_t cpu, uint64_t instr_id, uint32_t set, const BLOCK *current_set, uint64_t ip, uint64_t full_addr, uint32_t type),
			 stlb_srrip_victim(uint32_t set);

		int * sorted_free_distances();
		void mark_translation_access(uint32_t set, uint32_t way, uint64_t pte_address, uint8_t ptw_level, bool rereference = true);
		void mark_cache_access(uint32_t set, uint32_t way, uint8_t type, uint64_t byte_address, bool rereference = true);
		void record_footprint_on_eviction(uint32_t set, uint32_t way);
		void flush_stat_counters();

		void issue_prefetches(int offset, uint64_t current_vpn, uint64_t ip, uint64_t instr_id, int iflag, int * free_indexes, uint8_t type, int answer);
};

#endif
