#include <string.h>

#include "harness.h"
#include "runner.h"

#define GUARD_BYTES (256)
#define GUARD_VALUE (0x5a)

static size_t root_sizes[HARNESS_ROOT_COUNT];
static uint32_t root_ids[HARNESS_ROOT_COUNT];

static size_t gc_used_bytes(void) {
    gc_info_t info;
    gc_info(&info);
    return info.used;
}

static size_t rooted_bytes(void) {
    size_t total = 0;
    for (size_t index = 0; index < harness_root_count; index++) {
        if (harness_roots[index] != NULL) {
            total += gc_nbytes(harness_roots[index]);
        }
    }
    return total;
}

static bool rooted_patterns_intact(size_t *bad_index) {
    for (size_t index = 0; index < harness_root_count; index++) {
        if (harness_roots[index] != NULL && root_sizes[index] != 0
            && !harness_check(harness_roots[index], root_sizes[index], root_ids[index])) {
            *bad_index = index;
            return false;
        }
    }
    return true;
}

static void *root_alloc_filled(size_t n_bytes, unsigned int alloc_flags, uint32_t id) {
    void *block = harness_root_alloc(n_bytes, alloc_flags);
    if (block != NULL) {
        harness_fill(block, n_bytes, id);
        root_sizes[harness_root_count - 1] = n_bytes;
        root_ids[harness_root_count - 1] = id;
    }
    return block;
}

static bool guard_intact(const uint8_t *start, size_t length) {
    for (size_t offset = 0; offset < length; offset++) {
        if (start[offset] != GUARD_VALUE) {
            return false;
        }
    }
    return true;
}

static test_status_t check_info_consistency(void) {
    gc_info_t info;
    gc_info(&info);
    EXPECT(info.used + info.free == info.total,
        "gc_info used %zu + free %zu != total %zu", info.used, info.free, info.total);
    EXPECT(info.max_free * harness_block_size() <= info.free + harness_block_size(),
        "gc_info max_free %zu blocks exceeds free %zu bytes", info.max_free, info.free);
    gc_info_t fast;
    gc_info_fast(&fast);
    EXPECT(fast.total == info.total && fast.used == info.used && fast.free == info.free,
        "gc_info_fast total/used/free %zu/%zu/%zu != gc_info %zu/%zu/%zu",
        fast.total, fast.used, fast.free, info.total, info.used, info.free);
    return TEST_PASS;
}

static const size_t bounds_heap_sizes[] = {
    1024, 1025, 1100, 2047, 2048, 3001, 4096, 4097, 5003, 8191, 8192, 10007,
    16384, 16411, 32768, 40009, 65536, 65537, 100003, 131072, 262157,
};
static size_t bounds_case_bytes;
static size_t bounds_case_offset;

static test_status_t heap_bounds_case(void) {
    uint8_t *region = harness_heap_storage;
    memset(region, GUARD_VALUE, bounds_case_bytes + 2 * GUARD_BYTES + 64);
    uint8_t *start = region + GUARD_BYTES + bounds_case_offset;
    uint8_t *end = start + bounds_case_bytes;
    harness_heap_init_at(start, bounds_case_bytes);
    size_t block = harness_block_size();
    harness_seed((uint32_t)(bounds_case_bytes * 131 + bounds_case_offset));
    size_t max_blocks = 8;
    for (uint32_t id = 1;; id++) {
        size_t request = (harness_random_below((uint32_t)max_blocks) + 1) * block - harness_random_below((uint32_t)block);
        uint8_t *allocated = root_alloc_filled(request, 0, id);
        if (allocated == NULL) {
            if (max_blocks == 1) {
                break;
            }
            max_blocks = 1;
            continue;
        }
        EXPECT(allocated >= start && allocated + request <= end,
            "heap %zu offset %zu: block %p+%zu outside heap %p..%p",
            bounds_case_bytes, bounds_case_offset, (void *)allocated, request, (void *)start, (void *)end);
        EXPECT(gc_nbytes(allocated) >= request, "gc_nbytes %zu < request %zu", gc_nbytes(allocated), request);
        EXPECT(((uintptr_t)allocated % block) == 0, "block %p not aligned to %zu", (void *)allocated, block);
    }
    size_t bad_index = 0;
    EXPECT(rooted_patterns_intact(&bad_index), "heap %zu offset %zu: block %zu corrupted after filling heap",
        bounds_case_bytes, bounds_case_offset, bad_index);
    gc_collect();
    EXPECT(rooted_patterns_intact(&bad_index), "heap %zu offset %zu: block %zu corrupted after collect",
        bounds_case_bytes, bounds_case_offset, bad_index);
    EXPECT(guard_intact(region, GUARD_BYTES + bounds_case_offset),
        "heap %zu offset %zu: guard before heap overwritten", bounds_case_bytes, bounds_case_offset);
    EXPECT(guard_intact(end, GUARD_BYTES),
        "heap %zu offset %zu: guard after heap overwritten", bounds_case_bytes, bounds_case_offset);
    return check_info_consistency();
}

