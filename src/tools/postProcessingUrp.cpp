#include <stdinclude.hpp>
#include "postProcessing.hpp"
#include "postProcessingParameters.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include "mvSession.hpp"
#include <string_view>

namespace post_processing {
namespace {
    constexpr auto Core = "UnityEngine.CoreModule.dll";
    constexpr auto Srp = "Unity.RenderPipelines.Core.Runtime.dll";
    constexpr auto Urp = "Unity.RenderPipelines.Universal.Runtime.dll";
    constexpr auto Rendering = "UnityEngine.Rendering";
    constexpr auto Universal = "UnityEngine.Rendering.Universal";

    using Obj = Il2CppObject*;
    using namespace il2cpp_symbols;
    MethodInfo *getVolumes, *profileRef, *volumeEnabled, *updatePriority, *anyOverrides;
    MethodInfo *instanceId, *getName, *cameraPostProcessing, *managerInstance, *managerStack;
    MethodInfo *volumeMask, *volumeTrigger, *transform, *updateStack, *createStack, *setStack, *destroyStack;
    MethodInfo *createInstance, *addMember, *destroyObject, *setHideFlags, *objectAlive, *overrideDataMethod;
    FieldInfo *volumeWeight, *volumePriority, *componentActive, *overrideState, *profileComponents;
    FieldInfo *componentParameters, *requiresReset, *requiresFullReset;
    void *effectInterface, *parameterClass, *profileClass;
    using CameraCallback = void (*)(void*, void*, const MethodInfo*);
    using RenderPass = void (*)(void*, void*, void*, const MethodInfo*);
    using RenderGraphPass = void (*)(void*, void*, void*, const void*, const void*, const void*, const void*,
        bool, bool, bool, const MethodInfo*);
    using OverrideDataFn = void (*)(void*, void*, Obj, float, const MethodInfo*);
    using ProfileGetter = Il2CppObject* (*)(void*, const MethodInfo*);
    using UpdateStack = void (*)(void*, void*, void*, int, const MethodInfo*);
    CameraCallback updateVolumeOriginal, endCameraOriginal;
    RenderPass renderOriginal;
    RenderGraphPass renderGraphOriginal;
    OverrideDataFn overrideOriginal;
    ProfileGetter getProfileOriginal;
    UpdateStack updateStackOriginal;

    void* Class(const char* assembly, const char* ns, const char* name) {
        auto source = il2cpp_domain_assembly_open(il2cpp_domain_get(), assembly);
        auto image = source ? il2cpp_assembly_get_image(source) : nullptr;
        return image ? il2cpp_class_from_name(image, ns, name) : nullptr;
    }

    MethodInfo* Method(void* klass, const char* name, int count) {
        return klass ? il2cpp_class_get_method_from_name(klass, name, count) : nullptr;
    }

    Il2CppObject* Call(MethodInfo* method, void* self, void** args = nullptr, bool* succeeded = nullptr) {
        if (!method) return nullptr;
        Il2CppObject* exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, self, args, &exception);
        if (succeeded) *succeeded = !exception;
        return exception ? nullptr : static_cast<Il2CppObject*>(result);
    }

    template<class T> T Read(MethodInfo* method, void* self = nullptr, void** args = nullptr) {
        auto result = Call(method, self, args);
        return result ? *static_cast<T*>(il2cpp_object_unbox(result)) : T{};
    }


    int Id(Obj o) { return Read<int>(instanceId, o); }
    std::string Name(Obj o) {
        auto name = static_cast<Il2CppString*>(Call(getName, o));
        return name ? name->ToUtf8String() : "";
    }

    template<class F> void ForEachMember(Obj list, F&& visit) {
        if (!list) return;
        int count = Read<int>(Method(list->klass, "get_Count", 0), list);
        auto item = Method(list->klass, "get_Item", 1);
        if (!item) return;
        for (int i = 0; i < count; ++i) {
            void* args[]{&i};
            if (auto parameter = Call(item, list, args)) visit(parameter);
        }
    }

