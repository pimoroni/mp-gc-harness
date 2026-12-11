#ifndef GC_HARNESS_RUNNER_H
#define GC_HARNESS_RUNNER_H

#include <stdio.h>

typedef enum {
    TEST_PASS = 0,
    TEST_FAIL = 1,
    TEST_SKIP = 77,
    TEST_SANITIZER = 86,
} test_status_t;

typedef test_status_t (*test_function_t)(void);

typedef struct _test_case_t {
    const char *name;
    test_function_t function;
} test_case_t;

extern const char *current_test_name;

#define DETAIL(...) do { \
        printf("DETAIL %s ", current_test_name); \
        printf(__VA_ARGS__); \
        printf("\n"); \
        fflush(stdout); \
} while (0)

#define METRIC(key, format, value) do { \
        printf("METRIC %s %s " format "\n", current_test_name, key, value); \
        fflush(stdout); \
} while (0)

#define EXPECT(condition, ...) do { \
        if (!(condition)) { \
            DETAIL(__VA_ARGS__); \
            return TEST_FAIL; \
        } \
} while (0)

void harness_release_heaps(void);
int run_isolated(test_function_t function);
int run_test_cases(const test_case_t *cases, size_t case_count, int argc, char **argv, unsigned timeout_seconds);

#endif
