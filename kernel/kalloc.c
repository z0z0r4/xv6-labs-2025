// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
  int COW_ref_count[PHYSTOP / PGSIZE];
} kmem;

// Return -1 if failed, or previous ref count
int
cow_ref_inc(void *pa)
{
  int idx = (uint64)pa / PGSIZE;
  if (idx >= PHYSTOP / PGSIZE || idx < 0) {
    return -1;
  }
  acquire(&kmem.lock);
  int ref_c = kmem.COW_ref_count[idx];
  kmem.COW_ref_count[idx]++;
  release(&kmem.lock);
  return ref_c;
}

// Return -1 if failed, or previous ref count
int
cow_ref_dec(void *pa)
{
  int idx = (uint64)pa / PGSIZE;
  if (idx >= PHYSTOP / PGSIZE || idx < 0) {
    return -1;
  }
  acquire(&kmem.lock);
  int ref_c = kmem.COW_ref_count[idx];
  kmem.COW_ref_count[idx]--;
  release(&kmem.lock);
  return ref_c;
}

// Return 0 if successful, or -1 failed
int
set_COW_ref_count(void *pa, int count)
{
  int idx = (uint64)pa / PGSIZE;
  if (idx >= PHYSTOP / PGSIZE || idx < 0) {
    return -1;
  }
  acquire(&kmem.lock);
  kmem.COW_ref_count[idx] = count;
  release(&kmem.lock);
  return 0;
}

// Return ref count if successful, or -1 failed
int
get_COW_ref_count(void *pa)
{
  int idx = (uint64)pa / PGSIZE;
  if (idx >= PHYSTOP / PGSIZE || idx < 0) {
    return -1;
  }
  acquire(&kmem.lock);
  int count = kmem.COW_ref_count[idx];
  release(&kmem.lock);
  return count;
}

void
free_ref_count()
{
  for (int i = 0; i < PHYSTOP / PGSIZE; i++) {
    kmem.COW_ref_count[i] = 1; // For freerange
  }
}

void
kinit()
{
  initlock(&kmem.lock, "kmem");
  free_ref_count();
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  int idx = (uint64)pa / PGSIZE;
  
  acquire(&kmem.lock);
  kmem.COW_ref_count[idx]--;
  if (kmem.COW_ref_count[idx] < 0) {
    panic("kfree: ref count < 0");
  }

  if (kmem.COW_ref_count[idx] == 0) {
    // Fill with junk to catch dangling refs.
    memset(pa, 1, PGSIZE);

    r = (struct run*)pa;

    r->next = kmem.freelist;
    kmem.freelist = r;
    kmem.COW_ref_count[idx] = 0;
  }

  // if ref count >= 1, skip
  release(&kmem.lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r) {
    kmem.freelist = r->next;
    int idx = (uint64)r / PGSIZE;
    kmem.COW_ref_count[idx] = 1;
  }
  release(&kmem.lock);

  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk
  return (void*)r;
}
