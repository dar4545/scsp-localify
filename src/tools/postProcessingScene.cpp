#include <stdinclude.hpp>
#include "lighting.hpp"
#include "mvSession.hpp"
#include "postProcessing.hpp"

#include <algorithm>
#include <climits>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace post_processing {
namespace {
    constexpr auto Core = "UnityEngine.CoreModule.dll";
    constexpr auto Legacy = "PRISM.Legacy.dll";
    constexpr auto Photo = "PRISM.Interactions.Photo.dll";
    constexpr auto Live = "PRISM.Interactions.Live.dll";
    constexpr auto Particles = "UnityEngine.ParticleSystemModule.dll";
    constexpr auto UI = "UnityEngine.UIModule.dll";

    MethodInfo *alive, *instanceId, *getName, *getGameObject, *getTransform, *getObjectTransform, *parent;
    MethodInfo *children, *findObjects, *active, *count, *playing, *rendererEnabled, *setEnabled;
    MethodInfo *culled, *setCulled, *getAlpha, *materialCount, *cullingMask;
    MethodInfo *getLayer, *activeView;
    MethodInfo *sharedMaterials, *mainTexture, *getComponent;
    Il2CppReflectionType* graphicType;
    FieldInfo *effects, *filters, *photoFrame, *photoFrameId, *runwayFrame, *runwayFrameId;
    Il2CppReflectionType *rendererType, *particleType, *photoType, *runwayType, *canvasType, *canvasRootType;
    void* particleRendererClass;

    // Values are sampled afresh before each override. Native simulation, timeline
    // activation and the frame's selected prefab remain owned by the game.
    struct RendererEdit {
        void* handle;
        MethodInfo *get, *set;
        bool value;
    };
    std::vector<RendererEdit> edits;
    std::unordered_map<std::string, std::unordered_set<int>> visibleRenderers;
    struct ControllerIdentity { std::string name, path; };
    std::unordered_map<int, ControllerIdentity> controllerPaths;
    struct CueProbe {
        ULONGLONG nextScan = 0;
        bool hasRenderer = false, hasParticles = false;
        std::string textures;
    };
    std::unordered_map<std::string, CueProbe> cueProbes;
    std::vector<void*> photoParticles;
    ULONGLONG nextPhotoScan;
    struct CanvasCue {
        std::vector<void*> renderers;
        Row row;
    };
    std::vector<CanvasCue> canvasCues;
    ULONGLONG nextCanvasScan;
    uint64_t generation;

    void* Class(const char* assembly, const char* ns, const char* name) {
        return il2cpp_symbols::get_class(assembly, ns, name);
    }

    MethodInfo* Method(void* klass, const char* name, int argc) {
        return klass ? il2cpp_class_get_method_from_name(klass, name, argc) : nullptr;
    }

    FieldInfo* Field(void* klass, const char* name) {
        return klass ? il2cpp_class_get_field_from_name(klass, name) : nullptr;
    }

    Il2CppReflectionType* Type(void* klass) {
        return klass ? il2cpp_type_get_object(il2cpp_class_get_type(klass)) : nullptr;
    }

    Il2CppObject* Call(MethodInfo* method, void* instance, void** args = nullptr) {
        if (!method) return nullptr;
        Il2CppObject* exception = nullptr;
        auto result = il2cpp_runtime_invoke(method, instance, args, &exception);
        return exception ? nullptr : static_cast<Il2CppObject*>(result);
    }

    template<class T> std::optional<T> Get(MethodInfo* method, void* object, void** args = nullptr) {
        auto boxed = Call(method, object, args);
        if (!boxed) return {};
        auto value = static_cast<T*>(il2cpp_object_unbox(boxed));
        return value ? std::optional<T>(*value) : std::nullopt;
    }

    bool Alive(void* object) {
        void* args[]{object};
        return object && Get<bool>(alive, nullptr, args).value_or(false);
    }

    bool Active(void* object) {
        return Alive(object) && Get<bool>(active, object).value_or(false);
    }

