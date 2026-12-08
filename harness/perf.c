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

#define OPENMV_UNIT_BYTES (16)

static void *frame_blocks(size_t blocks) {
    return gc_alloc(blocks * OPENMV_UNIT_BYTES, 0);
}

static void *keep_blocks(size_t blocks) {
    return harness_root_alloc(blocks * OPENMV_UNIT_BYTES, 0);
}

static bool setup_openmv(void) {
    bench_heap_init(2 * 1024 * 1024);
    harness_seed(6);
    for (size_t kept = 0; kept < 20 * 1024;) {
        size_t blocks = 1 + harness_random_below(4);
        if (keep_blocks(blocks) == NULL) {
            return false;
        }
        kept += blocks * 16;
    }
    for (uintptr_t id = 0; id < 3; id++) {
        harness_roots[harness_root_count++] = harness_new_finalisable(id);
    }
    harness_collect_count = 0;
    return true;
}

static void body_openmv_idle_frame(void) {
    for (uint32_t frame = 0; frame < 20000; frame++) {
        frame_blocks(2);
    }
}

static bool setup_openmv_full_sweep(void) {
    if (!setup_openmv()) {
        return false;
    }
    gc_info_t info;
    gc_info(&info);
    size_t garbage_blocks = info.free / harness_block_size() - 64;
    for (size_t index = 0; index < garbage_blocks; index++) {
        frame_blocks(1);
    }
    return harness_collect_count == 0;
}

static void body_openmv_full_sweep(void) {
    gc_collect();
}

static void body_openmv_blobs(void) {
    static const uint8_t blob_object_blocks[] = {7, 1, 1, 1, 1, 2, 1, 1, 1, 1, 2, 1, 1, 1, 1, 2};
    static const uint8_t draw_blocks[] = {2, 2, 1, 1, 2};
    size_t base = harness_root_count;
    harness_root_count = base + 3;
    for (uint32_t frame = 0; frame < 20000; frame++) {
        frame_blocks(2);
        for (size_t blob = 0; blob < 3; blob++) {
            harness_roots[base + blob] = frame_blocks(10);
        }
        frame_blocks(1);
        frame_blocks(1);
        for (size_t blob = 0; blob < 3; blob++) {
            gc_free(harness_roots[base + blob]);
            harness_roots[base + blob] = NULL;
            for (size_t index = 0; index < sizeof(blob_object_blocks); index++) {
                frame_blocks(blob_object_blocks[index]);
            }
            for (size_t index = 0; index < sizeof(draw_blocks); index++) {
                frame_blocks(draw_blocks[index]);
            }
            frame_blocks(1);
            frame_blocks(1);
        }
    }
}

static bool setup_openmv_extra_fb(void) {
    if (!setup_openmv()) {
        return false;
    }
    return keep_blocks(9602) != NULL && keep_blocks(2048) != NULL;
}

static void body_openmv_extra_fb_histogram(void) {
    static const uint8_t histogram_blocks[] = {2, 2, 1, 26, 1, 64, 1, 64, 2, 2};
    for (uint32_t frame = 0; frame < 20000; frame++) {
        for (size_t index = 0; index < sizeof(histogram_blocks); index++) {
            frame_blocks(histogram_blocks[index]);
        }
        #if MICROPY_OBJ_REPR != MICROPY_OBJ_REPR_C && MICROPY_OBJ_REPR != MICROPY_OBJ_REPR_D
        for (size_t index = 0; index < 613; index++) {
            frame_blocks(1);
        }
        #endif
    }
}

