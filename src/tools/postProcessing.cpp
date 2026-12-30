#include <stdinclude.hpp>
#include "postProcessing.hpp"
#include "lighting.hpp"
#include "mvSession.hpp"
#include "sessionSlots.hpp"
#include <algorithm>
#include <cmath>
#include <climits>
#include <format>
#include <map>
#include <mutex>

namespace post_processing {
std::atomic<bool> enabled = false;

namespace {
    struct Effect {
        Row row;
        bool nativeOn = false, publishedNativeOn = false;
        bool requiresUrpPass = false;
        std::string limitation;
        uint64_t seen = 0;
        std::map<std::string, ParameterValue> parameterEdits;
        std::map<std::string, ComponentEdit> componentEdits;
        bool waiting = false;
        std::optional<Row> substitute;
    };
    std::map<std::string, Effect> effects;
    std::mutex stateMutex;
    SessionSlots<std::vector<Row>> slots;
    enum class Action { None, Copy, Paste };
    Action requested = Action::None, sampling = Action::None;
    size_t copySlot = 0;
    std::vector<Row> pendingPaste;
    std::string slotStatus;
    uint64_t frame = 1;
    uint64_t urpPassFrame = 0;
    std::atomic<bool> hasEdits = false;
    void* baseCameraHandle = nullptr;
    thread_local void* targetCamera = nullptr;
    MethodInfo *mainCamera = nullptr, *isActive = nullptr;

    void RefreshEdits() {
        hasEdits = std::any_of(effects.begin(), effects.end(), [](const auto& item) {
            return item.second.row.locked;
        });
    }

    void Publish() {
        for (auto& [id, effect] : effects) {
            if (effect.substitute || (effect.waiting && effect.requiresUrpPass && !effect.row.components.empty())) {
                effect.row.limitation = mv_session::CanCreateReplacements() ? effect.limitation :
                    "Waiting for a matching source or a 3D MV.";
                continue;
            }
            const bool available = effect.seen == frame && (!effect.requiresUrpPass || urpPassFrame == frame);
            effect.publishedNativeOn = available && effect.nativeOn;
            if (!effect.row.locked) effect.row.on = effect.publishedNativeOn;
            if (effect.row.locked || effect.row.on)
                effect.row.limitation = available ? effect.limitation : "This effect is unavailable for the current camera.";
        }
    }

    std::string SourceKey(const Row& row) {
        if (row.type != "Profile") return row.type + "/" + (row.owner.empty() ? row.name : row.owner);
        // The panel appends a scene-specific volume ID to the profile name.
        return (row.id.starts_with("PPv2/") ? "PPv2/" : "URP/") + row.name.substr(0, row.name.rfind(" #"));
    }

    void PinComponent(Effect& effect, const std::string& id, const Component& member) {
        auto& edit = effect.componentEdits[id];
        edit.on = member.on;
        for (const auto& param : member.parameters) {
            edit.values[param.name] = param.value;
            if (!param.overridden) edit.disabledOverrides.insert(param.name);
        }
    }

    void PinProfile(Effect& effect) {
        for (const auto& param : effect.row.parameters) effect.parameterEdits[param.name] = param.value;
        for (const auto& member : effect.row.components) PinComponent(effect, member.id, member);
    }