static test_status_t heap_bounds_spectrum(void) {
    size_t failures = 0;
    for (size_t size_index = 0; size_index < sizeof(bounds_heap_sizes) / sizeof(bounds_heap_sizes[0]); size_index++) {
        for (size_t word_offset = 0; word_offset < 4; word_offset++) {
            bounds_case_bytes = bounds_heap_sizes[size_index];
            bounds_case_offset = word_offset * sizeof(uintptr_t);
            if (run_isolated(heap_bounds_case) != TEST_PASS) {
                failures++;
            }
        }
    }
    EXPECT(failures == 0, "%zu heap size/offset cases failed", failures);
    return TEST_PASS;
}

static uint32_t max_free_seed;

static test_status_t max_free_case(void) {
    harness_heap_init(64 * 1024);
    size_t block = harness_block_size();
    harness_seed(max_free_seed);
    while (harness_root_alloc(1, 0) != NULL) {
    }
    size_t count = harness_root_count;
    EXPECT(count > 0, "no blocks allocated");
    uint8_t *lowest = harness_roots[0];
    for (size_t index = 0; index < count; index++) {
        if ((uint8_t *)harness_roots[index] < lowest) {
            lowest = harness_roots[index];
        }
    }
    static size_t slot_of_index[HARNESS_ROOT_COUNT];
    static bool freed[HARNESS_ROOT_COUNT];
    memset(freed, 0, sizeof(freed));
    for (size_t slot = 0; slot < count; slot++) {
        size_t index = ((uint8_t *)harness_roots[slot] - lowest) / block;
        EXPECT(index < count, "1-block allocations are not contiguous: index %zu of %zu", index, count);
        slot_of_index[index] = slot;
    }
    uint32_t free_chance = 5 + harness_random_below(40);
    for (size_t index = 0; index < count;) {
        if (harness_random_below(100) < free_chance) {
            size_t run = 1 + harness_random_below(1 + harness_random_below(24));
            for (size_t offset = 0; offset < run && index + offset < count; offset++) {
                size_t slot = slot_of_index[index + offset];
                gc_free(harness_roots[slot]);
                harness_roots[slot] = NULL;
                freed[index + offset] = true;
            }
            index += run + 1;
        } else {
            index++;
        }
    }
    size_t longest = 0;
    size_t current = 0;
    for (size_t index = 0; index < count; index++) {
        current = freed[index] ? current + 1 : 0;
        if (current > longest) {
            longest = current;
        }
    }
    if (longest == 0) {
        return TEST_PASS;
    }
    gc_info_t info;
    gc_info(&info);
    EXPECT(info.max_free == longest, "seed %u: gc_info max_free %zu blocks, longest free run is %zu",
        max_free_seed, info.max_free, longest);
    void *too_big = gc_alloc(longest * block + 1, 0);
    EXPECT(too_big == NULL, "seed %u: allocated %zu blocks with longest free run %zu", max_free_seed, longest + 1, longest);
    uint8_t *fits = gc_alloc(longest * block, 0);
    EXPECT(fits != NULL, "seed %u: failed to allocate the longest free run of %zu blocks", max_free_seed, longest);
    size_t first_index = (fits - lowest) / block;
    for (size_t index = first_index; index < first_index + longest; index++) {
        EXPECT(index < count && freed[index], "seed %u: allocation overlaps a live block at index %zu", max_free_seed, index);
    }
    return check_info_consistency();
}

static test_status_t max_free_matches_allocatable(void) {
    size_t failures = 0;
    for (max_free_seed = 1; max_free_seed <= 40; max_free_seed++) {
        if (run_isolated(max_free_case) != TEST_PASS) {
            failures++;
        }
    }
    EXPECT(failures == 0, "%zu of 40 seeds failed", failures);
    return TEST_PASS;
}

static test_status_t collect_reclaims_exactly(void) {
    harness_heap_init(256 * 1024);
    harness_seed(1234);
    for (uint32_t id = 1; id <= 2000; id++) {
        size_t request = 1 + harness_random_below(96);
        void *block = root_alloc_filled(request, 0, id);
        EXPECT(block != NULL, "allocation %u failed", id);
        if (harness_random_below(2)) {
            harness_roots[harness_root_count - 1] = NULL;
        }
    }
    size_t expected = rooted_bytes();
    gc_collect();
    EXPECT(gc_used_bytes() == expected, "used %zu bytes after collect, rooted blocks total %zu", gc_used_bytes(), expected);
    size_t bad_index = 0;
    EXPECT(rooted_patterns_intact(&bad_index), "rooted block %zu corrupted", bad_index);
    harness_roots_clear();
    gc_collect();
    EXPECT(gc_used_bytes() == 0, "used %zu bytes with no roots", gc_used_bytes());
    return check_info_consistency();
}