static void body_openmv_keypoints(void) {
    const size_t keypoints = 300;
    size_t base = harness_root_count;
    for (uint32_t frame = 0; frame < 3; frame++) {
        frame_blocks(1);
        frame_blocks(1);
        size_t array_blocks = 1;
        void *array = frame_blocks(array_blocks);
        harness_roots[base] = array;
        for (size_t index = 0; index < keypoints; index++) {
            gc_info_t info;
            gc_info(&info);
            sink += (uint32_t)info.free;
            harness_roots[base + 1 + index] = frame_blocks(3);
            harness_root_count = base + 2 + index;
            if (index % 4 == 3) {
                array_blocks++;
                array = gc_realloc(array, array_blocks * OPENMV_UNIT_BYTES, true);
                harness_roots[base] = array;
            }
        }
        for (size_t freed = 0; freed < keypoints / 2; freed++) {
            size_t slot = base + 1 + harness_random_below((uint32_t)keypoints);
            if (harness_roots[slot] != NULL) {
                gc_free(harness_roots[slot]);
                harness_roots[slot] = NULL;
            }
        }
        array_blocks = array_blocks / 2 + 1;
        harness_roots[base] = gc_realloc(array, array_blocks * OPENMV_UNIT_BYTES, true);
        if (frame == 0) {
            base = harness_root_count;
        } else {
            memset(&harness_roots[base], 0, (harness_root_count - base) * sizeof(void *));
            harness_root_count = base;
        }
    }
}

static void body_openmv_jpeg_stream(void) {
    for (uint32_t frame = 0; frame < 5000; frame++) {
        frame_blocks(2);
        frame_blocks(300 + harness_random_below(451));
        for (size_t index = 0; index < 6; index++) {
            frame_blocks(1 + harness_random_below(4));
        }
    }
}

static bool setup_openmv_large_live(void) {
    if (!setup_openmv()) {
        return false;
    }
    size_t sizes[2] = {9602 * OPENMV_UNIT_BYTES, 1024 * 1024};
    for (size_t index = 0; index < 2; index++) {
        uint32_t *buffer = harness_root_alloc(sizes[index], 0);
        if (buffer == NULL) {
            return false;
        }
        for (size_t word = 0; word < sizes[index] / sizeof(uint32_t); word++) {
            buffer[word] = harness_random();
        }
    }
    return true;
}

#if HARNESS_HAS_NO_SCAN
#define BENCH_NO_SCAN GC_ALLOC_FLAG_CONTAINS_NO_GC_POINTERS
#else
#define BENCH_NO_SCAN 0
#endif

static const mp_obj_type_t bw_rect_type;
static size_t bw_scratch;

static void *bw_rect(void) {
    #if MICROPY_ENABLE_FINALISER
    harness_object_t *rect = gc_alloc(20, GC_ALLOC_FLAG_HAS_FINALISER);
    #else
    harness_object_t *rect = gc_alloc(20, 0);
    #endif
    if (rect != NULL) {
        rect->type = &bw_rect_type;
    }
    return rect;
}

static void bw_shape(size_t point_bytes) {
    gc_alloc(60, 0);
    gc_alloc(16, 0);
    harness_roots[bw_scratch] = gc_alloc(point_bytes, BENCH_NO_SCAN);
    harness_roots[bw_scratch + 1] = gc_alloc(point_bytes, BENCH_NO_SCAN);
    gc_alloc(point_bytes, BENCH_NO_SCAN);
    gc_free(harness_roots[bw_scratch + 1]);
    gc_free(harness_roots[bw_scratch]);
    harness_roots[bw_scratch] = NULL;
    harness_roots[bw_scratch + 1] = NULL;
    gc_alloc(12, 0);
}

static void bw_frame(size_t finalisable) {
    static const uint8_t object_bytes[] = {12, 16, 20, 28};
    for (size_t index = 0; index < 60; index++) {
        if (index < finalisable) {
            bw_rect();
        } else {
            gc_alloc(object_bytes[index % sizeof(object_bytes)], 0);
        }
    }
    for (size_t shape = 0; shape < 6; shape++) {
        bw_shape(32);
    }
}

static bool bw_keep_mixed(size_t total_bytes, size_t max_bytes) {
    for (size_t kept = 0; kept < total_bytes;) {
        size_t request = 12 + harness_random_below((uint32_t)(max_bytes - 11));
        if (harness_root_alloc(request, 0) == NULL) {
            return false;
        }
        kept += request;
    }
    return true;
}

