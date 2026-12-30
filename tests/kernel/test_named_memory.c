// SPDX-License-Identifier: BSD-2-Clause-Patent
// Run the private helper with a four-page object and mock CPM.
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>

typedef int kern_return_t;
typedef unsigned ppnum_t;
typedef uint64_t vm_size_t, memory_object_offset_t;
typedef struct Page { struct Page *next; bool vmp_busy; ppnum_t phys; } *vm_page_t;
typedef struct Object { bool internal; vm_size_t vo_size; vm_page_t slots[4]; } *vm_object_t;
typedef struct Entry {
    bool is_object;
    vm_size_t offset, data_offset, size;
    vm_object_t object;
} *vm_named_entry_t, *ipc_port_t;

enum { KERN_SUCCESS, KERN_INVALID_ARGUMENT, KERN_ABORTED, KERN_RESOURCE_SHORTAGE, KERN_NO_SPACE, KERN_MEMORY_PRESENT };
enum { PAGE_SIZE = 4096, THREAD_ABORTSAFE = 2, KMA_ZERO = 4, VM_KERN_MEMORY_HV = 8 };
#define TRUE true
#define FALSE false
#define VM_OBJECT_NULL NULL
#define VM_PAGE_NULL NULL
#define atop(n) ((n) / PAGE_SIZE)
#define page_aligned(n) ((n) % PAGE_SIZE == 0)
#define vm_convert_port_to_named_entry(p) (p)
#define vm_named_entry_to_vm_object(e) ((e)->object)
#define NEXT_PAGE(p) ((p)->next)
#define NEXT_PAGE_PTR(p) (&(p)->next)
#define VM_PAGE_GET_PHYS_PAGE(p) ((p)->phys)

static unsigned vm_page_free_count, vm_page_free_target = 1, allocations, released;
enum { TH_OPT_VMPRIV = 1 };
static unsigned options, waits;
static bool cancel, exhausted;
static vm_object_t locked;

static bool vm_page_wait(int mode) {
    assert(!locked && mode == THREAD_ABORTSAFE);
    ++waits;
    assert(waits < 1000000);
    // vm_page_wait treats THREAD_NOT_WAITING as success before checking for abort.
    if ((options & TH_OPT_VMPRIV) && vm_page_free_count) return true;
    if (cancel) return false;
    vm_page_free_count = vm_page_free_target;
    return true;
}

static int cpm_allocate(vm_size_t size, vm_page_t *out, ppnum_t max, ppnum_t mask, bool wire, int flags) {
    assert(!locked && vm_page_free_count && !max && mask == atop(size) - 1 && wire && flags == KMA_ZERO);
    allocations++;
    if (exhausted) return KERN_NO_SPACE;
    *out = NULL;
    for (unsigned i = atop(size); i > 0; --i) {
        vm_page_t page = malloc(sizeof(*page));
        *page = (struct Page){ *out, true, 16 + i - 1 };
        *out = page;
    }
    return KERN_SUCCESS;
}

static void VM_PAGE_FREE(vm_page_t p) {
    assert(!locked && !p->next && p->vmp_busy);
    released++;
    free(p);
}

static void vm_object_lock(vm_object_t o) { assert(!locked); locked = o; }
static void vm_object_unlock(vm_object_t o) { assert(locked == o); locked = NULL; }

static vm_page_t vm_page_lookup(vm_object_t o, vm_size_t offset) {
    assert(o == locked && page_aligned(offset) && offset < o->vo_size);
    return o->slots[atop(offset)];
}

static void vm_page_insert_wired(vm_page_t p, vm_object_t o, vm_size_t offset, int tag) {
    assert(!vm_page_lookup(o, offset) && !p->next && p->vmp_busy && tag == VM_KERN_MEMORY_HV);
    o->slots[atop(offset)] = p;
}

#include "entry.h"

int main(void) {
    struct Object o = { .internal = true, .vo_size = 4 * PAGE_SIZE };
    struct Entry e = { true, 0, 0, o.vo_size, &o };
    ppnum_t first = 99;
#define populate(off, len) mach_memory_entry_populate_contiguous(&e, off, len, &first)
    assert(mach_memory_entry_populate_contiguous(NULL, 0, PAGE_SIZE, &first) == KERN_INVALID_ARGUMENT);
    assert(mach_memory_entry_populate_contiguous(&e, 0, PAGE_SIZE, NULL) == KERN_INVALID_ARGUMENT);
    e.size -= PAGE_SIZE;
    assert(populate(0, PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    e.size = o.vo_size;
    o.internal = false;
    assert(populate(0, PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    o.internal = true;
    assert(populate(0, 0) == KERN_INVALID_ARGUMENT);
    assert(populate(0, PAGE_SIZE / 2) == KERN_INVALID_ARGUMENT);
    assert(populate(0, 3 * PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    assert(populate(1, PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    assert(populate(UINT64_MAX - PAGE_SIZE + 1, PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    assert(populate(3 * PAGE_SIZE, 2 * PAGE_SIZE) == KERN_INVALID_ARGUMENT);
    vm_page_free_target = 2;
    vm_page_free_count = 1;
    cancel = true;
    assert(populate(0, PAGE_SIZE) == KERN_ABORTED && !allocations);
    options = TH_OPT_VMPRIV;
    waits = 0;
    assert(populate(0, PAGE_SIZE) == KERN_RESOURCE_SHORTAGE);
    assert(waits == 1 && !allocations && !locked && first == 99 && !o.slots[0]);
    vm_page_free_count = 0;
    assert(populate(0, PAGE_SIZE) == KERN_ABORTED && !allocations);
    options = 0;
    cancel = false;
    exhausted = true;
    assert(populate(0, PAGE_SIZE) == KERN_NO_SPACE && first == 99);
    exhausted = false;
    assert(populate(2 * PAGE_SIZE, 2 * PAGE_SIZE) == KERN_SUCCESS && first == 16);
    assert(o.slots[2]->phys == first && o.slots[3]->phys == first + 1);
    assert(!locked && !o.slots[2]->vmp_busy && !o.slots[3]->vmp_busy);
    first = 99;
    assert(populate(0, 4 * PAGE_SIZE) == KERN_MEMORY_PRESENT);
    assert(!locked && first == 99 && released == 4 && !o.slots[0] && !o.slots[1]);
    free(o.slots[2]);
    free(o.slots[3]);
}