static test_status_t pointer_graph_retention(void) {
    harness_heap_init(HARNESS_HEAP_STORAGE_BYTES);
    harness_seed(99);
    const size_t list_length = 20000;
    const size_t fanout = 4000;
    harness_root_count = 2;
    size_t expected = 0;
    for (size_t index = 0; index < list_length; index++) {
        uintptr_t *node = harness_alloc_zeroed(2 * sizeof(uintptr_t), 0);
        EXPECT(node != NULL, "list node %zu allocation failed", index);
        node[0] = (uintptr_t)harness_roots[0];
        node[1] = (index << 1) | 1;
        harness_roots[0] = node;
        expected += gc_nbytes(node);
        gc_alloc(1 + harness_random_below(48), 0);
    }
    void **pointers = harness_alloc_zeroed(fanout * sizeof(void *), 0);
    EXPECT(pointers != NULL, "pointer array allocation failed");
    harness_roots[1] = pointers;
    expected += gc_nbytes(pointers);
    static size_t leaf_sizes[4000];
    static size_t leaf_blocks_bytes[4000];
    for (size_t index = 0; index < fanout; index++) {
        void **branch = harness_alloc_zeroed(2 * sizeof(void *), 0);
        EXPECT(branch != NULL, "branch %zu allocation failed", index);
        pointers[index] = branch;
        leaf_sizes[index] = 1 + harness_random_below(100);
        void *leaf = harness_alloc_zeroed(leaf_sizes[index], 0);
        EXPECT(leaf != NULL, "leaf %zu allocation failed", index);
        harness_fill(leaf, leaf_sizes[index], (uint32_t)index);
        branch[0] = leaf;
        leaf_blocks_bytes[index] = gc_nbytes(leaf);
        expected += gc_nbytes(branch) + gc_nbytes(leaf);
        gc_alloc(1 + harness_random_below(48), 0);
    }
    gc_collect();
    size_t walked = 0;
    for (uintptr_t *node = harness_roots[0]; node != NULL; node = (uintptr_t *)node[0]) {
        EXPECT(gc_nbytes(node) != 0, "reachable list node %zu was freed", walked);
        EXPECT(node[1] == (((list_length - 1 - walked) << 1) | 1), "list node %zu payload corrupted", walked);
        walked++;
    }
    EXPECT(walked == list_length, "list has %zu nodes after collect, expected %zu", walked, list_length);
    for (size_t index = 0; index < fanout; index++) {
        void **branch = pointers[index];
        EXPECT(gc_nbytes(branch) != 0, "reachable branch %zu was freed", index);
        EXPECT(gc_nbytes(branch[0]) == leaf_blocks_bytes[index], "reachable leaf %zu was freed", index);
        EXPECT(harness_check(branch[0], leaf_sizes[index], (uint32_t)index), "leaf %zu corrupted", index);
    }
    EXPECT(gc_used_bytes() == expected, "used %zu bytes after collect, reachable blocks total %zu", gc_used_bytes(), expected);
    harness_roots_clear();
    gc_collect();
    EXPECT(gc_used_bytes() == 0, "used %zu bytes with no roots", gc_used_bytes());
    return check_info_consistency();
}

static test_status_t finaliser_exactly_once(void) {
    #if MICROPY_ENABLE_FINALISER
    harness_heap_init(256 * 1024);
    harness_finaliser_log_reset();
    const uintptr_t count = 3000;
    for (uintptr_t id = 1; id <= count; id++) {
        void *object = harness_new_finalisable(id);
        EXPECT(object != NULL, "finalisable object %u allocation failed", (unsigned)id);
        if ((id & 1) == 0) {
            harness_roots[harness_root_count++] = object;
        }
    }
    gc_collect();
    gc_collect();
    for (uintptr_t id = 1; id <= count; id++) {
        size_t expected = id & 1;
        EXPECT(harness_finaliser_calls_for(id) == expected, "object %u finalised %zu times after collect, expected %zu",
            (unsigned)id, harness_finaliser_calls_for(id), expected);
    }
    gc_sweep_all();
    for (uintptr_t id = 1; id <= count; id++) {
        EXPECT(harness_finaliser_calls_for(id) == 1, "object %u finalised %zu times after gc_sweep_all",
            (unsigned)id, harness_finaliser_calls_for(id));
    }
    EXPECT(harness_finaliser_calls == count, "%zu finaliser calls for %u objects", harness_finaliser_calls, (unsigned)count);
    return TEST_PASS;
    #else
    return TEST_SKIP;
    #endif
}

