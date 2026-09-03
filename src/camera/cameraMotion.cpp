#include <stdinclude.hpp>
#include <camera/cameraMotion.hpp>

#include <algorithm>
#include <bit>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <mutex>
#include <string_view>
#include <type_traits>
#include <vector>

namespace CameraMotion {
	namespace {
		constexpr char PayloadFormat[] = "SCSPCM4";
		constexpr char PreviousPayloadFormat[] = "SCSPCM3";
		constexpr char LegacyPayloadFormat[] = "SCSPCM2";
		constexpr size_t ReservedFrameCount = FramesPerSecond * 60 * 5;
		constexpr uint32_t MaximumFrameCount = FramesPerSecond * 60 * 60;
		constexpr double MaximumDurationSeconds = 60.0 * 60.0;
		constexpr size_t MaximumPayloadSize = static_cast<size_t>(MaximumFrameCount) * 320 + 128;
		constexpr size_t SerializedValuesPerFrame = 14;
		constexpr size_t PreviousSCSPCM4ValuesPerFrame = 12;
		constexpr size_t LegacySerializedValuesPerFrame = 11;
		// SCSPCM4 frame lines: [time, pos x/y/z, lookAt x/y/z, rotation x/y/z/w,
		// fov, dof focus distance/aperture/focal length]

		static_assert(sizeof(Frame) == sizeof(float) * SerializedValuesPerFrame);
		static_assert(std::is_trivially_copyable_v<Frame>);

		struct Sample {
			double time = 0.0;
			Frame frame{};
		};

		std::mutex stateMutex;
		Mode mode = Mode::Idle;
		bool baselineValid = false;
		Frame baseline{};
		bool entryMarkerValid = false;
		Frame entryMarker{};
		std::vector<Sample> capturedFrames{};
		std::vector<Sample> loadedFrames{};
		size_t playbackFrame = 0;
		uint64_t sampleCount = 0;
		double captureStartTime = 0.0;
		double captureTime = 0.0;
		double playbackStartTime = 0.0;
		double playbackTime = 0.0;
		int playbackOffsetFrames = 0;
		bool playbackStartScheduled = false;

		void SetError(std::string* error, const std::string& message) {
			if (error) *error = message;
		}

		float Square(float value) {
			return value * value;
		}

		bool VectorChanged(const Vector3_t& lhs, const Vector3_t& rhs) {
			constexpr float epsilonSquared = 0.000001f;
			return Square(lhs.x - rhs.x) + Square(lhs.y - rhs.y) + Square(lhs.z - rhs.z) > epsilonSquared;
		}

		bool RotationChanged(const Quaternion_t& lhs, const Quaternion_t& rhs) {
			const auto lhsNorm = std::sqrt(Square(lhs.x) + Square(lhs.y) + Square(lhs.z) + Square(lhs.w));
			const auto rhsNorm = std::sqrt(Square(rhs.x) + Square(rhs.y) + Square(rhs.z) + Square(rhs.w));
			if (lhsNorm < 0.000001f || rhsNorm < 0.000001f) {
				return Square(lhs.x - rhs.x) + Square(lhs.y - rhs.y) +
					Square(lhs.z - rhs.z) + Square(lhs.w - rhs.w) > 0.000001f;
			}

			const auto dot = std::abs(lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z + lhs.w * rhs.w);
			return dot / (lhsNorm * rhsNorm) < 0.999999f;
		}

		bool FrameChanged(const Frame& lhs, const Frame& rhs) {
			return VectorChanged(lhs.position, rhs.position) ||
				VectorChanged(lhs.lookAt, rhs.lookAt) ||
				RotationChanged(lhs.rotation, rhs.rotation) ||
				std::abs(lhs.fov - rhs.fov) > 0.0001f;
		}

		bool AppendUnsigned(std::string* output, uint32_t value) {
			char buffer[16]{};
			const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value);
			if (result.ec != std::errc{}) return false;
			output->append(buffer, result.ptr);
			return true;
		}

