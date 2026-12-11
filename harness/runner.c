#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "runner.h"

#if defined(__SANITIZE_ADDRESS__)
#define HARNESS_SANITIZE (1)
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define HARNESS_SANITIZE (1)
#endif
#endif

#if defined(HARNESS_SANITIZE) && defined(__linux__)
#include <sanitizer/lsan_interface.h>
#define HARNESS_LEAK_CHECK (1)
#endif

const char *current_test_name = "";

static unsigned child_timeout_seconds = 120;

int run_isolated(test_function_t function) {
    fflush(stdout);
    pid_t child = fork();
    if (child < 0) {
        return -1;
    }
    if (child == 0) {
        alarm(child_timeout_seconds);
        test_status_t status = function();
        fflush(stdout);
        #if defined(HARNESS_LEAK_CHECK)
        harness_release_heaps();
        if (__lsan_do_recoverable_leak_check() && status == TEST_PASS) {
            status = TEST_SANITIZER;
        }
        #endif
        _exit(status);
    }
    int wait_status = 0;
    waitpid(child, &wait_status, 0);
    if (WIFEXITED(wait_status)) {
        return WEXITSTATUS(wait_status);
    }
    if (WIFSIGNALED(wait_status)) {
        return 1000 + WTERMSIG(wait_status);
    }
    return -1;
}

static void print_result(const char *name, int status) {
    if (status == TEST_PASS) {
        printf("RESULT %s pass\n", name);
    } else if (status == TEST_SKIP) {
        printf("RESULT %s skip\n", name);
    } else if (status == TEST_SANITIZER) {
        printf("RESULT %s sanitizer\n", name);
    } else if (status == 1000 + SIGALRM) {
        printf("RESULT %s timeout\n", name);
    } else if (status >= 1000) {
        printf("RESULT %s crash:%s\n", name, strsignal(status - 1000));
    } else {
        printf("RESULT %s fail\n", name);
    }
    fflush(stdout);
}

static int selected(const char *name, int argc, char **argv) {
    if (argc < 2) {
        return 1;
    }
    for (int index = 1; index < argc; index++) {
        if (strcmp(argv[index], name) == 0) {
            return 1;
        }
    }
    return 0;
}

int run_test_cases(const test_case_t *cases, size_t case_count, int argc, char **argv, unsigned timeout_seconds) {
    child_timeout_seconds = timeout_seconds;
    if (argc == 2 && strcmp(argv[1], "--list") == 0) {
        for (size_t index = 0; index < case_count; index++) {
            printf("%s\n", cases[index].name);
        }
        return 0;
    }
    for (size_t index = 0; index < case_count; index++) {
        if (!selected(cases[index].name, argc, argv)) {
            continue;
        }
        current_test_name = cases[index].name;
        print_result(cases[index].name, run_isolated(cases[index].function));
    }
    return 0;
}
