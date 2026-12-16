// Foliage that gives way (FoliageComponent): bodies with a physics collider that move (dynamic or kinematic) push
// plants aside, and the plants spring back once they have passed.
//
// Every pusher is taken as a capsule (a sphere is one with no length, a box or a model's hull the capsule round it).
// What it pushes is a line: a branch of a rigged plant from its base to its tip, a clutter copy or a tree from its
// base up to its height. Where the capsule overlaps the line, the line has to get out of the way at the point it is
// touched: the tip moves (or the plant tilts) by as much as clears it there, and a damped spring follows that, so a
// plant is shoved aside as something walks into it, sways as it passes and settles back after. Rigged plants bend
// each branch by IK (a CCD chain reaching for its pushed tip), clutter copies and trees tilt about their bases.
//
// Nothing here costs anything while nothing is near: springs at rest are left alone, and rigged plants are posed
// (and their acceleration structures refitted) only while they move.

#include "FoxRenderer.h"

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Fox::Scene::FoliageComponent;

				// The closest points of segments p1-q1 and p2-q2: s and t along them (Real-Time Collision Detection, 5.1.9)
				float ClosestSegments(const glm::vec3& p1, const glm::vec3& q1, const glm::vec3& p2, const glm::vec3& q2, float& s, float& t,
					glm::vec3& c1, glm::vec3& c2) {
					const glm::vec3 d1 = q1 - p1, d2 = q2 - p2, r = p1 - p2;
					const float a = glm::dot(d1, d1), e = glm::dot(d2, d2), f = glm::dot(d2, r);
					const float EPS = 1e-10f;
					if (a <= EPS && e <= EPS) {
						s = t = 0.0f;
					}
					else if (a <= EPS) {
						s = 0.0f;
						t = glm::clamp(f / e, 0.0f, 1.0f);
					}
					else {
						const float c = glm::dot(d1, r);
						if (e <= EPS) {
							t = 0.0f;
							s = glm::clamp(-c / a, 0.0f, 1.0f);
						}
						else {
							const float b = glm::dot(d1, d2), denom = a * e - b * b;
							s = denom > EPS ? glm::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
							t = (b * s + f) / e;
							if (t < 0.0f) { t = 0.0f; s = glm::clamp(-c / a, 0.0f, 1.0f); }
							else if (t > 1.0f) { t = 1.0f; s = glm::clamp((b - c) / a, 0.0f, 1.0f); }
						}
					}
					c1 = p1 + d1 * s;
					c2 = p2 + d2 * t;
					return glm::distance(c1, c2);
				}

				// A damped spring towards target, in small steps (stable however long the frame)
				void Step(FoliageComponent::Spring& spring, const glm::vec3& target, const FoliageComponent& foliage, float dt) {
					const float w = glm::two_pi<float>() * std::max(foliage.frequency, 0.05f);
					const float zeta = glm::clamp(foliage.damping, 0.0f, 4.0f);
					dt = std::min(dt, 0.1f);
					const int steps = std::max(1, static_cast<int>(std::ceil(dt * 240.0f)));
					const float h = dt / static_cast<float>(steps);
					for (int i = 0; i < steps; i++) {
						const glm::vec3 a = w * w * (target - spring.offset) - 2.0f * zeta * w * spring.velocity;
						spring.velocity += a * h;
						spring.offset += spring.velocity * h;
					}
				}

				bool Resting(const FoliageComponent::Spring& spring, float offset, float speed) {
					return glm::length(spring.offset) < offset && glm::length(spring.velocity) < speed;
				}

				float UniformScale(const glm::mat4& m) {
					return std::cbrt(std::max(std::abs(glm::determinant(glm::mat3(m))), 1e-12f));
				}

				// Away from the pusher, across the plant's own direction (horizontal for an upright plant)
				glm::vec3 Away(const glm::vec3& plantPoint, const glm::vec3& pusherPoint, const glm::vec3& along, const glm::vec3& fallback) {
					glm::vec3 d = plantPoint - pusherPoint;
					d -= along * glm::dot(d, along);
					if (glm::dot(d, d) < 1e-10f) {
						d = fallback - along * glm::dot(fallback, along);
					}
					return glm::dot(d, d) > 1e-10f ? glm::normalize(d) : glm::vec3(1.0f, 0.0f, 0.0f);
				}

				// The tilt (axis times angle) that takes a plant from base, along up for height, out of the pusher's way
				glm::vec3 TiltAway(const glm::vec3& base, const glm::vec3& up, float height, const glm::vec3& a, const glm::vec3& b, float reach,
					const FoliageComponent& foliage) {
					float s, t;
					glm::vec3 onPlant, onPusher;
					const float d = ClosestSegments(base, base + up * height, a, b, s, t, onPlant, onPusher);
					if (d >= reach || s <= 0.02f) {
						return glm::vec3(0.0f);
					}
					const glm::vec3 direction = Away(onPlant, onPusher, up, glm::vec3(1.0f, 0.0f, 0.0f));
					const float angle = std::min(std::atan2((reach - d) * std::max(foliage.strength, 0.0f), std::max(s * height, 1e-3f)),
						glm::radians(foliage.maxAngle));
					return glm::normalize(glm::cross(up, direction)) * angle;
				}
			}

			bool MainRayTracingScene::WalksThroughFoliage(Entity entity) const {
				const FoliageComponent* foliage = graph.GetRegistry().TryGet<FoliageComponent>(entity);
				return foliage && foliage->enabled && foliage->walkThrough;
			}

			void MainRayTracingScene::CollectFoliagePushers() {
				foliagePushers.clear();
				auto& registry = graph.GetRegistry();
				bool any = false;
				registry.Each<FoliageComponent>([&](Entity, FoliageComponent& foliage) { any |= foliage.enabled; });
				if (!any) {
					return;
				}
				registry.Each<Fox::Scene::PhysicsComponent>([&](Entity entity, Fox::Scene::PhysicsComponent& body) {
					using Fox::Scene::PhysicsComponent;
					if (!body.enabled || body.trigger || body.motion == PhysicsComponent::Motion::Static || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					const glm::mat4& world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					const glm::vec3 scale(glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2])));
					const glm::vec3 up = scale.y > 1e-8f ? glm::vec3(world[1]) / scale.y : glm::vec3(0.0f, 1.0f, 0.0f);
					glm::vec3 center = glm::vec3(world * glm::vec4(body.center, 1.0f));
					float radius = 0.0f, half = 0.0f;
					auto boxAround = [&](const glm::vec3& halfExtents) {
						const glm::vec3 e = halfExtents * scale;
						radius = std::max(e.x, e.z);
						half = std::max(e.y - radius, 0.0f);
					};
					switch (body.shape) {
					case PhysicsComponent::Shape::Sphere:
						radius = body.radius * std::max({ scale.x, scale.y, scale.z });
						break;
					case PhysicsComponent::Shape::Capsule:
						radius = body.radius * std::max(scale.x, scale.z);
						half = body.halfHeight * scale.y;
						break;
					case PhysicsComponent::Shape::Box:
						boxAround(body.halfExtents);
						break;
					default: {
						// Auto, hull, triangles: round what the entity's mesh is
						const Fox::Scene::MeshComponent* mesh = registry.TryGet<Fox::Scene::MeshComponent>(entity);
						if (mesh && mesh->type == Fox::Scene::MeshComponent::Type::Sphere) {
							radius = mesh->radius * std::max({ scale.x, scale.y, scale.z });
							center = glm::vec3(world[3]);
						}
						else if (mesh && mesh->IsShape()) {
							boxAround(Fox::Scene::ShapeHalfExtents(*mesh));
							center = glm::vec3(world[3]);
						}
						else if (const ModelShape* shape = mesh && !mesh->file.empty() ? ModelShapeOf(mesh->file) : nullptr) {
							boxAround((shape->high - shape->low) * 0.5f);
							center = glm::vec3(world * glm::vec4((shape->high + shape->low) * 0.5f, 1.0f));
						}
						else {
							boxAround(body.halfExtents);
						}
						break;
					}
					}
					if (radius <= 0.0f) {
						return;
					}
					foliagePushers.push_back({ entity, center - up * half, center + up * half, radius });
				});
			}

			bool MainRayTracingScene::PushFoliageBranches(Entity entity, RiggedPlacement& placement, FoliageComponent& foliage,
				Fox::Animation::Pose& pose, float dt) {
				const Fox::Animation::Skeleton& skeleton = *placement.rig->skeleton;

				// Its branches: every chain of joints out to a tip (not the root: the plant stands on it)
				if (foliage.branchesOf != &skeleton) {
					foliage.branchesOf = &skeleton;
					foliage.branches.clear();
					std::vector<int> children(skeleton.Count(), 0);
					for (size_t j = 0; j < skeleton.Count(); j++) {
						if (skeleton.parents[j] >= 0) children[skeleton.parents[j]]++;
					}
					for (size_t j = 0; j < skeleton.Count(); j++) {
						if (children[j] != 0 || skeleton.parents[j] < 0) {
							continue;
						}
						std::vector<int> chain;
						for (int k = static_cast<int>(j); k >= 0 && static_cast<int>(chain.size()) < std::max(foliage.maxChain, 2); k = skeleton.parents[k]) {
							if (skeleton.parents[k] < 0 && !chain.empty()) break; // The root stays
							chain.push_back(k);
						}
						if (chain.size() < 2) {
							continue;
						}
						std::reverse(chain.begin(), chain.end());
						foliage.branches.push_back({ chain, {} });
					}
				}
				if (foliage.branches.empty()) {
					return false;
				}

				const glm::mat4& world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				const glm::mat4 toModel = glm::inverse(world);
				const float scale = UniformScale(world);
				// The pushers that come near it, in the model's space
				struct Near { glm::vec3 a, b; float reach; };
				std::vector<Near> near;
				const glm::vec3 origin(world[3]);
				for (const FoliagePusher& pusher : foliagePushers) {
					if (pusher.entity == entity) continue;
					near.push_back({ glm::vec3(toModel * glm::vec4(pusher.a, 1.0f)), glm::vec3(toModel * glm::vec4(pusher.b, 1.0f)),
						(pusher.radius + foliage.margin) / scale });
				}

				Fox::Animation::PoseEditor editor(skeleton, pose);
				bool moving = false;
				for (auto& branch : foliage.branches) {
					const glm::vec3 base = editor.Position(branch.chain.front());
					const glm::vec3 tip = editor.Position(branch.chain.back());
					const glm::vec3 along = tip - base;
					const float length = glm::length(along);
					if (length < 1e-5f) continue;
					const glm::vec3 axis = along / length;

					// Where the tip must go so that every pusher clears the branch where it touches it
					glm::vec3 target(0.0f);
					for (const Near& pusher : near) {
						float s, t;
						glm::vec3 onBranch, onPusher;
						const float d = ClosestSegments(base, tip, pusher.a, pusher.b, s, t, onBranch, onPusher);
						if (d >= pusher.reach || s <= 0.05f) continue;
						const glm::vec3 direction = Away(onBranch, onPusher, axis, glm::vec3(axis.z, 0.0f, -axis.x));
						const glm::vec3 push = direction * ((pusher.reach - d) / s) * std::max(foliage.strength, 0.0f);
						if (glm::length(push) > glm::length(target)) target = push;
					}
					const float most = 2.0f * length * std::sin(0.5f * glm::radians(glm::clamp(foliage.maxAngle, 0.0f, 170.0f)));
					if (glm::length(target) > most) target *= most / glm::length(target);

					const bool wasResting = Resting(branch.spring, 1e-4f * length, 1e-3f * length);
					if (wasResting && glm::dot(target, target) == 0.0f) {
						branch.spring = FoliageComponent::Spring{};
						continue;
					}
					Step(branch.spring, target, foliage, dt);
					moving = true;
					Fox::Animation::SolveChain(editor, branch.chain, tip + branch.spring.offset, 8,
						glm::radians(glm::clamp(foliage.maxAngle, 1.0f, 170.0f)), 1.0f);
				}
				foliage.moving = moving;
				return moving;
			}

			void MainRayTracingScene::PushFoliageCopies(Entity, Fox::Scene::ClutterComponent& clutter, FoliageComponent& foliage, float dt,
				std::vector<std::pair<uint32_t, glm::vec3>>& tilts) {
				if (clutter.object == SIZE_MAX || clutter.object >= GetObjectCount() || clutter.positions.empty()) {
					return;
				}
				// The copies by cell of a metre (they were placed in the object's space)
				if (foliage.copyIndexOf != clutter.positions.data() || foliage.copyIndexCount != clutter.positions.size()) {
					foliage.copyIndexOf = clutter.positions.data();
					foliage.copyIndexCount = clutter.positions.size();
					foliage.copyIndex.clear();
					foliage.copies.clear();
					for (uint32_t i = 0; i < clutter.positions.size(); i++) {
						const glm::vec3& p = clutter.positions[i];
						const int64_t key = (static_cast<int64_t>(std::floor(p.x)) << 32) ^ static_cast<uint32_t>(static_cast<int32_t>(std::floor(p.z)));
						foliage.copyIndex[key].push_back(i);
					}
				}
				const glm::mat4 placed = GetObjectTransform(clutter.object).Matrix();
				const glm::mat4 toPlaced = glm::inverse(placed);
				const float scale = UniformScale(placed);

				// Each copy a pusher reaches: where it should be tilted to (world space axis times angle)
				std::unordered_map<uint32_t, glm::vec3> targets;
				for (const FoliagePusher& pusher : foliagePushers) {
					if (!foliage.enabled) break; // Switched off: the bent ones only spring back
					const glm::vec3 a = glm::vec3(toPlaced * glm::vec4(pusher.a, 1.0f));
					const glm::vec3 b = glm::vec3(toPlaced * glm::vec4(pusher.b, 1.0f));
					const float reach = (pusher.radius + foliage.margin) / scale;
					const float around = reach + foliage.height * 1.5f / scale;
					const int x0 = static_cast<int>(std::floor(std::min(a.x, b.x) - around)), x1 = static_cast<int>(std::floor(std::max(a.x, b.x) + around));
					const int z0 = static_cast<int>(std::floor(std::min(a.z, b.z) - around)), z1 = static_cast<int>(std::floor(std::max(a.z, b.z) + around));
					if (static_cast<int64_t>(x1 - x0 + 1) * (z1 - z0 + 1) > 4096) continue; // Something huge: not a pusher of grass
					for (int x = x0; x <= x1; x++) {
						for (int z = z0; z <= z1; z++) {
							auto cell = foliage.copyIndex.find((static_cast<int64_t>(x) << 32) ^ static_cast<uint32_t>(z));
							if (cell == foliage.copyIndex.end()) continue;
							for (uint32_t i : cell->second) {
								const glm::mat4& shape = clutter.shapes[i];
								const float size = glm::length(glm::vec3(shape[1]));
								const glm::vec3 up = size > 1e-8f ? glm::vec3(shape[1]) / size : glm::vec3(0.0f, 1.0f, 0.0f);
								const glm::vec3 tilt = TiltAway(clutter.positions[i], up, foliage.height * size / scale, a, b, reach, foliage);
								if (glm::dot(tilt, tilt) == 0.0f) continue;
								// To the world: the tilt's axis turned as the placed copies are
								glm::vec3 axis = glm::mat3(placed) * tilt;
								const float angle = glm::length(tilt);
								axis = glm::length(axis) > 1e-10f ? glm::normalize(axis) * angle : glm::vec3(0.0f);
								auto& existing = targets[i];
								if (glm::length(axis) > glm::length(existing)) existing = axis;
							}
						}
					}
				}
				for (const auto& [i, target] : targets) {
					foliage.copies.emplace(i, FoliageComponent::Spring{});
				}
				for (auto it = foliage.copies.begin(); it != foliage.copies.end();) {
					auto found = targets.find(it->first);
					const glm::vec3 target = found != targets.end() ? found->second : glm::vec3(0.0f);
					Step(it->second, target, foliage, dt);
					if (found == targets.end() && Resting(it->second, 1e-3f, 1e-2f)) {
						tilts.emplace_back(it->first, glm::vec3(0.0f)); // Upright again
						it = foliage.copies.erase(it);
						continue;
					}
					tilts.emplace_back(it->first, it->second.offset);
					++it;
				}
				foliage.moving = !foliage.copies.empty();
			}

			glm::vec3 MainRayTracingScene::PushFoliageInstance(FoliageComponent& foliage, size_t instance, const glm::vec3& base, const glm::vec3& up,
				float height, float dt) {
				if (foliage.instances.size() <= instance) {
					foliage.instances.resize(instance + 1);
				}
				glm::vec3 target(0.0f);
				for (const FoliagePusher& pusher : foliagePushers) {
					const glm::vec3 tilt = TiltAway(base, up, height, pusher.a, pusher.b, pusher.radius + foliage.margin, foliage);
					if (glm::length(tilt) > glm::length(target)) target = tilt;
				}
				FoliageComponent::Spring& spring = foliage.instances[instance];
				if (glm::dot(target, target) == 0.0f && Resting(spring, 1e-4f, 1e-3f)) {
					spring = FoliageComponent::Spring{};
					return glm::vec3(0.0f);
				}
				Step(spring, target, foliage, dt);
				return spring.offset;
			}
		}
	}
}