		bool AppendFloat(std::string* output, float value) {
			if (!std::isfinite(value)) return false;
			char buffer[32]{};
			const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
				std::chars_format::general, std::numeric_limits<float>::max_digits10);
			if (result.ec != std::errc{}) return false;
			output->append(buffer, result.ptr);
			return true;
		}

		bool AppendDouble(std::string* output, double value) {
			if (!std::isfinite(value)) return false;
			char buffer[32]{};
			const auto result = std::to_chars(buffer, buffer + sizeof(buffer), value,
				std::chars_format::general, std::numeric_limits<double>::max_digits10);
			if (result.ec != std::errc{}) return false;
			output->append(buffer, result.ptr);
			return true;
		}

		bool ParseSampleLine(std::string_view line, bool timestamped, bool hasDoF,
			double legacyTime, Sample* sample) {
			if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
			if (line.size() < 2 || line.front() != '[' || line.back() != ']') return false;

			float values[SerializedValuesPerFrame]{};
			const char* cursor = line.data() + 1;
			const char* end = line.data() + line.size() - 1;
			if (timestamped) {
				const auto result = std::from_chars(cursor, end, sample->time, std::chars_format::general);
				if (result.ec != std::errc{} || result.ptr == cursor || !std::isfinite(sample->time)) return false;
				cursor = result.ptr;
			}
			else {
				sample->time = legacyTime;
			}

			const auto valueCount = hasDoF ? PreviousSCSPCM4ValuesPerFrame : LegacySerializedValuesPerFrame;
			for (size_t i = 0; i < valueCount; ++i) {
				if (timestamped || i > 0) {
					if (cursor == end || *cursor != ',') return false;
					++cursor;
				}

				const auto result = std::from_chars(cursor, end, values[i], std::chars_format::general);
				if (result.ec != std::errc{} || result.ptr == cursor || !std::isfinite(values[i])) return false;
				cursor = result.ptr;
			}
			bool hasCompleteDoFSet = false;
			if (hasDoF && cursor != end) {
				for (size_t i = PreviousSCSPCM4ValuesPerFrame; i < SerializedValuesPerFrame; ++i) {
					if (cursor == end || *cursor != ',') return false;
					++cursor;
					const auto result = std::from_chars(cursor, end, values[i], std::chars_format::general);
					if (result.ec != std::errc{} || result.ptr == cursor || !std::isfinite(values[i])) return false;
					cursor = result.ptr;
				}
				hasCompleteDoFSet = true;
			}
			if (cursor != end) return false;

			sample->frame.position = { values[0], values[1], values[2] };
			sample->frame.lookAt = { values[3], values[4], values[5] };
			sample->frame.rotation = { values[6], values[7], values[8], values[9] };
			sample->frame.fov = values[10];
			if (hasDoF) sample->frame.dofFocusDistance = values[11];
			if (hasCompleteDoFSet) {
				sample->frame.dofAperture = values[12];
				sample->frame.dofFocalLength = values[13];
			}
			return true;
		}

		float Lerp(float lhs, float rhs, double alpha) {
			return static_cast<float>(lhs + (rhs - lhs) * alpha);
		}

		Vector3_t Lerp(const Vector3_t& lhs, const Vector3_t& rhs, double alpha) {
			return {
				Lerp(lhs.x, rhs.x, alpha),
				Lerp(lhs.y, rhs.y, alpha),
				Lerp(lhs.z, rhs.z, alpha),
			};
		}

		Quaternion_t Normalize(const Quaternion_t& value) {
			const auto length = std::sqrt(
				Square(value.x) + Square(value.y) + Square(value.z) + Square(value.w));
			if (length < 0.000001f) return value;
			return {
				value.x / length, value.y / length, value.z / length, value.w / length,
			};
		}

		Quaternion_t Slerp(const Quaternion_t& lhsValue, const Quaternion_t& rhsValue, double alpha) {
			auto lhs = Normalize(lhsValue);
			auto rhs = Normalize(rhsValue);
			double dot = lhs.x * rhs.x + lhs.y * rhs.y + lhs.z * rhs.z + lhs.w * rhs.w;
			if (dot < 0.0) {
				dot = -dot;
				rhs = { -rhs.x, -rhs.y, -rhs.z, -rhs.w };
			}
			dot = std::clamp(dot, 0.0, 1.0);

			if (dot > 0.9995) {
				return Normalize({
					Lerp(lhs.x, rhs.x, alpha), Lerp(lhs.y, rhs.y, alpha),
					Lerp(lhs.z, rhs.z, alpha), Lerp(lhs.w, rhs.w, alpha),
				});
			}

			const auto angle = std::acos(dot);
			const auto sinAngle = std::sin(angle);
			if (std::abs(sinAngle) < 0.000001) return lhs;
			const auto lhsWeight = std::sin((1.0 - alpha) * angle) / sinAngle;
			const auto rhsWeight = std::sin(alpha * angle) / sinAngle;
			return Normalize({
				static_cast<float>(lhs.x * lhsWeight + rhs.x * rhsWeight),
				static_cast<float>(lhs.y * lhsWeight + rhs.y * rhsWeight),
				static_cast<float>(lhs.z * lhsWeight + rhs.z * rhsWeight),
				static_cast<float>(lhs.w * lhsWeight + rhs.w * rhsWeight),
			});
		}

		Frame Interpolate(const Sample& lhs, const Sample& rhs, double time) {
			const auto duration = rhs.time - lhs.time;
			const auto alpha = duration > 0.0
				? std::clamp((time - lhs.time) / duration, 0.0, 1.0)
				: 0.0;
			Frame result{};
			result.position = Lerp(lhs.frame.position, rhs.frame.position, alpha);
			result.lookAt = Lerp(lhs.frame.lookAt, rhs.frame.lookAt, alpha);
			result.rotation = Slerp(lhs.frame.rotation, rhs.frame.rotation, alpha);
			result.fov = Lerp(lhs.frame.fov, rhs.frame.fov, alpha);
			if (std::isfinite(lhs.frame.dofFocusDistance) && std::isfinite(rhs.frame.dofFocusDistance)) {
				result.dofFocusDistance = Lerp(lhs.frame.dofFocusDistance, rhs.frame.dofFocusDistance, alpha);
			}
			if (std::isfinite(lhs.frame.dofAperture) && std::isfinite(rhs.frame.dofAperture)) {
				result.dofAperture = Lerp(lhs.frame.dofAperture, rhs.frame.dofAperture, alpha);
			}
			if (std::isfinite(lhs.frame.dofFocalLength) && std::isfinite(rhs.frame.dofFocalLength)) {
				result.dofFocalLength = Lerp(lhs.frame.dofFocalLength, rhs.frame.dofFocalLength, alpha);
			}
			return result;
		}

		bool SamplesEqual(const std::vector<Sample>& lhs, const std::vector<Sample>& rhs) {
			if (lhs.size() != rhs.size()) return false;
			for (size_t i = 0; i < lhs.size(); ++i) {
				if (std::bit_cast<uint64_t>(lhs[i].time) != std::bit_cast<uint64_t>(rhs[i].time) ||
					std::memcmp(&lhs[i].frame, &rhs[i].frame, sizeof(Frame)) != 0) return false;
			}
			return true;
		}

		bool EncodeFrames(const std::vector<Sample>& frames, std::string* payload, std::string* error) {
			if (!payload || frames.empty()) {
				SetError(error, "No camera-motion frames were captured.");
				return false;
			}
			if (frames.size() > MaximumFrameCount) {
				SetError(error, "Camera motion exceeds the one-hour safety limit.");
				return false;
			}
			if (frames.back().time > MaximumDurationSeconds) {
				SetError(error, "Camera motion exceeds the one-hour safety limit.");
				return false;
			}

			payload->clear();
			payload->reserve(frames.size() * 192 + 64);
			payload->append("{\"format\":\"");
			payload->append(PayloadFormat);
			payload->append("\",\"fps\":");
			if (!AppendUnsigned(payload, FramesPerSecond)) return false;
			payload->append(",\"frames\":");
			if (!AppendUnsigned(payload, static_cast<uint32_t>(frames.size()))) return false;
			payload->append("}\n");

			for (const auto& sample : frames) {
				const auto& frame = sample.frame;
				const float values[SerializedValuesPerFrame] = {
					frame.position.x, frame.position.y, frame.position.z,
					frame.lookAt.x, frame.lookAt.y, frame.lookAt.z,
					frame.rotation.x, frame.rotation.y, frame.rotation.z, frame.rotation.w,
					frame.fov, frame.dofFocusDistance, frame.dofAperture, frame.dofFocalLength,
				};
				payload->push_back('[');
				if (!AppendDouble(payload, sample.time)) {
					payload->clear();
					SetError(error, "Camera motion contains an invalid timeline timestamp.");
					return false;
				}
				for (size_t i = 0; i < SerializedValuesPerFrame; ++i) {
					payload->push_back(',');
					if (!AppendFloat(payload, values[i])) {
						payload->clear();
						SetError(error, "Camera motion contains a non-finite value.");
						return false;
					}
				}
				payload->append("]\n");
			}
			return true;
		}

		bool DecodeFrames(const std::string& payload, std::vector<Sample>* frames, ClipInfo* info, std::string* error) {
			if (payload.size() > MaximumPayloadSize) {
				SetError(error, "Camera-motion payload exceeds the one-hour safety limit.");
				return false;
			}

			const auto headerEnd = payload.find('\n');
			if (headerEnd == std::string::npos) {
				SetError(error, "Camera-motion JSONL metadata line is missing.");
				return false;
			}

			auto headerLine = std::string_view(payload.data(), headerEnd);
			if (!headerLine.empty() && headerLine.back() == '\r') headerLine.remove_suffix(1);
			rapidjson::Document header;
			header.Parse(headerLine.data(), headerLine.size());
			if (header.HasParseError() || !header.IsObject() ||
				!header.HasMember("format") || !header["format"].IsString()) {
				SetError(error, "Unsupported camera-motion JSONL format.");
				return false;
			}
			const auto format = std::string_view(
				header["format"].GetString(), header["format"].GetStringLength());
			const bool hasDoF = format == PayloadFormat;
			const bool timestamped = hasDoF || format == PreviousPayloadFormat;
			if (!timestamped && format != LegacyPayloadFormat) {
				SetError(error, "Unsupported camera-motion JSONL format.");
				return false;
			}
			if (!header.HasMember("fps") || !header["fps"].IsUint() ||
				header["fps"].GetUint() != FramesPerSecond ||
				!header.HasMember("frames") || !header["frames"].IsUint() ||
				header["frames"].GetUint() == 0 || header["frames"].GetUint() > MaximumFrameCount) {
				SetError(error, "Invalid camera-motion JSONL metadata.");
				return false;
			}

			const auto expectedFrameCount = header["frames"].GetUint();
			frames->clear();
			frames->reserve(expectedFrameCount);
			size_t lineStart = headerEnd + 1;
			size_t lineNumber = 2;
			while (lineStart < payload.size()) {
				const auto lineEnd = payload.find('\n', lineStart);
				const auto length = (lineEnd == std::string::npos ? payload.size() : lineEnd) - lineStart;
				auto line = std::string_view(payload.data() + lineStart, length);
				if (!line.empty() && line.back() == '\r') line.remove_suffix(1);
				if (!line.empty()) {
					Sample sample{};
					const auto legacyTime = static_cast<double>(frames->size()) / FramesPerSecond;
					if (frames->size() >= expectedFrameCount ||
						!ParseSampleLine(line, timestamped, hasDoF, legacyTime, &sample) ||
						sample.time < 0.0 || sample.time > MaximumDurationSeconds ||
						(!frames->empty() && sample.time <= frames->back().time)) {
						frames->clear();
						SetError(error, "Invalid camera-motion JSONL frame at line " + std::to_string(lineNumber) + ".");
						return false;
					}
					frames->push_back(sample);
				}

				if (lineEnd == std::string::npos) break;
				lineStart = lineEnd + 1;
				++lineNumber;
			}
			if (frames->size() != expectedFrameCount) {
				frames->clear();
				SetError(error, "Camera-motion JSONL frame count does not match its metadata.");
				return false;
			}

			if (info) {
				info->fps = FramesPerSecond;
				info->frameCount = expectedFrameCount;
				info->durationSeconds = frames->back().time;
			}
			return true;
		}
	}

	void ArmCapture() {
		std::scoped_lock lock(stateMutex);
		mode = Mode::CaptureArmed;
		baselineValid = false;
		entryMarkerValid = false;
		capturedFrames.clear();
		capturedFrames.reserve(ReservedFrameCount);
		loadedFrames.clear();
		playbackFrame = 0;
		sampleCount = 0;
		captureStartTime = 0.0;
		captureTime = 0.0;
		playbackStartTime = 0.0;
		playbackTime = 0.0;
		playbackOffsetFrames = 0;
		playbackStartScheduled = false;
		printf("[CameraMotion] Capture armed.\n");
	}

	bool StopCapture(std::string* payload, ClipInfo* info, std::string* error) {
		std::vector<Sample> frames;
		uint64_t samples = 0;
		bool markerDetected = false;
		{
			std::scoped_lock lock(stateMutex);
			frames = capturedFrames;
			samples = sampleCount;
			markerDetected = entryMarkerValid;
			mode = Mode::Idle;
			baselineValid = false;
			entryMarkerValid = false;
			capturedFrames.clear();
		}

		if (frames.empty()) {
			if (samples == 0) {
				SetError(error, "No active-camera samples reached the capture hook.");
			}
			else if (markerDetected) {
				SetError(error, "MV entry was detected, but camera frame 1 was not observed before capture stopped.");
			}
			else {
				SetError(error, "The render camera was sampled, but it did not change after capture was armed.");
			}
			printf("[CameraMotion] Capture stopped without frames (%llu samples).\n",
				static_cast<unsigned long long>(samples));
			return false;
		}
		if (!EncodeFrames(frames, payload, error)) return false;

		std::vector<Sample> verifiedFrames;
		std::string verificationError;
		if (!DecodeFrames(*payload, &verifiedFrames, nullptr, &verificationError)) {
			payload->clear();
			SetError(error, "Generated camera-motion JSONL failed validation: " + verificationError);
			return false;
		}
		if (!SamplesEqual(verifiedFrames, frames)) {
			payload->clear();
			SetError(error, "Generated camera-motion JSONL was not lossless.");
			return false;
		}
		if (info) {
			info->fps = FramesPerSecond;
			info->frameCount = static_cast<uint32_t>(frames.size());
			info->durationSeconds = frames.back().time;
		}
		printf("[CameraMotion] Captured %zu frames from %llu active-camera samples.\n", frames.size(),
			static_cast<unsigned long long>(samples));
		return true;
	}

	bool ArmLoad(const std::string& payload, int startOffsetFrames, ClipInfo* info, std::string* error) {
		std::vector<Sample> frames;
		ClipInfo decodedInfo{};
		if (!DecodeFrames(payload, &frames, &decodedInfo, error)) return false;

		std::scoped_lock lock(stateMutex);
		loadedFrames = std::move(frames);
		capturedFrames.clear();
		mode = Mode::LoadArmed;
		baselineValid = false;
		entryMarkerValid = false;
		playbackFrame = 0;
		sampleCount = 0;
		captureStartTime = 0.0;
		captureTime = 0.0;
		playbackStartTime = 0.0;
		playbackTime = 0.0;
		playbackOffsetFrames = std::clamp(
			startOffsetFrames, MinimumStartOffsetFrames, MaximumStartOffsetFrames);
		playbackStartScheduled = false;
		if (info) *info = decodedInfo;
		printf("[CameraMotion] Load armed with %u frames at offset %+d.\n",
			decodedInfo.frameCount, playbackOffsetFrames);
		return true;
	}

	void Unlock() {
		std::scoped_lock lock(stateMutex);
		mode = Mode::Idle;
		baselineValid = false;
		entryMarkerValid = false;
		capturedFrames.clear();
		loadedFrames.clear();
		playbackFrame = 0;
		sampleCount = 0;
		captureStartTime = 0.0;
		captureTime = 0.0;
		playbackStartTime = 0.0;
		playbackTime = 0.0;
		playbackOffsetFrames = 0;
		playbackStartScheduled = false;
	}

	bool Tick(const Frame& raw, double timelineTime, bool timelineValid, Frame* output) {
		std::scoped_lock lock(stateMutex);
		if (mode == Mode::Idle) return false;
		if (mode != Mode::Holding && (!timelineValid || !std::isfinite(timelineTime))) return false;
		++sampleCount;
		switch (mode) {
		case Mode::CaptureArmed:
			if (!baselineValid) {
				baseline = raw;
				baselineValid = true;
				printf("[CameraMotion] Capture baseline acquired.\n");
			}
			else if (!entryMarkerValid && FrameChanged(raw, baseline)) {
				entryMarker = raw;
				entryMarkerValid = true;
				printf("[CameraMotion] MV entry marker detected; waiting for camera frame 1.\n");
			}
			else if (entryMarkerValid && FrameChanged(raw, entryMarker)) {
				captureStartTime = timelineTime;
				captureTime = 0.0;
				capturedFrames.push_back({ 0.0, raw });
				mode = Mode::Recording;
				printf("[CameraMotion] Recording started at camera frame 1.\n");
			}
			return false;

		case Mode::Recording:
			if (capturedFrames.empty()) return false;
			captureTime = std::max(0.0, timelineTime - captureStartTime);
			if (captureTime > MaximumDurationSeconds) return false;
			if (captureTime > capturedFrames.back().time + 0.000000001) {
				if (capturedFrames.size() < MaximumFrameCount) capturedFrames.push_back({ captureTime, raw });
			}
			else if (std::abs(captureTime - capturedFrames.back().time) <= 0.000000001) {
				capturedFrames.back().frame = raw;
			}
			return false;

		case Mode::LoadArmed:
			if (playbackStartScheduled) {
				if (timelineTime < playbackStartTime) return false;
				playbackTime = timelineTime - playbackStartTime;
				playbackFrame = 0;
				mode = loadedFrames.size() == 1 ? Mode::Holding : Mode::Playing;
				printf("[CameraMotion] Offset elapsed; playback started.\n");
			}
			else if (!baselineValid) {
				baseline = raw;
				baselineValid = true;
			}
			else if (!entryMarkerValid && FrameChanged(raw, baseline)) {
				entryMarker = raw;
				entryMarkerValid = true;
				printf("[CameraMotion] MV entry marker detected; waiting to align playback on camera frame 1.\n");
			}
			else if (entryMarkerValid && FrameChanged(raw, entryMarker) && !loadedFrames.empty()) {
				playbackFrame = 0;
				playbackStartTime = timelineTime +
					static_cast<double>(playbackOffsetFrames) / FramesPerSecond;
				playbackTime = std::max(0.0, timelineTime - playbackStartTime);
				playbackStartScheduled = true;
				if (timelineTime < playbackStartTime) {
					printf("[CameraMotion] Playback aligned; waiting for offset %+d.\n",
						playbackOffsetFrames);
					return false;
				}
				mode = loadedFrames.size() == 1 ? Mode::Holding : Mode::Playing;
				printf("[CameraMotion] Playback aligned and started at offset %+d.\n",
					playbackOffsetFrames);
			}
			else {
				return false;
			}
			[[fallthrough]];

		case Mode::Playing: {
			if (loadedFrames.empty()) {
				mode = Mode::Idle;
				return false;
			}
			playbackTime = std::max(0.0, timelineTime - playbackStartTime);
			if (playbackTime >= loadedFrames.back().time) {
				playbackFrame = loadedFrames.size() - 1;
				mode = Mode::Holding;
				printf("[CameraMotion] Playback reached the final frame; holding.\n");
				if (output) *output = loadedFrames.back().frame;
				return true;
			}

			const auto upperFrame = std::upper_bound(
				loadedFrames.begin(), loadedFrames.end(), playbackTime,
				[](double time, const Sample& sample) { return time < sample.time; });
			playbackFrame = upperFrame == loadedFrames.begin()
				? 0 : static_cast<size_t>(upperFrame - loadedFrames.begin() - 1);
			if (output) {
				const auto nextFrame = std::min(playbackFrame + 1, loadedFrames.size() - 1);
				*output = Interpolate(loadedFrames[playbackFrame], loadedFrames[nextFrame], playbackTime);
			}
			return true;
		}

		case Mode::Holding:
			if (loadedFrames.empty()) {
				mode = Mode::Idle;
				return false;
			}
			playbackFrame = loadedFrames.size() - 1;
			playbackTime = loadedFrames.back().time;
			if (output) *output = loadedFrames[playbackFrame].frame;
			return true;

		case Mode::Idle:
		default:
			return false;
		}
	}

	Status GetStatus() {
		std::scoped_lock lock(stateMutex);
		Status status{};
		status.mode = mode;
		status.frameIndex = playbackFrame;
		status.entryMarkerDetected = entryMarkerValid;
		status.playbackStartScheduled = playbackStartScheduled;
		status.frameCount = mode == Mode::CaptureArmed || mode == Mode::Recording
			? capturedFrames.size()
			: loadedFrames.size();
		status.durationSeconds = mode == Mode::CaptureArmed || mode == Mode::Recording
			? (capturedFrames.empty() ? 0.0 : capturedFrames.back().time)
			: (loadedFrames.empty() ? 0.0 : loadedFrames.back().time);
		status.timeSeconds = mode == Mode::Recording ? captureTime :
			(mode == Mode::Playing || mode == Mode::Holding ? playbackTime : 0.0);
		return status;
	}

	bool IsActive() {
		std::scoped_lock lock(stateMutex);
		return mode != Mode::Idle;
	}

	bool IsCapturing() {
		std::scoped_lock lock(stateMutex);
		return mode == Mode::CaptureArmed || mode == Mode::Recording;
	}

	bool IsPlaybackActive() {
		std::scoped_lock lock(stateMutex);
		return mode == Mode::Playing || mode == Mode::Holding;
	}

	void UpdateCapturedDoF(float focusDistance, float aperture, float focalLength) {
		if (!std::isfinite(focusDistance) || !std::isfinite(aperture) || !std::isfinite(focalLength)) return;
		std::scoped_lock lock(stateMutex);
		if (mode == Mode::Recording && !capturedFrames.empty()) {
			auto& frame = capturedFrames.back().frame;
			frame.dofFocusDistance = focusDistance;
			frame.dofAperture = aperture;
			frame.dofFocalLength = focalLength;
		}
	}

	const char* ModeName(Mode value) {
		switch (value) {
		case Mode::CaptureArmed: return "Capture armed";
		case Mode::Recording: return "Recording";
		case Mode::LoadArmed: return "Load armed";
		case Mode::Playing: return "Playing";
		case Mode::Holding: return "Holding last frame";
		case Mode::Idle:
		default: return "Idle";
		}
	}

	bool InspectPayload(const std::string& payload, ClipInfo* info, std::string* error) {
		std::vector<Sample> frames;
		return DecodeFrames(payload, &frames, info, error);
	}
}