    void Paste() {
        static uint64_t nextId = 0;
        std::map<std::string, std::vector<Effect*>> targets;
        std::map<std::string, int> counts;
        for (const auto& row : pendingPaste) ++counts[SourceKey(row)];
        for (auto& [id, effect] : effects) {
            if (effect.row.locked || (effect.seen == frame && (!effect.requiresUrpPass || urpPassFrame == frame) && !effect.row.readOnly))
                targets[SourceKey(effect.row)].push_back(&effect);
        }
        int applied = 0, created = 0, skipped = 0, partial = 0;
        for (auto& row : pendingPaste) {
            auto key = SourceKey(row);
            auto& candidates = targets[key];
            Effect* target = nullptr;
            for (auto* candidate : candidates)
                if (candidate->row.id == row.id) target = candidate;
            if (!target && candidates.size() == 1 && counts[key] == 1) target = candidates.front();
            if (target && target->row.locked) { ++skipped; continue; }
            // Two different scenes can both use a generic name such as "Volume Profile".
            if (target && row.type == "Profile" && std::ranges::none_of(row.components, [&](const Component& member) {
                return std::ranges::find(target->row.components, member.name, &Component::name) != target->row.components.end();
            })) target = nullptr;
            if (!target) {
                if (!candidates.empty() || !key.starts_with("URP/") ||
                    (mv_session::CanCreateReplacements() && urpPassFrame != frame)) {
                    ++skipped;
                    continue;
                }
                const auto removed = std::erase_if(row.components, [](const Component& member) {
                    return !member.runtimeClass || member.parameters.empty() ||
                        (member.partial && !std::ranges::any_of(member.parameters, &Parameter::overridden));
                });
                if (row.components.empty()) { ++skipped; continue; }
                if (removed || std::ranges::any_of(row.components, &Component::partial)) ++partial;
                row.id = "Pasted/" + std::to_string(++nextId);
                row.name = row.name.substr(0, row.name.rfind(" #")) + " #" + std::to_string(nextId) + " (pasted)";
                row.source = "Session slot / Private volume";
                row.locked = true;
                row.limitation.clear();
                for (auto& component : row.components) component.edited = false;
                auto& effect = effects[row.id];
                effect.requiresUrpPass = true;
                effect.substitute = row;
                effect.row = std::move(row);
                ++created;
                continue;
            }
            auto& effect = *target;
            effect.row.locked = true;
            effect.row.on = row.on;
            effect.parameterEdits.clear();
            effect.componentEdits.clear();
            for (const auto& param : row.parameters) effect.parameterEdits[param.name] = param.value;
            bool incomplete = false;
            for (const auto& member : row.components) {
                auto& members = effect.row.components;
                auto match = std::ranges::find(members, member.id, &Component::id);
                if (match == members.end() && std::ranges::count(members, member.name, &Component::name) == 1)
                    match = std::ranges::find(members, member.name, &Component::name);
                if (match == members.end() || match->name != member.name) { incomplete = true; continue; }
                PinComponent(effect, match->id, member);
                const auto id = match->id;
                *match = member;
                match->id = id;
                match->edited = true;
            }
            effect.row.parameters = row.parameters;
            if (incomplete) ++partial;
            ++applied;
        }
        pendingPaste.clear();
        slotStatus = std::format("Matched {}   {} {}   Partial {}   Skipped {}", applied,
            mv_session::CanCreateReplacements() ? "Created" : "Waiting", created, partial, skipped);
    }

    void UpdateSlots(bool changed) {
        if (changed && (sampling != Action::None || requested != Action::None)) {
            sampling = requested = Action::None;
            pendingPaste.clear();
            slotStatus = "Scene changed. Try again.";
        }
        if (sampling == Action::Copy) {
            std::vector<Row> rows;
            for (auto& [id, effect] : effects) {
                auto& row = effect.row;
                if ((row.on || row.locked) && !row.readOnly && (row.type != "Profile" || !row.components.empty()))
                    rows.push_back(row);
            }
            if (rows.empty()) slotStatus = "No effects to save.";
            else {
                slotStatus = std::format("Saved {} to slot {}.", rows.size(), copySlot + 1);
                slots.Save(copySlot, std::move(rows));
            }
        } else if (sampling == Action::Paste) Paste();
        sampling = std::exchange(requested, Action::None);
    }

    Il2CppObject* Read(MethodInfo* method, void* object) {
        if (!method) return nullptr;
        Il2CppObject* exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, object, nullptr, &exception);
        return exception ? nullptr : static_cast<Il2CppObject*>(result);
    }
}

