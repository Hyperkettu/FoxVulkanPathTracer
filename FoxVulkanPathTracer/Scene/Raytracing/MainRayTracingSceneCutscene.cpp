// Cutscenes (Scene/Cutscene.h): the scene's timelines, played while the game plays. Each frame (before the scripts)
// the playing one advances: its events whose time has come happen in time order, glides move their entities, and its
// camera keys give the view the renderer looks through (instead of the game's camera). Its letterbox, fades and
// subtitles are drawn over the image (UI/GameUI.cpp, DrawCutsceneOverlay). While it blocks input the scripts see no
// keys or clicks; Space or Enter skips a skippable one: what is left happens at once, as it would have ended (no
// sounds, subtitles or walks: walkers are put where they were going).

#include "FoxRenderer.h"

#include <algorithm>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				// Script events (ManagedApi::Event kinds): a cutscene's named event, its start and its end
				constexpr int32_t EVENT_CUTSCENE = 1, EVENT_CUTSCENE_START = 2, EVENT_CUTSCENE_END = 3;
			}

			MainRayTracingScene::Entity MainRayTracingScene::FindCutsceneEntity(const std::string& name) {
				if (name.empty()) {
					return Entity{};
				}
				if (auto found = cutscenePlayer.entities.find(name); found != cutscenePlayer.entities.end()
					&& graph.IsValid(found->second) && graph.GetName(found->second) == name) {
					return found->second;
				}
				for (Entity entity : graph.DepthFirst()) {
					if (graph.GetName(entity) == name) {
						cutscenePlayer.entities[name] = entity;
						return entity;
					}
				}
				return Entity{};
			}

			int MainRayTracingScene::FindCutscene(const std::string& name) const {
				for (size_t i = 0; i < cutscenes.size(); i++) {
					if (cutscenes[i].name == name) return static_cast<int>(i);
				}
				return -1;
			}

			bool MainRayTracingScene::PlayCutscene(int index) {
				if (!physicsPlaying || index < 0 || index >= static_cast<int>(cutscenes.size())) {
					return false;
				}
				if (cutscenePlayer.index >= 0) {
					EndCutscene(false);
				}
				const Fox::Scene::Cutscene& cutscene = cutscenes[index];
				cutscenePlayer.index = index;
				cutscenePlayer.time = 0.0f;
				cutscenePlayer.paused = false;
				cutscenePlayer.nextEvent = 0;
				cutscenePlayer.glides.clear();
				cutscenePlayer.subtitle = {};
				cutscenePlayer.afterFade = 0.0f;
				cutscenePlayer.order.resize(cutscene.events.size());
				for (size_t i = 0; i < cutscenePlayer.order.size(); i++) cutscenePlayer.order[i] = i;
				std::stable_sort(cutscenePlayer.order.begin(), cutscenePlayer.order.end(),
					[&](size_t a, size_t b) { return cutscene.events[a].time < cutscene.events[b].time; });
				std::cout << "Cutscene: " << cutscene.name << "\n";
				if (Fox::Scripting::ScriptHost* host = GetScripts()) {
					host->Event(0, EVENT_CUTSCENE_START, cutscene.name.c_str(), "");
				}
				return true;
			}

			void MainRayTracingScene::StopCutscene() {
				if (cutscenePlayer.index >= 0) {
					EndCutscene(false);
				}
			}

			void MainRayTracingScene::SkipCutscene() {
				if (cutscenePlayer.index < 0) {
					return;
				}
				const Fox::Scene::Cutscene& cutscene = cutscenes[cutscenePlayer.index];
				// What is left happens now, as the cutscene would have left it
				while (cutscenePlayer.nextEvent < cutscenePlayer.order.size()) {
					const auto& event = cutscene.events[cutscenePlayer.order[cutscenePlayer.nextEvent++]];
					if (event.time <= cutscene.duration) {
						FireCutsceneEvent(cutscene, event, true);
					}
				}
				for (const auto& glide : cutscenePlayer.glides) {
					if (graph.IsValid(glide.entity)) graph.SetWorldTransform(glide.entity, glide.to);
				}
				cutscenePlayer.glides.clear();
				graph.UpdateTransforms();
				EndCutscene(true);
			}

			void MainRayTracingScene::EndCutscene(bool skipped) {
				const Fox::Scene::Cutscene& cutscene = cutscenes[cutscenePlayer.index];
				const std::string name = cutscene.name;
				// Back from black (it faded to black at its end, or was cut short)
				cutscenePlayer.afterFadeLength = std::max(cutscene.fadeOut, skipped ? 0.4f : 0.0f);
				cutscenePlayer.afterFade = cutscenePlayer.afterFadeLength;
				cutscenePlayer.index = -1;
				cutscenePlayer.glides.clear();
				cutscenePlayer.subtitle = {};
				std::cout << "Cutscene: " << name << (skipped ? " skipped\n" : " ended\n");
				if (Fox::Scripting::ScriptHost* host = GetScripts()) {
					host->Event(0, EVENT_CUTSCENE_END, name.c_str(), skipped ? "skipped" : "");
				}
			}

			void MainRayTracingScene::FireCutsceneEvent(const Fox::Scene::Cutscene& cutscene, const Fox::Scene::CutsceneEvent& event, bool skipping) {
				using Type = Fox::Scene::CutsceneEvent::Type;
				auto& registry = graph.GetRegistry();
				const Entity entity = FindCutsceneEntity(event.entity);
				const bool valid = graph.IsValid(entity);
				auto place = [&](const glm::vec3& position, const glm::vec3& rotation) {
					Fox::Scene::Transform transform = graph.GetWorldTransform(entity);
					transform.position = position;
					transform.rotation = glm::quat(glm::radians(rotation));
					return transform;
				};
				switch (event.type) {
				case Type::Animation:
					if (valid) PlayAnimation(entity, event.name, skipping ? 0.0f : event.fade, event.loop);
					break;
				case Type::StopAnimation:
					if (valid) StopAnimation(entity, skipping ? 0.0f : event.fade);
					break;
				case Type::WalkTo: {
					if (!valid) break;
					glm::vec3 to = event.position;
					if (const Entity target = FindCutsceneEntity(event.target); graph.IsValid(target)) to = glm::vec3(graph.GetWorldMatrix(target)[3]);
					if (skipping) {
						// Put where it was going (standing on the ground there)
						Fox::Scene::Transform transform = graph.GetWorldTransform(entity);
						transform.position = glm::vec3(to.x, GetGroundHeightAt(to.x, to.z), to.z);
						graph.SetWorldTransform(entity, transform);
					}
					SetNavTarget(entity, to);
					break;
				}
				case Type::MoveTo:
					if (!valid) break;
					if (skipping || event.duration <= 0.0f) graph.SetWorldTransform(entity, place(event.position, event.rotation));
					else cutscenePlayer.glides.push_back({ entity, graph.GetWorldTransform(entity), place(event.position, event.rotation), event.time, event.duration });
					break;
				case Type::Teleport:
					if (valid) graph.SetWorldTransform(entity, place(event.position, event.rotation));
					break;
				case Type::LookAt:
				case Type::StopLooking: {
					auto* ik = valid ? registry.TryGet<Fox::Scene::IKComponent>(entity) : nullptr;
					if (!ik) break;
					if (event.type == Type::StopLooking) {
						ik->lookAt.enabled = false;
						break;
					}
					ik->lookAt.target = Fox::Scene::IKTarget{};
					ik->lookAt.target.entity = event.target;
					ik->lookAt.target.point = event.position;
					ik->lookAt.enabled = true;
					break;
				}
				case Type::Morph: {
					if (!valid) break;
					auto* morph = registry.TryGet<Fox::Scene::MorphComponent>(entity);
					if (!morph) morph = &registry.Add<Fox::Scene::MorphComponent>(entity);
					auto weight = std::find_if(morph->weights.begin(), morph->weights.end(), [&](const auto& w) { return w.target == event.name; });
					if (weight == morph->weights.end()) morph->weights.push_back({ event.name, event.value });
					else weight->weight = event.value;
					// The cutscene has it now: waves on it stop
					for (auto& wave : morph->waves) {
						if (wave.target == event.name) wave.enabled = false;
					}
					break;
				}
				case Type::Sound:
					if (valid && !skipping) PlayEntitySound(entity);
					break;
				case Type::StopSound:
					if (valid) StopEntitySound(entity, skipping ? 0.0f : event.fade);
					break;
				case Type::Subtitle:
					if (!skipping) cutscenePlayer.subtitle = { event.target, event.name, event.time + std::max(event.duration, 0.1f) };
					break;
				case Type::Show:
				case Type::Hide:
					if (valid) graph.SetActive(entity, event.type == Type::Show);
					break;
				case Type::Script:
					if (Fox::Scripting::ScriptHost* host = GetScripts()) {
						// No entity named: every script hears it
						host->Event(valid ? ScriptId(entity) : 0, EVENT_CUTSCENE, event.name.c_str(), cutscene.name.c_str());
					}
					break;
				case Type::Expression:
					if (valid) SetFaceExpression(entity, event.name, event.value, skipping ? 0.0f : event.fade);
					break;
				case Type::Eyes:
					if (!valid) break;
					if (event.target.empty()) SetFaceGaze(entity, event.rotation.y, event.rotation.x);
					else SetFaceLookAt(entity, event.target);
					break;
				case Type::Talk: {
					if (!valid || skipping) {
						if (valid) FaceStopTalking(entity);
						break;
					}
					FaceSay(entity, event.name, event.duration, event.value);
					// The line as a subtitle too, while it is said
					if (!event.target.empty()) {
						float length = event.duration;
						if (const auto* face = registry.TryGet<Fox::Scene::FaceComponent>(entity); face && length <= 0.0f) length = face->state.speechLength;
						cutscenePlayer.subtitle = { event.target, event.name, event.time + std::max(length, 0.1f) + 0.3f };
					}
					break;
				}
				}
			}

			void MainRayTracingScene::UpdateCutscene(float dt) {
				// The game started: a cutscene that plays on start; stopped: none plays (the scene went back as it was)
				if (physicsPlaying != cutscenePlayer.wasPlaying) {
					cutscenePlayer.wasPlaying = physicsPlaying;
					cutscenePlayer.index = -1;
					cutscenePlayer.afterFade = 0.0f;
					cutscenePlayer.glides.clear();
					cutscenePlayer.subtitle = {};
					cutscenePlayer.entities.clear();
					if (physicsPlaying) {
						for (size_t i = 0; i < cutscenes.size(); i++) {
							if (cutscenes[i].playOnStart) {
								PlayCutscene(static_cast<int>(i));
								break;
							}
						}
					}
				}
				if (cutscenePlayer.afterFade > 0.0f) {
					cutscenePlayer.afterFade = std::max(cutscenePlayer.afterFade - dt, 0.0f);
				}
				if (cutscenePlayer.index < 0 || !physicsPlaying) {
					return;
				}
				const Fox::Scene::Cutscene& cutscene = cutscenes[cutscenePlayer.index];

				// Skipping (Space or Enter, newly pressed), then the scripts see nothing of the input
				auto pressed = [&](int code) { return scriptInput.keys[code] && !scriptInput.previousKeys[code]; };
				const bool skip = cutscene.skippable && cutscenePlayer.time > 0.2f
					&& (pressed(SDL_SCANCODE_SPACE) || pressed(SDL_SCANCODE_RETURN) || pressed(SDL_SCANCODE_KP_ENTER));
				if (cutscene.blockInput) {
					std::memset(scriptInput.keys, 0, sizeof(scriptInput.keys));
					std::memset(scriptInput.previousKeys, 0, sizeof(scriptInput.previousKeys));
					std::memset(scriptInput.buttons, 0, sizeof(scriptInput.buttons));
					std::memset(scriptInput.previousButtons, 0, sizeof(scriptInput.previousButtons));
					scriptInput.mouseDelta = glm::vec2(0.0f);
				}
				if (skip) {
					SkipCutscene();
					return;
				}

				if (!cutscenePlayer.paused) {
					cutscenePlayer.time += dt;
				}
				const float now = std::min(cutscenePlayer.time, cutscene.duration);
				while (cutscenePlayer.nextEvent < cutscenePlayer.order.size()) {
					const auto& event = cutscene.events[cutscenePlayer.order[cutscenePlayer.nextEvent]];
					if (event.time > now) break;
					cutscenePlayer.nextEvent++;
					FireCutsceneEvent(cutscene, event, false);
					if (cutscenePlayer.index < 0) return; // A script event's handler stopped it
				}

				// Glides: smoothly from where each entity was to where it goes
				bool moved = false;
				for (auto it = cutscenePlayer.glides.begin(); it != cutscenePlayer.glides.end();) {
					if (!graph.IsValid(it->entity)) {
						it = cutscenePlayer.glides.erase(it);
						continue;
					}
					float u = glm::clamp((now - it->start) / std::max(it->duration, 1e-3f), 0.0f, 1.0f);
					u = u * u * (3.0f - 2.0f * u);
					Fox::Scene::Transform transform = it->to;
					transform.position = glm::mix(it->from.position, it->to.position, u);
					transform.rotation = glm::slerp(it->from.rotation, it->to.rotation, u);
					transform.scale = glm::mix(it->from.scale, it->to.scale, u);
					graph.SetWorldTransform(it->entity, transform);
					moved = true;
					it = u >= 1.0f ? cutscenePlayer.glides.erase(it) : std::next(it);
				}
				if (moved) {
					graph.UpdateTransforms();
				}
				if (cutscenePlayer.time >= cutscene.duration) {
					EndCutscene(false);
				}
			}

			bool MainRayTracingScene::CutsceneViewAt(int index, float time, Fox::Scene::Cutscene::View& view) {
				if (index < 0 || index >= static_cast<int>(cutscenes.size())) {
					return false;
				}
				return cutscenes[index].CameraAt(time, view,
					[this](const std::string& name, glm::mat4& matrix) {
						const Entity entity = FindCutsceneEntity(name);
						if (!graph.IsValid(entity)) return false;
						matrix = graph.GetWorldMatrix(entity);
						return true;
					},
					[this](const std::string& name, float seconds, glm::vec3& position, glm::vec3& forward) {
						for (const auto& path : cameraManager.GetPaths()) {
							if (path.name == name && path.IsFlyable()) {
								const auto pose = path.PoseAt(seconds);
								position = pose.position;
								forward = pose.forward;
								return true;
							}
						}
						return false;
					});
			}

			bool MainRayTracingScene::GetCutsceneView(Fox::Scene::Cutscene::View& view) {
				if (cutscenePlayer.index < 0 || !physicsPlaying) {
					return false;
				}
				return CutsceneViewAt(cutscenePlayer.index, std::min(cutscenePlayer.time, cutscenes[cutscenePlayer.index].duration), view);
			}

			MainRayTracingScene::CutsceneOverlay MainRayTracingScene::GetCutsceneOverlay() const {
				CutsceneOverlay overlay;
				if (cutscenePlayer.index >= 0 && physicsPlaying) {
					const Fox::Scene::Cutscene& cutscene = cutscenes[cutscenePlayer.index];
					const float t = std::min(cutscenePlayer.time, cutscene.duration);
					overlay.playing = true;
					overlay.hideUI = cutscene.hideUI;
					overlay.skippable = cutscene.skippable;
					if (cutscene.letterbox) {
						// The bars slide in over half a second and out over the last half second
						const float in = glm::clamp(t / 0.5f, 0.0f, 1.0f), out = glm::clamp((cutscene.duration - t) / 0.5f, 0.0f, 1.0f);
						const float amount = std::min(in, out);
						overlay.letterbox = cutscene.letterboxSize * amount * amount * (3.0f - 2.0f * amount);
					}
					if (cutscene.fadeIn > 0.0f && t < cutscene.fadeIn) overlay.fade = std::max(overlay.fade, 1.0f - t / cutscene.fadeIn);
					if (cutscene.fadeOut > 0.0f && cutscene.duration - t < cutscene.fadeOut) {
						overlay.fade = std::max(overlay.fade, 1.0f - (cutscene.duration - t) / cutscene.fadeOut);
					}
					if (!cutscenePlayer.subtitle.text.empty() && t < cutscenePlayer.subtitle.until) {
						overlay.speaker = cutscenePlayer.subtitle.speaker;
						overlay.text = cutscenePlayer.subtitle.text;
					}
				}
				else if (cutscenePlayer.afterFade > 0.0f && cutscenePlayer.afterFadeLength > 0.0f && physicsPlaying) {
					overlay.fade = cutscenePlayer.afterFade / cutscenePlayer.afterFadeLength;
				}
				return overlay;
			}

			std::string MainRayTracingScene::GetPlayingCutscene() const {
				return cutscenePlayer.index >= 0 ? cutscenes[cutscenePlayer.index].name : std::string();
			}
		}
	}
}
