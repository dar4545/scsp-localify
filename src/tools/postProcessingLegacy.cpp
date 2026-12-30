#include <stdinclude.hpp>
#include "mvSession.hpp"
#include "postProcessingParameters.hpp"

#include <map>
#include <string_view>

namespace post_processing {
namespace {
    using namespace il2cpp_symbols;
    using Object = Il2CppObject*;
    using RenderMethod = void (*)(void*, void*, const MethodInfo*);
    using VolumeMethod = void (*)(void*, void*, void*, const MethodInfo*);
    using OverrideMethod = void (*)(void*, Object, float, const MethodInfo*);
    using ProfileMethod = Object (*)(Object, const MethodInfo*);
    RenderMethod renderOriginal;
    VolumeMethod updateVolumesOriginal;
    OverrideMethod overrideOriginal;
    ProfileMethod profileOriginal;

    FieldInfo *cameraField, *settingsUpdateNeeded, *volumeMask, *weightField, *priorityField, *profileSettings;
    FieldInfo *activeField, *enabledField, *enabledValue, *parameters, *overrideState;
    MethodInfo *getManager, *grabVolumes, *setLayerDirty, *getProfileRef, *nameMethod, *idMethod, *getGameObject, *getLayer;
    void* settingsType;
    void* parameterType;
    std::map<void*, ParameterFields> componentFields;

    struct Change {
        Object object;
        FieldInfo* field;
        std::variant<bool, float, int, std::array<float, 4>> previous;
    };
    struct Changes {
        std::vector<Change> writes;
        template<class T> void Set(Object object, FieldInfo* field, T value) {
            const auto before = read_field<T>(object, field);
            if (before == value) return;
            writes.push_back({object, field, before});
            write_field(object, field, value);
        }
        void Restore() {
            for (auto it = writes.rbegin(); it != writes.rend(); ++it) {
                std::visit([&](auto value) { write_field(it->object, it->field, value); }, it->previous);
            }
            writes.clear();
        }
        ~Changes() { Restore(); }
    };

    struct Volume {
        Object owner, profile, list;
        int ownerId, profileId;
        float nativeWeight, nativePriority;
        std::optional<ProfileEdits> edits;
    };

    struct Sample {
        Row row;
        bool nativeOn;
    };
    struct Blend {
        void* camera;
        std::vector<Sample> samples;
    };
    std::map<void*, Blend> pending;

    struct Evaluation {
        void* layer;
        Blend& result;
        std::vector<Volume> volumes;
        Object lastOwner = nullptr, lastProfile = nullptr;
        bool edited = false;
    };
    thread_local Evaluation* evaluation;

    Object Invoke(MethodInfo* method, void* instance, void** args = nullptr) {
        if (!method || (!instance && !(method->flags & 0x10))) return nullptr;
        Object exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, instance, args, &exception);
        return exception ? nullptr : static_cast<Object>(result);
    }

    template<class T> T Value(Object boxed, T fallback = {}) {
        return boxed ? *static_cast<T*>(il2cpp_object_unbox(boxed)) : fallback;
    }

    template<class Fn> void ForEach(Object list, Fn visit) {
        if (!list) return;
        auto fields = [](void* klass) {
            return std::pair{il2cpp_class_get_field_from_name(klass, "_items"),
                il2cpp_class_get_field_from_name(klass, "_size")};
        };
        static std::map<void*, std::pair<FieldInfo*, FieldInfo*>> cache;
        auto it = cache.find(list->klass);
        if (it == cache.end()) it = cache.emplace(list->klass, fields(list->klass)).first;
        auto [items, size] = it->second;
        if (!items || !size) return;
        auto array = read_field<Il2CppArray*>(list, items);
        const auto count = read_field<int>(list, size);
        if (!array || count < 0 || static_cast<size_t>(count) > array->max_length) return;
        for (int i = 0; i < count; ++i) {
            if (auto item = *il2cpp_array_addr(array, Object, i)) visit(item);
        }
    }