    const ParameterFields& FieldsFor(void* klass) {
        static std::map<void*, ParameterFields> cache;
        auto [it, inserted] = cache.try_emplace(klass);
        if (inserted) it->second = DiscoverParameterFields(klass, parameterClass, "m_Value");
        return it->second;
    }

    Obj ParameterObject(const ParameterField& field, Obj object) {
        auto value = read_field<Obj>(object, field.field);
        return value && il2cpp_class_is_assignable_from(field.parameterClass, value->klass) ? value : nullptr;
    }

    struct PrivateProfile {
        void* handle = nullptr;
        std::map<std::string, Obj> members;
    };

    std::map<std::string, PrivateProfile> privateProfiles;

    bool Alive(Obj object) {
        void* args[]{object};
        return object && Read<bool>(objectAlive, nullptr, args);
    }

    void Destroy(Obj object) {
        if (!Alive(object)) return;
        void* args[]{object};
        Call(destroyObject, nullptr, args);
    }

    void Release(PrivateProfile& profile) {
        if (!profile.handle) return;
        for (const auto& [id, member] : profile.members) Destroy(member);
        Destroy(static_cast<Obj>(il2cpp_gchandle_get_target(profile.handle)));
        il2cpp_gchandle_free(profile.handle);
        profile = {};
    }

    void RetainUnityObject(Obj object) {
        // HideAndDontSave includes DontUnloadUnusedAsset. Release destroys these explicitly.
        int flags = 61;
        void* args[]{&flags};
        Call(setHideFlags, object, args);
    }

    void Create(const Row& row, PrivateProfile& profile) {
        if (!createInstance || !addMember || !destroyObject || !setHideFlags || !objectAlive || !profileClass) return;
        void* args[]{il2cpp_type_get_object(il2cpp_class_get_type(profileClass))};
        if (!args[0]) return;
        auto object = Call(createInstance, nullptr, args);
        if (!object) return;
        profile.handle = il2cpp_gchandle_new(object, false);
        if (!profile.handle) {
            Destroy(object);
            return;
        }
        RetainUnityObject(object);
        for (const auto& member : row.components) {
            if (!member.runtimeClass ||
                !il2cpp_class_is_assignable_from(effectInterface, member.runtimeClass)) continue;
            bool overridden = false;
            void* addArgs[]{il2cpp_type_get_object(il2cpp_class_get_type(member.runtimeClass)), &overridden};
            if (addArgs[0])
                if (auto copy = Call(addMember, object, addArgs)) {
                    RetainUnityObject(copy);
                    profile.members.emplace(member.id, copy);
                }
        }
    }

    float VolumeValue(const Row& row, std::string_view name, float fallback) {
        auto parameter = std::ranges::find(row.parameters, name, &Parameter::name);
        if (parameter == row.parameters.end()) return fallback;
        auto value = std::get_if<float>(&parameter->value);
        return value && std::isfinite(*value) ? *value : fallback;
    }

    struct PrivateBlend {
        Obj list;
        float weight, priority;
        std::string id;
        bool partial;
    };

    std::optional<PrivateBlend> Prepare(const Row& row) {
        const float weight = std::clamp(VolumeValue(row, "Weight", 1), 0.0f, 1.0f);
        if (!row.on || weight == 0) return {};
        auto [it, inserted] = privateProfiles.try_emplace(row.id);
        auto& profile = it->second;
        if (inserted) Create(row, profile);
        auto object = profile.handle ? static_cast<Obj>(il2cpp_gchandle_get_target(profile.handle)) : nullptr;
        if (!Alive(object) || profile.members.empty()) {
            Report(row.id, false, "This profile has no components that can be recreated.");
            return {};
        }

        bool partial = false, contributes = false;
        for (const auto& member : row.components) {
            auto found = profile.members.find(member.id);
            if (found == profile.members.end()) {
                partial |= member.on;
                continue;
            }
            auto copy = found->second;
            write_field(copy, componentActive, member.on);
            if (!member.on) continue;
            partial |= member.partial;
            for (const auto& field : FieldsFor(copy->klass).values) {
                auto wrapper = ParameterObject(field, copy);
                if (!wrapper) continue;
                auto param = std::ranges::find(member.parameters, field.field->name, &Parameter::name);
                const bool use = param != member.parameters.end() && param->overridden &&
                    param->value.index() == static_cast<size_t>(field.kind);
                write_field(wrapper, overrideState, use);
                if (use) {
                    WriteParameter(field, wrapper, param->value);
                    contributes = true;
                }
            }
        }
        if (!contributes && partial)
            Report(row.id, false, "The active components depend on settings or assets that could not be copied.");
        auto list = read_field<Obj>(object, profileComponents);
        if (!contributes || !list) return {};
        return PrivateBlend{list, weight, VolumeValue(row, "Priority", 0), row.id, partial};
    }

