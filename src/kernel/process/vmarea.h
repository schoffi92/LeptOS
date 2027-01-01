#pragma once

#include <stdint.h>

/* Reserved address space, its pages made at the first touch (vmarea.c). */

struct process;

/* The current process touched `addr`, where there is no page: 1 if an area
   allows it and the page is there now, else 0 (a real fault). */
int area_fault(uint64_t addr, int write);

/* Where an area (or a piece of the guest's memory, hvm.c) overlapping
   [start, end) ends; 0: none does. */
uint64_t area_overlap_end(struct process *p, uint64_t start, uint64_t end);

/* The first address from start on with no area in the size bytes after it;
   the list is walked once. (Mapped pages may be there.) */
uint64_t area_find_gap(struct process *p, uint64_t start, uint64_t size);

/* No area in [start, end) any more (its pages are the caller's business).
   0, or -1 when there was no memory to split one (nothing changed). */
int area_remove(struct process *p, uint64_t start, uint64_t end);

/* mprotect for pages and areas, arguments checked: 0 or RAT_E*. */
int64_t area_protect(struct process *p, uint64_t addr, uint64_t len, uint64_t prot);

/* fork: the child's list is a copy of the parent's. 0, or -1 (no memory). */
int area_fork(struct process *parent, struct process *child);
void area_free_all(struct process *p);

/* SYS_VM. */
int64_t area_sys_vm(struct process *p, uint64_t op, uint64_t addr, uint64_t len, uint64_t arg);
