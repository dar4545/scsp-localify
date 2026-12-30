#include <stdinclude.hpp>
#include "stageVisibility.hpp"
#include "mvSession.hpp"
#include <algorithm>
#include <optional>
#include <string_view>

namespace stage_visibility {
std::atomic<bool> enabled{false};

namespace {
    using Object = Il2CppObject*;
    using SetActive = void (*)(void*, bool);

    struct Target {
        void* handle;
        void* native;
        bool forced = false;
    };

    SetActive setActiveOriginal = nullptr;
    FieldInfo* cachedPtr = nullptr;
    MethodInfo *setActive = nullptr, *activeSelf = nullptr, *sceneActive = nullptr;
    std::atomic<DWORD> gameThread{};
    std::vector<Target> targets;
    Object scene = nullptr;
    bool applying = false;

    MethodInfo* Method(void* klass, const char* name, int args = 0) {
        return klass ? il2cpp_class_get_method_from_name(klass, name, args) : nullptr;
    }

    Object Call(MethodInfo* method, Object self, void** args = nullptr) {
        if (!method || !self) return nullptr;
        Object exception = nullptr;
        auto result = static_cast<Object>(il2cpp_runtime_invoke(method, self, args, &exception));
        return exception ? nullptr : result;
    }

    Object Get(Object self, const char* name) {
        return self ? Call(Method(self->klass, name), self) : nullptr;
    }

    std::optional<bool> ReadFlag(MethodInfo* getter, Object self, void** args = nullptr) {
        auto boxed = Call(getter, self, args);
        auto value = boxed ? static_cast<bool*>(il2cpp_object_unbox(boxed)) : nullptr;
        return value ? std::optional(*value) : std::nullopt;
    }

    void* Native(Object object) {
        return object ? il2cpp_symbols::read_field<void*>(object, cachedPtr) : nullptr;
    }

    Object Retained(const Target& target) {
        auto object = static_cast<Object>(il2cpp_gchandle_get_target(target.handle));
        return Native(object) == target.native ? object : nullptr;
    }

    bool WriteActive(Object object, bool value) {
        applying = true;
        void* args[]{&value};
        Call(setActive, object, args);
        applying = false;
        return ReadFlag(activeSelf, object) == value;
    }

    void SetActiveHook(void* native, bool value) {
        if (GetCurrentThreadId() == gameThread.load(std::memory_order_relaxed) && !applying && scene) {
            for (auto& target : targets) {
                if (target.native != native || !Retained(target)) continue;
                const bool force = !value && enabled.load() && scene == mv_session::StageScene()
                    && ReadFlag(sceneActive, scene).value_or(false);
                target.forced = force;
                value |= force;
                break;
            }
        }
        setActiveOriginal(native, value);
    }

    // Track the actual playback substitution. The authored character and inactive
    // costume-model branches can coexist under the same slot.
    std::vector<Object> PlayingObjects(Object owner) {
        std::vector<Object> objects;
        const bool modern = std::string_view(il2cpp_class_get_name(owner->klass)) == "MvScene";
        auto field = modern ? nullptr : il2cpp_class_get_field_from_name(owner->klass, "liveCharacterController");
        auto controller = field ? il2cpp_symbols::read_field<Object>(owner, field) : nullptr;
        auto members = modern ? Get(owner, "get_Characters") : Get(controller, "get_characters");
        if (!members || !std::string_view(il2cpp_class_get_name(members->klass)).ends_with("[]")) return objects;
        auto array = static_cast<Il2CppArray*>(members);
        for (size_t i = 0; i < array->max_length; ++i) {
            auto slot = *il2cpp_array_addr(array, Object, i);
            auto actor = modern ? Get(slot, "get_PlayingCharacter") : slot;
            if (!Native(actor)) continue;
            auto root = Get(actor, "get_gameObject");
            if (!Native(root)) continue;
            objects.push_back(root);
            if (!modern) continue;

            // Include the locator only when it is the current actor's ancestor.
            auto locator = Get(slot, "get_Locator");
            auto transform = Get(actor, "get_transform");
            void* args[]{locator};
            if (Native(locator) && locator != transform &&
                ReadFlag(Method(transform ? transform->klass : nullptr, "IsChildOf", 1), transform, args).value_or(false)) {
                auto locatorObject = Get(locator, "get_gameObject");
                if (Native(locatorObject)) objects.push_back(locatorObject);
            }
        }
        return objects;
    }
}

void Install() {
    constexpr auto core = "UnityEngine.CoreModule.dll";
    auto objects = il2cpp_symbols::get_class(core, "UnityEngine", "Object");
    auto gameObject = il2cpp_symbols::get_class(core, "UnityEngine", "GameObject");
    auto behaviour = il2cpp_symbols::get_class(core, "UnityEngine", "Behaviour");
    cachedPtr = objects ? il2cpp_class_get_field_from_name(objects, "m_CachedPtr") : nullptr;
    sceneActive = Method(behaviour, "get_isActiveAndEnabled");
    setActive = Method(gameObject, "SetActive", 1);
    activeSelf = Method(gameObject, "get_activeSelf");
    auto injected = Method(gameObject, "SetActive_Injected", 2);
    if (!cachedPtr || !sceneActive || !setActive || !activeSelf || !injected || !il2cpp_resolve_icall) {
        printf("[StageVisibility] required Unity activation metadata unavailable.\n");
        return;
    }

    // The generated managed SetActive wrapper can be inlined by the IL2CPP
    // compiler, so intercept the underlying Unity call used by that wrapper.
    auto target = il2cpp_resolve_icall("UnityEngine.GameObject::SetActive_Injected(System.IntPtr,System.Boolean)");
    if (!target) target = il2cpp_resolve_icall("UnityEngine.GameObject::SetActive_Injected");
    auto status = target ? MH_CreateHook(target, reinterpret_cast<void*>(SetActiveHook),
        reinterpret_cast<void**>(&setActiveOriginal)) : MH_ERROR_FUNCTION_NOT_FOUND;
    if (status == MH_OK) {
        status = MH_EnableHook(target);
        if (status != MH_OK) {
            MH_RemoveHook(target);
            setActiveOriginal = nullptr;
        }
    }
    if (status != MH_OK) printf("[StageVisibility] activation hook unavailable: %s\n", MH_StatusToString(status));
}

void Update() {
    if (!setActiveOriginal) return;
    gameThread.store(GetCurrentThreadId(), std::memory_order_relaxed);
    auto owner = enabled.load() ? mv_session::StageScene() : nullptr;
    if (!Native(owner) || !ReadFlag(sceneActive, owner).value_or(false)) owner = nullptr;
    if (!owner && targets.empty()) {
        scene = nullptr;
        return;
    }

    auto playing = owner ? PlayingObjects(owner) : std::vector<Object>{};
    std::erase_if(targets, [&](const Target& target) {
        auto object = Retained(target);
        if (scene == owner && object && std::ranges::find(playing, object) != playing.end())
            return false;
        if (object && target.forced && ReadFlag(activeSelf, object).value_or(false)) WriteActive(object, false);
        il2cpp_gchandle_free(target.handle);
        return true;
    });
    scene = owner;
    for (auto object : playing) {
        auto native = Native(object);
        if (!native) continue;
        auto target = std::ranges::find(targets, native, &Target::native);
        if (target == targets.end()) {
            auto handle = il2cpp_gchandle_new(object, false);
            if (!handle) continue;
            target = targets.insert(targets.end(), {handle, native});
        }
        if (ReadFlag(activeSelf, object) == false) target->forced = WriteActive(object, true);
    }
}
}
