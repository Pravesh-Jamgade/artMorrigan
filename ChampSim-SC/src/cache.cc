#include "cache.h"
#include "set.h"
#include "block.h"
#include <algorithm>
#include "ooo_cpu.h"
#include "uncore.h"
#include "stlb_miss_analysis.h"

#define DEBUG_STLB 0
#define DEBUG 0


void CACHE::print_fctb(){
	for(int i=0; i<FCTB_SIZE; i++)
		cout << hex << fctb[i][0] << ", " <<  dec << fctb[i][1] << ", " << fctb[i][2] << ", " << fctb[i][3] << endl;
}

int CACHE::search_fctb(uint64_t current_vpn){
	int fctb_found_pos = -10, acc;
	for(int f=0; f<FCTB_SIZE; f++){
		if(fctb[f][0] == current_vpn)
			return f;

		for(int t=1; t<=fctb[f][1]; t++){
			if((fctb[f][0]-t) == current_vpn)
				return f;
		}

		acc = 1;
		for(int t=fctb[f][1]+1; t<8; t++){
			if((fctb[f][0]+acc) == current_vpn)
				return f;
			acc++;
		}
	}
	return -10;
}


int CACHE::fctb_replacement_policy(){
	uint64_t lru_min = fctb[0][2];
	int lru_victim = 0;
	for(int f=1; f<FCTB_SIZE; f++){
		if(fctb[f][2] < lru_min){
			lru_min = fctb[f][2];
			lru_victim = f;
		}
	}
	return lru_victim;
}

void CACHE::refresh_fctb(uint64_t current_cycle){
	for(int f=0; f<FCTB_SIZE; f++){
		//if((current_cycle - fctb[f][2]) > PAGE_TABLE_LATENCY)
		if(current_cycle > 1*(fctb[f][2] + fctb[f][3])){
			fctb[f][0] = 0;
			fctb[f][1] = 0;
			fctb[f][2] = 0;
			fctb[f][3] = 0;
		}
	}
}

int * CACHE::sorted_free_distances(){
	/*
	   uint64_t sorted_table[14];

	   for(int i=0; i<14; i++)
	   sorted_table[i] = free_distance_table[i];

	   int n = sizeof(sorted_table)/sizeof(sorted_table[0]);

	   sort(sorted_table, sorted_table+n);

	//for(int i=0; i<14; i++){
	//    cout << sorted_table[i] << ", ";
	//}
	//cout << endl;
	*/

	/* pair sort */
	int n = sizeof(free_distance_table)/sizeof(free_distance_table[0]);
	pair<uint64_t, int> * pairf;
	pairf = (pair<uint64_t, int>*) malloc(14*sizeof( pair<uint64_t, int>));

	for(int i=0; i<14; i++){
		pairf[i].second = i - 6;
		if(i <= 6)
			pairf[i].second--;
		pairf[i].first = free_distance_table[i];
	}

	sort(pairf, pairf+n);

	/*
	   for(int i=0; i<14; i++){
	   cout << pairf[i].first << ", ";
	   }
	   cout << endl;
	   for(int i=0; i<14; i++){
	   cout << pairf[i].second << ", ";
	   }
	   */

	int * indexes;
	indexes = (int *) malloc(14*sizeof(int));
	for(int i=0; i<14; i++){
		indexes[i] = pairf[i].second;
	}

	free(pairf);

	return indexes;

	//return pairf;
}



void CACHE::print_pml4(){
	for(int s=0; s<PML4_SET; s++){
		for(int w=0; w<PML4_WAY; w++)
			cout << pml4[s][w] << ", " << pml4_lru[s][w];
		cout << endl;
	}
}

void CACHE::print_pdp(){
	for(int s=0; s<PDP_SET; s++){
		for(int w=0; w<PDP_WAY; w++)
			cout << pdp[s][w] << ", " << pdp_lru[s][w];
		cout << endl;
	}
}

void CACHE::print_pd(){
	for(int s=0; s<PD_SET; s++){
		for(int w=0; w<PD_WAY; w++)
			cout << pd[s][w] << ", " << pd_lru[s][w] << " ;; ";
		cout << endl;
	}
}

int CACHE::search_pml4(uint64_t address){
	for(int s=0; s<PML4_SET; s++){
		for(int w=0; w<PML4_WAY; w++){
			if(pml4[s][w] == address)
				return 1;
		}
	}
	return 0;
}

int CACHE::search_pdp(uint64_t address){
	for(int s=0; s<PDP_SET; s++){
		for(int w=0; w<PDP_WAY; w++){
			if(pdp[s][w] == address)
				return 1;
		}
	}
	return 0;
}

int CACHE::search_pd(uint64_t address){
	for(int s=0; s<PD_SET; s++){
		for(int w=0; w<PD_WAY; w++){
			if(pd[s][w] == address)
				return 1;
		}
	}
	return 0;
}

void CACHE::lru_pml4(uint64_t timer, uint64_t address){
	for(int s=0; s<PML4_SET; s++){
		for(int w=0; w<PML4_WAY; w++){
			if(pml4[s][w] == address){
				pml4_lru[s][w] = timer;
				return;
			}
		}
	}

	uint64_t min = pml4_lru[0][0];
	int victim[2] = {0,0};

	for(int s=0; s<PML4_SET; s++){
		for(int w=0; w<PML4_WAY; w++){
			if(pml4_lru[s][w] < min){
				min = pml4_lru[s][w];
				victim[0] = s;
				victim[1] = w;
			}
		}
	}

	pml4[victim[0]][victim[1]] = address;
	pml4_lru[victim[0]][victim[1]] = timer;
	return;
}
void CACHE::lru_pdp(uint64_t timer, uint64_t address){
	for(int s=0; s<PDP_SET; s++){
		for(int w=0; w<PDP_WAY; w++){
			if(pdp[s][w] == address){
				pdp_lru[s][w] = timer;
				return;
			}
		}
	}

	uint64_t min = pdp_lru[0][0];
	int victim[2] = {0,0};

	for(int s=0; s<PDP_SET; s++){
		for(int w=0; w<PDP_WAY; w++){
			if(pdp_lru[s][w] < min){
				min = pdp_lru[s][w];
				victim[0] = s;
				victim[1] = w;
			}
		}
	}

	pdp[victim[0]][victim[1]]      = address;
	pdp_lru[victim[0]][victim[1]]  = timer;
	return;
}
void CACHE::lru_pd(uint64_t timer, uint64_t address){
	int bits = ceil(log2(PD_SET));
	int index = address & ((1<<bits)-1);
	//cout << "Index: " << index << endl;

	for(int w=0; w<PD_WAY; w++){
		if(pd[index][w] == address){
			pd_lru[index][w] = timer;
			return;
		}
	}

	uint64_t min = pd_lru[index][0];
	int victim[2] = {index,0};

	for(int w=0; w<PD_WAY; w++){
		if(pd_lru[index][w] < min){
			min = pd_lru[index][w];
			victim[0] = index;
			victim[1] = w;
		}
	}

	pd[victim[0]][victim[1]]      = address;
	pd_lru[victim[0]][victim[1]]  = timer;

	return;
}


int compare (const void * a, const void * b)
{
	return ( *(int*)a - *(int*)b );
}


uint64_t l2pf_access = 0;

void CACHE::handle_fill()
{
	// handle fill
	uint32_t fill_cpu = (MSHR.next_fill_index == MSHR_SIZE) ? NUM_CPUS : MSHR.entry[MSHR.next_fill_index].cpu;
	if (fill_cpu == NUM_CPUS)
		return;

	if (MSHR.next_fill_cycle <= current_core_cycle[fill_cpu]) {

#ifdef SANITY_CHECK
		if (MSHR.next_fill_index >= MSHR.SIZE)
			assert(0);
#endif

		uint32_t mshr_index = MSHR.next_fill_index;

		if (knob_traffic_only_packets && MSHR.entry[mshr_index].traffic_only) {
			if (MSHR.entry[mshr_index].fill_level < fill_level) {
				if (fill_level == FILL_L2) {
					if (MSHR.entry[mshr_index].fill_l1i)
						upper_level_icache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					if (MSHR.entry[mshr_index].fill_l1d)
						upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
				} else {
					upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
				}
			}

			MSHR.remove_queue(&MSHR.entry[mshr_index]);
			MSHR.num_returned--;
			update_fill_cycle();
			return;
		}

		// find victim
		uint32_t set = get_set(MSHR.entry[mshr_index].address), way;
		if (cache_type == IS_LLC) {
			way = llc_find_victim(fill_cpu, MSHR.entry[mshr_index].instr_id, set, block[set], MSHR.entry[mshr_index].ip, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].type);
		}
		else
			way = find_victim(fill_cpu, MSHR.entry[mshr_index].instr_id, set, block[set], MSHR.entry[mshr_index].ip, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].type);

#ifdef LLC_BYPASS
		if ((cache_type == IS_LLC) && (way == LLC_WAY)) { // this is a bypass that does not fill the LLC

			// update replacement policy
			if (cache_type == IS_LLC) {
				llc_update_replacement_state(fill_cpu, set, way, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].ip, 0, MSHR.entry[mshr_index].type, 0);

			}
			else
				update_replacement_state(fill_cpu, set, way, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].ip, 0, MSHR.entry[mshr_index].type, 0);

			// COLLECT STATS
			uint32_t s_type_bypass = stat_type(MSHR.entry[mshr_index]);
			sim_miss[fill_cpu][s_type_bypass]++;
			sim_access[fill_cpu][s_type_bypass]++;
			if (MSHR.entry[mshr_index].trans_sub_type) {
				sim_trans_miss[fill_cpu][MSHR.entry[mshr_index].trans_sub_type]++;
				sim_trans_access[fill_cpu][MSHR.entry[mshr_index].trans_sub_type]++;
			}

			// check fill level
			if (MSHR.entry[mshr_index].fill_level < fill_level) {

				if(fill_level == FILL_L2)
				{
					if(MSHR.entry[mshr_index].fill_l1i)
					{
						upper_level_icache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					}
					if(MSHR.entry[mshr_index].fill_l1d)
					{
						upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					}
				}
				else
				{
					if (MSHR.entry[mshr_index].instruction)
						upper_level_icache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					if (MSHR.entry[mshr_index].is_data)
						upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
				}
			}

			if(warmup_complete[fill_cpu] && (MSHR.entry[mshr_index].cycle_enqueued != 0))
			{
				uint64_t current_miss_latency = (current_core_cycle[fill_cpu] - MSHR.entry[mshr_index].cycle_enqueued);
				total_miss_latency += current_miss_latency;
			}

			MSHR.remove_queue(&MSHR.entry[mshr_index]);
			MSHR.num_returned--;

			update_fill_cycle();

			return; // return here, no need to process further in this function
		}
