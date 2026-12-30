    struct LightState {
        Il2CppObject* light = nullptr;
        Il2CppObject* gameObject = nullptr;
        Il2CppObject* transform = nullptr;
        void* lightHandle = nullptr;
        void* gameObjectHandle = nullptr;
        LightKey key;
        std::vector<int> siblingOrder;
        int id = 0, instanceId = 0, reservation = 0;
        bool owned = false, standby = false;
        Prop<bool> enabledState;
        Prop<Color_t> color;
        Prop<float> intensity;
        Prop<Quaternion_t> rotation;
        Prop<Vector3_t> position;
        Prop<float> range, innerAngle, outerAngle;
    };

    struct Ambient {
        int mode = -1;
        Color_t sky{}, equator{}, ground{};
        float intensity = 0;
        std::string sun = "(none)";
    };

    constexpr int Directional = 1;
    Scan lightScan, characterLightingScan, constraintScan;
    std::vector<LightState> lights;
    std::vector<LightRow> lightRows;
    std::map<int, std::string> lightSources;
    Ambient ambient;
    int nextLightId = 1, activeSceneHandle = 0;
    bool activeSceneKnown = false;
    std::set<int> pendingDestruction;  // Object.Destroy is deferred until the end of the frame.
    struct ReservedLight {
        LightRecord saved;  // Also supplies a stable editor ID across scene object lifetimes.
        LightKey nativeKey;
        int native = 0, substitute = 0;
        bool enabledLocked = false;
    };
    std::vector<ReservedLight> reservedLights;

    ReservedLight* ReservationById(int id) {
        if (id) for (auto& item : reservedLights) if (item.saved.id == id) return &item;
        return nullptr;
    }
    LightEdit pinnedDirectional{ .relative = true, .pitch = 30 };
    std::string directionalFilter;
    bool pinnedToReservations = false;

    bool SharesDirectionalSettings(const LightKey& key, bool reserved) {
        return (!pinnedToReservations || reserved) && key.type == Directional &&
            key.name.find(directionalFilter) != std::string::npos;
    }

    LightEdit EffectiveLightEdit(const LightState& state, const ReservedLight* reservation) {
        LightEdit edit = reservation ? reservation->saved.edit : LightEdit{};
        if (SharesDirectionalSettings(state.key, reservation != nullptr))
            FillUnlockedLightFields(edit, pinnedDirectional);
        return edit;
    }

    struct LightApi {
        bool resolved = false;
        void* gameObjectClass = nullptr;
        MethodInfo *gameObjectCtor = nullptr, *addComponent = nullptr, *destroy = nullptr;
        MethodInfo *getGameObject = nullptr, *getActiveInHierarchy = nullptr, *setActive = nullptr, *getParent = nullptr, *getSiblingIndex = nullptr;
        MethodInfo *getPosition = nullptr, *setPosition = nullptr, *setEuler = nullptr, *eulerRotation = nullptr;
        MethodInfo *getInstanceId = nullptr, *setEnabled = nullptr, *setType = nullptr;
        MethodInfo *getRange = nullptr, *setRange = nullptr, *getInnerAngle = nullptr, *setInnerAngle = nullptr;
        MethodInfo *getOuterAngle = nullptr, *setOuterAngle = nullptr;
        MethodInfo *getActiveScene = nullptr, *getSceneHandle = nullptr;
    } lightApi;

    MethodInfo* MethodOverload(void* klass, const char* name, const char* parameter) {
        void* iterator = nullptr;
        while (auto method = klass ? il2cpp_class_get_methods(klass, &iterator) : nullptr) {
            if (!method->name || strcmp(method->name, name) || il2cpp_method_get_param_count(method) != 1) continue;
            const auto type = il2cpp_symbols::il2cpp_method_get_param_type_name(method, 0);
            if (type && !strcmp(type, parameter)) return method;
        }
        return nullptr;
    }

    void ResolveLightApi() {
        if (lightApi.resolved) return;
        lightApi.resolved = true;
        const auto core = "UnityEngine.CoreModule.dll";
        auto object = Class(core, "UnityEngine", "Object");
        lightApi.getInstanceId = Method(object, "GetInstanceID", 0);
        lightApi.destroy = MethodOverload(object, "Destroy", "Object");
        lightApi.gameObjectClass = Class(core, "UnityEngine", "GameObject");
        lightApi.gameObjectCtor = MethodOverload(lightApi.gameObjectClass, ".ctor", "String");
        lightApi.addComponent = MethodOverload(lightApi.gameObjectClass, "AddComponent", "Type");
        lightApi.getActiveInHierarchy = Method(lightApi.gameObjectClass, "get_activeInHierarchy", 0);
        lightApi.setActive = Method(lightApi.gameObjectClass, "SetActive", 1);
        lightApi.getGameObject = Method(Class(core, "UnityEngine", "Component"), "get_gameObject", 0);
        lightApi.setEnabled = Method(Class(core, "UnityEngine", "Behaviour"), "set_enabled", 1);
        auto transform = Class(core, "UnityEngine", "Transform");
        lightApi.getParent = Method(transform, "get_parent", 0);
        lightApi.getSiblingIndex = Method(transform, "GetSiblingIndex", 0);
        lightApi.getPosition = Method(transform, "get_position", 0);
        lightApi.setPosition = Method(transform, "set_position", 1);
        lightApi.setEuler = Method(transform, "set_eulerAngles", 1);
        lightApi.eulerRotation = MethodOverload(Class(core, "UnityEngine", "Quaternion"), "Euler", "Vector3");
        auto light = Class(core, "UnityEngine", "Light");
        lightApi.setType = Method(light, "set_type", 1);
        lightApi.getRange = Method(light, "get_range", 0);
        lightApi.setRange = Method(light, "set_range", 1);
        lightApi.getInnerAngle = Method(light, "get_innerSpotAngle", 0);
        lightApi.setInnerAngle = Method(light, "set_innerSpotAngle", 1);
        lightApi.getOuterAngle = Method(light, "get_spotAngle", 0);
        lightApi.setOuterAngle = Method(light, "set_spotAngle", 1);
        auto sceneManager = Class(core, "UnityEngine.SceneManagement", "SceneManager");
        auto scene = Class(core, "UnityEngine.SceneManagement", "Scene");
        lightApi.getActiveScene = Method(sceneManager, "GetActiveScene", 0);
        lightApi.getSceneHandle = Method(scene, "get_handle", 0);
    }

    Quaternion_t Mul(const Quaternion_t& a, const Quaternion_t& b) {
        return { a.w*b.x + a.x*b.w + a.y*b.z - a.z*b.y,
            a.w*b.y + a.y*b.w + a.z*b.x - a.x*b.z,
            a.w*b.z + a.z*b.w + a.x*b.y - a.y*b.x,
            a.w*b.w - a.x*b.x - a.y*b.y - a.z*b.z };
    }

    Quaternion_t EulerRotation(const LightEdit& edit) {
        Vector3_t euler{ edit.pitch, edit.yaw, edit.roll };
        void* args[1]{ &euler };
        auto boxed = Call(lightApi.eulerRotation, nullptr, args);
        return boxed ? *static_cast<Quaternion_t*>(il2cpp_object_unbox(boxed)) : Quaternion_t{};
    }

    bool CameraRotation(Il2CppObject* camera, Quaternion_t& out) {
        if (!camera || camera->klass != cameraClass) camera = Call(cameraGetMain, nullptr);
        if (!Alive(camera)) return false;
        auto transform = Call(getTransform, camera);
        return transform && Get(getRotation, transform, out);
    }

    std::string TransformPath(Il2CppObject* transform, std::vector<int>& siblingOrder) {
        std::vector<std::string> parts;
        siblingOrder.clear();
        for (auto node = transform; node; node = Call(lightApi.getParent, node)) {
            int index = 0;
            Get(lightApi.getSiblingIndex, node, index);
            siblingOrder.push_back(index);
            if (node != transform) parts.push_back(NameOf(node));
        }
        std::reverse(siblingOrder.begin(), siblingOrder.end());
        std::string path;
        for (auto it = parts.rbegin(); it != parts.rend(); ++it) {
            path += '/';
            for (char c : *it) {
                if (c == '/' || c == '\\') path += '\\';
                path += c;
            }
        }
        return path;
    }

    int SceneHandle() {
        auto scene = Call(lightApi.getActiveScene, nullptr);
        int handle = 0;
        return scene && Get(lightApi.getSceneHandle, il2cpp_object_unbox(scene), handle) ? handle : 0;
    }

    LightState* StateById(int id) {
        auto found = std::find_if(lights.begin(), lights.end(), [&](const LightState& state) {
            return state.id == id;
        });
        return found == lights.end() ? nullptr : &*found;
    }

    void RestoreLight(LightState& state) {
        if (!Alive(state.light)) return;
        Drive(state.enabledState, getEnabled, lightApi.setEnabled, state.light, false, [](bool value) { return value; });
        state.transform = Call(getTransform, state.light);
        Drive(state.color, getColor, setColor, state.light, false, [](Color_t value) { return value; });
        Drive(state.intensity, getIntensity, setIntensity, state.light, false, [](float value) { return value; });
        Drive(state.rotation, getRotation, setRotation, state.transform, false, [](Quaternion_t value) { return value; });
        Drive(state.position, lightApi.getPosition, lightApi.setPosition, state.transform, false, [](Vector3_t value) { return value; });
        Drive(state.range, lightApi.getRange, lightApi.setRange, state.light, false, [](float value) { return value; });
        Drive(state.innerAngle, lightApi.getInnerAngle, lightApi.setInnerAngle, state.light, false, [](float value) { return value; });
        Drive(state.outerAngle, lightApi.getOuterAngle, lightApi.setOuterAngle, state.light, false, [](float value) { return value; });
    }

    void DestroyOwned(LightState& state) {
        if (Alive(state.gameObject)) {
            pendingDestruction.insert(state.instanceId);
            if (Alive(state.light)) Set(lightApi.setEnabled, state.light, false);
            void* args[1]{ state.gameObject };
            Call(lightApi.destroy, nullptr, args);
        }
        if (state.lightHandle) il2cpp_gchandle_free(state.lightHandle);
        if (state.gameObjectHandle) il2cpp_gchandle_free(state.gameObjectHandle);
        state.lightHandle = state.gameObjectHandle = nullptr;
    }

    void ClearLightRuntime() {
        for (auto& state : lights) {
            if (state.owned) DestroyOwned(state);
            else { RestoreLight(state); state.reservation = 0; state.standby = false; }
        }
        lights.erase(std::remove_if(lights.begin(), lights.end(), [](const LightState& state) { return state.owned; }), lights.end());
    }

    LightState NewState(Il2CppObject* light) {
        LightState state;
        state.light = light;
        state.gameObject = Call(lightApi.getGameObject, light);
        state.transform = Call(getTransform, light);
        state.key.name = NameOf(light);
        state.key.path = TransformPath(state.transform, state.siblingOrder);
        Get(getType, light, state.key.type);
        Get(lightApi.getInstanceId, light, state.instanceId);
        state.id = nextLightId++;
        return state;
    }

    void RefreshIdentity(LightState& state) {
        if (state.owned) return;
        state.gameObject = Call(lightApi.getGameObject, state.light);
        state.transform = Call(getTransform, state.light);
        state.key.name = NameOf(state.light);
        state.key.path = TransformPath(state.transform, state.siblingOrder);
        Get(getType, state.light, state.key.type);
        Get(lightApi.getInstanceId, state.light, state.instanceId);
    }

    void AssignOrdinals(std::vector<LightState>& states) {
        std::vector<LightState*> game;
        for (auto& state : states) if (!state.owned) game.push_back(&state);
        std::sort(game.begin(), game.end(), [](const LightState* a, const LightState* b) {
            return std::tie(a->key.path, a->key.name, a->key.type, a->siblingOrder, a->instanceId) <
                std::tie(b->key.path, b->key.name, b->key.type, b->siblingOrder, b->instanceId);
        });
        LightKey previous;
        bool first = true;
        int ordinal = 0;
        for (auto state : game) {
            const bool same = !first && state->key.path == previous.path && state->key.name == previous.name && state->key.type == previous.type;
            state->key.ordinal = same ? ++ordinal : (ordinal = 0);
            previous = state->key;
            first = false;
        }
        std::sort(states.begin(), states.end(), [](const LightState& a, const LightState& b) {
            return std::tie(a.key.path, a.key.name, a.key.type, a.key.ordinal, a.owned, a.instanceId) <
                std::tie(b.key.path, b.key.name, b.key.type, b.key.ordinal, b.owned, b.instanceId);
        });
    }

    void MaintainReservations(bool retryCreation);

    bool RescanLights(bool refreshPaths = true) {
        ResolveLightApi();
        const int scene = SceneHandle();
        if (scene && activeSceneKnown && scene != activeSceneHandle) {
            ClearLightRuntime();
            lights.clear();
            activeSceneHandle = scene;
        }
        if (scene) { activeSceneHandle = scene; activeSceneKnown = true; }
        if (!lightScan.type) return false;
        int inactive = 1, sort = 0;
        void* args[3]{ lightScan.type, &inactive, &sort };
        auto array = Call(findObjects, nullptr, args);
        if (!array) return false;
        const auto count = il2cpp_array_length(array);
        if (!refreshPaths && count == lights.size() && pendingDestruction.empty()) {
            bool sameLights = true;
            for (uint32_t i = 0; i < count && sameLights; ++i) {
                auto object = *il2cpp_array_addr(array, Il2CppObject*, i);
                sameLights = std::any_of(lights.begin(), lights.end(), [&](const LightState& state) { return state.light == object; });
            }
            if (sameLights) {
                MaintainReservations(false);
                return true;
            }
        }
        auto newHandle = il2cpp_gchandle_new(array, false);
        if (!newHandle) return false;
        std::set<int> stillRetiring;
        std::vector<LightState> next;
        for (uint32_t i = 0; i < count; ++i) {
            auto light = *il2cpp_array_addr(array, Il2CppObject*, i);
            if (!Alive(light)) continue;
            if (!pendingDestruction.empty()) {
                int instanceId = 0;
                Get(lightApi.getInstanceId, light, instanceId);
                if (pendingDestruction.count(instanceId)) { stillRetiring.insert(instanceId); continue; }
            }
            auto known = std::find_if(lights.begin(), lights.end(), [&](const LightState& state) { return state.light == light; });
            if (known != lights.end()) {
                next.push_back(*known);
                if (refreshPaths) RefreshIdentity(next.back());
            }
            else next.push_back(NewState(light));
        }
        pendingDestruction.swap(stillRetiring);
        for (auto& state : lights) {
            if (state.owned && std::none_of(next.begin(), next.end(),
                    [&](const LightState& live) { return live.light == state.light; }))
                DestroyOwned(state);
        }
        lights = std::move(next);
        if (lightScan.handle) il2cpp_gchandle_free(lightScan.handle);
        lightScan.handle = newHandle;
        AssignOrdinals(lights);
        MaintainReservations(true);
        return true;
    }

    LightState* CreateLight(const LightRecord& record) {
        if (!lightApi.gameObjectClass || !lightApi.gameObjectCtor || !lightApi.addComponent || !lightApi.setType ||
            !lightApi.destroy || !lightApi.getInstanceId || !lightApi.setEnabled || !lightScan.type) return nullptr;
        auto gameObject = static_cast<Il2CppObject*>(il2cpp_object_new(lightApi.gameObjectClass));
        if (!gameObject) return nullptr;
        void* ctorArgs[1]{ il2cpp_string_new(record.key.name.c_str()) };
        Call(lightApi.gameObjectCtor, gameObject, ctorArgs);
        if (!Alive(gameObject)) return nullptr;
        auto gameObjectHandle = il2cpp_gchandle_new(gameObject, false);
        void* componentArgs[1]{ lightScan.type };
        auto light = Call(lightApi.addComponent, gameObject, componentArgs);
        if (!Alive(light)) {
            void* args[1]{ gameObject }; Call(lightApi.destroy, nullptr, args); il2cpp_gchandle_free(gameObjectHandle); return nullptr;
        }
        auto lightHandle = il2cpp_gchandle_new(light, false);
        Set(lightApi.setType, light, record.key.type);
        int readback = -1;
        if (!Get(getType, light, readback) || readback != record.key.type) {
            void* args[1]{ gameObject }; Call(lightApi.destroy, nullptr, args);
            il2cpp_gchandle_free(lightHandle); il2cpp_gchandle_free(gameObjectHandle); return nullptr;
        }
        auto state = NewState(light);
        state.key = record.key;
        state.owned = true;
        state.lightHandle = lightHandle;
        state.gameObjectHandle = gameObjectHandle;
        Set(setColor, light, record.color);
        Set(setIntensity, light, record.intensity);
        Set(lightApi.setRange, light, record.range);
        Set(lightApi.setInnerAngle, light, record.innerAngle);
        Set(lightApi.setOuterAngle, light, record.outerAngle);
        Set(lightApi.setPosition, state.transform, record.position);
        Set(lightApi.setEuler, state.transform, record.euler);
        Set(lightApi.setEnabled, light, record.enabled);
        lights.push_back(std::move(state));
        return &lights.back();
    }

    void MaintainReservations(bool retryCreation) {
        const bool allowReplacements = mv_session::CanCreateReplacements();
        if (!allowReplacements) {
            std::erase_if(lights, [](LightState& state) {
                if (!state.owned) return false;
                DestroyOwned(state);
                return true;
            });
            for (auto& item : reservedLights) item.substitute = 0;
        }
        std::vector<LightKey> sources, destinations;
        std::vector<size_t> unbound, candidates;
        for (size_t i = 0; i < reservedLights.size(); ++i) {
            auto& item = reservedLights[i];
            if (StateById(item.native)) continue;
            unbound.push_back(i);
            sources.push_back(item.nativeKey);
        }
        if (!unbound.empty()) {
            for (size_t i = 0; i < lights.size(); ++i) {
                auto& state = lights[i];
                if (state.owned || state.reservation) continue;
                destinations.push_back(state.key);
                candidates.push_back(i);
            }
            const auto matches = MatchLightKeys(sources, destinations);
            for (size_t i = 0; i < matches.size(); ++i) {
                if (matches[i] < 0) continue;
                auto& item = reservedLights[unbound[i]];
                auto& native = lights[candidates[matches[i]]];
                item.native = native.id;
                native.reservation = item.saved.id;
            }
        }

        for (auto& item : reservedLights) {
            auto native = StateById(item.native);
            bool active = false;
            if (native) {
                native->reservation = item.saved.id;
                Get(lightApi.getActiveInHierarchy, Call(lightApi.getGameObject, native->light), active);
                native->standby = !active;
            }
            auto substitute = StateById(item.substitute);
            if (allowReplacements && !active && !substitute && (item.enabledLocked || !native) &&
                (retryCreation || item.substitute != -1)) {
                substitute = CreateLight(item.saved);
                item.substitute = substitute ? substitute->id : -1;
                if (!substitute) lightingStatus = "Could not recreate reserved light: " + item.saved.key.name;
            }
            if (substitute) {
                substitute->reservation = item.saved.id;
                substitute->standby = active || (native && !item.enabledLocked);
                if (!substitute->standby) {
                    bool visible = true;
                    if (Get(lightApi.getActiveInHierarchy, substitute->gameObject, visible) && !visible)
                        Set(lightApi.setActive, substitute->gameObject, true);
                }
            }
        }
    }

    void RefreshReservedLights() {
        if (activeSceneKnown && SceneHandle() != activeSceneHandle) {
            RescanLights();
            return;
        }
        // For a fully bound rig the only changes relevant between full scans
        // are destruction and activation. Avoid a scene-wide search every frame.
        for (const auto& item : reservedLights) {
            auto native = StateById(item.native);
            auto substitute = StateById(item.substitute);
            if ((!native && mv_session::CanCreateReplacements()) || (native && !Alive(native->light)) ||
                (substitute && !Alive(substitute->light))) {
                RescanLights(false);
                return;
            }
        }
        MaintainReservations(false);
    }

    void ApplyLights(Il2CppObject* camera) {
        for (auto& state : lights) {
            if (!Alive(state.light)) continue;
            const auto* reserved = ReservationById(state.reservation);
            Drive(state.enabledState, getEnabled, lightApi.setEnabled, state.light, reserved && (reserved->enabledLocked || state.owned),
                [&](bool) { return reserved->saved.enabled && !(state.owned && state.standby); });
            if (state.standby) continue;
            const auto edit = EffectiveLightEdit(state, reserved);
            Drive(state.color, getColor, setColor, state.light, edit.colorOn, [&](Color_t) { return edit.color; });
            Drive(state.intensity, getIntensity, setIntensity, state.light,
                edit.mode != LightIntensityMode::Game || edit.limits.enabled(),
                [&](float original) { return edit.effectiveIntensity(original); });
            if (edit.positionOn || state.position.wrote || edit.directionOn || state.rotation.wrote)
                state.transform = Call(getTransform, state.light);
            Quaternion_t rotation{};
            if (edit.directionOn) rotation = EulerRotation(edit);
            bool rotationKnown = rotation.x || rotation.y || rotation.z || rotation.w;
            if (edit.directionOn && edit.relative) {
                Quaternion_t cameraRotation{};
                rotationKnown = rotationKnown && CameraRotation(camera, cameraRotation);
                if (rotationKnown) rotation = Mul(cameraRotation, rotation);
            }
            if (!edit.directionOn || rotationKnown)
                Drive(state.rotation, getRotation, setRotation, state.transform, edit.directionOn, [&](Quaternion_t) { return rotation; });
            Drive(state.position, lightApi.getPosition, lightApi.setPosition, state.transform, edit.positionOn, [&](Vector3_t) { return edit.position; });
            Drive(state.range, lightApi.getRange, lightApi.setRange, state.light, edit.rangeOn, [&](float) { return edit.range; });
            Drive(state.innerAngle, lightApi.getInnerAngle, lightApi.setInnerAngle, state.light, edit.coneOn, [&](float) { return edit.innerAngle; });
            Drive(state.outerAngle, lightApi.getOuterAngle, lightApi.setOuterAngle, state.light, edit.coneOn, [&](float) { return edit.outerAngle; });
        }
    }

    void ReadOut() {
        std::vector<LightRow> rows;
        std::map<int, std::string> sources;
        auto sun = Call(rsSun, nullptr);
        int main = -1;
        float brightest = 0;
        for (auto& state : lights) {
            if (!Alive(state.light)) continue;
            const auto* reserved = ReservationById(state.reservation);
            if (state.standby) {
                if (state.owned) continue;
                auto substitute = reserved ? StateById(reserved->substitute) : nullptr;
                if (substitute && !substitute->standby && Alive(substitute->light)) continue;
            }
            state.transform = Call(getTransform, state.light);
            LightRow row;
            Get(lightApi.getActiveInHierarchy, state.gameObject, row.hierarchyActive);
            row.key = reserved ? reserved->saved.key : state.key;
            if (reserved) row.edit = reserved->saved.edit;
            row.id = reserved ? reserved->saved.id : state.id;
            row.reserved = reserved != nullptr;
            row.owned = state.owned;
            auto source = mv_session::SourceFor(state.light);
            if (!source.empty()) sources.emplace(row.id, std::move(source));
            Get(getEnabled, state.light, row.enabled);
            row.color = state.color.wrote ? state.color.game : Color_t{};
            if (!state.color.wrote) Get(getColor, state.light, row.color);
            row.intensity = state.intensity.wrote ? state.intensity.game : 0.0f;
            if (!state.intensity.wrote) Get(getIntensity, state.light, row.intensity);
            row.range = state.range.wrote ? state.range.game : 0.0f;
            if (!state.range.wrote) Get(lightApi.getRange, state.light, row.range);
            row.innerAngle = state.innerAngle.wrote ? state.innerAngle.game : 0.0f;
            if (!state.innerAngle.wrote) Get(lightApi.getInnerAngle, state.light, row.innerAngle);
            row.outerAngle = state.outerAngle.wrote ? state.outerAngle.game : 0.0f;
            if (!state.outerAngle.wrote) Get(lightApi.getOuterAngle, state.light, row.outerAngle);
            row.position = state.position.wrote ? state.position.game : Vector3_t{};
            if (!state.position.wrote) Get(lightApi.getPosition, state.transform, row.position);
            Get(getEuler, state.transform, row.euler);
            if (row.key.type == Directional && row.enabled && row.hierarchyActive) {
                if (state.light == sun) { main = static_cast<int>(rows.size()); brightest = FLT_MAX; }
                else if (row.intensity > brightest) { main = static_cast<int>(rows.size()); brightest = row.intensity; }
            }
            rows.push_back(std::move(row));
        }
        if (main >= 0) rows[main].main = true;
        // Keep the editable preset entry visible and copyable even while Unity
        // is between scenes or a replacement can't be constructed this frame.
        for (const auto& item : reservedLights) {
            if (std::none_of(rows.begin(), rows.end(), [&](const LightRow& row) { return row.id == item.saved.id; })) {
                rows.push_back(item.saved);
                rows.back().reserved = true;
                rows.back().waiting = true;
            }
        }
        Ambient next;
        Get(rsMode, nullptr, next.mode); Get(rsSky, nullptr, next.sky); Get(rsEquator, nullptr, next.equator);
        Get(rsGround, nullptr, next.ground); Get(rsIntensity, nullptr, next.intensity);
        if (Alive(sun)) next.sun = NameOf(sun);
        lightSources = std::move(sources);
        lightRows = std::move(rows); ambient = std::move(next);
    }
}

