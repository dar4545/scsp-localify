#include <stdinclude.hpp>
#include "lighting.hpp"
#include "postProcessing.hpp"
#include "lightPreset.hpp"
#include "mvSession.hpp"
#include "sessionSlots.hpp"
#include "imgui/imgui.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <map>
#include <mutex>
#include <optional>
#include <set>
#include <tuple>

// Every value is written where the game consumes it, after Timeline and all
// LateUpdates have run:
//  - Light components and plain component fields: in the game's own
//    beginCameraRendering callback, which URP fires before it culls lights.
//  - URP volume parameters: in the game's renderer feature, which runs after
//    URP has rebuilt the volume stack for the camera.
// Closing Lighting hides its controls. Overrides remain until released.
namespace lighting {
std::atomic<bool> enabled{false};

namespace {
    // ---------------------------------------------------------------- plumbing
    void (*freeName)(void*) = nullptr;
    std::atomic<DWORD> mainThread{ 0 };
    std::atomic<bool> ready{ false };
    std::atomic<bool> renderHookLive{ false };
    // GUI controls and their render-thread consumers share this lock. Unity may
    // re-enter a hook on the same main thread while we call a managed setter.
    std::recursive_mutex panelMutex;
    std::vector<std::function<void(Il2CppObject*)>> lightCommands;
    std::string lightingStatus;

    bool OnMainThread() { return GetCurrentThreadId() == mainThread.load(); }

    void* Class(const char* assemblyName, const char* ns, const char* name) {
        auto assembly = il2cpp_domain_assembly_open(il2cpp_domain_get(), assemblyName);
        auto image = assembly ? il2cpp_assembly_get_image(assembly) : nullptr;
        return image ? il2cpp_class_from_name(image, ns, name) : nullptr;
    }

    MethodInfo* Method(void* klass, const char* name, int argc) {
        return klass ? il2cpp_class_get_method_from_name(klass, name, argc) : nullptr;
    }

    FieldInfo* FieldOf(void* klass, const char* name) {
        auto field = klass ? il2cpp_class_get_field_from_name(klass, name) : nullptr;
        return field && !(field->type->attrs & 0x10) ? field : nullptr;  // instance fields only
    }

    Il2CppReflectionType* TypeObject(void* klass) {
        return klass ? il2cpp_type_get_object(il2cpp_class_get_type(klass)) : nullptr;
    }

    std::string TypeName(const Il2CppType* type) {
        auto name = type ? il2cpp_type_get_name(type) : nullptr;
        std::string result = name ? name : "";
        if (name && freeName) freeName(name);
        return result;
    }

    // Managed exceptions are swallowed: a failed read must never interrupt rendering.
    Il2CppObject* Call(MethodInfo* method, void* self, void** args = nullptr) {
        if (!method) return nullptr;
        Il2CppObject* exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, self, args, &exception);
        return exception ? nullptr : static_cast<Il2CppObject*>(result);
    }

    template <class T> bool Get(MethodInfo* method, void* self, T& out) {
        auto boxed = Call(method, self);
        if (!boxed) return false;
        out = *static_cast<T*>(il2cpp_object_unbox(boxed));
        return true;
    }

    template <class T> void Set(MethodInfo* method, void* self, T value) {
        void* args[1]{ &value };
        Call(method, self, args);
    }

    MethodInfo *findObjects, *opImplicit, *getName;
    MethodInfo *getType, *getColor, *setColor, *getIntensity, *setIntensity, *getEnabled;
    MethodInfo *getTransform, *getRotation, *setRotation, *getEuler, *cameraGetMain;
    MethodInfo *rsSun, *rsMode, *rsSky, *rsEquator, *rsGround, *rsIntensity;
    MethodInfo *vmInstance, *vmStack, *stackComponent, *updateShaderProperties;
    MethodInfo *getGameObject, *getComponents, *getSharedMaterials, *getShader, *getFloat, *setFloat;
    void* cameraClass = nullptr;
    void* renderFeatureClass = nullptr;
    FieldInfo* shadowSettingField = nullptr;
    FieldInfo* constraintDirtyField = nullptr;
    Il2CppReflectionType* shadowVolumeType = nullptr;

    bool Alive(Il2CppObject* object) {
        if (!object) return false;
        void* args[1]{ object };
        auto boxed = Call(opImplicit, nullptr, args);
        return boxed && *static_cast<bool*>(il2cpp_object_unbox(boxed));
    }

    std::string NameOf(Il2CppObject* object) {
        auto name = static_cast<Il2CppString*>(Call(getName, object));
        return name ? name->ToUtf8String() : "?";
    }

    // Objects of one component type, re-queried about once a second.
    struct Scan {
        Il2CppReflectionType* type = nullptr;
        void* handle = nullptr;
        std::vector<Il2CppObject*> alive;

        void Rescan() {
            if (!type) return;
            int inactive = 0, sort = 0;  // FindObjectsInactive.Exclude, FindObjectsSortMode.None
            void* args[3]{ type, &inactive, &sort };
            auto array = Call(findObjects, nullptr, args);
            if (!array) return;
            if (handle) il2cpp_gchandle_free(handle);
            handle = il2cpp_gchandle_new(array, false);
        }

        void Refresh() {
            alive.clear();
            auto array = handle ? il2cpp_gchandle_get_target(handle) : nullptr;
            if (!array) return;
            const auto count = il2cpp_array_length(array);
            for (uint32_t i = 0; i < count; ++i) {
                auto object = *il2cpp_array_addr(array, Il2CppObject*, i);
                if (Alive(object)) alive.push_back(object);
            }
        }
    };

    // ------------------------------------------------------- reflected fields
    enum class Kind { Unknown, Float, Bool, Int, Color, Vec2, Vec3, Vec4 };

