#include <stdinclude.hpp>
#include "mvDepth.hpp"
#include <atomic>
#include <string_view>

namespace mv_depth {
bool enabled = true;
namespace {
    void* cameraDataClass = nullptr;
    MethodInfo *nameGetter = nullptr, *typeGetter = nullptr;
    FieldInfo* clearField = nullptr;
    void* (*rendererOriginal)(void*, const MethodInfo*) = nullptr;
    void (*freeTypeName)(void*) = nullptr;
    const Il2CppType* (*fieldType)(FieldInfo*) = nullptr;
    std::atomic<DWORD> mainThread = 0;
    void* mvController = nullptr;
    struct SavedClear { void* handle = nullptr; bool original = false; };
    // ponytail: only two named overlays are expected; allow a few replacement instances per MV.
    SavedClear savedClears[8]{};

    void Restore(SavedClear& saved) {
        if (!saved.handle) return;
        if (auto object = il2cpp_gchandle_get_target(saved.handle))
            il2cpp_field_set_value(object, clearField, &saved.original);
        il2cpp_gchandle_free(saved.handle);
        saved = {};
    }

    Il2CppObject* Read(MethodInfo* method, void* object) {
        Il2CppObject* exception = nullptr;
        auto value = static_cast<Il2CppObject*>(il2cpp_runtime_invoke(method, object, nullptr, &exception));
        return exception ? nullptr : value;
    }

    void Preserve(void* object) noexcept try {
        if (GetCurrentThreadId() != mainThread.load() || !mvController || !object ||
            static_cast<Il2CppObject*>(object)->klass != cameraDataClass) return;
        auto name = static_cast<Il2CppString*>(Read(nameGetter, object));
        auto type = Read(typeGetter, object);
        auto kind = type ? static_cast<int*>(il2cpp_object_unbox(type)) : nullptr;
        const auto text = name ? std::wstring_view(name->start_char, name->length) : std::wstring_view{};
        const bool selected = kind && *kind == 1 && (text == L"UICamera" || text == L"FadeCamera(Clone)");
        SavedClear* empty = nullptr;
        for (auto& saved : savedClears) {
            if (!saved.handle) { if (!empty) empty = &saved; continue; }
            if (il2cpp_gchandle_get_target(saved.handle) != object) continue;
            if (!selected) { Restore(saved); return; }
            bool clear = false;
            il2cpp_field_set_value(object, clearField, &clear);
            return;
        }
        if (!selected || !empty) return;
        bool original = false;
        il2cpp_field_get_value(object, clearField, &original);
        auto handle = il2cpp_gchandle_new(object, false);
        if (!handle) return; // Never mutate without retaining the restoration target.
        *empty = {handle, original};
        bool clear = false;
        il2cpp_field_set_value(object, clearField, &clear);
    } catch (...) { /* Observation failure must not interrupt rendering. */ }

    void* Renderer(void* object, const MethodInfo* method) {
        Preserve(object);
        return rendererOriginal(object, method);
    }

    bool Matches(const Il2CppType* type, const char* expected) {
        if (!type) return false;
        auto name = il2cpp_type_get_name(type);
        const bool match = name && std::strcmp(name, expected) == 0;
        if (name) freeTypeName(name);
        return match;
    }

    void* Class(const char* assemblyName, const char* ns, const char* name) {
        auto assembly = il2cpp_domain_assembly_open(il2cpp_domain_get(), assemblyName);
        auto image = assembly ? il2cpp_assembly_get_image(assembly) : nullptr;
        return image ? il2cpp_class_from_name(image, ns, name) : nullptr;
    }

    MethodInfo* Getter(void* klass, const char* name, const char* result) {
        auto method = klass ? il2cpp_class_get_method_from_name(klass, name, 0) : nullptr;
        return method && method->methodPointer && !(method->flags & 0x10) &&
            il2cpp_method_get_param_count(method) == 0 &&
            Matches(il2cpp_method_get_return_type(method), result) ? method : nullptr;
    }
}

void Update(void* controller) {
    mainThread.store(GetCurrentThreadId());
    if (!enabled) controller = nullptr;
    if (controller == mvController) return;
    for (auto& saved : savedClears) Restore(saved);
    mvController = controller;
}

void Install() {
    if (!enabled) return;
    const auto assembly = GetModuleHandleW(L"GameAssembly.dll");
    freeTypeName = reinterpret_cast<void (*)(void*)>(GetProcAddress(assembly, "il2cpp_free"));
    fieldType = reinterpret_cast<const Il2CppType* (*)(FieldInfo*)>(GetProcAddress(assembly, "il2cpp_field_get_type"));
    if (!freeTypeName || !fieldType || !il2cpp_type_get_name || !il2cpp_field_get_value ||
        !il2cpp_field_set_value || !il2cpp_gchandle_new || !il2cpp_gchandle_get_target || !il2cpp_gchandle_free) {
        printf("[MVDepth] unavailable: required IL2CPP APIs\n");
        return;
    }
    cameraDataClass = Class("Unity.RenderPipelines.Universal.Runtime.dll", "UnityEngine.Rendering.Universal", "UniversalAdditionalCameraData");
    nameGetter = Getter(Class("UnityEngine.CoreModule.dll", "UnityEngine", "Object"), "get_name", "System.String");
    typeGetter = Getter(cameraDataClass, "get_renderType", "UnityEngine.Rendering.Universal.CameraRenderType");
    auto renderer = Getter(cameraDataClass, "get_scriptableRenderer", "UnityEngine.Rendering.Universal.ScriptableRenderer");
    clearField = cameraDataClass ? il2cpp_class_get_field_from_name(cameraDataClass, "m_ClearDepth") : nullptr;
    if (!nameGetter || !typeGetter || !renderer || !clearField || !Matches(fieldType(clearField), "System.Boolean")) {
        printf("[MVDepth] unavailable: expected URP camera metadata\n");
        return;
    }
    // Only intercept the renderer lookup. Simple RTHandle getters share native code
    // with unrelated value getters in this game and must never be detoured.
    auto target = reinterpret_cast<void*>(renderer->methodPointer);
    auto status = MH_CreateHook(target, reinterpret_cast<void*>(Renderer), reinterpret_cast<void**>(&rendererOriginal));
    if (status == MH_OK) {
        status = MH_EnableHook(target);
        if (status != MH_OK) MH_RemoveHook(target);
    }
    if (status != MH_OK) printf("[MVDepth] hook unavailable: %s\n", MH_StatusToString(status));
}
}
