#include <stdinclude.hpp>
#include <scgui/cameraSlots.hpp>

#undef NDEBUG
#include <cassert>

using namespace SCGUILoop;

int main() {
	std::string error;
	rapidjson::Document state;
	state.Parse(R"({"hasData":true,"name":"Saved camera","fov":45,"pos":[1,2,3],"lookAt":[4,5,6],"overwriteClipPlane":true,"nearClipPlane":1,"farClipPlane":20})");
	FreeCamState saved;
	assert(DeserializeFreeCameraState(state, &saved, &error));
	assert(saved.nearClipPlane == 1 && saved.farClipPlane == 20);
	assert(saved.pos.z == 3 && saved.lookAt.y == 5 && saved.fov == 45);
	FreeCamState restored;
	auto exported = SerializeFreeCamState(saved, state.GetAllocator());
	assert(DeserializeFreeCameraState(exported, &restored, &error));
	assert(restored.name == saved.name && restored.overwriteClipPlane);
	assert(restored.nearClipPlane == 1 && restored.farClipPlane == 20);
	saved.overwriteClipPlane = false;
	exported = SerializeFreeCamState(saved, state.GetAllocator());
	assert(!exported.HasMember("overwriteClipPlane"));

	for (const auto* invalid : { "null", "42", "{}", R"({"hasData":"true"})",
		R"({"hasData":true,"fov":45,"pos":[1,2],"lookAt":[4,5,6]})",
		R"({"hasData":true,"fov":1e100,"pos":[1,2,3],"lookAt":[4,5,6]})" }) {
		rapidjson::Document doc;
		doc.Parse(invalid);
		assert(!DeserializeFreeCameraState(doc, &restored, &error));
		assert(restored.name == "Saved camera");
	}

	std::vector<FreeCamState> states{ saved };
	rapidjson::Document array;
	array.Parse(R"([{"hasData":false,"name":"Empty"},null])");
	assert(!AppendCameraSlots(array, states, DeserializeFreeCameraState, &error));
	assert(states.size() == 1 && states[0].name == "Saved camera");
	array.Parse(R"([{"hasData":false,"name":"Empty"}])");
	assert(AppendCameraSlots(array, states, DeserializeFreeCameraState, &error));
	assert(states.size() == 2 && states[1].name == "Empty" && !states[1].hasData);

	// Use the real motion decoder, including its metadata and malformed-payload checks.
	rapidjson::Document motion;
	motion.Parse(R"({"name":"Recorded motion","frames":999,"data":"{\"format\":\"SCSPCM4\",\"fps\":60,\"frames\":2}\n[0,1,2,3,4,5,6,0,0,0,1,45,10,2,50]\n[1,2,3,4,5,6,7,0,0,0,1,50,11,3,55]\n"})");
	assert(!motion.HasParseError());
	CameraMotionSlot clip;
	assert(DeserializeCameraMotionSlot(motion, &clip, &error));
	assert(clip.info.frameCount == 2 && clip.info.durationSeconds == 1 && clip.info.fps == 60);
	auto exportedMotion = SerializeCameraMotionSlot(clip, motion.GetAllocator());
	CameraMotionSlot restoredClip;
	assert(DeserializeCameraMotionSlot(exportedMotion, &restoredClip, &error));
	assert(restoredClip.name == clip.name && restoredClip.payload == clip.payload);
	std::vector<CameraMotionSlot> motions{ clip };
	array.Parse(R"([{}, {"data":"broken"}])");
	assert(!AppendCameraSlots(array, motions, DeserializeCameraMotionSlot, &error));
	assert(motions.size() == 1 && motions[0].payload == clip.payload);

	// File loading uses the same imports, including UTF-8 BOMs from text editors.
	const auto testDirectory = std::filesystem::temp_directory_path() /
		("scsp-camera-slots-test-" + std::to_string(GetCurrentProcessId()));
	std::filesystem::create_directories(testDirectory);
	const auto statePath = (testDirectory / "states.json").string();
	const auto motionPath = (testDirectory / "motions.json").string();
	std::vector<std::string> logs;
	LoadCameraSlotsFile((testDirectory / "missing.json").string().c_str(), states, DeserializeFreeCameraState, logs);
	assert(logs.empty() && states.size() == 2);
	std::ofstream(statePath, std::ios::binary) << "\xEF\xBB\xBF" << R"([{"hasData":false,"name":"From file"}])";
	LoadCameraSlotsFile(statePath.c_str(), states, DeserializeFreeCameraState, logs);
	assert(logs.empty() && states.size() == 1 && states[0].name == "From file");
	for (const auto* invalid : { "{", "{}", R"([{"hasData":false},null])" }) {
		std::ofstream(statePath) << invalid;
		logs.clear();
		LoadCameraSlotsFile(statePath.c_str(), states, DeserializeFreeCameraState, logs);
		assert(logs.size() == 1 && states.size() == 1 && states[0].name == "From file");
	}
	rapidjson::StringBuffer buffer;
	rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
	writer.StartArray();
	exportedMotion.Accept(writer);
	writer.EndArray();
	std::ofstream(motionPath) << buffer.GetString();
	logs.clear();
	LoadCameraSlotsFile(motionPath.c_str(), motions, DeserializeCameraMotionSlot, logs);
	assert(logs.empty() && motions.size() == 1 && motions[0].payload == clip.payload);
	assert(CameraMotion::GetStatus().mode == CameraMotion::Mode::Idle);
	std::ofstream(statePath) << "[]";
	LoadCameraSlotsFile(statePath.c_str(), states, DeserializeFreeCameraState, logs);
	assert(states.empty());
	std::filesystem::remove(statePath);
	std::filesystem::remove(motionPath);
	std::filesystem::remove(testDirectory);
	puts("Camera slot checks passed.");
}