    struct Source {
        Obj volume, profile, components;
        float weight, priority;
        std::string id;
        std::optional<ProfileEdits> edits;
        bool changedPriority = false, changedWeight = false;
    };

    Row ProfileRow(const Source& source) {
        Row row{source.id, Name(source.profile) + " #" + std::to_string(Id(source.volume)), "Profile"};
        row.owner = Name(source.volume);
        return row;
    }

    template<class F> void ForEachEffect(Obj list, F&& visit) {
        static auto items = il2cpp_class_get_field_from_name(list->klass, "_items");
        static auto size = il2cpp_class_get_field_from_name(list->klass, "_size");
        if (!items || !size) return;
        auto array = read_field<Il2CppArray*>(list, items);
        int count = read_field<int>(list, size);
        if (!array || count <= 0 || static_cast<size_t>(count) > array->max_length) return;
        for (int i = 0; i < count; ++i) {
            auto object = *il2cpp_array_addr(array, Obj, i);
            if (object && il2cpp_class_is_assignable_from(effectInterface, object->klass)) visit(object);
        }
    }

    Component Identify(Obj object, std::string name) {
        Component member{std::to_string(Id(object)), std::move(name), read_field<bool>(object, componentActive)};
        member.runtimeClass = object->klass;
        return member;
    }

    struct Blend {
        std::vector<Source> sources;
        void* lastOwner = nullptr;
        std::vector<PrivateBlend> pasted;
        size_t nextPasted = 0;
        bool unknownPriority = false;
        ~Blend() {
            for (auto& source : sources) {
                if (source.changedWeight) write_field(source.volume, volumeWeight, source.weight);
                if (source.changedPriority) {
                    write_field(source.volume, volumePriority, source.priority);
                    Call(updatePriority, source.volume);
                }
            }
        }

        void Collect(void* manager, int mask) {
            const bool needsBinding = NeedsProfileBinding();
            std::vector<Row> candidates;
            void* args[]{&mask};
            auto volumes = static_cast<Il2CppArray*>(Call(getVolumes, manager, args));
            for (size_t i = 0; volumes && i < volumes->max_length; ++i) {
                auto volume = *il2cpp_array_addr(volumes, Obj, i);
                if (!volume || !Read<bool>(volumeEnabled, volume)) continue;
                auto profile = Call(profileRef, volume);
                if (!profile) continue;
                auto components = read_field<Obj>(profile, profileComponents);
                if (!components) continue;
                auto id = "URP/" + std::to_string(Id(volume)) + "/" + std::to_string(Id(profile));
                auto& source = sources.emplace_back(Source{volume, profile, components,
                    read_field<float>(volume, volumeWeight), read_field<float>(volume, volumePriority), std::move(id)});
                if (needsBinding) {
                    auto row = ProfileRow(source);
                    ForEachEffect(components, [&](Obj object) {
                        row.components.push_back(Identify(object, il2cpp_class_get_name(object->klass)));
                    });
                    if (!row.components.empty()) candidates.push_back(std::move(row));
                }
            }
            if (needsBinding) BindProfiles(candidates, true);
            for (auto& source : sources) {
                source.edits = GetProfileEdits(source.id);
                if (!source.edits) continue;
                auto& values = source.edits->volume;
                // Keep the source observable at zero. Gate its members during interpolation.
                if (auto it = values.find("Weight"); it != values.end()) {
                    if (auto weight = std::get_if<float>(&it->second); weight && *weight > 0 && *weight != source.weight) {
                        source.changedWeight = true;
                        write_field(source.volume, volumeWeight, *weight);
                    }
                }
                if (auto it = values.find("Priority"); it != values.end()) {
                    if (auto priority = std::get_if<float>(&it->second); priority && *priority != source.priority) {
                        source.changedPriority = true;
                        write_field(source.volume, volumePriority, *priority);
                        Call(updatePriority, source.volume);
                    }
                }
            }
        }

