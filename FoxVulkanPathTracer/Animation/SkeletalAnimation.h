#pragma once

#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Fox {

	namespace Core::Loaders::GLTF {
		struct SkinData;
	}

	namespace Animation {

		// Skinned models and their animations (see FoxAnimationFormat.md): a rig's joints from its .glb, clips of
		// keyed joint transforms from .foxanim files, and a player that samples and cross fades them.

		// A joint's transform relative to its parent joint
		struct JointPose {
			glm::vec3 translation{ 0.0f };
			glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 scale{ 1.0f };

			glm::mat4 Matrix() const;
		};
		using Pose = std::vector<JointPose>; // One per joint of a skeleton

		// The joints of a rig, as a skinned model's file has them
		struct Skeleton {
			std::vector<std::string> names;
			std::vector<int> parents;             // -1: a root
			std::vector<glm::mat4> preTransforms; // Non-joint nodes between a joint and its parent joint (the armature)
			std::vector<glm::mat4> inverseBinds;
			Pose rest;
			std::vector<int> order;               // Parents before their children

			static std::shared_ptr<Skeleton> FromSkin(const Fox::Core::Loaders::GLTF::SkinData& skin);

			size_t Count() const { return names.size(); }
			int Find(const std::string& name) const; // -1 if there is no such joint
			// Model space matrices of every joint in a pose
			void ModelMatrices(const Pose& pose, std::vector<glm::mat4>& model) const;

		private:
			std::unordered_map<std::string, int> byName;
		};

		// Keys of one property of a joint
		struct Channel {
			std::vector<float> times;  // Empty: evenly spaced at fps
			std::vector<float> values; // width numbers per key
			int width = 0;             // 3 (translation, scale) or 4 (rotation x y z w); 0: no channel
			float fps = 30.0f;
			bool step = false;

			size_t KeyCount() const { return width > 0 ? values.size() / static_cast<size_t>(width) : 0; }
			float LastTime() const;
			// The value at a time, between its keys (rotations: shortest spherical interpolation)
			glm::vec3 SampleVec3(float time) const;
			glm::quat SampleQuat(float time) const;

		private:
			// The keys around a time and how far it is from the first to the second
			void Keys(float time, size_t& a, size_t& b, float& u) const;
		};

		struct Track {
			std::string joint;
			Channel translation, rotation, scale;
		};

		struct AnimationEvent {
			float time = 0.0f;
			std::string name;
		};

		// One animation: a .foxanim file
		struct AnimationClip {
			std::string name;
			std::string file;
			float duration = 0.0f;
			bool loop = true;
			std::vector<std::string> rig;
			std::vector<Track> tracks;
			std::vector<AnimationEvent> events; // By time

			// Loads (once per file; Reload forgets them all, for edited files). Throws std::runtime_error.
			static std::shared_ptr<const AnimationClip> Load(const std::string& file);
			static void ForgetLoaded();
			// Parses a clip from JSON text; file names it (and gives its default name)
			static std::shared_ptr<AnimationClip> Parse(const std::string& text, const std::string& file);

			// Per track, the joint of the skeleton it moves (-1: the skeleton has no such joint)
			std::vector<int> Bind(const Skeleton& skeleton) const;
			// Its pose at a time: the channels it has replace those joints' rest values (pose starts as given)
			void Sample(float time, const std::vector<int>& binding, Pose& pose) const;
		};

		// pose = a blended towards b by weight (0: a, 1: b)
		void BlendPoses(const Pose& a, const Pose& b, float weight, Pose& out);

		// Plays clips on one skeleton: the clip playing, cross faded from the one before over a fade time
		class AnimationPlayer {
		public:
			void SetSkeleton(std::shared_ptr<const Skeleton> skeleton);
			const std::shared_ptr<const Skeleton>& GetSkeleton() const { return skeleton; }

			// From the start (or at startTime), fading in over fade seconds from what played before. loop: -1 the clip's own,
			// 0 once (holds its last pose), 1 repeats.
			void Play(std::shared_ptr<const AnimationClip> clip, float fade, int loop = -1, float startTime = 0.0f);
			// Several clips at once, blended by weight and played in step: each clip's time is the same share of its own
			// duration, so a walk and a run blended keep their feet together. Weights change with SetBlendWeights.
			void PlayBlend(const std::vector<std::shared_ptr<const AnimationClip>>& clips, const std::vector<float>& weights, float fade,
				bool loop = true);
			void SetBlendWeights(const std::vector<float>& weights);
			bool IsBlending() const { return !blend.empty(); }
			// Cycles played since Play (1: through once), unwrapped: a state machine's exit times
			float GetCycles() const { return cycles; }
			// Fades back to the rest pose
			void Stop(float fade = 0.0f);
			void SetPaused(bool paused) { this->paused = paused; }
			bool IsPaused() const { return paused; }
			void SetSpeed(float speed) { this->speed = speed; }
			float GetSpeed() const { return speed; }

			// Moves time on (dt * speed). The events the playing clip passed (by name) go to events when given.
			void Update(float dt, std::vector<std::string>* events = nullptr);

			const std::shared_ptr<const AnimationClip>& GetClip() const { return current.clip; }
			// Playing: a clip that loops, or one that has not reached its end
			bool IsPlaying() const;
			float GetTime() const { return current.time; }
			void SetTime(float time);
			const Pose& GetPose() const { return pose; }
			// Changes since the pose was last taken (MarkPoseTaken): it needs to be skinned again
			bool PoseChanged() const { return changed; }
			void MarkPoseTaken() { changed = false; }

		private:
			struct Layer {
				std::shared_ptr<const AnimationClip> clip;
				std::vector<int> binding;
				float time = 0.0f;
				bool loop = true;
			};

			void Evaluate();
			void SampleLayer(const Layer& layer, Pose& out) const;
			static float Wrap(const Layer& layer, float time);
			void CollectEvents(const Layer& layer, float from, float to, std::vector<std::string>& events) const;
			float BlendDuration() const;     // The weighted duration of the blend's clips
			void PickHeaviest();             // current: the blend's heaviest clip (what scripts ask about)

			std::shared_ptr<const Skeleton> skeleton;
			Layer current;             // Clip null: the rest pose
			std::vector<Layer> blend;  // PlayBlend: these instead of current (current mirrors the heaviest)
			std::vector<float> blendWeights;
			float phase = 0.0f;        // The blend's share of a cycle
			float cycles = 0.0f;
			Pose fadeFrom;             // The pose when the clip changed: faded from over fade seconds
			float fade = 0.0f, fadeElapsed = 0.0f;
			float speed = 1.0f;
			bool paused = false;
			Pose pose;
			bool changed = true;
		};
	}
}