    std::string Name(Object object) {
        auto name = static_cast<Il2CppString*>(Invoke(nameMethod, object));
        return name ? name->ToUtf8String() : "";
    }

    std::string ProfileId(int owner, int profile) {
        return "PPv2/Profile/" + std::to_string(owner) + "/" + std::to_string(profile);
    }

    // The manager may inline profileRef. Resolve the actual list from its registry
    // too, but only use that fallback if exactly one volume owns it.
    Object GetProfile(Object volume, const MethodInfo* method) {
        auto profile = profileOriginal(volume, method);
        if (evaluation) {
            evaluation->lastOwner = volume;
            evaluation->lastProfile = profile;
        }
        return profile;
    }

    const Volume* FindOwner(Evaluation& capture, Object list) {
        auto owner = std::exchange(capture.lastOwner, nullptr);
        auto profile = std::exchange(capture.lastProfile, nullptr);
        auto fallback = static_cast<const Volume*>(nullptr);
        bool ambiguous = false;
        for (const auto& volume : capture.volumes) {
            if (volume.list != list) continue;
            if (volume.owner == owner && volume.profile == profile) return &volume;
            ambiguous |= fallback != nullptr;
            fallback = &volume;
        }
        return ambiguous ? nullptr : fallback;
    }

    bool OverridesParameters(Object setting) {
        auto list = read_field<Object>(setting, parameters);
        if (!list) return false;
        bool found = false;
        auto count = il2cpp_class_get_method_from_name(list->klass, "get_Count", 0);
        auto get = il2cpp_class_get_method_from_name(list->klass, "get_Item", 1);
        const auto size = Value<int>(Invoke(count, list));
        for (int i = 0; i < size && !found; ++i) {
            void* args[]{&i};
            auto parameter = Invoke(get, list, args);
            found = parameter && read_field<bool>(parameter, overrideState);
        }
        return found;
    }

    void CollectSettings(Row& row, const Volume& volume, bool& nativeOn, Changes& scope) {
        ForEach(volume.list, [&](Object setting) {
            if (!il2cpp_class_is_assignable_from(settingsType, setting->klass)) return;
            const bool active = read_field<bool>(setting, activeField);
            nativeOn |= volume.nativeWeight > 0.0f && active && OverridesParameters(setting);
            const auto ns = il2cpp_class_get_namespace(setting->klass);
            const auto type = il2cpp_class_get_name(setting->klass);
            auto it = componentFields.find(setting->klass);
            if (it == componentFields.end()) {
                it = componentFields.emplace(setting->klass,
                    DiscoverParameterFields(setting->klass, parameterType, "value")).first;
            }
            auto textures = [&] {
                SampleTextures(it->second, setting, overrideState, row, type,
                    read_field<bool>(setting, activeField), false, Name,
                    [&](Object wrapper) { scope.Set(wrapper, overrideState, false); });
            };
            if (!volume.edits) return textures();

            std::string id = std::string(ns) + "." + type;
            auto enabled = read_field<Object>(setting, enabledField);
            Component component{id, type, active && enabled && read_field<bool>(enabled, enabledValue)};
            auto change = volume.edits->components.find(id);
            const auto edit = change == volume.edits->components.end() ? nullptr : &change->second;

            for (const auto& field : it->second.values) {
                if (field.field == enabledField) continue;
                auto wrapper = read_field<Object>(setting, field.field);
                if (!wrapper || !il2cpp_class_is_assignable_from(field.parameterClass, wrapper->klass)) continue;
                auto parameter = ReadParameter(field, wrapper);
                parameter.overridden = read_field<bool>(wrapper, overrideState);
                if ((component.name == "Bloom" && parameter.name == "intensity") ||
                    (component.name == "SoftOverlay" && parameter.name == "weight")) {
                    parameter.minimum = 0.0f;
                    parameter.maximum = 1.0f;
                }
                if (edit && volume.edits->on) {
                    const auto value = edit->values.find(parameter.name);
                    if (value != edit->values.end() && value->second.index() == parameter.value.index()) {
                        scope.Set(wrapper, overrideState, !edit->disabledOverrides.contains(parameter.name));
                        std::visit([&](const auto& data) { scope.Set(wrapper, field.value, data); }, value->second);
                    }
                }
                component.parameters.push_back(std::move(parameter));
            }
            if (edit && edit->on && volume.edits->on) {
                scope.Set(setting, activeField, *edit->on);
                if (*edit->on && enabled) {
                    scope.Set(enabled, enabledValue, true);
                    scope.Set(enabled, overrideState, true);
                }
            }
            textures();
            row.components.push_back(std::move(component));
        });
    }