    Kind KindOf(const std::string& type) {
        if (type == "System.Single") return Kind::Float;
        if (type == "System.Boolean") return Kind::Bool;
        if (type == "System.Int32") return Kind::Int;
        if (type == "UnityEngine.Color") return Kind::Color;
        if (type == "UnityEngine.Vector2") return Kind::Vec2;
        if (type == "UnityEngine.Vector3") return Kind::Vec3;
        if (type == "UnityEngine.Vector4") return Kind::Vec4;
        return Kind::Unknown;
    }

    int Count(Kind kind) {
        switch (kind) {
        case Kind::Float: case Kind::Bool: case Kind::Int: return 1;
        case Kind::Vec2: return 2;
        case Kind::Vec3: return 3;
        case Kind::Color: case Kind::Vec4: return 4;
        default: return 0;
        }
    }

    struct FieldWrite {
        void* handle = nullptr;
        std::array<float, 4> game{};
        std::array<float, 4> applied{};
        bool gameOverride = false;
    };

    struct Field {
        const char* name = "";
        FieldInfo* info = nullptr;
        bool param = false;            // a URP VolumeParameter; the value lives in ->m_Value
        FieldInfo* inner = nullptr;
        FieldInfo* innerState = nullptr;
        Kind kind = Kind::Unknown;
        char type[64]{};
        bool on = false;               // GUI thread
        float value[4]{};              // GUI thread
        float game[4]{};               // last value the game itself set
        std::map<Il2CppObject*, FieldWrite> writes;
    };

    struct Target {
        const char* label = "";
        std::vector<Field> fields;     // fixed once `ready` is set
        std::atomic<int> instances{ 0 };
        void (*after)(Il2CppObject*) = nullptr;
    };

    Target characterLighting, lightConstraint, shadowVolume, shadowSettings;

    void SetType(Field& field, const std::string& type) {
        strncpy_s(field.type, type.c_str(), _TRUNCATE);
        field.kind = KindOf(type);
    }

    void Bind(Target& target, const char* label, void* klass, std::initializer_list<const char*> names) {
        target.label = label;
        for (auto name : names) {
            Field field;
            field.name = name;
            field.info = FieldOf(klass, name);
            if (field.info) {
                SetType(field, TypeName(field.info->type));
                // Anything else stays read-only as "Unknown"; never dereference a guess.
                field.param = field.kind == Kind::Unknown && field.info->type->type == IL2CPP_TYPE_CLASS &&
                    strstr(field.type, "Parameter");
            }
            target.fields.push_back(field);
        }
    }

    Il2CppObject* ParamOf(Field& field, Il2CppObject* object) {
        auto param = *reinterpret_cast<Il2CppObject**>(reinterpret_cast<std::byte*>(object) + field.info->offset);
        if (param && !field.inner) {
            field.innerState = FieldOf(param->klass, "m_OverrideState");
            if (auto inner = FieldOf(param->klass, "m_Value")) {
                SetType(field, TypeName(inner->type));
                field.inner = inner;
            }
        }
        return param;
    }

    void Load(Kind kind, const void* slot, float* out) {
        if (kind == Kind::Bool) out[0] = *static_cast<const bool*>(slot);
        else if (kind == Kind::Int) out[0] = static_cast<float>(*static_cast<const int*>(slot));
        else memcpy(out, slot, sizeof(float) * Count(kind));
    }

    void Store(Kind kind, void* slot, const float* in) {
        if (kind == Kind::Bool) *static_cast<bool*>(slot) = in[0] != 0;
        else if (kind == Kind::Int) *static_cast<int*>(slot) = static_cast<int>(in[0]);
        else memcpy(slot, in, sizeof(float) * Count(kind));
    }

    // Capture each object's native value separately so release also works after
    // a scene or volume stack changes. Old managed storage stays rooted until restored.
    void ApplyFields(Target& target, Il2CppObject* const* objects, int count) {
        target.instances = count;
        bool touched = false;
        for (auto& field : target.fields) {
            if (!field.info) continue;
            auto valueAt = [&](Il2CppObject* storage) {
                return reinterpret_cast<std::byte*>(storage) + (field.param ? field.inner : field.info)->offset;
            };
            auto overrideAt = [&](Il2CppObject* storage) -> bool* {
                return field.param && field.innerState
                    ? reinterpret_cast<bool*>(reinterpret_cast<std::byte*>(storage) + field.innerState->offset) : nullptr;
            };
            std::set<Il2CppObject*> kept;
            for (int i = 0; i < count; ++i) {
                auto storage = field.param ? ParamOf(field, objects[i]) : objects[i];
                if (!storage || field.kind == Kind::Unknown || (field.param && !field.inner)) continue;
                auto value = valueAt(storage);
                auto flag = overrideAt(storage);
                std::array<float, 4> current{};
                Load(field.kind, value, current.data());
                if (field.on) {
                    auto [entry, created] = field.writes.try_emplace(storage);
                    auto& write = entry->second;
                    if (created) write.handle = il2cpp_gchandle_new(storage, false);
                    if (!write.handle) { field.writes.erase(entry); continue; }
                    if (created || current != write.applied || (flag && !*flag)) {
                        write.game = current;
                        write.gameOverride = flag && *flag;
                    }
                    if (!i) std::copy(write.game.begin(), write.game.end(), field.game);
                    Store(field.kind, value, field.value);
                    if (flag) *flag = true;
                    Load(field.kind, value, write.applied.data());
                    kept.insert(storage);
                    touched = true;
                }
                else if (!i) std::copy(current.begin(), current.end(), field.game);
            }
            for (auto it = field.writes.begin(); it != field.writes.end();) {
                if (kept.contains(it->first)) { ++it; continue; }
                const auto& write = it->second;
                auto storage = static_cast<Il2CppObject*>(il2cpp_gchandle_get_target(write.handle));
                if (storage) {
                    auto value = valueAt(storage);
                    auto flag = overrideAt(storage);
                    std::array<float, 4> current{};
                    Load(field.kind, value, current.data());
                    if (current == write.applied && (!flag || *flag)) {
                        Store(field.kind, value, write.game.data());
                        if (flag) *flag = write.gameOverride;
                        if (target.after && !field.param) {
                            if (count && std::find(objects, objects + count, storage) != objects + count) touched = true;
                            else if (Alive(storage)) target.after(storage);
                        }
                    }
                }
                il2cpp_gchandle_free(write.handle);
                it = field.writes.erase(it);
            }
        }
        if (touched && target.after)
            for (int i = 0; i < count; ++i) target.after(objects[i]);
    }

