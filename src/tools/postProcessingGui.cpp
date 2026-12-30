#include "postProcessing.hpp"
#include "mvSession.hpp"
#include "imgui/imgui.h"
#include "imgui/imgui_internal.h"
#include <algorithm>
#include <array>
#include <charconv>
#include <cstring>
#include <string_view>
#include <type_traits>
#include <utility>

namespace post_processing {
namespace {
    struct NumberDraft {
        ImGuiID id = 0;
        std::array<char, 64> text{};
    };

    template<typename T>
    std::optional<T> InputNumber(T value, const NumberDraft& previous, NumberDraft& draft) {
        const auto id = ImGui::GetID("##value");
        std::array<char, 64> text{};
        if (previous.id == id) text = previous.text;
        else std::to_chars(text.data(), text.data() + text.size() - 1, value);

        const auto flags = ImGuiInputTextFlags_AutoSelectAll |
            (std::is_floating_point_v<T> ? ImGuiInputTextFlags_CharsScientific : ImGuiInputTextFlags_CharsDecimal);
        const bool changed = ImGui::InputText("##value", text.data(), text.size(), flags);
        if (ImGui::IsItemActive()) draft = {id, text};

        const auto begin = text.data() + (text.front() == '+');
        const auto end = text.data() + std::strlen(text.data());
        T typed{};
        const auto parsed = std::from_chars(begin, end, typed);
        if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
        // Keep a leading zero from taking effect while a decimal is being typed.
        if (typed == 0 ? ImGui::IsItemDeactivatedAfterEdit() : changed) return typed;
        return {};
    }

    void ParameterCell(const char* label) {
        ImGui::PushID(label);
        ImGui::TableNextRow();
        ImGui::TableSetColumnIndex(0);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(label);
        ImGui::TableSetColumnIndex(1);
        ImGui::SetNextItemWidth(-FLT_MIN);
    }

