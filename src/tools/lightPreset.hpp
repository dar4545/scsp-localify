#pragma once

#include <string>
#include <vector>
#include "il2cpp/il2cpp_symbols.hpp"

namespace lighting {
struct LightKey {
    std::string path, name;
    int type = -1, ordinal = 0;
};

constexpr int LightMissing = -1, LightAmbiguous = -2;

// Reserve exact matches across the entire preset before using names. In
// particular a missing Left/Spot must never claim an exact Right/Spot match.
inline std::vector<int> MatchLightKeys(const std::vector<LightKey>& sources,
                                      const std::vector<LightKey>& destinations) {
    std::vector<int> result(sources.size(), LightMissing);
    std::vector<int> owners(destinations.size(), LightMissing);
    for (bool exact : {true, false}) {
        auto matches = [exact](const LightKey& a, const LightKey& b) {
            return a.type == b.type && a.name == b.name &&
                (!exact || (a.path == b.path && a.ordinal == b.ordinal));
        };
        // Keep the pass inputs fixed while judging uniqueness on both sides.
        const auto previous = result;
        const auto used = owners;
        for (size_t i = 0; i < sources.size(); ++i) {
            if (previous[i] != LightMissing) continue;
            int candidate = LightMissing;
            for (size_t j = 0; j < destinations.size(); ++j) {
                if (used[j] >= 0 || !matches(sources[i], destinations[j])) continue;
                if (candidate >= 0 || used[j] == LightAmbiguous) { candidate = LightAmbiguous; break; }
                candidate = static_cast<int>(j);
            }
            if (candidate >= 0) {
                for (size_t k = 0; k < sources.size(); ++k) {
                    if (k != i && previous[k] == LightMissing && matches(sources[i], sources[k])) {
                        candidate = LightAmbiguous;
                        break;
                    }
                }
            }
            result[i] = candidate;
            if (candidate >= 0) owners[candidate] = static_cast<int>(i);
            else if (candidate == LightAmbiguous) {
                for (size_t j = 0; j < destinations.size(); ++j)
                    if (used[j] < 0 && matches(sources[i], destinations[j])) owners[j] = LightAmbiguous;
            }
        }
    }
    return result;
}

enum class LightIntensityMode { Game, Fixed, Ratio };

struct IntensityLimits {
    float minimum = 0, maximum = 100;

    bool enabled() const { return minimum > 0 || maximum < 100; }

    float apply(float value) const {
        if (minimum > 0 && value < minimum) return minimum;
        if (maximum < 100 && value > maximum) return maximum;
        return value;
    }
};

struct LightEdit {
    bool colorOn = false;
    Color_t color{1, 1, 1, 1};
    LightIntensityMode mode = LightIntensityMode::Game;
    float intensity = 1, ratio = 1;
    IntensityLimits limits;
    bool directionOn = false, relative = false;
    float yaw = 0, pitch = 0, roll = 0;
    bool positionOn = false;
    Vector3_t position{};
    bool rangeOn = false;
    float range = 10;
    bool coneOn = false;
    float innerAngle = 0, outerAngle = 30;

    float effectiveIntensity(float original) const {
        if (mode == LightIntensityMode::Fixed) original = intensity;
        else if (mode == LightIntensityMode::Ratio) original *= ratio;
        return limits.apply(original);
    }
};

inline bool HasLightEdit(const LightEdit& edit) {
    return edit.colorOn || edit.mode != LightIntensityMode::Game || edit.limits.enabled() || edit.directionOn ||
        edit.positionOn || edit.rangeOn || edit.coneOn;
}

inline void FillUnlockedLightFields(LightEdit& edit, const LightEdit& incoming) {
    if (!edit.colorOn && incoming.colorOn) {
        edit.colorOn = true;
        edit.color = incoming.color;
    }
    if (edit.mode == LightIntensityMode::Game && incoming.mode != LightIntensityMode::Game) {
        edit.mode = incoming.mode;
        edit.intensity = incoming.intensity;
        edit.ratio = incoming.ratio;
    }
    if (!edit.limits.enabled()) edit.limits = incoming.limits;
    if (!edit.directionOn && incoming.directionOn) {
        edit.directionOn = true;
        edit.relative = incoming.relative;
        edit.yaw = incoming.yaw;
        edit.pitch = incoming.pitch;
        edit.roll = incoming.roll;
    }
    if (!edit.positionOn && incoming.positionOn) {
        edit.positionOn = true;
        edit.position = incoming.position;
    }
    if (!edit.rangeOn && incoming.rangeOn) {
        edit.rangeOn = true;
        edit.range = incoming.range;
    }
    if (!edit.coneOn && incoming.coneOn) {
        edit.coneOn = true;
        edit.innerAngle = incoming.innerAngle;
        edit.outerAngle = incoming.outerAngle;
    }
}

// The sampled game values are retained separately from the editor settings.
struct LightRecord {
    LightKey key;
    LightEdit edit;
    Color_t color{};
    float intensity = 0, range = 0, innerAngle = 0, outerAngle = 0;
    Vector3_t position{}, euler{};
    bool enabled = true, main = false, owned = false, reserved = false, waiting = false;
    int id = 0;
    bool hierarchyActive = true;
};
using LightRow = LightRecord;
}
