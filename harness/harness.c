#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "harness.h"

mp_state_ctx_t mp_state_ctx;

void *harness_roots[HARNESS_ROOT_COUNT];
size_t harness_root_count;
size_t harness_collect_count;

size_t harness_system_heap_avail;
size_t harness_heap_request_count;
size_t harness_heap_request_sizes[HARNESS_MAX_HEAP_REQUESTS];
size_t harness_heap_request_avail[HARNESS_MAX_HEAP_REQUESTS];

size_t harness_finaliser_calls;
const mp_obj_type_t harness_finalisable_type;

#define HARNESS_FINALISER_LOG_SIZE (65536)
static uint16_t finaliser_calls_by_id[HARNESS_FINALISER_LOG_SIZE];
static const int harness_del_method_marker;

uint8_t harness_heap_storage[HARNESS_HEAP_STORAGE_BYTES] __attribute__((aligned(64)));

static uint32_t random_state = 1;

static uintptr_t hidden_heap_areas[HARNESS_MAX_HEAP_REQUESTS];

static uintptr_t hide_pointer(void *pointer) {
    return ~(uintptr_t)pointer;
}

static void forget_heap_area(void *area) {
    for (size_t index = 0; index < HARNESS_MAX_HEAP_REQUESTS; index++) {
        if (hidden_heap_areas[index] == hide_pointer(area)) {
            hidden_heap_areas[index] = 0;
            return;
        }
    }
}

void *harness_alloc_heap(size_t size) {
    if (harness_heap_request_count < HARNESS_MAX_HEAP_REQUESTS) {
        harness_heap_request_sizes[harness_heap_request_count] = size;
        harness_heap_request_avail[harness_heap_request_count] = harness_system_heap_avail;
    }
    harness_heap_request_count++;
    if (size > harness_system_heap_avail) {
        return NULL;
    }
    void *area = malloc(size);
    if (area != NULL) {
        harness_system_heap_avail -= size;
        for (size_t index = 0; index < HARNESS_MAX_HEAP_REQUESTS; index++) {
            if (hidden_heap_areas[index] == 0) {
                hidden_heap_areas[index] = hide_pointer(area);
                break;
            }
        }
    }
    return area;
}

void harness_free_heap(void *area) {
    forget_heap_area(area);
    free(area);
}

void harness_release_heaps(void) {
    #if MICROPY_GC_SPLIT_HEAP
    mp_state_mem_area_t *area = MP_STATE_MEM(area).next;
    MP_STATE_MEM(area).next = NULL;
    while (area != NULL) {
        mp_state_mem_area_t *next = area->next;
        for (size_t index = 0; index < HARNESS_MAX_HEAP_REQUESTS; index++) {
            if (hidden_heap_areas[index] == hide_pointer(area)) {
                harness_free_heap(area);
                break;
            }
        }
        area = next;
    }
    #endif
    memset(&mp_state_ctx.mem, 0, sizeof(mp_state_ctx.mem));
}

#if MICROPY_GC_SPLIT_HEAP_AUTO
size_t gc_get_max_new_split(void) {
    return harness_system_heap_avail;
}
#endif

void gc_collect(void) {
    harness_collect_count++;
    gc_collect_start();
    gc_collect_root(harness_roots, harness_root_count);
    gc_collect_end();
}

void mp_load_method_maybe(mp_obj_t base, qstr attr, mp_obj_t *dest) {
    const harness_object_t *object = MP_OBJ_TO_PTR(base);
    if (attr == MP_QSTR___del__ && object->type == &harness_finalisable_type) {
        dest[0] = MP_OBJ_FROM_PTR(&harness_del_method_marker);
        dest[1] = base;
    } else {
        dest[0] = MP_OBJ_NULL;
    }
}

mp_obj_t mp_call_function_1_protected(mp_obj_t fun, mp_obj_t arg) {
    if (fun == MP_OBJ_FROM_PTR(&harness_del_method_marker)) {
        const harness_object_t *object = MP_OBJ_TO_PTR(arg);
        harness_finaliser_calls++;
        if (object->id < HARNESS_FINALISER_LOG_SIZE) {
            finaliser_calls_by_id[object->id]++;
        }
    }
    return MP_OBJ_NULL;
}

int mp_print_str(const mp_print_t *print, const char *str) {
    (void)print;
    (void)str;
    return 0;
}

int mp_printf(const mp_print_t *print, const char *fmt, ...) {
    (void)print;
    (void)fmt;
    return 0;
}

#if MICROPY_PY_WEAKREF
size_t harness_weakref_notifications;
void *harness_weakref_last_notified;

void gc_weakref_about_to_be_freed(void *ptr) {
    harness_weakref_notifications++;
    harness_weakref_last_notified = ptr;
}

void gc_weakref_sweep(void) {
}
#endif

#if MICROPY_ENABLE_SCHEDULER
void mp_sched_lock(void) {
}

void mp_sched_unlock(void) {
}
#endif

#if MICROPY_PY_THREAD
struct _mp_state_thread_t *mp_thread_get_state(void) {
    return &mp_state_ctx.thread;
}

void mp_thread_recursive_mutex_init(mp_thread_recursive_mutex_t *mutex) {
    mutex->depth = 0;
}

int mp_thread_recursive_mutex_lock(mp_thread_recursive_mutex_t *mutex, int wait) {
    (void)wait;
    mutex->depth++;
    return 1;
}

