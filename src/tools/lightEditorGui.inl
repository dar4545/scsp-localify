float SignedLightAngle(float degrees) {
    return std::remainder(degrees, 360.0f);
}

const char* IntensityModeName(LightIntensityMode mode) {
    switch (mode) {
    case LightIntensityMode::Game: return "Game";
    case LightIntensityMode::Fixed: return "Fixed";
    case LightIntensityMode::Ratio: return "Ratio";
    default: return "?";
    }
}

bool DrawIntensityLimits(IntensityLimits& limits) {
    const auto width = ImGui::CalcItemWidth() * 0.4f;
    auto input = [&](const char* label, float& value, float lower, float upper) {
        ImGui::SetNextItemWidth(width);
        float typed = value;
        bool changed = ImGui::InputFloat(label, &typed, 0, 0, "%.3f") && std::isfinite(typed);
        if (changed) value = std::clamp(typed, lower, upper);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("Limits apply after fixed intensity or ratio. Min 0 and max 100 disable their respective limits.");
        return changed;
    };
    bool changed = input("Min intensity", limits.minimum, 0, limits.maximum);
    ImGui::SameLine();
    changed |= input("Max intensity", limits.maximum, limits.minimum, 100);
    return changed;
}

void DrawDirectionalControls() {
    ImGui::PushID("pinnedDirectional");
    ImGui::SeparatorText("Shared directional settings");
    ImGui::Checkbox("Reserved lights only", &pinnedToReservations);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("Limit these shared controls to reserved directional lights.");
    char filter[128];
    strncpy_s(filter, directionalFilter.c_str(), _TRUNCATE);
    if (ImGui::InputText("Only lights named like", filter, sizeof filter)) directionalFilter = filter;

    auto& edit = pinnedDirectional;
    ImGui::Checkbox("##colorOn", &edit.colorOn);
    ImGui::SameLine();
    ImGui::ColorEdit3("Color", &edit.color.r, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR);
    bool fixed = edit.mode == LightIntensityMode::Fixed;
    if (ImGui::Checkbox("##fixed", &fixed)) edit.mode = fixed ? LightIntensityMode::Fixed : LightIntensityMode::Game;
    ImGui::SameLine();
    ImGui::DragFloat("Intensity", &edit.intensity, 0.01f, 0.0f, FLT_MAX, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    bool ratio = edit.mode == LightIntensityMode::Ratio;
    if (ImGui::Checkbox("##ratio", &ratio)) edit.mode = ratio ? LightIntensityMode::Ratio : LightIntensityMode::Game;
    ImGui::SameLine();
    ImGui::SliderFloat("Intensity Ratio", &edit.ratio, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    DrawIntensityLimits(edit.limits);
    ImGui::Checkbox("##directionOn", &edit.directionOn);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.5f);
    ImGui::SliderFloat("Yaw", &edit.yaw, -180.0f, 180.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(ImGui::CalcItemWidth() * 0.5f);
    ImGui::SliderFloat("Pitch", &edit.pitch, -90.0f, 90.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
    ImGui::Checkbox("Direction follows the camera", &edit.relative);
    ImGui::PopID();
}

void DrawStageLightEffects() {
    auto effects = post_processing::StageLightRows();
    if (effects.empty() || !ImGui::CollapsingHeader("Stage light effects", ImGuiTreeNodeFlags_DefaultOpen)) return;
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("These stage effects share locks and slots with the Post-processing panel.");
    const float height = ImGui::GetFrameHeightWithSpacing() * static_cast<float>(std::min<size_t>(effects.size() + 1, 6));
    if (!ImGui::BeginTable("stage-light-effects", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable |
            ImGuiTableFlags_ScrollY | ImGuiTableFlags_BordersInnerV, ImVec2(0, height))) return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Effect", ImGuiTableColumnFlags_WidthStretch);
    ImGui::TableSetupColumn("Type", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("Lock", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableSetupColumn("On/off", ImGuiTableColumnFlags_WidthFixed);
    ImGui::TableHeadersRow();
    for (auto& effect : effects) {
        ImGui::PushID(effect.id.c_str());
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(effect.name.c_str());
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", effect.limitation.empty() ? effect.source.c_str() : effect.limitation.c_str());
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(effect.type == "Stage effect" ? "Renderer" : effect.type.c_str());
        ImGui::TableNextColumn();
        if (ImGui::Checkbox("##locked", &effect.locked)) post_processing::ToggleLock(effect.id);
        ImGui::TableNextColumn();
        ImGui::BeginDisabled(!effect.locked);
        if (ImGui::Checkbox("##on", &effect.on)) post_processing::SetOn(effect.id, effect.on);
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    ImGui::EndTable();
}

void DrawLightEditor(const std::vector<LightRow>& rows) {
    static int selectedId = -1;

    ImGui::SeparatorText("Scene lights");
    if (ImGui::BeginTable("lights", 6,
        ImGuiTableFlags_RowBg | ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_SizingStretchProp |
        ImGuiTableFlags_ScrollY, ImVec2(0, ImGui::GetTextLineHeightWithSpacing() * 9.0f))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 2.0f);
        ImGui::TableSetupColumn("Type");
        ImGui::TableSetupColumn("State");
        ImGui::TableSetupColumn("Color");
        ImGui::TableSetupColumn("Intensity");
        ImGui::TableSetupColumn("Rotation");
        ImGui::TableHeadersRow();
        for (const auto& row : rows) {
            ImGui::PushID(row.id);
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            std::string name = row.key.name.empty() ? "(unnamed)" : row.key.name;
            if (row.key.ordinal) name += " [" + std::to_string(row.key.ordinal) + "]";
            if (ImGui::Selectable(name.c_str(), selectedId == row.id, ImGuiSelectableFlags_SpanAllColumns)) selectedId = row.id;
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", row.key.path.c_str());
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(LightTypeName(row.key.type));
            ImGui::TableNextColumn();
            const char* status = row.waiting ? "waiting" : !row.hierarchyActive ? "inactive" : row.enabled ? "on" : "off";
            ImGui::Text("%s%s%s%s", status, row.main ? ", main" : "",
                row.owned ? ", owned" : "", row.reserved ? ", reserved" : "");
            ImGui::TableNextColumn();
            ImGui::ColorButton("##color", ImVec4(row.color.r, row.color.g, row.color.b, 1.0f),
                ImGuiColorEditFlags_NoTooltip, ImVec2(14, 14));
            ImGui::SameLine();
            ImGui::Text("%.2f %.2f %.2f", row.color.r, row.color.g, row.color.b);
            ImGui::TableNextColumn();
            ImGui::Text("%.3f", row.intensity);
            ImGui::TableNextColumn();
            ImGui::Text("%.1f, %.1f, %.1f", row.euler.x, row.euler.y, row.euler.z);
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    DrawStageLightEffects();
    auto selected = std::find_if(rows.begin(), rows.end(), [&](const LightRow& row) { return row.id == selectedId; });
    if (selected == rows.end() || ImGui::Button("Shared directional settings")) {
        selectedId = -1;
        DrawDirectionalControls();
        return;
    }

    ImGui::SeparatorText(selected->key.name.empty() ? "Selected light" : selected->key.name.c_str());
    if (auto source = lightSources.find(selectedId); source != lightSources.end())
        ImGui::TextWrapped("Source: %s", source->second.c_str());
    else ImGui::TextDisabled("%s", selected->waiting ? "Source: reserved light" : "Source: scene light");
    ImGui::PushID(selectedId);
    if (selected->reserved && ImGui::SmallButton("Release this light")) {
        lightCommands.emplace_back([id = selectedId](Il2CppObject*) { ReleaseLight(id); });
        ImGui::PopID();
        return;
    }
    LightEdit edit = selected->edit;
    bool changed = false;

    if (ImGui::Checkbox("##colorOn", &edit.colorOn)) {
        if (edit.colorOn) edit.color = selected->color;
        changed = true;
    }
    ImGui::SameLine();
    Color_t shownColor = edit.colorOn ? edit.color : selected->color;
    ImGui::BeginDisabled(!edit.colorOn);
    if (ImGui::ColorEdit3("Color", &shownColor.r, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) {
        edit.color = shownColor;
        changed = true;
    }
    ImGui::EndDisabled();

    if (ImGui::BeginCombo("Intensity", IntensityModeName(edit.mode))) {
        for (auto mode : { LightIntensityMode::Game, LightIntensityMode::Fixed, LightIntensityMode::Ratio }) {
            if (ImGui::Selectable(IntensityModeName(mode), edit.mode == mode)) {
                if (mode == LightIntensityMode::Fixed && edit.mode != mode) edit.intensity = selected->intensity;
                edit.mode = mode;
                changed = true;
            }
        }
        ImGui::EndCombo();
    }
    if (edit.mode == LightIntensityMode::Fixed)
        changed |= ImGui::DragFloat("Fixed intensity", &edit.intensity, 0.01f, 0.0f, FLT_MAX, "%.3f", ImGuiSliderFlags_AlwaysClamp);
    else if (edit.mode == LightIntensityMode::Ratio) {
        changed |= ImGui::SliderFloat("Intensity ratio", &edit.ratio, 0.0f, 1.0f, "%.3f", ImGuiSliderFlags_AlwaysClamp);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Multiplies this light's in-game intensity as it changes.");
    }

    constexpr int Spot = 0;
    constexpr int Directional = 1;
    constexpr int Point = 2;
    if (selected->key.type == Directional) changed |= DrawIntensityLimits(edit.limits);
    const bool hasDirection = selected->key.type == Directional || selected->key.type == Spot;
    const bool hasPosition = selected->key.type == Point || selected->key.type == Spot;
    if (hasDirection) {
        if (ImGui::Checkbox("Override direction", &edit.directionOn)) {
            if (edit.directionOn) {
                edit.yaw = SignedLightAngle(selected->euler.y);
                edit.pitch = SignedLightAngle(selected->euler.x);
                edit.roll = SignedLightAngle(selected->euler.z);
            }
            changed = true;
        }
        float yaw = SignedLightAngle(edit.directionOn ? edit.yaw : selected->euler.y);
        float pitch = SignedLightAngle(edit.directionOn ? edit.pitch : selected->euler.x);
        ImGui::BeginDisabled(!edit.directionOn);
        changed |= ImGui::Checkbox("Camera-relative", &edit.relative);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Off uses absolute world yaw and pitch.");
        if (ImGui::SliderFloat("Yaw", &yaw, -180.0f, 180.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
            edit.yaw = yaw;
            changed = true;
        }
        if (ImGui::SliderFloat("Pitch", &pitch, -90.0f, 90.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp)) {
            edit.pitch = pitch;
            changed = true;
        }
        ImGui::EndDisabled();
    }

    if (hasPosition) {
        if (ImGui::Checkbox("Override position", &edit.positionOn)) {
            if (edit.positionOn) edit.position = selected->position;
            changed = true;
        }
        Vector3_t position = edit.positionOn ? edit.position : selected->position;
        ImGui::BeginDisabled(!edit.positionOn);
        if (ImGui::DragFloat3("Position", &position.x, 0.01f)) {
            edit.position = position;
            changed = true;
        }
        ImGui::EndDisabled();

        if (ImGui::Checkbox("Override range", &edit.rangeOn)) {
            if (edit.rangeOn) edit.range = selected->range;
            changed = true;
        }
        float range = edit.rangeOn ? edit.range : selected->range;
        ImGui::BeginDisabled(!edit.rangeOn);
        if (ImGui::DragFloat("Range", &range, 0.1f, 0.0f, FLT_MAX, "%.2f", ImGuiSliderFlags_AlwaysClamp)) {
            edit.range = range;
            changed = true;
        }
        ImGui::EndDisabled();
    }

    if (selected->key.type == Spot) {
        if (ImGui::Checkbox("Override spot cone", &edit.coneOn)) {
            if (edit.coneOn) {
                edit.innerAngle = selected->innerAngle;
                edit.outerAngle = selected->outerAngle;
            }
            changed = true;
        }
        float innerAngle = edit.coneOn ? edit.innerAngle : selected->innerAngle;
        float outerAngle = edit.coneOn ? edit.outerAngle : selected->outerAngle;
        ImGui::BeginDisabled(!edit.coneOn);
        if (ImGui::SliderFloat("Inner angle", &innerAngle, 0.0f, 179.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp)) {
            edit.innerAngle = innerAngle;
            edit.outerAngle = std::max(edit.outerAngle, edit.innerAngle);
            changed = true;
        }
        if (ImGui::SliderFloat("Outer angle", &outerAngle, 0.0f, 179.0f, "%.1f deg", ImGuiSliderFlags_AlwaysClamp)) {
            edit.outerAngle = outerAngle;
            edit.innerAngle = std::min(edit.innerAngle, edit.outerAngle);
            changed = true;
        }
        ImGui::EndDisabled();
    }

    if (changed) {
        QueueLightEdit(selectedId, edit);
    }
    ImGui::PopID();
}

void DrawPersonalLight() {
    std::map<int, std::optional<int>> ordered;
    for (const auto& [index, position] : personalPositions) ordered.emplace(position, index);
    for (const auto& [position, edit] : personalOverrides)
        if (edit.on) ordered.try_emplace(position, std::nullopt);
    char header[64];
    const auto count = ordered.empty() ? personal.size() : ordered.size();
    snprintf(header, sizeof header, "Personal light  [%d]###personal", static_cast<int>(count));
    if (!ImGui::CollapsingHeader(header)) return;
    if (!personalOriginal) ImGui::TextDisabled("Unavailable in this game version.");
    ImGui::Checkbox("##personalOn", &personalOverride.on);
    ImGui::SameLine();
    constexpr auto colorFlags = ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR;
    ImGui::ColorEdit4("All characters", personalOverride.color, colorFlags);

    for (const auto& [position, index] : ordered) {
        const auto game = index ? personal.find(*index) : personal.end();
        auto label = "Position " + std::to_string(position);
        auto& edit = personalOverrides[position];
        if (!edit.on && game == personal.end()) {
            ImGui::TextDisabled("%s (waiting for game value)", label.c_str());
            continue;
        }
        if (!index) label += " (waiting)";
        const auto current = personalOverride.on || game == personal.end() ? PersonalColor(personalOverride) : game->second;
        ImGui::PushID(position);
        if (ImGui::Checkbox("##positionOn", &edit.on) && edit.on) {
            edit.color[0] = current.r;
            edit.color[1] = current.g;
            edit.color[2] = current.b;
            edit.color[3] = current.a;
        }
        if (ImGui::IsItemHovered()) ImGui::SetTooltip(index ? "Override this position's personal light color."
            : "This lock applies when the formation has this position.");
        ImGui::SameLine();
        float inherited[]{current.r, current.g, current.b, current.a};
        ImGui::BeginDisabled(!edit.on);
        ImGui::ColorEdit4(label.c_str(), edit.on ? edit.color : inherited, colorFlags);
        ImGui::EndDisabled();
        ImGui::PopID();
    }
    if (personalPositions.empty()) {
        for (const auto& [index, color] : personal)
            ImGui::Text("slot %d: %.2f %.2f %.2f %.2f", index, color.r, color.g, color.b, color.a);
    }
}