    template<class Visitor> void ForEach(Il2CppObject* array, Visitor visit, int limit = INT_MAX) {
        if (!array || limit < 0) return;
        auto size = std::min(il2cpp_array_length(array), static_cast<uint32_t>(limit));
        for (uint32_t i = 0; i < size; ++i) {
            auto object = *il2cpp_array_addr(array, Il2CppObject*, i);
            if (object) visit(object);
        }
    }

    Il2CppObject* Find(Il2CppReflectionType* type) {
        if (!type) return nullptr;
        int excludeInactive = 0, noSort = 0;
        void* args[]{type, &excludeInactive, &noSort};
        return Call(findObjects, nullptr, args);
    }

    Il2CppObject* Children(Il2CppObject* root, Il2CppReflectionType* type, bool includeInactive = false) {
        if (!type) return nullptr;
        bool useType = false, recursive = true, reverse = false;
        void* args[]{type, &useType, &recursive, &includeInactive, &reverse, nullptr};
        return Call(children, root, args);
    }

    std::string Name(Il2CppObject* object) {
        auto name = reinterpret_cast<Il2CppString*>(Call(getName, object));
        auto value = name ? name->ToUtf8String() : std::string{};
        if (value.ends_with("(Clone)")) value.resize(value.size() - 7);
        return value;
    }

    void SetBool(MethodInfo* setter, void* object, bool value) {
        void* args[]{&value};
        Call(setter, object, args);
    }

    void Restore() {
        for (const auto& edit : edits) {
            auto object = il2cpp_gchandle_get_target(edit.handle);
            if (Alive(object) && Get<bool>(edit.get, object) == edit.value)
                SetBool(edit.set, object, !edit.value);
            il2cpp_gchandle_free(edit.handle);
        }
        edits.clear();
    }

    bool SetTemporarily(Il2CppObject* object, MethodInfo* get, MethodInfo* set, bool value) {
        if (!set || Get<bool>(get, object) != !value) return false;
        auto handle = il2cpp_gchandle_new(object, false);
        if (!handle) return false;
        SetBool(set, object, value);
        edits.push_back({handle, get, set, value});
        return Get<bool>(get, object) == value;
    }

    void ClearPhotoParticles() {
        for (auto handle : photoParticles) il2cpp_gchandle_free(handle);
        photoParticles.clear();
        nextPhotoScan = 0;
    }

    bool InCamera(Il2CppObject* gameObject, int mask) {
        if (!Active(gameObject)) return false;
        auto layer = Get<int>(getLayer, gameObject);
        return layer && *layer >= 0 && *layer < 32 && (static_cast<uint32_t>(mask) & (1u << *layer));
    }

    bool PhotoParticleName(std::string_view name) {
        constexpr std::string_view prefix = "DioramaParticleFilter_";
        if (name.starts_with(prefix)) {
            auto key = name.substr(prefix.size());
            return !key.empty() && std::ranges::all_of(key, [](char c) { return c >= '0' && c <= '9'; });
        }
        // A photo background should not expose any unrelated prefab or stage
        // particle merely because it happens to be in the same scene.
        return false;
    }

    void DiscoverPhotoParticles() {
        auto now = GetTickCount64();
        if (now < nextPhotoScan) return;
        ClearPhotoParticles();
        nextPhotoScan = now + 500;
        std::unordered_set<Il2CppObject*> seen;
        ForEach(Find(particleType), [&](Il2CppObject* particle) {
            auto transform = Call(getTransform, particle);
            for (int depth = 0; transform && depth < 32; ++depth, transform = Call(parent, transform)) {
                auto root = Call(getGameObject, transform);
                if (!root || !PhotoParticleName(Name(root))) continue;
                if (seen.insert(root).second) {
                    if (auto handle = il2cpp_gchandle_new(root, false)) photoParticles.push_back(handle);
                }
                break;
            }
        });
    }

    struct Source {
        Il2CppObject* root;
        Il2CppObject* controller;
        const char* origin;
        bool particleOnly;
        Row row;
        bool stageHasParticles = false;
    };

