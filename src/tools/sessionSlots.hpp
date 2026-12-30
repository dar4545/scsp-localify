#pragma once
#include "mvSession.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include <array>
#include <optional>
#include <utility>

inline void DrawSessionSlotsNote() {
    const float scale = ImGui::GetCurrentWindow()->FontWindowScale;
    ImGui::SetWindowFontScale(scale * 0.85f);
    ImGui::TextDisabled("Saved slots are cleared when the game restarts.");
    ImGui::SetWindowFontScale(scale);
}

template<class T>
class SessionSlots {
    struct Slot {
        std::string label;
        std::optional<T> value;
    };
    std::array<Slot, 10> slots;
    size_t selected = 0;

    std::string Label(size_t index) const {
        return slots[index].value ? slots[index].label : "slot " + std::to_string(index + 1);
    }
public:
    size_t Selected() const { return selected; }
    const T* Current() const {
        const auto& value = slots[selected].value;
        return value ? &*value : nullptr;
    }
    void Save(size_t index, T value) {
        auto base = mv_session::CurrentMvId();
        auto label = base;
        int suffix = 0;
        auto taken = [&] {
            for (size_t i = 0; i < slots.size(); ++i)
                if (i != index && slots[i].value && slots[i].label == label) return true;
            return false;
        };
        while (taken()) label = base + "_" + std::to_string(suffix++);
        slots[index] = {std::move(label), std::move(value)};
    }
    void Save(T value) { Save(selected, std::move(value)); }
    void DrawSelector(const char* id) {
        ImGui::SetNextItemWidth(118.0f);
        if (!ImGui::BeginCombo(id, Label(selected).c_str(), ImGuiComboFlags_HeightLarge)) return;
        for (size_t i = 0; i < slots.size(); ++i) {
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Selectable(Label(i).c_str(), i == selected)) selected = i;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("slot %d", static_cast<int>(i + 1));
            if (i == selected) ImGui::SetItemDefaultFocus();
            ImGui::PopID();
        }
        ImGui::EndCombo();
    }
};