        Source* Match(Obj list, std::optional<float>& priority) {
            auto owner = std::exchange(lastOwner, nullptr);
            Source* found = nullptr;
            int count = 0;
            bool allSame = true;
            for (auto& source : sources) {
                if (source.components != list) continue;
                const float current = read_field<float>(source.volume, volumePriority);
                if (source.volume == owner) {
                    priority = current;
                    return &source;
                }
                if (priority && *priority != current) allSame = false;
                priority = current;
                found = &source;
                ++count;
            }
            if (!allSame) priority.reset();
            return count == 1 ? found : nullptr;
        }

        bool ApplyPasted(void* manager, void* stack, std::optional<float> before) {
            bool applied = false;
            while (nextPasted < pasted.size()) {
                const auto& entry = pasted[nextPasted];
                // At equal priority, let the native source interpolate last.
                if (before && entry.priority > *before) break;
                ++nextPasted;
                overrideOriginal(manager, stack, entry.list, entry.weight, overrideDataMethod);
                Report(entry.id, true, entry.partial ? "Some components could not be copied." :
                    unknownPriority ? "Some native volume priorities could not be resolved." : nullptr);
                applied = true;
            }
            return applied;
        }
    };

    thread_local Blend* blending = nullptr;
    thread_local void* observedCamera = nullptr;
    thread_local bool capturing = false, evaluated = false, modified = false;
    thread_local bool evaluatingScratch = false;
    thread_local Obj nativeTrigger = nullptr;
    thread_local std::optional<int> nativeMask;
    thread_local std::vector<Row> playback;


    Obj GetProfile(void* volume, const MethodInfo* method) {
        if (blending) blending->lastOwner = volume;
        return getProfileOriginal(volume, method);
    }

    // Changes exist only during this volume's synchronous interpolation. Another
    // volume referencing the very same component sees the original values.
    struct ScopedEdits {
        struct Saved { Obj object; ParameterField field; ParameterValue value; bool overridden; };
        std::vector<Saved> values;
        struct Switch { Obj object; FieldInfo* field; bool previous; };
        std::vector<Switch> switches;
        ~ScopedEdits() {
            for (auto it = values.rbegin(); it != values.rend(); ++it) {
                WriteParameter(it->field, it->object, it->value);
                write_field(it->object, overrideState, it->overridden);
            }
            for (auto it = switches.rbegin(); it != switches.rend(); ++it)
                write_field(it->object, it->field, it->previous);
        }