    void OverrideSettings(void* layer, Object list, float blend, const MethodInfo* method) {
        Changes changes;
        bool muted = false;
        if (evaluation && evaluation->layer == layer) {
            const auto volume = FindOwner(*evaluation, list);
            if (volume && blend > 0.0f) {
                try {
                    const auto id = ProfileId(volume->ownerId, volume->profileId);
                    auto name = Name(volume->profile);
                    if (name.empty()) name = "Profile";
                    name += " #" + std::to_string(volume->ownerId) + " (PPv2)";
                    Row row{id, std::move(name), "Profile"};
                    row.category = "Profiles";
                    row.owner = row.source = Name(volume->owner);
                    if (auto track = mv_session::SourceFor(volume->owner); !track.empty()) {
                        if (!row.source.empty()) row.source += " / ";
                        row.source += track;
                    }
                    if (volume->edits) row.parameters = {
                        {"Weight", volume->nativeWeight, 0.0f, 1.0f}, {"Priority", volume->nativePriority}
                    };

                    bool nativeOn = false;
                    CollectSettings(row, *volume, nativeOn, changes);
                    evaluation->result.samples.push_back({std::move(row), nativeOn});
                    muted = volume->edits && !volume->edits->on;
                    if (volume->edits) {
                        auto weight = volume->edits->volume.find("Weight");
                        if (weight != volume->edits->volume.end())
                            if (auto value = std::get_if<float>(&weight->second)) muted |= *value == 0.0f;
                    }
                    evaluation->edited |= muted || !changes.writes.empty();
                } catch (...) {
                    changes.Restore();
                }
            }
        }
        if (!muted) overrideOriginal(layer, list, blend, method);
    }

