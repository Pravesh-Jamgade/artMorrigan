#ifndef BLOCK_H
#define BLOCK_H

#include "champsim.h"
#include "instruction.h"
#include "set.h"

// Translation packet sub-types (PACKET::trans_sub_type)
#define TRANS_SUBTYPE_NONE 0 // Ordinary demand / prefetch / writeback packet
#define TRANS_SUBTYPE_PTW  1 // Page-table-walk level fetch (realistic queue-based PTW mode)
#define TRANS_SUBTYPE_LAMP 2 // LAMP leaf-PTE probe (realistic queue-based PTW mode)
#define NUM_TRANS_SUBTYPES 3

// CACHE BLOCK
class BLOCK {
	public:
		uint8_t valid,
			prefetch,
			dirty,
			used,
			stlb_poll_spec,
			stlb_poll_demand_reused,
			ptw_level,
			translation_footprint,
			access_footprint[3];

		uint64_t stlb_poll_demand_id;

		int delta,
		    depth,
		    signature,
		    confidence;

		uint64_t address,
			 full_addr,
			 tag,
			 data,
			 ip,
			 cpu,
			 instr_id,
			 stalls,
			 rereference_count,
			 translation_rereference_count;

		// ---------------------------------------------------------------------
		// LAMP (Leaf-PTE Accelerated Memory Pathfinder) Cache Block Fields
		// ---------------------------------------------------------------------
		uint64_t pte_group,       // Virtual Page Group ID (VPN >> 3) for VA-tagged matching
			 cr3_or_asid,     // Address space identifier (CR3 / cpu ASID) for process isolation
			 leaf_ptes[8];    // Eight 8-byte translated leaf PTE physical page numbers (PPNs)
		uint8_t  is_leaf_pte,     // 1 if this 64-byte cache block holds a VA-tagged group of leaf PTEs
			 leaf_pte_valid;  // 8-bit bitmap indicating which of the 8 leaf PTE slots are valid

		// replacement state
		uint32_t lru;
		uint8_t  rrpv; // M-bit Re-Reference Prediction Value (used when STLB uses SRRIP)

		BLOCK() {
			valid = 0;
			prefetch = 0;
			dirty = 0;
			used = 0;
			stlb_poll_spec = 0;
			stlb_poll_demand_reused = 0;
			stlb_poll_demand_id = 0;
			ptw_level = UINT8_MAX;
			translation_footprint = 0;
			translation_rereference_count = 0;
			is_leaf_pte = 0;               // LAMP: Initialize leaf-PTE block flag to 0 (non-PTE line)
			leaf_pte_valid = 0;            // LAMP: Initialize 8-slot valid bitmap to 0 (no valid PTE slots)
			pte_group = 0;                 // LAMP: Initialize VA group tag (VPN >> 3) to 0
			cr3_or_asid = 0;               // LAMP: Initialize address space identifier (CR3/ASID) to 0
			for (int i = 0; i < 8; ++i)
				leaf_ptes[i] = 0;          // LAMP: Clear all 8 leaf-PTE physical page number (PPN) slots
			for (int i = 0; i < 3; ++i)
				access_footprint[i] = 0;

			delta = 0;
			depth = 0;
			signature = 0;
			confidence = 0;

			address = 0;
			full_addr = 0;
			tag = 0;
			data = 0;
			cpu = 0;
			instr_id = 0;

			lru = 0;
			rrpv = 3;

			stalls=0;
			rereference_count = 0;
		};
};

// DRAM CACHE BLOCK
class DRAM_ARRAY {
	public:
		BLOCK **block;

		DRAM_ARRAY() {
			block = NULL;
		};
};

// message packet
class PACKET {
	public:
		uint8_t instruction, 
			is_data,
			is_ptw,
			traffic_only,
			ptw_level,
			fill_l1i,
			fill_l1d,
			tlb_access,
			scheduled,
			translated,
			fetched,
			prefetched,
			drc_tag_read;

		int fill_level, 
		    traffic_target_fill_level,
		    pf_origin_level,
		    rob_signal, 
		    rob_index, 
		    producer,
		    delta,
		    depth,
		    signature,
		    confidence,
		    free_bit,
		    free_distance,
		    lad,
		    irip,
		    conf,
		    hit_where, // Location where PTW hit/found translation: 0=PWC, 1=L1D, 2=L2C, 3=LLC, 4=DRAM
		    is_non_compulsory;

		uint32_t pf_metadata;

		uint8_t  is_producer, 
			 //rob_index_depend_on_me[ROB_SIZE], 
			 //lq_index_depend_on_me[ROB_SIZE], 
			 //sq_index_depend_on_me[ROB_SIZE], 
			 instr_merged,
			 load_merged, 
			 store_merged,
			 returned,
			 asid[2],
			 type;

			 fastset
				 rob_index_depend_on_me, 
				 lq_index_depend_on_me, 
				 sq_index_depend_on_me;

