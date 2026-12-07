#include <stdio.h>
#include <string.h>
#include <time.h>

#include "harness.h"

typedef struct _benchmark_t {
    const char *name;
    bool (*setup)(void);
    void (*body)(void);
} benchmark_t;

static uint32_t sink;

static void bench_heap_init(size_t heap_bytes) {
    if (!harness_heap_init_layout()) {
        harness_heap_init(heap_bytes);
    }
}

static bool setup_heap_512k(void) {
    bench_heap_init(512 * 1024);
    harness_seed(1);
    return true;
}

static bool setup_heap_1m(void) {
    bench_heap_init(1024 * 1024);
    harness_seed(2);
    return true;
}

static void body_small_alloc_churn(void) {
    const size_t ring = 1024;
    harness_root_count = ring;
    for (uint32_t step = 0; step < 100000; step++) {
        harness_roots[step % ring] = gc_alloc(16 + harness_random_below(33), 0);
    }
}

static void body_mixed_size_churn(void) {
    const size_t ring = 512;
    harness_root_count = ring;
    for (uint32_t step = 0; step < 10000; step++) {
        size_t request = 16u << harness_random_below(8);
        harness_roots[step % ring] = gc_alloc(request + harness_random_below((uint32_t)request), 0);
    }
}

static bool setup_fragmented(void) {
    bench_heap_init(1024 * 1024);
    harness_seed(3);
    while (harness_root_alloc(1, 0) != NULL) {
    }
    for (size_t index = 0; index < harness_root_count; index++) {
        if (index % 6 < 2 || (index > harness_root_count * 7 / 8 && index % 64 < 40)) {
            gc_free(harness_roots[index]);
            harness_roots[index] = NULL;
        }
    }
    return true;
}

static void body_large_alloc_fragmented(void) {
    size_t block = harness_block_size();
    for (uint32_t step = 0; step < 3000; step++) {
        void *allocated = gc_alloc((4 + harness_random_below(20)) * block, 0);
        if (allocated != NULL) {
            gc_free(allocated);
        }
    }
}

static void body_info_scan(void) {
    gc_info_t info;
    for (uint32_t step = 0; step < 200; step++) {
        gc_info(&info);
        sink += (uint32_t)info.max_free;
        gc_info_fast(&info);
        sink += (uint32_t)info.free;
    }
}

static bool setup_pointer_dense(void) {
    bench_heap_init(2 * 1024 * 1024);
    harness_seed(4);
    harness_root_count = 1;
    for (;;) {
        void **node = harness_alloc_zeroed((1 + harness_random_below(4)) * sizeof(void *), 0);
        if (node == NULL) {
            break;
        }
        node[0] = harness_roots[0];
        harness_roots[0] = node;
        gc_info_t info;
        if ((harness_random() & 1023) == 0) {
            gc_info(&info);
            if (info.free < 64 * 1024) {
                break;
            }
        }
    }
    return true;
}

static void body_collect(void) {
    for (uint32_t step = 0; step < 10; step++) {
        gc_collect();
    }
}

static bool setup_data_buffers(void) {
    bench_heap_init(2 * 1024 * 1024);
    harness_seed(5);
    #if HARNESS_HAS_NO_SCAN
    unsigned int flags = GC_ALLOC_FLAG_CONTAINS_NO_GC_POINTERS;
    #else
    unsigned int flags = 0;
    #endif
    for (uint32_t index = 0; index < 96; index++) {
        void *buffer = harness_root_alloc(16 * 1024, flags);
        if (buffer == NULL) {
            break;
        }
        harness_fill(buffer, 16 * 1024, index);
    }
    for (uint32_t index = 0; index < 4000; index++) {
        harness_root_alloc(32, 0);
    }
    return true;
}

static bool setup_finalisers(void) {
    #if MICROPY_ENABLE_FINALISER
    bench_heap_init(512 * 1024);
    return true;
    #else
    return false;
    #endif
}

static void body_sweep_with_finalisers(void) {
    for (uintptr_t id = 0; id < 40000; id++) {
        harness_new_finalisable(id & 0xffff);
    }
    gc_collect();
}

static bool setup_auto_grow(void) {
    #if MICROPY_GC_SPLIT_HEAP_AUTO
    harness_heap_init(16 * 1024);
    harness_system_heap_avail = 64 * 1024 * 1024;
    return true;
    #else
    return false;
    #endif
}

static void body_auto_grow(void) {
    for (uint32_t index = 0; index < 400; index++) {
        harness_root_alloc(8 * 1024 + 8 * index, 0);
    }
    gc_collect();
}

static void body_realloc_growth(void) {
    harness_root_count = 2;
    void *buffer = gc_alloc(16, 0);
    harness_roots[0] = buffer;
    for (size_t request = 16; request < 256 * 1024; request += 64) {
        harness_roots[1] = gc_alloc(16, 0);
        buffer = gc_realloc(buffer, request, true);
        harness_roots[0] = buffer;
    }
}

static const benchmark_t benchmarks[] = {
    {"small_alloc_churn", setup_heap_512k, body_small_alloc_churn},
    {"mixed_size_churn", setup_heap_1m, body_mixed_size_churn},
    {"large_alloc_fragmented", setup_fragmented, body_large_alloc_fragmented},
    {"info_scan_fragmented", setup_fragmented, body_info_scan},
    {"collect_pointer_dense", setup_pointer_dense, body_collect},
    {"collect_data_buffers", setup_data_buffers, body_collect},
    {"sweep_with_finalisers", setup_finalisers, body_sweep_with_finalisers},
    {"auto_grow", setup_auto_grow, body_auto_grow},
    {"realloc_growth", setup_heap_1m, body_realloc_growth},
};

__attribute__((noinline)) void harness_measured(void (*body)(void)) {
    body();
}

static uint64_t monotonic_ns(void) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

int main(int argc, char **argv) {
    const size_t benchmark_count = sizeof(benchmarks) / sizeof(benchmarks[0]);
    if (argc < 2 || strcmp(argv[1], "--list") == 0) {
        for (size_t index = 0; index < benchmark_count; index++) {
            printf("%s\n", benchmarks[index].name);
        }
        return 0;
    }
    for (size_t index = 0; index < benchmark_count; index++) {
        if (strcmp(argv[1], benchmarks[index].name) != 0) {
            continue;
        }
        if (!benchmarks[index].setup()) {
            printf("SKIP %s\n", benchmarks[index].name);
            return 0;
        }
        uint64_t start = monotonic_ns();
        harness_measured(benchmarks[index].body);
        uint64_t elapsed = monotonic_ns() - start;
        gc_info_t info;
        gc_info(&info);
        printf("BENCH %s %llu %zu %u\n", benchmarks[index].name, (unsigned long long)elapsed, info.used, sink);
        return 0;
    }
    fprintf(stderr, "unknown benchmark %s\n", argv[1]);
    return 2;
}
