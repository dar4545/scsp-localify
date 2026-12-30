#include <stdinclude.hpp>
#include "mvSession.hpp"
#include "imgui/imgui.h"
#include <atomic>
#include <format>
#include <mutex>
#include <set>

namespace mv_session {
namespace {
    using Obj = Il2CppObject*;
    std::atomic<uint64_t> generation{}, castGeneration{};
    std::atomic<Mode> mode{Mode::Other};
    std::atomic<bool> replacementsAllowed{false};
    std::mutex snapshot;
    std::string mvId = "Scene";
    std::string context;
    std::map<int, int> positions;
    struct Track {
        std::string name;
        std::vector<std::pair<double, double>> clips;
    };
    std::map<int, Track> tracks;
    std::map<int, std::set<int>> bindings;
    double directorTime = -1;
    std::map<std::string, std::set<double>, std::less<>> markers;
    void* sceneHandle = nullptr;
    Obj player = nullptr;

    Obj Invoke(MethodInfo* method, Obj object, void** args = nullptr) {
        if (!method) return nullptr;
        Obj exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, object, args, &exception);
        return exception ? nullptr : static_cast<Obj>(result);
    }

    Obj Get(Obj object, const char* name, void** args = nullptr) {
        return object ? Invoke(il2cpp_class_get_method_from_name(object->klass, name, args ? 1 : 0), object, args) : nullptr;
    }

    template<class T> T Value(Obj boxed, T fallback = {}) {
        return boxed ? *static_cast<T*>(il2cpp_object_unbox(boxed)) : fallback;
    }

    template<class T = Obj> T Field(Obj object, const char* name, T fallback = {}) {
        auto field = object ? il2cpp_class_get_field_from_name(object->klass, name) : nullptr;
        return field ? il2cpp_symbols::read_field<T>(object, field) : fallback;
    }

    std::string Text(Obj value) { return value ? static_cast<Il2CppString*>(value)->ToUtf8String() : ""; }
    int Id(Obj object) { return Value<int>(Get(object, "GetInstanceID")); }
    std::string_view Type(Obj o) { return o ? il2cpp_class_get_name(o->klass) : ""; }

    Obj FindActive(const char* library, const char* ns, const char* name) {
        static auto find = il2cpp_class_get_method_from_name(
            il2cpp_symbols::get_class("UnityEngine.CoreModule.dll", "UnityEngine", "Object"), "FindObjectsByType", 3);
        auto assembly = il2cpp_domain_assembly_open(il2cpp_domain_get(), library);
        auto klass = assembly ? il2cpp_class_from_name(il2cpp_assembly_get_image(assembly), ns, name) : nullptr;
        if (!klass) return nullptr;
        int active = 0, unsorted = 0;
        void* args[]{il2cpp_type_get_object(il2cpp_class_get_type(klass)), &active, &unsorted};
        auto objects = static_cast<Il2CppArray*>(Invoke(find, nullptr, args));
        for (size_t i = 0; objects && i < objects->max_length; ++i) {
            auto scene = *il2cpp_array_addr(objects, Obj, i);
            if (Value<bool>(Get(scene, "get_isActiveAndEnabled"))) return scene;
        }
        return nullptr;
    }

    Obj FindScene() {
        struct Scene { const char *assembly, *ns, *name; };
        static const Scene types[]{
            {"PRISM.Interactions.Photo.dll", "PRISM.Interactions", "DioramaModeView"},
            {"PRISM.Interactions.MV.dll", "PRISM.Interactions.MV", "MvScene"},
            {"PRISM.Legacy.dll", "PRISM", "LiveScene"}
        };
        for (auto& type : types)
            if (auto scene = FindActive(type.assembly, type.ns, type.name)) return scene;
        return nullptr;
    }

    void IndexBindings(Obj asset, Obj director, bool replaced) {
        bindings.clear();
        if (replaced) tracks.clear();
        int count = Value<int>(Get(asset, "get_outputTrackCount"));
        for (int i = 0; i < count; ++i) {
            void* index[]{&i};
            auto track = Get(asset, "GetOutputTrack", index);
            if (!track || Value<bool>(Get(track, "get_mutedInHierarchy"))) continue;
            void* key[]{track};
            auto target = Get(director, "GetGenericBinding", key);
            if (!target) continue;
            auto trackId = Id(track);
            if (!trackId) continue;
            auto [entry, inserted] = tracks.try_emplace(trackId);
            if (inserted) {
                auto& info = entry->second;
                info.name = Text(Get(track, "get_name"));
                auto clips = static_cast<Il2CppArray*>(Get(track, "get_clips"));
                for (size_t j = 0; clips && j < clips->max_length; ++j) {
                    auto clip = *il2cpp_array_addr(clips, Obj, j);
                    double start = Value<double>(Get(clip, "get_start"));
                    double end = Value<double>(Get(clip, "get_end"));
                    if (end > start) info.clips.emplace_back(start, end);
                }
            }
            bindings[Id(target)].insert(trackId);
            // A Transform rotation track and a Light track can drive the same scene object.
            if (Type(target) == "Transform")
                if (auto owner = Get(target, "get_gameObject")) bindings[Id(owner)].insert(trackId);
        }
    }