    // ------------------------------------------------------------------ lights
    template <class T> struct Prop {
        T game{}, readback{};
        bool wrote = false;
    };

    template <class T, class Override>
    void Drive(Prop<T>& prop, MethodInfo* get, MethodInfo* set, void* self, bool on, Override overrideValue) {
        if (!on && !prop.wrote) return;
        T current{};
        if (!Get(get, self, current)) return;
        const bool ours = prop.wrote && !memcmp(&current, &prop.readback, sizeof(T));
        if (!ours) prop.game = current;
        if (on) {
            const T desired = overrideValue(prop.game);
            if (!ours || memcmp(&current, &desired, sizeof(T))) {
                Set(set, self, desired);
                Get(get, self, prop.readback);
            }
            prop.wrote = true;
        }
        else {
            Set(set, self, prop.game);
            prop.wrote = false;
        }
    }

#include "lightingRuntime.inl"

    // --------------------------------------------------------- material shade
    // Face and body share one shader. Its per-material float _ShadeOn decides whether the
    // light direction (and self-shadow) picks the toon shade: body materials ship with 1,
    // face and most hair materials with 0, so those never go dark when backlit.
    // ponytail: our own writes are recognised by this exact value instead of tracking
    // material lifetimes; track them if the game ever stores fractions in _ShadeOn.
    constexpr float ShadeMarker = 0.999f;

    struct ShadeOverride {  // GUI thread writes, main thread reads
        bool face = false, hair = false;
    } shadeOverride;

    std::atomic<int> shadeFaceCount{ 0 }, shadeHairCount{ 0 };
    Scan characterScan;
    Il2CppReflectionType* rendererType = nullptr;
    int shadeOnId = 0;

    void ApplyShade() {
        if (!rendererType || !getGameObject || !getComponents || !getSharedMaterials || !getShader || !getFloat || !setFloat || !shadeOnId) return;
        characterScan.Rescan();
        characterScan.Refresh();
        std::unordered_map<Il2CppObject*, int> groups;  // shader -> 0 other, 1 face/skin, 2 hair
        std::unordered_set<Il2CppObject*> seen;
        int faces = 0, hairs = 0;
        for (auto character : characterScan.alive) {
            auto gameObject = Call(getGameObject, character);
            bool yes = true, no = false;
            // (type, useSearchTypeAsArrayReturnType, recursive, includeInactive, reverse, resultList)
            void* args[6]{ rendererType, &no, &yes, &no, &no, nullptr };
            auto renderers = gameObject ? Call(getComponents, gameObject, args) : nullptr;
            const auto rendererCount = renderers ? il2cpp_array_length(renderers) : 0;
            for (uint32_t r = 0; r < rendererCount; ++r) {
                auto renderer = *il2cpp_array_addr(renderers, Il2CppObject*, r);
                auto materials = renderer ? Call(getSharedMaterials, renderer) : nullptr;
                const auto materialCount = materials ? il2cpp_array_length(materials) : 0;
                for (uint32_t m = 0; m < materialCount; ++m) {
                    auto material = *il2cpp_array_addr(materials, Il2CppObject*, m);
                    if (!Alive(material) || !seen.insert(material).second) continue;
                    auto shader = Call(getShader, material);
                    if (!shader) continue;
                    auto group = groups.find(shader);
                    if (group == groups.end()) {
                        const auto name = NameOf(shader);
                        group = groups.emplace(shader, name == "Anim2D3D/CharacterOutline" ? 1 : name.rfind("Anim2D3D/Hair", 0) == 0 ? 2 : 0).first;
                    }
                    if (!group->second) continue;  // only these shaders declare _ShadeOn
                    void* id[1]{ &shadeOnId };
                    auto boxed = Call(getFloat, material, id);
                    if (!boxed) continue;
                    const float value = *static_cast<float*>(il2cpp_object_unbox(boxed));
                    if (value != 0 && value != ShadeMarker) continue;  // already on by the game's choice
                    const bool face = group->second == 1;
                    ++(face ? faces : hairs);
                    const bool want = face ? shadeOverride.face : shadeOverride.hair;
                    if (want == (value == ShadeMarker)) continue;
                    float next = want ? ShadeMarker : 0.0f;
                    void* set[2]{ &shadeOnId, &next };
                    Call(setFloat, material, set);
                }
            }
        }
        shadeFaceCount = faces;
        shadeHairCount = hairs;
    }

    uint64_t gameUpdate = 0;  // main thread, shared by all cameras rendered this frame
    bool HasFieldEdits(const Target& target) {
        return std::ranges::any_of(target.fields, [](const Field& field) { return field.on; });
    }

