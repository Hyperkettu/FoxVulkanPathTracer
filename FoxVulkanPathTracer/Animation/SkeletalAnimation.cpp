#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Animation/SkeletalAnimation.h"
#include "FoxVulkanPathTracer/Core/Loaders/GLTFLoader.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>

#include <glm/gtc/matrix_transform.hpp>

namespace Fox {

	namespace Animation {

		namespace {
			glm::quat Slerp(glm::quat a, glm::quat b, float u) {
				if (glm::dot(a, b) < 0.0f) {
					b = -b; // The short way round
				}
				return glm::normalize(glm::slerp(a, b, u));
			}
		}

		glm::mat4 JointPose::Matrix() const {
			return glm::translate(glm::mat4(1.0f), translation) * glm::mat4_cast(rotation) * glm::scale(glm::mat4(1.0f), scale);
		}

		// ------------------------------------------------------------------------------------------------------
		// Skeleton
		// ------------------------------------------------------------------------------------------------------

		std::shared_ptr<Skeleton> Skeleton::FromSkin(const Fox::Core::Loaders::GLTF::SkinData& skin) {
			auto skeleton = std::make_shared<Skeleton>();
			const size_t count = skin.joints.size();
			for (size_t j = 0; j < count; j++) {
				const auto& joint = skin.joints[j];
				skeleton->names.push_back(joint.name);
				const bool parentValid = joint.parent >= 0 && joint.parent < static_cast<int>(count) && joint.parent != static_cast<int>(j);
				skeleton->parents.push_back(parentValid ? joint.parent : -1);
				skeleton->preTransforms.push_back(joint.preTransform);
				skeleton->inverseBinds.push_back(joint.inverseBind);
				skeleton->rest.push_back({ joint.translation, glm::normalize(joint.rotation), joint.scale });
				skeleton->byName.emplace(joint.name, static_cast<int>(j));
			}

			// Parents first: by depth (a broken hierarchy with a cycle counts as roots)
			std::vector<int> depth(count, 0);
			for (size_t j = 0; j < count; j++) {
				int d = 0;
				for (int p = skeleton->parents[j]; p >= 0 && d <= static_cast<int>(count); p = skeleton->parents[p]) {
					d++;
				}
				if (d > static_cast<int>(count)) {
					skeleton->parents[j] = -1;
					d = 0;
				}
				depth[j] = d;
			}
			skeleton->order.resize(count);
			for (size_t j = 0; j < count; j++) {
				skeleton->order[j] = static_cast<int>(j);
			}
			std::stable_sort(skeleton->order.begin(), skeleton->order.end(), [&](int a, int b) { return depth[a] < depth[b]; });
			return skeleton;
		}

		int Skeleton::Find(const std::string& name) const {
			auto it = byName.find(name);
			return it != byName.end() ? it->second : -1;
		}

		void Skeleton::ModelMatrices(const Pose& pose, std::vector<glm::mat4>& model) const {
			model.resize(Count());
			for (int j : order) {
				const glm::mat4 local = preTransforms[j] * (static_cast<size_t>(j) < pose.size() ? pose[j] : rest[j]).Matrix();
				model[j] = parents[j] >= 0 ? model[parents[j]] * local : local;
			}
		}

		// ------------------------------------------------------------------------------------------------------
		// Channels and clips
		// ------------------------------------------------------------------------------------------------------

		float Channel::LastTime() const {
			const size_t keys = KeyCount();
			if (keys == 0) return 0.0f;
			return times.empty() ? static_cast<float>(keys - 1) / std::max(fps, 1e-3f) : times[std::min(keys, times.size()) - 1];
		}

		void Channel::Keys(float time, size_t& a, size_t& b, float& u) const {
			const size_t keys = KeyCount();
			a = b = 0;
			u = 0.0f;
			if (keys <= 1) {
				return;
			}
			if (times.empty()) {
				const float f = std::max(time, 0.0f) * fps;
				a = std::min(static_cast<size_t>(f), keys - 1);
				b = std::min(a + 1, keys - 1);
				u = a == b ? 0.0f : f - static_cast<float>(a);
			}
			else {
				const size_t n = std::min(keys, times.size());
				if (time <= times[0]) {
					return;
				}
				if (time >= times[n - 1]) {
					a = b = n - 1;
					return;
				}
				b = static_cast<size_t>(std::upper_bound(times.begin(), times.begin() + n, time) - times.begin());
				a = b - 1;
				const float span = times[b] - times[a];
				u = span > 0.0f ? (time - times[a]) / span : 0.0f;
			}
			if (step) {
				u = 0.0f;
			}
		}