// Keep native bindings separate from reserved values. Only plugin-created
// GameObjects are destroyed on release.
void ReleaseRemovedReservations() {
    lights.erase(std::remove_if(lights.begin(), lights.end(), [](LightState& state) {
        if (!state.reservation || ReservationById(state.reservation)) return false;
        if (state.owned) {
            DestroyOwned(state);
            return true;
        }
        RestoreLight(state);
        state.reservation = 0;
        state.standby = false;
        return false;
    }), lights.end());
}

void ReleaseLight(int id) {
    std::erase_if(reservedLights, [id](const ReservedLight& reservation) { return reservation.saved.id == id; });
    ReleaseRemovedReservations();
}

void EditLight(const LightRecord& row, const LightEdit& edit) {
    if (!OnMainThread()) return;
    if (auto reserved = ReservationById(row.id)) {
        reserved->saved.edit = edit;
        if (!reserved->enabledLocked && !HasLightEdit(edit)) ReleaseLight(row.id);
    }
    else if (HasLightEdit(edit)) {
        auto state = StateById(row.id);
        auto& reservation = reservedLights.emplace_back(ReservedLight{row, row.key,
            state ? state->id : 0});
        reservation.saved.edit = edit;
        reservation.saved.enabled = row.enabled && row.hierarchyActive;
        MaintainReservations(true);
    }
}

