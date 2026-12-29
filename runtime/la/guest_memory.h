/*
 * guest_memory.h - the game's memory ("guest" memory: the memory the Switch game believes it has).
 *
 * The translated code reads game address `a` at mem + a (32-bit addresses). On the PC a 4 GiB block is
 * reserved and opened up part by part (memory_pc.c); on the Wii U real memory is placed there (memory_wiiu.c).
 * Numbers in it have their lowest byte first; the Wii U has the highest first.
 *
 * From ZLAA (Copyright (c) 2026 timbo722, MIT: see licenses/ZLAA-LICENSE).
 * Changed for ZLAU: 4 GiB instead of 64, no shared-memory files, byte order.
 */
#ifndef GUEST_MEMORY_H
#define GUEST_MEMORY_H

#include <stdint.h>
#include <string.h>
#include "guest_mem.h"

#define GUEST_PAGE 0x1000ull

/* Access rights, numbered as the Switch's system numbers them */
#define GMEM_NONE  0
#define GMEM_READ  1
#define GMEM_WRITE 2

#define guest_mem g_guest_base           /* where game address 0 is in our own memory */
#define guest_mem_size 0x100000000ull

extern uint32_t gmem_real_end;                                   /* no memory from this address on (arena.c) */
int gmem_reserve(void);                                          /* 0 on success */
void gmem_report(void);                                          /* what is used, to the log */
uint32_t gmem_touched(uint32_t addr, uint32_t size);              /* how much of it was ever used (0 on the Wii U) */
int gmem_protect(uint64_t addr, uint64_t size, int perm);        /* 0 on success */
int gmem_decommit(uint64_t addr, uint64_t size);   /* give the RAM back; reads 0 when mapped again */
/* Move the pages at src to dst (contents included); src is left reserved with no access. */
int gmem_move(uint64_t dst, uint64_t src, uint64_t size);

/* (g_ld32, g_st64... for reading and writing it from our own code are in guest_mem.h) */

#endif