			 uint32_t cpu, data_index, lq_index, sq_index;

			 uint64_t address, 
				  full_addr, 
				  instruction_pa,
				  data_pa,
				  data,
				  instr_id,
				  ip, 
				  event_cycle,
				  cycle_enqueued,
				  stall_cycles;

			 // -----------------------------------------------------------------
			 // LAMP (Leaf-PTE Accelerated Memory Pathfinder) Packet Fields
			 // -----------------------------------------------------------------
			 uint64_t trans_id;       // Shared 64-bit transaction ID synchronizing LAMP and PTW paths
			 std::vector<uint64_t> merged_trans_ids; // Coalesced translation transaction IDs
			 uint8_t  is_lamp,        // 1 if this memory packet belongs to the speculative LAMP path
				  is_losing_path, // 1 if this packet belongs to the losing path marked for cancellation
				  canceled;       // 1 if this packet has been officially aborted prior to servicing

			 // -----------------------------------------------------------------
			 // Realistic (queue-based) PTW Packet Fields
			 // -----------------------------------------------------------------
			 // trans_sub_type: TRANS_SUBTYPE_NONE (0) for ordinary packets, TRANS_SUBTYPE_PTW (1)
			 // for a page-table-walk level fetch, TRANS_SUBTYPE_LAMP (2) for a LAMP leaf-PTE probe.
			 // Translation packets keep packet.type == LOAD (replacement/prefetcher code paths are
			 // unchanged) but are accounted in the TRANSLATION stats bucket with their sub-type.
			 uint8_t  trans_sub_type,
				  lamp_no_dram;   // 1: LAMP probe stops at LLC and never allocates an MSHR / issues DRAM reads

			 PACKET() {
				 trans_sub_type = 0;       // Realistic PTW: default = ordinary (non-translation) packet
				 lamp_no_dram = 0;         // Realistic PTW: default = may go to DRAM
				 trans_id = 0;             // LAMP: Default 0 (not bound to a parallel translation transaction)
				 is_lamp = 0;              // LAMP: Default 0 (conventional packet, not a speculative LAMP probe)
				 is_losing_path = 0;       // LAMP: Default 0 (not flagged as a losing-path request)
				 canceled = 0;             // LAMP: Default 0 (not aborted)
				 instruction = 0;
				 is_data = 1;
				 is_ptw = 0;
				 traffic_only = 0;
				 ptw_level = UINT8_MAX;
				 fill_l1i = 0;
				 fill_l1d = 0;
				 tlb_access = 0;
				 scheduled = 0;
				 translated = 0;
				 fetched = 0;
				 prefetched = 0;
				 drc_tag_read = 0;

				 returned = 0;
				 asid[0] = UINT8_MAX;
				 asid[1] = UINT8_MAX;
				 type = 0;

				 fill_level = -1; 
				 traffic_target_fill_level = 0;
				 rob_signal = -1;
				 rob_index = -1;
				 producer = -1;
				 delta = 0;
				 depth = 0;
				 signature = 0;
				 confidence = 0;
				 irip = 0;
				 free_bit = 0;
				 free_distance = 0;
				 lad = 0;
				 conf = 0;
				 hit_where = 0;
				 is_non_compulsory = 0;

#if 0
				 for (uint32_t i=0; i<ROB_SIZE; i++) {
					 rob_index_depend_on_me[i] = 0;
					 lq_index_depend_on_me[i] = 0;
					 sq_index_depend_on_me[i] = 0;
				 }
#endif
				 is_producer = 0;
				 instr_merged = 0;
				 load_merged = 0;
				 store_merged = 0;

				 cpu = NUM_CPUS;
				 data_index = 0;
				 lq_index = 0;
				 sq_index = 0;

				 address = 0;
				 full_addr = 0;
				 instruction_pa = 0;
				 data = 0;
				 instr_id = 0;
				 ip = 0;
				 event_cycle = UINT64_MAX;
				 stall_cycles = 0;
				 cycle_enqueued = 0;
			 };
};

// packet queue
class PACKET_QUEUE {
	public:
		string NAME;
		uint32_t SIZE;

		uint8_t  is_RQ, 
			 is_WQ,
			 write_mode;

		uint32_t cpu, 
			 head, 
			 tail, 
			 occupancy, 
			 num_returned, 
			 next_fill_index, 
			 next_schedule_index, 
			 next_process_index;

		uint64_t next_fill_cycle, 
			 next_schedule_cycle, 
			 next_process_cycle,
			 ACCESS,
			 FORWARD,
			 MERGED,
			 TO_CACHE,
			 ROW_BUFFER_HIT,
			 ROW_BUFFER_MISS,
			 FULL;

		PACKET *entry, processed_packet[2*MAX_READ_PER_CYCLE];