void mp_thread_recursive_mutex_unlock(mp_thread_recursive_mutex_t *mutex) {
    mutex->depth--;
}
#endif

void harness_heap_init_at(void *start, size_t heap_bytes) {
    harness_root_count = 0;
    memset(harness_roots, 0, sizeof(harness_roots));
    gc_init(start, (uint8_t *)start + heap_bytes);
}

void harness_heap_init(size_t heap_bytes) {
    if (heap_bytes > HARNESS_HEAP_STORAGE_BYTES) {
        heap_bytes = HARNESS_HEAP_STORAGE_BYTES;
    }
    harness_heap_init_at(harness_heap_storage, heap_bytes);
}

#if defined(HARNESS_HEAP_LAYOUT_KB)
static const size_t heap_layout_kb[] = {HARNESS_HEAP_LAYOUT_KB};
#define HEAP_LAYOUT_COUNT (sizeof(heap_layout_kb) / sizeof(heap_layout_kb[0]))
static uint8_t *heap_layout_regions[HEAP_LAYOUT_COUNT];

size_t harness_heap_layout_count(void) {
    return HEAP_LAYOUT_COUNT;
}

void harness_heap_layout_region(size_t index, uint8_t **start, size_t *heap_bytes) {
    *start = heap_layout_regions[index];
    *heap_bytes = heap_layout_kb[index] * 1024;
}

bool harness_heap_init_layout(void) {
    #if !MICROPY_GC_SPLIT_HEAP
    if (HEAP_LAYOUT_COUNT > 1) {
        return false;
    }
    #endif
    for (size_t index = 0; index < HEAP_LAYOUT_COUNT; index++) {
        if (heap_layout_regions[index] == NULL) {
            heap_layout_regions[index] = aligned_alloc(64, heap_layout_kb[index] * 1024);
            if (heap_layout_regions[index] == NULL) {
                return false;
            }
        }
    }
    harness_heap_init_at(heap_layout_regions[0], heap_layout_kb[0] * 1024);
    #if MICROPY_GC_SPLIT_HEAP
    for (size_t index = 1; index < HEAP_LAYOUT_COUNT; index++) {
        gc_add(heap_layout_regions[index], heap_layout_regions[index] + heap_layout_kb[index] * 1024);
    }
    #endif
    return true;
}
#else
size_t harness_heap_layout_count(void) {
    return 0;
}

void harness_heap_layout_region(size_t index, uint8_t **start, size_t *heap_bytes) {
    (void)index;
    *start = NULL;
    *heap_bytes = 0;
}

bool harness_heap_init_layout(void) {
    return false;
}
#endif

size_t harness_block_size(void) {
    return MICROPY_BYTES_PER_GC_BLOCK;
}

void harness_seed(uint32_t seed) {
    random_state = seed ? seed : 1;
}

uint32_t harness_random(void) {
    random_state ^= random_state << 13;
    random_state ^= random_state >> 17;
    random_state ^= random_state << 5;
    return random_state;
}

uint32_t harness_random_below(uint32_t limit) {
    return limit ? harness_random() % limit : 0;
}

static uint8_t pattern_byte(uint32_t id, size_t offset) {
    return (uint8_t)((id * 31u + offset * 7u) | 1u);
}

void harness_fill(void *block, size_t n_bytes, uint32_t id) {
    uint8_t *bytes = block;
    for (size_t offset = 0; offset < n_bytes; offset++) {
        bytes[offset] = pattern_byte(id, offset);
    }
}

bool harness_check(const void *block, size_t n_bytes, uint32_t id) {
    const uint8_t *bytes = block;
    for (size_t offset = 0; offset < n_bytes; offset++) {
        if (bytes[offset] != pattern_byte(id, offset)) {
            return false;
        }
    }
    return true;
}

void *harness_alloc_zeroed(size_t n_bytes, unsigned int alloc_flags) {
    void *block = gc_alloc(n_bytes, alloc_flags);
    if (block != NULL) {
        memset(block, 0, gc_nbytes(block));
    }
    return block;
}

void *harness_root_alloc(size_t n_bytes, unsigned int alloc_flags) {
    if (harness_root_count >= HARNESS_ROOT_COUNT) {
        return NULL;
    }
    void *block = harness_alloc_zeroed(n_bytes, alloc_flags);
    if (block != NULL) {
        harness_roots[harness_root_count++] = block;
    }
    return block;
}

void harness_roots_clear(void) {
    memset(harness_roots, 0, sizeof(harness_roots));
    harness_root_count = 0;
}

void *harness_new_finalisable(uintptr_t id) {
    #if MICROPY_ENABLE_FINALISER
    harness_object_t *object = harness_alloc_zeroed(sizeof(harness_object_t), GC_ALLOC_FLAG_HAS_FINALISER);
    #else
    harness_object_t *object = harness_alloc_zeroed(sizeof(harness_object_t), 0);
    #endif
    if (object != NULL) {
        object->type = &harness_finalisable_type;
        object->id = id;
    }
    return object;
}

size_t harness_finaliser_calls_for(uintptr_t id) {
    return id < HARNESS_FINALISER_LOG_SIZE ? finaliser_calls_by_id[id] : 0;
}

void harness_finaliser_log_reset(void) {
    harness_finaliser_calls = 0;
    memset(finaliser_calls_by_id, 0, sizeof(finaliser_calls_by_id));
}
