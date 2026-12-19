/* Lab 3: the MMU, the hardware side of four-level page tables, with a TLB.
 *
 * The tables and their entries are laid out as pagetable.h describes. The
 * software of vm.c fills the tables, and mmu_translate walks them.
 *
 * Who calls the functions of this file:
 *
 *   mmu_translate        frame/cpu/mem.c, the memory access unit of the
 *                        CPU, once for every page an access touches:
 *                        fetches, loads and stores of the guest, and the
 *                        copies of frame/os/copy.c for the system calls;
 *                        frame/os/loader.c, to find the physical page of a
 *                        page it has mapped
 *   mmu_tlb_flush        mmu_set_cr3 (frame/cpu/cr3.c), and frame/main.c
 *                        before the program starts
 *   mmu_tlb_invalidate   software that changed an entry that had PTE_P,
 *                        as with the instruction invlpg of x86
 *
 * What they use:
 *
 *   pagetable.h          pt_index, pte_read, pte_write, pte_addr, written
 *                        by you
 *   mcpu.h               mmu_cr3(), the physical address of the PML4; the
 *                        counters tlb_hits, tlb_misses and page_faults
 *                        (frame/cpu/cr3.c); PTE_PS and HUGE_PAGE_SIZE for
 *                        huge pages (part 3)
 *
 * The tables live in guest physical memory, so a walk costs up to four
 * memory accesses. pte_read and pte_write go through the cache of lab 2
 * like any other access, which makes the cost of a TLB miss part of the
 * counts of --stats. Do not reach the tables with dram_ptr: the cache
 * holds lines of memory, so a write that bypasses the cache is not seen
 * by a read through it, and the other way round.
 *
 * The TLB is the data structure of this file: define it here, as static
 * variables. mcpu.h has the contract of every function below.
 *
 * Part 2 of the lab uses pages of PAGE_SIZE bytes only. Part 3 adds huge
 * pages: an entry of level 1 with PTE_PS maps a huge page, and the TLB
 * holds pages of both sizes. The contracts in mcpu.h say what part 3 adds.
 */
#include "mcpu.h"
#include "pagetable.h"

/* TLB： 1 sets * 64 ways = 64 entries */
typedef struct {
    int valid;      // Is this valid?
    int dirty;      // Is entry dirty?
    int RWbit;      // Read only or Read and Write
    int Abit;       // Clock bit
    unsigned size;  // Note the size
    uint64_t vpn;    // The virtul address
    uint64_t ppn;    // The physical address
} TLBEntry;
static const int TLBWays = 64;
static TLBEntry TLB[64];

/**
 * Find the target index in TLB
 * Following functions are helper function to get info
 */
/**
 * 1. getVPN :
 * return va's VPN part to help to check hit.
 */
static uint64_t getVPN(uint64_t va, unsigned size) {
    uint64_t mask;
    if (size == HUGE_PAGE_SIZE) {
        mask = ((1ull << 48) - 1) & ~((1ull << 21) - 1);
        return va & mask;
    } else if (size == PAGE_SIZE){
        mask = ((1ull << 48) - 1) & ~((1ull << 12) - 1);
        return va & mask; 
    } else {
        return -1;
    }
}
/**
 * 2. findTLBidx:
 * return TLB entry index if it exists,
 * otherwise return -1
 */
static int findTLBidx(uint64_t va) {
    for (int idx = 0; idx < TLBWays; idx++) {
        if (TLB[idx].valid) {
            if (TLB[idx].vpn == getVPN(va, TLB[idx].size)) {
                return idx;     // Find it.
            }
        }
    }
    return -1;      // Not found.
}

/**
 * 3. replaceIdx :
 * Find the replace TLB entry :
 * If there is invaild entry, return its idx
 * else return entry whose Abit is 0
 */
static unsigned replaceIdx(void) {
    unsigned A0idx = 0;
    for (unsigned i = 0; i < TLBWays; i++) {
        if (!TLB[i].valid) {
            return i;
        } 
        if (!TLB[i].Abit) {
            A0idx = i;
        }
    }
    return A0idx;
}

/**
 * 4. getOffset :
 * return PPO/VPO using the TLB's size
 * HUGE_PAGE_SIZE : 0x1fffff
 * PAGE_SIZE : 0xfff
 */
static uint64_t getOffset(uint64_t va, unsigned size) {
    if (size == HUGE_PAGE_SIZE) {
        return va & 0x1fffff;
    } else if (size == PAGE_SIZE) {
        return va & 0xfff;
    } else {
        return -1;
    }
}

/**
 * Write back functions
 * Folowing functions : write back data and set the flags
 */
/**
 * 1. walkPage : 
 * traverse the whole pages to set data
 * if PTE_P is 0, return 0 (failed)
 * else return size (HUGE_PAGE_SIZE or PAGE_SIZE)
 */