    void ApplyScene(Il2CppObject* camera) {
        std::lock_guard lock(panelMutex);
        const bool panelEnabled = enabled;
        const bool hasReservations = !reservedLights.empty();
        const bool watching = panelEnabled || hasReservations || HasLightEdit(pinnedDirectional) ||
            shadeOverride.face || shadeOverride.hair || HasFieldEdits(characterLighting) || HasFieldEdits(lightConstraint);

        static ULONGLONG lastScan = 0, lastReadOut = 0;
        static uint64_t lastLightUpdate = 0, lastGeneration = 0;
        static bool lastFace = false, lastHair = false, wasWatching = false, wasOpen = false;
        const auto now = GetTickCount64();
        const auto generation = mv_session::Generation();
        const bool newLightUpdate = lastLightUpdate != gameUpdate;
        const bool scan = watching && (!wasWatching || (panelEnabled && !wasOpen) ||
            (newLightUpdate && (generation != lastGeneration || now - lastScan >= 1000)));
        if (scan) {
            lastScan = now;
            lastGeneration = generation;
            characterLightingScan.Rescan();
            constraintScan.Rescan();
        }
        if (scan || (hasReservations && newLightUpdate)) {
            lastLightUpdate = gameUpdate;
            if (scan) {
                if (!RescanLights() && hasReservations && !mv_session::CanCreateReplacements())
                    MaintainReservations(false);
            }
            else RefreshReservedLights();
        }

        if (watching || wasWatching) {
            if (scan || shadeOverride.face != lastFace || shadeOverride.hair != lastHair) {
                lastFace = shadeOverride.face;
                lastHair = shadeOverride.hair;
                ApplyShade();
            }
            ApplyLights(camera);
            characterLightingScan.Refresh();
            ApplyFields(characterLighting, characterLightingScan.alive.data(), static_cast<int>(characterLightingScan.alive.size()));
            constraintScan.Refresh();
            ApplyFields(lightConstraint, constraintScan.alive.data(), static_cast<int>(constraintScan.alive.size()));
        }

        const bool hadCommands = !lightCommands.empty();
        if (hadCommands) {
            auto commands = std::move(lightCommands);
            lightCommands.clear();
            for (auto& command : commands) command(camera);
        }
        if (hadCommands) ApplyLights(camera);
        if (panelEnabled && (hadCommands || now - lastReadOut >= 250)) {
            lastReadOut = now;
            ReadOut();
        }
        wasWatching = watching;
        wasOpen = panelEnabled;
    }

    // ------------------------------------------------------------------- hooks
    std::atomic<uint64_t> renderCalls{ 0 };
    bool cameraArgument = false;
    void (*beginCameraOriginal)(void*, void*, void*, void*) = nullptr;

    // static RenderManager._onBeginCameraRendering(ScriptableRenderContext, Camera).
    // All four argument registers are forwarded untouched, so the exact layout is irrelevant.
    void BeginCamera(void* context, void* camera, void* a, void* b) {
        beginCameraOriginal(context, camera, a, b);
        if (!ready || !OnMainThread()) return;
        ++renderCalls;
        try { ApplyScene(cameraArgument ? static_cast<Il2CppObject*>(camera) : nullptr); }
        catch (...) {}
    }

    bool featureDirty = false;
    void (*addRenderPassesOriginal)(void*, void*, void*, void*) = nullptr;

    void ApplyFeature(Il2CppObject* feature) {
        std::lock_guard lock(panelMutex);
        const bool watching = enabled || HasFieldEdits(shadowSettings) || HasFieldEdits(shadowVolume);
        if (!watching && !featureDirty) return;

        Il2CppObject* settings = nullptr;
        if (shadowSettingField && feature && feature->klass == renderFeatureClass) {
            settings = *reinterpret_cast<Il2CppObject**>(reinterpret_cast<std::byte*>(feature) + shadowSettingField->offset);
        }
        ApplyFields(shadowSettings, &settings, settings ? 1 : 0);
        auto manager = Call(vmInstance, nullptr);
        auto stack = manager ? Call(vmStack, manager) : nullptr;
        void* args[1]{ shadowVolumeType };
        auto component = stack && shadowVolumeType ? Call(stackComponent, stack, args) : nullptr;
        ApplyFields(shadowVolume, &component, component ? 1 : 0);
        featureDirty = watching;
    }

    // PrismRenderFeature.AddRenderPasses(renderer, ref renderingData)
    void AddRenderPasses(void* self, void* a, void* b, void* c) {
        if (ready && OnMainThread()) {
            try { ApplyFeature(static_cast<Il2CppObject*>(self)); }
            catch (...) {}
        }
        addRenderPassesOriginal(self, a, b, c);
    }

    struct PersonalOverride {  // GUI thread writes, main thread reads
        bool on = false;
        float color[4]{ 1, 1, 1, 1 };
    } personalOverride;

    // These maps share panelMutex with the GUI. Shader indices are only shown
    // as editable positions when the session confirms their cast binding.
    std::map<int, Color_t> personal;
    std::map<int, Color_t> personalApplied;
    std::map<int, int> personalPositions;
    std::map<int, PersonalOverride> personalOverrides;  // one-based formation position
    uint64_t personalGeneration = 0;
    bool personalNeedsRefresh = false;
    MethodInfo* personalMethod = nullptr;
    void (*personalOriginal)(int, Color_t, void*) = nullptr;

    void RefreshPersonalPositions() {
        const auto generation = mv_session::CastGeneration();
        if (generation == personalGeneration) return;
        personalGeneration = generation;
        personalPositions = mv_session::PersonalLightPositions();
        personalNeedsRefresh = true;
    }

    const PersonalOverride* PersonalEdit(int index) {
        if (auto position = personalPositions.find(index); position != personalPositions.end()) {
            if (auto it = personalOverrides.find(position->second); it != personalOverrides.end() && it->second.on)
                return &it->second;
        }
        return personalOverride.on ? &personalOverride : nullptr;
    }

