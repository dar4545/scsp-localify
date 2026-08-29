#pragma once

#include <cstddef>
#include <cstdint>
#include <limits>
#include <string>

#include <il2cpp/il2cpp_symbols.hpp>

namespace CameraMotion {

	constexpr uint16_t FramesPerSecond = 60;
	constexpr int MinimumStartOffsetFrames = -300;
	constexpr int MaximumStartOffsetFrames = 300;

	struct Frame {
		Vector3_t position{};
		Vector3_t lookAt{};
		Quaternion_t rotation{};
		float fov = 0.0f;
		float dofFocusDistance = std::numeric_limits<float>::quiet_NaN();
		float dofAperture = std::numeric_limits<float>::quiet_NaN();
		float dofFocalLength = std::numeric_limits<float>::quiet_NaN();
	};

	enum class Mode {
		Idle,
		CaptureArmed,
		Recording,
		LoadArmed,
		Playing,
		Holding,
	};

	struct ClipInfo {
		uint16_t fps = FramesPerSecond;
		uint32_t frameCount = 0;
		double durationSeconds = 0.0;
	};

	struct Status {
		Mode mode = Mode::Idle;
		size_t frameCount = 0;
		size_t frameIndex = 0;
		bool entryMarkerDetected = false;
		bool playbackStartScheduled = false;
		double timeSeconds = 0.0;
		double durationSeconds = 0.0;
	};

	void ArmCapture();
	bool StopCapture(std::string* payload, ClipInfo* info, std::string* error);
	bool ArmLoad(const std::string& payload, int startOffsetFrames, ClipInfo* info, std::string* error);
	void Unlock();

	// Called once per evaluated Unity frame. Returns true when `output` must replace
	// the game's evaluated camera for this frame.
	bool Tick(const Frame& raw, double timelineTime, bool timelineValid, Frame* output);

	Status GetStatus();
	bool IsActive();
	bool IsCapturing();
	bool IsPlaybackActive();
	void UpdateCapturedDoF(float focusDistance, float aperture, float focalLength);
	const char* ModeName(Mode mode);

	bool InspectPayload(const std::string& payload, ClipInfo* info, std::string* error);

}