		glm::vec3 Channel::SampleVec3(float time) const {
			size_t a, b;
			float u;
			Keys(time, a, b, u);
			const glm::vec3 va(values[a * 3], values[a * 3 + 1], values[a * 3 + 2]);
			if (u <= 0.0f) return va;
			const glm::vec3 vb(values[b * 3], values[b * 3 + 1], values[b * 3 + 2]);
			return glm::mix(va, vb, u);
		}

		glm::quat Channel::SampleQuat(float time) const {
			size_t a, b;
			float u;
			Keys(time, a, b, u);
			const glm::quat qa(values[a * 4 + 3], values[a * 4], values[a * 4 + 1], values[a * 4 + 2]); // Stored x y z w
			if (u <= 0.0f) return glm::normalize(qa);
			const glm::quat qb(values[b * 4 + 3], values[b * 4], values[b * 4 + 1], values[b * 4 + 2]);
			return Slerp(glm::normalize(qa), glm::normalize(qb), u);
		}

		namespace {
			std::mutex loadedMutex;
			std::unordered_map<std::string, std::shared_ptr<const AnimationClip>> loaded;

			// Numbers of a JSON array, nested arrays flattened ([[x, y, z], ...] works as well as [x, y, z, ...])
			void Flatten(const nlohmann::json& value, std::vector<float>& out) {
				if (value.is_array()) {
					for (const auto& item : value) Flatten(item, out);
				}
				else if (value.is_number()) {
					out.push_back(value.get<float>());
				}
				else {
					throw std::runtime_error("a key value is not a number");
				}
			}

			Channel ReadChannel(const nlohmann::json& json, int width, float fps, const std::string& what) {
				Channel channel;
				if (!json.is_object() || !json.contains("values")) {
					throw std::runtime_error(what + ": a channel needs \"values\"");
				}
				channel.width = width;
				channel.fps = fps;
				Flatten(json["values"], channel.values);
				if (channel.values.empty() || channel.values.size() % static_cast<size_t>(width) != 0) {
					throw std::runtime_error(what + ": " + std::to_string(channel.values.size()) + " values is not a whole number of keys of "
						+ std::to_string(width));
				}
				if (json.contains("times")) {
					Flatten(json["times"], channel.times);
					if (channel.times.size() != channel.KeyCount()) {
						throw std::runtime_error(what + ": " + std::to_string(channel.times.size()) + " times for " + std::to_string(channel.KeyCount()) + " keys");
					}
					for (size_t i = 1; i < channel.times.size(); i++) {
						if (channel.times[i] < channel.times[i - 1]) {
							throw std::runtime_error(what + ": times are not in order");
						}
					}
				}
				const std::string interpolation = json.value("interpolation", std::string("linear"));
				if (interpolation == "step") channel.step = true;
				else if (interpolation != "linear") throw std::runtime_error(what + ": interpolation \"" + interpolation + "\" (linear or step)");
				return channel;
			}
		}