#endif

		uint8_t  do_fill = 1;

		// is this dirty?
		if (block[set][way].dirty) {

			// check if the lower level WQ has enough room to keep this writeback request
			if (lower_level) {
				if (lower_level->get_occupancy(2, block[set][way].address) == lower_level->get_size(2, block[set][way].address)) {

					// lower level WQ is full, cannot replace this victim
					do_fill = 0;
					lower_level->increment_WQ_FULL(block[set][way].address);
					STALL[MSHR.entry[mshr_index].type]++;

					DP ( if (warmup_complete[fill_cpu]) {
							cout << "[" << NAME << "] " << __func__ << "do_fill: " << +do_fill;
							cout << " lower level wq is full!" << " fill_addr: " << hex << MSHR.entry[mshr_index].address;
							cout << " victim_addr: " << block[set][way].tag << dec << endl; });
				}
				else {
					PACKET writeback_packet;

					writeback_packet.fill_level = fill_level << 1;
					writeback_packet.cpu = fill_cpu;
					writeback_packet.address = block[set][way].address;
					writeback_packet.full_addr = block[set][way].full_addr;
					writeback_packet.data = block[set][way].data;
					writeback_packet.instr_id = MSHR.entry[mshr_index].instr_id;
					writeback_packet.ip = 0; // writeback does not have ip
					writeback_packet.type = WRITEBACK;
					writeback_packet.event_cycle = current_core_cycle[fill_cpu];

					lower_level->add_wq(&writeback_packet);
				}
			}
#ifdef SANITY_CHECK
			else {
				// sanity check
				if (cache_type != IS_STLB)
					assert(0);
			}
#endif
		}

		if (do_fill){
			// update prefetcher
			if (cache_type == IS_L1I)
				l1i_prefetcher_cache_fill(fill_cpu, ((MSHR.entry[mshr_index].ip)>>LOG2_BLOCK_SIZE)<<LOG2_BLOCK_SIZE, set, way, (MSHR.entry[mshr_index].type == PREFETCH) ? 1 : 0, ((block[set][way].ip)>>LOG2_BLOCK_SIZE)<<LOG2_BLOCK_SIZE);
			if (cache_type == IS_L1D)
				l1d_prefetcher_cache_fill(MSHR.entry[mshr_index].full_addr, set, way, (MSHR.entry[mshr_index].type == PREFETCH) ? 1 : 0, block[set][way].address<<LOG2_BLOCK_SIZE,
						MSHR.entry[mshr_index].pf_metadata);
			if  (cache_type == IS_L2C)
				MSHR.entry[mshr_index].pf_metadata = l2c_prefetcher_cache_fill(MSHR.entry[mshr_index].address<<LOG2_BLOCK_SIZE, set, way, (MSHR.entry[mshr_index].type == PREFETCH) ? 1 : 0,
						block[set][way].address<<LOG2_BLOCK_SIZE, MSHR.entry[mshr_index].pf_metadata);
			if (cache_type == IS_LLC)
			{
				cpu = fill_cpu;
				MSHR.entry[mshr_index].pf_metadata = llc_prefetcher_cache_fill(MSHR.entry[mshr_index].address<<LOG2_BLOCK_SIZE, set, way, (MSHR.entry[mshr_index].type == PREFETCH) ? 1 : 0,
						block[set][way].address<<LOG2_BLOCK_SIZE, MSHR.entry[mshr_index].pf_metadata);
				cpu = 0;
			}

			// update replacement policy
			if (cache_type == IS_LLC) {
				llc_update_replacement_state(fill_cpu, set, way, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].ip, block[set][way].full_addr, MSHR.entry[mshr_index].type, 0);
			}
			else
				update_replacement_state(fill_cpu, set, way, MSHR.entry[mshr_index].full_addr, MSHR.entry[mshr_index].ip, block[set][way].full_addr, MSHR.entry[mshr_index].type, 0);

			// COLLECT STATS
			uint32_t s_type_bypass = stat_type(MSHR.entry[mshr_index]);
			sim_miss[fill_cpu][s_type_bypass]++;
			sim_access[fill_cpu][s_type_bypass]++;
			if (MSHR.entry[mshr_index].trans_sub_type) {
				sim_trans_miss[fill_cpu][MSHR.entry[mshr_index].trans_sub_type]++;
				sim_trans_access[fill_cpu][MSHR.entry[mshr_index].trans_sub_type]++;
			}

			fill_cache(set, way, &MSHR.entry[mshr_index]);

			// RFO marks cache line dirty
			if (cache_type == IS_L1D) {
				if (MSHR.entry[mshr_index].type == RFO)
					block[set][way].dirty = 1;
			}

			// check fill level
			if (MSHR.entry[mshr_index].fill_level < fill_level) {

				if(fill_level == FILL_L2)
				{
					if(MSHR.entry[mshr_index].fill_l1i)
					{
						upper_level_icache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					}
					if(MSHR.entry[mshr_index].fill_l1d)
					{
						upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					}
				}
				else
				{
					if (MSHR.entry[mshr_index].instruction)
						upper_level_icache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
					if (MSHR.entry[mshr_index].is_data)
						upper_level_dcache[fill_cpu]->return_data(&MSHR.entry[mshr_index]);
				}
			}

			if (MSHR.entry[mshr_index].is_ptw && MSHR.entry[mshr_index].trans_sub_type != TRANS_SUBTYPE_NONE && MSHR.entry[mshr_index].fill_level == fill_level) {
				if (knob_realistic_ptw) {
					lamp_system.on_translation_packet_return(&MSHR.entry[mshr_index], cache_type, MSHR.entry[mshr_index].hit_where);
				}
			}

			// update processed packets
			if (cache_type == IS_ITLB) { 
				MSHR.entry[mshr_index].instruction_pa = block[set][way].data;
				if (PROCESSED.occupancy < PROCESSED.SIZE)
					PROCESSED.add_queue(&MSHR.entry[mshr_index]);
			}
			else if (cache_type == IS_DTLB) {
				MSHR.entry[mshr_index].data_pa = block[set][way].data;
				if (PROCESSED.occupancy < PROCESSED.SIZE)
					PROCESSED.add_queue(&MSHR.entry[mshr_index]);
			}
			else if (cache_type == IS_L1I) {
				if (PROCESSED.occupancy < PROCESSED.SIZE)
					PROCESSED.add_queue(&MSHR.entry[mshr_index]);
			}
			//else if (cache_type == IS_L1D) {
			else if ((cache_type == IS_L1D) && (MSHR.entry[mshr_index].type != PREFETCH) && !MSHR.entry[mshr_index].is_ptw) {
				if (PROCESSED.occupancy < PROCESSED.SIZE)
					PROCESSED.add_queue(&MSHR.entry[mshr_index]);
			}

			if(warmup_complete[fill_cpu] && (MSHR.entry[mshr_index].cycle_enqueued != 0))
			{
				uint64_t current_miss_latency = (current_core_cycle[fill_cpu] - MSHR.entry[mshr_index].cycle_enqueued);
				/*
				   if(cache_type == IS_L1D)
				   {
				   cout << current_core_cycle[fill_cpu] << " - " << MSHR.entry[mshr_index].cycle_enqueued << " = " << current_miss_latency << " MSHR index: " << mshr_index << endl;
				   }
				   */
				total_miss_latency += current_miss_latency;
			}

			MSHR.remove_queue(&MSHR.entry[mshr_index]);
			MSHR.num_returned--;

			update_fill_cycle();
		}
		}
	}

	void CACHE::handle_writeback()
	{
		// handle write
		uint32_t writeback_cpu = WQ.entry[WQ.head].cpu;
		if (writeback_cpu == NUM_CPUS)
			return;

		// handle the oldest entry
		if ((WQ.entry[WQ.head].event_cycle <= current_core_cycle[writeback_cpu]) && (WQ.occupancy > 0)) {
			int index = WQ.head;

			// access cache
			uint32_t set = get_set(WQ.entry[index].address);
			int way = check_hit(&WQ.entry[index]);

			if (knob_debug_cache && cache_type >= IS_STLB) {
				uint64_t p_addr = (cache_type == IS_STLB) ? (WQ.entry[index].address << LOG2_PAGE_SIZE) : (WQ.entry[index].address << LOG2_BLOCK_SIZE);
				uint64_t v_addr = WQ.entry[index].full_addr ? WQ.entry[index].full_addr : p_addr;
				int is_miss = (way >= 0) ? 0 : 1;
				print_cache_activity(WQ.entry[index].event_cycle, current_core_cycle[writeback_cpu],
				                     get_cache_name(NAME, cache_type, writeback_cpu), "writeback", is_miss, MSHR.occupancy, WQ.occupancy,
				                     p_addr, v_addr, WQ.entry[index].instr_id, get_packet_type_name(WQ.entry[index]));
			}

			if (way >= 0) { // writeback hit (or RFO hit for L1D)
				mark_cache_access(set, way, WQ.entry[index].type, WQ.entry[index].full_addr);

				if (cache_type == IS_LLC) {
					llc_update_replacement_state(writeback_cpu, set, way, block[set][way].full_addr, WQ.entry[index].ip, 0, WQ.entry[index].type, 1);

				}
				else
					update_replacement_state(writeback_cpu, set, way, block[set][way].full_addr, WQ.entry[index].ip, 0, WQ.entry[index].type, 1);

				// COLLECT STATS
				sim_hit[writeback_cpu][WQ.entry[index].type]++;
				sim_access[writeback_cpu][WQ.entry[index].type]++;

				// mark dirty
				block[set][way].dirty = 1;

				if (cache_type == IS_ITLB)
					WQ.entry[index].instruction_pa = block[set][way].data;
				else if (cache_type == IS_DTLB)
					WQ.entry[index].data_pa = block[set][way].data;
				else if (cache_type == IS_STLB){
					WQ.entry[index].data = block[set][way].data;
					if(current_core_cycle[writeback_cpu] < block[set][way].stalls)
						add_stall_prefetch(block[set][way].stalls-current_core_cycle[writeback_cpu], writeback_cpu);
				}

				// check fill level
				if (WQ.entry[index].fill_level < fill_level) {

					if(fill_level == FILL_L2)
					{
						if(WQ.entry[index].fill_l1i)
						{
							upper_level_icache[writeback_cpu]->return_data(&WQ.entry[index]);
						}
						if(WQ.entry[index].fill_l1d)
						{
							upper_level_dcache[writeback_cpu]->return_data(&WQ.entry[index]);
						}
					}
					else
					{
						if (WQ.entry[index].instruction)
							upper_level_icache[writeback_cpu]->return_data(&WQ.entry[index]);
						if (WQ.entry[index].is_data)
							upper_level_dcache[writeback_cpu]->return_data(&WQ.entry[index]);
					}
				}

				HIT[WQ.entry[index].type]++;
				ACCESS[WQ.entry[index].type]++;

				// remove this entry from WQ
				WQ.remove_queue(&WQ.entry[index]);
			}
			else { // writeback miss (or RFO miss for L1D)

				DP ( if (warmup_complete[writeback_cpu]) {
						cout << "[" << NAME << "] " << __func__ << " type: " << +WQ.entry[index].type << " miss";
						cout << " instr_id: " << WQ.entry[index].instr_id << " address: " << hex << WQ.entry[index].address;
						cout << " full_addr: " << WQ.entry[index].full_addr << dec;
						cout << " cycle: " << WQ.entry[index].event_cycle << endl; });

				if (cache_type == IS_L1D) { // RFO miss

					// check mshr
					uint8_t miss_handled = 1;
					int mshr_index = check_mshr(&WQ.entry[index]);

					if(mshr_index == -2)
					{
						// this is a data/instruction collision in the MSHR, so we have to wait before we can allocate this miss
						miss_handled = 0;
					}
					else if ((mshr_index == -1) && (MSHR.occupancy < MSHR_SIZE)) { // this is a new miss

						if(cache_type == IS_LLC)
						{
							// check to make sure the DRAM RQ has room for this LLC RFO miss
							if (lower_level->get_occupancy(1, WQ.entry[index].address) == lower_level->get_size(1, WQ.entry[index].address))
							{
								miss_handled = 0;
							}
							else
							{
								add_mshr(&WQ.entry[index]);
								lower_level->add_rq(&WQ.entry[index]);
							}
						}
						else
						{
							// add it to mshr (RFO miss)
							add_mshr(&WQ.entry[index]);

							// add it to the next level's read queue
							//if (lower_level) // L1D always has a lower level cache
							lower_level->add_rq(&WQ.entry[index]);
						}
					}
					else {
						if ((mshr_index == -1) && (MSHR.occupancy == MSHR_SIZE)) { // not enough MSHR resource

							// cannot handle miss request until one of MSHRs is available
							miss_handled = 0;
							STALL[WQ.entry[index].type]++;
						}
						else if (mshr_index != -1) { // already in-flight miss

							// update fill_level
							if (WQ.entry[index].fill_level < MSHR.entry[mshr_index].fill_level)
								MSHR.entry[mshr_index].fill_level = WQ.entry[index].fill_level;

							if((WQ.entry[index].fill_l1i) && (MSHR.entry[mshr_index].fill_l1i != 1))
							{
								MSHR.entry[mshr_index].fill_l1i = 1;
							}
							if((WQ.entry[index].fill_l1d) && (MSHR.entry[mshr_index].fill_l1d != 1))
							{
								MSHR.entry[mshr_index].fill_l1d = 1;
							}

							// update request
							if (MSHR.entry[mshr_index].type == PREFETCH) {
								uint8_t  prior_returned = MSHR.entry[mshr_index].returned;
								uint64_t prior_event_cycle = MSHR.entry[mshr_index].event_cycle;
								MSHR.entry[mshr_index] = WQ.entry[index];

								// in case request is already returned, we should keep event_cycle and retunred variables
								MSHR.entry[mshr_index].returned = prior_returned;
								MSHR.entry[mshr_index].event_cycle = prior_event_cycle;
							}

							MSHR_MERGED[WQ.entry[index].type]++;

							DP ( if (warmup_complete[writeback_cpu]) {
									cout << "[" << NAME << "] " << __func__ << " mshr merged";
									cout << " instr_id: " << WQ.entry[index].instr_id << " prior_id: " << MSHR.entry[mshr_index].instr_id; 
									cout << " address: " << hex << WQ.entry[index].address;
									cout << " full_addr: " << WQ.entry[index].full_addr << dec;
									cout << " cycle: " << WQ.entry[index].event_cycle << endl; });
						}
						else { // WE SHOULD NOT REACH HERE
							cerr << "[" << NAME << "] MSHR errors" << endl;
							assert(0);
						}
					}

					if (miss_handled) {

						MISS[WQ.entry[index].type]++;
						ACCESS[WQ.entry[index].type]++;

						// remove this entry from WQ
						WQ.remove_queue(&WQ.entry[index]);
					}

				}
				else {
					// find victim
					uint32_t set = get_set(WQ.entry[index].address), way;
					if (cache_type == IS_LLC) {
						way = llc_find_victim(writeback_cpu, WQ.entry[index].instr_id, set, block[set], WQ.entry[index].ip, WQ.entry[index].full_addr, WQ.entry[index].type);
					}
					else
						way = find_victim(writeback_cpu, WQ.entry[index].instr_id, set, block[set], WQ.entry[index].ip, WQ.entry[index].full_addr, WQ.entry[index].type);

#ifdef LLC_BYPASS
					if ((cache_type == IS_LLC) && (way == LLC_WAY)) {
						cerr << "LLC bypassing for writebacks is not allowed!" << endl;
						assert(0);
					}
#endif

					uint8_t  do_fill = 1;

					// is this dirty?
					if (block[set][way].dirty) {

						// check if the lower level WQ has enough room to keep this writeback request
						if (lower_level) { 
							if (lower_level->get_occupancy(2, block[set][way].address) == lower_level->get_size(2, block[set][way].address)) {

								// lower level WQ is full, cannot replace this victim
								do_fill = 0;
								lower_level->increment_WQ_FULL(block[set][way].address);
								STALL[WQ.entry[index].type]++;

								DP ( if (warmup_complete[writeback_cpu]) {
										cout << "[" << NAME << "] " << __func__ << "do_fill: " << +do_fill;
										cout << " lower level wq is full!" << " fill_addr: " << hex << WQ.entry[index].address;
										cout << " victim_addr: " << block[set][way].tag << dec << endl; });
							}
							else { 
								PACKET writeback_packet;

								writeback_packet.fill_level = fill_level << 1;
								writeback_packet.cpu = writeback_cpu;
								writeback_packet.address = block[set][way].address;
								writeback_packet.full_addr = block[set][way].full_addr;
								writeback_packet.data = block[set][way].data;
								writeback_packet.instr_id = WQ.entry[index].instr_id;
								writeback_packet.ip = 0;
								writeback_packet.type = WRITEBACK;
								writeback_packet.event_cycle = current_core_cycle[writeback_cpu];

								lower_level->add_wq(&writeback_packet);
							}
						}
#ifdef SANITY_CHECK
						else {
							// sanity check
							if (cache_type != IS_STLB)
								assert(0);
						}
#endif
					}

					if (do_fill) {
						// update prefetcher
						if (cache_type == IS_L1I)
							l1i_prefetcher_cache_fill(writeback_cpu, ((WQ.entry[index].ip)>>LOG2_BLOCK_SIZE)<<LOG2_BLOCK_SIZE, set, way, 0, ((block[set][way].ip)>>LOG2_BLOCK_SIZE)<<LOG2_BLOCK_SIZE);
						if (cache_type == IS_L1D)
							l1d_prefetcher_cache_fill(WQ.entry[index].full_addr, set, way, 0, block[set][way].address<<LOG2_BLOCK_SIZE, WQ.entry[index].pf_metadata);
						else if (cache_type == IS_L2C)
							WQ.entry[index].pf_metadata = l2c_prefetcher_cache_fill(WQ.entry[index].address<<LOG2_BLOCK_SIZE, set, way, 0,
									block[set][way].address<<LOG2_BLOCK_SIZE, WQ.entry[index].pf_metadata);
						if (cache_type == IS_LLC)
						{
							cpu = writeback_cpu;
							WQ.entry[index].pf_metadata =llc_prefetcher_cache_fill(WQ.entry[index].address<<LOG2_BLOCK_SIZE, set, way, 0,
									block[set][way].address<<LOG2_BLOCK_SIZE, WQ.entry[index].pf_metadata);
							cpu = 0;
						}

						// update replacement policy
						if (cache_type == IS_LLC) {
							llc_update_replacement_state(writeback_cpu, set, way, WQ.entry[index].full_addr, WQ.entry[index].ip, block[set][way].full_addr, WQ.entry[index].type, 0);
						}
						else
							update_replacement_state(writeback_cpu, set, way, WQ.entry[index].full_addr, WQ.entry[index].ip, block[set][way].full_addr, WQ.entry[index].type, 0);

						// COLLECT STATS
						sim_miss[writeback_cpu][WQ.entry[index].type]++;
						sim_access[writeback_cpu][WQ.entry[index].type]++;

						fill_cache(set, way, &WQ.entry[index]);

						// mark dirty
						block[set][way].dirty = 1; 

						// check fill level
						if (WQ.entry[index].fill_level < fill_level) {

							if(fill_level == FILL_L2)
							{
								if(WQ.entry[index].fill_l1i)
								{
									upper_level_icache[writeback_cpu]->return_data(&WQ.entry[index]);
								}
								if(WQ.entry[index].fill_l1d)
								{
									upper_level_dcache[writeback_cpu]->return_data(&WQ.entry[index]);
								}
							}
							else
							{
								if (WQ.entry[index].instruction)
									upper_level_icache[writeback_cpu]->return_data(&WQ.entry[index]);
								if (WQ.entry[index].is_data)
									upper_level_dcache[writeback_cpu]->return_data(&WQ.entry[index]);
							}
						}

						MISS[WQ.entry[index].type]++;
						ACCESS[WQ.entry[index].type]++;

						// remove this entry from WQ
						WQ.remove_queue(&WQ.entry[index]);
					}
				}
			}
		}
	}

	void CACHE::handle_read()
	{
		// handle read
		for (uint32_t i=0; i<MAX_READ; i++) {

			uint32_t read_cpu = RQ.entry[RQ.head].cpu;
			if (read_cpu == NUM_CPUS)
				return;

			// handle the oldest entry
			if ((RQ.entry[RQ.head].event_cycle <= current_core_cycle[read_cpu]) && (RQ.occupancy > 0)) {
				int index = RQ.head;

				if (RQ.entry[index].canceled || RQ.entry[index].is_losing_path) {
					lamp_system.record_late_response_ignored(read_cpu, &RQ.entry[index]);
					RQ.remove_queue(&RQ.entry[index]);
					reads_available_this_cycle--;
					if (reads_available_this_cycle == 0)
						return;
					continue;
				}

				if (knob_traffic_only_packets && RQ.entry[index].traffic_only) {
					if (RQ.entry[index].traffic_target_fill_level <= fill_level) {
						if (RQ.entry[index].fill_level < fill_level) {
							if (fill_level == FILL_L2) {
								if (RQ.entry[index].fill_l1i)
									upper_level_icache[read_cpu]->return_data(&RQ.entry[index]);
								if (RQ.entry[index].fill_l1d)
									upper_level_dcache[read_cpu]->return_data(&RQ.entry[index]);
							} else {
								upper_level_dcache[read_cpu]->return_data(&RQ.entry[index]);
							}
						}
						RQ.remove_queue(&RQ.entry[index]);
						reads_available_this_cycle--;
					} else {
						uint8_t miss_handled = 1;
						int mshr_index = check_mshr(&RQ.entry[index]);

						if (mshr_index == -2) {
							miss_handled = 0;
						} else if ((mshr_index == -1) && (MSHR.occupancy < MSHR_SIZE)) {
							if (lower_level) {
								if (lower_level->get_occupancy(1, RQ.entry[index].address) == lower_level->get_size(1, RQ.entry[index].address)) {
									miss_handled = 0;
								} else {
									add_mshr(&RQ.entry[index]);
									lower_level->add_rq(&RQ.entry[index]);
								}
							} else {
								add_mshr(&RQ.entry[index]);
							}
						} else if ((mshr_index == -1) && (MSHR.occupancy == MSHR_SIZE)) {
							miss_handled = 0;
						} else if (mshr_index != -1) {
							if (RQ.entry[index].fill_level < MSHR.entry[mshr_index].fill_level)
								MSHR.entry[mshr_index].fill_level = RQ.entry[index].fill_level;
							if ((RQ.entry[index].fill_l1i) && (MSHR.entry[mshr_index].fill_l1i != 1))
								MSHR.entry[mshr_index].fill_l1i = 1;
							if ((RQ.entry[index].fill_l1d) && (MSHR.entry[mshr_index].fill_l1d != 1))
								MSHR.entry[mshr_index].fill_l1d = 1;
						}

						if (miss_handled) {
							RQ.remove_queue(&RQ.entry[index]);
							reads_available_this_cycle--;
						}
					}

					if (reads_available_this_cycle == 0)
						return;
					continue;
				}

				// access cache
				uint32_t set = get_set(RQ.entry[index].address);
				int way = check_hit(&RQ.entry[index]);

				if (knob_debug_cache && cache_type >= IS_STLB) {
					uint64_t p_addr = (cache_type == IS_STLB) ? (RQ.entry[index].address << LOG2_PAGE_SIZE) : (RQ.entry[index].address << LOG2_BLOCK_SIZE);
					uint64_t v_addr = RQ.entry[index].full_addr ? RQ.entry[index].full_addr : p_addr;
					int is_miss = (way >= 0) ? 0 : 1;
					print_cache_activity(RQ.entry[index].event_cycle, current_core_cycle[read_cpu],
					                     get_cache_name(NAME, cache_type, read_cpu), "read", is_miss, MSHR.occupancy, RQ.occupancy,
					                     p_addr, v_addr, RQ.entry[index].instr_id, get_packet_type_name(RQ.entry[index]));
				}

				//if (cache_type == IS_ITLB)
				//	ooo_cpu[0].STLB.code_footprint.insert(make_pair(RQ.entry[index].address, 1));


				if (way >= 0) { // read hit
					mark_cache_access(set, way, RQ.entry[index].type, RQ.entry[index].full_addr);

					if (cache_type == IS_ITLB) {
						RQ.entry[index].instruction_pa = block[set][way].data;
						if (PROCESSED.occupancy < PROCESSED.SIZE)
							PROCESSED.add_queue(&RQ.entry[index]);
					}
					else if (cache_type == IS_DTLB) {
						RQ.entry[index].data_pa = block[set][way].data;
						if (PROCESSED.occupancy < PROCESSED.SIZE)
							PROCESSED.add_queue(&RQ.entry[index]);
					}
					else if (cache_type == IS_STLB){
						vpn_history.insert(RQ.entry[index].address);
						if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
							uint64_t ignored_ppn;
							uint64_t hit_vpn = RQ.entry[index].address;
							uint64_t hit_full_addr = RQ.entry[index].full_addr ? RQ.entry[index].full_addr : hit_vpn;
							if (stlb_block_lookup(hit_vpn, hit_full_addr, &ignored_ppn)) {
								stlb_block_hits++;
							} else {
								stlb_block_misses++;
								stlb_block_fill(read_cpu, hit_vpn, hit_full_addr, 0, 1, RQ.entry[index].ip);
							}
							for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
								if (!shadow_stlb_multi[k].lookup(hit_vpn)) {
									shadow_stlb_multi[k].fill_if_missing(read_cpu, hit_vpn, 0, 1);
								}
							}
						}
						if (stlb_block_mode == STLB_BLOCK_DECOUPLED && !knob_stlb_oracle) {
							// Commit demand PTE hit in the decoupled STLB (updates PTE & Sector LRU
							// and demand lookup counters exactly once per committed STLB hit).
							uint64_t hit_vpn = 0;
							uint16_t hit_asid = 0;
							extract_stlb_vpn_and_asid(&RQ.entry[index], hit_vpn, hit_asid);
							const safar::LookupResponse resp = decoupled_stlb.lookup(hit_vpn, hit_asid, current_core_cycle[read_cpu]);
							assert(resp.result == safar::LookupResult::PTE_HIT);
							stlb_block_hits++;
							RQ.entry[index].data = resp.ppn;
						}
						if (stlb_block_mode == STLB_BLOCK_SEZNEC && !knob_stlb_oracle) {
							uint64_t hit_vpn = 0;
							uint16_t hit_asid = 0;
							extract_stlb_vpn_and_asid(&RQ.entry[index], hit_vpn, hit_asid);
							const seznec::SeznecLookupResponse resp = seznec_stlb.lookup(hit_vpn, hit_asid, current_core_cycle[read_cpu]);
							assert(resp.result == seznec::LookupResult::PTE_HIT);
							stlb_block_hits++;
							RQ.entry[index].data = resp.ppn;
						}
						if (stlb_block_mode == STLB_BLOCK_ANALYSIS && !knob_stlb_oracle) {
							if (block[set][way].stlb_poll_spec) {
								stlb_pollution.record_spec_pte_hit();
								block[set][way].stlb_poll_spec = 0;
							}
							if (block[set][way].stlb_poll_demand_id != 0 && !block[set][way].stlb_poll_demand_reused) {
								block[set][way].stlb_poll_demand_reused = 1;
								stlb_pollution.on_demand_pte_reused(block[set][way].stlb_poll_demand_id);
							}
						}
						stlb_pollution.on_demand_access(RQ.entry[index].address, /*eval_hit=*/true);

						if (stlb_block_mode != STLB_BLOCK_DETAIL && stlb_block_mode != STLB_BLOCK_SPARSITY && stlb_block_mode != STLB_BLOCK_DECOUPLED && stlb_block_mode != STLB_BLOCK_SEZNEC && !knob_stlb_oracle)
							RQ.entry[index].data = block[set][way].data;

						if (stlb_block_mode != STLB_BLOCK_DETAIL && stlb_block_mode != STLB_BLOCK_SPARSITY && stlb_block_mode != STLB_BLOCK_DECOUPLED && stlb_block_mode != STLB_BLOCK_SEZNEC && !knob_stlb_oracle && current_core_cycle[read_cpu] < block[set][way].stalls)
							add_stall_prefetch(block[set][way].stalls-current_core_cycle[read_cpu], read_cpu);
					}
					else if (cache_type == IS_L1I) {
						if (PROCESSED.occupancy < PROCESSED.SIZE)
							PROCESSED.add_queue(&RQ.entry[index]);
					}
					//else if (cache_type == IS_L1D)
					else if ((cache_type == IS_L1D) && (RQ.entry[index].type != PREFETCH) && !RQ.entry[index].is_ptw) {
						if (PROCESSED.occupancy < PROCESSED.SIZE)
							PROCESSED.add_queue(&RQ.entry[index]);
					}

					// update prefetcher on load instruction
					if (RQ.entry[index].type == LOAD) {
						if(cache_type == IS_L1I)
							l1i_prefetcher_cache_operate(read_cpu, RQ.entry[index].ip, 1, block[set][way].prefetch);
						if (cache_type == IS_L1D) 
							l1d_prefetcher_operate(RQ.entry[index].full_addr, RQ.entry[index].ip, 1, RQ.entry[index].type);
						else if (cache_type == IS_L2C)
							l2c_prefetcher_operate(block[set][way].address<<LOG2_BLOCK_SIZE, RQ.entry[index].ip, 1, RQ.entry[index].type, 0);
						else if (cache_type == IS_LLC)
						{
							cpu = read_cpu;
							llc_prefetcher_operate(block[set][way].address<<LOG2_BLOCK_SIZE, RQ.entry[index].ip, 1, RQ.entry[index].type, 0);
							cpu = 0;
						}
					}

					// update replacement policy
					if (cache_type == IS_LLC) {
						llc_update_replacement_state(read_cpu, set, way, block[set][way].full_addr, RQ.entry[index].ip, 0, RQ.entry[index].type, 1);

					}
					else
						update_replacement_state(read_cpu, set, way, block[set][way].full_addr, RQ.entry[index].ip, 0, RQ.entry[index].type, 1);

					// COLLECT STATS
					uint32_t s_type_hit = stat_type(RQ.entry[index]);
					sim_hit[read_cpu][s_type_hit]++;
					sim_access[read_cpu][s_type_hit]++;
					if (RQ.entry[index].trans_sub_type) {
						sim_trans_hit[read_cpu][RQ.entry[index].trans_sub_type]++;
						sim_trans_access[read_cpu][RQ.entry[index].trans_sub_type]++;
					}

					if (cache_type == IS_L1D) RQ.entry[index].hit_where = 1;
					else if (cache_type == IS_L2C) RQ.entry[index].hit_where = 2;
					else if (cache_type == IS_LLC) RQ.entry[index].hit_where = 3;

					// check fill level
					if (RQ.entry[index].fill_level < fill_level) {

						if(fill_level == FILL_L2)
						{
							if(RQ.entry[index].fill_l1i)
							{
								upper_level_icache[read_cpu]->return_data(&RQ.entry[index]);
							}
							if(RQ.entry[index].fill_l1d)
							{
								upper_level_dcache[read_cpu]->return_data(&RQ.entry[index]);
							}
						}
						else
						{
							if (RQ.entry[index].instruction)
								upper_level_icache[read_cpu]->return_data(&RQ.entry[index]);
							if (RQ.entry[index].is_data)
								upper_level_dcache[read_cpu]->return_data(&RQ.entry[index]);
						}
					}

					if (RQ.entry[index].is_ptw && RQ.entry[index].trans_sub_type != TRANS_SUBTYPE_NONE && RQ.entry[index].fill_level == fill_level) {
						if (knob_realistic_ptw) {
							lamp_system.on_translation_packet_return(&RQ.entry[index], cache_type, (cache_type == IS_L1D ? 1 : (cache_type == IS_L2C ? 2 : 3)));
						}
					}

					// update prefetch stats and reset prefetch bit
					if (block[set][way].prefetch) {
						pf_useful++;
						block[set][way].prefetch = 0;
					}
					block[set][way].used = 1;

					HIT[s_type_hit]++;
					ACCESS[s_type_hit]++;

					// remove this entry from RQ
					RQ.remove_queue(&RQ.entry[index]);
					reads_available_this_cycle--;
				}
				else { // read miss
					if (cache_type == IS_LLC && RQ.entry[index].lamp_no_dram) {
						sim_miss[read_cpu][TRANSLATION]++;
						sim_access[read_cpu][TRANSLATION]++;
						sim_trans_miss[read_cpu][TRANS_SUBTYPE_LAMP]++;
						sim_trans_access[read_cpu][TRANS_SUBTYPE_LAMP]++;
						MISS[TRANSLATION]++;
						ACCESS[TRANSLATION]++;
						if (knob_realistic_ptw) {
							lamp_system.on_lamp_miss(read_cpu, RQ.entry[index].trans_id);
							for (uint64_t mid : RQ.entry[index].merged_trans_ids) {
								if (mid != 0 && mid != RQ.entry[index].trans_id)
									lamp_system.on_lamp_miss(read_cpu, mid);
							}
						}
						RQ.remove_queue(&RQ.entry[index]);
						reads_available_this_cycle--;
						if (reads_available_this_cycle == 0)
							return;
						continue;
					}

					DP ( if (warmup_complete[read_cpu]) {
							cout << "[" << NAME << "] " << __func__ << " read miss";
							cout << " instr_id: " << RQ.entry[index].instr_id << " address: " << hex << RQ.entry[index].address;
							cout << " full_addr: " << RQ.entry[index].full_addr << dec;
							cout << " cycle: " << RQ.entry[index].event_cycle << endl; });

					// check mshr
					uint8_t miss_handled = 1;
					int mshr_index = check_mshr(&RQ.entry[index]);

					if(mshr_index == -2)
					{
						// this is a data/instruction collision in the MSHR, so we have to wait before we can allocate this miss
						miss_handled = 0;
					}
					else if ((mshr_index == -1) && (MSHR.occupancy < MSHR_SIZE)) { // this is a new miss

						if(cache_type == IS_LLC)
						{
							// check to make sure the DRAM RQ has room for this LLC read miss
							if (lower_level->get_occupancy(1, RQ.entry[index].address) == lower_level->get_size(1, RQ.entry[index].address))
							{
								miss_handled = 0;
							}
							else
							{
								add_mshr(&RQ.entry[index]);
								if(lower_level)
								{
									lower_level->add_rq(&RQ.entry[index]);
								}
							}
						}
						else
						{
							add_mshr(&RQ.entry[index]);

							if (lower_level) {
								if (RQ.entry[index].trans_sub_type == TRANS_SUBTYPE_LAMP && read_cpu < lamp_system.stats.size()) {
									if (cache_type == IS_L1D) lamp_system.stats[read_cpu].lamp_extra_l2_accesses++;
									else if (cache_type == IS_L2C) lamp_system.stats[read_cpu].lamp_extra_llc_accesses++;
								}
								lower_level->add_rq(&RQ.entry[index]);
							}
							else {
								if (cache_type == IS_STLB || cache_type == IS_ITLB || cache_type == IS_DTLB) {
									handle_translation_miss(index);
								}
							}
						}
					}
					else {
						if ((mshr_index == -1) && (MSHR.occupancy == MSHR_SIZE)) { // not enough MSHR resource

							// cannot handle miss request until one of MSHRs is available
							miss_handled = 0;
							STALL[stat_type(RQ.entry[index])]++;
						}
						else if (mshr_index != -1) { // already in-flight miss

							// mark merged consumer
							if (RQ.entry[index].type == RFO) {

								if (RQ.entry[index].tlb_access) {
									uint32_t sq_index = RQ.entry[index].sq_index;
									MSHR.entry[mshr_index].store_merged = 1;
									MSHR.entry[mshr_index].sq_index_depend_on_me.insert (sq_index);
									MSHR.entry[mshr_index].sq_index_depend_on_me.join (RQ.entry[index].sq_index_depend_on_me, SQ_SIZE);
								}

								if (RQ.entry[index].load_merged) {
									//uint32_t lq_index = RQ.entry[index].lq_index; 
									MSHR.entry[mshr_index].load_merged = 1;
									//MSHR.entry[mshr_index].lq_index_depend_on_me[lq_index] = 1;
									MSHR.entry[mshr_index].lq_index_depend_on_me.join (RQ.entry[index].lq_index_depend_on_me, LQ_SIZE);
								}
							}
							else {
								if (RQ.entry[index].instruction) {
									uint32_t rob_index = RQ.entry[index].rob_index;
									MSHR.entry[mshr_index].instruction = 1; // add as instruction type
									MSHR.entry[mshr_index].instr_merged = 1;
									MSHR.entry[mshr_index].rob_index_depend_on_me.insert (rob_index);

									DP (if (warmup_complete[MSHR.entry[mshr_index].cpu]) {
											cout << "[INSTR_MERGED] " << __func__ << " cpu: " << MSHR.entry[mshr_index].cpu << " instr_id: " << MSHR.entry[mshr_index].instr_id;
											cout << " merged rob_index: " << rob_index << " instr_id: " << RQ.entry[index].instr_id << endl; });

									if (RQ.entry[index].instr_merged) {
										MSHR.entry[mshr_index].rob_index_depend_on_me.join (RQ.entry[index].rob_index_depend_on_me, ROB_SIZE);
										DP (if (warmup_complete[MSHR.entry[mshr_index].cpu]) {
												cout << "[INSTR_MERGED] " << __func__ << " cpu: " << MSHR.entry[mshr_index].cpu << " instr_id: " << MSHR.entry[mshr_index].instr_id;
												cout << " merged rob_index: " << i << " instr_id: N/A" << endl; });
									}
								}
								else 
								{
									uint32_t lq_index = RQ.entry[index].lq_index;
									MSHR.entry[mshr_index].is_data = 1; // add as data type
									MSHR.entry[mshr_index].load_merged = 1;
									MSHR.entry[mshr_index].lq_index_depend_on_me.insert (lq_index);

									DP (if (warmup_complete[read_cpu]) {
											cout << "[DATA_MERGED] " << __func__ << " cpu: " << read_cpu << " instr_id: " << RQ.entry[index].instr_id;
											cout << " merged rob_index: " << RQ.entry[index].rob_index << " instr_id: " << RQ.entry[index].instr_id << " lq_index: " << RQ.entry[index].lq_index << endl; });
									MSHR.entry[mshr_index].lq_index_depend_on_me.join (RQ.entry[index].lq_index_depend_on_me, LQ_SIZE);
									if (RQ.entry[index].store_merged) {
										MSHR.entry[mshr_index].store_merged = 1;
										MSHR.entry[mshr_index].sq_index_depend_on_me.join (RQ.entry[index].sq_index_depend_on_me, SQ_SIZE);
									}
								}
							}

							// update fill_level
							if (RQ.entry[index].fill_level < MSHR.entry[mshr_index].fill_level)
								MSHR.entry[mshr_index].fill_level = RQ.entry[index].fill_level;

							if((RQ.entry[index].fill_l1i) && (MSHR.entry[mshr_index].fill_l1i != 1))
							{
								MSHR.entry[mshr_index].fill_l1i = 1;
							}
							if((RQ.entry[index].fill_l1d) && (MSHR.entry[mshr_index].fill_l1d != 1))
							{
								MSHR.entry[mshr_index].fill_l1d = 1;
							}

							// Preserve merged translation transaction IDs
							if (RQ.entry[index].trans_id != 0) {
								if (MSHR.entry[mshr_index].trans_id == 0) {
									MSHR.entry[mshr_index].trans_id = RQ.entry[index].trans_id;
									MSHR.entry[mshr_index].is_ptw = RQ.entry[index].is_ptw;
									MSHR.entry[mshr_index].trans_sub_type = RQ.entry[index].trans_sub_type;
								} else if (MSHR.entry[mshr_index].trans_id != RQ.entry[index].trans_id) {
									MSHR.entry[mshr_index].merged_trans_ids.push_back(RQ.entry[index].trans_id);
								}
								for (uint64_t mid : RQ.entry[index].merged_trans_ids) {
									if (mid != 0 && mid != MSHR.entry[mshr_index].trans_id) {
										MSHR.entry[mshr_index].merged_trans_ids.push_back(mid);
									}
								}
							}

							// If a live, non-canceled request merges into this MSHR, clear cancellation
							if (!RQ.entry[index].canceled && !RQ.entry[index].is_losing_path) {
								MSHR.entry[mshr_index].canceled = 0;
								MSHR.entry[mshr_index].is_losing_path = 0;
							}

							// update request
							if (MSHR.entry[mshr_index].type == PREFETCH) {
								uint8_t  prior_returned = MSHR.entry[mshr_index].returned;
								uint64_t prior_event_cycle = MSHR.entry[mshr_index].event_cycle;
								uint8_t  prior_hit_where = MSHR.entry[mshr_index].hit_where;
								auto     prior_merged_tids = MSHR.entry[mshr_index].merged_trans_ids;
								uint64_t prior_trans_id = MSHR.entry[mshr_index].trans_id;
								uint8_t  prior_is_ptw = MSHR.entry[mshr_index].is_ptw;
								uint8_t  prior_sub_type = MSHR.entry[mshr_index].trans_sub_type;
								MSHR.entry[mshr_index] = RQ.entry[index];

								// in case request is already returned, we should keep event_cycle and retunred variables
								MSHR.entry[mshr_index].returned = prior_returned;
								MSHR.entry[mshr_index].event_cycle = prior_event_cycle;
								if (prior_hit_where != 0)
									MSHR.entry[mshr_index].hit_where = prior_hit_where;
								if (MSHR.entry[mshr_index].trans_id == 0 && prior_trans_id != 0) {
									MSHR.entry[mshr_index].trans_id = prior_trans_id;
									MSHR.entry[mshr_index].is_ptw = prior_is_ptw;
									MSHR.entry[mshr_index].trans_sub_type = prior_sub_type;
								}
								for (uint64_t mid : prior_merged_tids) {
									if (mid != 0 && mid != MSHR.entry[mshr_index].trans_id)
										MSHR.entry[mshr_index].merged_trans_ids.push_back(mid);
								}
							}

							MSHR_MERGED[stat_type(RQ.entry[index])]++;

							DP ( if (warmup_complete[read_cpu]) {
									cout << "[" << NAME << "] " << __func__ << " mshr merged";
									cout << " instr_id: " << RQ.entry[index].instr_id << " prior_id: " << MSHR.entry[mshr_index].instr_id; 
									cout << " address: " << hex << RQ.entry[index].address;
									cout << " full_addr: " << RQ.entry[index].full_addr << dec;
									cout << " cycle: " << RQ.entry[index].event_cycle << endl; });
						}
						else { // WE SHOULD NOT REACH HERE
							cerr << "[" << NAME << "] MSHR errors" << endl;
							assert(0);
						}
					}

					if (miss_handled) {
						// update prefetcher on load instruction
						if (RQ.entry[index].type == LOAD) {
							if(cache_type == IS_L1I)
								l1i_prefetcher_cache_operate(read_cpu, RQ.entry[index].ip, 0, 0);
							if (cache_type == IS_L1D) 
								l1d_prefetcher_operate(RQ.entry[index].full_addr, RQ.entry[index].ip, 0, RQ.entry[index].type);
							if (cache_type == IS_L2C)
								l2c_prefetcher_operate(RQ.entry[index].address<<LOG2_BLOCK_SIZE, RQ.entry[index].ip, 0, RQ.entry[index].type, 0);
							if (cache_type == IS_LLC)
							{
								cpu = read_cpu;
								llc_prefetcher_operate(RQ.entry[index].address<<LOG2_BLOCK_SIZE, RQ.entry[index].ip, 0, RQ.entry[index].type, 0);
								cpu = 0;
							}
						}

						uint32_t s_type_miss = stat_type(RQ.entry[index]);
						MISS[s_type_miss]++;
						ACCESS[s_type_miss]++;
						if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_DECOUPLED && !knob_stlb_oracle) {
							// Commit demand STLB miss (distinguishes SECTOR_HIT_PTE_MISS vs SECTOR_MISS)
							// once the request is accepted by an MSHR (never double-counted on MSHR stalls).
							uint64_t miss_vpn = 0;
							uint16_t miss_asid = 0;
							extract_stlb_vpn_and_asid(&RQ.entry[index], miss_vpn, miss_asid);
							const safar::LookupResponse resp = decoupled_stlb.lookup(miss_vpn, miss_asid, current_core_cycle[read_cpu]);
							assert(resp.result != safar::LookupResult::PTE_HIT);
							stlb_block_misses++;
						}
						if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_SEZNEC && !knob_stlb_oracle) {
							uint64_t miss_vpn = 0;
							uint16_t miss_asid = 0;
							extract_stlb_vpn_and_asid(&RQ.entry[index], miss_vpn, miss_asid);
							const seznec::SeznecLookupResponse resp = seznec_stlb.lookup(miss_vpn, miss_asid, current_core_cycle[read_cpu]);
							assert(resp.result != seznec::LookupResult::PTE_HIT);
							stlb_block_misses++;
						}
						if (cache_type == IS_STLB) {
							stlb_pollution.on_demand_access(RQ.entry[index].address, /*eval_hit=*/false);
						}

						// remove this entry from RQ
						RQ.remove_queue(&RQ.entry[index]);
						reads_available_this_cycle--;
					}
				}
			}
			else
			{
				return;
			}

			if(reads_available_this_cycle == 0)
			{
				return;
			}
		}
	}

	void CACHE::handle_prefetch()
	{
		// handle prefetch

		for (uint32_t i=0; i<MAX_READ; i++) {

			uint32_t prefetch_cpu = PQ.entry[PQ.head].cpu;
			if (prefetch_cpu == NUM_CPUS)
				return;

			// handle the oldest entry
			if ((PQ.entry[PQ.head].event_cycle <= current_core_cycle[prefetch_cpu]) && (PQ.occupancy > 0)) {
				int index = PQ.head;

				// access cache
				uint32_t set = get_set(PQ.entry[index].address);
				int way = check_hit(&PQ.entry[index]);

				if (way >= 0) { // prefetch hit
					mark_cache_access(set, way, PQ.entry[index].type, PQ.entry[index].full_addr);

					// update replacement policy
					if (cache_type == IS_LLC) {
						llc_update_replacement_state(prefetch_cpu, set, way, block[set][way].full_addr, PQ.entry[index].ip, 0, PQ.entry[index].type, 1);

					}
					else
						update_replacement_state(prefetch_cpu, set, way, block[set][way].full_addr, PQ.entry[index].ip, 0, PQ.entry[index].type, 1);

					// COLLECT STATS
					sim_hit[prefetch_cpu][PQ.entry[index].type]++;
					sim_access[prefetch_cpu][PQ.entry[index].type]++;

					// run prefetcher on prefetches from higher caches
					if(PQ.entry[index].pf_origin_level < fill_level)
					{
						if (cache_type == IS_L1D)
							l1d_prefetcher_operate(PQ.entry[index].full_addr, PQ.entry[index].ip, 1, PREFETCH);
						else if (cache_type == IS_L2C)
							PQ.entry[index].pf_metadata = l2c_prefetcher_operate(block[set][way].address<<LOG2_BLOCK_SIZE, PQ.entry[index].ip, 1, PREFETCH, PQ.entry[index].pf_metadata);
						else if (cache_type == IS_LLC)
						{
							cpu = prefetch_cpu;
							PQ.entry[index].pf_metadata = llc_prefetcher_operate(block[set][way].address<<LOG2_BLOCK_SIZE, PQ.entry[index].ip, 1, PREFETCH, PQ.entry[index].pf_metadata);
							cpu = 0;
						}
					}

					// check fill level
					if (PQ.entry[index].fill_level < fill_level) {

						if(fill_level == FILL_L2)
						{
							if(PQ.entry[index].fill_l1i)
							{
								upper_level_icache[prefetch_cpu]->return_data(&PQ.entry[index]);
							}
							if(PQ.entry[index].fill_l1d)
							{
								upper_level_dcache[prefetch_cpu]->return_data(&PQ.entry[index]);
							}
						}
						else
						{
							if (PQ.entry[index].instruction)
								upper_level_icache[prefetch_cpu]->return_data(&PQ.entry[index]);
							if (PQ.entry[index].is_data)
								upper_level_dcache[prefetch_cpu]->return_data(&PQ.entry[index]);
						}
					}

					HIT[PQ.entry[index].type]++;
					ACCESS[PQ.entry[index].type]++;

					// remove this entry from PQ
					PQ.remove_queue(&PQ.entry[index]);
					reads_available_this_cycle--;
				}
				else { // prefetch miss

					DP ( if (warmup_complete[prefetch_cpu]) {
							cout << "[" << NAME << "] " << __func__ << " prefetch miss";
							cout << " instr_id: " << PQ.entry[index].instr_id << " address: " << hex << PQ.entry[index].address;
							cout << " full_addr: " << PQ.entry[index].full_addr << dec << " fill_level: " << PQ.entry[index].fill_level;
							cout << " cycle: " << PQ.entry[index].event_cycle << endl; });

					// check mshr
					uint8_t miss_handled = 1;
					int mshr_index = check_mshr(&PQ.entry[index]);

					if(mshr_index == -2)
					{
						// this is a data/instruction collision in the MSHR, so we have to wait before we can allocate this miss
						miss_handled = 0;
					}
					else if ((mshr_index == -1) && (MSHR.occupancy < MSHR_SIZE)) { // this is a new miss

						DP ( if (warmup_complete[PQ.entry[index].cpu]) {
								cout << "[" << NAME << "_PQ] " <<  __func__ << " want to add instr_id: " << PQ.entry[index].instr_id << " address: " << hex << PQ.entry[index].address;
								cout << " full_addr: " << PQ.entry[index].full_addr << dec;
								cout << " occupancy: " << lower_level->get_occupancy(3, PQ.entry[index].address) << " SIZE: " << lower_level->get_size(3, PQ.entry[index].address) << endl; });

						// first check if the lower level PQ is full or not
						// this is possible since multiple prefetchers can exist at each level of caches
						if (lower_level) {
							if (cache_type == IS_LLC) {
								if (lower_level->get_occupancy(1, PQ.entry[index].address) == lower_level->get_size(1, PQ.entry[index].address))
									miss_handled = 0;
								else {

									// run prefetcher on prefetches from higher caches
									if(PQ.entry[index].pf_origin_level < fill_level)
									{
										if (cache_type == IS_LLC)
										{
											cpu = prefetch_cpu;
											PQ.entry[index].pf_metadata = llc_prefetcher_operate(PQ.entry[index].address<<LOG2_BLOCK_SIZE, PQ.entry[index].ip, 0, PREFETCH, PQ.entry[index].pf_metadata);
											cpu = 0;
										}
									}

									// add it to MSHRs if this prefetch miss will be filled to this cache level
									if (PQ.entry[index].fill_level <= fill_level)
										add_mshr(&PQ.entry[index]);

									lower_level->add_rq(&PQ.entry[index]); // add it to the DRAM RQ
								}
							}
							else {
								if (lower_level->get_occupancy(3, PQ.entry[index].address) == lower_level->get_size(3, PQ.entry[index].address))
									miss_handled = 0;
								else {

									// run prefetcher on prefetches from higher caches
									if(PQ.entry[index].pf_origin_level < fill_level)
									{
										if (cache_type == IS_L1D)
											l1d_prefetcher_operate(PQ.entry[index].full_addr, PQ.entry[index].ip, 0, PREFETCH);
										if (cache_type == IS_L2C)
											PQ.entry[index].pf_metadata = l2c_prefetcher_operate(PQ.entry[index].address<<LOG2_BLOCK_SIZE, PQ.entry[index].ip, 0, PREFETCH, PQ.entry[index].pf_metadata);
									}

									// add it to MSHRs if this prefetch miss will be filled to this cache level
									if (PQ.entry[index].fill_level <= fill_level)
										add_mshr(&PQ.entry[index]);

									lower_level->add_pq(&PQ.entry[index]); // add it to the DRAM RQ
								}
							}
						}
					}
					else {
						if ((mshr_index == -1) && (MSHR.occupancy == MSHR_SIZE)) { // not enough MSHR resource

							// TODO: should we allow prefetching with lower fill level at this case?

							// cannot handle miss request until one of MSHRs is available
							miss_handled = 0;
							STALL[PQ.entry[index].type]++;
						}
						else if (mshr_index != -1) { // already in-flight miss

							// no need to update request except fill_level
							// update fill_level
							if (PQ.entry[index].fill_level < MSHR.entry[mshr_index].fill_level)
								MSHR.entry[mshr_index].fill_level = PQ.entry[index].fill_level;

							if((PQ.entry[index].fill_l1i) && (MSHR.entry[mshr_index].fill_l1i != 1))
							{
								MSHR.entry[mshr_index].fill_l1i = 1;
							}
							if((PQ.entry[index].fill_l1d) && (MSHR.entry[mshr_index].fill_l1d != 1))
							{
								MSHR.entry[mshr_index].fill_l1d = 1;
							}

							MSHR_MERGED[PQ.entry[index].type]++;

							DP ( if (warmup_complete[prefetch_cpu]) {
									cout << "[" << NAME << "] " << __func__ << " mshr merged";
									cout << " instr_id: " << PQ.entry[index].instr_id << " prior_id: " << MSHR.entry[mshr_index].instr_id; 
									cout << " address: " << hex << PQ.entry[index].address;
									cout << " full_addr: " << PQ.entry[index].full_addr << dec << " fill_level: " << MSHR.entry[mshr_index].fill_level;
									cout << " cycle: " << MSHR.entry[mshr_index].event_cycle << endl; });
						}
						else { // WE SHOULD NOT REACH HERE
							cerr << "[" << NAME << "] MSHR errors" << endl;
							assert(0);
						}
					}

					if (miss_handled) {

						DP ( if (warmup_complete[prefetch_cpu]) {
								cout << "[" << NAME << "] " << __func__ << " prefetch miss handled";
								cout << " instr_id: " << PQ.entry[index].instr_id << " address: " << hex << PQ.entry[index].address;
								cout << " full_addr: " << PQ.entry[index].full_addr << dec << " fill_level: " << PQ.entry[index].fill_level;
								cout << " cycle: " << PQ.entry[index].event_cycle << endl; });

						MISS[PQ.entry[index].type]++;
						ACCESS[PQ.entry[index].type]++;

						// remove this entry from PQ
						PQ.remove_queue(&PQ.entry[index]);
						reads_available_this_cycle--;
					}
				}
			}
			else
			{
				return;
			}

			if(reads_available_this_cycle == 0)
			{
				return;
			}
		}
	}

	void CACHE::operate()
	{
		handle_fill();
		handle_writeback();
		reads_available_this_cycle = MAX_READ;
		handle_read();

		if (PQ.occupancy && (reads_available_this_cycle > 0))
			if(cache_type != IS_STLB)
				handle_prefetch();
	}

	uint32_t CACHE::get_set(uint64_t address)
	{
		return (uint32_t) (address & ((1 << lg2(NUM_SET)) - 1)); 
	}

	static uint32_t footprint_size(uint8_t mask)
	{
		uint32_t footprint = 0;
		for (; mask; mask >>= 1)
			footprint += mask & 1;
		return footprint;
	}

	static uint32_t rrc_bucket(uint64_t count)
	{
		uint32_t bucket = 0;
		uint64_t bound = 1;
		while (bound < count && bucket < 5) {
			bound <<= 1;
			bucket++;
		}
		return bucket;
	}

	void CACHE::record_footprint_on_eviction(uint32_t set, uint32_t way)
	{
		// executes for baseline-tlb, l1, l2, llc
		BLOCK &victim = block[set][way];
		if (!victim.valid)
			return;

		// LAMP: If an L1D (when knob_ptw_start_level == 1), L2C, or LLC cache block being evicted holds a VA-tagged leaf-PTE line,
		// increment the core's leaf-PTE eviction counter (lamp_pte_evictions)
		if ((cache_type == IS_L2C || cache_type == IS_LLC || (knob_ptw_start_level == 1 && cache_type == IS_L1D)) && victim.is_leaf_pte) {
			if (victim.cpu < lamp_system.stats.size())
				lamp_system.stats[victim.cpu].lamp_pte_evictions++;
		}

		uint8_t masks[4] = {victim.access_footprint[LOAD], victim.access_footprint[RFO],
			victim.access_footprint[PREFETCH], victim.translation_footprint};
		for (uint32_t type = 0; type < 4; ++type) {
			const uint32_t entries = footprint_size(masks[type]);
			if (entries) {
				footprint[type][entries - 1]++;
				footprint_evictions[type]++;
			}
		}

		// for l1/l2/llc
		const uint32_t translation_entries = footprint_size(victim.translation_footprint);
		uint64_t ptes_per_page = PAGE_SIZE / 8;
		uint64_t log2_ptes = lg2(ptes_per_page);
		int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;
		int leaf_ptw = walk_depth - 1;
		if (victim.ptw_level == leaf_ptw && (cache_type == IS_L1D || cache_type == IS_L2C || cache_type == IS_LLC)) {
			uint64_t cr3 = 0x200000;
			uint64_t base_pt_offset = cr3;
			for (int j = 1; j < walk_depth; j++) {
				uint64_t multiplier = 1;
				for (int k = 0; k < walk_depth - j; k++) multiplier *= ptes_per_page;
				base_pt_offset += multiplier * 8;
			}
			uint64_t pte_address = victim.address << LOG2_BLOCK_SIZE;
			if (pte_address >= base_pt_offset) {
				uint64_t vpage = (pte_address - base_pt_offset) / 8;
				uint64_t base_vpage = vpage & ~7ULL;
				uint32_t owner_cpu = victim.cpu;
				uint32_t valid_count = 0;
				for (uint32_t i = 0; i < 8; ++i) {
					uint64_t ppn;
					if (lookup_allocated_pte(owner_cpu, base_vpage + i, &ppn))
						valid_count++;
				}
				if (valid_count == 0 && translation_entries > 0) {
					valid_count_zero_events++;
				}
				translation_valid_entries_on_eviction[valid_count]++;
				translation_valid_footprint_matrix[valid_count][translation_entries]++;
			}
		}

		// l2/llc
		if (victim.translation_rereference_count && translation_entries &&
		    (cache_type == IS_L2C || cache_type == IS_LLC)) {
			const uint32_t bucket = rrc_bucket(victim.translation_rereference_count);
			// rrc x footprint
			translation_rrc_footprint[bucket][translation_entries - 1]++;
			// rrc
			rrc[bucket]++;
		}

		// TLB re-reference count (recorded on entry eviction from block[set][way])
		if (cache_type == IS_ITLB || cache_type == IS_DTLB || cache_type == IS_STLB) {
			if (victim.rereference_count) {
				const uint32_t bucket = rrc_bucket(victim.rereference_count);
				rrc[bucket]++;
			}
		}
		
		victim.rereference_count = 0;
		victim.ptw_level = UINT8_MAX;
		victim.translation_footprint = 0;
		victim.translation_rereference_count = 0;
		for (uint32_t type = 0; type < 3; ++type)
			victim.access_footprint[type] = 0;
		// LAMP: Clear all leaf-PTE metadata fields on the evicted cache block so a subsequent
		// data fill into this way does not inherit stale leaf-PTE tags or valid bitmaps
		victim.is_leaf_pte = 0;
		victim.pte_group = 0;
		victim.cr3_or_asid = 0;
		victim.leaf_pte_valid = 0;
		for (int i = 0; i < 8; ++i)
			victim.leaf_ptes[i] = 0;
	}

	void CACHE::flush_stat_counters()
	{
		in_flush_on_end = true;
		for (uint32_t set = 0; set < NUM_SET; ++set) {
			for (uint32_t way = 0; way < NUM_WAY; ++way) {
				if (block[set][way].valid)
					record_footprint_on_eviction(set, way);
				if (stlb_block && stlb_block[set][way].valid_mask)
					evict_stlb_block(stlb_block[set][way]);
			}
		}
		if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_ANALYSIS) {
			for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
				shadow_stlb_multi[k].flush_all();
			}
		}
		if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			decoupled_stlb.flush_all(current_core_cycle[cpu]);
		}
		if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_SEZNEC) {
			seznec_stlb.flush_all(current_core_cycle[cpu]);
		}
	}

	void CACHE::mark_translation_access(uint32_t set, uint32_t way, uint64_t pte_address, uint8_t ptw_level, bool rereference)
	{
		uint64_t ptes_per_page = PAGE_SIZE / 8;
		uint64_t log2_ptes = lg2(ptes_per_page);
		int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;
		int leaf_ptw = walk_depth - 1;

		assert(ptw_level < walk_depth);
		block[set][way].ptw_level = ptw_level;
		// Only the leaf PT contains translation PTEs. Upper-level radix entries
		// retain their level metadata but must not contribute to translation
		// footprint or translation re-reference metrics.
		if (ptw_level != leaf_ptw)
			return;
		block[set][way].translation_footprint |= 1u << ((pte_address >> 3) & 7);
		if (rereference) {
			block[set][way].rereference_count++;
			block[set][way].translation_rereference_count++;
		} else {
			block[set][way].rereference_count = 0;
			block[set][way].translation_rereference_count = 0;
		}
	}

	void CACHE::mark_cache_access(uint32_t set, uint32_t way, uint8_t type, uint64_t byte_address, bool rereference)
	{
		if ((cache_type == IS_L1D || cache_type == IS_L2C || cache_type == IS_LLC) && type <= PREFETCH)
			block[set][way].access_footprint[type] |= 1u << ((byte_address >> 3) & 7);
		if (rereference)
			block[set][way].rereference_count++;
	}

	constexpr uint32_t CACHE::SHADOW_STLB_PTE_SIZES[3];

	// =========================================================================
	// Unified Cross-Design STLB Pollution Tracker
	// =========================================================================

	void CACHE::StlbPollutionTracker::init(uint32_t sets, uint32_t ways)
	{
		ref_num_sets = sets ? sets : 1u;
		ref_num_ways = ways ? ways : 1u;
		ref_set_mask = (1u << lg2(ref_num_sets)) - 1u;
		ref_sets.assign(ref_num_sets, std::vector<RefEntry>(ref_num_ways));
		for (uint32_t s = 0; s < ref_num_sets; ++s) {
			for (uint32_t w = 0; w < ref_num_ways; ++w) {
				ref_sets[s][w].valid = false;
				ref_sets[s][w].tag = 0;
				ref_sets[s][w].lru = w;
			}
		}
		reset_stats();
	}

	void CACHE::StlbPollutionTracker::reset_stats()
	{
		// Reset ROI counters and displacement filters while preserving warm
		// entries in the equal-capacity demand-only reference STLB.
		displaced_by_spec_vpns.clear();
		next_demand_id = 1;
		live_victims_by_demand_id.clear();
		live_evictor_by_victim.clear();
		live_victim_misses_by_id.clear();
		displaced_by_dead_vpns.clear();
		demand_accesses = 0;
		eval_hits = 0;
		eval_misses = 0;
		baseline_hits = 0;
		baseline_misses = 0;
		induced_pollution_misses = 0;
		saved_misses = 0;
		direct_spec_displacements = 0;
		direct_pollution_misses = 0;
		spec_ptes_inserted = 0;
		spec_ptes_hit = 0;
		spec_ptes_evicted_unused = 0;
		demand_ptes_evicted = 0;
		dead_demand_evictions = 0;
		dead_entry_displacements = 0;
		dead_entry_pollution_misses = 0;
	}

	bool CACHE::StlbPollutionTracker::ref_lookup_and_touch(uint64_t key)
	{
		if (ref_sets.empty()) return false;
		const uint32_t s = ref_set_index(key);
		auto &ways = ref_sets[s];
		for (uint32_t w = 0; w < ref_num_ways; ++w) {
			if (ways[w].valid && ways[w].tag == key) {
				const uint32_t old_lru = ways[w].lru;
				for (uint32_t o = 0; o < ref_num_ways; ++o) {
					if (ways[o].lru < old_lru) ways[o].lru++;
				}
				ways[w].lru = 0;
				return true;
			}
		}
		return false;
	}

	void CACHE::StlbPollutionTracker::ref_insert(uint64_t key)
	{
		if (ref_sets.empty()) return;
		const uint32_t s = ref_set_index(key);
		auto &ways = ref_sets[s];

		// If already resident, just promote to MRU without evicting another entry.
		uint32_t target_way = ref_num_ways;
		uint32_t invalid_way = ref_num_ways;
		uint32_t lru_way = 0;
		for (uint32_t w = 0; w < ref_num_ways; ++w) {
			if (ways[w].valid && ways[w].tag == key) {
				target_way = w;
				break;
			}
			if (!ways[w].valid && invalid_way == ref_num_ways) {
				invalid_way = w;
			}
			if (ways[w].lru == ref_num_ways - 1u) {
				lru_way = w;
			}
		}
		if (target_way == ref_num_ways) {
			target_way = (invalid_way != ref_num_ways) ? invalid_way : lru_way;
		}

		const uint32_t old_lru = ways[target_way].lru;
		for (uint32_t o = 0; o < ref_num_ways; ++o) {
			if (ways[o].lru < old_lru) ways[o].lru++;
		}
		ways[target_way].valid = true;
		ways[target_way].tag = key;
		ways[target_way].lru = 0;
	}

	void CACHE::StlbPollutionTracker::on_demand_access(uint64_t vpn_key, bool eval_hit)
	{
		demand_accesses++;
		const bool base_hit = ref_lookup_and_touch(vpn_key);
		if (base_hit) baseline_hits++;
		else          baseline_misses++;

		if (eval_hit) {
			eval_hits++;
			displaced_by_spec_vpns.erase(vpn_key);
			displaced_by_dead_vpns.erase(vpn_key);
			live_evictor_by_victim.erase(vpn_key);
			if (!base_hit) {
				// Evaluated STLB saved a miss that demand-only baseline would have suffered;
				// install into reference STLB so subsequent hits are not double-counted.
				saved_misses++;
				ref_insert(vpn_key);
			}
		} else {
			eval_misses++;
			if (displaced_by_spec_vpns.erase(vpn_key) > 0u) {
				direct_pollution_misses++;
			}
			if (displaced_by_dead_vpns.erase(vpn_key) > 0u) {
				dead_entry_pollution_misses++;
			} else {
				auto it = live_evictor_by_victim.find(vpn_key);
				if (it != live_evictor_by_victim.end()) {
					live_victim_misses_by_id[it->second]++;
					live_evictor_by_victim.erase(it);
				}
			}
			if (base_hit) {
				// Evaluated STLB missed while equal-capacity demand-only LRU STLB hit.
				induced_pollution_misses++;
			}
		}
	}

	void CACHE::StlbPollutionTracker::on_demand_fill(uint64_t vpn_key)
	{
		displaced_by_spec_vpns.erase(vpn_key);
		displaced_by_dead_vpns.erase(vpn_key);
		live_evictor_by_victim.erase(vpn_key);
		ref_insert(vpn_key);
	}

	void CACHE::StlbPollutionTracker::on_invalidate(uint64_t vpn_key)
	{
		if (ref_sets.empty()) return;
		const uint32_t s = ref_set_index(vpn_key);
		auto &ways = ref_sets[s];
		for (uint32_t w = 0; w < ref_num_ways; ++w) {
			if (ways[w].valid && ways[w].tag == vpn_key) {
				ways[w].valid = false;
				break;
			}
		}
	}

	void CACHE::StlbPollutionTracker::record_direct_spec_displacement(uint64_t victim_vpn_key)
	{
		direct_spec_displacements++;
		displaced_by_spec_vpns.insert(victim_vpn_key);
	}

	void CACHE::StlbPollutionTracker::clear_displaced(uint64_t vpn_key)
	{
		displaced_by_spec_vpns.erase(vpn_key);
		displaced_by_dead_vpns.erase(vpn_key);
		live_evictor_by_victim.erase(vpn_key);
	}

	uint64_t CACHE::StlbPollutionTracker::on_demand_pte_installed(const std::vector<uint64_t> &evicted_victim_vpns)
	{
		const uint64_t id = next_demand_id++;
		if (!evicted_victim_vpns.empty()) {
			std::vector<uint64_t> &vlist = live_victims_by_demand_id[id];
			vlist.reserve(evicted_victim_vpns.size());
			for (uint64_t vk : evicted_victim_vpns) {
				displaced_by_dead_vpns.erase(vk);
				live_evictor_by_victim[vk] = id;
				vlist.push_back(vk);
			}
		}
		return id;
	}

	void CACHE::StlbPollutionTracker::on_demand_pte_reused(uint64_t demand_id)
	{
		if (demand_id == 0) return;
		auto vit = live_victims_by_demand_id.find(demand_id);
		if (vit != live_victims_by_demand_id.end()) {
			for (uint64_t vk : vit->second) {
				auto eit = live_evictor_by_victim.find(vk);
				if (eit != live_evictor_by_victim.end() && eit->second == demand_id) {
					live_evictor_by_victim.erase(eit);
				}
			}
			live_victims_by_demand_id.erase(vit);
		}
		live_victim_misses_by_id.erase(demand_id);
	}

	void CACHE::StlbPollutionTracker::on_demand_pte_invalidated(uint64_t demand_id)
	{
		on_demand_pte_reused(demand_id);
	}

	void CACHE::StlbPollutionTracker::on_demand_pte_evicted(uint64_t demand_id, bool was_reused)
	{
		if (demand_id == 0) return;
		demand_ptes_evicted++;
		if (was_reused) {
			on_demand_pte_reused(demand_id);
			return;
		}
		dead_demand_evictions++;

		auto mit = live_victim_misses_by_id.find(demand_id);
		if (mit != live_victim_misses_by_id.end()) {
			dead_entry_displacements    += mit->second;
			dead_entry_pollution_misses += mit->second;
			live_victim_misses_by_id.erase(mit);
		}

		auto vit = live_victims_by_demand_id.find(demand_id);
		if (vit != live_victims_by_demand_id.end()) {
			for (uint64_t vk : vit->second) {
				auto eit = live_evictor_by_victim.find(vk);
				if (eit != live_evictor_by_victim.end() && eit->second == demand_id) {
					live_evictor_by_victim.erase(eit);
					displaced_by_dead_vpns.insert(vk);
					dead_entry_displacements++;
				}
			}
			live_victims_by_demand_id.erase(vit);
		}
	}

	void CACHE::StlbPollutionTracker::record_spec_pte_inserted(uint64_t n)
	{
		spec_ptes_inserted += n;
	}

	void CACHE::StlbPollutionTracker::record_spec_pte_hit(uint64_t n)
	{
		spec_ptes_hit += n;
	}

	void CACHE::StlbPollutionTracker::record_spec_pte_evicted_unused(uint64_t n)
	{
		spec_ptes_evicted_unused += n;
	}

	void CACHE::StlbPollutionTracker::sync_from_decoupled(const safar::DecoupledSTLBStats &ds)
	{
		direct_spec_displacements   = ds.spec_displaced_ptes;
		direct_pollution_misses     = ds.direct_pollution_misses;
		spec_ptes_inserted          = ds.spec_ptes_inserted;
		spec_ptes_hit               = ds.spec_ptes_hit;
		spec_ptes_evicted_unused    = ds.spec_ptes_evicted_unused;
		demand_ptes_evicted         = ds.demand_ptes_evicted;
		dead_demand_evictions       = ds.dead_demand_evictions;
		dead_entry_displacements    = ds.dead_entry_displacements;
		dead_entry_pollution_misses = ds.dead_entry_pollution_misses;
	}

	void CACHE::StlbPollutionTracker::sync_from_seznec(const seznec::SeznecSTLBStats &ss)
	{
		direct_spec_displacements   = ss.spec_displaced_ptes;
		direct_pollution_misses     = ss.direct_pollution_misses;
		spec_ptes_inserted          = ss.spec_ptes_inserted;
		spec_ptes_hit               = ss.spec_ptes_hit;
		spec_ptes_evicted_unused    = ss.spec_ptes_evicted_unused;
	}

	void CACHE::init_stlb_pollution()
	{
		uint32_t ref_sets_cnt = NUM_SET;
		uint32_t ref_ways_cnt = NUM_WAY;
		if (stlb_block_mode == STLB_BLOCK_DETAIL || stlb_block_mode == STLB_BLOCK_SPARSITY) {
			// Equal total PTE capacity at 1 PTE/entry (e.g. 64*4 = 256 sets x 6 ways = 1536 PTEs).
			ref_sets_cnt = NUM_SET * STLB_PTES_PER_BLOCK;
			ref_ways_cnt = NUM_WAY;
		} else if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			const uint32_t total_ptes = decoupled_stlb.config().num_sets * decoupled_stlb.config().num_data_ways;
			if (total_ptes == NUM_SET * NUM_WAY) {
				ref_sets_cnt = NUM_SET;
				ref_ways_cnt = NUM_WAY;
			} else if (NUM_WAY > 0 && (total_ptes % NUM_WAY) == 0) {
				ref_sets_cnt = total_ptes / NUM_WAY;
				ref_ways_cnt = NUM_WAY;
			} else {
				ref_sets_cnt = decoupled_stlb.config().num_sets;
				ref_ways_cnt = decoupled_stlb.config().num_data_ways;
			}
		} else if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
			const uint32_t total_ptes = seznec_stlb.config().total_pte_capacity();
			if (total_ptes == NUM_SET * NUM_WAY) {
				ref_sets_cnt = NUM_SET;
				ref_ways_cnt = NUM_WAY;
			} else if (NUM_WAY > 0 && (total_ptes % NUM_WAY) == 0) {
				ref_sets_cnt = total_ptes / NUM_WAY;
				ref_ways_cnt = NUM_WAY;
			} else {
				ref_sets_cnt = seznec_stlb.config().num_sets;
				ref_ways_cnt = seznec_stlb.config().total_data_ways_per_set();
			}
		}
		stlb_pollution.init(ref_sets_cnt, ref_ways_cnt);
	}

	void CACHE::ShadowStlbBlock::init(uint32_t base_sets, uint32_t ways, uint32_t ptes)
	{
		ptes_per_block = ptes;
		num_sets = (base_sets >= ptes) ? (base_sets / ptes) : 1;
		num_ways = ways;
		sets.assign(num_sets, std::vector<ShadowStlbEntry>(num_ways));
		for (uint32_t s = 0; s < num_sets; ++s) {
			for (uint32_t w = 0; w < num_ways; ++w) {
				sets[s][w].lru = w;
				sets[s][w].rrpv = stlb_rrip_max();
			}
		}
		reset_stats();
	}

	void CACHE::ShadowStlbBlock::reset_stats()
	{
		hits = 0;
		misses = 0;
		evictions = 0;
		prefilled_ptes_total = 0;
		prefilled_ptes_hit = 0;
		prefilled_ptes_evicted_unused = 0;
		for (int i = 0; i < 8; ++i) footprint[i] = 0;
		for (int i = 0; i < 9; ++i) {
			valid_entries_on_eviction[i] = 0;
			for (int j = 0; j < 9; ++j) valid_footprint_matrix[i][j] = 0;
		}
		for (int i = 0; i < 6; ++i) rrc[i] = 0;
		for (int b = 0; b < 3; ++b)
			for (int r = 0; r < 7; ++r)
				for (int fp = 0; fp < 8; ++fp)
					non_compulsory_rrc_footprint[b][r][fp] = 0;
		for (uint32_t s = 0; s < num_sets; ++s) {
			for (uint32_t w = 0; w < num_ways; ++w) {
				sets[s][w].accessed_mask = 0;
				sets[s][w].roi_prefilled_mask = 0;
				sets[s][w].rereference_count = 0;
				sets[s][w].non_compulsory_hit_where = 0;
			}
		}
	}

	bool CACHE::ShadowStlbBlock::lookup(uint64_t vpn, bool update_lru)
	{
		if (num_sets == 0 || ptes_per_block == 0) return false;
		const uint64_t block_vpn = vpn / ptes_per_block;
		const uint32_t offset = vpn % 8;
		const uint32_t set = static_cast<uint32_t>(block_vpn % num_sets);

		for (uint32_t way = 0; way < num_ways; ++way) {
			ShadowStlbEntry &entry = sets[set][way];
			if (entry.valid_mask && entry.tag == block_vpn) {
				for (uint32_t s = 0; s < ptes_per_block; ++s) {
					if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
						if (entry.prefilled_mask & (1u << s)) {
							prefilled_ptes_hit++;
							entry.prefilled_mask &= ~(1u << s);
						}
						entry.roi_prefilled_mask &= ~(1u << s);
						entry.accessed_mask |= (1u << s);
						entry.rereference_count++;
						if (update_lru) {
							if (stlb_repl_policy == STLB_REPL_RRIP) {
								entry.rrpv = 0;
							} else {
								for (uint32_t other = 0; other < num_ways; ++other)
									if (sets[set][other].lru < entry.lru) sets[set][other].lru++;
								entry.lru = 0;
							}
						}
						hits++;
						return true;
					}
				}
			}
		}
		misses++;
		return false;
	}

	void CACHE::ShadowStlbBlock::fill_if_missing(uint32_t owner_cpu, uint64_t vpn, uint8_t hit_where, uint8_t is_non_compulsory)
	{
		if (num_sets == 0 || ptes_per_block == 0) return;
		const uint64_t block_vpn = vpn / ptes_per_block;
		const uint32_t req_offset = vpn % 8;
		const uint32_t set = static_cast<uint32_t>(block_vpn % num_sets);

		int existing_way = -1;
		int invalid_way = -1;
		int lru_way = -1;
		for (uint32_t w = 0; w < num_ways; ++w) {
			if (sets[set][w].valid_mask && sets[set][w].tag == block_vpn) {
				existing_way = static_cast<int>(w);
				break;
			}
			if (!sets[set][w].valid_mask && invalid_way == -1) {
				invalid_way = static_cast<int>(w);
			}
			if (sets[set][w].lru == num_ways - 1) {
				lru_way = static_cast<int>(w);
			}
		}

		// If the block already exists AND already contains req_offset, do not overwrite/reset it
		if (existing_way != -1) {
			ShadowStlbEntry &entry = sets[set][existing_way];
			for (uint32_t s = 0; s < ptes_per_block; ++s) {
				if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == req_offset) {
					return;
				}
			}
			// Block exists (same block_vpn) but req_offset was not yet allocated earlier:
			// fill only missing allocated slots within this sub-block without resetting existing slots
			if (entry.non_compulsory_hit_where == 0 && is_non_compulsory && hit_where >= 2 && hit_where <= 4) {
				entry.non_compulsory_hit_where = hit_where;
			}
			uint64_t block_vpn_addr = vpn / 8;
			for (uint32_t offset = 0; offset < 8; ++offset) {
				if ((ptes_per_block == 2 && (req_offset / 2) != (offset / 2)) ||
				    (ptes_per_block == 4 && (req_offset / 4) != (offset / 4))) {
					continue;
				}
				bool already_present = false;
				for (uint32_t s = 0; s < ptes_per_block; ++s) {
					if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
						already_present = true;
						break;
					}
				}
				if (already_present) continue;
				uint64_t ppn = 0;
				if (lookup_allocated_pte(owner_cpu, block_vpn_addr * 8 + offset, &ppn)) {
					for (uint32_t s = 0; s < ptes_per_block; ++s) {
						if (!(entry.valid_mask & (1u << s))) {
							entry.pte[s] = ppn;
							entry.entry_offset_in_block[s] = offset;
							entry.valid_mask |= (1u << s);
							if (offset == req_offset) {
								entry.accessed_mask |= (1u << s);
							} else {
								entry.prefilled_mask |= (1u << s);
								entry.roi_prefilled_mask |= (1u << s);
								prefilled_ptes_total++;
							}
							break;
						}
					}
				}
			}
			if (stlb_repl_policy == STLB_REPL_RRIP) {
				entry.rrpv = 0;
			} else {
				for (uint32_t other = 0; other < num_ways; ++other)
					if (other != static_cast<uint32_t>(existing_way) && sets[set][other].lru < entry.lru) sets[set][other].lru++;
				entry.lru = 0;
			}
			return;
		}

		// Allocate a new way (invalid or LRU/SRRIP victim)
		uint32_t way = 0;
		if (invalid_way != -1) {
			way = static_cast<uint32_t>(invalid_way);
		} else if (stlb_repl_policy == STLB_REPL_RRIP) {
			const uint8_t rmax = stlb_rrip_max();
			uint8_t max_rrpv = 0;
			for (uint32_t w = 0; w < num_ways; ++w) {
				if (sets[set][w].rrpv > max_rrpv) max_rrpv = sets[set][w].rrpv;
			}
			if (max_rrpv < rmax) {
				const uint8_t delta = static_cast<uint8_t>(rmax - max_rrpv);
				for (uint32_t w = 0; w < num_ways; ++w) {
					const uint32_t aged = static_cast<uint32_t>(sets[set][w].rrpv) + delta;
					sets[set][w].rrpv = (aged > rmax) ? rmax : static_cast<uint8_t>(aged);
				}
			}
			for (uint32_t w = 0; w < num_ways; ++w) {
				if (sets[set][w].rrpv == rmax) { way = w; break; }
			}
		} else {
			way = (lru_way != -1) ? static_cast<uint32_t>(lru_way) : 0u;
		}
		ShadowStlbEntry &entry = sets[set][way];
		if (entry.valid_mask) {
			evict(entry);
		}

		entry.tag = block_vpn;
		entry.valid_mask = 0;
		entry.accessed_mask = 0;
		entry.prefilled_mask = 0;
		entry.roi_prefilled_mask = 0;
		entry.rereference_count = 0;
		entry.non_compulsory_hit_where = (is_non_compulsory && hit_where >= 2 && hit_where <= 4) ? hit_where : 0;

		uint32_t sector_slot = 0;
		uint64_t block_vpn_addr = vpn / 8;
		for (uint32_t offset = 0; offset < 8 && sector_slot < ptes_per_block; ++offset) {
			if ((ptes_per_block == 2 && (req_offset / 2) != (offset / 2)) ||
			    (ptes_per_block == 4 && (req_offset / 4) != (offset / 4))) {
				continue;
			}
			uint64_t ppn = 0;
			if (lookup_allocated_pte(owner_cpu, block_vpn_addr * 8 + offset, &ppn)) {
				entry.pte[sector_slot] = ppn;
				entry.entry_offset_in_block[sector_slot] = offset;
				entry.valid_mask |= (1u << sector_slot);
				if (offset != req_offset) {
					entry.prefilled_mask |= (1u << sector_slot);
					entry.roi_prefilled_mask |= (1u << sector_slot);
					prefilled_ptes_total++;
				} else {
					entry.accessed_mask |= (1u << sector_slot);
				}
				sector_slot++;
			}
		}

		if (stlb_repl_policy == STLB_REPL_RRIP) {
			entry.rrpv = stlb_rrip_insert_long();
		} else {
			for (uint32_t other = 0; other < num_ways; ++other)
				if (other != way && sets[set][other].lru < entry.lru) sets[set][other].lru++;
			entry.lru = 0;
		}
	}

	void CACHE::ShadowStlbBlock::invalidate(uint64_t vpn)
	{
		if (num_sets == 0 || ptes_per_block == 0) return;
		const uint64_t block_vpn = vpn / ptes_per_block;
		const uint32_t offset = vpn % 8;
		const uint32_t set = static_cast<uint32_t>(block_vpn % num_sets);

		for (uint32_t way = 0; way < num_ways; ++way) {
			ShadowStlbEntry &entry = sets[set][way];
			if (entry.valid_mask && entry.tag == block_vpn) {
				for (uint32_t s = 0; s < ptes_per_block; ++s) {
					if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
						entry.valid_mask    &= ~(1u << s);
						entry.accessed_mask &= ~(1u << s);
						entry.prefilled_mask &= ~(1u << s);
						entry.roi_prefilled_mask &= ~(1u << s);
					}
				}
				if (!entry.valid_mask) {
					evict(entry);
				}
			}
		}
	}

	void CACHE::ShadowStlbBlock::evict(ShadowStlbEntry &entry, bool is_flush)
	{
		if (!is_flush && entry.roi_prefilled_mask) {
			prefilled_ptes_evicted_unused += footprint_size(entry.roi_prefilled_mask);
		}
		entry.roi_prefilled_mask = 0;

		uint8_t mask = entry.accessed_mask;
		if (!mask) {
			entry.non_compulsory_hit_where = 0;
			return;
		}
		uint32_t fp = 0;
		for (; mask; mask >>= 1) fp += mask & 1;
		footprint[fp - 1]++;
		evictions++;

		uint32_t valid_cnt = 0;
		for (uint32_t vmask = entry.valid_mask; vmask; vmask >>= 1) valid_cnt += vmask & 1;
		valid_entries_on_eviction[valid_cnt]++;
		valid_footprint_matrix[valid_cnt][fp]++;

		if (entry.non_compulsory_hit_where >= 2 && entry.non_compulsory_hit_where <= 4) {
			const uint32_t bound_idx = entry.non_compulsory_hit_where - 2;
			const uint32_t rrc_idx = entry.rereference_count ? (1 + rrc_bucket(entry.rereference_count)) : 0;
			non_compulsory_rrc_footprint[bound_idx][rrc_idx][fp - 1]++;
		}

		entry.accessed_mask = 0;
		entry.prefilled_mask = 0;
		entry.non_compulsory_hit_where = 0;

		if (entry.rereference_count) {
			rrc[rrc_bucket(entry.rereference_count)]++;
			entry.rereference_count = 0;
		}
	}

	void CACHE::ShadowStlbBlock::flush_all()
	{
		for (uint32_t s = 0; s < num_sets; ++s) {
			for (uint32_t w = 0; w < num_ways; ++w) {
				if (sets[s][w].valid_mask) {
					evict(sets[s][w], /*is_flush=*/true);
				}
			}
		}
	}

	uint32_t CACHE::stlb_block_select_victim(uint32_t set, int invalid_way, int lru_way)
	{
		if (invalid_way != -1) {
			return static_cast<uint32_t>(invalid_way);
		}
		if (stlb_repl_policy == STLB_REPL_RRIP) {
			const uint8_t rmax = stlb_rrip_max();
			uint8_t max_rrpv = 0;
			for (uint32_t w = 0; w < NUM_WAY; ++w) {
				if (stlb_block[set][w].rrpv > max_rrpv) {
					max_rrpv = stlb_block[set][w].rrpv;
				}
			}
			if (max_rrpv < rmax) {
				const uint8_t delta = static_cast<uint8_t>(rmax - max_rrpv);
				for (uint32_t w = 0; w < NUM_WAY; ++w) {
					const uint32_t aged = static_cast<uint32_t>(stlb_block[set][w].rrpv) + delta;
					stlb_block[set][w].rrpv = (aged > rmax) ? rmax : static_cast<uint8_t>(aged);
				}
			}
			for (uint32_t w = 0; w < NUM_WAY; ++w) {
				if (stlb_block[set][w].rrpv == rmax) {
					return w;
				}
			}
			return 0u;
		}
		return (lru_way != -1) ? static_cast<uint32_t>(lru_way) : 0u;
	}

	void CACHE::stlb_block_update_repl(uint32_t set, uint32_t way, bool is_hit)
	{
		STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
		if (stlb_repl_policy == STLB_REPL_RRIP) {
			entry.rrpv = is_hit ? 0u : stlb_rrip_insert_long();
		} else {
			for (uint32_t other = 0; other < NUM_WAY; ++other) {
				if (other != way && stlb_block[set][other].lru < entry.lru) {
					stlb_block[set][other].lru++;
				}
			}
			entry.lru = 0;
		}
	}

	bool CACHE::stlb_block_lookup(uint64_t vpn, uint64_t full_addr, uint64_t *ppn, bool update_lru)
	{
		if (stlb_block_mode == STLB_BLOCK_SPARSITY) {
			const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK; // STLB tag granularity (matches fill & invalidate)
			const uint32_t offset = vpn % 8;  // offset within the 64-byte leaf PT cache line
			const uint32_t set = get_set(block_vpn);
			for (uint32_t way = 0; way < NUM_WAY; ++way) {
				STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
				// stlb_sparsity lookup: Match block_vpn tag and search sector slots for matching entry_offset_in_block
				if (entry.valid_mask && entry.tag == block_vpn) {
					for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
						if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
							if (entry.prefilled_mask & (1u << s)) {
								stlb_sparsity_prefilled_ptes_hit++;
								entry.prefilled_mask &= ~(1u << s);
							}
							if (entry.pollution_spec_mask & (1u << s)) {
								stlb_pollution.record_spec_pte_hit();
								entry.pollution_spec_mask &= ~(1u << s);
							}
							if (entry.demand_id[s] != 0 && !(entry.demand_reused_mask & (1u << s))) {
								entry.demand_reused_mask |= (1u << s);
								stlb_pollution.on_demand_pte_reused(entry.demand_id[s]);
							}
							entry.accessed_mask |= 1u << s;
							entry.rereference_count++;
							*ppn = entry.pte[s];
							if (update_lru) {
								stlb_block_update_repl(set, way, /*is_hit=*/true);
							}
							sector_tracker.record_sector_access(set, block_vpn, 0);
							return true;
						}
					}
				}
			}
		} else {
			const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK; // STLB tag granularity (matches fill & invalidate)
			const uint32_t offset = vpn % 8;  // offset within the 64-byte leaf PT cache line
			const uint32_t set = get_set(block_vpn);
			for (uint32_t way = 0; way < NUM_WAY; ++way) {
				STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
				if (entry.valid_mask && entry.tag == block_vpn) {
					for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
						if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
							if (entry.prefilled_mask & (1u << s)) {
								if (stlb_block_mode == STLB_BLOCK_ANALYSIS)
									shadow_stlb_prefilled_ptes_hit++;
								else
									stlb_prefilled_ptes_hit++;
								entry.prefilled_mask &= ~(1u << s);
							}
							if (entry.pollution_spec_mask & (1u << s)) {
								if (stlb_block_mode == STLB_BLOCK_DETAIL)
									stlb_pollution.record_spec_pte_hit();
								entry.pollution_spec_mask &= ~(1u << s);
							}
							if (stlb_block_mode == STLB_BLOCK_DETAIL &&
							    entry.demand_id[s] != 0 && !(entry.demand_reused_mask & (1u << s))) {
								entry.demand_reused_mask |= (1u << s);
								stlb_pollution.on_demand_pte_reused(entry.demand_id[s]);
							}
							entry.accessed_mask |= 1u << s;
							entry.rereference_count++;
							*ppn = entry.pte[s];
							if (update_lru) {
								stlb_block_update_repl(set, way, /*is_hit=*/true);
							}
							sector_tracker.record_sector_access(set, block_vpn, 0);
							return true;
						}
					}
				}
			}
		}
		return false;
	}

	void CACHE::stlb_block_fill(uint32_t owner_cpu, uint64_t vpn, uint64_t full_addr, uint8_t hit_where, uint8_t is_non_compulsory, uint64_t ip)
	{
		if (stlb_block_mode == STLB_BLOCK_SPARSITY) {
			// stlb_sparsity fill:
			// Instead of fetching consecutive neighbouring PTEs, fetch p sector entries (STLB_PTES_PER_BLOCK)
			// prioritizing: 1. Requested PTE, 2. Previously accessed footprint PTEs in L2/LLC, 3. Left-over valid PTEs.
			// we storing STLB_PTES_PER_BLOCK in single line of stlb, new tag
			const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK; 
			// since leaf PT block holds 8 entries
			uint64_t leaf_ptblock_addr = vpn / 8;
			// 8 PTEs per PT block at leaf PT block
			const uint32_t req_offset = vpn % 8;
			const uint32_t set = get_set(block_vpn);

			// 1. Search for existing matching block entry
			int existing_way = -1;
			int invalid_way = -1;
			int lru_way = -1;
			for (uint32_t candidate = 0; candidate < NUM_WAY; ++candidate) {
				if (stlb_block[set][candidate].valid_mask && stlb_block[set][candidate].tag == block_vpn) {
					existing_way = candidate;
					break;
				}
				if (!stlb_block[set][candidate].valid_mask && invalid_way == -1) {
					invalid_way = candidate;
				}
				if (stlb_block[set][candidate].lru == NUM_WAY - 1) {
					lru_way = candidate;
				}
			}

			// CASE A: Block ALREADY EXISTS in STLB (but requested PTE slot is missing)
			if (existing_way != -1) {
				stlb_sparsity_existing_way_count++;
				STLB_BLOCK_ENTRY &entry = stlb_block[set][existing_way];
				if (entry.non_compulsory_hit_where == 0 && is_non_compulsory && hit_where >= 2 && hit_where <= 4) {
					entry.non_compulsory_hit_where = hit_where;
				}
				
				// Install req_offset into this existing block without replacing/resetting the block
				uint64_t req_ppn = 0;
				if (lookup_allocated_pte(owner_cpu, leaf_ptblock_addr * 8 + req_offset, &req_ppn)) {
					int target_slot = -1;
					// 1. First preference: an un-allocated (invalid) slot
					for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
						if (!(entry.valid_mask & (1u << s))) {
							target_slot = s;
							break;
						}
					}
					// 2. Second preference: replace an un-accessed slot
					if (target_slot == -1) {
						for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
							if (!(entry.accessed_mask & (1u << s))) {
								target_slot = s;
								break;
							}
						}
					}
					// 3. Fallback: randomly pick a slot to evict if all slots are occupied and accessed
					if (target_slot == -1) {
						target_slot = rand() % STLB_PTES_PER_BLOCK;
						stlb_sparsity_random_pte_evictions++;
					}

					std::vector<uint64_t> evicted_victims;
					if (entry.valid_mask & (1u << target_slot)) {
						const uint64_t v_vpn = ((entry.tag * STLB_PTES_PER_BLOCK) / 8ULL) * 8ULL + entry.entry_offset_in_block[target_slot];
						if (v_vpn != vpn) evicted_victims.push_back(v_vpn);
						if (entry.pollution_spec_mask & (1u << target_slot)) {
							stlb_pollution.record_spec_pte_evicted_unused();
						}
						if (entry.demand_id[target_slot] != 0) {
							stlb_pollution.on_demand_pte_evicted(entry.demand_id[target_slot],
							                                     (entry.demand_reused_mask & (1u << target_slot)) != 0);
						}
					}
					entry.pte[target_slot] = req_ppn;
					entry.entry_offset_in_block[target_slot] = req_offset;
					entry.valid_mask |= (1u << target_slot);
					entry.accessed_mask |= (1u << target_slot);
					entry.prefilled_mask &= ~(1u << target_slot);
					entry.pollution_spec_mask &= ~(1u << target_slot);
					entry.demand_reused_mask &= ~(1u << target_slot);
					entry.demand_id[target_slot] = stlb_pollution.on_demand_pte_installed(evicted_victims);
				}

				// Update replacement state for existing block (sector hit -> promote)
				stlb_block_update_repl(set, static_cast<uint32_t>(existing_way), /*is_hit=*/true);
				sector_tracker.record_sector_access(set, block_vpn, hit_where);
				return;
			}

			// CASE B: Block does NOT exist in STLB -> Select way for new entry
			uint32_t way = stlb_block_select_victim(set, invalid_way, lru_way);
			if (invalid_way != -1) {
				stlb_sparsity_invalid_way_count++;
			} else {
				stlb_sparsity_lru_way_count++;
			}

			STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
			std::vector<uint64_t> evicted_victims;
			if (entry.valid_mask) {
				const uint64_t vbase = ((entry.tag * STLB_PTES_PER_BLOCK) / 8ULL) * 8ULL;
				for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
					if (entry.valid_mask & (1u << s)) {
						const uint64_t v_vpn = vbase + entry.entry_offset_in_block[s];
						if (v_vpn != vpn) evicted_victims.push_back(v_vpn);
					}
				}
				evict_stlb_block(entry);
			}

			entry.tag = block_vpn;
			entry.valid_mask = 0;
			entry.accessed_mask = 0;
			entry.prefilled_mask = 0;
			entry.pollution_spec_mask = 0;
			entry.demand_reused_mask = 0;
			for (int s = 0; s < STLB_PTES_PER_BLOCK; ++s) entry.demand_id[s] = 0;
			entry.rereference_count = 0;
			entry.non_compulsory_hit_where = (is_non_compulsory && hit_where >= 2 && hit_where <= 4) ? hit_where : 0;
			entry.ip = ip;

			// SAFAR Cost Predictor: query prediction at sector installation
			bool pred = sector_tracker.cost_predictor.predict(block_vpn);
			entry.predicted_costly = pred;
			bool valid_source = (hit_where >= 2 && hit_where <= 4);
			entry.prediction_valid = valid_source;
			entry.leaf_source = valid_source ? hit_where : 0;
			sector_tracker.cost_predictor.record_installation(valid_source, block_vpn);

			// Record histogram for hit_where location used as filter source
			uint8_t hit_loc = (hit_where <= 4) ? hit_where : 4;
			stlb_sparsity_hit_where[hit_loc]++;

			// Check L2C / LLC footprint recorded earlier for this 8-PTE PT block
			uint64_t cr3 = 0x200000;
			uint64_t ptes_per_page = PAGE_SIZE / 8;
			uint64_t pte_mask = ptes_per_page - 1;
			uint64_t log2_ptes = lg2(ptes_per_page);
			
			int walk_depth = (48 - LOG2_PAGE_SIZE + log2_ptes - 1) / log2_ptes;
			int leaf_ptw = walk_depth - 1;

			uint64_t base_pt_offset = cr3;
			for (int j = 1; j < walk_depth; j++) {
				uint64_t multiplier = 1;
				for (int k = 0; k < walk_depth - j; k++) multiplier *= ptes_per_page;
				base_pt_offset += multiplier * 8;
			}

			// Byte address of the requested leaf PTE
			uint64_t index_offset = 0;
			for (int j = 0; j < walk_depth; j++) {
				uint64_t idx = (vpn >> (j * log2_ptes)) & pte_mask;
				uint64_t multiplier = 1;
				for (int k = 0; k < j; k++) multiplier *= ptes_per_page;
				index_offset += idx * multiplier * 8;
			}
			
			uint64_t pte_address = base_pt_offset + index_offset;

			uint8_t footprint_mask = 0;
			// Use hit_where information to decide footprint query order:
			// If hit_where == 3 (LLC hit) or 4 (DRAM hit / LLC fill), check LLC first since L2C entry may be newly allocated or absent,
			// while LLC contains the accumulated footprint history. Otherwise check L2C first, then LLC.
			if (hit_where == 3 || hit_where == 4) {
				// Query LLC first
				uint32_t llc_set = uncore.LLC.get_set(pte_address >> LOG2_BLOCK_SIZE);
				for (uint32_t w = 0; w < uncore.LLC.NUM_WAY; ++w) {
					if (uncore.LLC.block[llc_set][w].valid &&
					    uncore.LLC.block[llc_set][w].tag == (pte_address >> LOG2_BLOCK_SIZE) &&
					    uncore.LLC.block[llc_set][w].ptw_level == leaf_ptw) {
						footprint_mask = uncore.LLC.block[llc_set][w].translation_footprint;
						break;
					}
				}
				// Fallback to L2C if not found in LLC
				if (!footprint_mask) {
					uint32_t l2_set = ooo_cpu[owner_cpu].L2C.get_set(pte_address >> LOG2_BLOCK_SIZE);
					for (uint32_t w = 0; w < ooo_cpu[owner_cpu].L2C.NUM_WAY; ++w) {
						if (ooo_cpu[owner_cpu].L2C.block[l2_set][w].valid &&
						    ooo_cpu[owner_cpu].L2C.block[l2_set][w].tag == (pte_address >> LOG2_BLOCK_SIZE) &&
						    ooo_cpu[owner_cpu].L2C.block[l2_set][w].ptw_level == leaf_ptw) {
							footprint_mask = ooo_cpu[owner_cpu].L2C.block[l2_set][w].translation_footprint;
							break;
						}
					}
				}
			} else {
				// Query L2C first for translation_footprint
				uint32_t l2_set = ooo_cpu[owner_cpu].L2C.get_set(pte_address >> LOG2_BLOCK_SIZE);
				for (uint32_t w = 0; w < ooo_cpu[owner_cpu].L2C.NUM_WAY; ++w) {
					if (ooo_cpu[owner_cpu].L2C.block[l2_set][w].valid &&
					    ooo_cpu[owner_cpu].L2C.block[l2_set][w].tag == (pte_address >> LOG2_BLOCK_SIZE) &&
					    ooo_cpu[owner_cpu].L2C.block[l2_set][w].ptw_level == leaf_ptw) {
						footprint_mask = ooo_cpu[owner_cpu].L2C.block[l2_set][w].translation_footprint;
						break;
					}
				}
				// If not in L2C, query LLC
				if (!footprint_mask) {
					uint32_t llc_set = uncore.LLC.get_set(pte_address >> LOG2_BLOCK_SIZE);
					for (uint32_t w = 0; w < uncore.LLC.NUM_WAY; ++w) {
						if (uncore.LLC.block[llc_set][w].valid &&
						    uncore.LLC.block[llc_set][w].tag == (pte_address >> LOG2_BLOCK_SIZE) &&
						    uncore.LLC.block[llc_set][w].ptw_level == leaf_ptw) {
							footprint_mask = uncore.LLC.block[llc_set][w].translation_footprint;
							break;
						}
					}
				}
			}

			// Gather valid entries (0..7) in this 8-PTE PT block
			uint8_t valid_entries_mask = 0;
			uint64_t page_ppns[8] = {0};
			for (uint32_t offset = 0; offset < 8; ++offset) {
				uint64_t ppn;
				if (lookup_allocated_pte(owner_cpu, leaf_ptblock_addr * 8 + offset, &ppn)) {
					valid_entries_mask |= 1u << offset;
					page_ppns[offset] = ppn;
				}
			}

			uint32_t sector_slot = 0;
			uint8_t filled_offsets_mask = 0;

			// Step 1 (stlb_sparsity): Fill requested entry if valid into sector slot
			if (valid_entries_mask & (1u << req_offset)) {
				entry.pte[sector_slot] = page_ppns[req_offset];
				entry.entry_offset_in_block[sector_slot] = req_offset;
				entry.valid_mask |= 1u << sector_slot;
				entry.demand_id[sector_slot] = stlb_pollution.on_demand_pte_installed(evicted_victims);
				filled_offsets_mask |= 1u << req_offset;
				sector_slot++;
			}

			// Step 2 (stlb_sparsity): Fill footprint entries recorded earlier in L2/LLC from the same sub-block region
			for (uint32_t offset = 0; offset < 8 && sector_slot < STLB_PTES_PER_BLOCK; ++offset) {
				if (offset == req_offset) continue;
				if ((STLB_PTES_PER_BLOCK == 2 && (req_offset / 2) != (offset / 2)) ||
				    (STLB_PTES_PER_BLOCK == 4 && (req_offset / 4) != (offset / 4))) continue;

				if ((footprint_mask & (1u << offset)) && (valid_entries_mask & (1u << offset))) {
					entry.pte[sector_slot] = page_ppns[offset];
					entry.entry_offset_in_block[sector_slot] = offset;
					entry.valid_mask |= 1u << sector_slot;
					entry.prefilled_mask |= 1u << sector_slot;
					entry.pollution_spec_mask |= 1u << sector_slot;
					stlb_sparsity_prefilled_ptes_total++;
					stlb_pollution.record_spec_pte_inserted();
					stlb_pollution.clear_displaced(leaf_ptblock_addr * 8 + offset);
					filled_offsets_mask |= 1u << offset;
					if ((req_offset / STLB_PTES_PER_BLOCK) != (offset / STLB_PTES_PER_BLOCK)) {
						stlb_sparsity_cross_subblock_count++;
					}
					sector_slot++;
				}
			}

			// Step 3 (stlb_sparsity): Fill remaining sector slots from left-over valid entries (in offset order 0..7) regardless of region
			for (uint32_t offset = 0; offset < 8 && sector_slot < STLB_PTES_PER_BLOCK; ++offset) {
				if (!(filled_offsets_mask & (1u << offset)) && (valid_entries_mask & (1u << offset))) {
					entry.pte[sector_slot] = page_ppns[offset];
					entry.entry_offset_in_block[sector_slot] = offset;
					entry.valid_mask |= 1u << sector_slot;
					entry.prefilled_mask |= 1u << sector_slot;
					entry.pollution_spec_mask |= 1u << sector_slot;
					stlb_sparsity_prefilled_ptes_total++;
					stlb_pollution.record_spec_pte_inserted();
					stlb_pollution.clear_displaced(leaf_ptblock_addr * 8 + offset);
					filled_offsets_mask |= 1u << offset;
					if ((req_offset / STLB_PTES_PER_BLOCK) != (offset / STLB_PTES_PER_BLOCK)) {
						stlb_sparsity_cross_subblock_count++;
					}
					sector_slot++;
				}
			}

			// Step 4 (stlb_sparsity): Any un-filled sector slots remain invalid (valid_mask bit cleared)

			// Mark accessed bit for the sector slot corresponding to requested entry
			for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
				if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == req_offset) {
					entry.accessed_mask |= 1u << s;
					break;
				}
			}

			stlb_block_update_repl(set, way, /*is_hit=*/false);
			sector_tracker.record_sector_access(set, block_vpn, hit_where);
			return;
		}

		// adjust tag based on number of PTE we are intended to fill in stlb
		const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK;
		// from within 64 byte leaf PT block holding our requested PTE
		const uint32_t req_offset = vpn % 8;
		const uint32_t set = get_set(block_vpn);
		
		int existing_way = -1;
		int invalid_way = -1;
		int lru_way = -1;
		for (uint32_t candidate = 0; candidate < NUM_WAY; ++candidate) {
			if (stlb_block[set][candidate].valid_mask && stlb_block[set][candidate].tag == block_vpn) {
				existing_way = candidate;
				break;
			}
			if (!stlb_block[set][candidate].valid_mask && invalid_way == -1) {
				invalid_way = candidate;
			}
			if (stlb_block[set][candidate].lru == NUM_WAY - 1) {
				lru_way = candidate;
			}
		}

		uint32_t way = (existing_way != -1)
		                   ? static_cast<uint32_t>(existing_way)
		                   : stlb_block_select_victim(set, invalid_way, lru_way);

		STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
		const bool replacing = entry.valid_mask && entry.tag != block_vpn;
		std::vector<uint64_t> detail_evicted_victims;
		if (replacing) {
			if (stlb_block_mode == STLB_BLOCK_DETAIL) {
				const uint64_t vbase = ((entry.tag * STLB_PTES_PER_BLOCK) / 8ULL) * 8ULL;
				for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
					if (entry.valid_mask & (1u << s)) {
						const uint64_t v_vpn = vbase + entry.entry_offset_in_block[s];
						if (v_vpn != vpn) detail_evicted_victims.push_back(v_vpn);
					}
				}
			}
			evict_stlb_block(entry);
		}
		if (existing_way == -1) {
			entry.non_compulsory_hit_where = (is_non_compulsory && hit_where >= 2 && hit_where <= 4) ? hit_where : 0;
			entry.ip = ip;
			// SAFAR Cost Predictor: query prediction at sector installation
			bool pred = sector_tracker.cost_predictor.predict(block_vpn);
			entry.predicted_costly = pred;
			bool valid_source = (hit_where >= 2 && hit_where <= 4);
			entry.prediction_valid = valid_source;
			entry.leaf_source = valid_source ? hit_where : 0;
			sector_tracker.cost_predictor.record_installation(valid_source, block_vpn);
		} else if (entry.non_compulsory_hit_where == 0 && is_non_compulsory && hit_where >= 2 && hit_where <= 4) {
			entry.non_compulsory_hit_where = hit_where;
		}
		// When updating an existing partial sector in place (existing_way != -1),
		// remember which offsets were already resident & speculative/demanded so we
		// preserve per-slot tracking without double-counting.
		uint8_t prev_valid_offsets = 0;
		uint8_t prev_poll_spec_offsets = 0;
		uint8_t prev_demand_reused_offsets = 0;
		uint64_t prev_demand_id_by_offset[8] = {0};
		if (existing_way != -1) {
			for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
				if (entry.valid_mask & (1u << s)) {
					const uint8_t off = entry.entry_offset_in_block[s];
					prev_valid_offsets |= (1u << off);
					if (entry.pollution_spec_mask & (1u << s)) {
						prev_poll_spec_offsets |= (1u << off);
					}
					if (off < 8) {
						prev_demand_id_by_offset[off] = entry.demand_id[s];
						if (entry.demand_reused_mask & (1u << s)) {
							prev_demand_reused_offsets |= (1u << off);
						}
					}
				}
			}
		}
		entry.tag = block_vpn;
		entry.valid_mask = 0;
		entry.accessed_mask = 0;
		entry.prefilled_mask = 0;
		entry.pollution_spec_mask = 0;
		entry.demand_reused_mask = 0;
		for (int s = 0; s < STLB_PTES_PER_BLOCK; ++s) entry.demand_id[s] = 0;
		entry.rereference_count = 0;

		uint32_t sector_slot = 0;
		// iterate over  all PTE from cache line holding leaf PT block
		uint64_t block_vpn_addr = vpn / 8;
		for (uint32_t offset = 0; offset < 8 && sector_slot < STLB_PTES_PER_BLOCK; ++offset) {
			if ((STLB_PTES_PER_BLOCK == 1 && offset != req_offset) ||
			    (STLB_PTES_PER_BLOCK == 2 && (req_offset / 2) != (offset / 2)) ||
			    (STLB_PTES_PER_BLOCK == 4 && (req_offset / 4) != (offset / 4))) {
				continue;
			}

			uint64_t ppn;
			if (lookup_allocated_pte(owner_cpu, block_vpn_addr * 8 + offset, &ppn)) {
				entry.pte[sector_slot] = ppn;
				entry.entry_offset_in_block[sector_slot] = offset;
				entry.valid_mask |= 1u << sector_slot;
				if (offset != req_offset) {
					entry.prefilled_mask |= 1u << sector_slot;
					if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
						shadow_stlb_prefilled_ptes_total++;
					} else {
						stlb_prefilled_ptes_total++;
						if (existing_way == -1 || !(prev_valid_offsets & (1u << offset))) {
							entry.pollution_spec_mask |= 1u << sector_slot;
							stlb_pollution.record_spec_pte_inserted();
							stlb_pollution.clear_displaced(block_vpn_addr * 8 + offset);
						} else {
							if (prev_poll_spec_offsets & (1u << offset)) {
								entry.pollution_spec_mask |= 1u << sector_slot;
							}
							entry.demand_id[sector_slot] = prev_demand_id_by_offset[offset];
							if (prev_demand_reused_offsets & (1u << offset)) {
								entry.demand_reused_mask |= 1u << sector_slot;
							}
						}
					}
				}
				if (offset == req_offset) {
					entry.accessed_mask |= 1u << sector_slot;
					if (stlb_block_mode == STLB_BLOCK_DETAIL) {
						entry.demand_id[sector_slot] = stlb_pollution.on_demand_pte_installed(detail_evicted_victims);
					}
				}
				sector_slot++;
			}
		}

		stlb_block_update_repl(set, way, /*is_hit=*/(existing_way != -1));
		sector_tracker.record_sector_access(set, block_vpn, hit_where);
	}

	void CACHE::stlb_block_invalidate(uint64_t vpn, uint64_t full_addr)
	{
		if (stlb_block_mode == STLB_BLOCK_SPARSITY) {
			const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK;
			const uint32_t offset = vpn % 8;
			const uint32_t set = get_set(block_vpn);
			for (uint32_t way = 0; way < NUM_WAY; ++way) {
				STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
				if (entry.valid_mask && entry.tag == block_vpn) {
					for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
						if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
							entry.valid_mask    &= ~(1u << s);
							entry.accessed_mask  &= ~(1u << s);
							entry.prefilled_mask &= ~(1u << s);
							entry.pollution_spec_mask &= ~(1u << s);
							entry.demand_reused_mask &= ~(1u << s);
							if (entry.demand_id[s] != 0) {
								stlb_pollution.on_demand_pte_invalidated(entry.demand_id[s]);
								entry.demand_id[s] = 0;
							}
						}
					}
					if (!entry.valid_mask)
						evict_stlb_block(entry);
				}
			}
			return;
		}

		// since detail mode only fills the sub-block around requested offset like 
		// example if STLB_PTES_PER_BLOCK==2 && req_offset=1 (1,2)
		// example if STLB_PTES_PER_BLOCK==2 && req_offset=5 (4,5) as 4/2 == 5/2 = 2
		// example if STLB_PTES_PER_BLOCK==4 && req_offset=1 (0,1,2,3) as 0/4 == 1/4 == 2/4 == 3/4 = 0
		// example if STLB_PTES_PER_BLOCK==4 && req_offset=5 (4,5,6,7) as 4/4 == 5/4 == 6/4 == 7/4 = 1
		// And PTE at this offset are inserted from 0 to STLB_PTES_PER_BLOCK
		const uint64_t block_vpn = vpn / STLB_PTES_PER_BLOCK;
		const uint32_t offset = vpn % 8;
		const uint32_t set = get_set(block_vpn);
		for (uint32_t way = 0; way < NUM_WAY; ++way) {
			STLB_BLOCK_ENTRY &entry = stlb_block[set][way];
			if (entry.valid_mask && entry.tag == block_vpn) {
				for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
					if ((entry.valid_mask & (1u << s)) && entry.entry_offset_in_block[s] == offset) {
						entry.valid_mask    &= ~(1u << s);
						entry.accessed_mask  &= ~(1u << s);
						entry.prefilled_mask &= ~(1u << s);
						entry.pollution_spec_mask &= ~(1u << s);
						entry.demand_reused_mask &= ~(1u << s);
						if (entry.demand_id[s] != 0) {
							stlb_pollution.on_demand_pte_invalidated(entry.demand_id[s]);
							entry.demand_id[s] = 0;
						}
					}
				}
				if (!entry.valid_mask)
					evict_stlb_block(entry);
			}
		}
	}

	void CACHE::evict_stlb_block(STLB_BLOCK_ENTRY &entry)
	{
		// Record unused speculative & dead-demand PTEs evicted in active detail/sparsity STLB
		// (excludes end-of-ROI flush and shadow-only analysis mode).
		if (!in_flush_on_end &&
		    (stlb_block_mode == STLB_BLOCK_DETAIL || stlb_block_mode == STLB_BLOCK_SPARSITY)) {
			if (entry.pollution_spec_mask) {
				stlb_pollution.record_spec_pte_evicted_unused(footprint_size(entry.pollution_spec_mask));
			}
			for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
				if (entry.demand_id[s] != 0) {
					stlb_pollution.on_demand_pte_evicted(entry.demand_id[s],
					                                     (entry.demand_reused_mask & (1u << s)) != 0);
				}
			}
		}
		entry.pollution_spec_mask = 0;
		entry.demand_reused_mask = 0;
		for (int s = 0; s < STLB_PTES_PER_BLOCK; ++s) entry.demand_id[s] = 0;

		// Record sector eviction in per-set reuse distance tracker
		if (!in_flush_on_end) {
			sector_tracker.record_sector_eviction(get_set(entry.tag), entry.tag);
		}

		// SAFAR Cost Predictor: evaluate and train predictor on sector eviction
		uint8_t evict_leaf_source = entry.leaf_source;
		uint64_t evict_ip = entry.ip;
		if (!in_flush_on_end && entry.prediction_valid) {
			if (!entry.accessed_mask) {
				sector_tracker.cost_predictor.record_skipped_empty();
			} else {
				uint32_t fp = 0;
				for (uint8_t m = entry.accessed_mask; m; m >>= 1)
					fp += m & 1;
				uint32_t rrc_idx = get_rrc_bucket_idx(entry.rereference_count);
				sector_tracker.cost_predictor.train_and_evaluate(
					entry.tag, entry.predicted_costly, entry.leaf_source, rrc_idx, fp
				);
			}
		}
		entry.prediction_valid = false;
		entry.predicted_costly = 0;
		entry.leaf_source = 0;
		entry.ip = 0;

		uint8_t mask = entry.accessed_mask;
		if (!mask) {
			entry.non_compulsory_hit_where = 0;
			return;
		}
		uint32_t footprint = 0;
		for (; mask; mask >>= 1)
			footprint += mask & 1;
		stlb_block_footprint[footprint - 1]++;
		stlb_block_evictions++;

		// Record eviction footprint categorized by fill source, repeat counts, and PC
		sector_tracker.record_eviction_footprint(entry.tag, evict_leaf_source, footprint, evict_ip);
		
		uint32_t valid_stlb_count = 0;
		for (uint32_t vmask = entry.valid_mask; vmask; vmask >>= 1)
			valid_stlb_count += vmask & 1;
		stlb_valid_entries_on_eviction[valid_stlb_count]++;
		stlb_valid_footprint_matrix[valid_stlb_count][footprint]++;

		if (entry.non_compulsory_hit_where >= 2 && entry.non_compulsory_hit_where <= 4) {
			const uint32_t bound_idx = entry.non_compulsory_hit_where - 2; // 0: L2, 1: LLC, 2: DRAM
			const uint32_t rrc_idx = entry.rereference_count ? (1 + rrc_bucket(entry.rereference_count)) : 0;
			stlb_non_compulsory_rrc_footprint[bound_idx][rrc_idx][footprint - 1]++;
		}

		entry.accessed_mask = 0;
		entry.prefilled_mask = 0;
		entry.non_compulsory_hit_where = 0;

		if (entry.rereference_count) {
			const uint32_t bucket = rrc_bucket(entry.rereference_count);
			shadow_stlb_rrc[bucket]++;
		}
		entry.rereference_count = 0;
	}

	ResidualStats CACHE::get_residual_stlb_stats() const
	{
		ResidualStats res;
		if (stlb_block) {
			for (uint32_t set = 0; set < NUM_SET; ++set) {
				for (uint32_t way = 0; way < NUM_WAY; ++way) {
					const auto &e = stlb_block[set][way];
					if (e.valid_mask && e.prediction_valid) {
						res.total++;
						if (e.predicted_costly) res.pred_costly++;
						else res.pred_cheap++;
						if (e.leaf_source == 2) res.leaf_l2++;
						else if (e.leaf_source == 3) res.leaf_llc++;
						else if (e.leaf_source == 4) res.leaf_dram++;
					}
				}
			}
		}
		return res;
	}

	void CACHE::record_residual_stats()
	{
		sector_tracker.cost_predictor.residual_stats = get_residual_stlb_stats();
	}

	uint32_t CACHE::get_way(uint64_t address, uint32_t set)
	{
		for (uint32_t way=0; way<NUM_WAY; way++) {
			if (block[set][way].valid && (block[set][way].tag == address)) 
				return way;
		}

		return NUM_WAY;
	}

	void CACHE::fill_cache(uint32_t set, uint32_t way, PACKET *packet)
	{
		record_footprint_on_eviction(set, way);
		if (cache_type == IS_STLB) {
			if (packet->type != PREFETCH) {
				stlb_pollution.on_demand_fill(packet->address);
			}
			if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
				// Avoid resetting an existing shadow entry that already hit on this VPN
				uint64_t ignored_ppn;
				bool already_in_shadow = false;
				const uint64_t block_vpn = packet->address / STLB_PTES_PER_BLOCK;
				const uint32_t offset = packet->address % 8;
				const uint32_t bset = get_set(block_vpn);
				for (uint32_t w = 0; w < NUM_WAY && !already_in_shadow; ++w) {
					if (stlb_block[bset][w].valid_mask && stlb_block[bset][w].tag == block_vpn) {
						for (uint32_t s = 0; s < STLB_PTES_PER_BLOCK; ++s) {
							if ((stlb_block[bset][w].valid_mask & (1u << s)) && stlb_block[bset][w].entry_offset_in_block[s] == offset) {
								already_in_shadow = true;
								break;
							}
						}
					}
				}
				(void)ignored_ppn;
				if (!already_in_shadow) {
					stlb_block_fill(packet->cpu, packet->address, packet->full_addr, packet->hit_where, packet->is_non_compulsory, packet->ip);
				}
				for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
					shadow_stlb_multi[k].fill_if_missing(packet->cpu, packet->address, packet->hit_where, packet->is_non_compulsory);
				}
			} else if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
				// SAFAR Decoupled Variable-Width Sectored STLB fill path:
				//   - Rechecks concurrent fills atomically inside decoupled_stlb.fill().
				//   - Queries ChampSim's page table via lookup_allocated_pte() for neighboring
				//     offsets so neighboring PPNs are NEVER fabricated from virtual adjacency.
				uint64_t vpn = 0;
				uint16_t asid = 0;
				extract_stlb_vpn_and_asid(packet, vpn, asid);
				const uint32_t fill_cpu = packet->cpu;
				const bool is_instr = (packet->instruction != 0);
				const safar::RefillSource src = safar::refill_source_from_hit_where(static_cast<uint8_t>(packet->hit_where));
				safar::NeighborLookupFn neighbor_cb = [fill_cpu, asid, is_instr](uint64_t neighbor_vpn, uint64_t *out_ppn) -> bool {
					const uint64_t pt_key = (knob_cloudsuite && !is_instr)
					                            ? ((neighbor_vpn << 9) | (static_cast<uint64_t>(asid) & 0x1FFULL))
					                            : neighbor_vpn;
					return lookup_allocated_pte(fill_cpu, pt_key, out_ppn);
				};
				decoupled_stlb.fill(vpn, packet->data, asid, src, current_core_cycle[fill_cpu], neighbor_cb, 0);
				return;
			} else if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
				// Seznec (N, P)-Decoupled Sectored STLB fill path:
				uint64_t vpn = 0;
				uint16_t asid = 0;
				extract_stlb_vpn_and_asid(packet, vpn, asid);
				const uint32_t fill_cpu = packet->cpu;
				const bool is_instr = (packet->instruction != 0);
				const seznec::RefillSource src = safar::refill_source_from_hit_where(static_cast<uint8_t>(packet->hit_where));
				seznec::NeighborLookupFn neighbor_cb = [fill_cpu, asid, is_instr](uint64_t neighbor_vpn, uint64_t *out_ppn) -> bool {
					const uint64_t pt_key = (knob_cloudsuite && !is_instr)
					                            ? ((neighbor_vpn << 9) | (static_cast<uint64_t>(asid) & 0x1FFULL))
					                            : neighbor_vpn;
					return lookup_allocated_pte(fill_cpu, pt_key, out_ppn);
				};
				seznec_stlb.fill(vpn, packet->data, asid, src, current_core_cycle[fill_cpu], neighbor_cb, 0);
				return;
			} else {
				stlb_block_fill(packet->cpu, packet->address, packet->full_addr, packet->hit_where, packet->is_non_compulsory, packet->ip);
				return;
			}
		}