		// constructor
		PACKET_QUEUE(string v1, uint32_t v2) : NAME(v1), SIZE(v2) {
			is_RQ = 0;
			is_WQ = 0;
			write_mode = 0;

			cpu = 0; 
			head = 0;
			tail = 0;
			occupancy = 0;
			num_returned = 0;
			next_fill_index = 0;
			next_schedule_index = 0;
			next_process_index = 0;

			next_fill_cycle = UINT64_MAX;
			next_schedule_cycle = UINT64_MAX;
			next_process_cycle = UINT64_MAX;

			ACCESS = 0;
			FORWARD = 0;
			MERGED = 0;
			TO_CACHE = 0;
			ROW_BUFFER_HIT = 0;
			ROW_BUFFER_MISS = 0;
			FULL = 0;

			entry = new PACKET[SIZE]; 
		};

		PACKET_QUEUE() {
			is_RQ = 0;
			is_WQ = 0;

			cpu = 0; 
			head = 0;
			tail = 0;
			occupancy = 0;
			num_returned = 0;
			next_fill_index = 0;
			next_schedule_index = 0;
			next_process_index = 0;

			next_fill_cycle = UINT64_MAX;
			next_schedule_cycle = UINT64_MAX;
			next_process_cycle = UINT64_MAX;

			ACCESS = 0;
			FORWARD = 0;
			MERGED = 0;
			TO_CACHE = 0;
			ROW_BUFFER_HIT = 0;
			ROW_BUFFER_MISS = 0;
			FULL = 0;

			//entry = new PACKET[SIZE]; 
		};

		// destructor
		~PACKET_QUEUE() {
			delete[] entry;
		};

		// functions
		int check_queue(PACKET* packet);
		pair<int, uint64_t> check_queue_vpn(uint64_t vpn);
		uint64_t return_event_cycle(int cell), remove_queue_lru();
		void add_queue(PACKET* packet),
		     remove_queue(PACKET* packet),
		     remove_queue_prefetch(PACKET * packet, int pos),
		     delete_queue_cell(int cell),
		     print_pq();
		int update_tail();

};

// reorder buffer
class CORE_BUFFER {
	public:
		const string NAME;
		const uint32_t SIZE;
		uint32_t cpu, 
			 head, 
			 tail,
			 occupancy,
			 last_read, last_fetch, last_scheduled, 
			 inorder_fetch[2],
			 next_fetch[2],
			 next_schedule;
			 uint64_t event_cycle,
				  fetch_event_cycle,
				  schedule_event_cycle,
				  execute_event_cycle,
				  lsq_event_cycle,
				  retire_event_cycle;

			 ooo_model_instr *entry;

			 // constructor
			 CORE_BUFFER(string v1, uint32_t v2) : NAME(v1), SIZE(v2) {
				 head = 0;
				 tail = 0;
				 occupancy = 0;

				 last_read = SIZE-1;
				 last_fetch = SIZE-1;
				 last_scheduled = 0;

				 inorder_fetch[0] = 0;
				 inorder_fetch[1] = 0;
				 next_fetch[0] = 0;
				 next_fetch[1] = 0;
				 next_schedule = 0;

				 event_cycle = 0;
				 fetch_event_cycle = UINT64_MAX;
				 schedule_event_cycle = UINT64_MAX;
				 execute_event_cycle = UINT64_MAX;
				 lsq_event_cycle = UINT64_MAX;
				 retire_event_cycle = UINT64_MAX;

				 entry = new ooo_model_instr[SIZE];
			 };

			 // destructor
			 ~CORE_BUFFER() {
				 delete[] entry;
			 };
};

// load/store queue 
class LSQ_ENTRY {
	public:
		uint64_t instr_id,
			 producer_id,
			 virtual_address,
			 physical_address,
			 ip,
			 event_cycle;

		uint32_t rob_index, data_index, sq_index;

		uint8_t translated,
			fetched,
			asid[2];
		// forwarding_depend_on_me[ROB_SIZE];
		fastset
			forwarding_depend_on_me;

		// constructor
		LSQ_ENTRY() {
			instr_id = 0;
			producer_id = UINT64_MAX;
			virtual_address = 0;
			physical_address = 0;
			ip = 0;
			event_cycle = 0;

			rob_index = 0;
			data_index = 0;
			sq_index = UINT32_MAX;

			translated = 0;
			fetched = 0;
			asid[0] = UINT8_MAX;
			asid[1] = UINT8_MAX;

#if 0
			for (uint32_t i=0; i<ROB_SIZE; i++)
				forwarding_depend_on_me[i] = 0;
#endif
		};
};

class LOAD_STORE_QUEUE {
	public:
		const string NAME;
		const uint32_t SIZE;
		uint32_t occupancy, head, tail;

		LSQ_ENTRY *entry;

		// constructor
		LOAD_STORE_QUEUE(string v1, uint32_t v2) : NAME(v1), SIZE(v2) {
			occupancy = 0;
			head = 0;
			tail = 0;

			entry = new LSQ_ENTRY[SIZE];
		};

		// destructor
		~LOAD_STORE_QUEUE() {
			delete[] entry;
		};
};
#endif
