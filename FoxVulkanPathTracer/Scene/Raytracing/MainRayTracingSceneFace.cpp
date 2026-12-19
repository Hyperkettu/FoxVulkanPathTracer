// Faces (FaceComponent): expressions, talking and blinking on a model's morph targets. Each frame, while it plays (or
// in edit mode when the face allows it), a face blends its weights towards the expression shown, moves its mouth
// through the visemes of the line it says, and blinks now and then; UpdateMorphs adds what it gives to the targets'
// other weights.

#include "FoxRenderer.h"

#include <algorithm>
#include <cmath>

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

			bool MainRayTracingScene::ApplyFace(Entity entity, const std::vector<std::string>& targets, std::vector<float>& wanted, float dt) {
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

				// On top of the other weights; a blink target as closed as the blink or the expression has it
				for (size_t t = 0; t < targets.size(); t++) {
					const bool blinker = std::find(face->blinkTargets.begin(), face->blinkTargets.end(), targets[t]) != face->blinkTargets.end();
					const float face_ = state.expressionNow[t] + state.mouthNow[t];
					wanted[t] = blinker ? std::max(wanted[t] + face_, blink) : wanted[t] + face_;
					wanted[t] = std::clamp(wanted[t], -1.0f, 1.25f);
				}
				return true;
			}
		}
	}
}