static test_status_t realloc_preserves_contents(void) {
    harness_heap_init(512 * 1024);
    static const size_t sizes[] = {1, 7, 16, 17, 31, 64, 100, 1000, 4096, 5000};
    const size_t size_count = sizeof(sizes) / sizeof(sizes[0]);
    uint32_t id = 1;
    for (size_t from = 0; from < size_count; from++) {
        for (size_t to = 0; to < size_count; to++, id++) {
            size_t before = sizes[from];
            size_t after = sizes[to];
            size_t kept = before < after ? before : after;
            uint8_t *block = root_alloc_filled(before, 0, id);
            EXPECT(block != NULL, "allocation of %zu failed", before);
            size_t slot = harness_root_count - 1;
            uint8_t *moved = gc_realloc(block, after, true);
            EXPECT(moved != NULL, "realloc %zu -> %zu with move failed", before, after);
            harness_roots[slot] = moved;
            root_sizes[slot] = kept;
            EXPECT(gc_nbytes(moved) >= after, "realloc %zu -> %zu gave %zu bytes", before, after, gc_nbytes(moved));
            EXPECT(harness_check(moved, kept, id), "realloc %zu -> %zu with move lost contents", before, after);
            memset(moved + kept, 0, gc_nbytes(moved) - kept);

            uint8_t *fixed = root_alloc_filled(before, 0, id + 100000);
            EXPECT(fixed != NULL, "allocation of %zu failed", before);
            uint8_t *resized = gc_realloc(fixed, after, false);
            if (resized != NULL) {
                EXPECT(resized == fixed, "realloc without move returned a different block");
                EXPECT(gc_nbytes(resized) >= after, "realloc %zu -> %zu in place gave %zu bytes", before, after, gc_nbytes(resized));
                EXPECT(harness_check(resized, kept, id + 100000), "realloc %zu -> %zu in place lost contents", before, after);
                memset(resized + kept, 0, gc_nbytes(resized) - kept);
                root_sizes[harness_root_count - 1] = kept;
            }
        }
    }
    size_t bad_index = 0;
    gc_collect();
    EXPECT(rooted_patterns_intact(&bad_index), "block %zu corrupted after collect", bad_index);
    EXPECT(gc_used_bytes() == rooted_bytes(), "used %zu bytes after collect, rooted blocks total %zu", gc_used_bytes(), rooted_bytes());

    #if MICROPY_ENABLE_FINALISER
    harness_finaliser_log_reset();
    harness_object_t *object = harness_new_finalisable(7);
    EXPECT(object != NULL, "finalisable allocation failed");
    harness_roots[harness_root_count++] = object;
    size_t object_slot = harness_root_count - 1;
    EXPECT(harness_root_alloc(1, 0) != NULL, "blocker allocation failed");
    harness_object_t *grown = gc_realloc(object, 64 * harness_block_size(), true);
    EXPECT(grown != NULL, "finalisable realloc failed");
    EXPECT(grown->type == &harness_finalisable_type && grown->id == 7, "finalisable object contents lost in realloc");
    harness_roots[object_slot] = NULL;
    gc_collect();
    EXPECT(harness_finaliser_calls_for(7) == 1, "reallocated finalisable object finalised %zu times", harness_finaliser_calls_for(7));
    #endif
    return check_info_consistency();
}

static test_status_t no_scan_flag(void) {
    #if HARNESS_HAS_NO_SCAN
    harness_heap_init(64 * 1024);
    void **buffer = harness_root_alloc(64, GC_ALLOC_FLAG_CONTAINS_NO_GC_POINTERS);
    EXPECT(buffer != NULL, "no-scan buffer allocation failed");
    void *target = harness_alloc_zeroed(32, 0);
    EXPECT(target != NULL, "target allocation failed");
    buffer[0] = target;
    gc_collect();
    EXPECT(buffer[0] == target, "no-scan buffer contents changed by collect");
    size_t used_after = gc_used_bytes();
    bool skipped = used_after == gc_nbytes(buffer);
    METRIC("target_reclaimed_while_only_held_by_no_scan_buffer", "%d", skipped ? 1 : 0);

    void *second_target = harness_alloc_zeroed(32, 0);
    EXPECT(second_target != NULL, "second target allocation failed");
    harness_fill(second_target, 32, 4242);
    buffer[1] = second_target;
    gc_buf_contains_ptrs(buffer);
    gc_collect();
    EXPECT(harness_check(second_target, 32, 4242), "target held by a buffer marked with gc_buf_contains_ptrs was corrupted");
    EXPECT(gc_used_bytes() >= gc_nbytes(buffer) + gc_nbytes(second_target),
        "target held by a buffer marked with gc_buf_contains_ptrs was reclaimed: used %zu", gc_used_bytes());
    return check_info_consistency();
    #else
    return TEST_SKIP;
    #endif
}

static test_status_t weakref_notification(void) {
    #if MICROPY_PY_WEAKREF
    harness_heap_init(64 * 1024);
    void *kept = harness_root_alloc(48, 0);
    void *dropped = harness_alloc_zeroed(48, 0);
    EXPECT(kept != NULL && dropped != NULL, "allocation failed");
    gc_weakref_mark(kept);
    gc_weakref_mark(dropped);
    harness_weakref_notifications = 0;
    gc_collect();
    EXPECT(harness_weakref_notifications == 1, "%zu weakref notifications for one dead block", harness_weakref_notifications);
    EXPECT(harness_weakref_last_notified == dropped, "weakref notification for the wrong block");
    gc_collect();
    EXPECT(harness_weakref_notifications == 1, "dead block notified again on the next collect");
    harness_roots_clear();
    gc_collect();
    EXPECT(harness_weakref_notifications == 2, "%zu weakref notifications after the second block died", harness_weakref_notifications);
    EXPECT(harness_weakref_last_notified == kept, "weakref notification for the wrong block");
    return TEST_PASS;
    #else
    return TEST_SKIP;
    #endif
}

