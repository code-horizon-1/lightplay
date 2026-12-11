#pragma once

// Tiny self-contained test harness: zero dependencies, so core tests build
// offline on any CI runner. (Catch2/doctest via FetchContent were rejected
// for the core: a network fetch must never gate the ceiling guarantee.)

#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

namespace lp_test {

struct Registry {
    struct Case {
        std::string name;
        void (*fn)();
    };
    std::vector<Case> cases;
    int checks = 0;
    int failures = 0;
    const char* current = "";
};

inline Registry& registry() {
    static Registry r;
    return r;
}

struct Registrar {
    Registrar(const char* name, void (*fn)()) { registry().cases.push_back({name, fn}); }
};

inline void reportFailure(const char* file, int line, const std::string& what) {
    ++registry().failures;
    std::printf("  FAIL [%s] %s:%d: %s\n", registry().current, file, line, what.c_str());
    // GitHub Actions annotation: exact failing check visible on the run
    // page even where logs need sign-in (diagnosed 2026-12-11, run 114).
    std::printf("::error::FAIL [%s] %s:%d: %s\n", registry().current, file,
                line, what.c_str());
    std::fflush(stdout);
}

inline int runAll() {
    for (const auto& c : registry().cases) {
        registry().current = c.name.c_str();
        std::printf("[test] %s\n", c.name.c_str());
        std::fflush(stdout);  // a crash must not hide the last case
        c.fn();
    }
    std::printf("\n%d test cases, %d checks, %d failures\n",
                static_cast<int>(registry().cases.size()), registry().checks,
                registry().failures);
    return registry().failures == 0 ? 0 : 1;
}

} // namespace lp_test

#define LP_TEST(name)                                                          \
    static void name();                                                        \
    static ::lp_test::Registrar lp_registrar_##name(#name, &name);             \
    static void name()

#define LP_CHECK(cond)                                                         \
    do {                                                                       \
        ++::lp_test::registry().checks;                                        \
        if (!(cond)) {                                                         \
            ::lp_test::reportFailure(__FILE__, __LINE__, #cond);               \
        }                                                                      \
    } while (0)

#define LP_CHECK_NEAR(actual, expected, tolerance)                             \
    do {                                                                       \
        ++::lp_test::registry().checks;                                        \
        const double lp_a = (actual);                                          \
        const double lp_e = (expected);                                        \
        if (!(std::abs(lp_a - lp_e) <= (tolerance))) {                         \
            char lp_buf[256];                                                  \
            std::snprintf(lp_buf, sizeof(lp_buf),                              \
                          "%s = %.6f, expected %.6f +/- %.6f", #actual, lp_a,  \
                          lp_e, static_cast<double>(tolerance));               \
            ::lp_test::reportFailure(__FILE__, __LINE__, lp_buf);              \
        }                                                                      \
    } while (0)