    bool StageLightingName(std::string_view name) {
        std::string normalized;
        normalized.reserve(name.size());
        for (auto c : name) {
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
            if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) normalized += c;
        }
        return normalized.contains("light") || normalized.contains("spot") ||
            normalized.contains("beam") || normalized.contains("laser") || normalized.contains("flare");
    }

    std::string PathSegment(std::string_view name) {
        return std::to_string(name.size()) + ":" + std::string(name);
    }

    std::string ControllerPath(Il2CppObject* root, Il2CppObject* player, const std::string& name) {
        auto path = PathSegment(name);
        auto transform = Call(getObjectTransform, root);
        for (int depth = 0; transform && depth < 64; ++depth) {
            transform = Call(parent, transform);
            if (!transform) break;
            auto object = Call(getGameObject, transform);
            if (object == player) return path;
            if (!object) break;
            path = PathSegment(Name(object)) + "/" + path;
        }
        // EffectPlayer's lookup also accepts the authored object name alone.
        return PathSegment(name);
    }

    void AddSource(Il2CppObject* root, Il2CppObject* controller, Il2CppObject* player, const char* origin,
        bool particleOnly, std::vector<Source>& sources, std::unordered_set<Il2CppObject*>& roots,
        bool stageLightingOnly = false) {
        if (!Alive(root) || !roots.insert(root).second) return;
        auto name = Name(root);
        if (name.empty() || (stageLightingOnly && !StageLightingName(name))) return;
        auto id = Get<int>(instanceId, root);
        if (!id || !*id) return;
        Row row{"Scene/" + std::to_string(generation) + "/" + std::to_string(*id) + "/" + name, name};
        if (controller) {
            auto& identity = controllerPaths[*id];
            if (identity.name != name) identity = {name, ControllerPath(root, player, name)};
            row.owner = (particleOnly ? "Scene/Filter/" : "Scene/Effect/") + identity.path;
        } else row.owner = "Scene/PhotoParticle/" + name;
        sources.push_back({root, controller, origin, particleOnly, std::move(row)});
    }

    void ReadControllers(Il2CppObject* player, FieldInfo* field, bool particleOnly, std::vector<Source>& sources,
        std::unordered_set<Il2CppObject*>& roots, bool stageLightingOnly) {
        auto list = field ? il2cpp_symbols::read_field<Il2CppObject*>(player, field) : nullptr;
        if (!list) return;
        auto items = Field(list->klass, "_items");
        auto size = Field(list->klass, "_size");
        auto array = items ? il2cpp_symbols::read_field<Il2CppObject*>(list, items) : nullptr;
        auto playerObject = Call(getGameObject, player);
        ForEach(array, [&](Il2CppObject* controller) {
            if (!Alive(controller)) return;
            AddSource(Call(getGameObject, controller), controller, playerObject,
                particleOnly ? "Effect Player / Filter Effect" : "Effect Player", particleOnly, sources, roots,
                stageLightingOnly);
        }, size ? il2cpp_symbols::read_field<int>(list, size) : 0);
    }

    bool BelongsTo(Il2CppObject* component, const Source& source, const std::unordered_set<Il2CppObject*>& roots) {
        auto transform = Call(getTransform, component);
        for (int depth = 0; transform && depth < 64; ++depth, transform = Call(parent, transform)) {
            auto object = Call(getGameObject, transform);
            if (object == source.root) return true;
            if (roots.contains(object)) return false;
        }
        return false;
    }

    // Material and UI textures describe their owning cue. Muting the renderer
    // avoids editing a material or sprite atlas shared by other effects.
    void AddTexture(std::string& list, Il2CppObject* texture) {
        if (!Alive(texture)) return;
        auto label = EffectLabel(Name(texture));
        if (label.empty()) return;
        if (("\n" + list + "\n").contains("\n" + label + "\n")) return;
        if (!list.empty()) list += '\n';
        list += label;
    }

    void DetectCue(Source& source, const std::unordered_set<Il2CppObject*>& roots, ULONGLONG now) {
        if (!source.controller) return;
        auto& probe = cueProbes[source.row.id];
        if (now >= probe.nextScan) {
            probe = {now + 1000};
            // An authored name is insufficient. Inspect the source's owned renderers,
            // including the children the timeline has switched off for this cue.
            const bool inspect = enabled && sharedMaterials && mainTexture;
            std::unordered_set<Il2CppObject*> materials;
            ForEach(Children(source.root, rendererType, true), [&](Il2CppObject* renderer) {
                if ((probe.hasRenderer && !inspect) || !BelongsTo(renderer, source, roots)) return;
                probe.hasRenderer = true;
                if (inspect) ForEach(Call(sharedMaterials, renderer), [&](Il2CppObject* material) {
                    if (materials.insert(material).second) AddTexture(probe.textures, Call(mainTexture, material));
                });
            });
            if (probe.hasRenderer && !source.particleOnly)
                ForEach(Children(source.root, particleType, true), [&](Il2CppObject* particle) {
                    if (!probe.hasParticles) probe.hasParticles = BelongsTo(particle, source, roots);
                });
        }
        source.row.mvCue = probe.hasRenderer;
        source.row.textures = probe.textures;
        source.row.stageLighting = probe.hasRenderer && StageLightingName(source.row.name);
        source.stageHasParticles = probe.hasParticles;
    }

    void UpdateSource(Source& source, const std::unordered_set<Il2CppObject*>& roots, std::optional<int> mask) {
        auto& row = source.row;
        const auto id = row.id;
        const bool canSample = mask && Active(source.root);
        if (!canSample) {
            if (!row.mvCue) return;
            const bool isParticle = source.particleOnly || source.stageHasParticles;
            row.type = isParticle ? "Particle" : "Stage effect";
            row.category = isParticle ? "Particle" : "Stage";
            row.source = source.origin;
            if (ObserveScene(std::move(row), false) == true)
                Report(id, false, "Waiting for the game's effect cue.");
            return;
        }
        const bool isPlaying = source.controller && Get<bool>(playing, source.controller).value_or(false);

        std::unordered_set<Il2CppObject*> particleObjects, visibleParticles;
        ForEach(Children(source.root, particleType, true), [&](Il2CppObject* particle) {
            if (!BelongsTo(particle, source, roots)) return;
            auto object = Call(getGameObject, particle);
            particleObjects.insert(object);
            if (InCamera(object, *mask) && Get<int>(count, particle).value_or(0) > 0) visibleParticles.insert(object);
        });

        struct Output {
            Il2CppObject* renderer;
            int id;
            bool on;
        };
        bool nativeOn = false;
        std::vector<Output> outputs;
        ForEach(Children(source.root, rendererType), [&](Il2CppObject* renderer) {
            if (!BelongsTo(renderer, source, roots)) return;
            auto object = Call(getGameObject, renderer);
            if (!InCamera(object, *mask)) return;
            const bool particleRenderer = particleRendererClass &&
                il2cpp_class_is_assignable_from(particleRendererClass, renderer->klass);
            if (particleRenderer ? !visibleParticles.contains(object) : (source.particleOnly || !isPlaying)) return;
            auto on = Get<bool>(rendererEnabled, renderer);
            if (!on) return;
            const auto rendererId = Get<int>(instanceId, renderer).value_or(0);
            if (*on && rendererId) visibleRenderers[id].insert(rendererId);
            nativeOn |= *on;
            outputs.push_back({renderer, rendererId, *on});
        });

        const bool isParticle = source.particleOnly || !particleObjects.empty();
        row.type = isParticle ? "Particle" : "Stage effect";
        row.category = isParticle ? "Particle" : "Stage";
        if (nativeOn) {
            row.source = mv_session::SourceFor(source.root);
            if (row.source.empty() && source.controller) row.source = mv_session::EffectSource(row.name);
        }
        if (row.source.empty()) row.source = source.origin;
        const auto desired = ObserveScene(std::move(row), nativeOn);
        if (!desired) return;
        bool effectiveOn = nativeOn;
        if (!*desired) {
            effectiveOn = false;
            for (auto& output : outputs)
                if (output.on) effectiveOn |= !SetTemporarily(output.renderer, rendererEnabled, setEnabled, false);
        } else if (!nativeOn) {
            // Restore a demonstrated renderer only while its native effect is still
            // playing. Starting a stopped controller would advance its lifecycle.
            if (auto previous = visibleRenderers.find(id); previous != visibleRenderers.end())
                for (auto& output : outputs)
                    if (previous->second.contains(output.id)) effectiveOn |= SetTemporarily(output.renderer, rendererEnabled, setEnabled, true);
        }
        Report(id, effectiveOn, effectiveOn != *desired
            ? (*desired ? "Waiting for the game's effect cue." : "The renderer could not be hidden.") : nullptr);
    }

    template<class Source> void ClearAmbiguousOwners(std::vector<Source>& sources) {
        std::unordered_map<std::string, int> count;
        for (const auto& source : sources) ++count[source.row.owner];
        for (auto& source : sources)
            if (!source.row.owner.empty() && count[source.row.owner] > 1) source.row.owner.clear();
    }

    bool VisibleCanvasRenderer(Il2CppObject* renderer) {
        return Alive(renderer) && Get<bool>(culled, renderer) == false && Get<float>(getAlpha, renderer).value_or(0) > 0;
    }

    void ApplyCanvas(Row row, const std::vector<Il2CppObject*>& outputs) {
        const auto id = row.id;
        auto desired = ObserveScene(std::move(row), !outputs.empty());
        if (!desired) return;
        bool effectiveOn = !outputs.empty();
        if (!*desired) {
            effectiveOn = false;
            for (auto renderer : outputs) effectiveOn |= !SetTemporarily(renderer, culled, setCulled, true);
        }
        Report(id, effectiveOn, effectiveOn != *desired
            ? (*desired ? "Waiting for the game's canvas cue." : "The canvas effect could not be hidden.") : nullptr);
    }

    void ClearCanvasCues() {
        for (auto& cue : canvasCues)
            for (auto handle : cue.renderers) il2cpp_gchandle_free(handle);
        canvasCues.clear();
        nextCanvasScan = 0;
    }

    void DiscoverCanvasCues(Il2CppObject* root) {
        // Group each renderer by the first child below its nearest Canvas. For
        // example, BPM_light owns three images but not its sibling flares.
        std::unordered_set<Il2CppObject*> canvases;
        ForEach(Children(root, canvasRootType, true), [&](Il2CppObject* canvas) {
            if (auto transform = Call(getTransform, canvas)) canvases.insert(transform);
        });
        std::unordered_map<Il2CppObject*, size_t> groups;
        ForEach(Children(root, canvasType, true), [&](Il2CppObject* renderer) {
            auto transform = Call(getTransform, renderer);
            if (!transform) return;
            auto group = transform;
            if (canvases.contains(transform)) {
                // Canvas containers can have an empty CanvasRenderer of their own.
                if (Get<int>(materialCount, renderer) == 0) return;
            } else {
                auto child = transform;
                for (int depth = 0; child && depth < 64; ++depth) {
                    auto ancestor = Call(parent, child);
                    if (canvases.contains(ancestor)) { group = child; break; }
                    if (!ancestor || Call(getGameObject, ancestor) == root) break;
                    child = ancestor;
                }
            }
            auto entry = groups.find(group);
            if (entry == groups.end()) {
                auto object = Call(getGameObject, group);
                const auto id = object ? Get<int>(instanceId, object).value_or(0) : 0;
                if (!id) return;
                auto name = Name(object);
                Row row{"Canvas/" + std::to_string(generation) + "/" + std::to_string(id), name, "Canvas"};
                row.owner = "Scene/Canvas/" + ControllerPath(object, root, name);
                row.source = "Effect Player / Canvas / " + name;
                row.category = "Canvas";
                row.mvCue = true;
                row.stageLighting = StageLightingName(name);
                entry = groups.emplace(group, canvasCues.size()).first;
                canvasCues.push_back({{}, std::move(row)});
            }
            if (enabled && graphicType && getComponent) {
                void* args[]{graphicType};
                if (auto graphic = Call(getComponent, renderer, args))
                    AddTexture(canvasCues[entry->second].row.textures, Call(Method(graphic->klass, "get_mainTexture", 0), graphic));
            }
            if (auto handle = il2cpp_gchandle_new(renderer, false))
                canvasCues[entry->second].renderers.push_back(handle);
        });
        ClearAmbiguousOwners(canvasCues);
    }

    void UpdateCanvasCues(Il2CppObject* player, bool stageLightingOnly) {
        const auto now = GetTickCount64();
        if (now >= nextCanvasScan) {
            ClearCanvasCues();
            nextCanvasScan = now + 1000;
            auto root = Call(getGameObject, player);
            if (Alive(root)) DiscoverCanvasCues(root);
        }
        // Screen-space overlays bypass the base camera's layer mask.
        for (auto& cue : canvasCues) {
            if (stageLightingOnly && !cue.row.stageLighting) continue;
            std::vector<Il2CppObject*> outputs;
            for (auto handle : cue.renderers) {
                auto renderer = static_cast<Il2CppObject*>(il2cpp_gchandle_get_target(handle));
                if (VisibleCanvasRenderer(renderer) && Active(Call(getGameObject, renderer))) outputs.push_back(renderer);
            }
            ApplyCanvas(cue.row, outputs);
        }
    }

    void UpdateFrames(bool photo) {
        auto type = photo ? photoType : runwayType;
        auto field = photo ? photoFrame : runwayFrame;
        auto filterId = photo ? photoFrameId : runwayFrameId;
        if (!field) return;
        struct FrameSource {
            Il2CppObject* frame;
            Row row;
        };
        std::vector<FrameSource> frames;
        ForEach(Find(type), [&](Il2CppObject* view) {
            if (!Alive(view) || !Get<bool>(activeView, view).value_or(false)) return;
            auto frame = il2cpp_symbols::read_field<Il2CppObject*>(view, field);
            if (!Alive(frame)) return;
            auto frameId = Get<int>(instanceId, view);
            if (!frameId || !*frameId) return;
            const auto selection = filterId ? il2cpp_symbols::read_field<int>(view, filterId) : -1;
            auto name = Name(frame);
            if (name.empty()) name = "Frame " + std::to_string(selection);
            Row row{"Frame/" + std::to_string(generation) + "/" + std::to_string(*frameId) + "/" + std::to_string(selection),
                name, "Frame"};
            row.source = photo ? "Photo Studio / Frame" : "Runway / Frame";
            row.category = "Frame";
            if (selection >= 0) row.owner = "Frame/" + std::to_string(selection) + "/" + name;
            frames.push_back({frame, std::move(row)});
        });
        ClearAmbiguousOwners(frames);

        for (auto& source : frames) {
            std::vector<Il2CppObject*> outputs;
            if (Active(source.frame)) ForEach(Children(source.frame, canvasType), [&](Il2CppObject* canvas) {
                if (VisibleCanvasRenderer(canvas)) outputs.push_back(canvas);
            });
            ApplyCanvas(std::move(source.row), outputs);
        }
    }

    void Resolve() {
        auto object = Class(Core, "UnityEngine", "Object");
        auto component = Class(Core, "UnityEngine", "Component");
        auto gameObject = Class(Core, "UnityEngine", "GameObject");
        auto renderer = Class(Core, "UnityEngine", "Renderer");
        auto particle = Class(Particles, "UnityEngine", "ParticleSystem");
        particleRendererClass = Class(Particles, "UnityEngine", "ParticleSystemRenderer");
        auto canvas = Class(UI, "UnityEngine", "CanvasRenderer");
        auto player = Class(Legacy, "PRISM", "EffectPlayer");
        auto controller = Class(Legacy, "PRISM", "EffectController");
        auto photo = Class(Photo, "PRISM.Interactions", "DioramaCommonView");
        auto runway = Class(Live, "PRISM.Interactions.Live", "LiveMVOverlayView");
        alive = Method(object, "op_Implicit", 1);
        findObjects = Method(object, "FindObjectsByType", 3);
        instanceId = Method(object, "GetInstanceID", 0);
        getName = Method(object, "get_name", 0);
        getGameObject = Method(component, "get_gameObject", 0);
        getTransform = Method(component, "get_transform", 0);
        getObjectTransform = Method(gameObject, "get_transform", 0);
        parent = Method(Class(Core, "UnityEngine", "Transform"), "get_parent", 0);
        active = Method(gameObject, "get_activeInHierarchy", 0);
        activeView = Method(Class(Core, "UnityEngine", "Behaviour"), "get_isActiveAndEnabled", 0);
        children = Method(gameObject, "GetComponentsInternal", 6);
        getLayer = Method(gameObject, "get_layer", 0);
        cullingMask = Method(Class(Core, "UnityEngine", "Camera"), "get_cullingMask", 0);
        rendererEnabled = Method(renderer, "get_enabled", 0);
        sharedMaterials = Method(renderer, "get_sharedMaterials", 0);
        mainTexture = Method(Class(Core, "UnityEngine", "Material"), "get_mainTexture", 0);
        getComponent = Method(component, "GetComponent", 1);
        graphicType = Type(Class("UnityEngine.UI.dll", "UnityEngine.UI", "Graphic"));
        setEnabled = Method(renderer, "set_enabled", 1);
        count = Method(particle, "get_particleCount", 0);
        playing = Method(controller, "get_IsPlaying", 0);
        culled = Method(canvas, "get_cull", 0);
        setCulled = Method(canvas, "set_cull", 1);
        getAlpha = Method(canvas, "GetInheritedAlpha", 0);
        materialCount = Method(canvas, "get_materialCount", 0);
        effects = Field(player, "effectControllerList");
        filters = Field(player, "particalFilterEffectControllerList");
        photoFrame = Field(photo, "filterFrame");
        photoFrameId = Field(photo, "currentFrameId");
        runwayFrame = Field(runway, "filterFrame");
        runwayFrameId = Field(runway, "currentFrameId");
        rendererType = Type(renderer);
        particleType = Type(particle);
        canvasType = Type(canvas);
        canvasRootType = Type(Class(UI, "UnityEngine", "Canvas"));
        photoType = Type(photo);
        runwayType = Type(runway);
    }
}