        void Member(Obj object, Component& member, const ComponentEdit* edit, bool parentOn) {
            size_t overriddenCount = 0;
            if (componentParameters) ForEachMember(read_field<Obj>(object, componentParameters), [&](Obj parameter) {
                if (read_field<bool>(parameter, overrideState)) ++overriddenCount;
            });
            size_t sampledOverrides = 0;
            for (const auto& field : FieldsFor(object->klass).values) {
                auto wrapper = ParameterObject(field, object);
                if (!wrapper) continue;
                auto& param = member.parameters.emplace_back(ReadParameter(field, wrapper));
                param.overridden = read_field<bool>(wrapper, overrideState);
                if (param.overridden) ++sampledOverrides;
                if (((member.name == "Bloom" || member.name == "LdrBloom") && param.name == "intensity")
                    || (member.name == "SoftOverlay" && param.name == "weight")) {
                    param.minimum = 0.0f;
                    param.maximum = 1.0f;
                }
                if (!edit || !parentOn) continue;
                auto value = edit->values.find(param.name);
                if (value == edit->values.end() || value->second.index() != param.value.index()) continue;
                const bool overridden = !edit->disabledOverrides.contains(param.name);
                if (value->second == param.value && overridden == param.overridden) continue;
                values.push_back({wrapper, field, param.value, param.overridden});
                WriteParameter(field, wrapper, value->second);
                write_field(wrapper, overrideState, overridden);
            }
            member.partial = overriddenCount > sampledOverrides;
            bool active = parentOn && (edit ? edit->on.value_or(member.on) : member.on);
            if (active != member.on) {
                switches.push_back({object, componentActive, member.on});
                write_field(object, componentActive, active);
            }
        }
    };

    void Sample(Source& source, ScopedEdits& changes) {
        Row row = ProfileRow(source);
        bool contributes = false, onlyColor = true, hasMembers = false;
        ForEachEffect(source.components, [&](Obj object) {
            hasMembers = true;
            bool active = read_field<bool>(object, componentActive);
            contributes |= active && Read<bool>(anyOverrides, object);
            std::string name = il2cpp_class_get_name(object->klass);
            onlyColor &= name == "ColorAdjustments" || name == "LiftGammaGain" || name == "ColorCurves"
                || name == "ShadowsMidtonesHighlights" || name == "WhiteBalance" || name == "SplitToning"
                || name == "ChannelMixer" || name == "ColorLookup" || name == "Tonemapping";
            if (source.edits) {
                auto member = Identify(object, name);
                auto& edits = source.edits->components;
                auto edit = edits.find(member.id);
                auto weight = source.edits->volume.find("Weight");
                bool on = source.edits->on && (weight == source.edits->volume.end() || std::get<float>(weight->second) > 0);
                changes.Member(object, member, edit == edits.end() ? nullptr : &edit->second, on);
                row.components.push_back(std::move(member));
            }
            SampleTextures(FieldsFor(object->klass), object, overrideState, row, name,
                read_field<bool>(object, componentActive), true, Name, [&](Obj wrapper) {
                    changes.switches.push_back({wrapper, overrideState, true});
                    write_field(wrapper, overrideState, false);
                });
        });
        if (!hasMembers || (!contributes && !source.edits)) return;
        row.category = onlyColor ? "Color" : "Effect";
        if (source.edits) {
            row.source = "Volume / " + row.owner;
            auto track = mv_session::SourceFor(source.volume);
            if (!track.empty()) row.source += " / " + track;
            row.parameters = {{"Weight", source.weight, 0.0f, 1.0f}, {"Priority", source.priority}};
        }
        ObserveProfile(std::move(row), contributes && source.weight > 0, true);
    }

    void OverrideData(void* manager, void* stack, Obj list, float factor, const MethodInfo* method) {
        ScopedEdits changes;
        if (blending && factor > 0) {
            std::optional<float> priority;
            auto source = blending->Match(list, priority);
            if (priority) modified |= blending->ApplyPasted(manager, stack, priority);
            else if (!blending->pasted.empty()) blending->unknownPriority = true;
            if (source) {
                Sample(*source, changes);
                modified |= source->changedWeight || source->changedPriority ||
                    !changes.values.empty() || !changes.switches.empty();
            }
        }
        overrideOriginal(manager, stack, list, factor, method);
    }