		std::shared_ptr<AnimationClip> AnimationClip::Parse(const std::string& text, const std::string& file) {
			nlohmann::json json;
			try {
				json = nlohmann::json::parse(text);
			}
			catch (const std::exception& e) {
				throw std::runtime_error(std::string("not valid JSON: ") + e.what());
			}
			if (!json.is_object() || json.value("format", std::string()) != "FoxAnimation") {
				throw std::runtime_error("not a Fox animation (\"format\": \"FoxAnimation\")");
			}
			const int version = json.value("version", 0);
			if (version != 1) {
				throw std::runtime_error("version " + std::to_string(version) + " (this engine reads version 1)");
			}

			auto clip = std::make_shared<AnimationClip>();
			clip->file = file;
			std::string stem = file.substr(file.find_last_of("/\\") + 1);
			if (const size_t dot = stem.find(".foxanim"); dot != std::string::npos) stem = stem.substr(0, dot);
			clip->name = json.value("name", stem);
			clip->loop = json.value("loop", true);
			const float fps = std::max(json.value("fps", 30.0f), 1e-3f);
			if (json.contains("rig") && json["rig"].is_array()) {
				for (const auto& joint : json["rig"]) {
					if (joint.is_string()) clip->rig.push_back(joint.get<std::string>());
				}
			}

			if (!json.contains("tracks") || !json["tracks"].is_array()) {
				throw std::runtime_error("no \"tracks\"");
			}
			float last = 0.0f;
			for (const auto& item : json["tracks"]) {
				Track track;
				track.joint = item.value("joint", std::string());
				if (track.joint.empty()) {
					throw std::runtime_error("a track without a \"joint\"");
				}
				if (item.contains("translation")) track.translation = ReadChannel(item["translation"], 3, fps, track.joint + " translation");
				if (item.contains("rotation")) track.rotation = ReadChannel(item["rotation"], 4, fps, track.joint + " rotation");
				if (item.contains("scale")) track.scale = ReadChannel(item["scale"], 3, fps, track.joint + " scale");
				last = std::max({ last, track.translation.LastTime(), track.rotation.LastTime(), track.scale.LastTime() });
				clip->tracks.push_back(std::move(track));
			}
			clip->duration = json.contains("duration") ? std::max(json["duration"].get<float>(), 0.0f) : last;

			if (json.contains("events") && json["events"].is_array()) {
				for (const auto& item : json["events"]) {
					AnimationEvent event;
					event.time = item.value("time", 0.0f);
					event.name = item.value("name", std::string());
					if (!event.name.empty()) clip->events.push_back(event);
				}
				std::stable_sort(clip->events.begin(), clip->events.end(), [](const AnimationEvent& a, const AnimationEvent& b) { return a.time < b.time; });
			}
			return clip;
		}