static test_status_t lock_blocks_allocation(void) {
    harness_heap_init(64 * 1024);
    gc_lock();
    EXPECT(gc_is_locked(), "gc_is_locked false after gc_lock");
    gc_lock();
    gc_unlock();
    EXPECT(gc_is_locked(), "gc_is_locked false after nested unlock");
    EXPECT(gc_alloc(16, 0) == NULL, "gc_alloc succeeded while locked");
    gc_unlock();
    EXPECT(!gc_is_locked(), "gc_is_locked true after final unlock");
    EXPECT(gc_alloc(16, 0) != NULL, "gc_alloc failed after unlock");
    return TEST_PASS;
}

enum {
    KIND_DATA,
    KIND_FINALISABLE,
    KIND_NO_SCAN,
};

static uint32_t random_ops_seed;
static uint8_t root_kinds[HARNESS_ROOT_COUNT];

static test_status_t random_ops_verify(uint32_t step, uint32_t next_id, const bool *freed_explicitly) {
    gc_collect();
    size_t bad_index = 0;
    EXPECT(rooted_patterns_intact(&bad_index), "seed %u step %u: block %zu corrupted", random_ops_seed, step, bad_index);
    EXPECT(gc_used_bytes() == rooted_bytes(), "seed %u step %u: used %zu bytes, rooted blocks total %zu",
        random_ops_seed, step, gc_used_bytes(), rooted_bytes());
    #if MICROPY_ENABLE_FINALISER
    for (uint32_t id = 1; id < next_id; id++) {
        if (freed_explicitly[id]) {
            EXPECT(harness_finaliser_calls_for(id) == 0, "seed %u step %u: gc_free'd object %u was finalised",
                random_ops_seed, step, id);
        } else {
            EXPECT(harness_finaliser_calls_for(id) <= 1, "seed %u step %u: object %u finalised %zu times",
                random_ops_seed, step, id, harness_finaliser_calls_for(id));
        }
    }
    #endif
    return check_info_consistency();
}

static test_status_t random_ops_case(void) {
    harness_heap_init(256 * 1024);
    #if MICROPY_GC_SPLIT_HEAP_AUTO
    harness_system_heap_avail = 8 * 1024 * 1024;
    #endif
    harness_finaliser_log_reset();
    harness_seed(random_ops_seed);
    const size_t slots = 2000;
    static bool freed_explicitly[65536];
    memset(freed_explicitly, 0, sizeof(freed_explicitly));
    harness_root_count = slots;
    uint32_t next_id = 1;
    for (uint32_t step = 0; step < 10000; step++) {
        size_t slot = harness_random_below((uint32_t)slots);
        uint32_t action = harness_random_below(100);
        void *current = harness_roots[slot];
        if (action < 45 && current == NULL) {
            uint32_t kind = harness_random_below(3);
            uint32_t id = next_id++;
            void *block = NULL;
            size_t request = 1u << harness_random_below(12);
            request += harness_random_below((uint32_t)request);
            if (kind == KIND_FINALISABLE && MICROPY_ENABLE_FINALISER) {
                block = harness_new_finalisable(id);
                request = 0;
            } else {
                #if HARNESS_HAS_NO_SCAN
                unsigned int flags = kind == KIND_NO_SCAN ? GC_ALLOC_FLAG_CONTAINS_NO_GC_POINTERS : 0;
                #else
                unsigned int flags = 0;
                #endif
                kind = kind == KIND_FINALISABLE ? KIND_DATA : kind;
                block = harness_alloc_zeroed(request, flags);
                if (block != NULL) {
                    harness_fill(block, request, id);
                }
            }
            harness_roots[slot] = block;
            root_sizes[slot] = request;
            root_ids[slot] = id;
            root_kinds[slot] = (uint8_t)kind;
        } else if (action < 60 && current != NULL) {
            harness_roots[slot] = NULL;
        } else if (action < 75 && current != NULL) {
            if (root_kinds[slot] == KIND_FINALISABLE) {
                freed_explicitly[root_ids[slot]] = true;
            }
            harness_roots[slot] = NULL;
            gc_free(current);
        } else if (action < 90 && current != NULL && root_kinds[slot] != KIND_FINALISABLE) {
            size_t request = 1 + harness_random_below(4096);
            bool allow_move = harness_random_below(2);
            void *resized = gc_realloc(current, request, allow_move);
            if (resized != NULL) {
                size_t kept = root_sizes[slot] < request ? root_sizes[slot] : request;
                EXPECT(harness_check(resized, kept, root_ids[slot]), "seed %u step %u: realloc lost contents",
                    random_ops_seed, step);
                harness_roots[slot] = resized;
                memset((uint8_t *)resized + request, 0, gc_nbytes(resized) - request);
                harness_fill(resized, request, root_ids[slot]);
                root_sizes[slot] = request;
            }
        } else if (action >= 99 || step % 2500 == 2499) {
            test_status_t status = random_ops_verify(step, next_id, freed_explicitly);
            if (status != TEST_PASS) {
                return status;
            }
        }
        if (next_id >= 65000) {
            break;
        }
    }
    return random_ops_verify(10000, next_id, freed_explicitly);
}

