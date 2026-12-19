// Skeletal animation (AnimatorComponent): rigged models (a .glb with a skin, as Blender exports an armature and its
// mesh) placed as skinned meshes, and clips (.foxanim, Animation/FoxAnimationFormat.md) posing them.
//
// A model file's rig is built once: its skinned vertices as they are (in the skin's bind pose), parts hanging from a
// bone (not skinned) bound rigidly to it, and parts that are neither to one extra joint that never moves. Every
// placement of it is a skinned mesh of its own (each poses independently). Each frame an entity's Animator advances
// its player; when the pose changed, the joints' model matrices times their inverse bind matrices go to the GPU, which
// deforms the vertices and refits the mesh's acceleration structure. A still pose is deformed once more and then
// left alone.

#include "FoxRenderer.h"

#include <algorithm>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Fox::Scene::AnimatorComponent;
				using Fox::Animation::AnimationClip;
				using Fox::Animation::AnimationPlayer;
				using Fox::Core::Loaders::GLTF::SkinData;

				// Moves vertices [first, first + count) by a matrix (normals by its inverse transpose)
				void TransformRange(std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, uint32_t first, uint32_t count, const glm::mat4& m) {
					const glm::mat3 linear(m);
					const glm::mat3 normalMatrix = glm::transpose(glm::inverse(linear));
					for (uint32_t i = first; i < first + count && i < vertices.size(); i++) {
						auto& v = vertices[i];
						const glm::vec3 p = glm::vec3(m * glm::vec4(v.position[0], v.position[1], v.position[2], 1.0f));
						glm::vec3 n = normalMatrix * glm::vec3(v.normal[0], v.normal[1], v.normal[2]);
						glm::vec3 t = linear * glm::vec3(v.tangent[0], v.tangent[1], v.tangent[2]);
						if (glm::dot(n, n) > 0.0f) n = glm::normalize(n);
						if (glm::dot(t, t) > 0.0f) t = glm::normalize(t);
						for (int c = 0; c < 3; c++) {
							v.position[c] = p[c];
							v.normal[c] = n[c];
							v.tangent[c] = t[c];
						}
					}
				}
			}

			std::shared_ptr<MainRayTracingScene::Rig> MainRayTracingScene::RigOf(const std::string& file, const Fox::Graphics::Geometry::Vulkan::Mesh& model) {
				if (auto it = rigs.find(file); it != rigs.end()) {
					return it->second;
				}
				const std::shared_ptr<SkinData>& skin = model.GetSkin();
				if (!skin || skin->joints.empty()) {
					return nullptr;
				}
				auto rig = std::make_shared<Rig>();
				auto skeleton = Fox::Animation::Skeleton::FromSkin(*skin);
				const uint32_t jointCount = static_cast<uint32_t>(skeleton->Count());
				const uint32_t staticJoint = jointCount; // The extra joint: its skin matrix stays the identity

				std::vector<glm::mat4> restModel;
				skeleton->ModelMatrices(skeleton->rest, restModel);

				Fox::Graphics::Geometry::SkinnedMesh& mesh = rig->mesh;
				mesh.vertices = model.GetVertices();
				mesh.indices.assign(model.GetIndices().begin(), model.GetIndices().end());
				mesh.skin.resize(mesh.vertices.size());
				mesh.bones.resize(jointCount + 1);
				// Morph targets: offsets in the vertices' own space (moved with them below where they are moved), for the
				// vertices they move
				mesh.morphVertices = skin->morphVertices;
				while (!mesh.morphVertices.empty() && mesh.morphVertices.back() >= mesh.vertices.size()) mesh.morphVertices.pop_back();
				for (const SkinData::MorphTarget& source : skin->morphs) {
					Fox::Graphics::Geometry::SkinnedMesh::MorphTarget target;
					target.name = source.name;
					target.weight = source.weight;
					target.positions = source.positions;
					target.normals = source.normals;
					target.positions.resize(mesh.morphVertices.size(), glm::vec3(0.0f));
					target.normals.resize(mesh.morphVertices.size(), glm::vec3(0.0f));
					mesh.morphs.push_back(std::move(target));
				}

				const auto& submeshes = model.GetSubmeshesForGPU();
				for (size_t i = 0; i < submeshes.size(); i++) {
					const auto& submesh = submeshes[i];
					const int follows = i < skin->submeshFollows.size() ? skin->submeshFollows[i] : SkinData::STATIC;
					const glm::mat4 node = i < skin->submeshNodeMatrix.size() ? skin->submeshNodeMatrix[i] : glm::mat4(1.0f);
					if (follows == SkinData::SKINNED) {
						// As the file has them: in the bind pose, each following its four joints
						for (uint32_t v = submesh.vertexOffset; v < submesh.vertexOffset + submesh.vertexCount && v < mesh.vertices.size(); v++) {
							const SkinData::VertexSkin& source = v < skin->vertices.size() ? skin->vertices[v] : SkinData::VertexSkin{};
							Fox::Graphics::Geometry::SkinWeights& weights = mesh.skin[v];
							float sum = 0.0f;
							for (int k = 0; k < 4; k++) {
								const bool valid = source.joints[k] < jointCount;
								weights.joints[k] = valid ? source.joints[k] : 0u;
								weights.weights[k] = valid ? source.weights[k] : 0.0f;
								sum += weights.weights[k];
							}
							if (sum <= 0.0f) {
								weights = Fox::Graphics::Geometry::SkinWeights{}; // Unweighted: it stays still
								weights.joints[0] = staticJoint;
							}
							else {
								for (float& w : weights.weights) w /= sum;
							}
						}
					}
					else {
						// Rigid: where its node puts it now, then as if bound to its bone (or to the still joint):
						// skin * v = jointModel * inverse(jointRest) * node * v
						const uint32_t joint = follows >= 0 && static_cast<uint32_t>(follows) < jointCount ? static_cast<uint32_t>(follows) : staticJoint;
						glm::mat4 toBind = node;
						if (joint != staticJoint) {
							toBind = glm::inverse(skeleton->inverseBinds[joint]) * glm::inverse(restModel[joint]) * node;
						}
						TransformRange(mesh.vertices, submesh.vertexOffset, submesh.vertexCount, toBind);
						const glm::mat3 linear(toBind);
						const glm::mat3 normalMatrix = glm::transpose(glm::inverse(linear));
						const auto firstSlot = std::lower_bound(mesh.morphVertices.begin(), mesh.morphVertices.end(), submesh.vertexOffset);
						const auto endSlot = std::lower_bound(mesh.morphVertices.begin(), mesh.morphVertices.end(), submesh.vertexOffset + submesh.vertexCount);
						for (auto& target : mesh.morphs) {
							for (auto s = firstSlot; s != endSlot; ++s) {
								const size_t slot = static_cast<size_t>(s - mesh.morphVertices.begin());
								target.positions[slot] = linear * target.positions[slot];
								target.normals[slot] = normalMatrix * target.normals[slot];
							}
						}
						for (uint32_t v = submesh.vertexOffset; v < submesh.vertexOffset + submesh.vertexCount && v < mesh.skin.size(); v++) {
							mesh.skin[v] = Fox::Graphics::Geometry::SkinWeights{};
							mesh.skin[v].joints[0] = joint;
						}
					}
					mesh.parts.push_back({ submesh.indexOffset, submesh.indexCount, submesh.materialIndex });
				}
				rig->skeleton = std::move(skeleton);
				rigs[file] = rig;
				return rig;
			}

			bool MainRayTracingScene::PlaceRigged(Entity entity, const std::string& file, const Fox::Graphics::Geometry::Vulkan::Mesh& model,
				const glm::mat4& world, const std::string& name, std::string& problems,
				const std::vector<Fox::Graphics::Vulkan::Material>* overrides) {
				std::shared_ptr<Rig> rig = RigOf(file, model);
				if (!rig) {
					return false;
				}
				// Skinned meshes are opaque (or alpha tested): glass parts are drawn opaque
				std::vector<Fox::Graphics::Vulkan::Material> materials = overrides ? *overrides : model.GetMaterials();
				bool glass = false;
				for (auto& material : materials) {
					if (material.IsSolidGlass() || material.IsThinGlass()) {
						material.transmission = 0.0f;
						glass = true;
					}
				}
				if (glass) {
					problems += std::string(problems.empty() ? "" : "; ") + file + ": glass of a rigged model is drawn opaque";
				}

				RiggedPlacement placement;
				placement.skinnedMesh = AddSkinnedMesh(rig->mesh, materials, world, name);
				placement.rig = std::move(rig);
				rigged[entity] = std::move(placement);
				return true;
			}

			void MainRayTracingScene::LoadAnimatorClips(AnimatorComponent& animator) {
				std::string key;
				for (const std::string& file : animator.clips) {
					key += file + "\n";
				}
				if (key == animator.loadedKey && animator.loaded.size() == animator.clips.size()) {
					return;
				}
				animator.loadedKey = key;
				animator.loaded.clear();
				animator.problem.clear();
				for (const std::string& file : animator.clips) {
					try {
						animator.loaded.push_back(AnimationClip::Load(file));
					}
					catch (const std::exception& e) {
						animator.loaded.push_back(nullptr);
						animator.problem += std::string(animator.problem.empty() ? "" : "; ") + e.what();
					}
				}
				animator.started = false;
			}

			int MainRayTracingScene::FindClip(const AnimatorComponent& animator, const std::string& clip) {
				for (size_t i = 0; i < animator.loaded.size(); i++) {
					if (animator.loaded[i] && animator.loaded[i]->name == clip) return static_cast<int>(i);
				}
				for (size_t i = 0; i < animator.clips.size() && i < animator.loaded.size(); i++) {
					if (animator.loaded[i] && animator.clips[i] == clip) return static_cast<int>(i);
				}
				return -1;
			}

			void MainRayTracingScene::PoseRigged(RiggedPlacement& placement, const Fox::Animation::Pose* pose) {
				const Fox::Animation::Skeleton& skeleton = *placement.rig->skeleton;
				skeleton.ModelMatrices(pose && pose->size() == skeleton.Count() ? *pose : skeleton.rest, placement.jointModel);
				placement.skin.resize(skeleton.Count() + 1);
				for (size_t j = 0; j < skeleton.Count(); j++) {
					placement.skin[j] = placement.jointModel[j] * skeleton.inverseBinds[j];
				}
				placement.skin.back() = glm::mat4(1.0f);
				SetJointMatrices(placement.skinnedMesh, placement.skin);
				SetSkinUpdate(placement.skinnedMesh, SkinUpdate::Deform);
				placement.posed = true;
			}

			void MainRayTracingScene::UpdateAnimators(float dt) {
				auto& registry = graph.GetRegistry();

				// Play starting or stopping: every animator starts over (with its start clip)
				const bool playChanged = animatorsPlaying != physicsPlaying;
				animatorsPlaying = physicsPlaying;

				struct Event { Entity entity; std::string name, clip; };
				std::vector<Event> events;
				ikMovedEntities = false;
				CollectFoliagePushers();

				// Its IK on the pose (base: the Animator's, or the rest pose): posed every frame while it is on, since the
				// ground and targets move even when the clip does not; once more as it was when it goes off
				auto poseWithIK = [&](Entity entity, RiggedPlacement& placement, const Fox::Animation::Pose& base, bool changed) {
					Fox::Scene::IKComponent* ik = registry.TryGet<Fox::Scene::IKComponent>(entity);
					Fox::Scene::FoliageComponent* foliage = registry.TryGet<Fox::Scene::FoliageComponent>(entity);
					const bool ikOn = ik && IKActive(entity, *ik);
					const bool foliageOn = foliage && foliage->enabled && graph.IsActiveInHierarchy(entity);
					if (ikOn || foliageOn) {
						placement.ikPose = base;
						bool bent = false;
						if (ikOn) {
							SolveIK(entity, placement, *ik, placement.ikPose, dt);
							bent = true;
						}
						// Foliage: its branches pushed aside (only while something bends them or they swing back)
						if (foliageOn && PushFoliageBranches(entity, placement, *foliage, placement.ikPose, dt)) {
							bent = true;
						}
						if (bent) {
							PoseRigged(placement, &placement.ikPose);
							placement.ikApplied = true;
							return true;
						}
					}
					if (ik && !ikOn) {
						ik->state.initialized = false;
					}
					if (changed || !placement.posed || placement.ikApplied) {
						PoseRigged(placement, &base);
						placement.ikApplied = false;
						return true;
					}
					return false;
				};

				registry.Each<AnimatorComponent>([&](Entity entity, AnimatorComponent& animator) {
					LoadAnimatorClips(animator);
					auto found = rigged.find(entity);
					if (found == rigged.end()) {
						return;
					}
					RiggedPlacement& placement = found->second;
					if (!animator.player) {
						animator.player = std::make_shared<AnimationPlayer>();
					}
					AnimationPlayer& player = *animator.player;
					if (player.GetSkeleton() != placement.rig->skeleton) {
						player.SetSkeleton(placement.rig->skeleton);
						animator.started = false;
					}
					if (playChanged) {
						animator.started = false;
						player.SetPaused(false);
					}

					// What plays without a script: the start clip, playing (and previewed in the editor)
					const bool active = animator.enabled && graph.IsActiveInHierarchy(entity);
					const bool autoPlay = active && animator.playOnStart && (physicsPlaying || animator.previewInEditor);
					auto& machine = animator.stateMachine;
					const bool useMachine = machine.enabled && !machine.states.empty() && autoPlay;
					if (!animator.started && useMachine) {
						// Started over (what scripts set in OnStart stays)
						animator.started = true;
						machine.runtime.initialized = false;
						machine.runtime.suspended = false;
						machine.runtime.hasLastPosition = false;
						machine.runtime.measuredSpeed = 0.0f;
					}
					else if (!useMachine && machine.runtime.initialized) {
						// Turned off: the start clip as without it
						machine.runtime = {};
						animator.started = false;
					}
					if (useMachine) {
						if (!machine.runtime.suspended) {
							UpdateAnimatorStateMachine(entity, animator, dt);
						}
					}
					else if (!animator.started) {
						animator.started = true;
						const int clip = autoPlay ? (animator.startClip.empty() ? (animator.loaded.empty() || !animator.loaded[0] ? -1 : 0)
							: FindClip(animator, animator.startClip)) : -1;
						if (clip >= 0) {
							player.Play(animator.loaded[clip], 0.0f);
						}
						else {
							player.Stop(0.0f);
						}
					}
					else if (!physicsPlaying && !autoPlay && player.GetClip()) {
						player.Stop(0.0f); // Preview turned off: the rest pose
					}

					player.SetSpeed(animator.speed * (useMachine && !machine.runtime.suspended ? machine.runtime.speedScale : 1.0f));
					std::vector<std::string> passed;
					if (active) {
						player.Update(dt, physicsPlaying ? &passed : nullptr);
					}
					for (std::string& name : passed) {
						events.push_back({ entity, std::move(name), player.GetClip() ? player.GetClip()->name : std::string() });
					}
					const Fox::Animation::Pose& base = player.GetPose().size() == placement.rig->skeleton->Count() ? player.GetPose() : placement.rig->skeleton->rest;
					if (poseWithIK(entity, placement, base, player.PoseChanged())) {
						player.MarkPoseTaken();
					}
					else {
						SetSkinUpdate(placement.skinnedMesh, SkinUpdate::Freeze);
					}
				});

				// Rigged models without an Animator: their rest pose, once
				for (auto& [entity, placement] : rigged) {
					if (!graph.IsValid(entity)) {
						continue;
					}
					if (!registry.Has<AnimatorComponent>(entity)) {
						if (!poseWithIK(entity, placement, placement.rig->skeleton->rest, false)) {
							SetSkinUpdate(placement.skinnedMesh, SkinUpdate::Freeze);
						}
					}
				}
				// Morph targets: after the poses (a mesh whose weights changed is deformed again)
				UpdateMorphs(dt);

				// Weapons the IK put in hands: their world matrices before the meshes follow them
				if (ikMovedEntities) {
					graph.UpdateTransforms();
				}

				// The clips' events to the entities' scripts
				if (Fox::Scripting::ScriptHost* host = GetScripts(); host && physicsPlaying) {
					for (const Event& event : events) {
						if (graph.IsValid(event.entity)) {
							host->Event(ScriptId(event.entity), 0, event.name.c_str(), event.clip.c_str());
						}
					}
				}
			}

			void MainRayTracingScene::UpdateMorphs(float dt) {
				auto& registry = graph.GetRegistry();
				for (auto& [entity, placement] : rigged) {
					const auto& targets = placement.rig->mesh.morphs;
					if (targets.empty() || !graph.IsValid(entity)) {
						continue;
					}
					if (placement.morphWeights.size() != targets.size()) {
						placement.morphWeights.clear();
						for (const auto& target : targets) placement.morphWeights.push_back(target.weight);
					}

					// What each weight should be: the file's, what was set, what the waves play
					std::vector<float> wanted(targets.size());
					for (size_t t = 0; t < targets.size(); t++) wanted[t] = targets[t].weight;
					const Fox::Scene::MorphComponent* morph = registry.TryGet<Fox::Scene::MorphComponent>(entity);
					const bool on = morph && morph->enabled && graph.IsActiveInHierarchy(entity);
					auto find = [&](const std::string& name) -> int {
						for (size_t t = 0; t < targets.size(); t++) {
							if (targets[t].name == name) return static_cast<int>(t);
						}
						return -1;
					};
					if (on) {
						for (const auto& weight : morph->weights) {
							if (const int t = find(weight.target); t >= 0) wanted[t] = weight.weight;
						}
						const bool waving = physicsPlaying || morph->inEditor;
						if (waving) {
							placement.morphTime += dt;
						}
						placement.morphCycleStart.resize(morph->waves.size(), 0.0f);
						placement.morphCycleLength.resize(morph->waves.size(), -1.0f);
						for (size_t w = 0; w < morph->waves.size() && waving; w++) {
							const auto& wave = morph->waves[w];
							const int t = find(wave.target);
							if (!wave.enabled || t < 0) {
								continue;
							}
							const float period = std::max(wave.period, 0.01f);
							float amount = 0.0f;
							if (wave.shape == Fox::Scene::MorphComponent::Wave::Shape::Sine) {
								const float cycles = placement.morphTime / period + wave.phase;
								amount = 0.5f - 0.5f * std::cos(cycles * 6.2831853f);
							}
							else {
								// A pulse once a cycle (its length drawn anew each cycle with jitter): up and back down
								float& start = placement.morphCycleStart[w];
								float& length = placement.morphCycleLength[w];
								if (length < 0.0f) {
									start = -wave.phase * period;
									length = period;
								}
								while (placement.morphTime - start >= length) {
									start += length;
									const float random = static_cast<float>((static_cast<uint32_t>(std::abs(start) * 1000.0f) * 2654435761u) >> 8) / 16777216.0f;
									length = period * (1.0f + std::max(wave.jitter, 0.0f) * random);
								}
								const float into = placement.morphTime - start - (length - std::max(wave.pulse, 0.01f));
								if (into > 0.0f) {
									const float x = into / std::max(wave.pulse, 0.01f);
									amount = 1.0f - std::abs(2.0f * x - 1.0f);
									amount = amount * amount * (3.0f - 2.0f * amount);
								}
							}
							wanted[t] = wave.low + (wave.high - wave.low) * amount;
						}
					}

					// A face's expression, talking and blinking on top (smoothed by the face itself)
					std::vector<std::string> names(targets.size());
					for (size_t t = 0; t < targets.size(); t++) names[t] = targets[t].name;
					const bool faced = ApplyFace(entity, placement, names, wanted, dt);

					// Towards it (smoothly), and to the GPU when it moved
					const float follow = on && !faced && morph->smoothing > 0.0f ? 1.0f - std::exp(-dt / morph->smoothing) : 1.0f;
					bool changed = false;
					for (size_t t = 0; t < targets.size(); t++) {
						float next = placement.morphWeights[t] + (wanted[t] - placement.morphWeights[t]) * follow;
						if (std::abs(next - wanted[t]) < 1e-4f) next = wanted[t];
						if (next != placement.morphWeights[t]) {
							placement.morphWeights[t] = next;
							changed = true;
						}
					}
					if (changed) {
						SetMorphWeights(placement.skinnedMesh, placement.morphWeights);
						SetSkinUpdate(placement.skinnedMesh, SkinUpdate::Deform);
					}
				}
			}

			std::vector<std::string> MainRayTracingScene::GetMorphTargetNames(Entity entity) const {
				std::vector<std::string> names;
				if (auto found = rigged.find(entity); found != rigged.end()) {
					for (const auto& target : found->second.rig->mesh.morphs) names.push_back(target.name);
				}
				return names;
			}

			float MainRayTracingScene::GetMorphWeight(Entity entity, const std::string& target) const {
				auto found = rigged.find(entity);
				if (found == rigged.end()) {
					return 0.0f;
				}
				const auto& targets = found->second.rig->mesh.morphs;
				for (size_t t = 0; t < targets.size(); t++) {
					if (targets[t].name == target) {
						return t < found->second.morphWeights.size() ? found->second.morphWeights[t] : targets[t].weight;
					}
				}
				return 0.0f;
			}

			bool MainRayTracingScene::GetAnimatorState(Entity entity, AnimatorState& state) const {
				state = AnimatorState{};
				auto found = rigged.find(entity);
				if (found != rigged.end()) {
					state.rigged = true;
					state.joints = found->second.rig->skeleton->Count();
				}
				const AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (!animator) {
					return state.rigged;
				}
				for (const auto& clip : animator->loaded) {
					state.clips.push_back(clip ? clip->name : std::string());
				}
				if (animator->player) {
					const auto& clip = animator->player->GetClip();
					state.clip = clip ? clip->name : std::string();
					state.duration = clip ? clip->duration : 0.0f;
					state.time = animator->player->GetTime();
					state.playing = animator->player->IsPlaying();
					state.paused = animator->player->IsPaused();
				}
				const auto& runtime = animator->stateMachine.runtime;
				if (animator->stateMachine.enabled && !runtime.suspended && runtime.state >= 0
					&& runtime.state < static_cast<int>(animator->stateMachine.states.size())) {
					state.state = animator->stateMachine.states[runtime.state].name;
				}
				return true;
			}

			bool MainRayTracingScene::PlayAnimation(Entity entity, const std::string& clip, float fade, int loop, float startTime) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (!animator) {
					return false;
				}
				LoadAnimatorClips(*animator);
				const int index = FindClip(*animator, clip);
				if (index < 0) {
					return false;
				}
				if (!animator->player) {
					animator->player = std::make_shared<AnimationPlayer>();
				}
				if (auto found = rigged.find(entity); found != rigged.end() && animator->player->GetSkeleton() != found->second.rig->skeleton) {
					animator->player->SetSkeleton(found->second.rig->skeleton);
				}
				animator->started = true; // Instead of the start clip
				animator->stateMachine.runtime.suspended = true; // The script's clip: the state machine waits
				animator->player->SetPaused(false);
				animator->player->Play(animator->loaded[index], fade < 0.0f ? animator->fade : fade, loop, startTime);
				return true;
			}

			// --- The state machine ---

			namespace {
				// 1D blend: the two clips either side of the value, by how far it is between their thresholds
				std::vector<float> BlendWeights(const Fox::Scene::AnimatorState& state, float value) {
					std::vector<float> weights(state.clips.size(), 0.0f);
					if (state.clips.empty()) return weights;
					std::vector<size_t> order(state.clips.size());
					for (size_t i = 0; i < order.size(); i++) order[i] = i;
					std::stable_sort(order.begin(), order.end(), [&](size_t a, size_t b) { return state.clips[a].threshold < state.clips[b].threshold; });
					if (value <= state.clips[order.front()].threshold) { weights[order.front()] = 1.0f; return weights; }
					if (value >= state.clips[order.back()].threshold) { weights[order.back()] = 1.0f; return weights; }
					for (size_t k = 0; k + 1 < order.size(); k++) {
						const float lo = state.clips[order[k]].threshold, hi = state.clips[order[k + 1]].threshold;
						if (value >= lo && value <= hi) {
							const float u = hi > lo ? (value - lo) / (hi - lo) : 1.0f;
							weights[order[k]] = 1.0f - u;
							weights[order[k + 1]] = u;
							break;
						}
					}
					return weights;
				}

				float ParameterOf(const Fox::Scene::AnimatorStateMachine::Runtime& runtime, const std::string& name) {
					auto found = runtime.values.find(name);
					return found != runtime.values.end() ? found->second : 0.0f;
				}
			}

			void MainRayTracingScene::EnterAnimatorState(AnimatorComponent& animator, int index, float fade) {
				auto& machine = animator.stateMachine;
				auto& runtime = machine.runtime;
				if (index < 0 || index >= static_cast<int>(machine.states.size()) || !animator.player) {
					return;
				}
				runtime.state = index;
				const Fox::Scene::AnimatorState& state = machine.states[index];
				std::vector<std::shared_ptr<const AnimationClip>> clips;
				for (const auto& blendClip : state.clips) {
					const int clip = FindClip(animator, blendClip.clip);
					clips.push_back(clip >= 0 ? animator.loaded[clip] : nullptr);
				}
				AnimationPlayer& player = *animator.player;
				if (clips.size() == 1 && clips[0]) {
					player.Play(clips[0], fade, state.loop ? 1 : 0);
				}
				else if (clips.size() > 1) {
					player.PlayBlend(clips, BlendWeights(state, ParameterOf(runtime, state.parameter)), fade, state.loop);
				}
				else {
					player.Stop(fade); // A state with no clip: the rest pose
				}
			}

			void MainRayTracingScene::UpdateAnimatorStateMachine(Entity entity, AnimatorComponent& animator, float dt) {
				using Op = Fox::Scene::AnimatorCondition::Op;
				auto& machine = animator.stateMachine;
				auto& runtime = machine.runtime;
				if (!animator.player) {
					return;
				}
				if (!runtime.initialized) {
					runtime.initialized = true;
					for (const auto& parameter : machine.parameters) runtime.values.emplace(parameter.name, parameter.value);
					int entry = 0;
					for (size_t i = 0; i < machine.states.size(); i++) {
						if (machine.states[i].name == machine.entry) entry = static_cast<int>(i);
					}
					EnterAnimatorState(animator, entry, 0.0f);
				}

				// The speed over the ground, measured from where the entity is (whatever moves it), smoothed
				if (!machine.speedParameter.empty()) {
					const glm::vec3 position(graph.GetWorldMatrix(entity)[3]);
					float speed = 0.0f;
					if (runtime.hasLastPosition && dt > 1e-5f) {
						speed = glm::length(glm::vec2(position.x - runtime.lastPosition.x, position.z - runtime.lastPosition.z)) / dt;
					}
					runtime.lastPosition = position;
					runtime.hasLastPosition = true;
					const float k = machine.speedSmoothing > 0.0f ? 1.0f - std::exp(-dt / machine.speedSmoothing) : 1.0f;
					runtime.measuredSpeed += (speed - runtime.measuredSpeed) * k;
					runtime.values[machine.speedParameter] = physicsPlaying ? runtime.measuredSpeed : 0.0f;
				}

				// The first transition that holds, one a frame
				const std::string current = runtime.state >= 0 ? machine.states[runtime.state].name : std::string();
				for (const auto& transition : machine.transitions) {
					const bool any = transition.from.empty() || transition.from == "*";
					if (!any && transition.from != current) continue;
					if (any && transition.to == current) continue;
					if (transition.exitTime >= 0.0f && animator.player->GetCycles() < transition.exitTime) continue;
					bool holds = !transition.conditions.empty() || transition.exitTime >= 0.0f;
					for (const auto& condition : transition.conditions) {
						const float value = ParameterOf(runtime, condition.parameter);
						switch (condition.op) {
						case Op::Greater: holds = holds && value > condition.value; break;
						case Op::Less: holds = holds && value < condition.value; break;
						case Op::True: case Op::Trigger: holds = holds && value > 0.5f; break;
						case Op::False: holds = holds && value <= 0.5f; break;
						}
					}
					if (!holds) continue;
					int to = -1;
					for (size_t i = 0; i < machine.states.size(); i++) {
						if (machine.states[i].name == transition.to) to = static_cast<int>(i);
					}
					if (to < 0) continue;
					for (const auto& condition : transition.conditions) {
						if (condition.op == Op::Trigger) runtime.values[condition.parameter] = 0.0f; // Used up
					}
					EnterAnimatorState(animator, to, transition.fade);
					break;
				}

				// The blend's weights, and its rate past the last clip
				runtime.speedScale = 1.0f;
				if (runtime.state >= 0) {
					const auto& state = machine.states[runtime.state];
					const float value = ParameterOf(runtime, state.parameter);
					if (state.clips.size() > 1) {
						animator.player->SetBlendWeights(BlendWeights(state, value));
					}
					float last = 0.0f;
					for (const auto& clip : state.clips) last = std::max(last, clip.threshold);
					if (state.matchSpeed && state.clips.size() > 1 && last > 0.0f && value > last) {
						runtime.speedScale = std::min(value / last, 3.0f);
					}
					runtime.speedScale *= state.speed;
				}
			}

			bool MainRayTracingScene::SetAnimatorParameter(Entity entity, const std::string& name, float value) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (!animator) {
					return false;
				}
				animator->stateMachine.runtime.values[name] = value;
				return true;
			}

			float MainRayTracingScene::GetAnimatorParameter(Entity entity, const std::string& name) const {
				const AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				return animator ? ParameterOf(animator->stateMachine.runtime, name) : 0.0f;
			}

			bool MainRayTracingScene::PlayAnimatorState(Entity entity, const std::string& stateName, float fade) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (!animator || !animator->player) {
					return false;
				}
				auto& machine = animator->stateMachine;
				for (size_t i = 0; i < machine.states.size(); i++) {
					if (machine.states[i].name == stateName) {
						machine.runtime.suspended = false;
						if (!machine.runtime.initialized) {
							machine.runtime.initialized = true;
							for (const auto& parameter : machine.parameters) machine.runtime.values.emplace(parameter.name, parameter.value);
						}
						EnterAnimatorState(*animator, static_cast<int>(i), fade < 0.0f ? animator->fade : fade);
						return true;
					}
				}
				return false;
			}

			void MainRayTracingScene::StopAnimation(Entity entity, float fade) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (animator && animator->player) {
					animator->started = true;
					animator->stateMachine.runtime.suspended = true;
					animator->player->Stop(fade < 0.0f ? animator->fade : fade);
				}
			}

			void MainRayTracingScene::PauseAnimation(Entity entity, bool paused) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (animator && animator->player) {
					animator->player->SetPaused(paused);
				}
			}

			void MainRayTracingScene::SeekAnimation(Entity entity, float time) {
				AnimatorComponent* animator = graph.IsValid(entity) ? graph.GetRegistry().TryGet<AnimatorComponent>(entity) : nullptr;
				if (animator && animator->player) {
					animator->player->SetTime(time);
				}
			}

			bool MainRayTracingScene::GetJointTransform(Entity entity, const std::string& joint, glm::mat4& world) const {
				auto found = rigged.find(entity);
				if (found == rigged.end() || !graph.IsValid(entity)) {
					return false;
				}
				const RiggedPlacement& placement = found->second;
				const int j = placement.rig->skeleton->Find(joint);
				if (j < 0) {
					return false;
				}
				glm::mat4 model;
				if (static_cast<size_t>(j) < placement.jointModel.size()) {
					model = placement.jointModel[j];
				}
				else {
					std::vector<glm::mat4> rest;
					placement.rig->skeleton->ModelMatrices(placement.rig->skeleton->rest, rest);
					model = rest[j];
				}
				world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix * model;
				return true;
			}

			std::vector<std::string> MainRayTracingScene::GetJointNames(Entity entity) const {
				auto found = rigged.find(entity);
				return found != rigged.end() ? found->second.rig->skeleton->names : std::vector<std::string>{};
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddAnimatedModel(const std::string& file, const std::vector<std::string>& clips, const glm::vec3& position) {
				const Entity entity = AddModel(file, false, position);
				AnimatorComponent animator;
				animator.clips = clips;
				graph.GetRegistry().Add<AnimatorComponent>(entity, std::move(animator));
				return entity;
			}
		}
	}
}