void UpdateSceneEffects() {
    Restore();
    auto currentGeneration = mv_session::Generation();
    if (currentGeneration != generation) {
        generation = currentGeneration;
        ClearCanvasCues();
        visibleRenderers.clear();
        controllerPaths.clear();
        cueProbes.clear();
        ClearPhotoParticles();
    }
    const bool stageLightingOnly = !WantsFrame();
    if (stageLightingOnly && !lighting::enabled) {
        ClearCanvasCues();
        visibleRenderers.clear();
        controllerPaths.clear();
        cueProbes.clear();
        ClearPhotoParticles();
        return;
    }
    static const bool initialized = [] {
        Resolve();
        return alive && children;
    }();
    if (!initialized) return;
    const auto mode = mv_session::CurrentMode();
    using enum mv_session::Mode;
    if (mode != MV && mode != Runway && mode != PhotoStudio) return;
    if (stageLightingOnly && mode != MV) return;

    std::vector<Source> sources;
    std::unordered_set<Il2CppObject*> roots;
    if (auto player = mv_session::EffectPlayer(); Alive(player)) {
        if (mode == MV) UpdateCanvasCues(player, stageLightingOnly);
        ReadControllers(player, filters, true, sources, roots, stageLightingOnly);
        ReadControllers(player, effects, false, sources, roots, stageLightingOnly);
    }
    if (mode == PhotoStudio) {
        DiscoverPhotoParticles();
        for (auto handle : photoParticles) {
            auto root = static_cast<Il2CppObject*>(il2cpp_gchandle_get_target(handle));
            AddSource(root, nullptr, nullptr, "Photo Studio / Particle filter", true, sources, roots);
        }
    }
    ClearAmbiguousOwners(sources);
    const auto camera = TargetCamera();
    const auto mask = camera ? Get<int>(cullingMask, camera) : std::nullopt;
    const auto now = GetTickCount64();
    for (auto& source : sources) {
        if (mode == MV) DetectCue(source, roots, now);
        if (!stageLightingOnly || source.row.stageLighting) UpdateSource(source, roots, mask);
    }
    if (mode == PhotoStudio || mode == Runway) UpdateFrames(mode == PhotoStudio);
}
}