static test_status_t random_operations(void) {
    size_t failures = 0;
    for (random_ops_seed = 1; random_ops_seed <= 4; random_ops_seed++) {
        if (run_isolated(random_ops_case) != TEST_PASS) {
            failures++;
        }
    }
    EXPECT(failures == 0, "%zu of 4 seeds failed", failures);
    return TEST_PASS;
}

static test_status_t split_heap_areas(void) {
    #if MICROPY_GC_SPLIT_HEAP
    harness_heap_init(16 * 1024);
    static const size_t area_sizes[] = {10007, 33333, 70001, 4099};
    const size_t area_count = sizeof(area_sizes) / sizeof(area_sizes[0]);
    static uint8_t *regions[4];
    uint8_t *starts[4];
    for (size_t index = 0; index < area_count; index++) {
        size_t offset = index * sizeof(uintptr_t);
        regions[index] = malloc(area_sizes[index] + 2 * GUARD_BYTES + 64);
        EXPECT(regions[index] != NULL, "malloc failed");
        memset(regions[index], GUARD_VALUE, area_sizes[index] + 2 * GUARD_BYTES + 64);
        starts[index] = regions[index] + GUARD_BYTES + offset;
        gc_add(starts[index], starts[index] + area_sizes[index]);
    }
    harness_seed(77);
    for (uint32_t id = 1;; id++) {
        size_t request = 1 + harness_random_below(200);
        uint8_t *block = root_alloc_filled(request, 0, id);
        if (block == NULL) {
            if (root_alloc_filled(1, 0, id) == NULL) {
                break;
            }
            continue;
        }
        bool inside = block >= harness_heap_storage && block + request <= harness_heap_storage + 16 * 1024;
        for (size_t index = 0; index < area_count && !inside; index++) {
            inside = block >= starts[index] && block + request <= starts[index] + area_sizes[index];
        }
        EXPECT(inside, "block %p+%zu not inside any heap area", (void *)block, request);
    }
    for (size_t index = 0; index < harness_root_count; index += 2) {
        harness_roots[index] = NULL;
    }
    size_t bad_index = 0;
    gc_collect();
    EXPECT(rooted_patterns_intact(&bad_index), "block %zu corrupted after collect", bad_index);
    EXPECT(gc_used_bytes() == rooted_bytes(), "used %zu bytes after collect, rooted blocks total %zu", gc_used_bytes(), rooted_bytes());
    for (size_t index = 0; index < area_count; index++) {
        size_t offset = index * sizeof(uintptr_t);
        EXPECT(guard_intact(regions[index], GUARD_BYTES + offset), "guard before area %zu overwritten", index);
        EXPECT(guard_intact(starts[index] + area_sizes[index], GUARD_BYTES), "guard after area %zu overwritten", index);
    }
    return check_info_consistency();
    #else
    return TEST_SKIP;
    #endif
}

static size_t layout_region_of(const uint8_t *block, size_t n_bytes) {
    for (size_t index = 0; index < harness_heap_layout_count(); index++) {
        uint8_t *start;
        size_t heap_bytes;
        harness_heap_layout_region(index, &start, &heap_bytes);
        if (block >= start && block + n_bytes <= start + heap_bytes) {
            return index;
        }
    }
    return SIZE_MAX;
}

static size_t layout_request_bytes(void) {
    size_t block = harness_block_size();
    uint32_t pick = harness_random_below(100);
    if (pick < 70) {
        return 1 + harness_random_below((uint32_t)(2 * block));
    }
    if (pick < 95) {
        return block * (2 + harness_random_below(14));
    }
    if (pick < 99) {
        return block * (16 + harness_random_below(1024));
    }
    return block * (1024 + harness_random_below(9 * 1024));
}