#ifdef SANITY_CHECK
		if (cache_type == IS_ITLB) {
			if (packet->data == 0){
				assert(0);
			}
		}

		if (cache_type == IS_DTLB) {
			if (packet->data == 0){
				assert(0);
			}
		}

		if (cache_type == IS_STLB) {
			if (packet->data == 0){
				assert(0);
			}
		}
#endif
		if (block[set][way].prefetch && (block[set][way].used == 0))
			pf_useless++;

		if (cache_type == IS_STLB) {
			std::vector<uint64_t> evicted_victims;
			if (block[set][way].valid) {
				if (block[set][way].stlb_poll_spec) {
					stlb_pollution.record_spec_pte_evicted_unused();
				}
				if (block[set][way].stlb_poll_demand_id != 0) {
					stlb_pollution.on_demand_pte_evicted(block[set][way].stlb_poll_demand_id,
					                                     block[set][way].stlb_poll_demand_reused != 0);
				}
				if (block[set][way].tag != packet->address) {
					if (packet->type == PREFETCH) {
						stlb_pollution.record_direct_spec_displacement(block[set][way].tag);
					} else {
						evicted_victims.push_back(block[set][way].tag);
					}
				}
			}
			block[set][way].stlb_poll_spec = (packet->type == PREFETCH) ? 1 : 0;
			block[set][way].stlb_poll_demand_reused = 0;
			if (packet->type == PREFETCH) {
				block[set][way].stlb_poll_demand_id = 0;
				stlb_pollution.record_spec_pte_inserted();
				stlb_pollution.clear_displaced(packet->address);
			} else {
				block[set][way].stlb_poll_demand_id = stlb_pollution.on_demand_pte_installed(evicted_victims);
			}
		}

		if (block[set][way].valid == 0)
			block[set][way].valid = 1;
		block[set][way].dirty = 0;
		block[set][way].prefetch = (packet->type == PREFETCH) ? 1 : 0;
		block[set][way].used = 0;
		block[set][way].ptw_level = UINT8_MAX;
		block[set][way].translation_footprint = 0;
		block[set][way].translation_rereference_count = 0;
		for (uint32_t type = 0; type < 3; ++type)
			block[set][way].access_footprint[type] = 0;
		block[set][way].rereference_count = 0;
		// LAMP: If this cache fill is bringing back a data block that was previously displaced
		// by a leaf-PTE fill, remove it from the displaced set and count a pollution miss on demandLOAD/RFO
		if (packet->cpu < lamp_system.stats.size()) {
			bool was_displaced = false;
			if (cache_type == IS_L1D)
				was_displaced = (lamp_system.stats[packet->cpu].displaced_data_l1d.erase(packet->address) > 0);
			else if (cache_type == IS_L2C)
				was_displaced = (lamp_system.stats[packet->cpu].displaced_data_l2c.erase(packet->address) > 0);
			else if (cache_type == IS_LLC)
				was_displaced = (lamp_system.stats[packet->cpu].displaced_data_llc.erase(packet->address) > 0);
			if (was_displaced && (packet->type == LOAD || packet->type == RFO))
				lamp_system.stats[packet->cpu].lamp_pollution_misses++;
		}

		// LAMP: Reset leaf-PTE metadata when a normal cache fill overwrites this cache block
		block[set][way].is_leaf_pte = 0;
		block[set][way].pte_group = 0;
		block[set][way].cr3_or_asid = 0;
		block[set][way].leaf_pte_valid = 0;
		for (int i = 0; i < 8; ++i)
			block[set][way].leaf_ptes[i] = 0;
		mark_cache_access(set, way, packet->type, packet->full_addr, false);

		if (block[set][way].prefetch)
			pf_fill++;

		block[set][way].delta = packet->delta;
		block[set][way].depth = packet->depth;
		block[set][way].signature = packet->signature;
		block[set][way].confidence = packet->confidence;

		block[set][way].tag = packet->address;
		block[set][way].address = packet->address;
		block[set][way].full_addr = packet->full_addr;
		block[set][way].data = packet->data;
		block[set][way].ip = packet->ip;
		block[set][way].cpu = packet->cpu;
		block[set][way].instr_id = packet->instr_id;

		DP ( if (warmup_complete[packet->cpu]) {
				cout << "[" << NAME << "] " << __func__ << " set: " << set << " way: " << way;
				cout << " lru: " << block[set][way].lru << " tag: " << hex << block[set][way].tag << " full_addr: " << block[set][way].full_addr;
				cout << " data: " << block[set][way].data << dec << endl; });
	}

	pair<int, int> CACHE::check_hit_stlb_pq(uint64_t vpn){
		/* In case of hit in a PQ, we return a tuple with the position of the found translation and the identifier of the corresponding PQ */
		pair<int, uint64_t> temp_pair  = PQ.check_queue_vpn(vpn);
		pair<int, int> return_pair;

		if(temp_pair.first == -1){
			return_pair = make_pair(-1, -1);
		}
		else
			return_pair = make_pair(temp_pair.first,0);

		return return_pair;
	}



	void CACHE::extract_stlb_vpn_and_asid(const PACKET *packet, uint64_t &vpn, uint16_t &asid) const
	{
		// Extract page-size-aware VPN (using configured LOG2_PAGE_SIZE) and ASID.
		// In CloudSuite mode, data packets pack 9-bit ASID into the low bits of packet->address,
		// so we always prefer full_addr >> LOG2_PAGE_SIZE when available.
		if (knob_cloudsuite) {
			if (packet->full_addr != 0)
				vpn = packet->full_addr >> LOG2_PAGE_SIZE;
			else if (!packet->instruction)
				vpn = packet->address >> 9;
			else
				vpn = packet->address;
			asid = packet->instruction ? packet->asid[0] : packet->asid[1];
		} else {
			vpn = (packet->full_addr != 0) ? (packet->full_addr >> LOG2_PAGE_SIZE) : packet->address;
			asid = packet->asid[0];
		}
	}

	int CACHE::check_hit(PACKET *packet)
	{
		if (cache_type == IS_STLB && knob_stlb_oracle) {
			uint64_t ppn = 0;
			if (!lookup_allocated_pte(packet->cpu, packet->address, &ppn)) {
				ppn = allocate_or_lookup_pte_oracle(packet->cpu, packet->full_addr ? packet->full_addr : (packet->address << LOG2_PAGE_SIZE), packet->address);
			}
			stlb_block_hits++;
			packet->data = ppn;
			return 0;
		}
		if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_DECOUPLED) {
			// Side-effect-free probe during RQ check_hit(): demand stats and LRU updates
			// are committed in handle_read() once the access is accepted (prevents double-
			// counting if an STLB miss stalls on a full MSHR and retries next cycle).
			uint64_t vpn = 0;
			uint16_t asid = 0;
			extract_stlb_vpn_and_asid(packet, vpn, asid);
			const safar::LookupResponse resp = decoupled_stlb.probe_readonly(vpn, asid);
			if (resp.result == safar::LookupResult::PTE_HIT) {
				packet->data = resp.ppn;
				return 0;
			}
			return -1;
		}
		if (cache_type == IS_STLB && stlb_block_mode == STLB_BLOCK_SEZNEC) {
			uint64_t vpn = 0;
			uint16_t asid = 0;
			extract_stlb_vpn_and_asid(packet, vpn, asid);
			const seznec::SeznecLookupResponse resp = seznec_stlb.probe_readonly(vpn, asid);
			if (resp.result == seznec::LookupResult::PTE_HIT) {
				packet->data = resp.ppn;
				return 0;
			}
			return -1;
		}
		if (cache_type == IS_STLB && (stlb_block_mode == STLB_BLOCK_DETAIL || stlb_block_mode == STLB_BLOCK_SPARSITY)) {
			uint64_t ppn = 0;
			if (stlb_block_lookup(packet->address, (packet->full_addr ? packet->full_addr: packet->address), &ppn)) {
				stlb_block_hits++;
				packet->data = ppn;
				return 0; // The detail/sparsity mode hit path reads data from the packet.
			}
			stlb_block_misses++;
			return -1;
		}
		// For STLB: address = VPN (the key used during fill).
		// For other caches: cache-line address derived from full_addr.
		// Using full_addr >> LOG2_BLOCK_SIZE for STLB would index into bits [13:6] of VA
		// (which include page-offset bits), while fill uses get_set(VPN) = bits [19:12].
		// This mismatch caused every baseline STLB lookup to probe the wrong set → ~99.99% miss rate.
		uint64_t cl_addr = (cache_type == IS_STLB) ? packet->address : (packet->full_addr ? (packet->full_addr >> LOG2_BLOCK_SIZE) : packet->address);
		uint32_t set = get_set(cl_addr);
		int match_way = -1;

		if (NUM_SET < set) {
			cerr << "[" << NAME << "_ERROR] " << __func__ << " invalid set index: " << set << " NUM_SET: " << NUM_SET;
			cerr << " address: " << hex << packet->address << " full_addr: " << packet->full_addr << dec;
			cerr << " event: " << packet->event_cycle << endl;
			assert(0);
		}

		// hit
		for (uint32_t way=0; way<NUM_WAY; way++) {
			if (block[set][way].valid && (block[set][way].tag == packet->address)) {

				match_way = way;
				DP ( if (warmup_complete[packet->cpu]) {
						cout << "[" << NAME << "] " << __func__ << " instr_id: " << packet->instr_id << " type: " << +packet->type << hex << " addr: " << packet->address;
						cout << " full_addr: " << packet->full_addr << " tag: " << block[set][way].tag << " data: " << block[set][way].data << dec;
						cout << " set: " << set << " way: " << way << " lru: " << block[set][way].lru;
						cout << " event: " << packet->event_cycle << " cycle: " << current_core_cycle[cpu] << endl; });

				break;
			}
		}

		return match_way;
	}

	int CACHE::invalidate_entry(uint64_t inval_addr, uint64_t full_addr)
	{
		if (cache_type == IS_STLB) {
			stlb_pollution.on_invalidate(inval_addr);
			if (stlb_block_mode == STLB_BLOCK_DECOUPLED) {
				const uint64_t inv_vpn = knob_cloudsuite
				                             ? ((full_addr != 0) ? (full_addr >> LOG2_PAGE_SIZE) : (inval_addr >> 9))
				                             : inval_addr;
				const uint16_t inv_asid = knob_cloudsuite ? static_cast<uint16_t>(inval_addr & 0x1FFULL) : 0u;
				decoupled_stlb.invalidate_vpn(inv_vpn, inv_asid, current_core_cycle[cpu]);
			} else if (stlb_block_mode == STLB_BLOCK_SEZNEC) {
				const uint64_t inv_vpn = knob_cloudsuite
				                             ? ((full_addr != 0) ? (full_addr >> LOG2_PAGE_SIZE) : (inval_addr >> 9))
				                             : inval_addr;
				const uint16_t inv_asid = knob_cloudsuite ? static_cast<uint16_t>(inval_addr & 0x1FFULL) : 0u;
				seznec_stlb.invalidate_vpn(inv_vpn, inv_asid, current_core_cycle[cpu]);
			} else {
				stlb_block_invalidate(inval_addr, full_addr);
			}
			if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
				for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
					shadow_stlb_multi[k].invalidate(inval_addr);
				}
			}
		}
		uint32_t set = get_set(inval_addr);
		int match_way = -1;

		if (NUM_SET < set) {
			cerr << "[" << NAME << "_ERROR] " << __func__ << " invalid set index: " << set << " NUM_SET: " << NUM_SET;
			cerr << " inval_addr: " << hex << inval_addr << dec << endl;
			assert(0);
		}

		// invalidate
		for (uint32_t way=0; way<NUM_WAY; way++) {
			if (block[set][way].valid && (block[set][way].tag == inval_addr)) {
				record_footprint_on_eviction(set, way);
				block[set][way].valid = 0;
				block[set][way].stlb_poll_spec = 0;
				if (cache_type == IS_STLB && block[set][way].stlb_poll_demand_id != 0) {
					stlb_pollution.on_demand_pte_invalidated(block[set][way].stlb_poll_demand_id);
				}
				block[set][way].stlb_poll_demand_id = 0;
				block[set][way].stlb_poll_demand_reused = 0;

				match_way = way;

				DP ( if (warmup_complete[cpu]) {
						cout << "[" << NAME << "] " << __func__ << " inval_addr: " << hex << inval_addr;  
						cout << " tag: " << block[set][way].tag << " data: " << block[set][way].data << dec;
						cout << " set: " << set << " way: " << way << " lru: " << block[set][way].lru << " cycle: " << current_core_cycle[cpu] << endl; });

				break;
			}
		}

		return match_way;
	}

	int CACHE::add_rq(PACKET *packet)
	{
		if (knob_traffic_only_packets && packet->traffic_only) {
			int index = RQ.check_queue(packet);
			if (index != -1) {
				if (packet->fill_level < RQ.entry[index].fill_level)
					RQ.entry[index].fill_level = packet->fill_level;
				if (packet->traffic_target_fill_level > RQ.entry[index].traffic_target_fill_level)
					RQ.entry[index].traffic_target_fill_level = packet->traffic_target_fill_level;
				if ((packet->fill_l1i) && (RQ.entry[index].fill_l1i != 1))
					RQ.entry[index].fill_l1i = 1;
				if ((packet->fill_l1d) && (RQ.entry[index].fill_l1d != 1))
					RQ.entry[index].fill_l1d = 1;

				RQ.MERGED++;
				RQ.ACCESS++;
				return index;
			}

			if (RQ.occupancy == RQ_SIZE) {
				RQ.FULL++;
				return -2;
			}

			index = RQ.tail;
#ifdef SANITY_CHECK
			if (RQ.entry[index].address != 0) {
				cerr << "[" << NAME << "_ERROR] " << __func__ << " is not empty index: " << index;
				cerr << " address: " << hex << RQ.entry[index].address;
				cerr << " full_addr: " << RQ.entry[index].full_addr << dec << endl;
				assert(0);
			}
#endif
			RQ.entry[index] = *packet;

			if (RQ.entry[index].event_cycle < current_core_cycle[packet->cpu])
				RQ.entry[index].event_cycle = current_core_cycle[packet->cpu] + LATENCY;
			else
				RQ.entry[index].event_cycle += LATENCY;

			RQ.occupancy++;
			RQ.tail++;
			if (RQ.tail >= RQ.SIZE)
				RQ.tail = 0;

			if (knob_debug_cache && cache_type >= IS_STLB) {
				uint64_t p_addr = (cache_type == IS_STLB) ? (packet->address << LOG2_PAGE_SIZE) : (packet->address << LOG2_BLOCK_SIZE);
				uint64_t v_addr = packet->full_addr ? packet->full_addr : p_addr;
				print_cache_activity(RQ.entry[index].event_cycle, current_core_cycle[packet->cpu],
				                     get_cache_name(NAME, cache_type, packet->cpu), "add_queue", 0, MSHR.occupancy, RQ.occupancy,
				                     p_addr, v_addr, packet->instr_id, get_packet_type_name(*packet));
			}

			if (packet->address == 0)
				assert(0);

			RQ.TO_CACHE++;
			RQ.ACCESS++;

			return -1;
		}

		// check for the latest wirtebacks in the write queue
		int wq_index = WQ.check_queue(packet);
		if (wq_index != -1) {

			// check fill level
			if (packet->fill_level < fill_level) {

				packet->data = WQ.entry[wq_index].data;

				if(fill_level == FILL_L2)
				{
					if(packet->fill_l1i)
					{
						upper_level_icache[packet->cpu]->return_data(packet);
					}
					if(packet->fill_l1d)
					{
						upper_level_dcache[packet->cpu]->return_data(packet);
					}
				}
				else
				{
					if (packet->instruction)
						upper_level_icache[packet->cpu]->return_data(packet);
					if (packet->is_data)
						upper_level_dcache[packet->cpu]->return_data(packet);
				}
			}

#ifdef SANITY_CHECK
			if (cache_type == IS_ITLB)
				assert(0);
			else if (cache_type == IS_DTLB)
				assert(0);
			else if (cache_type == IS_L1I)
				assert(0);
#endif
			// update processed packets
			if ((cache_type == IS_L1D) && (packet->type != PREFETCH) && !packet->is_ptw) {
				if (PROCESSED.occupancy < PROCESSED.SIZE)
					PROCESSED.add_queue(packet);

				DP ( if (warmup_complete[packet->cpu]) {
						cout << "[" << NAME << "_RQ] " << __func__ << " instr_id: " << packet->instr_id << " found recent writebacks";
						cout << hex << " read: " << packet->address << " writeback: " << WQ.entry[wq_index].address << dec;
						cout << " index: " << MAX_READ << " rob_signal: " << packet->rob_signal << endl; });
			}

			HIT[packet->type]++;
			ACCESS[packet->type]++;

			WQ.FORWARD++;
			RQ.ACCESS++;

			return -1;
		}

		// check for duplicates in the read queue
		int index = RQ.check_queue(packet);
		if (index != -1) {
			if (packet->instruction) {
				uint32_t rob_index = packet->rob_index;
				RQ.entry[index].rob_index_depend_on_me.insert (rob_index);
				RQ.entry[index].instruction = 1; // add as instruction type
				RQ.entry[index].instr_merged = 1;

				DP (if (warmup_complete[packet->cpu]) {
						cout << "[INSTR_MERGED] " << __func__ << " cpu: " << packet->cpu << " instr_id: " << RQ.entry[index].instr_id;
						cout << " merged rob_index: " << rob_index << " instr_id: " << packet->instr_id << endl; });
			}
			else 
			{
				// mark merged consumer
				if (packet->type == RFO) {

					uint32_t sq_index = packet->sq_index;
					RQ.entry[index].sq_index_depend_on_me.insert (sq_index);
					RQ.entry[index].store_merged = 1;
				}
				else {
					uint32_t lq_index = packet->lq_index; 
					RQ.entry[index].lq_index_depend_on_me.insert (lq_index);
					RQ.entry[index].load_merged = 1;

					DP (if (warmup_complete[packet->cpu]) {
							cout << "[DATA_MERGED] " << __func__ << " cpu: " << packet->cpu << " instr_id: " << RQ.entry[index].instr_id;
							cout << " merged rob_index: " << packet->rob_index << " instr_id: " << packet->instr_id << " lq_index: " << packet->lq_index << endl; });
				}
				RQ.entry[index].is_data = 1; // add as data type
			}

			if((packet->fill_l1i) && (RQ.entry[index].fill_l1i != 1))
			{
				RQ.entry[index].fill_l1i = 1;
			}
			if((packet->fill_l1d) && (RQ.entry[index].fill_l1d != 1))
			{
				RQ.entry[index].fill_l1d = 1;
			}

			// Preserve merged translation transaction IDs
			if (packet->trans_id != 0) {
				if (RQ.entry[index].trans_id == 0) {
					RQ.entry[index].trans_id = packet->trans_id;
					RQ.entry[index].is_ptw = packet->is_ptw;
					RQ.entry[index].trans_sub_type = packet->trans_sub_type;
				} else if (RQ.entry[index].trans_id != packet->trans_id) {
					RQ.entry[index].merged_trans_ids.push_back(packet->trans_id);
				}
				for (uint64_t mid : packet->merged_trans_ids) {
					if (mid != 0 && mid != RQ.entry[index].trans_id) {
						RQ.entry[index].merged_trans_ids.push_back(mid);
					}
				}
			}

			// If a live, non-canceled request merges into this RQ entry, clear cancellation
			if (!packet->canceled && !packet->is_losing_path) {
				RQ.entry[index].canceled = 0;
				RQ.entry[index].is_losing_path = 0;
			}

			RQ.MERGED++;
			RQ.ACCESS++;

			return index; // merged index
		}

		// check occupancy
		if (RQ.occupancy == RQ_SIZE) {
			RQ.FULL++;

			return -2; // cannot handle this request
		}

		// if there is no duplicate, add it to RQ
		index = RQ.tail;

#ifdef SANITY_CHECK
		if (RQ.entry[index].address != 0) {
			cerr << "[" << NAME << "_ERROR] " << __func__ << " is not empty index: " << index;
			cerr << " address: " << hex << RQ.entry[index].address;
			cerr << " full_addr: " << RQ.entry[index].full_addr << dec << endl;
			assert(0);
		}
#endif

		RQ.entry[index] = *packet;

		// ADD LATENCY
		if (RQ.entry[index].event_cycle < current_core_cycle[packet->cpu])
			RQ.entry[index].event_cycle = current_core_cycle[packet->cpu] + LATENCY;
		else
			RQ.entry[index].event_cycle += LATENCY;

		RQ.occupancy++;
		RQ.tail++;
		if (RQ.tail >= RQ.SIZE)
			RQ.tail = 0;

		if (knob_debug_cache && cache_type >= IS_STLB) {
			uint64_t p_addr = (cache_type == IS_STLB) ? (packet->address << LOG2_PAGE_SIZE) : (packet->address << LOG2_BLOCK_SIZE);
			uint64_t v_addr = packet->full_addr ? packet->full_addr : p_addr;
			print_cache_activity(RQ.entry[index].event_cycle, current_core_cycle[packet->cpu],
			                     get_cache_name(NAME, cache_type, packet->cpu), "add_queue", 0, MSHR.occupancy, RQ.occupancy,
			                     p_addr, v_addr, packet->instr_id, get_packet_type_name(*packet));
		}

		DP ( if (warmup_complete[RQ.entry[index].cpu]) {
				cout << "[" << NAME << "_RQ] " <<  __func__ << " instr_id: " << RQ.entry[index].instr_id << " address: " << hex << RQ.entry[index].address;
				cout << " full_addr: " << RQ.entry[index].full_addr << dec;
				cout << " type: " << +RQ.entry[index].type << " head: " << RQ.head << " tail: " << RQ.tail << " occupancy: " << RQ.occupancy;
				cout << " event: " << RQ.entry[index].event_cycle << " current: " << current_core_cycle[RQ.entry[index].cpu] << endl; });

		if (packet->address == 0)
			assert(0);

		RQ.TO_CACHE++;
		RQ.ACCESS++;

		return -1;
	}

	int CACHE::add_wq(PACKET *packet)
	{
		// check for duplicates in the write queue
		int index = WQ.check_queue(packet);
		if (index != -1) {

			WQ.MERGED++;
			WQ.ACCESS++;

			return index; // merged index
		}

		// sanity check
		if (WQ.occupancy >= WQ.SIZE)
			assert(0);

		// if there is no duplicate, add it to the write queue
		index = WQ.tail;
		if (WQ.entry[index].address != 0) {
			cerr << "[" << NAME << "_ERROR] " << __func__ << " is not empty index: " << index;
			cerr << " address: " << hex << WQ.entry[index].address;
			cerr << " full_addr: " << WQ.entry[index].full_addr << dec << endl;
			assert(0);
		}

		WQ.entry[index] = *packet;

		// ADD LATENCY
		if (WQ.entry[index].event_cycle < current_core_cycle[packet->cpu])
			WQ.entry[index].event_cycle = current_core_cycle[packet->cpu] + LATENCY;
		else
			WQ.entry[index].event_cycle += LATENCY;

		WQ.occupancy++;
		WQ.tail++;
		if (WQ.tail >= WQ.SIZE)
			WQ.tail = 0;

		if (knob_debug_cache && cache_type >= IS_STLB) {
			uint64_t p_addr = (cache_type == IS_STLB) ? (packet->address << LOG2_PAGE_SIZE) : (packet->address << LOG2_BLOCK_SIZE);
			uint64_t v_addr = packet->full_addr ? packet->full_addr : p_addr;
			print_cache_activity(WQ.entry[index].event_cycle, current_core_cycle[packet->cpu],
			                     get_cache_name(NAME, cache_type, packet->cpu), "add_queue", 0, MSHR.occupancy, WQ.occupancy,
			                     p_addr, v_addr, packet->instr_id, get_packet_type_name(*packet));
		}

		DP (if (warmup_complete[WQ.entry[index].cpu]) {
				cout << "[" << NAME << "_WQ] " <<  __func__ << " instr_id: " << WQ.entry[index].instr_id << " address: " << hex << WQ.entry[index].address;
				cout << " full_addr: " << WQ.entry[index].full_addr << dec;
				cout << " head: " << WQ.head << " tail: " << WQ.tail << " occupancy: " << WQ.occupancy;
				cout << " data: " << hex << WQ.entry[index].data << dec;
				cout << " event: " << WQ.entry[index].event_cycle << " current: " << current_core_cycle[WQ.entry[index].cpu] << endl; });

		WQ.TO_CACHE++;
		WQ.ACCESS++;

		return -1;
	}




	int CACHE::prefetch_page(uint64_t ip, uint64_t base_addr, uint64_t pf_addr, int fill_level, int pq_id, int free, int update_free, int free_distance, uint64_t id, int type, int iflag, int lad, int confidence, int irip)
	{
		int index, debug = 0, flag = 0, fctb_search = -10;
		uint64_t temp = va_to_pa_prefetch(cpu, base_addr, pf_addr), foo;

		if(!free)
			fctb_search = search_fctb(pf_addr);

		if(pq_id == 0){
			pf_requested++;
			pf_total_pq++;
		}

		if(pq_id == 0){
			index = PQ.check_queue_vpn(pf_addr).first;
		}
		else{
			cout << "I am using only one PQ" << endl;
		}

		if(temp){
			if(pq_id != 2){
				if(index != -1){
					if(debug)
						cout << "Duplicate in the Prefetch Queue: " << pf_addr << endl;
					return 0;
				}
			}

			PACKET pf_packet;
			pf_packet.data_pa = temp;

			if(pq_id == 0){
				if (PQ.occupancy == PQ.SIZE){
					uint64_t removed_vpn = PQ.remove_queue_lru();
				}
			}
			else{
				cout << "I am using only one PQ" << endl;
			}

			pf_packet.fill_level = fill_level;
			pf_packet.cpu = cpu;
			pf_packet.data = temp;
			pf_packet.address = pf_addr;
			pf_packet.full_addr = base_addr;
			pf_packet.ip = ip;
			pf_packet.type = 0xdeadbeef;
			pf_packet.event_cycle = current_core_cycle[cpu];
			pf_packet.free_bit = free;
			pf_packet.free_distance = free_distance;
			pf_packet.lad = lad;
			pf_packet.conf = confidence;
			pf_packet.irip = irip;

			if(fctb_search == -10){
				fctb_misses++;
				pf_packet.event_cycle = current_core_cycle[cpu];
				pf_packet.free_bit = free;
			}
			else{
				fctb_hits++;
				pf_packet.event_cycle = fctb[fctb_search][2];
				pf_packet.free_bit = 1;
			}

			if(free){
				if(lad == 0)
					pf_free++;
				pf_packet.stall_cycles = 100;
			}
			else{
				if(fctb_search != -10){
					pf_free++;
					pf_packet.stall_cycles = fctb[fctb_search][3];
				}
				else{
					pf_real++;
					int stall_cycles = mmu_cache_prefetch_search(cpu, pf_addr, 0, id, ip, type, iflag);
					pf_packet.stall_cycles = stall_cycles;

					int victim_entry = fctb_replacement_policy();
					fctb[victim_entry][0] = pf_addr;
					fctb[victim_entry][1] = (pf_addr & 0x07);
					fctb[victim_entry][2] = current_core_cycle[cpu];
					fctb[victim_entry][3] = stall_cycles;
				}
			}

			if(P2TLB){
				if(cache_type == IS_STLB){
					uint32_t set = get_set(pf_addr);
					uint32_t way = get_way(pf_addr, set);

					way = find_victim(cpu, 0xdeadbeef, set, block[set], 0xdeadbeef, 0xdeadbeef, 0xdeadbeef);

					update_replacement_state(cpu, set, way, 0xdeadbeef, 0xdeadbeef, 0xdeadbeef, WRITEBACK, 1);

					if (block[set][way].valid) {
						if (block[set][way].stlb_poll_spec) {
							stlb_pollution.record_spec_pte_evicted_unused();
						}
						if (block[set][way].stlb_poll_demand_id != 0) {
							stlb_pollution.on_demand_pte_evicted(block[set][way].stlb_poll_demand_id,
							                                     block[set][way].stlb_poll_demand_reused != 0);
						}
						if (block[set][way].tag != pf_addr) {
							stlb_pollution.record_direct_spec_displacement(block[set][way].tag);
						}
					}
					stlb_pollution.record_spec_pte_inserted();
					stlb_pollution.clear_displaced(pf_addr);

					block[set][way].valid = 1;

					block[set][way].dirty = 0;
					block[set][way].prefetch = 1;
					block[set][way].used = 0;
					block[set][way].stlb_poll_spec = 1;
					if (stlb_repl_policy == STLB_REPL_RRIP) {
						block[set][way].rrpv = stlb_rrip_max();
					}
					block[set][way].stlb_poll_demand_id = 0;
					block[set][way].stlb_poll_demand_reused = 0;

					block[set][way].tag = pf_addr;
					block[set][way].address = pf_addr;
					block[set][way].full_addr = 0xdeadbeef; 
					block[set][way].data = temp;
					block[set][way].cpu = cpu;
					block[set][way].stalls = pf_packet.event_cycle + pf_packet.stall_cycles;
				}

				return 1;
			}


			if(pq_id == 0)
				add_pq(&pf_packet);
			else
				cout << "I am using only one PQ" << endl;

			if(lad == 1)
				issued_prefetches_lad++;

			pf_issued++;
			return 1;
		}
		else{
			if(pq_id == 0)
				pf_swap++;
			return 0;
		}
	}

	int CACHE::prefetch_line(uint64_t ip, uint64_t base_addr, uint64_t pf_addr, int pf_fill_level, uint32_t prefetch_metadata)
	{
		pf_requested++;

		if (PQ.occupancy < PQ.SIZE) {
			if ((base_addr>>LOG2_PAGE_SIZE) == (pf_addr>>LOG2_PAGE_SIZE)) {

				PACKET pf_packet;
				pf_packet.fill_level = pf_fill_level;
				pf_packet.pf_origin_level = fill_level;
				if(pf_fill_level == FILL_L1)
				{
					pf_packet.fill_l1d = 1;
				}
				pf_packet.pf_metadata = prefetch_metadata;
				pf_packet.cpu = cpu;
				//pf_packet.data_index = LQ.entry[lq_index].data_index;
				//pf_packet.lq_index = lq_index;
				pf_packet.address = pf_addr >> LOG2_BLOCK_SIZE;
				pf_packet.full_addr = pf_addr;
				//pf_packet.instr_id = LQ.entry[lq_index].instr_id;
				//pf_packet.rob_index = LQ.entry[lq_index].rob_index;
				pf_packet.ip = ip;
				pf_packet.type = PREFETCH;
				pf_packet.event_cycle = current_core_cycle[cpu];

				// give a dummy 0 as the IP of a prefetch
				add_pq(&pf_packet);

				pf_issued++;

				return 1;
			}
		}

		return 0;
	}

	int CACHE::kpc_prefetch_line(uint64_t base_addr, uint64_t pf_addr, int pf_fill_level, int delta, int depth, int signature, int confidence, uint32_t prefetch_metadata)
	{
		if (PQ.occupancy < PQ.SIZE) {
			if ((base_addr>>LOG2_PAGE_SIZE) == (pf_addr>>LOG2_PAGE_SIZE)) {

				PACKET pf_packet;
				pf_packet.fill_level = pf_fill_level;
				pf_packet.pf_origin_level = fill_level;
				if(pf_fill_level == FILL_L1)
				{
					pf_packet.fill_l1d = 1;
				}
				pf_packet.pf_metadata = prefetch_metadata;
				pf_packet.cpu = cpu;
				//pf_packet.data_index = LQ.entry[lq_index].data_index;
				//pf_packet.lq_index = lq_index;
				pf_packet.address = pf_addr >> LOG2_BLOCK_SIZE;
				pf_packet.full_addr = pf_addr;
				//pf_packet.instr_id = LQ.entry[lq_index].instr_id;
				//pf_packet.rob_index = LQ.entry[lq_index].rob_index;
				pf_packet.ip = 0;
				pf_packet.type = PREFETCH;
				pf_packet.delta = delta;
				pf_packet.depth = depth;
				pf_packet.signature = signature;
				pf_packet.confidence = confidence;
				pf_packet.event_cycle = current_core_cycle[cpu];

				// give a dummy 0 as the IP of a prefetch
				add_pq(&pf_packet);

				pf_issued++;

				return 1;
			}
		}

		return 0;
	}

	int CACHE::add_pq(PACKET *packet)
	{
		// check for the latest wirtebacks in the write queue
		int wq_index = WQ.check_queue(packet);
		if (wq_index != -1) {

			// check fill level
			if (packet->fill_level < fill_level) {

				packet->data = WQ.entry[wq_index].data;

				if(fill_level == FILL_L2)
				{
					if(packet->fill_l1i)
					{
						upper_level_icache[packet->cpu]->return_data(packet);
					}
					if(packet->fill_l1d)
					{
						upper_level_dcache[packet->cpu]->return_data(packet);
					}
				}
				else
				{
					if (packet->instruction)
						upper_level_icache[packet->cpu]->return_data(packet);
					if (packet->is_data)
						upper_level_dcache[packet->cpu]->return_data(packet);
				}
			}

			HIT[packet->type]++;
			ACCESS[packet->type]++;

			WQ.FORWARD++;
			PQ.ACCESS++;

			return -1;
		}

		// check for duplicates in the PQ

		int index;
		if (cache_type == IS_STLB)
			index = PQ.check_queue_vpn(packet->address).first;
		else
			index = PQ.check_queue(packet);

		if (index != -1) {
			if (packet->fill_level < PQ.entry[index].fill_level)
			{
				PQ.entry[index].fill_level = packet->fill_level;
			}
			if((packet->instruction == 1) && (PQ.entry[index].instruction != 1))
			{
				PQ.entry[index].instruction = 1;
			}
			if((packet->is_data == 1) && (PQ.entry[index].is_data != 1))
			{
				PQ.entry[index].is_data = 1;
			}
			if((packet->fill_l1i) && (PQ.entry[index].fill_l1i != 1))
			{
				PQ.entry[index].fill_l1i = 1;
			}
			if((packet->fill_l1d) && (PQ.entry[index].fill_l1d != 1))
			{
				PQ.entry[index].fill_l1d = 1;
			}

			PQ.MERGED++;
			PQ.ACCESS++;

			return index; // merged index
		}

		// check occupancy
		if (PQ.occupancy == PQ_SIZE) {
			PQ.FULL++;

			DP ( if (warmup_complete[packet->cpu]) {
					cout << "[" << NAME << "] cannot process add_pq since it is full" << endl; });
			return -2; // cannot handle this request
		}

		/* if there is no duplicate, add it to PQ */
		if(cache_type != IS_STLB)
			index = PQ.tail;
		else{
			while(1){
				int test = PQ.update_tail();
				if(test == 64){
					PQ.remove_queue_lru();
					test = PQ.update_tail();
				}
				else
					break;
			}

			index = PQ.tail;
		}

		if(cache_type == IS_STLB){
			//cout << hex << PQ.entry[index].address << endl;
			//cout << dec << PQ.occupancy << endl;
			//cout << "--------------------------------" << endl;
			//PQ.print_pq();
		}
#ifdef SANITY_CHECK

		if (PQ.entry[index].address != 0) {
			cerr << "[" << NAME << "_ERROR] " << __func__ << " is not empty index: " << index;
			cerr << " address: " << hex << PQ.entry[index].address;
			cerr << " full_addr: " << PQ.entry[index].full_addr << dec << endl;
			assert(0);
		}
#endif

		PQ.entry[index] = *packet;

		// ADD LATENCY
		if (PQ.entry[index].event_cycle < current_core_cycle[packet->cpu])
			PQ.entry[index].event_cycle = current_core_cycle[packet->cpu] + LATENCY;
		else
			PQ.entry[index].event_cycle += LATENCY;

		PQ.occupancy++;
		PQ.tail++;
		if (PQ.tail >= PQ.SIZE)
			PQ.tail = 0;

		DP ( if (warmup_complete[PQ.entry[index].cpu]) {
				cout << "[" << NAME << "_PQ] " <<  __func__ << " instr_id: " << PQ.entry[index].instr_id << " address: " << hex << PQ.entry[index].address;
				cout << " full_addr: " << PQ.entry[index].full_addr << dec;
				cout << " type: " << +PQ.entry[index].type << " head: " << PQ.head << " tail: " << PQ.tail << " occupancy: " << PQ.occupancy;
				cout << " event: " << PQ.entry[index].event_cycle << " current: " << current_core_cycle[PQ.entry[index].cpu] << endl; });

		if (packet->address == 0)
			assert(0);

		PQ.TO_CACHE++;
		PQ.ACCESS++;

		return -1;
	}

	void CACHE::return_data(PACKET *packet)
	{
		// check MSHR information
		int mshr_index = check_mshr(packet);
		if (knob_debug_cache && cache_type >= IS_STLB) {
			uint64_t p_addr = (cache_type == IS_STLB) ? (packet->address << LOG2_PAGE_SIZE) : (packet->address << LOG2_BLOCK_SIZE);
			uint64_t v_addr = packet->full_addr ? packet->full_addr : p_addr;
			print_cache_return(packet->event_cycle, current_core_cycle[packet->cpu],
			                   get_cache_name(NAME, cache_type, packet->cpu), p_addr, v_addr, packet->instr_id, get_packet_type_name(*packet));
		}

		// ---------------------------------------------------------------------
		// Cancellation-Aware Callback & MSHR Conflict Resolution
		// ---------------------------------------------------------------------
		// When LAMP and PTW race, the winning path completes translation and frees
		// the TLB miss MSHR. Later callbacks or in-flight packets from the losing
		// path arriving here will find no active MSHR (mshr_index == -1).
		// Instead of crashing with assert(0), we recognize this as an expected
		// canceled response, safely increment late_responses_ignored, and return.
		if (mshr_index == -1) {
			if (lamp_system.is_canceled_or_late_response(packet)) {
				lamp_system.record_late_response_ignored(packet->cpu, packet);
				return;
			}
			cerr << "[" << NAME << "_MSHR] " << __func__ << " instr_id: " << packet->instr_id << " cannot find a matching entry!";
			cerr << " full_addr: " << hex << packet->full_addr;
			cerr << " address: " << packet->address << dec;
			cerr << " event: " << packet->event_cycle << " current: " << current_core_cycle[packet->cpu] << endl;
			assert(0);
		}

		// Prevent late responses from operating on a newly allocated MSHR entry
		// that reused the same index for a different translation transaction.
		if (packet->trans_id != 0 && MSHR.entry[mshr_index].trans_id != 0 && MSHR.entry[mshr_index].trans_id != packet->trans_id) {
			bool is_merged = false;
			for (uint64_t mid : MSHR.entry[mshr_index].merged_trans_ids) {
				if (mid == packet->trans_id) {
					is_merged = true;
					break;
				}
			}
			if (!is_merged) {
				lamp_system.record_late_response_ignored(packet->cpu, packet);
				return;
			}
		}

		for (uint64_t mid : packet->merged_trans_ids) {
			if (mid != 0 && mid != MSHR.entry[mshr_index].trans_id) {
				MSHR.entry[mshr_index].merged_trans_ids.push_back(mid);
			}
		}

		// MSHR holds the most updated information about this request
		// no need to do memcpy
		MSHR.num_returned++;
		MSHR.entry[mshr_index].returned = COMPLETED;
		MSHR.entry[mshr_index].data = packet->data;
		MSHR.entry[mshr_index].pf_metadata = packet->pf_metadata;
		MSHR.entry[mshr_index].hit_where = packet->hit_where;
		MSHR.entry[mshr_index].is_non_compulsory = packet->is_non_compulsory;

		// ADD LATENCY
		if (MSHR.entry[mshr_index].event_cycle < current_core_cycle[packet->cpu])
			MSHR.entry[mshr_index].event_cycle = current_core_cycle[packet->cpu] + LATENCY;
		else
			MSHR.entry[mshr_index].event_cycle += LATENCY;

		update_fill_cycle();

		DP (if (warmup_complete[packet->cpu]) {
				cout << "[" << NAME << "_MSHR] " <<  __func__ << " instr_id: " << MSHR.entry[mshr_index].instr_id;
				cout << " address: " << hex << MSHR.entry[mshr_index].address << " full_addr: " << MSHR.entry[mshr_index].full_addr;
				cout << " data: " << MSHR.entry[mshr_index].data << dec << " num_returned: " << MSHR.num_returned;
				cout << " index: " << mshr_index << " occupancy: " << MSHR.occupancy;
				cout << " event: " << MSHR.entry[mshr_index].event_cycle << " current: " << current_core_cycle[packet->cpu] << " next: " << MSHR.next_fill_cycle << endl; });
	}

	void CACHE::update_fill_cycle()
	{
		// update next_fill_cycle
		uint64_t min_cycle = UINT64_MAX;
		uint32_t min_index = MSHR.SIZE;
		for (uint32_t i=0; i<MSHR.SIZE; i++) {
			if ((MSHR.entry[i].returned == COMPLETED) && (MSHR.entry[i].event_cycle < min_cycle)) {
				min_cycle = MSHR.entry[i].event_cycle;
				min_index = i;
			}

			DP (if (warmup_complete[MSHR.entry[i].cpu]) {
					cout << "[" << NAME << "_MSHR] " <<  __func__ << " checking instr_id: " << MSHR.entry[i].instr_id;
					cout << " address: " << hex << MSHR.entry[i].address << " full_addr: " << MSHR.entry[i].full_addr;
					cout << " data: " << MSHR.entry[i].data << dec << " returned: " << +MSHR.entry[i].returned << " fill_level: " << MSHR.entry[i].fill_level;
					cout << " index: " << i << " occupancy: " << MSHR.occupancy;
					cout << " event: " << MSHR.entry[i].event_cycle << " current: " << current_core_cycle[MSHR.entry[i].cpu] << " next: " << MSHR.next_fill_cycle << endl; });
		}

		MSHR.next_fill_cycle = min_cycle;
		MSHR.next_fill_index = min_index;
		if (min_index < MSHR.SIZE) {

			DP (if (warmup_complete[MSHR.entry[min_index].cpu]) {
					cout << "[" << NAME << "_MSHR] " <<  __func__ << " instr_id: " << MSHR.entry[min_index].instr_id;
					cout << " address: " << hex << MSHR.entry[min_index].address << " full_addr: " << MSHR.entry[min_index].full_addr;
					cout << " data: " << MSHR.entry[min_index].data << dec << " num_returned: " << MSHR.num_returned;
					cout << " event: " << MSHR.entry[min_index].event_cycle << " current: " << current_core_cycle[MSHR.entry[min_index].cpu] << " next: " << MSHR.next_fill_cycle << endl; });
		}
	}

	int CACHE::check_mshr(PACKET *packet)
	{
		// search mshr
		//bool instruction_and_data_collision = false;

		for (uint32_t index=0; index<MSHR_SIZE; index++)
		{
			if (MSHR.entry[index].address == packet->address && MSHR.entry[index].traffic_only == packet->traffic_only && MSHR.entry[index].lamp_no_dram == packet->lamp_no_dram)
			{
				//if(MSHR.entry[index].instruction != packet->instruction)
				//  {
				//    instruction_and_data_collision = true;
				//  }
				//else
				//  {
				DP ( if (warmup_complete[packet->cpu]) {
						cout << "[" << NAME << "_MSHR] " << __func__ << " same entry instr_id: " << packet->instr_id << " prior_id: " << MSHR.entry[index].instr_id;
						cout << " address: " << hex << packet->address;
						cout << " full_addr: " << packet->full_addr << dec << endl; });

				return index;
				//  }
			}
		}

		//if(instruction_and_data_collision) // remove instruction-and-data collision safeguard
		//  {
		//return -2;
		//  }

		DP ( if (warmup_complete[packet->cpu]) {
				cout << "[" << NAME << "_MSHR] " << __func__ << " new address: " << hex << packet->address;
				cout << " full_addr: " << packet->full_addr << dec << endl; });

		DP ( if (warmup_complete[packet->cpu] && (MSHR.occupancy == MSHR_SIZE)) { 
				cout << "[" << NAME << "_MSHR] " << __func__ << " mshr is full";
				cout << " instr_id: " << packet->instr_id << " mshr occupancy: " << MSHR.occupancy;
				cout << " address: " << hex << packet->address;
				cout << " full_addr: " << packet->full_addr << dec;
				cout << " cycle: " << current_core_cycle[packet->cpu] << endl; });

		return -1;
	}

	void CACHE::add_mshr(PACKET *packet)
	{
		uint32_t index = 0;

		packet->cycle_enqueued = current_core_cycle[packet->cpu];

		// search mshr
		for (index=0; index<MSHR_SIZE; index++) {
			if (MSHR.entry[index].address == 0) {

				MSHR.entry[index] = *packet;
				MSHR.entry[index].returned = INFLIGHT;
				MSHR.occupancy++;

				DP ( if (warmup_complete[packet->cpu]) {
						cout << "[" << NAME << "_MSHR] " << __func__ << " instr_id: " << packet->instr_id;
						cout << " address: " << hex << packet->address << " full_addr: " << packet->full_addr << dec;
						cout << " index: " << index << " occupancy: " << MSHR.occupancy << endl; });

				break;
			}
		}
	}

	uint32_t CACHE::get_occupancy(uint8_t queue_type, uint64_t address)
	{
		if (queue_type == 0)
			return MSHR.occupancy;
		else if (queue_type == 1)
			return RQ.occupancy;
		else if (queue_type == 2)
			return WQ.occupancy;
		else if (queue_type == 3)
			return PQ.occupancy;

		return 0;
	}

	uint32_t CACHE::get_size(uint8_t queue_type, uint64_t address)
	{
		if (queue_type == 0)
			return MSHR.SIZE;
		else if (queue_type == 1)
			return RQ.SIZE;
		else if (queue_type == 2)
			return WQ.SIZE;
		else if (queue_type == 3)
			return PQ.SIZE;

		return 0;
	}

	void CACHE::increment_WQ_FULL(uint64_t address)
	{
		WQ.FULL++;
	}

	// =========================================================================
	// CACHE::handle_translation_miss
	// Handles translation misses for ITLB, DTLB, and STLB under both LAMP and baseline.
	// When knob_lamp == 1:
	//   Runs parallel LAMP lookup (L2/LLC only) against normal PTW walk.
	//   Arbitrates single-completion winner, adjusts stall latency, and cancels loser.
	// =========================================================================
	// CACHE::handle_translation_miss
	// =========================================================================
	// Unified translation miss handler for STLB (when knob_stlb == 1) and
	// L1 ITLB/DTLB (when knob_stlb == 0).
	// Executes all STLB miss accounting, FCTB lookups, STLB Prefetch Queue (PQ)
	// checks, and STLB prefetcher hooks identically in both baseline (knob_lamp == 0)
	// and LAMP (knob_lamp == 1) modes. Leaf-PTE lookup, insertion, and PTW
	// cancellation for LAMP are performed inside va_to_pa().
	// =========================================================================
	void CACHE::handle_translation_miss(uint32_t index)
	{
		uint32_t read_cpu = RQ.entry[index].cpu;                                   // Originating CPU core ID for this translation miss
		uint64_t current_vpn = RQ.entry[index].address;                            // Virtual Page Number (VPN = VA >> 12)
		uint64_t full_addr = RQ.entry[index].full_addr ? RQ.entry[index].full_addr : (current_vpn << LOG2_PAGE_SIZE); // Full 64-bit virtual address
		int iflag = (RQ.entry[index].instruction != 0 || cache_type == IS_ITLB) ? 1 : 0; // 1 if instruction fetch translation, 0 if data translation
		bool is_itlb = (iflag != 0);                                               // Boolean flag selecting ITLB vs DTLB statistics bucket
		LampSideStats &stats_side = is_itlb ? lamp_system.stats[read_cpu].itlb : lamp_system.stats[read_cpu].dtlb; // Reference to ITLB or DTLB side stats

		// Record start cycle of translation miss to measure load completion and instruction fetch latency
		lamp_system.record_translation_miss_start(read_cpu, RQ.entry[index].instr_id, is_itlb, current_core_cycle[read_cpu]);

		// Record STLB miss stream and per-PC signed VPN delta characterization
		if (cache_type == IS_STLB || !knob_stlb) {
			stlb_miss_analyzer.record_stlb_miss(read_cpu, RQ.entry[index].ip, current_vpn, is_itlb);
		}

		if (knob_realistic_ptw) {
			if (cache_type == IS_STLB) {
				if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
					uint64_t ignored_ppn;
					PACKET entry = RQ.entry[index];
					if (stlb_block_lookup(entry.address, (entry.full_addr ? entry.full_addr : entry.address), &ignored_ppn))
						stlb_block_hits++;
					else
						stlb_block_misses++;
				}

				if (unsigned(RQ.entry[index].instruction) != 0) {
					stlb_misses[1]++;
					iflag = 1;
					decay_timer++;
					decay_conf_timer++;
				} else {
					stlb_misses[0]++;
				}

				if (iflag == 1) {
					refresh_fctb(current_core_cycle[read_cpu]);
					pair<int, int> answer = check_hit_stlb_pq(RQ.entry[index].address);
					if (answer.first != -1) {
						if (PQ.entry[answer.first].free_bit == 1 && PQ.entry[answer.first].free_distance != 0) {
							rfhits[1]++;
							free_hits[PQ.entry[answer.first].free_distance + 6 + (PQ.entry[answer.first].free_distance < 0) * 1]++;
						} else {
							rfhits[0]++;
						}

						if (warmup_complete[read_cpu]) {
							if (PQ.entry[answer.first].irip)
								irip_hits++;
							else
								sdp_hits++;

							if (answer.second == 0) {
								uint64_t num_cycles = current_core_cycle[read_cpu] - PQ.return_event_cycle(answer.first);
								if (num_cycles < PQ.entry[answer.first].stall_cycles) {
									add_stall_prefetch(PQ.entry[answer.first].stall_cycles - num_cycles, read_cpu);
								}
							}
						}

						uint64_t pa = 0;
						if (answer.second == 0) {
							pa = PQ.entry[answer.first].data;
							if (PQ.entry[answer.first].lad == 1)
								hit_prefetches_lad++;
							PQ.remove_queue_prefetch(&PQ.entry[answer.first], answer.first);
						}

						pf_hits_pq++;

						stats_side.triggers++;
						stats_side.ptw_wins++;
						stats_side.ptw_tlb_fills++;
						stats_side.hist_ptw_translation_latency.record(0);
						stats_side.load_translation_count++;
						lamp_system.fill_leaf_cache(read_cpu, current_vpn, pa >> LOG2_PAGE_SIZE, RQ.entry[index].hit_where);

						vpn_history.insert(current_vpn);
						RQ.entry[index].data = pa >> LOG2_PAGE_SIZE;
						RQ.entry[index].event_cycle = current_core_cycle[read_cpu];
						return_data(&RQ.entry[index]);

						int *free_indexes = sorted_free_distances();
						stlb_prefetcher_operate(RQ.entry[index].address, RQ.entry[index].ip, 0, RQ.entry[index].type, answer.first, warmup_complete[read_cpu], free_indexes, RQ.entry[index].instr_id, iflag);
						stlb_prefetcher_cache_fill(RQ.entry[index].address, 0, 0, 0, 0);
						return;
					}
					pf_misses_pq++;
				}
			}

			lamp_system.start_realistic_walk(read_cpu, RQ.entry[index].instr_id, full_addr, current_vpn,
			                                 RQ.entry[index].ip, RQ.entry[index].type, is_itlb, cache_type);
			return;
		}

		if (cache_type == IS_STLB) {
			if (stlb_block_mode == STLB_BLOCK_ANALYSIS) {
				uint64_t ignored_ppn;
				PACKET entry = RQ.entry[index];
				if (stlb_block_lookup(entry.address, (entry.full_addr ? entry.full_addr : entry.address), &ignored_ppn))
					stlb_block_hits++;
				else
					stlb_block_misses++;
				for (uint32_t k = 0; k < NUM_SHADOW_STLB_CONFIGS; ++k) {
					shadow_stlb_multi[k].lookup(entry.address);
				}
			}
			uint64_t pa = 0;
			pair<int, int> answer;

			int *free_indexes;
			free_indexes = sorted_free_distances();

			if (unsigned(RQ.entry[index].instruction) != 0) {
				stlb_misses[1]++;                                                  // Increment I-STLB MISSES counter
				iflag = 1;
				decay_timer++;
				decay_conf_timer++;
			} else {
				stlb_misses[0]++;                                                  // Increment D-STLB MISSES counter
			}

			int fctb_found_pos = -10;
			if (iflag == 1) {
				refresh_fctb(current_core_cycle[read_cpu]);
				fctb_found_pos = search_fctb(RQ.entry[index].address);
				answer = check_hit_stlb_pq(RQ.entry[index].address);
			} else {
				answer = make_pair(-1, -1);
			}

			VA_TO_PA_RESULT v2p = {};
			if (answer.first == -1) {
				if (iflag) {
					if (fctb_found_pos == -10) {
						v2p = va_to_pa(read_cpu, RQ.entry[index].instr_id, full_addr, RQ.entry[index].address, RQ.entry[index].ip, RQ.entry[index].type, iflag, 0);
						pa = v2p.pa;
						RQ.entry[index].hit_where = v2p.hit_where;
						RQ.entry[index].is_non_compulsory = v2p.is_non_compulsory;
						int victim_entry = fctb_replacement_policy();
						fctb[victim_entry][0] = current_vpn;
						fctb[victim_entry][1] = (RQ.entry[index].full_addr & 0x7000) / 4096;
						fctb[victim_entry][2] = current_core_cycle[read_cpu];
						fctb[victim_entry][3] = v2p.cstall;
					} else {
						pa = va_to_pa_prefetch(read_cpu, full_addr, RQ.entry[index].address);
						if (pa == 0) {
							v2p = va_to_pa(read_cpu, RQ.entry[index].instr_id, full_addr, RQ.entry[index].address, RQ.entry[index].ip, RQ.entry[index].type, iflag, 0);
							pa = v2p.pa;
							RQ.entry[index].hit_where = v2p.hit_where;
							RQ.entry[index].is_non_compulsory = v2p.is_non_compulsory;
						} else {
							// Satisfied by FCTB prefetch without a page table walk
							stats_side.triggers++;
							stats_side.ptw_wins++;
							stats_side.ptw_tlb_fills++;
							stats_side.hist_ptw_translation_latency.record(0);
							stats_side.load_translation_count++;
							lamp_system.fill_leaf_cache(read_cpu, current_vpn, pa >> LOG2_PAGE_SIZE, RQ.entry[index].hit_where);
						}
					}
				} else {
					v2p = va_to_pa(read_cpu, RQ.entry[index].instr_id, full_addr, RQ.entry[index].address, RQ.entry[index].ip, RQ.entry[index].type, iflag, 0);
					pa = v2p.pa;
					RQ.entry[index].hit_where = v2p.hit_where;
					RQ.entry[index].is_non_compulsory = v2p.is_non_compulsory;
				}
				if (iflag == 1)
					pf_misses_pq++;
			} else {
				if (PQ.entry[answer.first].free_bit == 1 && PQ.entry[answer.first].free_distance != 0) {
					rfhits[1]++;
					free_hits[PQ.entry[answer.first].free_distance + 6 + (PQ.entry[answer.first].free_distance < 0) * 1]++;
				} else {
					rfhits[0]++;
				}

				if (warmup_complete[cpu]) {
					uint64_t num_cycles;

					if (PQ.entry[answer.first].irip)
						irip_hits++;
					else
						sdp_hits++;

					if (answer.second == 0) {
						num_cycles = current_core_cycle[read_cpu] - PQ.return_event_cycle(answer.first);
						if (num_cycles < PQ.entry[answer.first].stall_cycles) {
							add_stall_prefetch(PQ.entry[answer.first].stall_cycles - num_cycles, read_cpu);
						}
					}
				}

				if (answer.second == 0) {
					pa = PQ.entry[answer.first].data;
					if (PQ.entry[answer.first].lad == 1)
						hit_prefetches_lad++;
					PQ.remove_queue_prefetch(&PQ.entry[answer.first], answer.first);
				}

				pf_hits_pq++;

				// Record STLB PQ hit in LampSideStats
				stats_side.triggers++;
				stats_side.ptw_wins++;
				stats_side.ptw_tlb_fills++;
				stats_side.hist_ptw_translation_latency.record(0);
				stats_side.load_translation_count++;
				lamp_system.fill_leaf_cache(read_cpu, current_vpn, pa >> LOG2_PAGE_SIZE, RQ.entry[index].hit_where);
			}

			vpn_history.insert(current_vpn);
			RQ.entry[index].data = pa >> LOG2_PAGE_SIZE;
			RQ.entry[index].event_cycle = current_core_cycle[read_cpu];
			return_data(&RQ.entry[index]);

			if (iflag == 1) {
				free_indexes = sorted_free_distances();
				stlb_prefetcher_operate(RQ.entry[index].address, RQ.entry[index].ip, 0, RQ.entry[index].type, answer.first, warmup_complete[cpu], free_indexes, RQ.entry[index].instr_id, iflag);
				stlb_prefetcher_cache_fill(RQ.entry[index].address, 0, 0, 0, 0);
			}
		} else {
			// STLB OFF (B0 / L0): ITLB or DTLB miss directly invokes va_to_pa (which runs PTW or LAMP+PTW)
			VA_TO_PA_RESULT v2p = va_to_pa(read_cpu, RQ.entry[index].instr_id, full_addr, current_vpn, RQ.entry[index].ip, RQ.entry[index].type, iflag, 0);
			uint64_t pa = v2p.pa;                                                  // Translated 64-bit physical address
			RQ.entry[index].hit_where = v2p.hit_where;                             // Record cache level that served leaf PTE
			RQ.entry[index].is_non_compulsory = v2p.is_non_compulsory;             // Record non-compulsory status

			RQ.entry[index].data = pa >> LOG2_PAGE_SIZE;
			RQ.entry[index].event_cycle = current_core_cycle[read_cpu];
			return_data(&RQ.entry[index]);
		}
	}
