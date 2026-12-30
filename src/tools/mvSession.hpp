#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <string_view>

struct Il2CppObject;

namespace mv_session {
    enum class Mode { Other, MV, Runway, PhotoStudio, Gameplay, TwoD };
    void Update(bool needed);
    uint64_t Generation();
    uint64_t CastGeneration();
    Mode CurrentMode();
    bool CanCreateReplacements();
    std::string CurrentMvId();
    void DrawContext();
    std::map<int, int> PersonalLightPositions();

    // Unity objects stay on the game thread and are valid only within this update.
    Il2CppObject* EffectPlayer();
    Il2CppObject* StageScene();
    std::string SourceFor(void* unityObject);
    std::string EffectSource(std::string_view name);
}