void DrawEffectSlots() {
    std::lock_guard lock(stateMutex);
    DrawSessionSlotsNote();
    ImGui::BeginDisabled(requested != Action::None || sampling != Action::None);
    if (ImGui::Button("Copy current effects")) {
        requested = Action::Copy;
        copySlot = slots.Selected();
        slotStatus = "Capturing effects...";
    }
    ImGui::SameLine();
    slots.DrawSelector("##effect-slots");
    ImGui::SameLine();
    auto saved = slots.Current();
    ImGui::BeginDisabled(!saved);
    if (ImGui::Button("Paste effects") && saved) {
        pendingPaste = *saved;
        requested = Action::Paste;
        slotStatus = "Applying effects...";
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();
    if (!slotStatus.empty()) ImGui::TextDisabled("%s", slotStatus.c_str());
}

std::vector<Row> PastedProfiles() {
    if (!mv_session::CanCreateReplacements()) return {};
    std::lock_guard lock(stateMutex);
    std::vector<Row> rows;
    for (auto& [id, effect] : effects)
        if (effect.substitute || (effect.waiting && effect.requiresUrpPass && !effect.row.components.empty()))
            rows.push_back(effect.row);
    return rows;
}

void Install() {
    auto camera = il2cpp_symbols::get_class("UnityEngine.CoreModule.dll", "UnityEngine", "Camera");
    auto behaviour = il2cpp_symbols::get_class("UnityEngine.CoreModule.dll", "UnityEngine", "Behaviour");
    if (camera) mainCamera = il2cpp_class_get_method_from_name(camera, "get_main", 0);
    if (behaviour) isActive = il2cpp_class_get_method_from_name(behaviour, "get_isActiveAndEnabled", 0);
    InstallUrp();
    InstallLegacy();
}

void SetBaseCamera(void* camera) {
    if (baseCameraHandle && il2cpp_gchandle_get_target(baseCameraHandle) == camera) return;
    if (baseCameraHandle) il2cpp_gchandle_free(baseCameraHandle);
    baseCameraHandle = camera ? il2cpp_gchandle_new(camera, false) : nullptr;
}

bool WantsFrame() { return enabled || hasEdits; }

bool NeedsProfileBinding() { return hasEdits; }

void BindProfiles(const std::vector<Row>& sources, bool urp) {
    std::lock_guard lock(stateMutex);
    // Instance IDs only identify an owner during its lifetime. Prefer a surviving
    // owner, then a unique match on profile, volume name and component types.
    std::map<std::string, std::vector<const Row*>> byName;
    for (const auto& source : sources) byName[SourceKey(source)].push_back(&source);
    struct Claim { int rank = 0; std::string lockId; };
    std::map<std::string, Claim> claims;
    for (auto& [id, effect] : effects) {
        auto& row = effect.row;
        if (!row.locked || row.type != "Profile" || effect.requiresUrpPass != urp) continue;
        const Row* match = nullptr;
        int best = 0;
        for (const auto* source : byName[SourceKey(row)]) {
            bool compatible = std::ranges::all_of(row.components, [&](const auto& member) {
                return std::ranges::count(source->components, member.name, &Component::name) == 1;
            });
            if (!compatible) continue;
            int rank = source->id == id ? 3 : (!row.owner.empty() && source->owner == row.owner ? 2 : 1);
            if (rank > best) { match = source; best = rank; }
            else if (rank == best) match = nullptr;
        }
        effect.waiting = !match || match->id != id;
        if (match) {
            auto& claim = claims[match->id];
            if (best > claim.rank) claim = {best, id};
            else if (best == claim.rank) claim.lockId.clear();
        }
    }
    for (const auto& source : sources) {
        auto claim = claims.find(source.id);
        if (claim == claims.end()) continue;
        const auto& old = claim->second.lockId;
        if (old.empty()) continue;
        const bool existing = old == source.id;
        if (!existing) {
            if (effects.contains(source.id) && effects.at(source.id).row.locked) continue;
            auto node = effects.extract(old);
            if (node.empty()) continue;
            effects.erase(source.id);
            node.key() = source.id;
            effects.insert(std::move(node));
        }
        auto& effect = effects.at(source.id);
        auto& row = effect.row;
        if (effect.substitute) {
            PinProfile(effect);
            effect.substitute.reset();
        }
        if (!existing) {
            effect.seen = 0;
            effect.publishedNativeOn = false;
            row.id = source.id;
            row.name = source.name;
            row.source = source.owner;
        }
        effect.waiting = false;
        std::map<std::string, ComponentEdit> remapped;
        for (auto& member : row.components) {
            auto current = std::ranges::find(source.components, member.name, &Component::name);
            if (current == source.components.end() || current->id == member.id) continue;
            auto edit = effect.componentEdits.extract(member.id);
            member.id = current->id;
            if (edit) {
                edit.key() = member.id;
                remapped.insert(std::move(edit));
            }
        }
        effect.componentEdits.merge(remapped);
    }
}

void BeginFrame() {
    {
        std::lock_guard lock(stateMutex);
        static uint64_t session = 0;
        const bool changed = session != mv_session::Generation();
        if (changed) {
            std::erase_if(effects, [](const auto& entry) { return !entry.second.row.locked; });
            for (auto& [id, effect] : effects) {
                effect.waiting = true;
                effect.nativeOn = effect.publishedNativeOn = false;
                effect.seen = 0;
                effect.limitation.clear();
            }
            slotStatus.clear();
            session = mv_session::Generation();
        }
        Publish(); // Also expires rows when a camera or its post-processing pass stopped rendering.
        UpdateSlots(changed);
        std::erase_if(effects, [](const auto& item) {
            const auto& effect = item.second;
            return effect.seen < frame && !effect.row.locked;
        });
        RefreshEdits();
        ++frame;
    }
    CleanPastedProfiles();
    ResetLegacyProfiles();
    targetCamera = nullptr;
    if (!WantsFrame() && !lighting::enabled) return;
    auto base = baseCameraHandle ? il2cpp_gchandle_get_target(baseCameraHandle) : nullptr;
    auto active = base ? Read(isActive, base) : nullptr;
    targetCamera = active && *static_cast<bool*>(il2cpp_object_unbox(active)) ? base : Read(mainCamera, nullptr);
}

void* TargetCamera() { return targetCamera; }

bool IsTargetCamera(void* camera) {
    return camera && camera == targetCamera;
}

void FinishCamera() {
    std::lock_guard lock(stateMutex);
    Publish();
}

void ConfirmUrpPass() {
    std::lock_guard lock(stateMutex);
    urpPassFrame = frame;
}

std::optional<bool> ObserveScene(Row row, bool nativeOn, bool requiresUrpPass) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(row.id);
    if (hasEdits && !row.owner.empty() && (it == effects.end() || !it->second.row.locked)) {
        auto match = effects.end();
        for (auto candidate = effects.begin(); candidate != effects.end(); ++candidate) {
            const auto& other = candidate->second;
            if (!other.row.locked || other.row.type != row.type || other.row.owner != row.owner || other.seen == frame) continue;
            // Two volumes can have identical names and share the same profile.
            // Never move a live texture lock just because their blend order changed.
            if (row.category == "Texture" && !other.waiting) continue;
            if (match != effects.end()) { match = effects.end(); break; }
            match = candidate;
        }
        if (match != effects.end()) {
            auto node = effects.extract(match);
            effects.erase(row.id);
            node.key() = row.id;
            it = effects.insert(std::move(node)).position;
        }
    }
    if (it == effects.end()) {
        if (!nativeOn && !row.mvCue && !row.stageLighting) return {};
        it = effects.try_emplace(row.id).first;
    }
    auto& effect = it->second;
    row.locked = effect.row.locked;
    row.on = row.locked ? effect.row.on : nativeOn;
    if (row.locked && effect.row.stageLighting) row.stageLighting = true;
    if (row.locked && row.owner.empty()) row.owner = effect.row.owner;
    effect.requiresUrpPass = requiresUrpPass;
    effect.row = std::move(row);
    effect.waiting = false;
    effect.seen = frame;
    effect.nativeOn = nativeOn;
    effect.limitation.clear();
    if (effect.row.locked) return effect.row.on;
    return {};
}

