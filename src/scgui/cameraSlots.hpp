#pragma once

#include <camera/cameraMotion.hpp>
#include <rapidjson/document.h>
#include <rapidjson/encodedstream.h>
#include <rapidjson/istreamwrapper.h>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace SCGUILoop {
	struct FreeCamState {
		bool hasData = false;
		std::string name = "";
		float fov = 0.0f;
		struct { float x, y, z; } pos = { 0,0,0 };
		struct { float x, y, z; } lookAt = { 0,0,0 };
		bool overwriteClipPlane = false;
		float nearClipPlane = 0;
		float farClipPlane = 2;
	};

	inline rapidjson::Value SerializeFreeCamState(const FreeCamState& state, rapidjson::Document::AllocatorType& allocator) {
		rapidjson::Value obj(rapidjson::kObjectType);
		obj.AddMember("hasData", rapidjson::Value(state.hasData), allocator);
		if (!state.name.empty()) {
			obj.AddMember("name", rapidjson::Value(state.name.c_str(), allocator), allocator);
		}
		if (state.hasData) {
			obj.AddMember("fov", rapidjson::Value(state.fov), allocator);

			rapidjson::Value valPos(rapidjson::kArrayType);
			valPos.PushBack(state.pos.x, allocator);
			valPos.PushBack(state.pos.y, allocator);
			valPos.PushBack(state.pos.z, allocator);
			obj.AddMember("pos", valPos, allocator);

			rapidjson::Value valLookAt(rapidjson::kArrayType);
			valLookAt.PushBack(state.lookAt.x, allocator);
			valLookAt.PushBack(state.lookAt.y, allocator);
			valLookAt.PushBack(state.lookAt.z, allocator);
			obj.AddMember("lookAt", valLookAt, allocator);

			if (state.overwriteClipPlane) {
				obj.AddMember("overwriteClipPlane", rapidjson::Value(true), allocator);
				obj.AddMember("nearClipPlane", rapidjson::Value(state.nearClipPlane), allocator);
				obj.AddMember("farClipPlane", rapidjson::Value(state.farClipPlane), allocator);
			}
		}
		return obj;
	}
	inline bool DeserializeFreeCameraState(const rapidjson::Value& v, FreeCamState* output, std::string* error) {
		const auto isNumber = [](const rapidjson::Value& value) {
			return value.IsNumber() && std::isfinite(value.GetFloat());
		};
		const auto isVector = [&](const rapidjson::Value& value) {
			return value.IsArray() && value.Size() == 3 &&
				isNumber(value[0]) && isNumber(value[1]) && isNumber(value[2]);
		};
		if (!v.IsObject() || !v.HasMember("hasData") || !v["hasData"].IsBool() ||
			(v.HasMember("name") && !v["name"].IsString()) ||
			(v.HasMember("overwriteClipPlane") && !v["overwriteClipPlane"].IsBool()) ||
			(v.HasMember("nearClipPlane") && !isNumber(v["nearClipPlane"])) ||
			(v.HasMember("farClipPlane") && !isNumber(v["farClipPlane"]))) {
			if (error) *error = "Invalid camera-state slot fields.";
			return false;
		}
		FreeCamState state;
		state.hasData = v["hasData"].GetBool();
		if (v.HasMember("name")) state.name.assign(v["name"].GetString(), v["name"].GetStringLength());
		if (state.hasData) {
			if (!v.HasMember("fov") || !isNumber(v["fov"]) ||
				!v.HasMember("pos") || !isVector(v["pos"]) ||
				!v.HasMember("lookAt") || !isVector(v["lookAt"])) {
				if (error) *error = "Camera state requires a finite fov and three-number pos/lookAt arrays.";
				return false;
			}
			state.fov = v["fov"].GetFloat();
			state.pos = { v["pos"][0].GetFloat(), v["pos"][1].GetFloat(), v["pos"][2].GetFloat() };
			state.lookAt = { v["lookAt"][0].GetFloat(), v["lookAt"][1].GetFloat(), v["lookAt"][2].GetFloat() };
			if (v.HasMember("overwriteClipPlane") && v["overwriteClipPlane"].GetBool()) {
				state.overwriteClipPlane = true;
				if (v.HasMember("nearClipPlane")) state.nearClipPlane = v["nearClipPlane"].GetFloat();
				if (v.HasMember("farClipPlane")) state.farClipPlane = v["farClipPlane"].GetFloat();
			}
		}
		*output = std::move(state);
		return true;
	}

	struct CameraMotionSlot {
		std::string name{};
		std::string payload{};
		CameraMotion::ClipInfo info{};
	};

	inline rapidjson::Value SerializeCameraMotionSlot(const CameraMotionSlot& slot, rapidjson::Document::AllocatorType& allocator) {
		rapidjson::Value obj(rapidjson::kObjectType);
		if (!slot.name.empty()) obj.AddMember("name", rapidjson::Value(slot.name.c_str(), allocator), allocator);
		if (!slot.payload.empty()) {
			obj.AddMember("fps", slot.info.fps, allocator);
			obj.AddMember("frames", slot.info.frameCount, allocator);
			obj.AddMember("duration", slot.info.durationSeconds, allocator);
			obj.AddMember("data", rapidjson::Value(slot.payload.c_str(), allocator), allocator);
		}
		return obj;
	}

	inline bool DeserializeCameraMotionSlot(const rapidjson::Value& value, CameraMotionSlot* slot, std::string* error) {
		if (!value.IsObject() || (value.HasMember("name") && !value["name"].IsString())) {
			if (error) *error = "Camera-motion slot must be a JSON object.";
			return false;
		}

		CameraMotionSlot parsed{};
		if (value.HasMember("name")) parsed.name.assign(value["name"].GetString(), value["name"].GetStringLength());
		if (value.HasMember("data")) {
			if (!value["data"].IsString()) {
				if (error) *error = "Camera-motion slot data must be a string.";
				return false;
			}
			parsed.payload.assign(value["data"].GetString(), value["data"].GetStringLength());
			if (!CameraMotion::InspectPayload(parsed.payload, &parsed.info, error)) return false;
		}

		*slot = std::move(parsed);
		return true;
	}

	template<typename Slot>
	bool AppendCameraSlots(const rapidjson::Value& values, std::vector<Slot>& slots,
		bool (*deserialize)(const rapidjson::Value&, Slot*, std::string*), std::string* error) {
		if (!values.IsArray()) {
			if (error) *error = "Expected a camera-slot array.";
			return false;
		}
		std::vector<Slot> imported;
		for (const auto& value : values.GetArray()) {
			Slot slot{};
			if (!deserialize(value, &slot, error)) return false;
			imported.emplace_back(std::move(slot));
		}
		// ponytail: validate the whole array before changing any saved slots.
		slots.insert(slots.end(), std::make_move_iterator(imported.begin()), std::make_move_iterator(imported.end()));
		return true;
	}

	template<typename Slot>
	void LoadCameraSlotsFile(const char* filename, std::vector<Slot>& slots,
		bool (*deserialize)(const rapidjson::Value&, Slot*, std::string*), std::vector<std::string>& logs) {
		std::ifstream stream(filename, std::ios::binary);
		if (!stream.is_open()) {
			std::error_code error;
			if (std::filesystem::exists(filename, error) || error) {
				logs.emplace_back(std::string("[Camera] Cannot read ") + filename + "\n");
			}
			return;
		}
		rapidjson::IStreamWrapper wrapper(stream);
		rapidjson::EncodedInputStream<rapidjson::UTF8<>, rapidjson::IStreamWrapper> input(wrapper);
		rapidjson::Document document;
		document.ParseStream(input);
		std::vector<Slot> imported;
		std::string error;
		if (document.HasParseError()) {
			error = "Invalid JSON.";
		}
		else if (AppendCameraSlots(document, imported, deserialize, &error)) {
			slots = std::move(imported);
			return;
		}
		logs.emplace_back(std::string("[Camera] ") + filename + ": " + error + "\n");
	}

}
