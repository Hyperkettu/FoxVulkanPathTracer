#include "FoxRenderer.h"

// Flocks (FlockComponent) and path followers (PathFollowerComponent).
//
// A flock is one instanced object: a copy per member (and one for the leader, when drawn), each copy's matrix written
// every frame from the member's position and velocity. The members steer as boids (Reynolds 1987): each looks at its
// neighbours within neighbourRadius (found on a grid of that cell size) and is pushed apart from the closest
// (separation), turned towards their mean heading (alignment) and drawn towards their mean position (cohesion). On top
// of that it is drawn after the leader: towards a place followDistance behind it, at the leader's velocity, and pulled
// back hard once farther than spread from that place. Air flocks keep minHeight above the ground; ground flocks walk
// on it. The leader is whatever moves its entity; a path follower is the simple way to make it fly a route.

#include "FoxVulkanPathTracer/Graphics/Geometry/Spline.h"

#include <random>
#include <unordered_map>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Flock = Fox::Scene::FlockComponent;
				using Follower = Fox::Scene::PathFollowerComponent;

				// Rotation that turns +Z to forward (up kept as up as possible), rolled about forward by roll radians
				glm::mat3 Facing(glm::vec3 forward, float roll) {
					if (glm::dot(forward, forward) < 1e-10f) forward = glm::vec3(0.0f, 0.0f, 1.0f);
					forward = glm::normalize(forward);
					glm::vec3 right = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), forward);
					if (glm::dot(right, right) < 1e-8f) right = glm::vec3(1.0f, 0.0f, 0.0f);
					right = glm::normalize(right);
					glm::vec3 up = glm::cross(forward, right);
					const float c = std::cos(roll), s = std::sin(roll);
					const glm::vec3 rolledRight = right * c + up * s;
					const glm::vec3 rolledUp = up * c - right * s;
					return glm::mat3(rolledRight, rolledUp, forward);
				}

				// The local turn that brings the entity's front (forward) onto +Z
				glm::mat3 FrontToPlusZ(Follower::Forward forward) {
					switch (forward) {
					case Follower::Forward::MinusZ: return glm::mat3(glm::rotate(glm::mat4(1.0f), glm::pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)));
					case Follower::Forward::PlusX: return glm::mat3(glm::rotate(glm::mat4(1.0f), -glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)));
					case Follower::Forward::MinusX: return glm::mat3(glm::rotate(glm::mat4(1.0f), glm::half_pi<float>(), glm::vec3(0.0f, 1.0f, 0.0f)));
					default: return glm::mat3(1.0f);
					}
				}

				size_t PathHash(const Follower& path) {
					size_t h = std::hash<bool>()(path.closed) ^ (path.points.size() * 0x9E3779B97F4A7C15ull);
					for (const glm::vec3& p : path.points) {
						for (int i = 0; i < 3; i++) {
							h ^= std::hash<float>()(p[i]) + 0x9E3779B97F4A7C15ull + (h << 6) + (h >> 2);
						}
					}
					return h;
				}

				// The spline sampled finely, with the distance along it to each sample (for constant speed)
				void BuildPath(Follower& path) {
					path.samples.clear();
					path.lengths.clear();
					const int n = static_cast<int>(path.points.size());
					if (n < 2) return;
					const int segments = path.closed ? n : n - 1;
					auto at = [&](int i) {
						if (path.closed) return path.points[((i % n) + n) % n];
						if (i < 0) return path.points[0] * 2.0f - path.points[1];                  // Extended past the ends
						if (i >= n) return path.points[n - 1] * 2.0f - path.points[n - 2];
						return path.points[i];
					};
					const int SUB = 24;
					for (int s = 0; s < segments; s++) {
						for (int k = 0; k < SUB; k++) {
							path.samples.push_back(Fox::Graphics::Geometry::CatmullRom(at(s - 1), at(s), at(s + 1), at(s + 2), static_cast<float>(k) / SUB));
						}
					}
					path.samples.push_back(path.closed ? path.points[0] : path.points[n - 1]);
					path.lengths.resize(path.samples.size(), 0.0f);
					for (size_t i = 1; i < path.samples.size(); i++) {
						path.lengths[i] = path.lengths[i - 1] + glm::distance(path.samples[i - 1], path.samples[i]);
					}
					path.builtHash = PathHash(path);
				}

				// The distance d mapped onto the path's length: wrapped (loops) or clamped
				float Wrap(const Follower& path, float d) {
					const float total = path.lengths.empty() ? 0.0f : path.lengths.back();
					if (total <= 1e-6f) return 0.0f;
					if (path.closed || path.end == Follower::End::Loop) {
						d = std::fmod(d, total);
						return d < 0.0f ? d + total : d;
					}
					return std::clamp(d, 0.0f, total);
				}

				glm::vec3 PointAt(const Follower& path, float d) {
					if (path.samples.empty()) return glm::vec3(0.0f);
					d = Wrap(path, d);
					const auto it = std::upper_bound(path.lengths.begin(), path.lengths.end(), d);
					const size_t i = std::clamp<size_t>(static_cast<size_t>(it - path.lengths.begin()), 1, path.samples.size() - 1);
					const float span = path.lengths[i] - path.lengths[i - 1];
					const float t = span > 1e-6f ? (d - path.lengths[i - 1]) / span : 0.0f;
					return glm::mix(path.samples[i - 1], path.samples[i], std::clamp(t, 0.0f, 1.0f));
				}
			}

			void MainRayTracingScene::UpdatePathFollowers(float dt) {
				if (dt <= 0.0f) return;
				auto& registry = graph.GetRegistry();
				registry.Each<Follower>([&](Entity entity, Follower& path) {
					if (!path.enabled || path.points.size() < 2 || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					if (path.samples.empty() || path.builtHash != PathHash(path)) {
						BuildPath(path);
					}
					const float total = path.lengths.back();
					if (total <= 1e-4f) return;
					if (!path.started) {
						path.distance = Wrap(path, path.startOffset);
						path.direction = 1.0f;
						path.started = true;
					}
					// Along: looping, turning back at the ends or stopping there
					path.distance += path.speed * dt * path.direction;
					if (!path.closed && path.end == Follower::End::PingPong) {
						for (int guard = 0; guard < 4 && (path.distance < 0.0f || path.distance > total); guard++) {
							if (path.distance > total) { path.distance = 2.0f * total - path.distance; path.direction = -1.0f; }
							if (path.distance < 0.0f) { path.distance = -path.distance; path.direction = 1.0f; }
						}
					}
					path.distance = Wrap(path, path.distance);

					auto ground = [&](glm::vec3 p) {
						if (path.followGround) p.y = GetGroundHeightAt(p.x, p.z) + path.height;
						return p;
					};
					const float look = std::max(0.25f, std::min(2.0f, total * 0.02f));
					const glm::vec3 here = ground(PointAt(path, path.distance));
					const glm::vec3 ahead = ground(PointAt(path, path.distance + look * path.direction));
					const glm::vec3 behind = ground(PointAt(path, path.distance - look * path.direction));

					const glm::mat4 world = graph.GetWorldMatrix(entity);
					Fox::Scene::Transform transform;
					transform.position = here;
					transform.scale = glm::vec3(glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2])));
					transform.rotation = glm::quat_cast(glm::mat3(world) * glm::mat3(glm::scale(glm::mat4(1.0f), 1.0f / glm::max(transform.scale, glm::vec3(1e-6f)))));
					if (path.faceDirection) {
						glm::vec3 forward = ahead - behind;
						if (glm::dot(forward, forward) > 1e-10f) {
							forward = glm::normalize(forward);
							// Banking: by how sharply the path turns sideways at this speed
							const glm::vec3 bend = (ahead - here) - (here - behind);
							const glm::vec3 right = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), forward) + glm::vec3(1e-6f, 0.0f, 0.0f));
							const float lateral = glm::dot(bend, right) / std::max(look * look, 1e-4f) * path.speed * path.speed;
							const float target = -std::clamp(lateral * path.bank * 0.08f, -1.1f, 1.1f);
							path.roll += (target - path.roll) * (1.0f - std::exp(-dt * 4.0f));
							transform.rotation = glm::quat_cast(Facing(forward, path.roll) * FrontToPlusZ(path.forward));
						}
					}
					graph.SetWorldTransform(entity, transform);
				});
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddFlock(const glm::vec3& position) {
				const Entity entity = graph.CreateEntity("Flock leader");
				Fox::Scene::Transform transform;
				transform.position = position + glm::vec3(0.0f, 4.0f, 0.0f);
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<Flock>(entity);
				// A loop for the leader to fly, around where it was put
				Follower path;
				for (int i = 0; i < 6; i++) {
					const float angle = glm::two_pi<float>() * i / 6.0f;
					path.points.push_back(transform.position + glm::vec3(std::cos(angle) * 14.0f, (i % 2 ? 1.5f : -1.0f), std::sin(angle) * 14.0f));
				}
				graph.GetRegistry().Add<Follower>(entity, path);
				return entity;
			}

			void MainRayTracingScene::MakeBird(const glm::vec3& color, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices,
				Fox::Graphics::Vulkan::Material& material) {
				// A small stylised bird, +Z its front, about 0.5 m across the wings: a body (two pyramids back to back),
				// swept wings with a slight dihedral and a forked tail. Flat shaded (a vertex per face corner).
				auto tri = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c) {
					const glm::vec3 n = glm::normalize(glm::cross(b - a, c - a) + glm::vec3(0.0f, 1e-7f, 0.0f));
					const glm::vec3 t = glm::normalize(b - a + glm::vec3(1e-7f, 0.0f, 0.0f));
					for (const glm::vec3& p : { a, b, c }) {
						Fox::Graphics::Vulkan::Vertex v{};
						v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z; v.position[3] = 1.0f;
						v.normal[0] = n.x; v.normal[1] = n.y; v.normal[2] = n.z;
						v.uv[0] = p.x + 0.5f; v.uv[1] = p.z + 0.5f;
						v.tangent[0] = t.x; v.tangent[1] = t.y; v.tangent[2] = t.z; v.tangent[3] = 1.0f;
						indices.push_back(static_cast<uint32_t>(vertices.size()));
						vertices.push_back(v);
					}
				};
				// Thin parts (wings, tail) are single triangles facing up: the path tracer shades either side
				auto both = [&](glm::vec3 a, glm::vec3 b, glm::vec3 c) {
					if (glm::cross(b - a, c - a).y < 0.0f) std::swap(b, c);
					tri(a, b, c);
				};
				// Body: nose, tail end, and a diamond around the middle
				const glm::vec3 nose(0.0f, 0.0f, 0.2f), tailEnd(0.0f, 0.01f, -0.16f);
				const glm::vec3 top(0.0f, 0.045f, 0.02f), bottom(0.0f, -0.04f, 0.02f), left(-0.04f, 0.0f, 0.02f), right(0.04f, 0.0f, 0.02f);
				const glm::vec3 ring[4] = { top, right, bottom, left };
				for (int i = 0; i < 4; i++) {
					tri(nose, ring[i], ring[(i + 1) % 4]);
					tri(tailEnd, ring[(i + 1) % 4], ring[i]);
				}
				// Wings: swept back, tips up a little
				for (float s : { -1.0f, 1.0f }) {
					const glm::vec3 root0(s * 0.03f, 0.01f, 0.07f), root1(s * 0.03f, 0.01f, -0.05f);
					const glm::vec3 mid0(s * 0.14f, 0.03f, 0.05f), mid1(s * 0.14f, 0.03f, -0.06f);
					const glm::vec3 tip(s * 0.27f, 0.06f, -0.08f);
					both(root0, mid0, mid1); both(root0, mid1, root1); both(mid0, tip, mid1);
				}
				// Forked tail
				for (float s : { -1.0f, 1.0f }) {
					both(glm::vec3(0.0f, 0.012f, -0.12f), glm::vec3(s * 0.07f, 0.012f, -0.24f), glm::vec3(s * 0.015f, 0.012f, -0.19f));
				}
				material = Fox::Graphics::Vulkan::Material{};
				material.baseColor[0] = color.r; material.baseColor[1] = color.g; material.baseColor[2] = color.b;
				material.roughness = 0.6f;
				material.specularWeight = 0.5f;
			}

			void MainRayTracingScene::PlaceFlocks(const std::vector<Entity>& entities, std::string& problems) {
				auto& registry = graph.GetRegistry();
				for (Entity entity : entities) {
					Flock* flock = registry.TryGet<Flock>(entity);
					if (!flock) continue;
					flock->placed = true;
					flock->placedEnabled = flock->enabled;
					flock->object = SIZE_MAX;
					flock->copies = 0;
					flock->problem.clear();
					flock->positions.clear();
					flock->velocities.clear();
					flock->scales.clear();
					flock->phases.clear();
					flock->rolls.clear();
					flock->leaderKnown = false;
					flock->leaderVelocity = glm::vec3(0.0f);
					if (!flock->enabled) continue;

					const Entity leader = FlockLeader(entity, *flock);
					const glm::mat4 leaderWorld = graph.GetWorldMatrix(leader);
					const glm::vec3 centre(leaderWorld[3]);
					glm::vec3 front = glm::vec3(leaderWorld[2]);
					front = glm::dot(front, front) > 1e-8f ? glm::normalize(front) : glm::vec3(0.0f, 0.0f, 1.0f);

					// Members: in a loose cloud behind the leader, heading its way
					const int count = std::clamp(flock->count, 0, 4000);
					std::mt19937 rng(flock->seed);
					std::uniform_real_distribution<float> unit(0.0f, 1.0f), signedUnit(-1.0f, 1.0f);
					std::vector<glm::mat4> items;
					for (int i = 0; i < count; i++) {
						glm::vec3 offset(signedUnit(rng), signedUnit(rng), signedUnit(rng));
						offset *= flock->spread * 0.6f * std::cbrt(unit(rng)) / std::max(glm::length(offset), 1e-3f);
						glm::vec3 p = centre - front * flock->followDistance + offset;
						const float ground = GetGroundHeightAt(p.x, p.z);
						if (flock->mode == Flock::Mode::Ground) p.y = ground;
						else p.y = std::max(p.y, ground + flock->minHeight);
						glm::vec3 v = front * glm::mix(flock->minSpeed, flock->maxSpeed, 0.3f) + glm::vec3(signedUnit(rng), 0.3f * signedUnit(rng), signedUnit(rng)) * 0.5f;
						if (flock->mode == Flock::Mode::Ground) v.y = 0.0f;
						const float scale = glm::mix(flock->minScale, flock->maxScale, unit(rng));
						flock->positions.push_back(p);
						flock->velocities.push_back(v);
						flock->scales.push_back(scale);
						flock->phases.push_back(unit(rng) * glm::two_pi<float>());
						flock->rolls.push_back(0.0f);
						items.push_back(glm::translate(glm::mat4(1.0f), p) * glm::mat4(Facing(v, 0.0f)) * glm::scale(glm::mat4(1.0f), glm::vec3(scale)));
					}
					if (flock->drawLeader) {
						items.push_back(glm::translate(glm::mat4(1.0f), centre) * glm::mat4(Facing(front, 0.0f)) * glm::scale(glm::mat4(1.0f), glm::vec3(flock->leaderScale)));
					}
					if (items.empty()) {
						flock->problem = "no members";
						continue;
					}

					const std::string name = graph.GetName(entity);
					try {
						if (flock->model.empty()) {
							std::vector<Fox::Graphics::Vulkan::Vertex> birdVertices;
							std::vector<uint32_t> birdIndices;
							Fox::Graphics::Vulkan::Material material;
							MakeBird(flock->birdColor, birdVertices, birdIndices, material);
							flock->object = AddInstancedSurface(birdVertices, birdIndices, material, std::move(items), name);
						}
						else {
							flock->object = AddInstancedMesh(LoadModel(flock->model, false), std::move(items), name);
						}
					}
					catch (const std::exception& error) {
						flock->problem = flock->model + ": " + error.what();
						problems += std::string(problems.empty() ? "" : "; ") + name + ": " + flock->problem;
						flock->positions.clear();
						continue;
					}
					// Past the instance budget some copies are left out: fewer members then (the leader's copy is the last)
					const size_t placed = GetObjectItems(flock->object).size();
					const size_t wanted = flock->positions.size() + (flock->drawLeader ? 1 : 0);
					if (placed < wanted) {
						const size_t members = flock->drawLeader ? (placed > 0 ? placed - 1 : 0) : placed;
						flock->problem = "the instance budget is full: " + std::to_string(members) + " of " + std::to_string(flock->positions.size()) + " members";
						problems += std::string(problems.empty() ? "" : "; ") + name + ": " + flock->problem;
						flock->positions.resize(members);
						flock->velocities.resize(members);
						flock->scales.resize(members);
						flock->phases.resize(members);
						flock->rolls.resize(members);
					}
					flock->copies = static_cast<uint32_t>(flock->positions.size());
					objectEntities.resize(GetObjectCount());
					objectEntities[flock->object] = entity;
					if (!graph.IsActiveInHierarchy(entity)) {
						SetObjectVisible(flock->object, false);
					}
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::FlockLeader(Entity entity, const Flock& flock) const {
				if (flock.leader.empty()) return entity;
				for (Entity other : graph.DepthFirst()) {
					if (other != entity && graph.GetName(other) == flock.leader) return other;
				}
				return entity;
			}

			void MainRayTracingScene::UpdateFlocks(float dt) {
				auto& registry = graph.GetRegistry();
				registry.Each<Flock>([&](Entity entity, Flock& flock) {
					if (!flock.placed || flock.enabled != flock.placedEnabled) {
						structureChanged = true;
						return;
					}
					if (flock.object == SIZE_MAX || flock.object >= GetObjectCount()) return;
					const bool show = graph.IsActiveInHierarchy(entity);
					if (show != IsObjectVisible(flock.object)) SetObjectVisible(flock.object, show);
					if (!show || dt <= 0.0f || (!physicsPlaying && !flock.previewInEditor)) return;

					// The leader: where it is, and how fast it goes (measured, smoothed)
					const Entity leader = FlockLeader(entity, flock);
					const glm::mat4 leaderWorld = graph.GetWorldMatrix(leader);
					const glm::vec3 leaderPosition(leaderWorld[3]);
					const float step = std::min(dt, 0.1f);
					if (flock.leaderKnown) {
						const glm::vec3 measured = (leaderPosition - flock.leaderPrevious) / dt;
						// A jump (teleport, play starting) is not a speed
						if (glm::length(measured) < 200.0f) {
							flock.leaderVelocity += (measured - flock.leaderVelocity) * (1.0f - std::exp(-step * 6.0f));
						}
					}
					flock.leaderPrevious = leaderPosition;
					flock.leaderKnown = true;
					glm::vec3 leaderFront = glm::vec3(leaderWorld[2]);
					leaderFront = glm::dot(leaderFront, leaderFront) > 1e-8f ? glm::normalize(leaderFront) : glm::vec3(0.0f, 0.0f, 1.0f);
					const float leaderSpeed = glm::length(flock.leaderVelocity);
					const glm::vec3 heading = leaderSpeed > 0.3f ? flock.leaderVelocity / leaderSpeed : leaderFront;
					const bool ground = flock.mode == Flock::Mode::Ground;
					glm::vec3 gather = leaderPosition - heading * flock.followDistance;
					if (ground) gather.y = GetGroundHeightAt(gather.x, gather.z);

					// Neighbours: a grid of neighbourRadius cells over the members' positions
					const size_t count = flock.positions.size();
					const float radius = std::max(flock.neighbourRadius, 0.1f);
					const float cell = radius;
					auto key = [cell](const glm::vec3& p) {
						const int64_t x = static_cast<int64_t>(std::floor(p.x / cell)), y = static_cast<int64_t>(std::floor(p.y / cell)), z = static_cast<int64_t>(std::floor(p.z / cell));
						return (x * 73856093) ^ (y * 19349663) ^ (z * 83492791);
					};
					std::unordered_map<int64_t, std::vector<uint32_t>> grid;
					grid.reserve(count * 2);
					for (size_t i = 0; i < count; i++) {
						grid[key(flock.positions[i])].push_back(static_cast<uint32_t>(i));
					}
					const std::vector<glm::vec3> positions = flock.positions, velocities = flock.velocities;
					const float separationRadius = std::max(flock.separationRadius, 0.01f);
					const float maxAcceleration = std::max(flock.maxAcceleration, 0.1f);
					const float minSpeed = std::max(0.0f, std::min(flock.minSpeed, flock.maxSpeed)), maxSpeed = std::max(flock.maxSpeed, 0.1f);
					const float spread = std::max(flock.spread, 0.5f);

					Fox::Core::ParallelRanges(count, 64, [&](size_t begin, size_t end) {
						for (size_t i = begin; i < end; i++) {
							const glm::vec3 p = positions[i], v = velocities[i];
							glm::vec3 push(0.0f), headingSum(0.0f), centreSum(0.0f);
							int seen = 0;
							for (int dx = -1; dx <= 1; dx++) for (int dy = -1; dy <= 1; dy++) for (int dz = -1; dz <= 1; dz++) {
								const auto found = grid.find(key(p + glm::vec3(dx, dy, dz) * cell));
								if (found == grid.end()) continue;
								for (uint32_t j : found->second) {
									if (j == i) continue;
									const glm::vec3 d = p - positions[j];
									const float distance2 = glm::dot(d, d);
									if (distance2 > radius * radius || distance2 < 1e-10f) continue;
									const float distance = std::sqrt(distance2);
									if (distance < separationRadius) push += d / distance * (1.0f - distance / separationRadius);
									headingSum += velocities[j];
									centreSum += positions[j];
									seen++;
								}
							}
							// The leader is a neighbour too: kept clear of
							const glm::vec3 fromLeader = p - leaderPosition;
							const float leaderDistance = glm::length(fromLeader);
							if (leaderDistance < separationRadius * 1.5f && leaderDistance > 1e-5f) {
								push += fromLeader / leaderDistance * 2.0f * (1.0f - leaderDistance / (separationRadius * 1.5f));
							}
							glm::vec3 steer = push * (flock.separation * maxAcceleration);
							if (seen > 0) {
								steer += (headingSum / static_cast<float>(seen) - v) * (flock.alignment * 1.5f);
								steer += (centreSum / static_cast<float>(seen) - p) * (flock.cohesion * 1.0f);
							}
							// After the leader: at its velocity, towards the gathering place, hard back once beyond spread
							glm::vec3 toGather = gather - p;
							if (ground) toGather.y = 0.0f;
							const float gatherDistance = glm::length(toGather);
							const glm::vec3 wanted = flock.leaderVelocity + toGather * 0.6f;
							steer += (wanted - v) * (flock.follow * 0.8f);
							if (gatherDistance > spread) {
								steer += toGather / gatherDistance * ((gatherDistance - spread) * 2.0f * flock.follow);
							}
							// A little wander of its own, so a still leader is circled rather than piled onto
							const float phase = flock.phases[i];
							steer += glm::vec3(std::sin(time * 0.7f + phase * 3.1f), std::sin(time * 0.53f + phase * 1.7f) * 0.4f, std::cos(time * 0.61f + phase * 2.3f)) * 0.8f;
							if (ground) steer.y = 0.0f;
							const float steerLength = glm::length(steer);
							if (steerLength > maxAcceleration) steer *= maxAcceleration / steerLength;
							glm::vec3 nv = v + steer * step;
							glm::vec3 np = p;
							if (ground) {
								nv.y = 0.0f;
							}
							else {
								// Above the ground: lifted (harder the lower it is), never under it
								const float floor = GetGroundHeightAt(p.x, p.z) + flock.minHeight;
								if (p.y < floor) nv.y += (floor - p.y) * 10.0f * step + (nv.y < 0.0f ? -nv.y * 4.0f * step : 0.0f);
							}
							const float speed = glm::length(nv);
							if (speed > maxSpeed) nv *= maxSpeed / speed;
							else if (speed < minSpeed) nv = (speed > 1e-4f ? nv / speed : heading) * minSpeed;
							np = p + nv * step;
							if (ground) np.y = GetGroundHeightAt(np.x, np.z);
							else np.y = std::max(np.y, GetGroundHeightAt(np.x, np.z) + 0.2f);
							// Banking into the turn: by the sideways part of the steering
							const glm::vec3 right = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), nv);
							const float rightLength = glm::length(right);
							const float lateral = rightLength > 1e-5f ? glm::dot(steer, right / rightLength) : 0.0f;
							const float rollTarget = ground ? 0.0f : -std::clamp(lateral * flock.bank * 0.1f, -1.2f, 1.2f);
							flock.rolls[i] += (rollTarget - flock.rolls[i]) * (1.0f - std::exp(-step * 5.0f));
							flock.positions[i] = np;
							flock.velocities[i] = nv;
						}
					});

					// The copies: placed, turned to fly where they go, banked, beating their wings (generated birds)
					std::vector<glm::mat4>& items = EditObjectItems(flock.object);
					const bool flaps = flock.model.empty() && flock.flap > 0.0f && !ground;
					const size_t members = std::min(count, items.size());
					for (size_t i = 0; i < members; i++) {
						glm::vec3 p = flock.positions[i];
						float pitch = 0.0f;
						if (flaps) {
							const float beat = std::sin(time * 9.0f + flock.phases[i]);
							p.y += beat * 0.03f * flock.scales[i] * flock.flap;
							pitch = beat * 0.08f * flock.flap;
						}
						glm::mat3 turn = Facing(flock.velocities[i], flock.rolls[i]);
						if (pitch != 0.0f) turn = turn * glm::mat3(glm::rotate(glm::mat4(1.0f), pitch, glm::vec3(1.0f, 0.0f, 0.0f)));
						items[i] = glm::translate(glm::mat4(1.0f), p) * glm::mat4(turn) * glm::scale(glm::mat4(1.0f), glm::vec3(flock.scales[i]));
					}
					if (flock.drawLeader && items.size() > members) {
						const glm::vec3 front = leaderSpeed > 0.3f ? heading : leaderFront;
						// The leader's own bank comes with its transform when a path follower turns it; otherwise level
						glm::mat3 turn = Facing(front, 0.0f);
						if (const Follower* path = registry.TryGet<Follower>(leader); path && path->enabled && path->faceDirection) {
							turn = Facing(front, path->roll);
						}
						items[members] = glm::translate(glm::mat4(1.0f), leaderPosition) * glm::mat4(turn) * glm::scale(glm::mat4(1.0f), glm::vec3(flock.leaderScale));
					}
				});
			}
		}
	}
}
