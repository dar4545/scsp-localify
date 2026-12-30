#pragma once
#include <array>
#include <atomic>
#include <optional>
#include <map>
#include <set>
#include <string>
#include <variant>
#include <vector>

namespace post_processing {
    using ParameterValue = std::variant<float, int, std::array<float, 4>>;
    struct Parameter {
        std::string name;
        ParameterValue value;
        std::optional<float> minimum, maximum;
        bool overridden = false;
    };
    struct Component {
        std::string id, name;
        bool on = false;
        std::vector<Parameter> parameters;
        bool edited = false;
        void* runtimeClass = nullptr; // IL2CPP type metadata only, never a scene object.
        bool partial = false;
    };
    struct Row {
        std::string id, name, type;
        bool on = false, locked = false;
        std::string limitation;
        std::vector<Parameter> parameters;
        std::vector<Component> components;
        std::string source, category;
        bool readOnly = false;
        std::string owner;
        bool stageLighting = false;
        bool mvCue = false;
        std::string textures;
    };

    // Keep the game's original names for timeline lookups, locks and slots.
    inline std::string EffectLabel(const std::string& name) {
        if (name.starts_with("ef_Lv_") || name.starts_with("tx_Lv_")) {
            auto end = name.find_first_not_of("0123456789", 6);
            if (end != std::string::npos && end > 6 && name[end] == '_' && end + 1 < name.size())
                return name.substr(end + 1) + "_" + name.substr(0, end);
        }
        return name;
    }
    struct ComponentEdit {
        std::optional<bool> on;
        std::map<std::string, ParameterValue> values;
        std::set<std::string> disabledOverrides;
    };
    struct ProfileEdits {
        bool on = true;
        std::map<std::string, ParameterValue> volume;
        std::map<std::string, ComponentEdit> components;
    };
    std::optional<ProfileEdits> GetProfileEdits(const std::string& id);
    bool NeedsProfileBinding();
    void BindProfiles(const std::vector<Row>& sources, bool urp);
    std::optional<bool> ObserveScene(Row row, bool nativeOn, bool requiresUrpPass = false);
    void ObserveProfile(Row row, bool active, bool requiresUrpPass);
    void* TargetCamera();
    extern std::atomic<bool> enabled;
    std::vector<Row> Rows();
    void ToggleLock(const std::string& id);
    std::vector<Row> StageLightRows();
    void SetOn(const std::string& id, bool on);
    void SetParameter(const std::string& id, const std::string& name, ParameterValue value);
    void SetComponentOn(const std::string& id, const std::string& component, bool on);
    void SetComponentParameter(const std::string& id, const std::string& component, const std::string& name, ParameterValue value);
    void ResetComponent(const std::string& id, const std::string& component);
    void ResetVolume(const std::string& id);
    void UpdateSceneEffects();
    void DrawGui();
    void DrawEffectSlots();
    std::vector<Row> PastedProfiles();
    void CleanPastedProfiles();

    void Install();
    void InstallUrp();
    void InstallLegacy();
    void ResetLegacyProfiles();
    void SetBaseCamera(void* camera);
    void BeginFrame();
    void FinishCamera();
    bool WantsFrame();
    bool IsTargetCamera(void* camera);
    void ConfirmUrpPass();
    void Report(const std::string& id, bool effectiveOn, const char* limitation = nullptr);
}