    void UpdateCapturedStack(void* manager, void* stack, void* trigger, int mask, const MethodInfo* method) {
        if (!capturing || blending) return updateStackOriginal(manager, stack, trigger, mask, method);
        // Keep camera-owned stacks free of synthetic effects before the next camera evaluates.
        if (!evaluatingScratch && !playback.empty()) {
            nativeTrigger = static_cast<Obj>(trigger);
            nativeMask = mask;
            return updateStackOriginal(manager, stack, trigger, mask, method);
        }
        evaluated = true;
        Blend blend;
        blend.Collect(manager, mask);
        // Binding can retire a private substitute before this render evaluates.
        if (evaluatingScratch && !playback.empty()) playback = PastedProfiles();
        for (const auto& row : playback) {
            if (auto prepared = Prepare(row)) blend.pasted.push_back(std::move(*prepared));
        }
        std::stable_sort(blend.pasted.begin(), blend.pasted.end(), [](const auto& a, const auto& b) {
            return a.priority < b.priority;
        });
        struct ClearBlend { ~ClearBlend() { blending = nullptr; } } clear;
        blending = &blend;
        updateStackOriginal(manager, stack, trigger, mask, method);
        modified |= blend.ApplyPasted(manager, stack, {});
    }

    // A camera can reuse its cached stack without calling VolumeManager.Update.
    // Reuse one scratch stack. Only swap it in for an actual edit.
    thread_local void *savedStack = nullptr, *scratchStack = nullptr;
    thread_local uint64_t scratchSession = 0;
    thread_local bool scratchHasPasted = false;
    void CloseCamera() {
        if (!observedCamera) return;
        observedCamera = nullptr;
        if (savedStack) {
            auto manager = Call(managerInstance, nullptr);
            void* previous[]{il2cpp_gchandle_get_target(savedStack)};
            void* scratch[]{il2cpp_gchandle_get_target(scratchStack)};
            if (manager && Call(managerStack, manager) == scratch[0]) Call(setStack, manager, previous);
            il2cpp_gchandle_free(savedStack);
            savedStack = nullptr;
        }
        FinishCamera();
    }

    void UpdateVolume(void* camera, void* cameraData, const MethodInfo* method) {
        CloseCamera();
        capturing = WantsFrame() && IsTargetCamera(camera) && cameraData && Read<bool>(cameraPostProcessing, cameraData);
        if (capturing)
            playback = PastedProfiles();
        if (!playback.empty() && (!volumeMask || !volumeTrigger || !transform || !setStack || !createStack ||
                !destroyStack || !requiresReset || !requiresFullReset)) {
            for (const auto& row : playback) Report(row.id, false, "This renderer cannot isolate the pasted profile.");
            playback.clear();
        }
        nativeMask.reset();
        evaluated = modified = false;
        updateVolumeOriginal(camera, cameraData, method);
        if (scratchStack && (!WantsFrame() || scratchSession != mv_session::Generation() || evaluated)) {
            void* scratch[]{il2cpp_gchandle_get_target(scratchStack)};
            if (auto manager = Call(managerInstance, nullptr)) Call(destroyStack, manager, scratch);
            il2cpp_gchandle_free(scratchStack);
            scratchStack = nullptr;
            scratchHasPasted = false;
        }
        if (!capturing) return;
        observedCamera = camera;
        if (!evaluated && volumeMask && volumeTrigger && transform && setStack && createStack && destroyStack) {
            auto manager = Call(managerInstance, nullptr);
            auto old = manager ? Call(managerStack, manager) : nullptr;
            if (old && !scratchStack) {
                if (auto stack = Call(createStack, manager)) scratchStack = il2cpp_gchandle_new(stack, false);
                scratchSession = mv_session::Generation();
            }
            if (old && scratchStack) {
                auto stack = il2cpp_gchandle_get_target(scratchStack);
                if (scratchHasPasted || !playback.empty()) {
                    write_field(stack, requiresReset, true);
                    write_field(stack, requiresFullReset, true);
                }
                auto trigger = nativeMask ? nativeTrigger : Call(volumeTrigger, cameraData);
                int mask = nativeMask ? *nativeMask : Read<int>(volumeMask, cameraData);
                void* args[]{stack, nativeMask || trigger ? trigger : Call(transform, camera), &mask};
                bool succeeded = false;
                evaluatingScratch = true;
                Call(updateStack, manager, args, &succeeded);
                evaluatingScratch = false;
                scratchHasPasted = !playback.empty();
                if (succeeded && modified && (savedStack = il2cpp_gchandle_new(old, false))) {
                    Call(setStack, manager, args);
                    if (Call(managerStack, manager) != stack)
                        il2cpp_gchandle_free(std::exchange(savedStack, nullptr));
                }
            }
        }
        if ((!evaluated || (modified && !savedStack)) && !playback.empty())
            for (const auto& row : playback) Report(row.id, false, "The camera's post-processing stack is unavailable.");
        playback.clear();
        capturing = false;
    }