void Report(const std::string& id, bool, const char* limitation) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end()) return;
    if (limitation || it->second.substitute || it->second.waiting) it->second.limitation = limitation ? limitation : "";
}

static Row DisplayRow(Row row) {
    row.name = EffectLabel(row.name);
    return row;
}

std::vector<Row> Rows() {
    std::lock_guard lock(stateMutex);
    std::vector<Row> result;
    for (const auto& [id, effect] : effects)
        if (effect.row.on || effect.row.locked || (effect.row.mvCue && effect.seen + 1 >= frame))
            result.push_back(DisplayRow(effect.row));
    return result;
}

std::vector<Row> StageLightRows() {
    std::lock_guard lock(stateMutex);
    std::vector<Row> result;
    for (const auto& [id, effect] : effects) {
        if (effect.row.stageLighting && (effect.row.locked || effect.seen + 1 >= frame))
            result.push_back(DisplayRow(effect.row));
    }
    std::ranges::sort(result, {}, &Row::name);
    return result;
}

void ToggleLock(const std::string& id) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end()) return;
    auto& effect = it->second;
    if (effect.substitute || effect.waiting) {
        effects.erase(it);
        RefreshEdits();
        return;
    }
    if (!effect.row.locked && ((!effect.row.on && !effect.row.mvCue && !effect.row.stageLighting) || effect.row.readOnly)) return;
    effect.row.locked = !effect.row.locked;
    effect.parameterEdits.clear();
    effect.componentEdits.clear();
    if (effect.row.locked) PinProfile(effect);
    else effect.row.on = effect.publishedNativeOn;
    RefreshEdits();
}

void SetOn(const std::string& id, bool on) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end()) return;
    auto& effect = it->second;
    if (effect.row.locked) effect.row.on = on;
}

std::optional<ProfileEdits> GetProfileEdits(const std::string& id) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end() || !it->second.row.locked || it->second.waiting) {
        // Keep the visible sample ready for a lock even if this is the last frame in the MV.
        if (enabled || sampling != Action::None) return ProfileEdits{};
        return {};
    }
    auto& effect = it->second;
    return ProfileEdits{effect.row.on, effect.parameterEdits, effect.componentEdits};
}

