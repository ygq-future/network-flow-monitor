#ifndef NETWORK_FLOW_MONITOR_TESTS_TEST_CONTEXT_H
#define NETWORK_FLOW_MONITOR_TESTS_TEST_CONTEXT_H

#include <cmath>
#include <iostream>
#include <string_view>

namespace nfm::test {

class TestContext {
  public:
    void Check(bool condition, std::string_view name) {
        if (!condition) {
            std::cerr << "Case failed: " << name << '\n';
            ++failures_;
        }
    }

    struct NearSpec {
        double actual{};
        double expected{};
    };

    void CheckNear(NearSpec s, std::string_view name) {
        Check(std::abs(s.actual - s.expected) < 0.000001, name);
    }

    [[nodiscard]] int failures() const noexcept {
        return failures_;
    }

  private:
    int failures_{};
};

} // namespace nfm::test

#endif // NETWORK_FLOW_MONITOR_TESTS_TEST_CONTEXT_H