    Color_t PersonalColor(const PersonalOverride& edit) {
        return {edit.color[0], edit.color[1], edit.color[2], edit.color[3]};
    }

    // static CharacterShaderManager.SetPersonalLight(int index, Color color)
    void SetPersonalLight(int index, Color_t color, void* method) {
        if (ready && OnMainThread()) {
            std::lock_guard panelLock(panelMutex);
            RefreshPersonalPositions();
            personal[index] = color;
            if (const auto* edit = PersonalEdit(index)) {
                color = PersonalColor(*edit);
                personalApplied[index] = color;
            }
            else personalApplied.erase(index);
        }
        personalOriginal(index, color, method);
    }

    // The game may only set a slot when its value changes, so push toggles ourselves.
    void PushPersonal() {
        std::lock_guard panelLock(panelMutex);
        if (!personalOriginal) return;
        RefreshPersonalPositions();
        for (const auto& [index, game] : personal) {
            auto last = personalApplied.find(index);
            if (const auto* edit = PersonalEdit(index)) {
                const auto color = PersonalColor(*edit);
                if (!personalNeedsRefresh && last != personalApplied.end() && !memcmp(&color, &last->second, sizeof color)) continue;
                personalApplied[index] = color;
                personalOriginal(index, color, personalMethod);
            }
            else if (last != personalApplied.end()) {
                personalApplied.erase(last);
                personalOriginal(index, game, personalMethod);
            }
        }
        personalNeedsRefresh = false;
    }

    template <class T> bool Hook(const char* label, MethodInfo* method, T detour, T& original) {
        auto target = method ? reinterpret_cast<void*>(method->methodPointer) : nullptr;
        auto status = target ? MH_CreateHook(target, reinterpret_cast<void*>(detour), reinterpret_cast<void**>(&original))
            : MH_ERROR_FUNCTION_NOT_FOUND;
        if (status == MH_OK) {
            status = MH_EnableHook(target);
            if (status != MH_OK) MH_RemoveHook(target);
        }
        if (status != MH_OK) {
            original = nullptr;
            printf("[Lighting] %s hook unavailable: %s\n", label, MH_StatusToString(status));
        }
        return status == MH_OK;
    }

    bool IsParam(MethodInfo* method, uint32_t index, const char* typeName) {
        return !strcmp(il2cpp_symbols::il2cpp_method_get_param_type_name(method, index), typeName);
    }

