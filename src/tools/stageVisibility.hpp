#pragma once

#include <atomic>

namespace stage_visibility {
    extern std::atomic<bool> enabled;
    void Install();
    void Update();
}
