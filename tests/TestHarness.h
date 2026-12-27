#ifndef FOLDER_SCANNER_TEST_HARNESS_H
#define FOLDER_SCANNER_TEST_HARNESS_H

#include <cstdio>
#include <exception>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace test {

struct Failure : std::runtime_error {
    explicit Failure(const std::string& message) : std::runtime_error(message) {}
};

struct Case {
    const char* name;
    void (*function)();
};

inline std::vector<Case>& registry() {
    static std::vector<Case> cases;
    return cases;
}

inline int& failureCount() {
    static int failures = 0;
    return failures;
}

struct Registrar {
    Registrar(const char* name, void (*function)()) {
        registry().push_back(Case{name, function});
    }
};

inline void recordFailure(const char* file, int line, const std::string& message) {
    ++failureCount();
    std::fprintf(stderr, "    %s:%d: %s\n", file, line, message.c_str());
}

inline int runAll(const char* suite) {
    int passed = 0;
    int failed = 0;
    std::printf("== %s (%zu cases) ==\n", suite, registry().size());
    for (const Case& item : registry()) {
        failureCount() = 0;
        try {
            item.function();
        } catch (const Failure& error) {
            recordFailure("<case>", 0, error.what());
        } catch (const std::exception& error) {
            recordFailure("<case>", 0, std::string("unhandled exception: ") + error.what());
        } catch (...) {
            recordFailure("<case>", 0, "unhandled unknown exception");
        }

        if (failureCount() == 0) {
            ++passed;
            std::printf("[PASS] %s\n", item.name);
        } else {
            ++failed;
            std::printf("[FAIL] %s\n", item.name);
        }
    }
    std::printf("== %s: %d passed, %d failed ==\n", suite, passed, failed);
    return failed == 0 ? 0 : 1;
}

}  // namespace test

#define TEST_CASE(name)                                                         \
    static void name();                                                         \
    static ::test::Registrar test_registrar_##name(#name, &name);               \
    static void name()

#define CHECK(expression)                                                       \
    do {                                                                        \
        if (!(expression)) {                                                    \
            ::test::recordFailure(__FILE__, __LINE__, "CHECK failed: " #expression); \
            throw ::test::Failure("CHECK failed: " #expression);                \
        }                                                                       \
    } while (false)

#define CHECK_EQ(actual, expected)                                              \
    do {                                                                        \
        const auto& actual_value = (actual);                                    \
        const auto& expected_value = (expected);                                \
        if (!(actual_value == expected_value)) {                                \
            std::ostringstream stream;                                          \
            stream << "CHECK_EQ failed: " #actual " == " #expected              \
                   << " (actual=" << actual_value                               \
                   << ", expected=" << expected_value << ")";                   \
            ::test::recordFailure(__FILE__, __LINE__, stream.str());            \
            throw ::test::Failure(stream.str());                                \
        }                                                                       \
    } while (false)

#endif  // FOLDER_SCANNER_TEST_HARNESS_H