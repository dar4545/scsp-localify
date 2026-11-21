#include <stdinclude.hpp>
#include "lighting.hpp"
#include "imgui/imgui.h"
#include <algorithm>
#include <atomic>
#include <cfloat>
#include <cmath>
#include <mutex>

// Every value is written where the game consumes it, after Timeline and all
// LateUpdates have run:
//  - Light components and plain component fields: in the game's own
//    beginCameraRendering callback, which URP fires before it culls lights.
//  - URP volume parameters: in the game's renderer feature, which runs after
//    URP has rebuilt the volume stack for the camera.
// Nothing is touched until the panel is enabled once, and every overridden
// value is put back when its checkbox (or the panel) is switched off.
namespace lighting {
bool enabled = false;

namespace {
    // ---------------------------------------------------------------- plumbing
    void (*freeName)(void*) = nullptr;
    std::atomic<DWORD> mainThread{ 0 };
    std::atomic<bool> ready{ false };
    std::atomic<bool> renderHookLive{ false };
    std::mutex mtx;  // guards what the GUI thread copies: lightRows, personal, ambient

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
        float written[4]{};            // main thread: what we last stored
        bool wrote = false;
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

    void* Slot(Field& field, Il2CppObject* object) {
        if (!field.param) return reinterpret_cast<std::byte*>(object) + field.info->offset;
        auto param = ParamOf(field, object);
        return param && field.inner ? reinterpret_cast<std::byte*>(param) + field.inner->offset : nullptr;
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

    // The first instance is the reference for "what the game wants"; overrides go to all.
    void ApplyFields(Target& target, Il2CppObject* const* objects, int count) {
        target.instances = count;
        if (!count) return;
        bool touched = false;
        for (auto& field : target.fields) {
            if (!field.info) continue;
            auto first = Slot(field, objects[0]);
            if (!first || field.kind == Kind::Unknown) continue;
            float current[4]{};
            Load(field.kind, first, current);
            if (!(field.wrote && !memcmp(current, field.written, sizeof current)))
                memcpy(field.game, current, sizeof current);  // the game changed it since our write
            const bool on = enabled && field.on;
            if (!on && !field.wrote) continue;
            float out[4];
            memcpy(out, on ? field.value : field.game, sizeof out);
            for (int i = 0; i < count; ++i) {
                auto slot = Slot(field, objects[i]);
                if (!slot) continue;
                Store(field.kind, slot, out);
                // Marking it overridden makes URP reset it by itself once we stop writing,
                // which also covers a restore value that has gone stale.
                if (field.param && field.innerState)
                    *reinterpret_cast<bool*>(reinterpret_cast<std::byte*>(ParamOf(field, objects[i])) + field.innerState->offset) = true;
            }
            memset(field.written, 0, sizeof field.written);
            Load(field.kind, first, field.written);
            field.wrote = on;
            touched = true;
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

    struct LightState {
        Il2CppObject* light = nullptr;
        Il2CppObject* transform = nullptr;
        std::string name;
        int type = -1;
        Prop<Color_t> color;
        Prop<float> intensity;
        Prop<Quaternion_t> rotation;
    };

    struct LightRow {
        std::string name;
        int type = -1;
        bool enabled = false, matched = false, main = false;
        Color_t color{};
        float intensity = 0;
        Vector3_t euler{};
    };

    struct Ambient {
        int mode = -1;
        Color_t sky{}, equator{}, ground{};
        float intensity = 0;
        std::string sun = "(none)";
    };

    struct LightOverride {  // GUI thread writes, main thread reads
        char filter[64]{};
        bool colorOn = false;
        float color[3]{ 1, 1, 1 };
        bool intensityOn = false;
        float intensity = 1;
        bool intensityRatioOn = false;
        float intensityRatio = 1;
        bool directionOn = false;
        float yaw = 0, pitch = 30;
        bool relative = true;
    } lightOverride;

    constexpr int Directional = 1;  // UnityEngine.LightType.Directional, read from this build's metadata
    Scan lightScan, characterLightingScan, constraintScan;
    std::vector<LightState> lights;  // main thread
    std::vector<LightRow> lightRows; // mtx
    Ambient ambient;                 // mtx

    Quaternion_t Mul(const Quaternion_t& a, const Quaternion_t& b) {
        return {
            a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
            a.w * b.y + a.y * b.w + a.z * b.x - a.x * b.z,
            a.w * b.z + a.z * b.w + a.x * b.y - a.y * b.x,
            a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z,
        };
    }

    // Same as Unity's Quaternion.Euler(pitch, yaw, 0).
    Quaternion_t FromYawPitch(float yawDegrees, float pitchDegrees) {
        const float halfRadians = 3.14159265f / 360.0f;
        const float sy = sinf(yawDegrees * halfRadians), cy = cosf(yawDegrees * halfRadians);
        const float sx = sinf(pitchDegrees * halfRadians), cx = cosf(pitchDegrees * halfRadians);
        return { cy * sx, sy * cx, -sy * sx, cy * cx };
    }

    bool CameraRotation(Il2CppObject* camera, Quaternion_t& out) {
        if (!camera || camera->klass != cameraClass) camera = Call(cameraGetMain, nullptr);
        if (!Alive(camera)) return false;
        auto transform = Call(getTransform, camera);
        return transform && Get(getRotation, transform, out);
    }

    void RescanLights() {
        lightScan.Rescan();
        lightScan.Refresh();
        std::vector<LightState> next;
        for (auto object : lightScan.alive) {
            auto known = std::find_if(lights.begin(), lights.end(), [&](const LightState& state) { return state.light == object; });
            if (known != lights.end()) { next.push_back(*known); continue; }
            LightState state;
            state.light = object;
            state.transform = Call(getTransform, object);
            state.name = NameOf(object);
            Get(getType, object, state.type);
            if (state.transform) next.push_back(std::move(state));
        }
        lights = std::move(next);
    }

    bool Matches(const LightState& state) {
        return state.type == Directional && (!lightOverride.filter[0] || state.name.find(lightOverride.filter) != std::string::npos);
    }

    void ApplyLights(Il2CppObject* camera) {
        auto rotation = FromYawPitch(lightOverride.yaw, lightOverride.pitch);
        bool rotationKnown = true;
        if (lightOverride.directionOn && lightOverride.relative) {
            Quaternion_t cameraRotation{};
            rotationKnown = CameraRotation(camera, cameraRotation);
            if (rotationKnown) rotation = Mul(cameraRotation, rotation);
        }
        for (auto& state : lights) {
            if (!Alive(state.light)) continue;
            const bool match = enabled && Matches(state);
            const Color_t color{ lightOverride.color[0], lightOverride.color[1], lightOverride.color[2], state.color.game.a };
            Drive(state.color, getColor, setColor, state.light, match && lightOverride.colorOn,
                [&](const Color_t&) { return color; });
            Drive(state.intensity, getIntensity, setIntensity, state.light,
                match && (lightOverride.intensityOn || lightOverride.intensityRatioOn),
                [](float original) { return lightOverride.intensityRatioOn ? original * lightOverride.intensityRatio : lightOverride.intensity; });
            // Without a camera to be relative to, leave the previous frame's rotation alone.
            const bool direct = match && lightOverride.directionOn;
            if (!direct || rotationKnown) Drive(state.rotation, getRotation, setRotation, state.transform, direct,
                [&](const Quaternion_t&) { return rotation; });
        }
    }

    void ReadOut() {
        std::vector<LightRow> rows;
        auto sun = Call(rsSun, nullptr);
        int main = -1;
        float brightest = 0;
        for (auto& state : lights) {
            if (!Alive(state.light)) continue;
            LightRow row;
            row.name = state.name;
            row.type = state.type;
            row.matched = Matches(state);
            Get(getEnabled, state.light, row.enabled);
            // While overridden, show what the game asked for, not our own value.
            if (state.color.wrote) row.color = state.color.game; else Get(getColor, state.light, row.color);
            if (state.intensity.wrote) row.intensity = state.intensity.game; else Get(getIntensity, state.light, row.intensity);
            Get(getEuler, state.transform, row.euler);
            // URP: RenderSettings.sun if it is a directional light, else the most intense one.
            if (row.type == Directional && row.enabled) {
                if (state.light == sun) { main = static_cast<int>(rows.size()); brightest = FLT_MAX; }
                else if (row.intensity > brightest) { main = static_cast<int>(rows.size()); brightest = row.intensity; }
            }
            rows.push_back(std::move(row));
        }
        if (main >= 0) rows[main].main = true;

        Ambient next;
        Get(rsMode, nullptr, next.mode);
        Get(rsSky, nullptr, next.sky);
        Get(rsEquator, nullptr, next.equator);
        Get(rsGround, nullptr, next.ground);
        Get(rsIntensity, nullptr, next.intensity);
        if (Alive(sun)) next.sun = NameOf(sun);

        std::lock_guard lock(mtx);
        lightRows = std::move(rows);
        ambient = std::move(next);
    }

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
                    const bool want = enabled && (face ? shadeOverride.face : shadeOverride.hair);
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

    bool sceneDirty = false;

    void ApplyScene(Il2CppObject* camera) {
        if (enabled) sceneDirty = true;
        else if (!sceneDirty) return;  // nothing of ours left in the scene

        static ULONGLONG lastScan = 0, lastReadOut = 0;
        static bool lastFace = false, lastHair = false;
        const auto now = GetTickCount64();
        const bool scan = enabled && now - lastScan >= 1000;
        if (scan) {
            lastScan = now;
            RescanLights();
            characterLightingScan.Rescan();
            constraintScan.Rescan();
        }
        // New characters are picked up by the scan; a toggle or the restore pass acts at once.
        if (scan || !enabled || shadeOverride.face != lastFace || shadeOverride.hair != lastHair) {
            lastFace = shadeOverride.face;
            lastHair = shadeOverride.hair;
            ApplyShade();
        }
        ApplyLights(camera);
        characterLightingScan.Refresh();
        ApplyFields(characterLighting, characterLightingScan.alive.data(), static_cast<int>(characterLightingScan.alive.size()));
        constraintScan.Refresh();
        ApplyFields(lightConstraint, constraintScan.alive.data(), static_cast<int>(constraintScan.alive.size()));
        if (enabled && now - lastReadOut >= 250) {
            lastReadOut = now;
            ReadOut();
        }
        if (!enabled) sceneDirty = false;  // this pass restored everything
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
        if (enabled) featureDirty = true;
        else if (!featureDirty) return;

        if (shadowSettingField && feature && feature->klass == renderFeatureClass) {
            auto settings = *reinterpret_cast<Il2CppObject**>(reinterpret_cast<std::byte*>(feature) + shadowSettingField->offset);
            ApplyFields(shadowSettings, &settings, settings ? 1 : 0);
        }
        auto manager = Call(vmInstance, nullptr);
        auto stack = manager ? Call(vmStack, manager) : nullptr;
        void* args[1]{ shadowVolumeType };
        auto component = stack && shadowVolumeType ? Call(stackComponent, stack, args) : nullptr;
        ApplyFields(shadowVolume, &component, component ? 1 : 0);
        if (!enabled) featureDirty = false;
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

    std::map<int, Color_t> personal;  // mtx; the game's own colour per character slot
    MethodInfo* personalMethod = nullptr;
    void (*personalOriginal)(int, Color_t, void*) = nullptr;

    Color_t PersonalColor() {
        return { personalOverride.color[0], personalOverride.color[1], personalOverride.color[2], personalOverride.color[3] };
    }

    // static CharacterShaderManager.SetPersonalLight(int index, Color color)
    void SetPersonalLight(int index, Color_t color, void* method) {
        if (ready && OnMainThread()) {
            {
                std::lock_guard lock(mtx);
                personal[index] = color;
            }
            if (enabled && personalOverride.on) color = PersonalColor();
        }
        personalOriginal(index, color, method);
    }

    // The game may only set a slot when its value changes, so push toggles ourselves.
    void PushPersonal() {
        if (!personalOriginal) return;
        static bool lastOn = false;
        static Color_t lastColor{};
        const bool on = enabled && personalOverride.on;
        const auto color = PersonalColor();
        if (on == lastOn && (!on || !memcmp(&color, &lastColor, sizeof color))) return;
        lastOn = on;
        lastColor = color;
        std::vector<std::pair<int, Color_t>> slots;
        {
            std::lock_guard lock(mtx);
            slots.assign(personal.begin(), personal.end());
        }
        for (auto& [index, game] : slots) personalOriginal(index, on ? color : game, personalMethod);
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

    // ------------------------------------------------------------ copy / paste
    using Json = rapidjson::Value;
    using Allocator = rapidjson::Document::AllocatorType;

    struct NamedTarget { const char* key; Target* target; };
    const NamedTarget namedTargets[]{
        { "characterLighting", &characterLighting }, { "shadowVolume", &shadowVolume },
        { "shadowSettings", &shadowSettings }, { "lightConstraint", &lightConstraint } };

    Json Numbers(const float* v, int count, Allocator& a) {
        Json array(rapidjson::kArrayType);
        for (int i = 0; i < count; ++i) array.PushBack(std::isfinite(v[i]) ? v[i] : 0.0f, a);  // JSON has no NaN/Inf
        return array;
    }

    float Wrap180(float degrees) { return degrees > 180.0f ? degrees - 360.0f : degrees; }

    // What is in effect this frame: the override where one is on, else the game's own value.
    // ponytail: the panel has one light override and one personal colour, so an unlocked scene
    // is captured from its main light and its first character slot; go per light / per slot
    // if scenes with differing ones need to round-trip exactly.
    std::string CopyLighting(const std::vector<LightRow>& rows, const std::map<int, Color_t>& slots) {
        rapidjson::Document doc(rapidjson::kObjectType);
        auto& a = doc.GetAllocator();
        doc.AddMember("scspLighting", 1, a);

        auto main = std::find_if(rows.begin(), rows.end(), [](const LightRow& row) { return row.main; });
        const bool hasMain = main != rows.end();
        Json lightsJson(rapidjson::kObjectType);
        lightsJson.AddMember("filter", Json(lightOverride.filter, a), a);
        if (lightOverride.colorOn) lightsJson.AddMember("color", Numbers(lightOverride.color, 3, a), a);
        else if (hasMain) lightsJson.AddMember("color", Numbers(&main->color.r, 3, a), a);
        if (lightOverride.intensityRatioOn) lightsJson.AddMember("intensityRatio", Numbers(&lightOverride.intensityRatio, 1, a), a);
        else if (lightOverride.intensityOn) lightsJson.AddMember("intensity", Numbers(&lightOverride.intensity, 1, a), a);
        else if (hasMain) lightsJson.AddMember("intensity", Numbers(&main->intensity, 1, a), a);
        if (lightOverride.directionOn || hasMain) {
            // A light's world rotation is Euler(pitch, yaw, roll); roll does not matter for a directional light.
            const float yawPitch[2]{ lightOverride.directionOn ? lightOverride.yaw : Wrap180(main->euler.y),
                lightOverride.directionOn ? lightOverride.pitch : Wrap180(main->euler.x) };
            lightsJson.AddMember("yawPitch", Numbers(yawPitch, 2, a), a);
            lightsJson.AddMember("followCamera", lightOverride.directionOn && lightOverride.relative, a);
        }
        doc.AddMember("lights", lightsJson, a);

        Json shading(rapidjson::kObjectType);
        shading.AddMember("face", shadeOverride.face, a);
        shading.AddMember("hair", shadeOverride.hair, a);
        doc.AddMember("shading", shading, a);

        for (auto& named : namedTargets) {
            Json fields(rapidjson::kObjectType);
            for (auto& field : named.target->fields) {
                if (field.kind == Kind::Unknown || !(field.on || named.target->instances)) continue;
                fields.AddMember(rapidjson::StringRef(field.name), Numbers(field.on ? field.value : field.game, Count(field.kind), a), a);
            }
            doc.AddMember(rapidjson::StringRef(named.key), fields, a);
        }

        if (personalOverride.on) doc.AddMember("personalLight", Numbers(personalOverride.color, 4, a), a);
        else if (!slots.empty()) doc.AddMember("personalLight", Numbers(&slots.begin()->second.r, 4, a), a);

        rapidjson::StringBuffer buffer;
        rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
        doc.Accept(writer);
        return buffer.GetString();
    }

    const Json* Member(const Json& parent, const char* name, rapidjson::Type type) {
        auto member = parent.FindMember(name);
        return member != parent.MemberEnd() && member->value.GetType() == type ? &member->value : nullptr;
    }

    bool Floats(const Json& parent, const char* name, float* out, int count) {
        auto array = Member(parent, name, rapidjson::kArrayType);
        if (!array || static_cast<int>(array->Size()) < count) return false;
        for (int i = 0; i < count; ++i) if (!(*array)[i].IsNumber()) return false;
        for (int i = 0; i < count; ++i) out[i] = (*array)[i].GetFloat();
        return true;
    }

    // Locks every setting found in the text; returns how many, or -1 if it is not ours.
    int PasteLighting(const std::string& text) {
        rapidjson::Document doc;
        doc.Parse(text.c_str());
        if (doc.HasParseError() || !doc.IsObject() || !doc.HasMember("scspLighting")) return -1;
        int locked = 0;

        if (auto lightsJson = Member(doc, "lights", rapidjson::kObjectType)) {
            if (auto filter = Member(*lightsJson, "filter", rapidjson::kStringType))
                strncpy_s(lightOverride.filter, filter->GetString(), _TRUNCATE);
            if (Floats(*lightsJson, "color", lightOverride.color, 3)) { lightOverride.colorOn = true; ++locked; }
            float ratio;
            if (Floats(*lightsJson, "intensityRatio", &ratio, 1) && ratio >= 0 && ratio <= 1) {
                lightOverride.intensityRatio = ratio;
                lightOverride.intensityRatioOn = true;
                lightOverride.intensityOn = false;
                ++locked;
            }
            else if (Floats(*lightsJson, "intensity", &lightOverride.intensity, 1)) {
                lightOverride.intensityOn = true;
                lightOverride.intensityRatioOn = false;
                ++locked;
            }
            float yawPitch[2];
            if (Floats(*lightsJson, "yawPitch", yawPitch, 2)) {
                auto follow = lightsJson->FindMember("followCamera");
                lightOverride.relative = follow != lightsJson->MemberEnd() && follow->value.IsBool() && follow->value.GetBool();
                lightOverride.yaw = yawPitch[0];
                lightOverride.pitch = yawPitch[1];
                lightOverride.directionOn = true;
                ++locked;
            }
        }
        if (auto shading = Member(doc, "shading", rapidjson::kObjectType)) {
            auto face = shading->FindMember("face"), hair = shading->FindMember("hair");
            if (face != shading->MemberEnd() && face->value.IsBool()) { shadeOverride.face = face->value.GetBool(); ++locked; }
            if (hair != shading->MemberEnd() && hair->value.IsBool()) { shadeOverride.hair = hair->value.GetBool(); ++locked; }
        }
        for (auto& named : namedTargets) {
            auto fields = Member(doc, named.key, rapidjson::kObjectType);
            if (!fields) continue;
            for (auto& field : named.target->fields) {
                float value[4]{};
                if (field.kind == Kind::Unknown || !Floats(*fields, field.name, value, Count(field.kind))) continue;
                memcpy(field.value, value, sizeof field.value);
                field.on = true;
                ++locked;
            }
        }
        if (Floats(doc, "personalLight", personalOverride.color, 4)) { personalOverride.on = true; ++locked; }
        return locked;
    }

    void UnlockAll() {
        lightOverride.intensityRatioOn = false;
        lightOverride.colorOn = lightOverride.intensityOn = lightOverride.directionOn = false;
        shadeOverride.face = shadeOverride.hair = false;
        for (auto& named : namedTargets)
            for (auto& field : named.target->fields) field.on = false;
        personalOverride.on = false;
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

void Update() {
    mainThread.store(GetCurrentThreadId());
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
    if (!ready) {
        ImGui::Text("Waiting for the game...");
        ImGui::End();
        return;
    }

    std::vector<LightRow> rows;
    Ambient amb;
    std::map<int, Color_t> slots;
    {
        std::lock_guard lock(mtx);
        rows = lightRows;
        amb = ambient;
        slots = personal;
    }

    static std::string status;
    if (ImGui::Button("Copy current lighting")) {
        auto text = CopyLighting(rows, slots);
        status = WriteClipboard(text) ? "Copied." : "Failed to write clipboard.";
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(
        "Copies the lighting in effect right now as JSON: each setting's override where one is on,\n"
        "else the game's current value. Lights are taken from the (main) light and the personal\n"
        "light from the first slot. Ambient is read-only and not included.");
    ImGui::SameLine();
    if (ImGui::Button("Paste lighting")) {
        std::string text;
        const int locked = ReadClipboard(&text) ? PasteLighting(text) : -1;
        status = locked < 0 ? "Clipboard has no lighting settings." : "Pasted and locked " + std::to_string(locked) + " settings.";
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip(
        "Applies copied lighting and ticks the override of every setting it contains,\n"
        "so the game cannot change them until they are unlocked.");
    ImGui::SameLine();
    if (ImGui::Button("Unlock all")) {
        UnlockAll();
        status = "All overrides off.";
    }
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Unticks every override; the game's own values take over again.");
    if (!status.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", status.c_str());
    }
    if (!renderHookLive)
        ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Render callback inactive: light overrides may be overwritten by the game.");
    if (!addRenderPassesOriginal) ImGui::TextColored(ImVec4(1, 0.7f, 0.3f, 1), "Self-shadow overrides unavailable in this game version.");

    if (ImGui::CollapsingHeader("Lights", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (ImGui::BeginTable("lights", 5, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Name");
            ImGui::TableSetupColumn("Type");
            ImGui::TableSetupColumn("Color");
            ImGui::TableSetupColumn("Intensity");
            ImGui::TableSetupColumn("Rotation");
            ImGui::TableHeadersRow();
            for (size_t i = 0; i < rows.size(); ++i) {
                auto& row = rows[i];
                ImGui::PushID(static_cast<int>(i));
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                ImGui::Text("%s%s%s", row.matched ? "* " : "", row.name.c_str(), row.enabled ? "" : " (off)");
                ImGui::TableNextColumn();
                ImGui::Text("%s%s", LightTypeName(row.type), row.main ? " (main)" : "");
                ImGui::TableNextColumn();
                ImGui::ColorButton("##color", ImVec4(row.color.r, row.color.g, row.color.b, 1), ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
                ImGui::SameLine();
                ImGui::Text("%.2f %.2f %.2f", row.color.r, row.color.g, row.color.b);
                ImGui::TableNextColumn();
                ImGui::Text("%.3f", row.intensity);
                ImGui::TableNextColumn();
                ImGui::Text("%.0f, %.0f, %.0f", row.euler.x, row.euler.y, row.euler.z);
                ImGui::PopID();
            }
            ImGui::EndTable();
        }
        ImGui::TextDisabled("* = overrides below apply to it. (main) = the light URP uses as main light.");
        ImGui::InputText("Only lights named like", lightOverride.filter, IM_ARRAYSIZE(lightOverride.filter));
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Empty = every directional light.");
        ImGui::Checkbox("##colorOn", &lightOverride.colorOn);
        ImGui::SameLine();
        ImGui::ColorEdit3("Color", lightOverride.color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
        if (ImGui::Checkbox("##intensityOn", &lightOverride.intensityOn) && lightOverride.intensityOn)
            lightOverride.intensityRatioOn = false;
        ImGui::SameLine();
        ImGui::DragFloat("Intensity", &lightOverride.intensity, 0.01f, 0.0f, 8.0f);
        if (ImGui::Checkbox("##intensityRatioOn", &lightOverride.intensityRatioOn) && lightOverride.intensityRatioOn)
            lightOverride.intensityOn = false;
        ImGui::SameLine();
        ImGui::SliderFloat("Intensity Ratio", &lightOverride.intensityRatio, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Multiplies each matching light's in-game intensity as it changes.");
        ImGui::Checkbox("##directionOn", &lightOverride.directionOn);
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.5f);
        ImGui::SliderFloat("Yaw", &lightOverride.yaw, -180.0f, 180.0f, "%.0f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.5f);
        ImGui::SliderFloat("Pitch", &lightOverride.pitch, -90.0f, 90.0f, "%.0f");
        ImGui::Checkbox("Direction follows the camera", &lightOverride.relative);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(
            "On: yaw 0 / pitch 0 lights the characters from the camera, so they are never backlit.\n"
            "Off: yaw and pitch are world angles, as in the Rotation column.");
    }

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

    char header[64];
    snprintf(header, sizeof header, "Personal light  [%d]###personal", static_cast<int>(slots.size()));
    if (ImGui::CollapsingHeader(header)) {
        if (!personalOriginal) ImGui::TextDisabled("Unavailable in this game version.");
        for (auto& [index, color] : slots)
            ImGui::Text("slot %d: %.2f %.2f %.2f %.2f", index, color.r, color.g, color.b, color.a);
        ImGui::Checkbox("##personalOn", &personalOverride.on);
        ImGui::SameLine();
        ImGui::ColorEdit4("All characters", personalOverride.color, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
    }

    if (ImGui::CollapsingHeader("Ambient (read-only)")) {
        ImGui::Text("Mode %s, intensity %.3f, sun: %s", AmbientModeName(amb.mode), amb.intensity, amb.sun.c_str());
        ImGui::Text("Sky %.2f %.2f %.2f | Equator %.2f %.2f %.2f | Ground %.2f %.2f %.2f",
            amb.sky.r, amb.sky.g, amb.sky.b, amb.equator.r, amb.equator.g, amb.equator.b, amb.ground.r, amb.ground.g, amb.ground.b);
    }
    ImGui::End();
}
}