    void EndCamera(void* context, void* camera, const MethodInfo* method) {
        if (observedCamera == camera) CloseCamera();
        endCameraOriginal(context, camera, method);
    }

    void Render(void* self, void* command, void* renderingData, const MethodInfo* method) {
        if (observedCamera) ConfirmUrpPass();
        renderOriginal(self, command, renderingData, method);
    }

    void RenderGraph(void* self, void* graph, void* frameData, const void* source, const void* lut,
        const void* overlay, const void* destination, bool hasFinal, bool debug, bool encoding, const MethodInfo* method) {
        if (observedCamera) ConfirmUrpPass();
        renderGraphOriginal(self, graph, frameData, source, lut, overlay, destination, hasFinal, debug, encoding, method);
    }

    template<class Callback> void* CreateHook(MethodInfo* method, Callback detour, Callback& original) {
        auto target = method ? reinterpret_cast<void*>(method->methodPointer) : nullptr;
        return target && MH_CreateHook(target, reinterpret_cast<void*>(detour),
            reinterpret_cast<void**>(&original)) == MH_OK ? target : nullptr;
    }

    template<size_t N> bool EnableHooks(const std::array<void*, N>& targets) {
        for (auto target : targets) {
            if (!target || MH_QueueEnableHook(target) != MH_OK) {
                for (auto created : targets) if (created) MH_RemoveHook(created);
                return false;
            }
        }
        if (MH_ApplyQueued() == MH_OK) return true;
        for (auto target : targets) MH_RemoveHook(target);
        return false;
    }
}

void CleanPastedProfiles() {
    static uint64_t generation = 0;
    const auto current = mv_session::Generation();
    if (current != generation) {
        for (auto& [id, profile] : privateProfiles) Release(profile);
        privateProfiles.clear();
        generation = current;
    }
    if (privateProfiles.empty()) return;
    const auto pasted = PastedProfiles();
    for (auto it = privateProfiles.begin(); it != privateProfiles.end();) {
        if (std::ranges::find(pasted, it->first, &Row::id) == pasted.end()) {
            Release(it->second);
            it = privateProfiles.erase(it);
        } else {
            ++it;
        }
    }
}