    void Resolve() {
        freeName = reinterpret_cast<void (*)(void*)>(GetProcAddress(GetModuleHandleW(L"GameAssembly.dll"), "il2cpp_free"));
        const auto core = "UnityEngine.CoreModule.dll";
        const auto prism = "Prism.Rendering.Runtime.dll";
        const auto srp = "Unity.RenderPipelines.Core.Runtime.dll";

        auto objectClass = Class(core, "UnityEngine", "Object");
        findObjects = Method(objectClass, "FindObjectsByType", 3);  // (Type, FindObjectsInactive, FindObjectsSortMode)
        opImplicit = Method(objectClass, "op_Implicit", 1);
        getName = Method(objectClass, "get_name", 0);

        auto lightClass = Class(core, "UnityEngine", "Light");
        getType = Method(lightClass, "get_type", 0);
        getColor = Method(lightClass, "get_color", 0);
        setColor = Method(lightClass, "set_color", 1);
        getIntensity = Method(lightClass, "get_intensity", 0);
        setIntensity = Method(lightClass, "set_intensity", 1);
        getEnabled = Method(Class(core, "UnityEngine", "Behaviour"), "get_enabled", 0);
        getTransform = Method(Class(core, "UnityEngine", "Component"), "get_transform", 0);
        auto transformClass = Class(core, "UnityEngine", "Transform");
        getRotation = Method(transformClass, "get_rotation", 0);
        setRotation = Method(transformClass, "set_rotation", 1);
        getEuler = Method(transformClass, "get_eulerAngles", 0);
        cameraClass = Class(core, "UnityEngine", "Camera");
        cameraGetMain = Method(cameraClass, "get_main", 0);

        auto renderSettings = Class(core, "UnityEngine", "RenderSettings");
        rsSun = Method(renderSettings, "get_sun", 0);
        rsMode = Method(renderSettings, "get_ambientMode", 0);
        rsSky = Method(renderSettings, "get_ambientSkyColor", 0);
        rsEquator = Method(renderSettings, "get_ambientEquatorColor", 0);
        rsGround = Method(renderSettings, "get_ambientGroundColor", 0);
        rsIntensity = Method(renderSettings, "get_ambientIntensity", 0);

        auto volumeManager = Class(srp, "UnityEngine.Rendering", "VolumeManager");
        vmInstance = Method(volumeManager, "get_instance", 0);
        vmStack = Method(volumeManager, "get_stack", 0);
        stackComponent = Method(Class(srp, "UnityEngine.Rendering", "VolumeStack"), "GetComponent", 1);

        if (opImplicit && findObjects) lightScan.type = TypeObject(lightClass);

        getGameObject = Method(Class(core, "UnityEngine", "Component"), "get_gameObject", 0);
        getComponents = Method(Class(core, "UnityEngine", "GameObject"), "GetComponentsInternal", 6);
        auto rendererClass = Class(core, "UnityEngine", "Renderer");
        rendererType = TypeObject(rendererClass);
        getSharedMaterials = Method(rendererClass, "GetSharedMaterialArray", 0);
        auto materialClass = Class(core, "UnityEngine", "Material");
        getShader = Method(materialClass, "get_shader", 0);
        getFloat = Method(materialClass, "GetFloatImpl", 1);   // (int nameID)
        setFloat = Method(materialClass, "SetFloatImpl", 2);   // (int nameID, float value)
        void* shadeOnName[1]{ il2cpp_string_new("_ShadeOn") };
        if (auto id = Call(Method(Class(core, "UnityEngine", "Shader"), "PropertyToID", 1), nullptr, shadeOnName))
            shadeOnId = *static_cast<int*>(il2cpp_object_unbox(id));
        if (opImplicit && findObjects) characterScan.type = TypeObject(Class("PRISM.Legacy.dll", "PRISM", "Character"));

        auto characterLightingClass = Class(prism, "PRISM.Rendering", "CharacterLighting");
        updateShaderProperties = Method(characterLightingClass, "_updateShaderProperties", 0);
        Bind(characterLighting, "Character lighting (toon shade + rim)", characterLightingClass, {
            "_DiffuseBorder", "_DiffuseBlur", "_Monochrome",
            "_RimColor", "_RimLightDirection", "_RimIntensity", "_RimPower", "_RimWidth", "_RimSpread",
            "_RimBorder", "_RimBlur", "_RimFeather", "_RimDiffuseRate", "_RimAntiAlias",
            "_EnableDepthOffsetRimLight", "_EnableToonRimLight" });
        characterLighting.after = [](Il2CppObject* object) { Call(updateShaderProperties, object); };
        if (opImplicit && findObjects) characterLightingScan.type = TypeObject(characterLightingClass);

        auto constraintClass = Class("PRISM.Legacy.dll", "PRISM", "LightDirectionConstraint");
        Bind(lightConstraint, "Light direction constraint", constraintClass, { "offsetEuler" });
        constraintDirtyField = FieldOf(constraintClass, "isDirty");
        if (constraintDirtyField && TypeName(constraintDirtyField->type) != "System.Boolean") constraintDirtyField = nullptr;
        lightConstraint.after = [](Il2CppObject* object) {
            if (constraintDirtyField) *reinterpret_cast<bool*>(reinterpret_cast<std::byte*>(object) + constraintDirtyField->offset) = true;
        };
        if (opImplicit && findObjects) constraintScan.type = TypeObject(constraintClass);

        auto shadowVolumeClass = Class(prism, "PRISM.Rendering", "PrismShadowControlVolume");
        shadowVolumeType = TypeObject(shadowVolumeClass);
        Bind(shadowVolume, "Character self-shadow (scene volume)", shadowVolumeClass, {
            "enableCharSelfShadow", "useMainLightAsCastShadowDirection", "verticalShadowAngle", "horizontalShadowAngle",
            "shadowRange", "shadowMapSize", "depthBias", "normalBias", "additionalShadowDistance" });

        renderFeatureClass = Class(prism, "PRISM.Rendering", "PrismRenderFeature");
        shadowSettingField = FieldOf(renderFeatureClass, "SelfShadowSetting");
        if (shadowSettingField && shadowSettingField->type->type != IL2CPP_TYPE_CLASS) shadowSettingField = nullptr;
        Bind(shadowSettings, "Character self-shadow (renderer defaults)",
            shadowSettingField ? il2cpp_class_from_il2cpp_type(shadowSettingField->type) : nullptr, {
            "enableCharSelfShadow", "useMainLightAsCastShadowDirection", "verticalShadowAngle", "horizontalShadowAngle",
            "shadowRange", "shadowMapSize", "depthBias", "normalBias", "receiverDepthBias", "receiverNormalBias",
            "useNdotLFix", "useSoftShadow", "softShadowQuality", "useSoftShadowResharpen", "resharpenStregth" });
    }

    // --------------------------------------------------------------------- GUI
    const char* LightTypeName(int type) {
        static const char* names[]{ "Spot", "Directional", "Point", "Area", "Disc", "Pyramid", "Box", "Tube" };
        return type >= 0 && type < IM_ARRAYSIZE(names) ? names[type] : "?";
    }

    const char* AmbientModeName(int mode) {
        switch (mode) {
        case 0: return "Skybox";
        case 1: return "Trilight";
        case 3: return "Flat";
        case 4: return "Custom";
        default: return "?";
        }
    }

    void DrawField(Field& field) {
        ImGui::PushID(&field);
        if (field.kind == Kind::Unknown) {
            ImGui::TextDisabled("%s: %s", field.name, !field.info ? "not found in this game version"
                : field.param && !field.type[0] ? "no instance yet" : field.type);
            ImGui::PopID();
            return;
        }
        if (ImGui::Checkbox("##on", &field.on) && field.on) memcpy(field.value, field.game, sizeof field.value);
        ImGui::SameLine();
        float shown[4];
        memcpy(shown, field.game, sizeof shown);
        auto v = field.on ? field.value : shown;
        ImGui::BeginDisabled(!field.on);
        switch (field.kind) {
        case Kind::Float: ImGui::DragFloat(field.name, v, 0.01f, 0, 0, "%.3f"); break;
        case Kind::Bool: { bool b = v[0] != 0; if (ImGui::Checkbox(field.name, &b)) v[0] = b; break; }
        case Kind::Int: { int i = static_cast<int>(v[0]); if (ImGui::InputInt(field.name, &i)) v[0] = static_cast<float>(i); break; }
        case Kind::Color: ImGui::ColorEdit4(field.name, v, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR); break;
        case Kind::Vec2: ImGui::DragFloat2(field.name, v, 0.01f); break;
        case Kind::Vec3: ImGui::DragFloat3(field.name, v, 0.01f); break;
        default: ImGui::DragFloat4(field.name, v, 0.01f); break;
        }
        ImGui::EndDisabled();
        ImGui::PopID();
    }

    void DrawTarget(Target& target) {
        ImGui::PushID(&target);
        char header[96];
        snprintf(header, sizeof header, "%s  [%d]###header", target.label, target.instances.load());
        if (ImGui::CollapsingHeader(header)) {
            if (!target.instances) ImGui::TextDisabled("Not present in this scene.");
            for (auto& field : target.fields) DrawField(field);
        }
        ImGui::PopID();
    }

