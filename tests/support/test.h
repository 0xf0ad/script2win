/*
 * A very small test harness, to avoid a third-party dependency.
 *
 * A failed CHECK prints a message and ends the process with exit(1), so
 * atexit() handlers still clean up. SKIP() ends it with exit(77), the code
 * CTest is told means "skipped". With a test name as its argument the program
 * runs just that test. Without one, it runs each test in its own child
 * process, so one failure does not stop the others.
 */
#ifndef S2W_TEST_H
#define S2W_TEST_H

#include <inttypes.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

typedef struct TestCase {
    const char *name;
    void (*run)(void);
} TestCase;

#define TEST(name) static void name(void)
#define TEST_ENTRY(name) {#name, name}

#define CHECK(cond)                                  \
    do {                                             \
        if (!(cond)) {                               \
            test_fail(__FILE__, __LINE__, #cond);    \
        }                                            \
    } while (0)

/* CHECK with a printf-style explanation. */
#define CHECK_MSG(cond, ...)                                     \
    do {                                                         \
        if (!(cond)) {                                           \
            test_failf(__FILE__, __LINE__, #cond, __VA_ARGS__);  \
        }                                                        \
    } while (0)

/* Compares two integers, each evaluated once. */
#define CHECK_EQ(a, b) test_check_eq(__FILE__, __LINE__, #a " == " #b, (a), (b))

#define FAIL(...) test_failf(__FILE__, __LINE__, "failed", __VA_ARGS__)

/* Ends the test as skipped, with a printf-style reason. */
#define SKIP(...) test_skip(__VA_ARGS__)
#define TEST_SKIPPED 77

static const char *test_current = "setup";

static inline void test_fail(const char *file, int line, const char *cond)
    __attribute__((noreturn));
static inline void test_failf(const char *file, int line, const char *cond, const char *fmt,
                              ...) __attribute__((format(printf, 4, 5), noreturn));

static inline void test_fail(const char *file, int line, const char *cond)
{
    printf("FAIL %s: %s:%d: %s\n", test_current, file, line, cond);
    fflush(stdout);
    exit(1);
}

static inline void test_failf(const char *file, int line, const char *cond, const char *fmt,
                              ...)
{
    va_list ap;

    printf("FAIL %s: %s:%d: %s | ", test_current, file, line, cond);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    exit(1);
}

static inline void test_skip(const char *fmt, ...) __attribute__((format(printf, 1, 2), noreturn));

static inline void test_skip(const char *fmt, ...)
{
    va_list ap;

    printf("SKIP %s: ", test_current);
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
    fflush(stdout);
    exit(TEST_SKIPPED);
}

static inline void test_check_eq(const char *file, int line, const char *text, uint64_t a,
                                 uint64_t b)
{
    if (a != b) {
        test_failf(file, line, text, "left=%" PRIu64 " right=%" PRIu64, a, b);
    }
}

static inline int test_run_one(const TestCase *test)
{
    test_current = test->name;
    test->run();
    printf("PASS %s\n", test->name);
    fflush(stdout);
    return 0;
}

static inline int test_main(int argc, char **argv, const TestCase *tests, int count)
{
    int failed = 0;
    int skipped = 0;

    if (argc > 1) {
        for (int i = 0; i < count; i++) {
            if (strcmp(tests[i].name, argv[1]) == 0) {
                return test_run_one(&tests[i]);
            }
        }
        printf("unknown test: %s\n", argv[1]);
        return 1;
    }
    for (int i = 0; i < count; i++) {
        int status = 0;
        pid_t pid;

        fflush(stdout);
        pid = fork();
        if (pid == 0) {
            exit(test_run_one(&tests[i]));
        }
        if (pid < 0 || waitpid(pid, &status, 0) != pid) {
            printf("FAIL %s: could not run it\n", tests[i].name);
            failed++;
        } else if (WIFSIGNALED(status)) {
            printf("FAIL %s: killed by signal %d\n", tests[i].name, WTERMSIG(status));
            failed++;
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == TEST_SKIPPED) {
            skipped++;
        } else if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
            failed++;
        }
    }
    printf("%d passed, %d skipped, %d failed\n", count - failed - skipped, skipped, failed);
    return failed == 0 ? 0 : 1;
}

#endif
