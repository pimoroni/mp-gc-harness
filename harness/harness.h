#ifndef GC_HARNESS_H
#define GC_HARNESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "py/gc.h"
#include "py/runtime.h"

#if defined(MICROPY_GC_ENABLE_CONTAINS_NO_GC_POINTERS) && MICROPY_GC_ENABLE_CONTAINS_NO_GC_POINTERS
#define HARNESS_HAS_NO_SCAN (1)
#else
#define HARNESS_HAS_NO_SCAN (0)
#endif

#define HARNESS_ROOT_COUNT (2 * 1024 * 1024)
#define HARNESS_HEAP_STORAGE_BYTES (4 * 1024 * 1024)
#define HARNESS_MAX_HEAP_REQUESTS (256)

typedef struct _harness_object_t {
    const mp_obj_type_t *type;
    uintptr_t id;
} harness_object_t;

extern void *harness_roots[HARNESS_ROOT_COUNT];
extern size_t harness_root_count;
extern size_t harness_collect_count;

extern size_t harness_system_heap_avail;
extern size_t harness_heap_request_count;
extern size_t harness_heap_request_sizes[HARNESS_MAX_HEAP_REQUESTS];
extern size_t harness_heap_request_avail[HARNESS_MAX_HEAP_REQUESTS];

extern size_t harness_weakref_notifications;
extern void *harness_weakref_last_notified;

extern size_t harness_finaliser_calls;
extern const mp_obj_type_t harness_finalisable_type;

extern uint8_t harness_heap_storage[HARNESS_HEAP_STORAGE_BYTES];

void harness_heap_init(size_t heap_bytes);
void harness_release_heaps(void);
void harness_heap_init_at(void *start, size_t heap_bytes);
bool harness_heap_init_layout(void);
size_t harness_heap_layout_count(void);
void harness_heap_layout_region(size_t index, uint8_t **start, size_t *heap_bytes);
size_t harness_block_size(void);

void harness_seed(uint32_t seed);
uint32_t harness_random(void);
uint32_t harness_random_below(uint32_t limit);

void harness_fill(void *block, size_t n_bytes, uint32_t id);
bool harness_check(const void *block, size_t n_bytes, uint32_t id);

void *harness_alloc_zeroed(size_t n_bytes, unsigned int alloc_flags);
void *harness_root_alloc(size_t n_bytes, unsigned int alloc_flags);
void harness_roots_clear(void);

void *harness_new_finalisable(uintptr_t id);
size_t harness_finaliser_calls_for(uintptr_t id);
void harness_finaliser_log_reset(void);

#endif
