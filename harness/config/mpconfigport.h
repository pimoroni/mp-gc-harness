#include <stdint.h>
#include <stdlib.h>
#include <stddef.h>

#include "harness_profile.h"

#ifndef MICROPY_ENABLE_GC
#define MICROPY_ENABLE_GC (1)
#endif

#if HARNESS_PORT_DEFINES_INT_TYPES
typedef intptr_t mp_int_t;
typedef uintptr_t mp_uint_t;
#endif
typedef long mp_off_t;

#define MICROPY_HW_BOARD_NAME "gc-harness"
#define MICROPY_HW_MCU_NAME "host"
#define MP_STATE_PORT MP_STATE_VM

void *harness_alloc_heap(size_t size);
void harness_free_heap(void *area);
#define MP_PLAT_ALLOC_HEAP(size) harness_alloc_heap(size)
#define MP_PLAT_FREE_HEAP(area) harness_free_heap(area)
