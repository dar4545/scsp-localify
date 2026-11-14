#pragma once

// Live lighting readout and overrides. See "Lighting tools" in the readme.
namespace lighting {
    extern bool enabled;
    void Install();  // hooks; call once after il2cpp symbols are ready
    void Update();   // Unity main thread, once per frame
    void DrawGui();  // GUI thread
}
