#pragma once

#include <functional>
#include <sstream>
#include <string>
#include <vector>

namespace cpdm::test {

struct Case {
    std::string name;
    std::function<void()> function;
};

std::vector<Case> &registry();
void fail(const std::string &message, const char *file, int line);
void check(bool condition, const char *expression, const char *file, int line);
int run_all(int argc, char **argv);

template <class A, class B>
void check_eq(const A &actual, const B &expected, const char *actual_expression,
              const char *expected_expression, const char *file, int line) {
    if (!(actual == expected)) {
        std::ostringstream message;
        message << "expected " << expected_expression << " == " << expected
                << ", got " << actual_expression << " == " << actual;
        fail(message.str(), file, line);
    }
}

template <class A, class B>
void check_ne(const A &actual, const B &expected, const char *actual_expression,
              const char *expected_expression, const char *file, int line) {
    if (actual == expected) {
        std::ostringstream message;
        message << "expected " << actual_expression << " != " << expected_expression;
        fail(message.str(), file, line);
    }
}

inline void check_near(double actual, double expected, double epsilon,
                       const char *actual_expression, const char *expected_expression,
                       const char *file, int line) {
    (void)expected_expression;
    double difference = actual - expected;
    if (difference < 0) {
        difference = -difference;
    }
    if (difference > epsilon) {
        std::ostringstream message;
        message << "expected " << actual_expression << " ~= " << expected << ", got "
                << actual;
        fail(message.str(), file, line);
    }
}

struct Registrar {
    Registrar(std::string name, std::function<void()> function) {
        registry().push_back(Case{std::move(name), std::move(function)});
    }
};

} // namespace cpdm::test

#define CPDM_TEST_CONCAT_INNER(a, b) a##b
#define CPDM_TEST_CONCAT(a, b) CPDM_TEST_CONCAT_INNER(a, b)

#define TEST(name)                                                          \
    static void CPDM_TEST_CONCAT(cpdm_test_, name)();                       \
    static ::cpdm::test::Registrar CPDM_TEST_CONCAT(cpdm_registrar_, name)( \
        #name, CPDM_TEST_CONCAT(cpdm_test_, name));                         \
    static void CPDM_TEST_CONCAT(cpdm_test_, name)()

#define CHECK(condition) \
    ::cpdm::test::check(static_cast<bool>(condition), #condition, __FILE__, __LINE__)

#define CHECK_EQ(actual, expected) \
    ::cpdm::test::check_eq((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_NE(actual, expected) \
    ::cpdm::test::check_ne((actual), (expected), #actual, #expected, __FILE__, __LINE__)

#define CHECK_NEAR(actual, expected, epsilon) \
    ::cpdm::test::check_near((actual), (expected), (epsilon), #actual, #expected, \
                             __FILE__, __LINE__)