void ObserveProfile(Row row, bool active, bool requiresUrpPass) {
    std::lock_guard lock(stateMutex);
    if (!active && !effects.contains(row.id)) return;
    auto& effect = effects[row.id];
    if (effect.row.locked && (effect.waiting || (row.components.empty() && !effect.row.components.empty()))) return;
    effect.seen = frame;
    effect.nativeOn = active;
    effect.requiresUrpPass = requiresUrpPass;
    effect.limitation = row.limitation;
    row.locked = effect.row.locked;
    row.on = effect.row.on;
    if (row.locked) {
        if (!effect.row.owner.empty()) row.owner = effect.row.owner;
        for (auto& parameter : row.parameters) {
            auto edit = effect.parameterEdits.find(parameter.name);
            if (edit != effect.parameterEdits.end() && edit->second.index() == parameter.value.index())
                parameter.value = edit->second;
        }
        for (auto& component : row.components) {
            auto it = effect.componentEdits.find(component.id);
            if (it == effect.componentEdits.end()) continue;
            component.edited = true;
            if (it->second.on) component.on = *it->second.on;
            for (auto& parameter : component.parameters) {
                auto value = it->second.values.find(parameter.name);
                if (value != it->second.values.end() && value->second.index() == parameter.value.index()) {
                    parameter.value = value->second;
                    parameter.overridden = !it->second.disabledOverrides.contains(parameter.name);
                }
            }
        }
    }
    effect.row = std::move(row);
}

static bool UpdateValue(std::vector<Parameter>& parameters, const std::string& name, ParameterValue& value) {
    auto parameter = std::ranges::find(parameters, name, &Parameter::name);
    if (parameter == parameters.end() || parameter->value.index() != value.index()) return false;
    auto bound = [&](double number) {
        if (parameter->minimum) number = std::max<double>(number, *parameter->minimum);
        if (parameter->maximum) number = std::min<double>(number, *parameter->maximum);
        return number;
    };
    if (auto number = std::get_if<float>(&value)) {
        if (!std::isfinite(*number)) return false;
        *number = static_cast<float>(bound(*number));
    } else if (auto integer = std::get_if<int>(&value)) {
        *integer = static_cast<int>(std::clamp<double>(bound(*integer), INT_MIN, INT_MAX));
    } else {
        for (auto channel : std::get<std::array<float, 4>>(value)) if (!std::isfinite(channel)) return false;
    }
    parameter->value = value;
    return true;
}

void SetParameter(const std::string& id, const std::string& name, ParameterValue value) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it != effects.end() && it->second.row.locked && UpdateValue(it->second.row.parameters, name, value))
        it->second.parameterEdits[name] = value;
}

void SetComponentOn(const std::string& id, const std::string& component, bool on) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end() || !it->second.row.locked) return;
    auto& members = it->second.row.components;
    auto member = std::ranges::find(members, component, &Component::id);
    if (member == members.end()) return;
    member->on = on;
    member->edited = true;
    it->second.componentEdits[component].on = on;
}

void SetComponentParameter(const std::string& id, const std::string& component, const std::string& name, ParameterValue value) {
    std::lock_guard lock(stateMutex);
    auto it = effects.find(id);
    if (it == effects.end() || !it->second.row.locked) return;
    auto& members = it->second.row.components;
    auto member = std::ranges::find(members, component, &Component::id);
    if (member != members.end() && UpdateValue(member->parameters, name, value)) {
        auto& edit = it->second.componentEdits[component];
        edit.values[name] = value;
        edit.disabledOverrides.erase(name);
        member->edited = true;
        std::ranges::find(member->parameters, name, &Parameter::name)->overridden = true;
    }
}

void ResetComponent(const std::string& id, const std::string& component) {
    std::lock_guard lock(stateMutex);
    if (auto it = effects.find(id); it != effects.end()) {
        auto& effect = it->second;
        effect.componentEdits.erase(component);
        if (effect.substitute) {
            auto original = std::ranges::find(effect.substitute->components, component, &Component::id);
            if (original != effect.substitute->components.end())
                *std::ranges::find(effect.row.components, component, &Component::id) = *original;
        }
    }
}

void ResetVolume(const std::string& id) {
    std::lock_guard lock(stateMutex);
    if (auto it = effects.find(id); it != effects.end()) {
        it->second.parameterEdits.clear();
        if (it->second.substitute) it->second.row.parameters = it->second.substitute->parameters;
    }
}
}