static bool setup_bw(void) {
    bench_heap_init(2 * 1024 * 1024);
    harness_seed(7);
    if (!bw_keep_mixed(100 * 1024, 60)) {
        return false;
    }
    static const size_t image_bytes[] = {40320, 40320, 90000, 40320};
    for (size_t index = 0; index < 4; index++) {
        if (harness_root_alloc(image_bytes[index], BENCH_NO_SCAN) == NULL) {
            return false;
        }
    }
    bw_scratch = harness_root_count;
    harness_root_count += 3;
    harness_collect_count = 0;
    return true;
}

static void body_bw_frame_churn(void) {
    for (uint32_t frame = 0; frame < 3000; frame++) {
        bw_frame(20);
    }
}

static void body_bw_finaliser_heavy(void) {
    for (uint32_t frame = 0; frame < 3000; frame++) {
        bw_frame(60);
    }
}

static bool setup_bw_iss(void) {
    return setup_bw() && bw_keep_mixed(400 * 1024, 96);
}

static void body_bw_iss_polygon(void) {
    const size_t points = 363;
    size_t list_slot = bw_scratch + 2;
    for (uint32_t frame = 0; frame < 200; frame++) {
        size_t allocated = 4;
        void **items = gc_alloc(allocated * sizeof(void *), 0);
        harness_roots[list_slot] = items;
        for (size_t index = 0; index < points && items != NULL; index++) {
            if (index == allocated) {
                allocated *= 2;
                items = gc_realloc(items, allocated * sizeof(void *), true);
                harness_roots[list_slot] = items;
                if (items == NULL) {
                    break;
                }
            }
            items[index] = gc_alloc(12, 0);
        }
        harness_roots[bw_scratch] = gc_alloc(points * 8, BENCH_NO_SCAN);
        harness_roots[bw_scratch + 1] = gc_alloc(points * 8, BENCH_NO_SCAN);
        gc_alloc(points * 8, BENCH_NO_SCAN);
        gc_free(harness_roots[bw_scratch]);
        gc_free(harness_roots[bw_scratch + 1]);
        harness_roots[bw_scratch] = NULL;
        harness_roots[bw_scratch + 1] = NULL;
        for (size_t shape = 0; shape < 90; shape++) {
            bw_shape(16);
        }
        for (size_t index = 0; index < 3; index++) {
            gc_alloc(28, 0);
        }
        harness_roots[list_slot] = NULL;
    }
}

static void body_bw_app_chain(void) {
    for (uint32_t app = 0; app < 5; app++) {
        size_t first = harness_root_count;
        bw_keep_mixed(300 * 1024, 96);
        harness_root_alloc(40320, BENCH_NO_SCAN);
        for (uint32_t frame = 0; frame < 500; frame++) {
            bw_frame(20);
        }
        for (size_t index = first; index < harness_root_count; index++) {
            if (index % 20 != 0) {
                harness_roots[index] = NULL;
            }
        }
        gc_collect();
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
    {"openmv_idle_frame", setup_openmv, body_openmv_idle_frame},
    {"openmv_full_sweep", setup_openmv_full_sweep, body_openmv_full_sweep},
    {"openmv_blobs", setup_openmv, body_openmv_blobs},
    {"openmv_extra_fb_histogram", setup_openmv_extra_fb, body_openmv_extra_fb_histogram},
    {"openmv_keypoints", setup_openmv, body_openmv_keypoints},
    {"openmv_jpeg_stream", setup_openmv, body_openmv_jpeg_stream},
    {"openmv_mark_large_live", setup_openmv_large_live, body_collect},
    {"bw_frame_churn", setup_bw, body_bw_frame_churn},
    {"bw_finaliser_heavy", setup_bw, body_bw_finaliser_heavy},
    {"bw_iss_polygon", setup_bw_iss, body_bw_iss_polygon},
    {"bw_app_chain", setup_bw, body_bw_app_chain},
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
        printf("BENCH %s %llu %zu %u %zu\n", benchmarks[index].name, (unsigned long long)elapsed, info.used, sink, harness_collect_count);
        return 0;
    }
    fprintf(stderr, "unknown benchmark %s\n", argv[1]);
    return 2;
}
