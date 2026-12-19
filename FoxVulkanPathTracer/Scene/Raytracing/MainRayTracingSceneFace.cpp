// Faces (FaceComponent): expressions, talking, blinking and eyes on a model's morph targets. Each frame, while it plays
// (or in edit mode when the face allows it), a face blends its weights towards the expression shown, moves its mouth
// through the visemes of the line it says, blinks now and then, and turns its eyes to where they look; UpdateMorphs adds
// what it gives to the targets' other weights.

#include "FoxRenderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				float Random01(uint32_t& seed) {
					seed = seed * 1664525u + 1013904223u;
					return static_cast<float>(seed >> 8) / 16777216.0f;
				}
			}

			Fox::Scene::FaceComponent* MainRayTracingScene::EnsureFace(Entity entity) {
				if (!graph.IsValid(entity)) {
					return nullptr;
				}
				auto& registry = graph.GetRegistry();
				Fox::Scene::FaceComponent* face = registry.TryGet<Fox::Scene::FaceComponent>(entity);
				if (!face) {
					face = &registry.Add<Fox::Scene::FaceComponent>(entity);
				}
				if (!face->defaultsMade) {
					Fox::Scene::Faces::MakeDefaults(*face, GetMorphTargetNames(entity));
				}
				return face;
			}

			bool MainRayTracingScene::SetFaceExpression(Entity entity, const std::string& expression, float weight, float blendTime) {
				Fox::Scene::FaceComponent* face = EnsureFace(entity);
				if (!face) {
					return false;
				}
				const int index = Fox::Scene::Faces::FindPose(face->expressions, expression);
				if (index < 0 && !expression.empty()) {
					return false;
				}
				face->expression = index >= 0 ? face->expressions[index].name : "Neutral";
				face->expressionWeight = weight;
				face->state.blend = blendTime;
				return true;
			}

			bool MainRayTracingScene::FaceSay(Entity entity, const std::string& text, float duration, float intensity) {
				Fox::Scene::FaceComponent* face = EnsureFace(entity);
				if (!face) {
					return false;
				}
				auto& state = face->state;
				state.speech = Fox::Scene::Faces::Speech(*face, text, duration, state.speechLength);
				state.line = text;
				state.speechTime = 0.0f;
				state.intensity = intensity;
				state.talking = !state.speech.empty();
				return state.talking;
			}

			void MainRayTracingScene::FaceStopTalking(Entity entity) {
				if (!graph.IsValid(entity)) return;
				if (auto* face = graph.GetRegistry().TryGet<Fox::Scene::FaceComponent>(entity)) {
					face->state.talking = false;
					face->state.speech.clear();
				}
			}

			bool MainRayTracingScene::FaceIsTalking(Entity entity) const {
				if (!graph.IsValid(entity)) return false;
				const auto* face = graph.GetRegistry().TryGet<Fox::Scene::FaceComponent>(entity);
				return face && face->state.talking;
			}

			bool MainRayTracingScene::SetFaceGaze(Entity entity, float yaw, float pitch) {
				Fox::Scene::FaceComponent* face = EnsureFace(entity);
				if (!face) return false;
				face->gazeYaw = yaw;
				face->gazePitch = pitch;
				face->lookAt.clear();
				return true;
			}

			bool MainRayTracingScene::SetFaceLookAt(Entity entity, const std::string& target) {
				Fox::Scene::FaceComponent* face = EnsureFace(entity);
				if (!face) return false;
				face->lookAt = target;
				face->state.lookFoundName.clear();
				return true;
			}

			void MainRayTracingScene::FindFaceEyes(Fox::Scene::FaceComponent& face, const RiggedPlacement& placement) {
				auto& state = face.state;
				state.eyesFound = true;
				state.eyeJoint = -1;
				const auto& mesh = placement.rig->mesh;
				std::vector<size_t> eyeTargets;
				for (const auto* list : { &face.eyeLeft, &face.eyeRight, &face.eyeUp, &face.eyeDown }) {
					for (const std::string& name : *list) {
						for (size_t t = 0; t < mesh.morphs.size(); t++) {
							if (mesh.morphs[t].name == name) eyeTargets.push_back(t);
						}
					}
				}
				// The vertices they move: the eyeballs. Their middle, and the joint most of them follow
				glm::dvec3 sum(0.0);
				size_t count = 0;
				std::map<uint32_t, size_t> joints;
				for (size_t s = 0; s < mesh.morphVertices.size(); s++) {
					bool moved = false;
					for (size_t t : eyeTargets) {
						if (s < mesh.morphs[t].positions.size() && mesh.morphs[t].positions[s] != glm::vec3(0.0f)) moved = true;
					}
					const uint32_t v = mesh.morphVertices[s];
					if (!moved || v >= mesh.vertices.size()) continue;
					sum += glm::dvec3(mesh.vertices[v].position[0], mesh.vertices[v].position[1], mesh.vertices[v].position[2]);
					count++;
					if (v < mesh.skin.size()) {
						const auto& w = mesh.skin[v];
						const int strongest = static_cast<int>(std::max_element(w.weights, w.weights + 4) - w.weights);
						joints[w.joints[strongest]]++;
					}
				}
				if (count == 0) {
					state.eyesFound = false;
					return;
				}
				state.eyeCentre = glm::vec3(sum / static_cast<double>(count));
				size_t most = 0;
				for (const auto& [joint, n] : joints) {
					if (n > most) {
						most = n;
						state.eyeJoint = static_cast<int>(joint);
					}
				}
			}

			bool MainRayTracingScene::ApplyFace(Entity entity, const RiggedPlacement& placement, const std::vector<std::string>& targets,
				std::vector<float>& wanted, float dt) {
				auto& registry = graph.GetRegistry();
				Fox::Scene::FaceComponent* face = registry.TryGet<Fox::Scene::FaceComponent>(entity);
				if (!face || !face->enabled || !graph.IsActiveInHierarchy(entity)) {
					return false;
				}
				if (!face->defaultsMade) {
					Fox::Scene::Faces::MakeDefaults(*face, targets);
				}
				auto& state = face->state;
				if (state.targets != targets) {
					state.targets = targets;
					state.expressionNow.assign(targets.size(), 0.0f);
					state.mouthNow.assign(targets.size(), 0.0f);
					state.eyesFound = false;
				}
				const bool running = physicsPlaying || face->inEditor;
				if (!running) {
					dt = 0.0f;
				}
				auto find = [&](const std::string& name) -> int {
					for (size_t t = 0; t < targets.size(); t++) {
						if (targets[t] == name) return static_cast<int>(t);
					}
					return -1;
				};

				// The expression: towards its weights over the blend time
				std::vector<float> want(targets.size(), 0.0f);
				const int expression = Fox::Scene::Faces::FindPose(face->expressions, face->expression);
				if (expression >= 0) {
					for (const auto& weight : face->expressions[expression].weights) {
						if (const int t = find(weight.target); t >= 0) want[t] += weight.weight * face->expressionWeight;
					}
				}
				const float blend = state.blend >= 0.0f ? state.blend : face->blendTime;
				const float follow = blend > 0.0f ? 1.0f - std::exp(-dt * 3.0f / blend) : 1.0f;
				for (size_t t = 0; t < targets.size(); t++) {
					state.expressionNow[t] += (want[t] - state.expressionNow[t]) * follow;
				}

				// Talking: the viseme of the moment, its shape forming over the mouth's smoothing
				std::fill(want.begin(), want.end(), 0.0f);
				if (state.talking) {
					state.speechTime += dt;
					if (state.speechTime >= state.speechLength) {
						state.talking = false;
					}
					else {
						auto key = std::upper_bound(state.speech.begin(), state.speech.end(), state.speechTime,
							[](float time, const Fox::Scene::FaceComponent::SpeechKey& k) { return time < k.time; });
						if (key != state.speech.begin()) {
							--key;
							if (key->viseme >= 0 && key->viseme < static_cast<int>(face->visemes.size())) {
								const float amount = key->strength * state.intensity * face->mouthIntensity;
								for (const auto& weight : face->visemes[key->viseme].weights) {
									if (const int t = find(weight.target); t >= 0) want[t] += weight.weight * amount;
								}
							}
						}
					}
				}
				const float mouthFollow = face->mouthSmoothing > 0.0f ? 1.0f - std::exp(-dt / face->mouthSmoothing) : 1.0f;
				for (size_t t = 0; t < targets.size(); t++) {
					state.mouthNow[t] += (want[t] - state.mouthNow[t]) * mouthFollow;
				}

				// Blinking: now and then, quickly closed and opened
				float blink = 0.0f;
				if (face->autoBlink) {
					state.blinkClock += dt;
					if (state.blinkClock >= state.nextBlink) {
						state.blinkStart = state.blinkClock;
						const float jitter = (Random01(state.blinkSeed) * 2.0f - 1.0f) * std::clamp(face->blinkJitter, 0.0f, 0.95f);
						state.nextBlink = state.blinkClock + std::max(face->blinkInterval * (1.0f + jitter), face->blinkDuration + 0.2f);
					}
					const float x = (state.blinkClock - state.blinkStart) / std::max(face->blinkDuration, 0.02f);
					if (x >= 0.0f && x <= 1.0f) {
						// Closes faster than it opens
						blink = x < 0.4f ? x / 0.4f : 1.0f - (x - 0.4f) / 0.6f;
						blink = blink * blink * (3.0f - 2.0f * blink);
					}
				}

				// Eyes: where they should look (a gaze, or towards something), with darts, in the frame of the joint they follow
				std::vector<float> eyes(targets.size(), 0.0f);
				const bool hasEyes = !face->eyeLeft.empty() || !face->eyeRight.empty() || !face->eyeUp.empty() || !face->eyeDown.empty();
				if (face->eyesMove && hasEyes) {
					if (!state.eyesFound) FindFaceEyes(*face, placement);
					// The eyes' frame: the joint's turn from the bind pose (forward +z, up +y, its left +x, as glTF has a model)
					glm::mat4 frame = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					if (state.eyeJoint >= 0 && static_cast<size_t>(state.eyeJoint) < placement.skin.size()) frame = frame * placement.skin[state.eyeJoint];
					state.eyeWorld = glm::vec3(frame * glm::vec4(state.eyeCentre, 1.0f));
					state.eyeWorldSet = state.eyesFound;
					float yaw = face->gazeYaw, pitch = face->gazePitch;
					if (!face->lookAt.empty() && state.eyesFound) {
						glm::vec3 point(0.0f);
						bool have = false;
						std::string name = face->lookAt;
						std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						if (name == "camera") {
							point = viewCamera.position;
							have = true;
						}
						else {
							const Entity other = FindNamedEntity(face->lookAt, state.lookFound, state.lookFoundName);
							if (graph.IsValid(other) && other != entity) {
								const auto* otherFace = registry.TryGet<Fox::Scene::FaceComponent>(other);
								point = otherFace && otherFace->state.eyeWorldSet ? otherFace->state.eyeWorld
									: glm::vec3(registry.Get<Fox::Scene::WorldTransformComponent>(other).matrix[3]);
								have = true;
							}
						}
						if (have) {
							const glm::vec3 d = point - state.eyeWorld;
							const glm::vec3 left = glm::normalize(glm::vec3(frame[0])), up = glm::normalize(glm::vec3(frame[1]));
							const glm::vec3 forward = glm::normalize(glm::vec3(frame[2]));
							const float x = glm::dot(d, left), y = glm::dot(d, up), z = glm::dot(d, forward);
							// Not behind it: the eyes would roll away
							if (z > 0.05f * glm::length(d)) {
								yaw = glm::degrees(std::atan2(x, z));
								pitch = glm::degrees(std::atan2(y, std::sqrt(x * x + z * z)));
							}
						}
					}
					// Darts: a small glance aside now and then, back to the point at the next
					if (face->eyeDarts) {
						state.nextDart -= dt;
						if (state.nextDart <= 0.0f) {
							const bool back = state.dartYaw != 0.0f || state.dartPitch != 0.0f;
							state.dartYaw = back ? 0.0f : (Random01(state.blinkSeed) * 2.0f - 1.0f) * face->dartAmount;
							state.dartPitch = back ? 0.0f : (Random01(state.blinkSeed) * 2.0f - 1.0f) * face->dartAmount * 0.6f;
							state.nextDart = std::max(face->dartInterval, 0.1f) * (back ? 0.6f + Random01(state.blinkSeed) * 1.2f : 0.25f + Random01(state.blinkSeed) * 0.4f);
						}
					}
					else {
						state.dartYaw = state.dartPitch = 0.0f;
					}
					yaw = std::clamp(yaw + state.dartYaw, -face->eyeYawRange, face->eyeYawRange);
					pitch = std::clamp(pitch + state.dartPitch, -face->eyeDownRange, face->eyeUpRange);
					const float turn = face->eyeSpeed > 0.0f ? 1.0f - std::exp(-dt / face->eyeSpeed) : 1.0f;
					state.eyeYaw += (yaw - state.eyeYaw) * turn;
					state.eyePitch += (pitch - state.eyePitch) * turn;
					auto put = [&](const std::vector<std::string>& list, float weight) {
						if (weight <= 0.0f) return;
						for (const std::string& name : list) {
							if (const int t = find(name); t >= 0) eyes[t] += weight;
						}
					};
					put(face->eyeLeft, state.eyeYaw / std::max(face->eyeYawRange, 1.0f));
					put(face->eyeRight, -state.eyeYaw / std::max(face->eyeYawRange, 1.0f));
					put(face->eyeUp, state.eyePitch / std::max(face->eyeUpRange, 1.0f));
					put(face->eyeDown, -state.eyePitch / std::max(face->eyeDownRange, 1.0f));
				}

				// On top of the other weights; a blink target as closed as the blink or the expression has it
				for (size_t t = 0; t < targets.size(); t++) {
					const bool blinker = std::find(face->blinkTargets.begin(), face->blinkTargets.end(), targets[t]) != face->blinkTargets.end();
					const float face_ = state.expressionNow[t] + state.mouthNow[t] + eyes[t];
					wanted[t] = blinker ? std::max(wanted[t] + face_, blink) : wanted[t] + face_;
					wanted[t] = std::clamp(wanted[t], -1.0f, 1.25f);
				}
				return true;
			}
		}
	}
}
