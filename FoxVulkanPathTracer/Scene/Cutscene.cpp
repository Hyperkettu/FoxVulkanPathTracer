#include "FoxRenderer.h"

#include <algorithm>

namespace Fox {

	namespace Scene {

		namespace {
			float Eased(CutsceneCameraKey::Ease ease, float u) {
				u = glm::clamp(u, 0.0f, 1.0f);
				switch (ease) {
				case CutsceneCameraKey::Ease::Linear: return u;
				case CutsceneCameraKey::Ease::In: return u * u;
				case CutsceneCameraKey::Ease::Out: return 1.0f - (1.0f - u) * (1.0f - u);
				default: return u * u * (3.0f - 2.0f * u);
				}
			}

			glm::vec3 CatmullRom(const glm::vec3& p0, const glm::vec3& p1, const glm::vec3& p2, const glm::vec3& p3, float t) {
				const float t2 = t * t, t3 = t2 * t;
				return 0.5f * (2.0f * p1 + (p2 - p0) * t + (2.0f * p0 - 5.0f * p1 + 4.0f * p2 - p3) * t2 + (3.0f * p1 - p0 - 3.0f * p2 + p3) * t3);
			}
		}

		bool Cutscene::CameraAt(float time, View& view,
			const std::function<bool(const std::string&, glm::mat4&)>& entityMatrix,
			const std::function<bool(const std::string&, float, glm::vec3&, glm::vec3&)>& pathPose) const {
			if (camera.empty()) {
				return false;
			}
			// A key where it is now: its entities resolved
			auto resolve = [&](const CutsceneCameraKey& key, glm::vec3& position, glm::vec3& target) {
				glm::mat4 m;
				position = !key.positionEntity.empty() && entityMatrix(key.positionEntity, m) ? glm::vec3(m * glm::vec4(key.position, 1.0f)) : key.position;
				target = !key.lookAt.empty() && entityMatrix(key.lookAt, m) ? glm::vec3(m[3]) + key.target : key.target;
			};

			size_t k = 0;
			while (k + 1 < camera.size() && camera[k + 1].time <= time) {
				k++;
			}
			const CutsceneCameraKey& key = camera[k];
			view.fov = key.fov;

			// Flying a camera path
			if (!key.path.empty() && time >= key.time) {
				glm::vec3 position, forward;
				if (pathPose(key.path, time - key.time, position, forward)) {
					view.position = position;
					view.forward = glm::dot(forward, forward) > 1e-12f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f);
					return true;
				}
			}

			glm::vec3 p1, t1;
			resolve(key, p1, t1);
			const bool moves = k + 1 < camera.size() && !camera[k + 1].cut && time >= key.time && camera[k + 1].time > key.time;
			glm::vec3 position = p1, target = t1;
			if (moves) {
				const CutsceneCameraKey& next = camera[k + 1];
				glm::vec3 p2, t2;
				resolve(next, p2, t2);
				glm::vec3 p0 = p1, t0 = t1, p3 = p2, t3 = t2;
				if (k > 0 && !key.cut && camera[k - 1].path.empty()) resolve(camera[k - 1], p0, t0);
				if (k + 2 < camera.size() && !camera[k + 2].cut) resolve(camera[k + 2], p3, t3);
				const float u = Eased(key.ease, (time - key.time) / (next.time - key.time));
				position = CatmullRom(p0, p1, p2, p3, u);
				target = CatmullRom(t0, t1, t2, t3, u);
				view.fov = glm::mix(key.fov, next.fov, u);
			}
			view.position = position;
			const glm::vec3 forward = target - position;
			view.forward = glm::dot(forward, forward) > 1e-12f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f);
			return true;
		}

		const char* CutsceneEventTypeName(CutsceneEvent::Type type) {
			using T = CutsceneEvent::Type;
			switch (type) {
			case T::Animation: return "Animation";
			case T::StopAnimation: return "Stop animation";
			case T::WalkTo: return "Walk to";
			case T::MoveTo: return "Move to";
			case T::Teleport: return "Teleport";
			case T::LookAt: return "Look at";
			case T::StopLooking: return "Stop looking";
			case T::Morph: return "Morph";
			case T::Sound: return "Sound";
			case T::StopSound: return "Stop sound";
			case T::Subtitle: return "Subtitle";
			case T::Show: return "Show";
			case T::Hide: return "Hide";
			case T::Script: return "Script event";
			case T::Expression: return "Expression";
			case T::Talk: return "Talk";
			case T::Eyes: return "Eyes";
			default: return "?";
			}
		}

		CutsceneEventFields CutsceneEventFieldsOf(CutsceneEvent::Type type) {
			using T = CutsceneEvent::Type;
			CutsceneEventFields f;
			switch (type) {
			case T::Animation: f.name = true; f.nameLabel = "Clip"; f.fade = true; f.loop = true; break;
			case T::StopAnimation: f.fade = true; break;
			case T::WalkTo: f.position = true; f.target = true; f.targetLabel = "To entity"; break;
			case T::MoveTo: f.position = true; f.rotation = true; f.duration = true; break;
			case T::Teleport: f.position = true; f.rotation = true; break;
			case T::LookAt: f.target = true; f.targetLabel = "At entity"; f.position = true; break;
			case T::StopLooking: break;
			case T::Morph: f.name = true; f.nameLabel = "Morph target"; f.value = true; break;
			case T::Sound: break;
			case T::StopSound: f.fade = true; break;
			case T::Subtitle: f.entity = false; f.name = true; f.nameLabel = "Text"; f.target = true; f.targetLabel = "Speaker"; f.duration = true; break;
			case T::Show: case T::Hide: break;
			case T::Script: f.name = true; f.nameLabel = "Event"; break;
			case T::Expression: f.name = true; f.nameLabel = "Expression"; f.value = true; f.fade = true; break;
			case T::Eyes: f.target = true; f.targetLabel = "Look at"; f.rotation = true; break;
			case T::Talk: f.name = true; f.nameLabel = "Line"; f.target = true; f.targetLabel = "Subtitle speaker"; f.duration = true; f.value = true; break;
			}
			return f;
		}
	}
}