    void IndexMarkers(Obj controller) {
        markers.clear();
        auto list = Get(controller, "GetEffectMarkers");
        auto array = Field<Il2CppArray*>(list, "_items");
        int count = Field<int>(list, "_size");
        if (!array || count <= 0 || count > array->max_length) return;
        for (int i = 0; i < count; ++i) {
            auto marker = *il2cpp_array_addr(array, Obj, i);
            auto name = Text(Get(marker, "get_effectName"));
            auto time = Value<double>(Get(marker, "get_time"), -1);
            if (!name.empty() && time >= 0) markers[name].insert(time);
        }
    }

    std::map<int, int> Cast(Obj scene, bool modern, std::vector<int>& identities) {
        std::map<int, int> result;
        auto array = modern ? Get(scene, "get_Characters") : Get(Field(scene, "liveCharacterController"), "get_characters");
        if (!Type(array).ends_with("[]")) return result;
        std::set<int> duplicates;
        auto members = static_cast<Il2CppArray*>(array);
        for (size_t i = 0; i < members->max_length; ++i) {
            auto character = *il2cpp_array_addr(members, Obj, i);
            if (modern) {
                auto playing = Get(character, "get_PlayingCharacter");
                character = playing ? playing : Get(character, "get_Character");
            }
            int index = Field<int>(character, "CharacterIndex", -1);
            identities.push_back(Id(character));
            if (index >= 0 && !result.emplace(index, int(i + 1)).second) duplicates.insert(index);
        }
        for (auto index : duplicates) result.erase(index);
        return result;
    }
}