    template<typename Apply>
    void DrawParameters(const std::vector<Parameter>& parameters, const NumberDraft& previous,
        NumberDraft& draft, Apply apply) {
        if (parameters.empty()) {
            ImGui::TextDisabled("No editable parameters");
            return;
        }
        if (!ImGui::BeginTable("parameters", 2, ImGuiTableFlags_SizingStretchProp)) return;
        ImGui::TableSetupColumn("Parameter", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 1.5f);
        for (const auto& parameter : parameters) {
            ParameterCell(parameter.name.c_str());
            std::visit([&](auto value) {
                if constexpr (std::is_same_v<decltype(value), std::array<float, 4>>) {
                    if (ImGui::ColorEdit4("##value", value.data(),
                        ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR |
                        ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf))
                        apply(parameter.name, value);
                } else if (auto typed = InputNumber(value, previous, draft)) {
                    apply(parameter.name, *typed);
                }
            }, parameter.value);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    void DrawVolume(const Row& row, const NumberDraft& previous, NumberDraft& draft) {
        if (row.parameters.empty()) return;
        ImGui::PushID("volume");
        const float scale = ImGui::GetCurrentWindow()->FontWindowScale;
        ImGui::SetWindowFontScale(scale * 0.85f);
        const ImGuiID id = ImGui::GetID("expanded");
        auto* state = ImGui::GetStateStorage();
        bool expanded = state->GetBool(id);
        if (ImGui::SmallButton("Volume settings...")) {
            expanded = !expanded;
            state->SetBool(id, expanded);
        }
        if (expanded) {
            DrawParameters(row.parameters, previous, draft,
                [&](const std::string& name, ParameterValue value) { SetParameter(row.id, name, value); });
            if (ImGui::SmallButton("Reset volume")) ResetVolume(row.id);
        }
        ImGui::SetWindowFontScale(scale);
        ImGui::PopID();
    }

    void DrawProfile(const Row& row, const NumberDraft& previous, NumberDraft& draft) {
        for (const auto& component : row.components) {
            ImGui::PushID(component.id.c_str());
            bool on = component.on;
            if (ImGui::Checkbox("##component-on", &on)) SetComponentOn(row.id, component.id, on);
            ImGui::SameLine();
            const auto label = component.name + "###component";
            const bool expanded = ImGui::TreeNodeEx(label.c_str(), ImGuiTreeNodeFlags_NoTreePushOnOpen |
                ImGuiTreeNodeFlags_SpanAvailWidth);
            if (expanded) {
                ImGui::Indent();
                DrawParameters(component.parameters, previous, draft,
                    [&](const std::string& name, ParameterValue value) {
                        SetComponentParameter(row.id, component.id, name, value);
                    });
                ImGui::BeginDisabled(!component.edited);
                if (ImGui::SmallButton("Reset component")) ResetComponent(row.id, component.id);
                ImGui::EndDisabled();
                ImGui::Unindent();
            }
            ImGui::PopID();
        }
        DrawVolume(row, previous, draft);
    }

    void DrawCard(const Row& row, const NumberDraft& previous, NumberDraft& draft) {
        const auto type = std::string_view(row.type);
        const auto title = row.name + (type.ends_with("(PPv2)") ? " (PPv2)" : "");
        ImGui::PushID(row.id.c_str());
        if (ImGui::BeginTable("card", 1, ImGuiTableFlags_BordersOuter | ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableNextRow();
            ImGui::TableSetColumnIndex(0);
            const bool released = ImGui::SmallButton("Release");
            if (released) ToggleLock(row.id);
            ImGui::SameLine();
            ImGui::TextWrapped("%s", title.c_str());
            if (!row.source.empty() || !row.textures.empty() || !row.limitation.empty()) {
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                if (!row.source.empty()) ImGui::TextWrapped("%s", row.source.c_str());
                if (!row.textures.empty()) ImGui::TextWrapped("Main textures\n%s", row.textures.c_str());
                if (!row.limitation.empty()) ImGui::TextWrapped("%s", row.limitation.c_str());
                ImGui::PopStyleColor();
            }
            if (!released) {
                if (row.type == "Profile") DrawProfile(row, previous, draft);
                else DrawParameters(row.parameters, previous, draft,
                    [&](const std::string& name, ParameterValue value) { SetParameter(row.id, name, value); });
            }
            ImGui::EndTable();
        }
        ImGui::PopID();
        ImGui::Spacing();
    }
}

void DrawGui() {
    static NumberDraft draft;
    const auto previous = std::exchange(draft, {});
    bool open = enabled;
    if (!open) return;

    ImGui::SetNextWindowSize(ImVec2(540, 440), ImGuiCond_FirstUseEver);
    if (ImGui::Begin("Post-processing effects", &open)) {
        mv_session::DrawContext();
        DrawEffectSlots();
        auto rows = Rows();
        std::stable_partition(rows.begin(), rows.end(), [](const Row& row) { return row.type == "Profile"; });
        static std::string category;
        static bool activeOnly = false;
        static ImGuiTextFilter search;
        std::vector<std::string> categories;
        const auto addCategory = [&](const std::string& name) {
            if (!name.empty() && std::find(categories.begin(), categories.end(), name) == categories.end())
                categories.push_back(name);
        };
        addCategory(category);
        for (const auto& row : rows) {
            if (row.type == "Profile") addCategory("Profiles");
            addCategory(row.category);
        }
        if (!categories.empty()) {
            std::sort(categories.begin(), categories.end());
            ImGui::SetNextItemWidth(155.0f);
            if (ImGui::BeginCombo("##effect-category", category.empty() ? "All" : category.c_str())) {
                if (ImGui::Selectable("All", category.empty())) category.clear();
                for (const auto& item : categories) {
                    if (ImGui::Selectable(item.c_str(), category == item)) category = item;
                }
                ImGui::EndCombo();
            }
            if (std::ranges::any_of(rows, &Row::mvCue)) {
                ImGui::SameLine();
                ImGui::Checkbox("Active or locked only", &activeOnly);
            }
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        if (ImGui::InputTextWithHint("##effect-search", "Search effects, sources and textures",
            search.InputBuf, sizeof(search.InputBuf))) search.Build();
        const auto visible = [&](const Row& row) {
            if (activeOnly && row.mvCue && !row.on && !row.locked) return false;
            if (search.IsActive() && !search.PassFilter((row.name + "\n" + row.type + "\n" +
                row.source + "\n" + row.textures).c_str())) return false;
            if (category == "Profiles") return row.type == "Profile";
            return category.empty() || row.category == category;
        };
        bool lockChanged = false;
        const float rowHeight = ImGui::GetFrameHeight() + ImGui::GetStyle().CellPadding.y * 2.0f;
        const auto rowCount = std::count_if(rows.begin(), rows.end(), visible);
        const float tableHeight = std::min(rowHeight * (rowCount + 1), ImGui::GetContentRegionAvail().y * 0.48f);
        if (ImGui::BeginTable("effects", 3, ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV |
            ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY | ImGuiTableFlags_SizingStretchProp,
            ImVec2(0.0f, std::max(rowHeight, tableHeight)))) {
            ImGui::TableSetupScrollFreeze(0, 1);
            ImGui::TableSetupColumn("Effect name/path", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            ImGui::TableSetupColumn("On/off", ImGuiTableColumnFlags_WidthFixed);
            ImGui::TableHeadersRow();

            ImGui::PushStyleVar(ImGuiStyleVar_SelectableTextAlign, ImVec2(0.0f, 0.5f));
            for (const auto& row : rows) {
                if (!visible(row)) continue;
                ImGui::PushID(row.id.c_str());
                ImGui::TableNextRow();
                ImGui::TableSetColumnIndex(2);
                bool on = row.on;
                ImGui::BeginDisabled(!row.locked || row.readOnly);
                if (ImGui::Checkbox("##on", &on)) SetOn(row.id, on);
                ImGui::EndDisabled();
                const bool checkboxHovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);

                ImGui::TableSetColumnIndex(1);
                ImGui::AlignTextToFramePadding();
                ImGui::TextUnformatted(row.type.c_str());

                ImGui::TableSetColumnIndex(0);
                // The controls establish a text baseline. Start the full-height hit box at the cell top.
                ImGui::SetCursorPosY(ImGui::GetCursorPosY() - ImGui::GetStyle().FramePadding.y);
                const auto label = row.name + "###lock";
                if (ImGui::Selectable(label.c_str(), row.locked, ImGuiSelectableFlags_SpanAllColumns,
                    ImVec2(0.0f, ImGui::GetFrameHeight())) && !checkboxHovered && !row.readOnly) {
                    ToggleLock(row.id);
                    lockChanged = true;
                }
                if (!row.limitation.empty() && (checkboxHovered || ImGui::IsItemHovered())) {
                    ImGui::SetTooltip("%s", row.limitation.c_str());
                } else if ((!row.textures.empty() || row.category == "Texture") && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)) {
                    ImGui::BeginTooltip();
                    ImGui::PushTextWrapPos(ImGui::GetFontSize() * 34.0f);
                    ImGui::TextUnformatted(row.name.c_str());
                    if (!row.source.empty()) ImGui::TextUnformatted(row.source.c_str());
                    if (!row.textures.empty()) ImGui::Text("Main textures\n%s", row.textures.c_str());
                    ImGui::PopTextWrapPos();
                    ImGui::EndTooltip();
                } else if ((ImGui::TableGetColumnFlags(0) & ImGuiTableColumnFlags_IsHovered) && ImGui::IsItemHovered(ImGuiHoveredFlags_DelayNormal)
                    && ImGui::CalcTextSize(row.name.c_str()).x > ImGui::GetContentRegionAvail().x) {
                    ImGui::SetTooltip("%s", row.name.c_str());
                }
                ImGui::PopID();
            }
            ImGui::PopStyleVar();
            ImGui::EndTable();
        }

        if (lockChanged) rows = Rows();
        ImGui::Separator();
        const auto lockedCount = std::count_if(rows.begin(), rows.end(), [](const Row& row) { return row.locked; });
        ImGui::Text("Locked effects (%d)", static_cast<int>(lockedCount));
        if (ImGui::BeginChild("locked-effects")) {
            bool hasLockedRows = false;
            for (const auto& row : rows) {
                if (!row.locked) continue;
                hasLockedRows = true;
                DrawCard(row, previous, draft);
            }
            if (!hasLockedRows) ImGui::TextDisabled("Click an effect row to edit its parameters.");
        }
        ImGui::EndChild();
    }
    ImGui::End();
    if (!open) enabled = false;
}
}