    // ------------------------------------------------------------- session slots
    Target* const lightingTargets[]{ &characterLighting, &shadowVolume, &shadowSettings, &lightConstraint };

    struct LightingSnapshot {
        std::vector<LightRecord> lights;
        LightEdit directional;
        std::string filter;
        ShadeOverride shading;
        // Fields are bound once at startup and remain at stable addresses.
        std::vector<std::pair<Field*, std::array<float, 4>>> fields;
        PersonalOverride personal;
        std::map<int, PersonalOverride> personalByPosition;
    };
    SessionSlots<LightingSnapshot> lightingSlots;

    LightingSnapshot CopyLighting() {
        LightingSnapshot preset;
        preset.lights = lightRows;
        for (auto& row : preset.lights) {
            row.enabled = row.enabled && row.hierarchyActive;
            auto& edit = row.edit;
            if (SharesDirectionalSettings(row.key, row.reserved))
                FillUnlockedLightFields(edit, pinnedDirectional);
            row.color = edit.colorOn ? edit.color : row.color;
            edit.color = row.color;
            edit.colorOn = true;
            if (edit.mode == LightIntensityMode::Fixed) row.intensity = edit.intensity;
            edit.intensity = row.intensity;
            if (edit.mode == LightIntensityMode::Game && !edit.limits.enabled()) edit.mode = LightIntensityMode::Fixed;

            row.position = edit.positionOn ? edit.position : row.position;
            edit.position = row.position;
            if (edit.directionOn) row.euler = {edit.pitch, edit.yaw, edit.roll};
            else {
                edit.pitch = row.euler.x;
                edit.yaw = row.euler.y;
                edit.roll = row.euler.z;
                edit.relative = false;
            }
            row.range = edit.rangeOn ? edit.range : row.range;
            edit.range = row.range;
            row.innerAngle = edit.coneOn ? edit.innerAngle : row.innerAngle;
            row.outerAngle = edit.coneOn ? edit.outerAngle : row.outerAngle;
            edit.innerAngle = row.innerAngle;
            edit.outerAngle = row.outerAngle;
            edit.directionOn = row.key.type == 0 || row.key.type == Directional;
            edit.positionOn = edit.rangeOn = row.key.type == 0 || row.key.type == 2;
            edit.coneOn = row.key.type == 0;
        }

        preset.directional = pinnedDirectional;
        preset.filter = directionalFilter;
        preset.shading = shadeOverride;
        for (auto target : lightingTargets) {
            for (auto& field : target->fields) {
                if (field.kind == Kind::Unknown || !(field.on || target->instances)) continue;
                std::array<float, 4> value;
                std::copy_n(field.on ? field.value : field.game, value.size(), value.begin());
                preset.fields.emplace_back(&field, value);
            }
        }

        RefreshPersonalPositions();
        preset.personal = personalOverride;
        for (const auto& [position, edit] : personalOverrides)
            if (edit.on) preset.personalByPosition.emplace(position, edit);
        for (const auto& [shaderIndex, position] : personalPositions) {
            if (auto edit = PersonalEdit(shaderIndex)) preset.personalByPosition.emplace(position, *edit);
            else if (auto sampled = personal.find(shaderIndex); sampled != personal.end()) {
                const auto color = sampled->second;
                preset.personalByPosition.emplace(position, PersonalOverride{true, {color.r, color.g, color.b, color.a}});
            }
        }
        return preset;
    }

    void PasteLighting(const LightingSnapshot& preset) {
        bool accepted;
        lightingStatus = PasteLights(preset.lights, &accepted);
        if (!accepted) return;

        if (!HasLightEdit(pinnedDirectional) && HasLightEdit(preset.directional)) {
            pinnedDirectional = preset.directional;
            directionalFilter = preset.filter;
            pinnedToReservations = true;
        }
        else if (pinnedToReservations && directionalFilter == preset.filter)
            FillUnlockedLightFields(pinnedDirectional, preset.directional);
        shadeOverride.face |= preset.shading.face;
        shadeOverride.hair |= preset.shading.hair;
        for (const auto& [field, value] : preset.fields) {
            if (field->on) continue;
            std::copy(value.begin(), value.end(), field->value);
            field->on = true;
        }
        if (!personalOverride.on) {
            personalOverride = preset.personal;
            for (const auto& [position, edit] : preset.personalByPosition) {
                auto& current = personalOverrides[position];
                if (!current.on) current = edit;
            }
        }
    }