    void GatherVolumes(Evaluation& capture, Object manager, Changes& writes, std::vector<int>& dirtyLayers) {
        int mask = read_field<int>(capture.layer, volumeMask);
        void* args[]{&mask};
        ForEach(Invoke(grabVolumes, manager, args), [&](Object owner) {
            auto profile = Invoke(getProfileRef, owner);
            if (!profile) return;
            auto list = read_field<Object>(profile, profileSettings);
            if (!list) return;
            const auto ownerId = Value<int>(Invoke(idMethod, owner));
            const auto profileId = Value<int>(Invoke(idMethod, profile));
            if (!ownerId || !profileId) return;
            const auto weight = read_field<float>(owner, weightField);
            const auto priority = read_field<float>(owner, priorityField);
            capture.volumes.push_back({owner, profile, list, ownerId, profileId, weight, priority, {}});
        });
        if (NeedsProfileBinding()) {
            std::vector<Row> sources;
            for (const auto& volume : capture.volumes) {
                auto name = Name(volume.profile);
                Row row{ProfileId(volume.ownerId, volume.profileId), name.empty() ? "Profile" : name, "Profile"};
                row.owner = Name(volume.owner);
                ForEach(volume.list, [&](Object setting) {
                    if (!il2cpp_class_is_assignable_from(settingsType, setting->klass)) return;
                    auto type = il2cpp_class_get_name(setting->klass);
                    row.components.push_back({std::string(il2cpp_class_get_namespace(setting->klass)) + "." + type, type});
                });
                sources.push_back(std::move(row));
            }
            BindProfiles(sources, false);
        }
        for (auto& volume : capture.volumes) {
            auto owner = volume.owner;
            auto priority = volume.nativePriority;
            auto& edits = volume.edits;
            edits = GetProfileEdits(ProfileId(volume.ownerId, volume.profileId));
            if (edits) {
                if (auto w = edits->volume.find("Weight"); w != edits->volume.end()) {
                    // A zero weight skips blending in OverrideSettings. Keep the native
                    // weight for Unity's camera eligibility check and publish the card.
                    if (const auto value = std::get_if<float>(&w->second); value && *value > 0.0f)
                        writes.Set(owner, weightField, *value);
                }
                if (auto p = edits->volume.find("Priority"); p != edits->volume.end()) {
                    if (const auto value = std::get_if<float>(&p->second); value && *value != priority) {
                        const int ownerLayer = Value<int>(Invoke(getLayer, Invoke(getGameObject, owner)), -1);
                        if (ownerLayer >= 0) {
                            dirtyLayers.push_back(ownerLayer);
                            writes.Set(owner, priorityField, *value);
                        }
                    }
                }
            }
        }
    }

    void UpdateVolumes(void* layer, void* camera, void* command, const MethodInfo* method) {
        if (!layer || !WantsFrame() || !IsTargetCamera(camera) || !read_field<bool>(layer, settingsUpdateNeeded)) {
            updateVolumesOriginal(layer, camera, command, method);
            return;
        }

        Blend result{camera};
        Evaluation capture{layer, result};
        Changes writes;
        std::vector<int> dirtyLayers;
        auto manager = Invoke(getManager, nullptr);
        try {
            if (manager) GatherVolumes(capture, manager, writes, dirtyLayers);
        } catch (...) {
            capture.volumes.clear();
            writes.Restore();
            dirtyLayers.clear();
        }
        auto dirtySort = [&] {
            for (auto& layerIndex : dirtyLayers) {
                void* args[]{&layerIndex};
                Invoke(setLayerDirty, manager, args);
            }
        };
        dirtySort();
        capture.edited = !writes.writes.empty();
        {
            struct RestoreEvaluation {
                Evaluation* previous;
                ~RestoreEvaluation() { evaluation = previous; }
            } restore{evaluation};
            evaluation = &capture;
            updateVolumesOriginal(layer, camera, command, method);
        }
        writes.Restore();
        dirtySort();

        // Ensure the next evaluation clears the edited stack even if the panel
        // closes before the next render.
        if (capture.edited) write_field(layer, settingsUpdateNeeded, true);
        try { pending.insert_or_assign(layer, std::move(result)); }
        catch (...) { /* The game's render can proceed without panel rows. */ }
    }

    void Render(void* layer, void* context, const MethodInfo* method) {
        auto camera = context && WantsFrame() ? read_field<void*>(context, cameraField) : nullptr;
        renderOriginal(layer, context, method);
        if (!IsTargetCamera(camera)) return;
        auto it = pending.find(layer);
        if (it == pending.end() || it->second.camera != camera) return;
        try {
            for (auto& sample : it->second.samples)
                ObserveProfile(std::move(sample.row), sample.nativeOn, false);
            FinishCamera();
        } catch (...) { /* The game has already rendered. */ }
        pending.erase(it);
    }

    template<class Callback> void* CreateHook(MethodInfo* method, Callback detour, Callback& original) {
        auto address = method ? reinterpret_cast<void*>(method->methodPointer) : nullptr;
        return address && MH_CreateHook(address, reinterpret_cast<void*>(detour),
            reinterpret_cast<void**>(&original)) == MH_OK ? address : nullptr;
    }
}