		std::shared_ptr<const AnimationClip> AnimationClip::Load(const std::string& file) {
			{
				std::lock_guard<std::mutex> lock(loadedMutex);
				if (auto it = loaded.find(file); it != loaded.end()) {
					return it->second;
				}
			}
			std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(file)), std::ios::binary);
			if (!in) {
				throw std::runtime_error("cannot open " + file);
			}
			std::stringstream text;
			text << in.rdbuf();
			std::shared_ptr<const AnimationClip> clip;
			try {
				clip = Parse(text.str(), file);
			}
			catch (const std::exception& e) {
				throw std::runtime_error(file + ": " + e.what());
			}
			std::lock_guard<std::mutex> lock(loadedMutex);
			loaded[file] = clip;
			return clip;
		}

		void AnimationClip::ForgetLoaded() {
			std::lock_guard<std::mutex> lock(loadedMutex);
			loaded.clear();
		}

		std::vector<int> AnimationClip::Bind(const Skeleton& skeleton) const {
			std::vector<int> binding;
			binding.reserve(tracks.size());
			for (const Track& track : tracks) {
				binding.push_back(skeleton.Find(track.joint));
			}
			return binding;
		}

		void AnimationClip::Sample(float time, const std::vector<int>& binding, Pose& pose) const {
			for (size_t i = 0; i < tracks.size() && i < binding.size(); i++) {
				const int joint = binding[i];
				if (joint < 0 || static_cast<size_t>(joint) >= pose.size()) {
					continue;
				}
				const Track& track = tracks[i];
				if (track.translation.width) pose[joint].translation = track.translation.SampleVec3(time);
				if (track.rotation.width) pose[joint].rotation = track.rotation.SampleQuat(time);
				if (track.scale.width) pose[joint].scale = track.scale.SampleVec3(time);
			}
		}

		void BlendPoses(const Pose& a, const Pose& b, float weight, Pose& out) {
			const size_t count = std::min(a.size(), b.size());
			out.resize(count);
			for (size_t j = 0; j < count; j++) {
				out[j].translation = glm::mix(a[j].translation, b[j].translation, weight);
				out[j].rotation = Slerp(a[j].rotation, b[j].rotation, weight);
				out[j].scale = glm::mix(a[j].scale, b[j].scale, weight);
			}
		}

		// ------------------------------------------------------------------------------------------------------
		// Player
		// ------------------------------------------------------------------------------------------------------

		void AnimationPlayer::SetSkeleton(std::shared_ptr<const Skeleton> newSkeleton) {
			skeleton = std::move(newSkeleton);
			current.binding = current.clip && skeleton ? current.clip->Bind(*skeleton) : std::vector<int>{};
			for (Layer& layer : blend) {
				layer.binding = layer.clip && skeleton ? layer.clip->Bind(*skeleton) : std::vector<int>{};
			}
			fade = fadeElapsed = 0.0f;
			pose = skeleton ? skeleton->rest : Pose{};
			changed = true;
			Evaluate();
		}

		void AnimationPlayer::Play(std::shared_ptr<const AnimationClip> clip, float fadeTime, int loop, float startTime) {
			// Fades from the pose as it is now (whatever was playing or fading)
			fadeFrom = pose;
			fade = std::max(fadeTime, 0.0f);
			fadeElapsed = 0.0f;

			blend.clear();
			blendWeights.clear();
			cycles = 0.0f;
			current = Layer{};
			current.clip = std::move(clip);
			current.loop = loop < 0 ? (current.clip ? current.clip->loop : true) : loop != 0;
			current.binding = current.clip && skeleton ? current.clip->Bind(*skeleton) : std::vector<int>{};
			current.time = Wrap(current, startTime);
			changed = true;
			Evaluate();
		}

		void AnimationPlayer::PlayBlend(const std::vector<std::shared_ptr<const AnimationClip>>& clips, const std::vector<float>& weights,
			float fadeTime, bool loop) {
			fadeFrom = pose;
			fade = std::max(fadeTime, 0.0f);
			fadeElapsed = 0.0f;
			blend.clear();
			for (const auto& clip : clips) {
				Layer layer;
				layer.clip = clip;
				layer.loop = loop;
				layer.binding = clip && skeleton ? clip->Bind(*skeleton) : std::vector<int>{};
				blend.push_back(std::move(layer));
			}
			blendWeights.assign(blend.size(), 0.0f);
			phase = 0.0f;
			cycles = 0.0f;
			SetBlendWeights(weights);
			changed = true;
			Evaluate();
		}

		void AnimationPlayer::SetBlendWeights(const std::vector<float>& weights) {
			if (blend.empty()) {
				return;
			}
			float total = 0.0f;
			for (size_t i = 0; i < blend.size(); i++) {
				const float w = i < weights.size() && blend[i].clip ? std::max(weights[i], 0.0f) : 0.0f;
				blendWeights[i] = w;
				total += w;
			}
			if (total <= 0.0f) {
				blendWeights.assign(blend.size(), 0.0f);
				blendWeights[0] = 1.0f;
				total = 1.0f;
			}
			for (float& w : blendWeights) w /= total;
			PickHeaviest();
			changed = true;
		}

		float AnimationPlayer::BlendDuration() const {
			float duration = 0.0f;
			for (size_t i = 0; i < blend.size(); i++) {
				if (blend[i].clip) duration += blendWeights[i] * blend[i].clip->duration;
			}
			return duration;
		}

		void AnimationPlayer::PickHeaviest() {
			size_t heaviest = 0;
			for (size_t i = 1; i < blend.size(); i++) {
				if (blendWeights[i] > blendWeights[heaviest]) heaviest = i;
			}
			current = blend[heaviest];
		}

		void AnimationPlayer::Stop(float fadeTime) {
			fadeFrom = pose;
			fade = std::max(fadeTime, 0.0f);
			fadeElapsed = 0.0f;
			blend.clear();
			blendWeights.clear();
			cycles = 0.0f;
			current = Layer{};
			changed = true;
			Evaluate();
		}

		bool AnimationPlayer::IsPlaying() const {
			if (!blend.empty()) {
				return current.loop || phase < 1.0f;
			}
			return current.clip && (current.loop || current.time < current.clip->duration);
		}

		void AnimationPlayer::SetTime(float time) {
			if (!blend.empty()) {
				// The heaviest clip's time sets the blend's share of a cycle
				const float duration = current.clip ? current.clip->duration : 0.0f;
				phase = duration > 0.0f ? (current.loop ? std::fmod(std::max(time, 0.0f) / duration, 1.0f) : std::clamp(time / duration, 0.0f, 1.0f)) : 0.0f;
				for (Layer& layer : blend) layer.time = layer.clip ? phase * layer.clip->duration : 0.0f;
				PickHeaviest();
				changed = true;
				Evaluate();
			}
			else if (current.clip) {
				current.time = Wrap(current, time);
				changed = true;
				Evaluate();
			}
		}

		float AnimationPlayer::Wrap(const Layer& layer, float time) {
			const float duration = layer.clip ? layer.clip->duration : 0.0f;
			if (duration <= 0.0f) {
				return 0.0f;
			}
			if (layer.loop) {
				time = std::fmod(time, duration);
				return time < 0.0f ? time + duration : time;
			}
			return std::clamp(time, 0.0f, duration);
		}

		void AnimationPlayer::CollectEvents(const Layer& layer, float from, float to, std::vector<std::string>& events) const {
			const float duration = layer.clip->duration;
			auto collect = [&](float a, float b) {
				for (const AnimationEvent& event : layer.clip->events) {
					if (event.time >= a && event.time < b) events.push_back(event.name);
				}
			};
			if (layer.loop && duration > 0.0f && to >= duration) {
				collect(from, duration);
				collect(0.0f, std::fmod(to, duration));
			}
			else {
				collect(from, layer.loop ? to : std::min(to, duration + 1e-6f));
			}
		}

		void AnimationPlayer::Update(float dt, std::vector<std::string>* events) {
			if (!skeleton || paused) {
				return;
			}
			const bool fading = fade > 0.0f && fadeElapsed < fade;
			fadeElapsed += dt;

			if (!blend.empty()) {
				// In step: the share of a cycle moves at the weighted duration's pace
				const float duration = BlendDuration();
				const float step = duration > 0.0f ? dt * speed / duration : 0.0f;
				const float before = phase;
				float next = phase + step;
				const bool wasPlaying = IsPlaying();
				cycles += std::abs(step);
				phase = current.loop ? next - std::floor(next) : std::clamp(next, 0.0f, 1.0f);
				// The heaviest clip's events (its feet are the ones seen)
				if (events && speed > 0.0f && wasPlaying && current.clip && !current.clip->events.empty()) {
					const float d = current.clip->duration;
					CollectEvents(current, before * d, (before + step) * d, *events);
				}
				for (Layer& layer : blend) layer.time = layer.clip ? phase * layer.clip->duration : 0.0f;
				PickHeaviest();
				if (wasPlaying || fading || before != phase) {
					changed = true;
				}
			}
			else if (current.clip) {
				const float duration = current.clip->duration;
				const float from = current.time;
				float to = from + dt * speed;
				const bool wasPlaying = IsPlaying();

				// The events passed on the way (going forward): [from, to), round the end when it loops
				if (events && speed > 0.0f && wasPlaying && !current.clip->events.empty()) {
					CollectEvents(current, from, to, *events);
				}
				if (duration > 0.0f) {
					cycles += std::abs(dt * speed) / duration;
				}
				current.time = Wrap(current, to);
				if (wasPlaying || fading || from != current.time) {
					changed = true;
				}
			}
			else if (fading) {
				changed = true;
			}
			Evaluate();
		}

		void AnimationPlayer::SampleLayer(const Layer& layer, Pose& out) const {
			out = skeleton->rest;
			if (layer.clip) {
				layer.clip->Sample(layer.time, layer.binding, out);
			}
		}

		void AnimationPlayer::Evaluate() {
			if (!skeleton) {
				pose.clear();
				return;
			}
			Pose target;
			if (!blend.empty()) {
				// Each clip with any weight, mixed in turn: the running mix takes each next clip by its share so far
				float total = 0.0f;
				Pose sampled;
				for (size_t i = 0; i < blend.size(); i++) {
					const float w = blendWeights[i];
					if (w <= 1e-4f || !blend[i].clip) continue;
					if (total <= 0.0f) {
						SampleLayer(blend[i], target);
						total = w;
						continue;
					}
					SampleLayer(blend[i], sampled);
					total += w;
					Pose mixed;
					BlendPoses(target, sampled, w / total, mixed);
					target = std::move(mixed);
				}
				if (total <= 0.0f) {
					target = skeleton->rest;
				}
			}
			else {
				SampleLayer(current, target);
			}
			if (fade > 0.0f && fadeElapsed < fade && fadeFrom.size() == target.size()) {
				// Eased: starts and ends gently
				const float u = std::clamp(fadeElapsed / fade, 0.0f, 1.0f);
				BlendPoses(fadeFrom, target, u * u * (3.0f - 2.0f * u), pose);
			}
			else {
				pose = std::move(target);
			}
		}
	}
}