    void DrawLightingSlots() {
        DrawSessionSlotsNote();
        if (ImGui::Button("Copy current lighting")) {
            lightingStatus = "Capturing lighting...";
            lightCommands.emplace_back([slot = lightingSlots.Selected()](Il2CppObject* camera) {
                if (!RescanLights()) { lightingStatus = "Could not scan the current lights."; return; }
                ApplyLights(camera);
                ReadOut();
                lightingSlots.Save(slot, CopyLighting());
                lightingStatus = "Saved to slot " + std::to_string(slot + 1) + ".";
            });
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Saves the listed lights and lighting settings for this game session.");
        ImGui::SameLine();
        lightingSlots.DrawSelector("##lighting-slots");
        ImGui::SameLine();
        const auto preset = lightingSlots.Current();
        ImGui::BeginDisabled(!preset);
        if (ImGui::Button("Paste lighting") && preset) {
            lightingStatus = "Applying lighting...";
            lightCommands.emplace_back([snapshot = *preset](Il2CppObject*) { PasteLighting(snapshot); });
        }
        ImGui::EndDisabled();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Fills unlocked settings and keeps existing locks. Missing lights use temporary replacements.");
    }

    void QueueLightEdit(int id, const LightEdit& edit) {
        for (auto& row : lightRows) {
            if (row.id != id) continue;
            lightCommands.emplace_back([row, edit](Il2CppObject*) { EditLight(row, edit); });
            row.edit = edit;
            break;
        }
    }

#include "lightEditorGui.inl"

    void UnlockAll() {
        pinnedToReservations = false;
        pinnedDirectional.colorOn = false;
        pinnedDirectional.mode = LightIntensityMode::Game;
        pinnedDirectional.limits = {};
        pinnedDirectional.directionOn = false;
        ClearLights();
        shadeOverride.face = shadeOverride.hair = false;
        for (auto target : lightingTargets)
            for (auto& field : target->fields) field.on = false;
        personalOverride.on = false;
        personalOverrides.clear();
    }
}

void Install() {
    const auto prism = "Prism.Rendering.Runtime.dll";
    auto beginCamera = Method(Class(prism, "PRISM.Rendering", "RenderManager"), "_onBeginCameraRendering", 2);
    if (Hook("render callback", beginCamera, BeginCamera, beginCameraOriginal))
        cameraArgument = (beginCamera->flags & 0x10) && IsParam(beginCamera, 1, "Camera");

    Hook("renderer feature", Method(Class(prism, "PRISM.Rendering", "PrismRenderFeature"), "AddRenderPasses", 2),
        AddRenderPasses, addRenderPassesOriginal);

    personalMethod = Method(Class(prism, "PRISM.Rendering", "CharacterShaderManager"), "SetPersonalLight", 2);
    const bool personalKnown = personalMethod && (personalMethod->flags & 0x10) && IsParam(personalMethod, 0, "Int32") &&
        (IsParam(personalMethod, 1, "Color") || IsParam(personalMethod, 1, "Vector4"));
    Hook("personal light", personalKnown ? personalMethod : nullptr, SetPersonalLight, personalOriginal);
}

bool WantsFrame() {
    if (enabled) return true;
    std::lock_guard lock(panelMutex);
    return !lightCommands.empty() || !reservedLights.empty() || HasLightEdit(pinnedDirectional) ||
        shadeOverride.face || shadeOverride.hair || std::ranges::any_of(lightingTargets,
            [](const Target* target) { return HasFieldEdits(*target); }) ||
        personalOverride.on || std::ranges::any_of(personalOverrides, [](const auto& item) { return item.second.on; });
}

void Update() {
    mainThread.store(GetCurrentThreadId());
    ++gameUpdate;
    if (!ready) {
        if (!enabled) return;
        Resolve();
        ready = true;
    }
    static uint64_t lastRenderCalls = 0;
    const auto calls = renderCalls.load();
    const bool live = calls != lastRenderCalls;
    lastRenderCalls = calls;
    renderHookLive = live;
    try {
        // Fallback when the render callback is missing or silent: Timeline may still overwrite us.
        if (!live) ApplyScene(nullptr);
        PushPersonal();
    }
    catch (...) {}
}

void DrawGui() {
    if (!enabled) return;
    if (!ImGui::Begin("Lighting")) { ImGui::End(); return; }
    mv_session::DrawContext();
    if (!ready) {
        ImGui::Text("Waiting for the game...");
        ImGui::End();
        return;
    }

    std::lock_guard panelLock(panelMutex);
    DrawLightingSlots();
    ImGui::SameLine();
    if (ImGui::Button("Unlock all")) {
        lightCommands.emplace_back([](Il2CppObject*) {
            UnlockAll();
            lightingStatus = "Released overrides and removed temporary lights.";
        });
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Clears all overrides and reservations, restores game lights, and removes lights created by Paste.");
    if (!lightingStatus.empty()) ImGui::TextWrapped("%s", lightingStatus.c_str());
    if (!renderHookLive)
        ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Render callback inactive: light overrides may be overwritten by the game.");
    if (!addRenderPassesOriginal) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Self-shadow overrides unavailable in this game version.");

    if (ImGui::CollapsingHeader("Lights", ImGuiTreeNodeFlags_DefaultOpen)) DrawLightEditor(lightRows);

    if (ImGui::CollapsingHeader("Character shading", ImGuiTreeNodeFlags_DefaultOpen)) {
        char label[96];
        snprintf(label, sizeof label, "Face follows light direction  [%d]###shadeFace", shadeFaceCount.load());
        ImGui::Checkbox(label, &shadeOverride.face);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
            "Face and body use the same shader, but face materials ship with its light-direction\n"
            "term switched off (_ShadeOn = 0), so a face never takes the dark toon shade.\n"
            "This switches it on, as on the body. It also lets the face receive self-shadow.\n"
            "[n] = materials found that have it off.");
        snprintf(label, sizeof label, "Hair follows light direction  [%d]###shadeHair", shadeHairCount.load());
        ImGui::Checkbox(label, &shadeOverride.hair);
    }
    DrawTarget(characterLighting);
    DrawTarget(shadowVolume);
    DrawTarget(shadowSettings);
    DrawTarget(lightConstraint);

    DrawPersonalLight();

    if (ImGui::CollapsingHeader("Ambient (read-only)")) {
        const auto& amb = ambient;
        ImGui::Text("Mode %s, intensity %.3f, sun: %s", AmbientModeName(amb.mode), amb.intensity, amb.sun.c_str());
        ImGui::Text("Sky %.2f %.2f %.2f | Equator %.2f %.2f %.2f | Ground %.2f %.2f %.2f",
            amb.sky.r, amb.sky.g, amb.sky.b, amb.equator.r, amb.equator.g, amb.equator.b, amb.ground.r, amb.ground.g, amb.ground.b);
    }
    ImGui::End();
}
}