static unsigned walkPage(uint64_t va, uint64_t *tptr, uint64_t *eptr, unsigned *iptr) {
    *tptr = mmu_cr3();      // Get the 1st page
    for (int lvl = 3; lvl >= 0; lvl--) {
        *iptr = pt_index(va, lvl);
        *eptr = pte_read(*tptr, *iptr);
        if (!(*eptr & PTE_P)) {
            return 0;
        }
        if (lvl == 1 && *eptr & PTE_PS) {
            return HUGE_PAGE_SIZE;
        }
        if (lvl != 0) {
            *tptr = pte_addr(*eptr);
        }
    }
    return PAGE_SIZE;
}

/**
 * 2. writeBack :
 * Write back the data to TLB entry.
 */
static void writeBack(TLBEntry *tlb, uint64_t va, uint64_t entry, 
               unsigned flags, unsigned size) {
    tlb->vpn = getVPN(va, size);
    tlb->ppn = pte_addr(entry);
    tlb->valid = 1;
    tlb->dirty = !!(flags & PTE_D);
    tlb->RWbit = !!(flags & PTE_W);
    tlb->Abit = !!(flags & PTE_A);
    tlb->size = size;
}

void mmu_tlb_flush(void)
{
    /* TODO: empty the TLB, as the contract of mmu_tlb_flush in mcpu.h
     * requires. */
    for (int i = 0; i < TLBWays; i++) {
        TLB[i].valid = 0;
    }
}

void mmu_tlb_invalidate(uint64_t va)
{
    /* TODO: remove the page that holds va from the TLB, a page of either
     * size, as the contract of mmu_tlb_invalidate in mcpu.h requires. */
    int idx = findTLBidx(va);
    if (idx != -1) {
        TLB[idx].valid = 0;
        return;
    } else {
        return;
    }
}

int mmu_translate(uint64_t va, int acc, uint64_t *pa)
{
    /* TODO: translate va as the contract of mmu_translate in mcpu.h
     * requires: the result and the page faults, the TLB and its counters,
     * PTE_A and PTE_D. The size and the replacement of the TLB are yours
     * to choose, for example 64 entries, fully associative, replaced by
     * LRU. */
    int tlb_idx = findTLBidx(va);
    unsigned flags = 0;
    unsigned size = 0;
    unsigned entry_idx = 0;
    uint64_t table, entry;
    /* Page hits */
    if (tlb_idx != -1) {
        if ((acc == MEM_WRITE) && TLB[tlb_idx].RWbit) {
            if (!TLB[tlb_idx].dirty) {
                tlb_misses++;
                size = walkPage(va, &table, &entry, &entry_idx);
                flags |= PTE_A | PTE_D | PTE_W;
                if (!(entry & PTE_A) || !(entry & PTE_D)) {
                    pte_write(table, entry_idx, entry | flags);
                }
                writeBack(&TLB[tlb_idx], va, entry, flags, size);
                *pa = TLB[tlb_idx].ppn | getOffset(va, TLB[tlb_idx].size);
                return 0;
            } else {
                tlb_hits++;
                *pa = TLB[tlb_idx].ppn | getOffset(va, TLB[tlb_idx].size);
                return 0;
            }
        } else if ((acc == MEM_WRITE) && !TLB[tlb_idx].RWbit) {
            page_faults++;
            tlb_hits++;
            return -1;
        } else {
            tlb_hits++;
            *pa = TLB[tlb_idx].ppn | getOffset(va, TLB[tlb_idx].size);
            return 0;
        }
    } else {    //  Page misses
        size = walkPage(va, &table, &entry, &entry_idx);
        tlb_idx = replaceIdx();
        tlb_misses++;
        if (size == 0) {
            page_faults++;
            return -1;
        } else {
            if (acc == MEM_WRITE && (entry & PTE_W)) {
                flags |= PTE_A | PTE_D | PTE_W;
                writeBack(&TLB[tlb_idx], va, entry, flags, size);
                if (!(entry & PTE_A) || !(entry & PTE_D)) {
                    pte_write(table, entry_idx, entry | flags);
                }
                *pa = TLB[tlb_idx].ppn | getOffset(va, size);
                return 0;
            } else if (acc == MEM_WRITE && !(entry & PTE_W)) {
                page_faults++;
                flags |= PTE_A;
                if (!(entry & PTE_A)) {
                    pte_write(table, entry_idx, entry | flags);
                }
                writeBack(&TLB[tlb_idx], va, entry, (flags | (entry & PTE_D)) & ~PTE_W, size);
                return -1;
            } else {
                flags |= PTE_A | (entry & (PTE_W | PTE_D));
                if (!(entry & PTE_A)) {
                    pte_write(table, entry_idx, entry | flags);
                }
                writeBack(&TLB[tlb_idx], va, entry, flags, size);
                *pa = TLB[tlb_idx].ppn | getOffset(va, size);
                return 0;
            }
        }
    }
}