LightEdit AvailablePasteFields(const LightRecord& row, const LightKey& destination) {
    auto edit = row.edit;
    if (SharesDirectionalSettings(destination, true)) {
        if (pinnedDirectional.colorOn) edit.colorOn = false;
        if (pinnedDirectional.mode != LightIntensityMode::Game) edit.mode = LightIntensityMode::Game;
        if (pinnedDirectional.limits.enabled()) edit.limits = {};
        if (pinnedDirectional.directionOn) edit.directionOn = false;
    }
    return edit;
}

std::string PasteLights(const std::vector<LightRecord>& records, bool* accepted = nullptr) {
    const bool readyToPaste = OnMainThread() && RescanLights();
    if (accepted) *accepted = readyToPaste;
    if (!readyToPaste) return "Could not scan scene lights. Previous reservations kept.";

    // Expose one destination per reservation even when both a native light
    // and a standby substitute exist, or when its original has disappeared.
    std::vector<LightKey> sources, keys;
    std::vector<int> nativeIds;
    for (const auto& record : records) sources.push_back(record.key);
    for (const auto& item : reservedLights) keys.push_back(item.saved.key);
    for (const auto& state : lights) {
        if (state.owned || state.reservation) continue;
        keys.push_back(state.key);
        nativeIds.push_back(state.id);
    }
    const auto matches = MatchLightKeys(sources, keys);
    const auto reservedCount = reservedLights.size();
    int ambiguous = 0;
    for (size_t i = 0; i < records.size(); ++i) {
        const int match = matches[i];
        if (match == LightAmbiguous) { ++ambiguous; continue; }
        const auto& row = records[i];
        if (match >= 0 && static_cast<size_t>(match) < reservedCount) {
            auto& previous = reservedLights[match];
            FillUnlockedLightFields(previous.saved.edit, AvailablePasteFields(row, previous.nativeKey));
            if (!previous.enabledLocked) previous.saved.enabled = row.enabled;
            previous.enabledLocked = true;
            continue;
        }
        auto native = match >= 0 ? StateById(nativeIds[match - reservedCount]) : nullptr;
        const auto& key = native ? native->key : row.key;
        auto& item = reservedLights.emplace_back(ReservedLight{row, key,
            native ? native->id : 0, 0, true});
        item.saved.id = native ? native->id : nextLightId++;
        item.saved.edit = AvailablePasteFields(row, key);
        if (native) native->reservation = item.saved.id;
    }
    MaintainReservations(true);
    auto status = "Reserved " + std::to_string(reservedLights.size()) + " lights.";
    if (ambiguous) status += " Ambiguous entries skipped: " + std::to_string(ambiguous) + ".";
    const auto missing = std::count_if(reservedLights.begin(), reservedLights.end(),
        [](const ReservedLight& item) { return item.substitute == -1; });
    if (missing) status += " Waiting to create: " + std::to_string(missing) + ".";
    return status;
}

void ClearLights() {
    reservedLights.clear();
    ClearLightRuntime();
}

namespace {
