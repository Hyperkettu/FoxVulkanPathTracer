// Destruction (DestructibleComponent), after Unreal's Chaos destruction: boxes fractured in advance into convex pieces
// (Scene/Fracture.h, its "geometry collection"), drawn as two generated objects per piece (outside and inside faces).
//
// While the game plays, pieces are held in clusters, each one rigid body (a compound of the pieces' hulls); at first
// the whole box is one cluster, static when anchored (a wall standing on the ground) or dynamic (a crate). Damage
// (a hit's momentum, an explosion, a script) strains the pieces it reaches, falling off with distance; a piece strained
// past its strength breaks off. Pieces breaking off at once that touch and share a chunk fly as one cluster, the rest
// alone. Then every cluster they left is split along its connectivity graph: parts still on an anchor stay static,
// others fall, carrying the cluster's motion where it had one. Lone pieces (debris) break no further and shrink away
// once their lifetime is up. Every body's frame is the entity's frame when play started, so pieces keep their own
// vertices: a cluster's transform is its pieces' transform.

#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Fracture.h"

#include <algorithm>
#include <cstdio>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Fox::Scene::DestructibleComponent;
				using Fox::Scene::Fracture;
				using World = Fox::Scene::PhysicsWorld;
				constexpr uint32_t NO_BODY = World::INVALID_BODY;
				constexpr float FADE_SECONDS = 1.2f;

				void SplitWorld(const glm::mat4& m, glm::vec3& position, glm::quat& rotation, glm::vec3& scale) {
					position = glm::vec3(m[3]);
					scale = glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
					const glm::mat3 r(glm::vec3(m[0]) / std::max(scale.x, 1e-8f), glm::vec3(m[1]) / std::max(scale.y, 1e-8f),
						glm::vec3(m[2]) / std::max(scale.z, 1e-8f));
					rotation = glm::normalize(glm::quat_cast(r));
				}

				Fracture::Settings SettingsOf(const DestructibleComponent& c) {
					Fracture::Settings s;
					s.size = glm::max(c.size, glm::vec3(0.01f));
					s.pieces = std::clamp(c.pieces, 1, 512);
					s.chunks = std::max(c.chunks, 0);
					s.seed = static_cast<uint32_t>(c.seed);
					s.detailCenter = c.detailCenter;
					s.detailBias = std::clamp(c.detailBias, 0.0f, 1.0f);
					return s;
				}

				bool SameSettings(const Fracture::Settings& a, const Fracture::Settings& b) {
					return a.size == b.size && a.pieces == b.pieces && a.chunks == b.chunks && a.seed == b.seed && a.detailCenter == b.detailCenter
						&& a.detailBias == b.detailBias;
				}

				std::string MaterialKey(const Fox::Scene::SurfaceMaterial& m) {
					char key[256];
					std::snprintf(key, sizeof(key), "%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f", m.color.r, m.color.g, m.color.b,
						m.roughness, m.metallic, m.transmission, m.ior, m.emission.r, m.emission.g, m.emission.b, m.emissionStrength,
						m.attenuationDistance, m.attenuationColor.r);
					return key + m.emissionMap;
				}

				// What the placed pieces were made from: their shape and looks (a change rebuilds the scene)
				std::string PlacedKey(const DestructibleComponent& c) {
					const Fracture::Settings s = SettingsOf(c);
					char key[256];
					std::snprintf(key, sizeof(key), "%d|%.4f,%.4f,%.4f|%d,%d,%u|%.3f,%.3f,%.3f,%.3f|%.3f|", c.enabled ? 1 : 0, s.size.x, s.size.y, s.size.z,
						s.pieces, s.chunks, s.seed, s.detailCenter.x, s.detailCenter.y, s.detailCenter.z, s.detailBias, c.tiling);
					return key + MaterialKey(c.outside) + "|" + c.outsideTexture + "|" + MaterialKey(c.inside) + "|" + c.insideTexture;
				}

				uint64_t UserOf(MainRayTracingScene::Entity e) { return (static_cast<uint64_t>(e.generation) << 32) | e.index; }
			}

			// --- Placing the pieces (with the rebuild) ---

			void MainRayTracingScene::PlaceDestructibles(const std::vector<Entity>& entities, std::string& problems) {
				auto& registry = graph.GetRegistry();
				for (Entity entity : entities) {
					DestructibleComponent* d = registry.TryGet<DestructibleComponent>(entity);
					if (!d) {
						continue;
					}
					d->placed = true;
					d->placedKey = PlacedKey(*d);
					d->objects.clear();
					d->problem.clear();
					d->placedMatrix = glm::mat4(0.0f); // Placed by the next sync
					d->shown = true;
					if (!d->enabled) {
						continue;
					}
					const Fracture::Settings settings = SettingsOf(*d);
					if (!d->fracture || !SameSettings(d->fracture->settings, settings)) {
						d->fracture = Fracture::Make(settings);
					}
					std::string problem;
					const Fox::Graphics::Vulkan::Material outside = MaterialWithMaps(d->outside.ToMaterial(), d->outsideTexture, problem);
					const Fox::Graphics::Vulkan::Material inside = MaterialWithMaps(d->inside.ToMaterial(), d->insideTexture, problem);
					if (!problem.empty()) {
						d->problem = problem;
						problems += std::string(problems.empty() ? "" : "; ") + graph.GetName(entity) + ": " + problem;
					}
					// Pieces of one look share its material (glowing ones each have their own: their triangles are lights)
					int sharedOutside = -1, sharedInside = -1;
					const bool shareOutside = d->outside.emissionStrength <= 0.0f, shareInside = d->inside.emissionStrength <= 0.0f;
					const glm::mat4 world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					const std::string& name = graph.GetName(entity);
					const float tiling = std::max(d->tiling, 0.001f);
					std::vector<Fox::Graphics::Vulkan::Vertex> vertices;
					std::vector<uint32_t> indices;
					for (size_t piece = 0; piece < d->fracture->pieces.size(); piece++) {
						for (int side = 0; side < 2; side++) {
							vertices.clear();
							indices.clear();
							d->fracture->Triangles(piece, side == 1, tiling, vertices, indices);
							if (indices.empty()) {
								d->objects.push_back(SIZE_MAX);
								continue;
							}
							int* shared = side == 0 ? (shareOutside ? &sharedOutside : nullptr) : (shareInside ? &sharedInside : nullptr);
							const size_t object = AddGeneratedObject(vertices, indices, side == 0 ? outside : inside, world, name, shared);
							objectEntities.resize(GetObjectCount());
							objectEntities[object] = entity;
							d->objects.push_back(object);
						}
					}
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddDestructible(const glm::vec3& position, DestructiblePreset preset) {
				DestructibleComponent d;
				const char* name = "Destructible wall";
				switch (preset) {
				case DestructiblePreset::Wall:
					d.size = glm::vec3(3.0f, 2.4f, 0.3f);
					d.pieces = 60;
					d.chunks = 12;
					break;
				case DestructiblePreset::Pillar:
					name = "Destructible pillar";
					d.size = glm::vec3(0.6f, 3.0f, 0.6f);
					d.pieces = 24;
					d.chunks = 6;
					d.strength = 300.0f;
					break;
				case DestructiblePreset::Crate:
					name = "Destructible crate";
					d.size = glm::vec3(1.0f);
					d.pieces = 16;
					d.chunks = 0;
					d.anchored = false;
					d.density = 500.0f;
					d.strength = 120.0f;
					d.outside = SurfaceMaterial{ glm::vec3(0.55f, 0.38f, 0.2f), 0.7f };
					d.inside = SurfaceMaterial{ glm::vec3(0.78f, 0.62f, 0.42f), 0.85f };
					break;
				case DestructiblePreset::GlassPane:
					name = "Destructible glass";
					d.size = glm::vec3(2.0f, 1.6f, 0.03f);
					d.pieces = 40;
					d.chunks = 0;
					d.detailBias = 0.5f;
					d.density = 2500.0f;
					d.strength = 40.0f;
					d.minImpactSpeed = 0.5f;
					d.debrisLifetime = 6.0f;
					d.outside = SurfaceMaterial{ glm::vec3(0.95f), 0.02f };
					d.outside.transmission = 1.0f;
					d.inside = d.outside;
					break;
				}
				const Entity entity = graph.CreateEntity(name);
				Fox::Scene::Transform transform;
				transform.position = position + glm::vec3(0.0f, 0.5f * d.size.y, 0.0f); // Standing on the ground
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<DestructibleComponent>(entity, d);
				structureChanged = true;
				return entity;
			}

			// --- Every frame ---

			void MainRayTracingScene::SyncDestructibles() {
				auto& registry = graph.GetRegistry();
				registry.Each<DestructibleComponent>([&](Entity entity, DestructibleComponent& d) {
					if (!d.placed || PlacedKey(d) != d.placedKey) {
						structureChanged = true; // New, or its shape or looks changed: made again with the rebuild
						return;
					}
					if (d.objects.empty()) {
						return;
					}
					const bool show = graph.IsActiveInHierarchy(entity);
					const bool showChanged = show != d.shown;
					d.shown = show;
					PlayingDestructible* playing = physicsPlaying ? FindDestructible(entity) : nullptr;
					if (playing && playing->fracture == d.fracture && d.objects.size() == 2 * d.fracture->pieces.size()) {
						// Drawn as its clusters are: those that moved (all of them after a rebuild placed them anew)
						const bool all = playing->placedRebuild != rebuildCount || showChanged;
						playing->placedRebuild = rebuildCount;
						for (DestructionCluster& cluster : playing->clusters) {
							if (!all && !cluster.moved) {
								continue;
							}
							cluster.moved = false;
							Fox::Scene::Transform transform;
							transform.position = cluster.position;
							transform.rotation = cluster.rotation;
							transform.scale = playing->scale;
							for (int piece : cluster.pieces) {
								Fox::Scene::Transform pieceTransform = transform;
								const bool visible = show && !cluster.gone;
								if (cluster.fade > 0.0f) {
									// Shrinking about its own centre
									const float keep = std::max(0.0f, 1.0f - cluster.fade);
									const glm::vec3 center = playing->fracture->pieces[piece].centroid * playing->scale;
									pieceTransform.scale = playing->scale * keep;
									pieceTransform.position = cluster.position + cluster.rotation * (center * (1.0f - keep));
								}
								for (int side = 0; side < 2; side++) {
									const size_t object = d.objects[2 * piece + side];
									if (object == SIZE_MAX || object >= GetObjectCount()) continue;
									SetObjectTransform(object, pieceTransform);
									// Inner faces: only once it has broken (unseen in a whole box, but glass would show them as cracks)
									const bool seen = visible && (side == 0 || !playing->intact);
									if (IsObjectVisible(object) != seen) SetObjectVisible(object, seen);
								}
							}
						}
						objectsChanged = true;
						return;
					}
					// Whole, where its entity is
					const glm::mat4& world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					if (world == d.placedMatrix && !showChanged) {
						return;
					}
					d.placedMatrix = world;
					const Fox::Scene::Transform transform = graph.GetWorldTransform(entity);
					for (size_t i = 0; i < d.objects.size(); i++) {
						const size_t object = d.objects[i];
						if (object == SIZE_MAX || object >= GetObjectCount()) continue;
						SetObjectTransform(object, transform);
						const bool seen = show && i % 2 == 0; // Whole: its outside only
						if (IsObjectVisible(object) != seen) SetObjectVisible(object, seen);
					}
					objectsChanged = true;
				});
			}

			// --- Playing ---

			MainRayTracingScene::PlayingDestructible* MainRayTracingScene::FindDestructible(Entity entity) {
				for (PlayingDestructible& d : destructibles) {
					if (d.entity == entity) return &d;
				}
				return nullptr;
			}

			const MainRayTracingScene::PlayingDestructible* MainRayTracingScene::FindDestructible(Entity entity) const {
				for (const PlayingDestructible& d : destructibles) {
					if (d.entity == entity) return &d;
				}
				return nullptr;
			}

			uint32_t MainRayTracingScene::AddClusterBody(size_t index, DestructionCluster& cluster, const glm::vec3& position, const glm::quat& rotation) {
				PlayingDestructible& playing = destructibles[index];
				const DestructibleComponent& component = graph.GetRegistry().Get<DestructibleComponent>(playing.entity);
				World::BodyDesc desc;
				desc.motion = cluster.fixed ? World::Motion::Static : World::Motion::Dynamic;
				desc.shape = World::ShapeType::Compound;
				desc.cacheKey = playing.shapeKey;
				for (int piece : cluster.pieces) {
					std::vector<glm::vec3> points = playing.fracture->pieces[piece].points;
					for (glm::vec3& p : points) p *= playing.scale;
					desc.parts.push_back(std::move(points));
					desc.partIds.push_back(piece);
				}
				desc.position = position;
				desc.rotation = rotation;
				desc.density = std::max(component.density, 1.0f);
				desc.friction = component.friction;
				desc.restitution = component.restitution;
				desc.layer = std::clamp(component.layer, 0, World::LAYER_COUNT - 1);
				desc.linearDamping = 0.1f;
				desc.angularDamping = 0.2f;
				desc.continuous = cluster.single; // Small fast debris does not pass through things
				desc.user = UserOf(playing.entity);
				std::string error;
				cluster.body = physics->AddBody(desc, error);
				cluster.position = cluster.previousPosition = position;
				cluster.rotation = cluster.previousRotation = rotation;
				cluster.hasStates = true;
				cluster.moved = true;
				if (cluster.body == NO_BODY) {
					std::cout << "Destruction: no body for a cluster of " << graph.GetName(playing.entity) << " (" << error << ")\n";
				}
				return cluster.body;
			}

			bool MainRayTracingScene::StartDestructible(Entity entity, DestructibleComponent& component) {
				if (!component.fracture || component.objects.size() != 2 * component.fracture->pieces.size()) {
					return false;
				}
				PlayingDestructible playing;
				playing.entity = entity;
				playing.fracture = component.fracture;
				glm::vec3 position;
				glm::quat rotation;
				SplitWorld(graph.GetWorldMatrix(entity), position, rotation, playing.scale);
				char key[96];
				std::snprintf(key, sizeof(key), "|%.4f,%.4f,%.4f", playing.scale.x, playing.scale.y, playing.scale.z);
				playing.shapeKey = "fracture|" + PlacedKey(component) + key;
				const size_t count = playing.fracture->pieces.size();
				playing.damage.assign(count, 0.0f);
				playing.clusterOf.assign(count, 0);
				playing.released.assign(count, 0);
				DestructionCluster whole;
				whole.fixed = component.anchored;
				for (size_t i = 0; i < count; i++) whole.pieces.push_back(static_cast<int>(i));
				whole.single = count == 1;
				playing.clusters.push_back(std::move(whole));
				destructibles.push_back(std::move(playing));
				const size_t index = destructibles.size() - 1;
				DestructionCluster& cluster = destructibles[index].clusters[0];
				if (AddClusterBody(index, cluster, position, rotation) == NO_BODY) {
					destructibles.pop_back();
					return false;
				}
				destructionBodies[cluster.body] = { index, 0 };
				destructibles[index].placedRebuild = rebuildCount - 1; // Every piece placed by the next sync
				return true;
			}

			void MainRayTracingScene::RemoveDestructible(size_t index) {
				for (DestructionCluster& cluster : destructibles[index].clusters) {
					if (cluster.body != NO_BODY) {
						physics->RemoveBody(cluster.body);
					}
				}
				destructibles.erase(destructibles.begin() + index);
				// The body index: positions moved
				destructionBodies.clear();
				for (size_t d = 0; d < destructibles.size(); d++) {
					for (size_t c = 0; c < destructibles[d].clusters.size(); c++) {
						if (destructibles[d].clusters[c].body != NO_BODY) {
							destructionBodies[destructibles[d].clusters[c].body] = { d, c };
						}
					}
				}
			}

			void MainRayTracingScene::UpdateDestructionMembers() {
				auto& registry = graph.GetRegistry();
				// Gone, switched off or made anew: out of the play (whole again when it comes back)
				for (size_t i = destructibles.size(); i-- > 0;) {
					const PlayingDestructible& playing = destructibles[i];
					const DestructibleComponent* component = graph.IsValid(playing.entity) ? registry.TryGet<DestructibleComponent>(playing.entity) : nullptr;
					if (!component || !component->enabled || component->fracture != playing.fracture || !graph.IsActiveInHierarchy(playing.entity)) {
						const Entity entity = playing.entity;
						RemoveDestructible(i);
						if (DestructibleComponent* left = graph.IsValid(entity) ? registry.TryGet<DestructibleComponent>(entity) : nullptr) {
							left->placedMatrix = glm::mat4(0.0f); // Whole again where it stands
						}
					}
				}
				// New ones (placed: their pieces exist) join
				registry.Each<DestructibleComponent>([&](Entity entity, DestructibleComponent& component) {
					if (component.enabled && component.placed && !component.objects.empty() && graph.IsActiveInHierarchy(entity) && !FindDestructible(entity)
						&& component.placedKey == PlacedKey(component)) {
						StartDestructible(entity, component);
					}
				});
			}

			void MainRayTracingScene::DestructionBeforeStep() {
				for (PlayingDestructible& playing : destructibles) {
					for (DestructionCluster& cluster : playing.clusters) {
						if (!cluster.fixed && !cluster.gone && cluster.body != NO_BODY) {
							physics->GetTransform(cluster.body, cluster.previousPosition, cluster.previousRotation);
						}
					}
				}
			}

			void MainRayTracingScene::UpdateDestruction(float dt) {
				const float between = physics->Interpolation();
				for (size_t index = 0; index < destructibles.size(); index++) {
					PlayingDestructible& playing = destructibles[index];
					const DestructibleComponent* component = graph.GetRegistry().TryGet<DestructibleComponent>(playing.entity);
					const float lifetime = component ? component->debrisLifetime : 0.0f;
					for (DestructionCluster& cluster : playing.clusters) {
						if (cluster.gone) {
							continue;
						}
						if (!cluster.fixed && cluster.body != NO_BODY) {
							glm::vec3 position;
							glm::quat rotation;
							physics->GetTransform(cluster.body, position, rotation);
							if (!cluster.hasStates) {
								cluster.previousPosition = position;
								cluster.previousRotation = rotation;
								cluster.hasStates = true;
							}
							cluster.position = glm::mix(cluster.previousPosition, position, between);
							cluster.rotation = glm::slerp(cluster.previousRotation, rotation, between);
							cluster.moved = true;
							// Fallen out of the world
							if (position.y < -200.0f) {
								physics->RemoveBody(cluster.body);
								destructionBodies.erase(cluster.body);
								cluster.body = NO_BODY;
								cluster.gone = true;
								continue;
							}
						}
						// Debris past its lifetime: shrinks away, then is gone
						if (cluster.single && !cluster.fixed) {
							cluster.age += dt;
							if (lifetime > 0.0f && cluster.age > lifetime) {
								cluster.fade = std::min(1.0f, cluster.fade + dt / FADE_SECONDS);
								cluster.moved = true;
								if (cluster.fade >= 1.0f) {
									if (cluster.body != NO_BODY) {
										physics->RemoveBody(cluster.body);
										destructionBodies.erase(cluster.body);
										cluster.body = NO_BODY;
									}
									cluster.gone = true;
									for (int piece : cluster.pieces) playing.clusterOf[piece] = -1;
									playing.CountBroken();
								}
							}
						}
					}
					// Whole and moving: its entity goes with it (scripts and the camera see where it is)
					if (playing.intact && !playing.clusters.empty() && !playing.clusters[0].fixed && playing.clusters[0].body != NO_BODY) {
						Fox::Scene::Transform world;
						world.position = playing.clusters[0].position;
						world.rotation = playing.clusters[0].rotation;
						world.scale = playing.scale;
						graph.SetWorldTransform(playing.entity, world);
					}
				}
			}

			int MainRayTracingScene::DamagePieces(size_t index, const glm::vec3& point, float amount, float radius) {
				PlayingDestructible& playing = destructibles[index];
				const DestructibleComponent* component = graph.GetRegistry().TryGet<DestructibleComponent>(playing.entity);
				if (!component || amount <= 0.0f) {
					return 0;
				}
				const float strength = std::max(component->strength, 0.001f);
				const float widest = std::max({ playing.scale.x, playing.scale.y, playing.scale.z });
				radius = std::max(radius, 0.01f);
				std::vector<int> broken;
				for (size_t c = 0; c < playing.clusters.size(); c++) {
					const DestructionCluster& cluster = playing.clusters[c];
					if (cluster.gone || cluster.single || cluster.body == NO_BODY) {
						continue; // Debris breaks no further
					}
					glm::vec3 position;
					glm::quat rotation;
					physics->GetTransform(cluster.body, position, rotation);
					for (int piece : cluster.pieces) {
						const Fracture::Piece& p = playing.fracture->pieces[piece];
						const glm::vec3 center = position + rotation * (p.centroid * playing.scale);
						// From the point to the piece (its near side, roughly): the piece hit takes it all
						const float distance = std::max(0.0f, glm::distance(point, center) - 0.6f * p.radius * widest);
						if (distance >= radius) continue;
						const float falloff = 1.0f - distance / radius;
						playing.damage[piece] += amount * falloff * falloff;
						if (playing.damage[piece] >= strength) broken.push_back(piece);
					}
				}
				if (!broken.empty()) {
					ReleasePieces(index, broken, point);
				}
				return static_cast<int>(broken.size());
			}

			void MainRayTracingScene::ReleasePieces(size_t index, const std::vector<int>& released, const glm::vec3& point) {
				const DestructibleComponent* component = graph.GetRegistry().TryGet<DestructibleComponent>(destructibles[index].entity);
				const float breakSpeed = component ? component->breakSpeed : 1.5f;
				std::vector<char> isReleased(destructibles[index].fracture->pieces.size(), 0);
				for (int piece : released) isReleased[piece] = 1;
				std::uniform_real_distribution<float> unit(-1.0f, 1.0f);

				// The clusters losing pieces
				std::vector<int> affected;
				for (int piece : released) {
					const int c = destructibles[index].clusterOf[piece];
					if (c >= 0 && std::find(affected.begin(), affected.end(), c) == affected.end()) affected.push_back(c);
				}
				int brokenNow = 0;
				for (int c : affected) {
					PlayingDestructible& playing = destructibles[index];
					DestructionCluster old = playing.clusters[c];
					if (old.body == NO_BODY || old.gone) continue;
					// How it moved: the parts carry its motion with them
					glm::vec3 position, linear(0.0f), angular(0.0f), centerOfMass;
					glm::quat rotation;
					physics->GetTransform(old.body, position, rotation);
					centerOfMass = physics->GetCenterOfMass(old.body);
					if (!old.fixed) {
						linear = physics->GetLinearVelocity(old.body);
						angular = physics->GetAngularVelocity(old.body);
					}
					physics->RemoveBody(old.body);
					destructionBodies.erase(old.body);
					playing.clusters[c].body = NO_BODY;
					playing.clusters[c].gone = true;

					// Groups: what is left, split where it no longer connects; what broke off, by chunk where it connects
					std::vector<char> inCluster(playing.fracture->pieces.size(), 0);
					for (int piece : old.pieces) inCluster[piece] = 1;
					std::vector<char> visited(playing.fracture->pieces.size(), 0);
					struct Group {
						std::vector<int> pieces;
						bool broke = false;
					};
					std::vector<Group> groups;
					for (int start : old.pieces) {
						if (visited[start]) continue;
						Group group;
						group.broke = isReleased[start] != 0;
						const int chunk = playing.fracture->pieces[start].chunk;
						std::vector<int> stack{ start };
						visited[start] = 1;
						while (!stack.empty()) {
							const int piece = stack.back();
							stack.pop_back();
							group.pieces.push_back(piece);
							for (int next : playing.fracture->pieces[piece].neighbors) {
								if (visited[next] || !inCluster[next] || (isReleased[next] != 0) != group.broke) continue;
								if (group.broke && playing.fracture->pieces[next].chunk != chunk) continue;
								visited[next] = 1;
								stack.push_back(next);
							}
						}
						groups.push_back(std::move(group));
					}

					for (Group& group : groups) {
						DestructionCluster cluster;
						cluster.pieces = std::move(group.pieces);
						cluster.single = cluster.pieces.size() == 1;
						bool anchored = false;
						for (int piece : cluster.pieces) anchored = anchored || playing.fracture->pieces[piece].anchor;
						cluster.fixed = old.fixed && anchored && !group.broke;
						if (group.broke) brokenNow += static_cast<int>(cluster.pieces.size());
						const size_t clusterIndex = playing.clusters.size();
						for (int piece : cluster.pieces) {
							playing.clusterOf[piece] = static_cast<int>(clusterIndex);
							if (group.broke) {
								playing.damage[piece] = 0.0f;
								playing.released[piece] = 1;
							}
						}
						playing.clusters.push_back(std::move(cluster));
						DestructionCluster& added = playing.clusters.back();
						if (AddClusterBody(index, added, position, rotation) == NO_BODY) {
							added.gone = true;
							for (int piece : added.pieces) playing.clusterOf[piece] = -1;
							continue;
						}
						destructionBodies[added.body] = { index, clusterIndex };
						if (added.fixed) continue;
						// Its motion: the old cluster's at its centre, and broken pieces fly from the damage
						const glm::vec3 center = physics->GetCenterOfMass(added.body);
						glm::vec3 velocity = linear + glm::cross(angular, center - centerOfMass);
						glm::vec3 spin = angular;
						if (group.broke) {
							glm::vec3 away = center - point;
							const float distance = glm::length(away);
							away = distance > 1e-4f ? away / distance : glm::vec3(0.0f, 1.0f, 0.0f);
							const float push = breakSpeed * (0.6f + 0.4f * unit(destructionRandom)) / (1.0f + distance);
							velocity += away * push + glm::vec3(unit(destructionRandom), 0.5f + 0.5f * unit(destructionRandom), unit(destructionRandom)) * (0.25f * breakSpeed);
							spin += glm::vec3(unit(destructionRandom), unit(destructionRandom), unit(destructionRandom)) * (2.0f * breakSpeed);
						}
						physics->SetVelocity(added.body, velocity, spin);
					}
				}
				PlayingDestructible& playing = destructibles[index];
				playing.CountBroken();
				if (playing.intact) {
					playing.placedRebuild = rebuildCount - 1; // Every piece again: inner faces show from now on
				}
				playing.intact = false;
				if (brokenNow > 0) {
					breakEvents.push_back({ playing.entity, point, brokenNow });
				}
			}

			void MainRayTracingScene::DestructionContacts(const std::vector<World::ContactEvent>& events) {
				if (destructibles.empty()) {
					return;
				}
				// Hits hard enough to strain: collected first (damage removes and adds bodies)
				struct Hit {
					size_t index;
					glm::vec3 point;
					float amount, radius;
				};
				std::vector<Hit> hits;
				for (const World::ContactEvent& event : events) {
					if (!event.begin || event.trigger) {
						continue;
					}
					for (int side = 0; side < 2; side++) {
						const uint32_t self = side == 0 ? event.bodyA : event.bodyB;
						const uint32_t other = side == 0 ? event.bodyB : event.bodyA;
						auto found = destructionBodies.find(self);
						if (found == destructionBodies.end()) continue;
						const auto [index, clusterIndex] = found->second;
						const DestructionCluster& cluster = destructibles[index].clusters[clusterIndex];
						if (cluster.single) continue;
						const DestructibleComponent* component = graph.GetRegistry().TryGet<DestructibleComponent>(destructibles[index].entity);
						if (!component || event.speed <= component->minImpactSpeed) continue;
						// The momentum of the hit: the other body's mass, or its own when it lands on something that does not move
						const float otherMass = other != NO_BODY ? physics->GetBodyInfo(other).mass : 0.0f;
						const float selfMass = cluster.fixed ? 0.0f : physics->GetBodyInfo(self).mass;
						const float mass = otherMass > 0.0f ? (selfMass > 0.0f ? std::min(otherMass, selfMass) : otherMass) : selfMass;
						const float amount = component->impactDamage * mass * (event.speed - component->minImpactSpeed);
						if (amount > 0.0f) hits.push_back({ index, event.point, amount, component->damageRadius });
					}
				}
				for (const Hit& hit : hits) {
					if (hit.index < destructibles.size()) {
						DamagePieces(hit.index, hit.point, hit.amount, hit.radius);
					}
				}
			}

			void MainRayTracingScene::StopDestruction() {
				if (physics) {
					for (PlayingDestructible& playing : destructibles) {
						for (DestructionCluster& cluster : playing.clusters) {
							if (cluster.body != NO_BODY) physics->RemoveBody(cluster.body);
						}
					}
				}
				destructibles.clear();
				destructionBodies.clear();
				breakEvents.clear();
				// Whole again where they stand (the next sync places every piece)
				graph.GetRegistry().Each<DestructibleComponent>([](Entity, DestructibleComponent& d) { d.placedMatrix = glm::mat4(0.0f); });
			}

			// --- What scripts and the editor call ---

			int MainRayTracingScene::DamageDestructible(Entity entity, const glm::vec3& point, float amount, float radius) {
				for (size_t i = 0; i < destructibles.size(); i++) {
					if (destructibles[i].entity == entity) return DamagePieces(i, point, amount, radius);
				}
				return 0;
			}

			int MainRayTracingScene::Explode(const glm::vec3& point, float radius, float damage, float speed) {
				if (!physicsPlaying || !physics) {
					return 0;
				}
				radius = std::max(radius, 0.01f);
				int broken = 0;
				for (size_t i = 0; i < destructibles.size(); i++) {
					broken += DamagePieces(i, point, damage, radius);
				}
				// Everything that moves within reach is thrown away from it
				World::QueryShape sphere;
				sphere.radius = radius;
				std::vector<World::RayHit> bodies;
				World::QueryFilter filter;
				physics->Overlap(sphere, point, glm::quat(1.0f, 0.0f, 0.0f, 0.0f), filter, bodies);
				for (const World::RayHit& hit : bodies) {
					const World::BodyInfo info = physics->GetBodyInfo(hit.body);
					if (info.mass <= 0.0f) continue;
					const glm::vec3 center = physics->GetCenterOfMass(hit.body);
					glm::vec3 away = center - point;
					const float distance = glm::length(away);
					away = distance > 1e-4f ? away / distance : glm::vec3(0.0f, 1.0f, 0.0f);
					const float falloff = std::max(0.0f, 1.0f - distance / radius);
					const glm::vec3 push = (away + glm::vec3(0.0f, 0.3f, 0.0f)) * (speed * falloff);
					physics->AddImpulse(hit.body, push * info.mass, glm::vec3(0.0f));
				}
				return broken;
			}

			int MainRayTracingScene::BreakDestructible(Entity entity) {
				for (size_t i = 0; i < destructibles.size(); i++) {
					if (destructibles[i].entity != entity) continue;
					std::vector<int> pieces;
					glm::vec3 center(0.0f);
					for (const DestructionCluster& cluster : destructibles[i].clusters) {
						if (cluster.gone || cluster.single || cluster.body == NO_BODY) continue;
						pieces.insert(pieces.end(), cluster.pieces.begin(), cluster.pieces.end());
					}
					if (pieces.empty()) return 0;
					const glm::mat4 world = graph.GetWorldMatrix(entity);
					center = glm::vec3(world[3]) - glm::vec3(0.0f, 0.5f, 0.0f); // Flying up and out from its middle
					const int before = destructibles[i].broken;
					ReleasePieces(i, pieces, center);
					return destructibles[i].broken - before;
				}
				return 0;
			}

			bool MainRayTracingScene::RepairDestructible(Entity entity) {
				for (size_t i = 0; i < destructibles.size(); i++) {
					if (destructibles[i].entity != entity) continue;
					RemoveDestructible(i);
					DestructibleComponent* component = graph.GetRegistry().TryGet<DestructibleComponent>(entity);
					if (!component) return false;
					component->placedMatrix = glm::mat4(0.0f);
					return StartDestructible(entity, *component);
				}
				return false;
			}

			bool MainRayTracingScene::GetDestructibleState(Entity entity, DestructibleState& state) const {
				const DestructibleComponent* component = graph.IsValid(entity) ? graph.GetRegistry().TryGet<DestructibleComponent>(entity) : nullptr;
				if (!component) {
					return false;
				}
				state = DestructibleState{};
				state.pieces = component->fracture ? static_cast<int>(component->fracture->pieces.size()) : std::clamp(component->pieces, 1, 512);
				if (const PlayingDestructible* playing = FindDestructible(entity)) {
					state.broken = playing->broken;
					state.intact = playing->intact;
					for (const DestructionCluster& cluster : playing->clusters) {
						state.clusters += cluster.gone ? 0 : 1;
					}
				}
				else {
					state.clusters = 1;
				}
				return true;
			}

			void MainRayTracingScene::DispatchBreaks() {
				if (breakEvents.empty()) {
					return;
				}
				std::vector<BreakEvent> events;
				events.swap(breakEvents);
				Fox::Scripting::ScriptHost* host = GetScripts();
				if (!host) {
					return;
				}
				for (const BreakEvent& event : events) {
					const Fox::Scene::ScriptComponent* scripts = graph.IsValid(event.entity) ? graph.GetRegistry().TryGet<Fox::Scene::ScriptComponent>(event.entity) : nullptr;
					if (!scripts || !scripts->enabled || scripts->scripts.empty()) continue;
					const float data[7] = { event.point.x, event.point.y, event.point.z, static_cast<float>(event.pieces), 0.0f, 0.0f, 0.0f };
					const uint64_t id = (static_cast<uint64_t>(event.entity.generation) << 32) | (static_cast<uint64_t>(event.entity.index) + 1);
					host->Contact(id, static_cast<int32_t>(Fox::Scripting::ContactKind::Break), 0, data);
				}
			}
		}
	}
}