static test_status_t layout_workload(void) {
    if (!harness_heap_init_layout()) {
        return TEST_SKIP;
    }
    harness_seed(4242);
    gc_info_t info;
    gc_info(&info);
    size_t fill_target = info.total / 100 * 85;
    for (uint32_t id = 1; harness_root_count < HARNESS_ROOT_COUNT; id++) {
        size_t request = layout_request_bytes();
        uint8_t *block = root_alloc_filled(request, 0, id);
        if (block != NULL) {
            EXPECT(layout_region_of(block, request) != SIZE_MAX, "block %p+%zu not inside any layout region", (void *)block, request);
        }
        if (id % 1024 == 0) {
            gc_info(&info);
            if (info.used >= fill_target) {
                break;
            }
        }
    }
    size_t slots = harness_root_count;
    for (uint32_t step = 1; step <= 20000; step++) {
        size_t slot = harness_random_below((uint32_t)slots);
        if (harness_roots[slot] != NULL) {
            if (harness_random_below(4) == 0) {
                gc_free(harness_roots[slot]);
            }
            harness_roots[slot] = NULL;
            root_sizes[slot] = 0;
        } else {
            size_t request = layout_request_bytes();
            uint8_t *block = gc_alloc(request, 0);
            if (block != NULL) {
                EXPECT(layout_region_of(block, request) != SIZE_MAX, "block %p+%zu not inside any layout region", (void *)block, request);
                harness_fill(block, request, step);
                harness_roots[slot] = block;
                root_sizes[slot] = request;
                root_ids[slot] = step;
            }
        }
        if (step % 5000 == 0) {
            size_t bad_index = 0;
            gc_collect();
            EXPECT(rooted_patterns_intact(&bad_index), "block %zu corrupted after collect at step %u", bad_index, step);
            EXPECT(gc_used_bytes() == rooted_bytes(), "used %zu bytes after collect, rooted blocks total %zu", gc_used_bytes(), rooted_bytes());
        }
    }
    size_t region_bytes[8] = {0};
    for (size_t index = 0; index < slots; index++) {
        if (harness_roots[index] != NULL) {
            size_t region = layout_region_of(harness_roots[index], gc_nbytes(harness_roots[index]));
            if (region < 8) {
                region_bytes[region] += gc_nbytes(harness_roots[index]);
            }
        }
    }
    for (size_t index = 0; index < harness_heap_layout_count() && index < 8; index++) {
        char name[32];
        snprintf(name, sizeof(name), "region%zu_live_kb", index);
        METRIC(name, "%zu", region_bytes[index] / 1024);
    }
    return check_info_consistency();
}

#if MICROPY_GC_SPLIT_HEAP_AUTO
static size_t grow_request_bytes;
static unsigned int grow_request_flags;

static void fill_initial_heap(void) {
    harness_heap_init(16 * 1024);
    while (harness_root_alloc(1, 0) != NULL) {
    }
}

static test_status_t auto_grow_case(void) {
    fill_initial_heap();
    harness_system_heap_avail = 16 * 1024 * 1024;
    size_t avail_before = harness_system_heap_avail;
    uint8_t *block = gc_alloc(grow_request_bytes, grow_request_flags);
    if (block == NULL) {
        printf("DETAIL %s alloc %zu flags %u failed with %zu bytes available\n",
            current_test_name, grow_request_bytes, grow_request_flags, avail_before);
        return TEST_FAIL;
    }
    harness_fill(block, grow_request_bytes, 3);
    EXPECT(harness_check(block, grow_request_bytes, 3), "grown block of %zu not writable", grow_request_bytes);
    for (size_t index = 0; index < harness_heap_request_count && index < HARNESS_MAX_HEAP_REQUESTS; index++) {
        EXPECT(harness_heap_request_sizes[index] <= harness_heap_request_avail[index],
            "requested %zu bytes of new heap with %zu available", harness_heap_request_sizes[index], harness_heap_request_avail[index]);
    }
    return TEST_PASS;
}

static test_status_t auto_grow_spectrum(void) {
    size_t failures = 0;
    size_t first_failure = 0;
    size_t cases = 0;
    for (size_t base = 16; base <= 1024 * 1024; base *= 2) {
        const size_t variants[] = {base - 1, base, base + 1, base + base / 3, base + base / 2 + 17};
        for (size_t variant = 0; variant < 5; variant++) {
            for (unsigned int flags = 0; flags <= 1; flags++) {
                grow_request_bytes = variants[variant];
                grow_request_flags = flags && MICROPY_ENABLE_FINALISER ? GC_ALLOC_FLAG_HAS_FINALISER : 0;
                cases++;
                if (run_isolated(auto_grow_case) != TEST_PASS) {
                    if (failures == 0) {
                        first_failure = grow_request_bytes;
                    }
                    failures++;
                }
            }
        }
    }
    EXPECT(failures == 0, "%zu of %zu allocations failed to grow the heap, smallest failing size %zu",
        failures, cases, first_failure);
    return TEST_PASS;
}

static size_t probe_avail;
static test_status_t auto_grow_probe(void) {
    fill_initial_heap();
    harness_system_heap_avail = probe_avail;
    return gc_alloc(16, 0) != NULL ? TEST_PASS : TEST_FAIL;
}

static test_status_t auto_grow_metrics(void) {
    size_t low = 0;
    size_t high = 64 * 1024;
    while (low + 1 < high) {
        probe_avail = (low + high) / 2;
        if (run_isolated(auto_grow_probe) == TEST_PASS) {
            high = probe_avail;
        } else {
            low = probe_avail;
        }
    }
    METRIC("min_system_heap_for_16_byte_growth", "%zu", high);
    fill_initial_heap();
    harness_system_heap_avail = 64 * 1024 * 1024;
    size_t previous_requests = harness_heap_request_count;
    gc_alloc(16, 0);
    if (harness_heap_request_count > previous_requests) {
        METRIC("new_area_bytes_for_16_byte_alloc", "%zu", harness_heap_request_sizes[previous_requests]);
    }
    previous_requests = harness_heap_request_count;
    gc_alloc(256 * 1024, 0);
    if (harness_heap_request_count > previous_requests) {
        METRIC("new_area_bytes_for_256k_alloc", "%zu", harness_heap_request_sizes[previous_requests]);
    }
    return TEST_PASS;
}