void ResetLegacyProfiles() { pending.clear(); }

void InstallLegacy() {
    auto assembly = il2cpp_domain_assembly_open(il2cpp_domain_get(), "Unity.Postprocessing.Runtime.dll");
    auto image = assembly ? il2cpp_assembly_get_image(assembly) : nullptr;
    if (!image) return;
    auto Class = [image](const char* name) {
        return il2cpp_class_from_name(image, "UnityEngine.Rendering.PostProcessing", name);
    };
    auto Method = [](void* klass, const char* name, int argc) {
        return klass ? il2cpp_class_get_method_from_name(klass, name, argc) : nullptr;
    };
    auto Field = [](void* klass, const char* name) {
        return klass ? il2cpp_class_get_field_from_name(klass, name) : nullptr;
    };
    auto layer = Class("PostProcessLayer");
    auto manager = Class("PostProcessManager");
    auto volume = Class("PostProcessVolume");
    settingsType = Class("PostProcessEffectSettings");
    parameterType = Class("ParameterOverride");
    cameraField = Field(Class("PostProcessRenderContext"), "m_Camera");
    settingsUpdateNeeded = Field(layer, "m_SettingsUpdateNeeded");
    volumeMask = Field(layer, "volumeLayer");
    weightField = Field(volume, "weight");
    priorityField = Field(volume, "priority");
    profileSettings = Field(Class("PostProcessProfile"), "settings");
    activeField = Field(settingsType, "active");
    enabledField = Field(settingsType, "enabled");
    enabledValue = Field(Class("BoolParameter"), "value");
    parameters = Field(settingsType, "parameters");
    overrideState = Field(parameterType, "overrideState");
    getManager = Method(manager, "get_instance", 0);
    grabVolumes = Method(manager, "GrabVolumes", 1);
    setLayerDirty = Method(manager, "SetLayerDirty", 1);
    getProfileRef = Method(volume, "get_profileRef", 0);
    auto core = [](const char* name) { return get_class("UnityEngine.CoreModule.dll", "UnityEngine", name); };
    nameMethod = Method(core("Object"), "get_name", 0);
    idMethod = Method(core("Object"), "GetInstanceID", 0);
    getGameObject = Method(core("Component"), "get_gameObject", 0);
    getLayer = Method(core("GameObject"), "get_layer", 0);

    if (!cameraField || !settingsUpdateNeeded || !volumeMask || !weightField || !priorityField ||
        !profileSettings || !activeField || !enabledField || !enabledValue || !parameters || !overrideState ||
        !getManager || !grabVolumes || !setLayerDirty || !getProfileRef || !idMethod || !getGameObject || !getLayer) {
        printf("[Post-processing] PPv2 profile metadata unavailable.\n");
        return;
    }

    const std::array hooks{
        CreateHook(Method(layer, "Render", 1), Render, renderOriginal),
        CreateHook(Method(layer, "UpdateVolumeSystem", 2), UpdateVolumes, updateVolumesOriginal),
        CreateHook(Method(layer, "OverrideSettings", 2), OverrideSettings, overrideOriginal)
    };
    MH_STATUS status = MH_OK;
    for (auto hook : hooks) {
        status = hook ? MH_QueueEnableHook(hook) : MH_ERROR_NOT_CREATED;
        if (status != MH_OK) break;
    }
    if (status == MH_OK) status = MH_ApplyQueued();
    if (status != MH_OK) {
        for (auto hook : hooks) if (hook) MH_RemoveHook(hook);
        printf("[Post-processing] PPv2 profile hooks unavailable: %s\n", MH_StatusToString(status));
        return;
    }
    if (auto hook = CreateHook(getProfileRef, GetProfile, profileOriginal)) {
        if (MH_EnableHook(hook) != MH_OK) {
            MH_RemoveHook(hook);
            profileOriginal = nullptr;
        }
    }
}
}
