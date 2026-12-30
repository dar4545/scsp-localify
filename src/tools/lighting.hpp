#pragma once
#include <atomic>

// Live lighting readout and overrides. See "Lighting tools" in the readme.
namespace lighting {
    extern std::atomic<bool> enabled;
    bool WantsFrame(); // panel open or overrides still need session state
    void Install();  // hooks; call once after il2cpp symbols are ready
    void Update();   // Unity main thread, once per frame
    void DrawGui();  // GUI thread
}
