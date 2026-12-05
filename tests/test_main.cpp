#include "test_framework.hpp"

#include "common/log.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace cpdm::test {

std::vector<Case> &registry() {
    static std::vector<Case> cases;
    return cases;
}

void fail(const std::string &message, const char *file, int line) {
    std::cerr << file << ':' << line << ": CHECK failed: " << message << '\n';
    throw std::runtime_error("test assertion failed");
}

void check(bool condition, const char *expression, const char *file, int line) {
    if (!condition) {
        fail(std::string("condition is false: ") + expression, file, line);
    }
}

int run_all(int argc, char **argv) {
    const char *filter = argc > 1 ? argv[1] : nullptr;
    int passed = 0;
    int failed = 0;
    for (const auto &test : registry()) {
        if (filter != nullptr && test.name.find(filter) == std::string::npos) {
            continue;
        }
        std::cout << "[ RUN      ] " << test.name << '\n';
        try {
            test.function();
            std::cout << "[       OK ] " << test.name << '\n';
            ++passed;
        } catch (const std::exception &error) {
            std::cout << "[  FAILED  ] " << test.name << ": " << error.what() << '\n';
            ++failed;
        } catch (...) {
            std::cout << "[  FAILED  ] " << test.name << ": unknown exception\n";
            ++failed;
        }
    }
    std::cout << passed << " passed, " << failed << " failed\n";
    return failed == 0 ? 0 : 1;
}

} // namespace cpdm::test

int main(int argc, char **argv) {
    cpdm::init_logging(true);
    return cpdm::test::run_all(argc, argv);
}