static size_t heap_area_count(void) {
    size_t count = 0;
    for (mp_state_mem_area_t *area = &MP_STATE_MEM(area); area != NULL; area = area->next) {
        count++;
    }
    return count;
}

static test_status_t auto_grow_keeps_first_block(void) {
    fill_initial_heap();
    harness_system_heap_avail = 16 * 1024 * 1024;
    uint8_t *block = harness_root_alloc(16, 0);
    EXPECT(block != NULL, "16 byte alloc failed to grow the heap");
    EXPECT(heap_area_count() == 2, "expected 2 areas after growth, found %zu", heap_area_count());
    EXPECT(block == MP_STATE_MEM(area).next->gc_pool_start, "block %p is not the first block of the new area", (void *)block);
    harness_fill(block, 16, 5);
    gc_collect();
    EXPECT(harness_check(block, 16, 5), "live first block of grown area overwritten");
    EXPECT(heap_area_count() == 2, "area whose only live block is its first was freed");
    harness_roots[harness_root_count - 1] = NULL;
    gc_collect();
    EXPECT(heap_area_count() == 1, "empty grown area not freed, found %zu areas", heap_area_count());
    return TEST_PASS;
}
#else
static test_status_t auto_grow_spectrum(void) {
    return TEST_SKIP;
}

static test_status_t auto_grow_metrics(void) {
    return TEST_SKIP;
}

static test_status_t auto_grow_keeps_first_block(void) {
    return TEST_SKIP;
}
#endif

static test_status_t placement_digest(void) {
    harness_heap_init(128 * 1024);
    harness_seed(2024);
    uint64_t digest = 1469598103934665603ull;
    const size_t slots = 512;
    harness_root_count = slots;
    for (uint32_t step = 0; step < 20000; step++) {
        size_t slot = harness_random_below((uint32_t)slots);
        if (harness_roots[slot] == NULL) {
            uint8_t *block = harness_alloc_zeroed(1 + harness_random_below(1 + harness_random_below(2048)), 0);
            harness_roots[slot] = block;
            uint64_t offset = block == NULL ? UINT64_MAX : (uint64_t)(block - harness_heap_storage);
            digest = (digest ^ offset) * 1099511628211ull;
        } else if (harness_random_below(4) == 0) {
            gc_free(harness_roots[slot]);
            harness_roots[slot] = NULL;
        } else {
            harness_roots[slot] = NULL;
        }
        if (step % 2500 == 2499) {
            gc_collect();
        }
    }
    gc_info_t info;
    gc_info(&info);
    digest = (digest ^ info.used) * 1099511628211ull;
    digest = (digest ^ info.max_free) * 1099511628211ull;
    METRIC("digest", "%016llx", (unsigned long long)digest);
    return TEST_PASS;
}

static test_status_t build_info(void) {
    harness_heap_init(64 * 1024);
    METRIC("bytes_per_block", "%zu", harness_block_size());
    METRIC("pointer_bytes", "%zu", sizeof(void *));
    METRIC("big_endian", "%d", MP_ENDIANNESS_BIG);
    METRIC("finaliser", "%d", MICROPY_ENABLE_FINALISER);
    METRIC("weakref", "%d", MICROPY_PY_WEAKREF);
    METRIC("no_scan", "%d", HARNESS_HAS_NO_SCAN);
    METRIC("split_heap", "%d", MICROPY_GC_SPLIT_HEAP);
    METRIC("split_heap_auto", "%d", MICROPY_GC_SPLIT_HEAP_AUTO);
    gc_info_t info;
    gc_info(&info);
    METRIC("pool_bytes_in_64k", "%zu", info.total);
    return TEST_PASS;
}

static const test_case_t test_cases[] = {
    {"build_info", build_info},
    {"heap_bounds_spectrum", heap_bounds_spectrum},
    {"max_free_matches_allocatable", max_free_matches_allocatable},
    {"collect_reclaims_exactly", collect_reclaims_exactly},
    {"pointer_graph_retention", pointer_graph_retention},
    {"finaliser_exactly_once", finaliser_exactly_once},
    {"realloc_preserves_contents", realloc_preserves_contents},
    {"no_scan_flag", no_scan_flag},
    {"weakref_notification", weakref_notification},
    {"lock_blocks_allocation", lock_blocks_allocation},
    {"random_operations", random_operations},
    {"split_heap_areas", split_heap_areas},
    {"layout_workload", layout_workload},
    {"auto_grow_spectrum", auto_grow_spectrum},
    {"auto_grow_metrics", auto_grow_metrics},
    {"auto_grow_keeps_first_block", auto_grow_keeps_first_block},
    {"placement_digest", placement_digest},
};

int main(int argc, char **argv) {
    return run_test_cases(test_cases, sizeof(test_cases) / sizeof(test_cases[0]), argc, argv, 300);
}
