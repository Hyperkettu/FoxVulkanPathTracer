// Inverse kinematics (IKComponent) on rigged models: after an entity's Animator has posed it, every frame
//
//   1. feet      each foot's ground is found straight down from it; the foot is raised or lowered by how far that
//                ground is above or below the ground under the entity, the hips come down for the lower one, each leg
//                bends (two bone IK) to put its ankle there, and planted feet tilt with the ground
//   2. aim       the spine and arm turn (CCD) so the held weapon (or the hand) points at the target; the weapon is
//                moved into the hand, and the other hand onto the weapon's grip
//   3. look at   neck and head turn towards the target, each taking a share
//   4. goals     the entity's own, in order: two bone limbs, chains, look ats
//
// All of it in the model's space (the skeleton's), from targets in the world. Parts fade in and out over their blend
// times, and targets are followed smoothly, so nothing snaps.

#include "FoxRenderer.h"

#include <algorithm>
#include <cmath>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Fox::Animation::PoseEditor;
				using Fox::Scene::IKComponent;
				using Fox::Scene::IKTarget;

				glm::quat RotationOf(const glm::mat4& m) {
					glm::mat3 r(m);
					for (int c = 0; c < 3; c++) {
						const float length = glm::length(r[c]);
						if (length > 1e-8f) r[c] /= length;
					}
					return glm::normalize(glm::quat_cast(r));
				}

				// Exponential approach: the part of the way covered in dt at rate (1/s)
				float Follow(float rate, float dt) {
					return rate <= 0.0f ? 1.0f : 1.0f - std::exp(-rate * dt);
				}

				// A blend weight moving towards on (1) or off (0) over seconds
				float Fade(float blend, bool on, float seconds, float dt) {
					const float step = seconds <= 1e-4f ? 1.0f : dt / seconds;
					return glm::clamp(blend + (on ? step : -step), 0.0f, 1.0f);
				}

				float Smooth(float x) { return x * x * (3.0f - 2.0f * x); }

				std::vector<int> Joints(const Fox::Animation::Skeleton& skeleton, const std::vector<std::string>& names, std::string& missing) {
					std::vector<int> joints;
					for (const std::string& name : names) {
						const int j = skeleton.Find(name);
						if (j < 0) {
							missing += (missing.empty() ? "" : ", ") + name;
							return {};
						}
						joints.push_back(j);
					}
					return joints;
				}

				bool Limb(const Fox::Animation::Skeleton& skeleton, const Fox::Scene::IKLimb& limb, int out[3], std::string& missing) {
					const std::string* names[3] = { &limb.upper, &limb.middle, &limb.end };
					for (int i = 0; i < 3; i++) {
						out[i] = skeleton.Find(*names[i]);
						if (out[i] < 0) {
							missing += (missing.empty() ? "" : ", ") + (names[i]->empty() ? std::string("(unnamed)") : *names[i]);
							return false;
						}
					}
					return true;
				}

				glm::vec3 ToModel(const glm::mat4& inverseWorld, const glm::vec3& p) {
					return glm::vec3(inverseWorld * glm::vec4(p, 1.0f));
				}

				glm::vec3 DirectionToModel(const glm::mat4& inverseWorld, const glm::vec3& d) {
					const glm::vec3 v = glm::mat3(inverseWorld) * d;
					const float length = glm::length(v);
					return length > 1e-8f ? v / length : glm::vec3(0.0f, 1.0f, 0.0f);
				}
			}

			bool MainRayTracingScene::IKActive(Entity entity, const Fox::Scene::IKComponent& ik) const {
				return ik.enabled && ik.weight > 0.0f && (physicsPlaying || ik.inEditor) && graph.IsActiveInHierarchy(entity);
			}

			MainRayTracingScene::Entity MainRayTracingScene::FindNamedEntity(const std::string& name, Entity& found, std::string& foundName) const {
				if (name.empty()) {
					return Entity{};
				}
				if (foundName == name && graph.IsValid(found) && graph.GetName(found) == name) {
					return found;
				}
				found = Entity{};
				foundName = name;
				for (Entity entity : graph.DepthFirst()) {
					if (graph.GetName(entity) == name) {
						found = entity;
						break;
					}
				}
				return found;
			}

			bool MainRayTracingScene::ResolveIKTarget(Entity self, IKTarget& target, const glm::mat4& selfWorld, PoseEditor& editor,
				glm::vec3& position, glm::quat* rotation) {
				Entity other;
				if (target.boundSet) {
					if (!graph.IsValid(target.bound)) {
						return false;
					}
					other = target.bound;
				}
				else if (!target.entity.empty()) {
					other = FindNamedEntity(target.entity, target.found, target.foundName);
					if (!graph.IsValid(other)) {
						return false;
					}
				}

				// The frame the point is in: a joint (of this entity as it is being posed, or another's as it was last
				// posed), an entity, or the world
				glm::mat4 frame(1.0f);
				if (!target.joint.empty() && (!other || other == self)) {
					const int j = editor.GetSkeleton().Find(target.joint);
					if (j < 0) return false;
					frame = selfWorld * editor.Model(j);
				}
				else if (other) {
					if (!target.joint.empty()) {
						if (!GetJointTransform(other, target.joint, frame)) return false;
					}
					else {
						frame = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(other).matrix;
					}
				}
				position = glm::vec3(frame * glm::vec4(target.point, 1.0f));
				if (rotation) {
					*rotation = RotationOf(frame);
				}
				return true;
			}

			bool MainRayTracingScene::CastIKGround(Entity self, const glm::vec3& origin, float length, glm::vec3& hit, glm::vec3& normal) const {
				const glm::vec3 down(0.0f, -1.0f, 0.0f);
				if (physics && physicsPlaying) {
					uint32_t ignore = Fox::Scene::PhysicsWorld::INVALID_BODY;
					for (const auto& playing : playingBodies) {
						if (playing.entity == self) {
							ignore = playing.body;
							break;
						}
					}
					Fox::Scene::PhysicsWorld::RayHit result;
					if (physics->CastRay(origin, down, length, ignore, result)) {
						hit = result.point;
						normal = glm::dot(result.normal, result.normal) > 1e-8f ? glm::normalize(result.normal) : glm::vec3(0.0f, 1.0f, 0.0f);
						return true;
					}
				}
				// The terrain (or the ground plane): its height under the point and its slope there
				const float h = GetGroundHeightAt(origin.x, origin.z);
				if (h > origin.y || origin.y - h > length) {
					return false;
				}
				hit = glm::vec3(origin.x, h, origin.z);
				const float e = 0.1f;
				const float dx = GetGroundHeightAt(origin.x + e, origin.z) - GetGroundHeightAt(origin.x - e, origin.z);
				const float dz = GetGroundHeightAt(origin.x, origin.z + e) - GetGroundHeightAt(origin.x, origin.z - e);
				normal = glm::normalize(glm::vec3(-dx, 2.0f * e, -dz));
				return true;
			}

			void MainRayTracingScene::SolveIK(Entity entity, RiggedPlacement& placement, IKComponent& ik, Fox::Animation::Pose& pose, float dt) {
				const Fox::Animation::Skeleton& skeleton = *placement.rig->skeleton;
				PoseEditor editor(skeleton, pose);
				const glm::mat4 world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				if (std::abs(glm::determinant(glm::mat3(world))) < 1e-12f) {
					return;
				}
				const glm::mat4 inverseWorld = glm::inverse(world);
				const float master = glm::clamp(ik.weight, 0.0f, 1.0f);
				auto& state = ik.state;
				if (!state.initialized) {
					state = IKComponent::State{};
					state.initialized = true;
					dt = 1e3f; // Settles at once
				}
				dt = std::max(dt, 0.0f);
				std::string problems;
				auto problem = [&](const char* part, const std::string& what) {
					problems += std::string(problems.empty() ? "" : "; ") + part + ": no joint " + what;
				};

				// --- 1. Feet ---
				if (ik.feet.enabled && ik.feet.weight > 0.0f) {
					auto& feet = ik.feet;
					std::string missing;
					int legs[2][3];
					const int hips = skeleton.Find(feet.hips);
					const bool found = Limb(skeleton, feet.left, legs[0], missing) & Limb(skeleton, feet.right, legs[1], missing);
					if (hips < 0) missing += (missing.empty() ? "" : ", ") + feet.hips;
					if (!found || hips < 0) {
						problem("Feet", missing);
					}
					else {
						const float w = master * glm::clamp(feet.weight, 0.0f, 1.0f);
						const glm::vec3 up(0.0f, 1.0f, 0.0f); // The model's up (glTF: +Y)
						const glm::vec3 rootWorld = glm::vec3(world[3]);
						// The ground under the entity: what the animation stands on
						glm::vec3 rootHit, rootNormal;
						const bool rootFound = CastIKGround(entity, rootWorld + glm::vec3(0.0f, feet.rayAbove, 0.0f), feet.rayAbove + feet.rayBelow, rootHit, rootNormal);
						const float rootHeight = rootFound ? ToModel(inverseWorld, rootHit).y : 0.0f;

						glm::vec3 ankles[2];
						float offsets[2];
						glm::vec3 normals[2];
						for (int i = 0; i < 2; i++) {
							ankles[i] = editor.Position(legs[i][2]);
							const glm::vec3 ankleWorld = glm::vec3(world * glm::vec4(ankles[i], 1.0f));
							glm::vec3 hit, normal;
							float offset = 0.0f;
							glm::vec3 groundNormal = up;
							if (rootFound && CastIKGround(entity, ankleWorld + glm::vec3(0.0f, feet.rayAbove, 0.0f), feet.rayAbove + feet.rayBelow, hit, normal)) {
								offset = ToModel(inverseWorld, hit).y - rootHeight;
								groundNormal = DirectionToModel(inverseWorld, normal);
							}
							offset = glm::clamp(offset, -feet.maxHipsDrop, feet.maxFootRaise);
							const float follow = Follow(feet.smoothing, dt);
							state.footOffset[i] += (offset - state.footOffset[i]) * follow;
							state.footNormal[i] = glm::normalize(glm::mix(state.footNormal[i], groundNormal, follow));
							offsets[i] = state.footOffset[i] * w;
							normals[i] = state.footNormal[i];
						}

						// The hips come down as far as the lower foot needs
						const float drop = glm::clamp(std::min({ offsets[0], offsets[1], 0.0f }), -feet.maxHipsDrop, 0.0f);
						state.hipsDrop += (drop - state.hipsDrop) * Follow(feet.smoothing, dt);
						editor.Translate(hips, up * state.hipsDrop);

						for (int i = 0; i < 2; i++) {
							const int* leg = legs[i];
							const glm::quat footRotation = editor.Rotation(leg[2]);
							const glm::vec3 target = ankles[i] + up * offsets[i];
							// The knee bends where it does in the animation; a straight leg towards kneeForward
							const glm::vec3 a = editor.Position(leg[0]), b = editor.Position(leg[1]), c = editor.Position(leg[2]);
							glm::vec3 pole = b - (a + c) * 0.5f;
							if (glm::length(pole) < 0.01f * (glm::distance(a, b) + glm::distance(b, c))) {
								pole = feet.kneeForward;
							}
							Fox::Animation::SolveTwoBone(editor, leg[0], leg[1], leg[2], target, pole, 1.0f, false);

							// A planted foot tilts with its ground
							glm::quat rotation = footRotation;
							if (feet.alignToSlope) {
								const float lifted = ankles[i].y - editor.RestPosition(leg[2]).y;
								const float plant = 1.0f - Smooth(glm::clamp(lifted / std::max(feet.plantHeight, 1e-3f), 0.0f, 1.0f));
								const glm::quat tilt = Fox::Animation::ClampAngle(Fox::Animation::Arc(up, normals[i]), glm::radians(feet.maxSlope));
								rotation = Fox::Animation::Partial(tilt, plant * w) * footRotation;
							}
							editor.SetRotation(leg[2], rotation);
						}
					}
				}

				// --- 2. Aim, with a weapon held ---
				Entity weapon;
				glm::mat4 weaponModel(1.0f);
				if (ik.aim.enabled) {
					auto& aim = ik.aim;
					std::string missing;
					const std::vector<int> chain = Joints(skeleton, aim.joints, missing);
					const int hand = skeleton.Find(aim.hand);
					if (hand < 0) missing += (missing.empty() ? "" : ", ") + aim.hand;
					if (chain.empty() || hand < 0) {
						problem("Aim", missing);
					}
					else {
						const glm::mat4 grip = glm::translate(glm::mat4(1.0f), aim.gripPosition) * glm::mat4_cast(glm::quat(glm::radians(aim.gripRotation)));
						Entity held;
						if (!aim.weapon.empty()) {
							held = FindNamedEntity(aim.weapon, state.weaponFound, state.weaponFoundName);
							if (held == entity) held = Entity{};
						}
						// The aim's ray in the hand's frame: along the weapon (as gripped), or the hand's own
						const glm::vec3 origin = held ? glm::vec3(grip * glm::vec4(aim.muzzle, 1.0f)) : aim.muzzle;
						const glm::vec3 axis = held ? glm::mat3(grip) * aim.axis : aim.axis;

						glm::vec3 targetWorld;
						const bool hasTarget = aim.aiming && ResolveIKTarget(entity, aim.target, world, editor, targetWorld, nullptr);
						state.aimBlend = Fade(state.aimBlend, hasTarget, aim.blendTime, dt);
						if (hasTarget) {
							if (!state.aimPointSet) {
								state.aimPoint = targetWorld;
								state.aimPointSet = true;
							}
							state.aimPoint += (targetWorld - state.aimPoint) * Follow(aim.speed, dt);
						}
						if (state.aimBlend > 0.0f && state.aimPointSet) {
							Fox::Animation::SolveAim(editor, chain, aim.shares, hand, origin, axis, ToModel(inverseWorld, state.aimPoint),
								aim.iterations, glm::radians(aim.maxAngle), master * aim.weight * Smooth(state.aimBlend));
						}
						else if (state.aimBlend <= 0.0f) {
							state.aimPointSet = false;
						}

						// The weapon in the hand; the other hand on its grip
						const glm::mat4 handFrame = glm::translate(glm::mat4(1.0f), editor.Position(hand)) * glm::mat4_cast(editor.Rotation(hand));
						weaponModel = handFrame * grip;
						if (held) {
							weapon = held;
						}
						if (aim.supportHand && (held || hasTarget)) {
							int arm[3];
							std::string missingArm;
							if (Limb(skeleton, aim.support, arm, missingArm)) {
								const glm::vec3 target = glm::vec3(weaponModel * glm::vec4(aim.supportGrip, 1.0f));
								Fox::Animation::SolveTwoBone(editor, arm[0], arm[1], arm[2], target, aim.elbowOut, master * aim.weight, true);
							}
							else {
								problem("Support hand", missingArm);
							}
						}
					}
				}

				// --- 3. Look at ---
				if (ik.lookAt.enabled || state.lookBlend > 0.0f) {
					auto& look = ik.lookAt;
					std::string missing;
					const std::vector<int> chain = Joints(skeleton, look.joints, missing);
					if (chain.empty()) {
						if (look.enabled) problem("Look at", missing.empty() ? std::string("(none given)") : missing);
					}
					else {
						glm::vec3 targetWorld;
						const bool hasTarget = look.enabled && ResolveIKTarget(entity, look.target, world, editor, targetWorld, nullptr);
						state.lookBlend = Fade(state.lookBlend, hasTarget, look.blendTime, dt);
						if (hasTarget) {
							if (!state.lookPointSet) {
								state.lookPoint = targetWorld;
								state.lookPointSet = true;
							}
							state.lookPoint += (targetWorld - state.lookPoint) * Follow(look.speed, dt);
						}
						if (state.lookBlend > 0.0f && state.lookPointSet) {
							Fox::Animation::SolveLookAt(editor, chain, look.shares, look.forward, ToModel(inverseWorld, state.lookPoint),
								glm::radians(look.maxAngle), master * look.weight * Smooth(state.lookBlend));
						}
						else if (state.lookBlend <= 0.0f) {
							state.lookPointSet = false;
						}
					}
				}

				// --- 4. Goals of its own ---
				state.goalBlend.resize(ik.goals.size(), 0.0f);
				for (size_t g = 0; g < ik.goals.size(); g++) {
					auto& goal = ik.goals[g];
					std::string missing;
					const std::vector<int> chain = Joints(skeleton, goal.joints, missing);
					glm::vec3 targetWorld;
					glm::quat targetRotation;
					const bool hasTarget = goal.enabled && !chain.empty()
						&& ResolveIKTarget(entity, goal.target, world, editor, targetWorld, &targetRotation);
					state.goalBlend[g] = Fade(state.goalBlend[g], hasTarget, goal.blendTime, dt);
					if (goal.enabled && chain.empty()) {
						problems += std::string(problems.empty() ? "" : "; ") + "Goal " + goal.name + ": "
							+ (missing.empty() ? std::string("no joints") : "no joint " + missing);
						continue;
					}
					const float w = master * glm::clamp(goal.weight, 0.0f, 1.0f) * Smooth(state.goalBlend[g]);
					if (!hasTarget || w <= 0.0f) {
						continue;
					}
					const glm::vec3 target = ToModel(inverseWorld, targetWorld);
					switch (goal.type) {
					case IKComponent::Goal::Type::TwoBone:
						if (chain.size() != 3) {
							problems += std::string(problems.empty() ? "" : "; ") + "Goal " + goal.name + ": a two bone goal needs 3 joints";
							break;
						}
						{
							const glm::quat endBefore = editor.Rotation(chain[2]);
							Fox::Animation::SolveTwoBone(editor, chain[0], chain[1], chain[2], target, goal.pole, w, true);
							if (goal.matchRotation) {
								const glm::quat wanted = glm::normalize(glm::inverse(RotationOf(world)) * targetRotation);
								editor.SetRotation(chain[2], glm::normalize(glm::slerp(endBefore, glm::dot(endBefore, wanted) < 0.0f ? -wanted : wanted, w)));
							}
						}
						break;
					case IKComponent::Goal::Type::Chain:
						Fox::Animation::SolveChain(editor, chain, target, goal.iterations, glm::radians(goal.maxAngle), w);
						break;
					case IKComponent::Goal::Type::LookAt:
						Fox::Animation::SolveLookAt(editor, chain, {}, goal.forward, target, glm::radians(goal.maxAngle), w);
						break;
					}
				}

				// The weapon goes where the hand holds it (scale as it is)
				if (weapon && graph.HasTransform(weapon)) {
					const glm::mat4 weaponWorld = world * weaponModel;
					Fox::Scene::Transform transform = graph.GetWorldTransform(weapon);
					transform.position = glm::vec3(weaponWorld[3]);
					transform.rotation = RotationOf(weaponWorld);
					graph.SetWorldTransform(weapon, transform);
					ikMovedEntities = true;
				}
				ik.problem = problems;
			}
		}
	}
}