void InstallUrp() {
    const auto volumeManager = Class(Srp, Rendering, "VolumeManager");
    const auto volume = Class(Srp, Rendering, "Volume");
    const auto profile = Class(Srp, Rendering, "VolumeProfile");
    const auto component = Class(Srp, Rendering, "VolumeComponent");
    const auto stack = Class(Srp, Rendering, "VolumeStack");
    const auto object = Class(Core, "UnityEngine", "Object");
    const auto camera = Class(Urp, Universal, "UniversalAdditionalCameraData");
    const auto pipeline = Class(Urp, Universal, "UniversalRenderPipeline");
    const auto pipelineManager = Class(Core, Rendering, "RenderPipelineManager");
    const auto pass = Class(Urp, Universal, "PostProcessPass");
    profileClass = profile;
    parameterClass = Class(Srp, Rendering, "VolumeParameter");
    effectInterface = Class(Srp, Rendering, "IPostProcessComponent");
    if (!volume || !profile || !component || !parameterClass || !effectInterface) return;

    getVolumes = Method(volumeManager, "GetVolumes", 1);
    updateStack = Method(volumeManager, "Update", 3);
    managerInstance = Method(volumeManager, "get_instance", 0);
    managerStack = Method(volumeManager, "get_stack", 0);
    createStack = Method(volumeManager, "CreateStack", 0);
    destroyStack = Method(volumeManager, "DestroyStack", 1);
    setStack = Method(volumeManager, "set_stack", 1);
    volumeMask = Method(camera, "get_volumeLayerMask", 0);
    volumeTrigger = Method(camera, "get_volumeTrigger", 0);
    transform = Method(Class(Core, "UnityEngine", "Component"), "get_transform", 0);
    cameraPostProcessing = Method(camera, "get_renderPostProcessing", 0);
    profileRef = Method(volume, "get_profileRef", 0);
    updatePriority = Method(volume, "UpdatePriority", 0);
    anyOverrides = Method(component, "AnyPropertiesIsOverridden", 0);
    volumeEnabled = Method(Class(Core, "UnityEngine", "Behaviour"), "get_isActiveAndEnabled", 0);
    instanceId = Method(object, "GetInstanceID", 0);
    getName = Method(object, "get_name", 0);
    volumeWeight = il2cpp_class_get_field_from_name(volume, "weight");
    volumePriority = il2cpp_class_get_field_from_name(volume, "priority");
    profileComponents = il2cpp_class_get_field_from_name(profile, "components");
    componentActive = il2cpp_class_get_field_from_name(component, "active");
    componentParameters = il2cpp_class_get_field_from_name(component, "parameterList");
    requiresReset = stack ? il2cpp_class_get_field_from_name(stack, "requiresReset") : nullptr;
    requiresFullReset = stack ? il2cpp_class_get_field_from_name(stack, "requiresResetForAllProperties") : nullptr;
    overrideState = il2cpp_class_get_field_from_name(parameterClass, "m_OverrideState");
    if (auto scriptable = Class(Core, "UnityEngine", "ScriptableObject")) {
        auto type = il2cpp_class_from_name(il2cpp_get_corlib(), "System", "Type");
        void* iter = nullptr;
        while (auto method = il2cpp_class_get_methods(scriptable, &iter)) {
            if (std::string_view(method->name) != "CreateInstance" || il2cpp_method_get_param_count(method) != 1) continue;
            if (type && il2cpp_class_from_il2cpp_type(il2cpp_method_get_param(method, 0)) == type) {
                createInstance = method;
                break;
            }
        }
    }
    addMember = Method(profile, "Add", 2);
    destroyObject = Method(object, "Destroy", 1);
    setHideFlags = Method(object, "set_hideFlags", 1);
    objectAlive = Method(object, "op_Implicit", 1);
    overrideDataMethod = Method(volumeManager, "OverrideData", 3);

    bool installed = getVolumes && profileRef && cameraPostProcessing && updatePriority && anyOverrides && volumeEnabled
        && instanceId && getName && volumeWeight && volumePriority && profileComponents && componentActive
        && overrideState && EnableHooks(std::array{
            CreateHook(Method(pipelineManager, "EndCameraRendering", 2), EndCamera, endCameraOriginal),
            CreateHook(Method(pass, "Render", 2), Render, renderOriginal),
            CreateHook(Method(pass, "RenderPostProcessingRenderGraph", 9), RenderGraph, renderGraphOriginal),
            CreateHook(Method(pipeline, "UpdateVolumeFramework", 2), UpdateVolume, updateVolumeOriginal),
            CreateHook(overrideDataMethod, OverrideData, overrideOriginal),
            CreateHook(updateStack, UpdateCapturedStack, updateStackOriginal)
        });
    // An inlined or unhookable getter still permits unique list-to-owner matches.
    if (installed && profileRef) {
        if (auto hook = CreateHook(profileRef, GetProfile, getProfileOriginal))
            if (MH_EnableHook(hook) != MH_OK) MH_RemoveHook(hook);
    }
    printf("[Post-processing] URP profile hooks %s.\n", installed ? "installed" : "unavailable");
}
}
