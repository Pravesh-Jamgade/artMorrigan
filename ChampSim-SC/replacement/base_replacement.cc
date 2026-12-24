#include "cache.h"

uint32_t CACHE::find_victim(uint32_t cpu, uint64_t instr_id, uint32_t set, const BLOCK *current_set, uint64_t ip, uint64_t full_addr, uint32_t type)
{
    // Optional SRRIP replacement policy for baseline 1-PTE STLB (analysis / P2TLB)
    if (cache_type == IS_STLB && stlb_repl_policy == STLB_REPL_RRIP) {
        return stlb_srrip_victim(set);
    }

    // baseline LRU replacement policy for other caches 
    return lru_victim(cpu, instr_id, set, current_set, ip, full_addr, type); 
}

uint32_t CACHE::stlb_srrip_victim(uint32_t set)
{
    // 1. Prefer an invalid way first.
    for (uint32_t way = 0; way < NUM_WAY; ++way) {
        if (block[set][way].valid == false) {
            return way;
        }
    }

    // 2. SRRIP victim selection with in-place aging: find max RRPV among valid
    //    ways, age all ways by (rrpv_max - max_rrpv), and pick first way at rrpv_max.
    const uint8_t rmax = stlb_rrip_max();
    uint8_t max_rrpv = 0;
    for (uint32_t way = 0; way < NUM_WAY; ++way) {
        if (block[set][way].rrpv > max_rrpv) {
            max_rrpv = block[set][way].rrpv;
        }
    }
    if (max_rrpv < rmax) {
        const uint8_t delta = static_cast<uint8_t>(rmax - max_rrpv);
        for (uint32_t way = 0; way < NUM_WAY; ++way) {
            const uint32_t aged = static_cast<uint32_t>(block[set][way].rrpv) + delta;
            block[set][way].rrpv = (aged > rmax) ? rmax : static_cast<uint8_t>(aged);
        }
    }
    for (uint32_t way = 0; way < NUM_WAY; ++way) {
        if (block[set][way].rrpv == rmax) {
            return way;
        }
    }

    cerr << "[" << NAME << "] " << __func__ << " no SRRIP victim! set: " << set << endl;
    assert(0);
    return 0;
}

void CACHE::update_replacement_state(uint32_t cpu, uint32_t set, uint32_t way, uint64_t full_addr, uint64_t ip, uint64_t victim_addr, uint32_t type, uint8_t hit)
{
    if (type == WRITEBACK) {
        if (hit) // wrietback hit does not update LRU state
            return;
    }

    if (cache_type == IS_STLB && stlb_repl_policy == STLB_REPL_RRIP) {
        if (hit) {
            // Hit-Priority SRRIP: promote RRPV to 0 (near-immediate re-reference).
            block[set][way].rrpv = 0;
        } else {
            // Demand fills insert at long re-reference (rrpv_max - 1);
            // speculative prefetch fills insert at distant re-reference (rrpv_max).
            block[set][way].rrpv = (type == PREFETCH) ? stlb_rrip_max() : stlb_rrip_insert_long();
        }
        return;
    }

    return lru_update(set, way);
}

uint32_t CACHE::lru_victim(uint32_t cpu, uint64_t instr_id, uint32_t set, const BLOCK *current_set, uint64_t ip, uint64_t full_addr, uint32_t type)
{
    uint32_t way = 0;

    // fill invalid line first
    for (way=0; way<NUM_WAY; way++) {
        if (block[set][way].valid == false) {

            DP ( if (warmup_complete[cpu]) {
            cout << "[" << NAME << "] " << __func__ << " instr_id: " << instr_id << " invalid set: " << set << " way: " << way;
            cout << hex << " address: " << (full_addr>>LOG2_BLOCK_SIZE) << " victim address: " << block[set][way].address << " data: " << block[set][way].data;
            cout << dec << " lru: " << block[set][way].lru << endl; });

            break;
        }
    }

    // LRU victim
    if (way == NUM_WAY) {
        for (way=0; way<NUM_WAY; way++) {
            if (block[set][way].lru == NUM_WAY-1) {

                DP ( if (warmup_complete[cpu]) {
                cout << "[" << NAME << "] " << __func__ << " instr_id: " << instr_id << " replace set: " << set << " way: " << way;
                cout << hex << " address: " << (full_addr>>LOG2_BLOCK_SIZE) << " victim address: " << block[set][way].address << " data: " << block[set][way].data;
                cout << dec << " lru: " << block[set][way].lru << endl; });

                break;
            }
        }
    }

    if (way == NUM_WAY) {
        cerr << "[" << NAME << "] " << __func__ << " no victim! set: " << set << endl;
        assert(0);
    }

    return way;
}

void CACHE::lru_update(uint32_t set, uint32_t way)
{
    // update lru replacement state
    for (uint32_t i=0; i<NUM_WAY; i++) {
        if (block[set][i].lru < block[set][way].lru) {
            block[set][i].lru++;
        }
    }
    block[set][way].lru = 0; // promote to the MRU position
}

void CACHE::replacement_final_stats()
{

}

#ifdef NO_CRC2_COMPILE
void InitReplacementState()
{
    
}

uint32_t GetVictimInSet (uint32_t cpu, uint32_t set, const BLOCK *current_set, uint64_t PC, uint64_t paddr, uint32_t type)
{
    return 0;
}

void UpdateReplacementState (uint32_t cpu, uint32_t set, uint32_t way, uint64_t paddr, uint64_t PC, uint64_t victim_addr, uint32_t type, uint8_t hit)
{
    
}

void PrintStats_Heartbeat()
{
    
}

void PrintStats()
{

}
#endif
