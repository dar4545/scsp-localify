#pragma once

namespace mv_depth {
    extern bool enabled;
    void Install();
    // A live MV controller keeps depth preserved even while paused or seeking.
    void Update(void* controller);
}
