#pragma once
#include <stdinclude.hpp>
#include "postProcessing.hpp"
#include "mvSession.hpp"
#include <string_view>

namespace post_processing {
    struct ParameterField {
        FieldInfo *field, *value, *minimum, *maximum;
        void* parameterClass;
        enum { Float, Integer, Color } kind;
    };

    struct TextureField {
        FieldInfo *field, *value;
        void* parameterClass;
    };
    struct ParameterFields {
        std::vector<ParameterField> values;
        std::vector<TextureField> textures;
    };

    inline ParameterFields DiscoverParameterFields(void* klass, void* parameterBase, const char* valueName) {
        ParameterFields fields;
        if (!parameterBase || !il2cpp_class_get_fields) return fields;
        auto corlib = il2cpp_get_corlib();
        auto floatType = il2cpp_class_from_name(corlib, "System", "Single");
        auto intType = il2cpp_class_from_name(corlib, "System", "Int32");
        auto colorType = il2cpp_symbols::get_class("UnityEngine.CoreModule.dll", "UnityEngine", "Color");
        auto textureType = il2cpp_symbols::get_class("UnityEngine.CoreModule.dll", "UnityEngine", "Texture");
        for (; klass; klass = il2cpp_class_get_parent(klass)) {
            const bool paraffin = std::string_view(il2cpp_class_get_name(klass)) == "Paraffin";
            void* iterator = nullptr;
            while (auto field = il2cpp_class_get_fields(klass, &iterator)) {
                if (field->type->attrs & 0x10) continue; // static
                auto wrapper = il2cpp_class_from_il2cpp_type(field->type);
                if (!wrapper || !il2cpp_class_is_assignable_from(parameterBase, wrapper)) continue;
                auto value = il2cpp_class_get_field_from_name(wrapper, valueName);
                if (!value || (value->type->attrs & 0x10)) continue;
                auto type = il2cpp_class_from_il2cpp_type(value->type);
                if (type && textureType && il2cpp_class_is_assignable_from(textureType, type)) {
                    fields.textures.push_back({field, value, wrapper});
                    continue;
                }
                if (!paraffin && (field->type->attrs & 0x07) != 0x06) continue; // public
                if (!type || (type != floatType && type != intType && type != colorType)) continue;
                auto bound = [&](const char* name) -> FieldInfo* {
                    if (type == colorType) return nullptr;
                    auto limit = il2cpp_class_get_field_from_name(wrapper, name);
                    return limit && !(limit->type->attrs & 0x10) && il2cpp_class_from_il2cpp_type(limit->type) == type
                        ? limit : nullptr;
                };
                fields.values.push_back({field, value, bound("min"), bound("max"), wrapper,
                    type == floatType ? ParameterField::Float : type == intType ? ParameterField::Integer : ParameterField::Color});
            }
        }
        return fields;
    }

    // A lock follows the input slot even when the timeline replaces its image.
    // Suppress only this source's override during interpolation. Never retain a
    // managed texture, edit a shared asset, or clear another volume's input.
    template<class Name, class Mute>
    void SampleTextures(const ParameterFields& fields, Il2CppObject* object, FieldInfo* overrideState,
        const Row& profile, const std::string& component, bool active, bool urp, Name name, Mute mute) {
        using namespace il2cpp_symbols;
        for (const auto& field : fields.textures) {
            auto wrapper = read_field<Il2CppObject*>(object, field.field);
            if (!wrapper || !il2cpp_class_is_assignable_from(field.parameterClass, wrapper->klass)) continue;
            auto texture = read_field<Il2CppObject*>(wrapper, field.value);
            const bool mv = mv_session::CurrentMode() == mv_session::Mode::MV;
            if (!texture && !mv) continue;
            auto label = texture ? name(texture) : std::string{};
            const auto slot = component + "/" + field.field->name;
            Row row{"Texture/" + profile.id + "/" + slot,
                label.empty() ? field.field->name : std::move(label), component + " texture"};
            row.category = "Texture";
            row.source = profile.name + " / " + component + " / " + field.field->name;
            if (!texture) row.source += " (unassigned)";
            row.owner = (urp ? "URP/" : "PPv2/") + profile.owner + "/" +
                profile.name.substr(0, profile.name.rfind(" #")) + "/" + slot;
            row.mvCue = mv;
            const bool on = texture && active && read_field<bool>(wrapper, overrideState);
            if (ObserveScene(std::move(row), on, urp) == false && on) mute(wrapper);
        }
    }

    inline Parameter ReadParameter(const ParameterField& field, Il2CppObject* wrapper) {
        using namespace il2cpp_symbols;
        Parameter parameter{field.field->name};
        auto read = [&]<typename T>() {
            parameter.value = read_field<T>(wrapper, field.value);
            if (field.minimum) parameter.minimum = static_cast<float>(read_field<T>(wrapper, field.minimum));
            if (field.maximum) parameter.maximum = static_cast<float>(read_field<T>(wrapper, field.maximum));
        };
        switch (field.kind) {
        case ParameterField::Float:   read.operator()<float>(); break;
        case ParameterField::Integer: read.operator()<int>(); break;
        case ParameterField::Color:   parameter.value = read_field<std::array<float, 4>>(wrapper, field.value); break;
        }
        return parameter;
    }

    inline void WriteParameter(const ParameterField& field, Il2CppObject* wrapper, const ParameterValue& value) {
        std::visit([&](const auto& data) { il2cpp_symbols::write_field(wrapper, field.value, data); }, value);
    }
}