void Update(bool needed) {
    static uint64_t nextScan = 0;
    static int previousAsset = 0, previousCamera = -1, previousStage = 0, previousPattern = -1;
    if (!needed && !sceneHandle) { nextScan = 0; return; }
    auto scene = sceneHandle ? static_cast<Obj>(il2cpp_gchandle_get_target(sceneHandle)) : nullptr;
    auto now = GetTickCount64();
    bool refresh = !needed || now >= nextScan || (scene && !Value<bool>(Get(scene, "get_isActiveAndEnabled")));
    bool changed = false;
    if (refresh) {
        nextScan = now + 750;
        auto next = needed ? FindScene() : nullptr;
        if (next != scene) {
            if (sceneHandle) il2cpp_gchandle_free(sceneHandle);
            sceneHandle = next ? il2cpp_gchandle_new(next, false) : nullptr;
            scene = next;
            changed = true;
        }
    }
    const bool modern = Type(scene) == "MvScene";
    auto current = Mode::Other;
    Obj data = nullptr, director = nullptr, camera = nullptr;
    player = nullptr;
    if (Type(scene) == "DioramaModeView") current = Mode::PhotoStudio;
    else if (scene && Value<bool>(Get(scene, modern ? "get_IsInitializationCompleted" : "IsInitializeEnd"))) {
        data = Field(scene, "liveMVStartData");
        if (!data) data = Field(scene, "liveStartData");
        if (Type(data) == "LiveStartData") current = Mode::Gameplay;
        if (Type(data) == "RunwayEventStartData") current = Mode::Runway;
        if (Type(data) == "LiveMVStartData") {
            auto stage = Get(data, "get_MvStage");
            current = Value<bool>(Get(stage, "get_Is2D")) || !Value<bool>(Get(stage, "get_Is3D"), true)
                ? Mode::TwoD : Mode::MV;
        }
        if (current == Mode::MV || current == Mode::Runway) {
            director = modern ? Field(scene, "director") : Get(Field(scene, "_timelineController"), "get_myDirector");
            player = Field(scene, "effectPlayer");
            camera = Field(scene, modern ? "camerawork" : "cameraworkManager");
        }
    }
    auto asset = Get(director, "get_playableAsset");
    auto stage = Value<int>(Get(Get(data, "get_MvStage"), "get_Id"));
    if (current == Mode::PhotoStudio) {
        // A background can have its own director. It never owns the MV clock.
        stage = refresh ? Id(FindActive("PRISM.Interactions.Photo.dll", "PRISM.Interactions", "DioramaBackgroundBase"))
                        : previousStage;
    }
    auto assetId = Id(asset);
    auto cameraMode = modern ? Value<int>(Get(camera, "get_Mode"), -1)
                             : Field<int>(Get(camera, "get_CurrentPattern"), "Mode", -1);
    auto time = Value<double>(Get(director, "get_time"), -1);
    auto pattern = Value<int>(Get(camera, "get_PatternIndex"), -1);
    changed |= current != mode.load() || assetId != previousAsset || stage != previousStage;
    if (changed || refresh || previousCamera != cameraMode || pattern != previousPattern ||
        time < directorTime || time > directorTime + 0.5) {
        IndexBindings(asset, director, changed);
        if (changed || (markers.empty() && refresh))
            IndexMarkers(director ? Field(scene, modern ? "timelineController" : "_timelineController") : nullptr);
        static std::vector<int> castIds;
        std::vector<int> ids;
        auto cast = director ? Cast(scene, modern, ids) : std::map<int, int>{};
        std::lock_guard lock(snapshot);
        if (changed || cast != positions || ids != castIds) ++castGeneration;
        castIds = std::move(ids);
        positions = std::move(cast);
    }
    previousAsset = assetId;
    previousCamera = cameraMode;
    previousStage = stage;
    previousPattern = pattern;
    directorTime = time;
    if (changed) ++generation;
    mode = current;
    // A start-data object can outlive the playable during loading or teardown.
    replacementsAllowed = current == Mode::MV && stage != 0 && assetId != 0;

    static const char* modes[]{"Scene", "MV", "Runway", "Photo Studio", "Gameplay", "2D MV"};
    static const char* cameras[]{"Normal", "Focus", "Fixed"};
    std::string label = modes[static_cast<int>(current)];
    auto name = Text(Get(data, "get_SceneName"));
    if (!name.empty()) label += "  |  " + name;
    else if (stage && current != Mode::PhotoStudio) label += "  |  Stage " + std::to_string(stage);
    if (cameraMode >= 0 && cameraMode < 3) label += std::string("  |  ") + cameras[cameraMode];
    if (time >= 0) label += std::format("  |  {:.2f} s", time);
    std::lock_guard lock(snapshot);
    context = std::move(label);
    mvId = stage && current != Mode::PhotoStudio ? std::to_string(stage) : modes[static_cast<int>(current)];
}

uint64_t Generation() { return generation.load(); }
uint64_t CastGeneration() { return castGeneration.load(); }
Mode CurrentMode() { return mode.load(); }
bool CanCreateReplacements() { return replacementsAllowed.load(); }
std::string CurrentMvId() {
    std::lock_guard lock(snapshot);
    return mvId;
}
Il2CppObject* StageScene() {
    return CurrentMode() == Mode::MV && sceneHandle ? static_cast<Obj>(il2cpp_gchandle_get_target(sceneHandle)) : nullptr;
}
Il2CppObject* EffectPlayer() { return player; }
std::string EffectSource(std::string_view name) {
    if (name.ends_with("(Clone)")) name.remove_suffix(7);
    auto it = markers.find(name);
    if (it == markers.end()) return {};
    if (it->second.size() != 1) return std::format("Timeline / {} cues", it->second.size());
    return std::format("Timeline / {:.3f} s", *it->second.begin());
}
std::map<int, int> PersonalLightPositions() {
    std::lock_guard lock(snapshot);
    return positions;
}
void DrawContext() {
    std::lock_guard lock(snapshot);
    ImGui::TextDisabled("%s", context.c_str());
}
std::string SourceFor(void* unityObject) {
    if (bindings.empty() || !unityObject) return {};
    auto object = static_cast<Obj>(unityObject);
    std::set<std::string> names;
    for (auto target : {object, Get(object, "get_gameObject")}) {
        auto it = bindings.find(Id(target));
        if (!target || it == bindings.end()) continue;
        for (auto trackId : it->second) {
            const auto& track = tracks.at(trackId);
            bool active = std::ranges::any_of(track.clips, [](auto& span) {
                return span.first <= directorTime && directorTime < span.second;
            });
            if (!track.name.empty()) names.insert(track.name + (active ? " (in clip)" : ""));
        }
    }
    std::string result;
    for (auto& name : names) result += (result.empty() ? "" : ", ") + name;
    return result;
}
}
