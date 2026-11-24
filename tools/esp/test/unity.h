// The few Unity macros the espflash tests use, so they build with nothing but a C++ compiler
// (tools/esp/run_tests.sh).
#pragma once

#include <csetjmp>
#include <cstdio>
#include <cstring>

namespace unity_lite {
inline jmp_buf &jump() {
    static jmp_buf j;
    return j;
}
inline int &failures() {
    static int n = 0;
    return n;
}
inline int &tests() {
    static int n = 0;
    return n;
}
inline void failAt(const char *file, int line, const char *what, const char *msg) {
    printf("%s:%d: FAIL: %s%s%s\n", file, line, what, msg ? ": " : "", msg ? msg : "");
    longjmp(jump(), 1);
}
inline void expectLL(long long want, long long got, const char *file, int line, const char *expr, bool hex) {
    if (want == got) return;
    char b[160];
    snprintf(b, sizeof(b), hex ? "%s: expected 0x%llx, got 0x%llx" : "%s: expected %lld, got %lld", expr, want, got);
    failAt(file, line, b, nullptr);
}
}  // namespace unity_lite

#define UNITY_BEGIN() (unity_lite::failures() = 0)
#define UNITY_END() (printf("%d tests, %d failed\n", unity_lite::tests(), unity_lite::failures()), unity_lite::failures())
#define RUN_TEST(fn)                                   \
    do {                                               \
        unity_lite::tests()++;                         \
        if (setjmp(unity_lite::jump()) == 0) {         \
            fn();                                      \
            printf("  ok    %s\n", #fn);               \
        } else {                                       \
            unity_lite::failures()++;                  \
            printf("  FAIL  %s\n", #fn);               \
        }                                              \
    } while (0)
#define TEST_ASSERT_TRUE_MESSAGE(c, msg) \
    do { if (!(c)) unity_lite::failAt(__FILE__, __LINE__, #c, msg); } while (0)
#define TEST_ASSERT_TRUE(c) TEST_ASSERT_TRUE_MESSAGE(c, nullptr)
#define TEST_ASSERT_FALSE(c) TEST_ASSERT_TRUE_MESSAGE(!(c), nullptr)
#define TEST_ASSERT_NULL(p) TEST_ASSERT_TRUE_MESSAGE((p) == nullptr, nullptr)
#define TEST_ASSERT_NOT_NULL(p) TEST_ASSERT_TRUE_MESSAGE((p) != nullptr, nullptr)
#define TEST_ASSERT_EQUAL(want, got) \
    unity_lite::expectLL((long long)(want), (long long)(got), __FILE__, __LINE__, #got, false)
#define TEST_ASSERT_EQUAL_HEX8(want, got) \
    unity_lite::expectLL((long long)(unsigned char)(want), (long long)(unsigned char)(got), __FILE__, __LINE__, #got, true)
#define TEST_ASSERT_EQUAL_HEX16(want, got) \
    unity_lite::expectLL((long long)(unsigned short)(want), (long long)(unsigned short)(got), __FILE__, __LINE__, #got, true)
#define TEST_ASSERT_EQUAL_HEX32(want, got) \
    unity_lite::expectLL((long long)(unsigned int)(want), (long long)(unsigned int)(got), __FILE__, __LINE__, #got, true)
#define TEST_ASSERT_EQUAL_STRING(want, got) \
    do { if (strcmp((want), (got)) != 0) unity_lite::failAt(__FILE__, __LINE__, #got, (got)); } while (0)
#define TEST_ASSERT_EQUAL_MEMORY(want, got, len) \
    do { if (memcmp((want), (got), (len)) != 0) unity_lite::failAt(__FILE__, __LINE__, #got, "memory differs"); } while (0)
