#pragma once
#include <string>

#include "motchi/ui/platform.h"

namespace motchi::test {

struct MockClock {
    double now = 1000.0;
    void step(double seconds) { now += seconds; }
};

class MockClipboard final : public ui::Clipboard {
private:
    size_t readUtf8(std::span<char> buffer) override {
        if (text_.size() <= buffer.size()) std::copy(text_.begin(), text_.end(), buffer.begin());
        return text_.size();
    }

    bool writeUtf8(std::string_view text) override {
        text_.assign(text);
        return true;
    }

    std::string text_;
};

}  // namespace motchi::test
