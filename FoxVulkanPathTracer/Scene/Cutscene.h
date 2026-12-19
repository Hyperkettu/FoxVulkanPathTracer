#pragma once

#include <functional>
#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// A cutscene: a timeline the game plays while the player watches. Its camera keys move the view (free shots,
		// shots that follow or frame entities, flights along the scene's camera paths, hard cuts) and its events make
		// things happen at their times: characters play clips, walk or glide somewhere, look at things, show an
		// expression, talk (FaceComponent: lip sync from the line's text) and turn their eyes, set morph targets, sounds play, subtitles show, entities appear and vanish, scripts hear named
		// events. Letterbox bars and fades frame it; the player can skip it (Space or Enter) when it allows that, which
		// puts everything where the cutscene would have left it. Played by MainRayTracingScene (MainRayTracingSceneCutscene.cpp),
		// from scripts (Fox.Cutscenes) or on start; kept in the scene file ("cutscenes").
		struct CutsceneCameraKey {
			float time = 0.0f;               // Seconds into the cutscene
			bool cut = false;                // A hard cut to this key (no move from the previous one)
			enum class Ease { Smooth, Linear, In, Out };
			Ease ease = Ease::Smooth;        // How the camera moves from this key to the next
			glm::vec3 position{ 0.0f };      // World, or an offset from positionEntity (in its frame)
			glm::vec3 target{ 0.0f, 0.0f, -1.0f }; // Looked at: world, or an offset from lookAt (world axes)
			float fov = 60.0f;               // Degrees, vertical
			std::string positionEntity;      // Follows this entity (position is then in its frame)
			std::string lookAt;              // Looks at this entity (target is then an offset from it)
			std::string path;                // A camera path of the scene flown from this key's time (until the next key)
		};

		struct CutsceneEvent {
			enum class Type {
				Animation,      // entity plays clip name (fade, loop: -1 the clip's own, 0 once, 1 repeat)
				StopAnimation,  // entity's animation stops (fade)
				WalkTo,         // entity (a NavAgent) walks to position, or to the entity target
				MoveTo,         // entity glides to position and rotation (degrees) over duration
				Teleport,       // entity is put at position and rotation at once
				LookAt,         // entity's IK looks at target (an entity; position: an offset), or at position
				StopLooking,    // entity's IK look fades out
				Morph,          // entity's morph target name to weight value
				Sound,          // entity's Sound component plays
				StopSound,      // entity's sound stops (fade)
				Subtitle,       // text name for duration seconds; target: the speaker (shown before it)
				Show,           // entity becomes active
				Hide,           // entity becomes inactive
				Script,         // scripts of entity (none: every script) hear event name (OnCutsceneEvent)
				Expression,     // entity's face shows expression name at weight value, blended over fade seconds
				Talk,           // entity says line name (its mouth moves) over duration (0: at its speech rate) with intensity
				                // value; target: the speaker's name for a subtitle of the line (empty: none)
				Eyes,           // entity's eyes follow target (an entity, "Camera": the view), or (no target) turn to the gaze
				                // rotation: y yaw (+: to its left), x pitch (+: up), degrees
			};
			float time = 0.0f;
			Type type = Type::Script;
			std::string entity;
			std::string target;
			std::string name;
			glm::vec3 position{ 0.0f };
			glm::vec3 rotation{ 0.0f };
			float value = 1.0f;
			float duration = 2.0f;
			float fade = 0.25f;
			int loop = -1;
		};

		struct Cutscene {
			std::string name = "Cutscene";
			float duration = 10.0f;          // Seconds; it ends there (events after it never happen)
			bool playOnStart = false;        // Plays when the game starts
			bool skippable = true;           // Space or Enter skips to the end
			bool letterbox = true;           // Black bars above and below
			float letterboxSize = 0.12f;     // Each bar's height, as a fraction of the screen
			bool hideUI = true;              // The game's UI (sprites, screen texts) hidden while it plays
			bool blockInput = true;          // Scripts see no keys or clicks while it plays
			float fadeIn = 0.6f;             // Seconds from black at the start
			float fadeOut = 0.6f;            // Seconds to black at the end, and back from it after
			std::vector<CutsceneCameraKey> camera; // In time order (none: the camera stays the game's)
			std::vector<CutsceneEvent> events;     // Any order (sorted when it plays)

			// Where the camera is at time: false when the cutscene has no camera keys. entityMatrix gives an entity's
			// world matrix by name (false: none); pathPose a camera path's pose at seconds into it (false: none).
			struct View {
				glm::vec3 position{ 0.0f };
				glm::vec3 forward{ 0.0f, 0.0f, -1.0f };
				float fov = 60.0f;
			};
			bool CameraAt(float time, View& view,
				const std::function<bool(const std::string&, glm::mat4&)>& entityMatrix,
				const std::function<bool(const std::string&, float, glm::vec3&, glm::vec3&)>& pathPose) const;
		};

		const char* CutsceneEventTypeName(CutsceneEvent::Type type);
		// Which of an event's fields mean something for its type
		struct CutsceneEventFields {
			bool entity = true, target = false, name = false, position = false, rotation = false, value = false,
				duration = false, fade = false, loop = false;
			const char* nameLabel = "Name";
			const char* targetLabel = "Target";
		};
		CutsceneEventFields CutsceneEventFieldsOf(CutsceneEvent::Type type);
	}
}
