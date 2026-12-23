// C# scripts: the engine's functions they call (the NativeApi of Scripting/ScriptApi.h), and running them while the
// game plays (ScriptComponent).

#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

#include <algorithm>
#include <set>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			using Entity = MainRayTracingScene::Entity;
			using Fox::Scripting::ComponentType;
			using Fox::Scripting::Property;

			// The functions scripts call. Static: they are C function pointers; the scene is the one running scripts.
			struct ScriptBindings {
				static inline MainRayTracingScene* scene = nullptr;

				static uint64_t Id(Entity entity) {
					return scene->ScriptId(entity);
				}
				static Entity From(uint64_t id) {
					return scene ? scene->FromScriptId(id) : Entity{};
				}
				static SceneGraph& Graph() { return scene->graph; }
				// The entity, if it still exists
				static bool Valid(uint64_t id, Entity& entity) {
					entity = From(id);
					return scene && !entity.IsNull() && Graph().IsValid(entity);
				}

				static void Log(int32_t level, const char* message) {
					static const char* prefixes[] = { "", "Warning: ", "Error: " };
					std::cout << prefixes[std::clamp(level, 0, 2)] << (message ? message : "") << std::endl;
				}

				static uint64_t FindEntity(const char* name) {
					if (!name) return 0;
					for (Entity entity : Graph().DepthFirst()) {
						if (Graph().GetName(entity) == name) return Id(entity);
					}
					return 0;
				}
				static int32_t IsValid(uint64_t id) { Entity e; return Valid(id, e) ? 1 : 0; }
				static int32_t GetName(uint64_t id, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e)) return 0;
					const std::string& name = Graph().GetName(e);
					if (buffer && capacity > 0) {
						const size_t n = std::min(name.size(), static_cast<size_t>(capacity - 1));
						std::memcpy(buffer, name.data(), n);
						buffer[n] = 0;
					}
					return static_cast<int32_t>(name.size());
				}
				static void SetName(uint64_t id, const char* name) { Entity e; if (Valid(id, e) && name) Graph().SetName(e, name); }
				static int32_t GetActive(uint64_t id) { Entity e; return Valid(id, e) && Graph().IsActive(e) ? 1 : 0; }
				static void SetActive(uint64_t id, int32_t active) { Entity e; if (Valid(id, e)) Graph().SetActive(e, active != 0); }
				static uint64_t GetParent(uint64_t id) { Entity e; return Valid(id, e) ? Id(Graph().GetParent(e)) : 0; }
				static void SetParent(uint64_t id, uint64_t parent) {
					Entity e, p;
					if (Valid(id, e)) Graph().SetParent(e, Valid(parent, p) ? p : Entity{}, true);
				}
				static int32_t GetChildren(uint64_t id, uint64_t* children, int32_t capacity) {
					Entity e;
					if (!Valid(id, e)) return 0;
					const auto& list = Graph().GetChildren(e);
					for (int32_t i = 0; children && i < capacity && i < static_cast<int32_t>(list.size()); i++) children[i] = Id(list[i]);
					return static_cast<int32_t>(list.size());
				}

				static void GetTransform(uint64_t id, int32_t world, float* t) {
					Entity e;
					Transform transform;
					if (Valid(id, e)) transform = world ? Graph().GetWorldTransform(e) : Graph().GetLocalTransform(e);
					const float values[10] = { transform.position.x, transform.position.y, transform.position.z,
						transform.rotation.x, transform.rotation.y, transform.rotation.z, transform.rotation.w,
						transform.scale.x, transform.scale.y, transform.scale.z };
					std::memcpy(t, values, sizeof(values));
				}
				static void SetTransform(uint64_t id, int32_t world, const float* t) {
					Entity e;
					if (!Valid(id, e) || !Graph().HasTransform(e)) return;
					Transform transform;
					transform.position = glm::vec3(t[0], t[1], t[2]);
					transform.rotation = glm::quat(t[6], t[3], t[4], t[5]);
					if (glm::dot(transform.rotation, transform.rotation) < 1e-12f) transform.rotation = glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
					transform.rotation = glm::normalize(transform.rotation);
					transform.scale = glm::vec3(t[7], t[8], t[9]);
					if (world) Graph().SetWorldTransform(e, transform);
					else Graph().SetLocalTransform(e, transform);
				}

				static uint64_t CreateEntity(const char* name, uint64_t parent) {
					Entity p;
					return Id(Graph().CreateEntity(name ? name : "Entity", Valid(parent, p) ? p : Entity{}));
				}
				static uint64_t Spawn(const char* what, const float* position) {
					if (!scene || !what) return 0;
					std::string kind(what);
					std::string lower = kind;
					std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					const glm::vec3 p(position[0], position[1], position[2]);
					if (lower == "ball") return Id(scene->AddPhysicsBall(p));
					if (lower == "box") return Id(scene->AddPhysicsCrate(p));
					if (lower == "sphere") return Id(scene->AddSphereObject(p, 0.5f, SurfaceMaterial{ glm::vec3(0.8f), 0.4f }));
					if (lower == "cube" || lower == "cuboid") return Id(scene->AddShapeObject(MeshComponent::Type::Cube, p, SurfaceMaterial{ glm::vec3(0.8f), 0.4f }));
					if (lower == "plane") return Id(scene->AddShapeObject(MeshComponent::Type::Plane, p, SurfaceMaterial{ glm::vec3(0.8f), 0.4f }));
					if (lower == "cylinder") return Id(scene->AddShapeObject(MeshComponent::Type::Cylinder, p, SurfaceMaterial{ glm::vec3(0.8f), 0.4f }));
					if (lower == "cone") return Id(scene->AddShapeObject(MeshComponent::Type::Cone, p, SurfaceMaterial{ glm::vec3(0.8f), 0.4f }));
					if (lower == "smoke") return Id(scene->AddSmoke(p));
					if (lower == "glowing smoke") return Id(scene->AddSmoke(p, true));
					if (lower == "agent") return Id(scene->AddNavAgent(p));
					if (lower == "empty") return Id(scene->CreateEmpty("Entity"));
					using Preset = MainRayTracingScene::DestructiblePreset;
					if (lower == "destructible wall") return Id(scene->AddDestructible(p, Preset::Wall));
					if (lower == "destructible pillar") return Id(scene->AddDestructible(p, Preset::Pillar));
					if (lower == "destructible crate") return Id(scene->AddDestructible(p, Preset::Crate));
					if (lower == "glass pane") return Id(scene->AddDestructible(p, Preset::GlassPane));
					if (Fox::Core::Project::Exists(kind)) return Id(scene->AddModel(kind, false, p));
					std::cout << "Scripts: Spawn(\"" << kind << "\"): not a kind of thing (ball, box, sphere, smoke, glowing smoke, agent, empty, destructible wall / pillar / crate, glass pane) or a model file\n";
					return 0;
				}
				static uint64_t Duplicate(uint64_t id) { Entity e; return Valid(id, e) ? Id(scene->DuplicateEntity(e)) : 0; }
				static void Destroy(uint64_t id) { Entity e; if (Valid(id, e)) scene->DestroyEntity(e); }

				static int32_t HasComponent(uint64_t id, int32_t type) {
					Entity e;
					if (!Valid(id, e)) return 0;
					auto& r = Graph().GetRegistry();
					switch (static_cast<ComponentType>(type)) {
					case ComponentType::Mesh: return r.Has<MeshComponent>(e);
					case ComponentType::Light: return r.Has<LightComponent>(e);
					case ComponentType::Physics: return r.Has<PhysicsComponent>(e);
					case ComponentType::NavAgent: return r.Has<NavAgentComponent>(e);
					case ComponentType::Volume: return r.Has<VolumeComponent>(e);
					case ComponentType::Camera: return r.Has<CameraComponent>(e);
					case ComponentType::Script: return r.Has<ScriptComponent>(e);
					case ComponentType::Water: return r.Has<WaterComponent>(e);
					case ComponentType::Sound: return r.Has<SoundComponent>(e);
					case ComponentType::Destructible: return r.Has<Fox::Scene::DestructibleComponent>(e);
					case ComponentType::Animator: return r.Has<Fox::Scene::AnimatorComponent>(e);
					case ComponentType::IK: return r.Has<Fox::Scene::IKComponent>(e);
					case ComponentType::Morph: return r.Has<Fox::Scene::MorphComponent>(e);
					case ComponentType::Face: return r.Has<Fox::Scene::FaceComponent>(e);
					}
					return 0;
				}
				static int32_t AddComponent(uint64_t id, int32_t type) {
					Entity e;
					if (!Valid(id, e) || HasComponent(id, type)) return 0;
					auto& r = Graph().GetRegistry();
					switch (static_cast<ComponentType>(type)) {
					case ComponentType::Mesh: scene->AddMeshComponent(e, MeshComponent::Type::Sphere); return 1;
					case ComponentType::Light: scene->AddLightComponent(e, LightComponent::Type::Point); return 1;
					case ComponentType::Physics: r.Add<PhysicsComponent>(e); return 1; // Its body joins next frame
					case ComponentType::NavAgent: r.Add<NavAgentComponent>(e); return 1;
					case ComponentType::Volume: r.Add<VolumeComponent>(e); return 1;
					case ComponentType::Camera: r.Add<CameraComponent>(e); return 1;
					case ComponentType::Script: r.Add<ScriptComponent>(e); return 1;
					case ComponentType::Water: r.Add<WaterComponent>(e); scene->MarkStructureChanged(); return 1;
					case ComponentType::Sound: r.Add<SoundComponent>(e).playOnStart = false; return 1;
					case ComponentType::Destructible: r.Add<Fox::Scene::DestructibleComponent>(e); scene->MarkStructureChanged(); return 1;
					case ComponentType::Animator: r.Add<Fox::Scene::AnimatorComponent>(e).playOnStart = false; return 1;
					case ComponentType::IK: r.Add<Fox::Scene::IKComponent>(e); return 1;
					case ComponentType::Morph: r.Add<Fox::Scene::MorphComponent>(e); return 1;
					case ComponentType::Face: scene->EnsureFace(e); return 1;
					}
					return 0;
				}
				static void RemoveComponent(uint64_t id, int32_t type) {
					Entity e;
					if (!Valid(id, e)) return;
					auto& r = Graph().GetRegistry();
					switch (static_cast<ComponentType>(type)) {
					case ComponentType::Mesh: scene->RemoveMeshComponent(e); break;
					case ComponentType::Light: scene->RemoveLightComponent(e); break;
					case ComponentType::Physics: r.Remove<PhysicsComponent>(e); break; // Its body leaves next frame
					case ComponentType::NavAgent: r.Remove<NavAgentComponent>(e); break;
					case ComponentType::Volume: r.Remove<VolumeComponent>(e); break;
					case ComponentType::Camera: r.Remove<CameraComponent>(e); break;
					case ComponentType::Script: r.Remove<ScriptComponent>(e); break; // Its scripts stop next frame
					case ComponentType::Sound: scene->StopEntitySound(e); r.Remove<SoundComponent>(e); break;
					case ComponentType::Destructible:
						if (auto* d = r.TryGet<Fox::Scene::DestructibleComponent>(e)) {
							for (size_t object : d->objects) {
								if (object < scene->GetObjectCount()) scene->SetObjectVisible(object, false); // Until the rebuild takes them out
							}
							r.Remove<Fox::Scene::DestructibleComponent>(e);
							scene->MarkStructureChanged();
						}
						break;
					case ComponentType::Animator: r.Remove<Fox::Scene::AnimatorComponent>(e); break; // Its model goes back to its rest pose
					case ComponentType::IK: r.Remove<Fox::Scene::IKComponent>(e); break;
					case ComponentType::Morph: r.Remove<Fox::Scene::MorphComponent>(e); break;
					case ComponentType::Face: r.Remove<Fox::Scene::FaceComponent>(e); break;
					case ComponentType::Water:
						if (WaterComponent* water = r.TryGet<WaterComponent>(e)) water->enabled = false;
						scene->MarkStructureChanged();
						break;
					}
				}

				// The playing body of an entity (INVALID_BODY: none)
				static uint32_t Body(Entity e) {
					const PhysicsComponent* body = Graph().GetRegistry().TryGet<PhysicsComponent>(e);
					return body && scene->physics && scene->physicsPlaying ? body->body : PhysicsWorld::INVALID_BODY;
				}

				static int32_t GetProperty(uint64_t id, int32_t property, float* v) {
					v[0] = v[1] = v[2] = v[3] = 0.0f;
					Entity e;
					if (!Valid(id, e)) return 0;
					auto& r = Graph().GetRegistry();
					auto vec = [&](const glm::vec3& x) { v[0] = x.x; v[1] = x.y; v[2] = x.z; return 1; };
					switch (static_cast<Property>(property)) {
					case Property::PhysicsVelocity: { const uint32_t b = Body(e); return b != PhysicsWorld::INVALID_BODY ? vec(scene->physics->GetLinearVelocity(b)) : 0; }
					case Property::PhysicsAngularVelocity: { const uint32_t b = Body(e); return b != PhysicsWorld::INVALID_BODY ? vec(scene->physics->GetAngularVelocity(b)) : 0; }
					case Property::PhysicsMass: { const uint32_t b = Body(e); if (b == PhysicsWorld::INVALID_BODY) return 0; v[0] = scene->physics->GetBodyInfo(b).mass; return 1; }
					case Property::NavTarget: if (auto* n = r.TryGet<NavAgentComponent>(e)) return vec(n->target); return 0;
					case Property::NavSpeed: if (auto* n = r.TryGet<NavAgentComponent>(e)) { v[0] = n->speed; return 1; } return 0;
					case Property::NavArrived: if (auto* n = r.TryGet<NavAgentComponent>(e)) { v[0] = n->arrived ? 1.0f : 0.0f; return 1; } return 0;
					case Property::NavHasTarget: if (auto* n = r.TryGet<NavAgentComponent>(e)) { v[0] = n->hasTarget ? 1.0f : 0.0f; return 1; } return 0;
					case Property::LightColor: if (auto* l = r.TryGet<LightComponent>(e)) return vec(l->color); return 0;
					case Property::LightIntensity: if (auto* l = r.TryGet<LightComponent>(e)) { v[0] = l->intensity; return 1; } return 0;
					case Property::LightEnabled: if (auto* l = r.TryGet<LightComponent>(e)) { v[0] = l->enabled ? 1.0f : 0.0f; return 1; } return 0;
					case Property::MeshVisible: if (auto* m = r.TryGet<MeshComponent>(e)) { v[0] = m->enabled ? 1.0f : 0.0f; return 1; } return 0;
					case Property::MeshShapeSize:
						if (auto* m = r.TryGet<MeshComponent>(e); m && m->IsShape()) {
							if (m->type == MeshComponent::Type::Cube || m->type == MeshComponent::Type::Plane) return vec(m->size);
							return vec(glm::vec3(m->radius, m->type == MeshComponent::Type::Sphere ? 0.0f : m->height, 0.0f));
						}
						return 0;
					case Property::CameraFov: if (auto* c = r.TryGet<CameraComponent>(e)) { v[0] = c->fov; return 1; } return 0;
					case Property::CameraEnabled: if (auto* c = r.TryGet<CameraComponent>(e)) { v[0] = c->enabled ? 1.0f : 0.0f; return 1; } return 0;
					case Property::CameraPriority: if (auto* c = r.TryGet<CameraComponent>(e)) { v[0] = static_cast<float>(c->priority); return 1; } return 0;
					case Property::VolumeDensity: if (auto* x = r.TryGet<VolumeComponent>(e)) { v[0] = x->density; return 1; } return 0;
					case Property::VolumeColor: if (auto* x = r.TryGet<VolumeComponent>(e)) return vec(x->color); return 0;
					case Property::VolumeGlow: if (auto* x = r.TryGet<VolumeComponent>(e)) { v[0] = x->glowStrength; return 1; } return 0;
					case Property::PhysicsLayer: if (auto* p = r.TryGet<PhysicsComponent>(e)) { v[0] = static_cast<float>(p->layer); return 1; } return 0;
					case Property::PhysicsTrigger: if (auto* p = r.TryGet<PhysicsComponent>(e)) { v[0] = p->trigger ? 1.0f : 0.0f; return 1; } return 0;
					case Property::SoundVolume: if (auto* x = r.TryGet<SoundComponent>(e)) { v[0] = x->volume; return 1; } return 0;
					case Property::SoundPitch: if (auto* x = r.TryGet<SoundComponent>(e)) { v[0] = x->pitch; return 1; } return 0;
					case Property::SoundLoop: if (auto* x = r.TryGet<SoundComponent>(e)) { v[0] = x->loop ? 1.0f : 0.0f; return 1; } return 0;
					default: return 0;
					}
				}

				static int32_t SetProperty(uint64_t id, int32_t property, const float* v) {
					Entity e;
					if (!Valid(id, e)) return 0;
					auto& r = Graph().GetRegistry();
					const glm::vec3 x(v[0], v[1], v[2]);
					switch (static_cast<Property>(property)) {
					case Property::PhysicsVelocity: {
						const uint32_t b = Body(e);
						if (b == PhysicsWorld::INVALID_BODY) return 0;
						scene->physics->SetVelocity(b, x, scene->physics->GetAngularVelocity(b));
						return 1;
					}
					case Property::PhysicsAngularVelocity: {
						const uint32_t b = Body(e);
						if (b == PhysicsWorld::INVALID_BODY) return 0;
						scene->physics->SetVelocity(b, scene->physics->GetLinearVelocity(b), x);
						return 1;
					}
					case Property::NavSpeed: if (auto* n = r.TryGet<NavAgentComponent>(e)) { n->speed = std::max(v[0], 0.0f); return 1; } return 0;
					case Property::NavHasTarget:
						if (auto* n = r.TryGet<NavAgentComponent>(e)) {
							if (v[0] == 0.0f) { n->hasTarget = false; n->path.clear(); n->arrived = true; }
							return 1;
						}
						return 0;
					case Property::LightColor: if (auto* l = r.TryGet<LightComponent>(e)) { l->color = x; return 1; } return 0;
					case Property::LightIntensity: if (auto* l = r.TryGet<LightComponent>(e)) { l->intensity = v[0]; return 1; } return 0;
					case Property::LightEnabled: if (auto* l = r.TryGet<LightComponent>(e)) { l->enabled = v[0] != 0.0f; return 1; } return 0;
					case Property::MeshVisible: if (auto* m = r.TryGet<MeshComponent>(e)) { m->enabled = v[0] != 0.0f; return 1; } return 0;
					case Property::MeshShapeSize:
						if (auto* m = r.TryGet<MeshComponent>(e); m && m->IsShape()) {
							if (m->type == MeshComponent::Type::Cube || m->type == MeshComponent::Type::Plane) {
								m->size = glm::max(x, glm::vec3(0.01f));
							}
							else {
								m->radius = std::max(x.x, 0.01f);
								m->height = std::max(x.y, 0.01f);
							}
							scene->MeshChanged(m, nullptr);
							return 1;
						}
						return 0;
					case Property::CameraFov: if (auto* c = r.TryGet<CameraComponent>(e)) { c->fov = v[0]; return 1; } return 0;
					case Property::CameraEnabled: if (auto* c = r.TryGet<CameraComponent>(e)) { c->enabled = v[0] != 0.0f; return 1; } return 0;
					case Property::CameraPriority: if (auto* c = r.TryGet<CameraComponent>(e)) { c->priority = static_cast<int>(std::lround(v[0])); return 1; } return 0;
					case Property::VolumeDensity: if (auto* y = r.TryGet<VolumeComponent>(e)) { y->density = std::max(v[0], 0.0f); return 1; } return 0;
					case Property::VolumeColor: if (auto* y = r.TryGet<VolumeComponent>(e)) { y->color = x; return 1; } return 0;
					case Property::VolumeGlow: if (auto* y = r.TryGet<VolumeComponent>(e)) { y->glowStrength = std::max(v[0], 0.0f); return 1; } return 0;
					case Property::SoundVolume:
						if (auto* x = r.TryGet<SoundComponent>(e)) {
							x->volume = std::max(v[0], 0.0f);
							if (auto* engine = scene->GetAudio(); engine && x->voice) engine->SetVolume(x->voice, x->volume);
							return 1;
						}
						return 0;
					case Property::SoundPitch:
						if (auto* x = r.TryGet<SoundComponent>(e)) {
							x->pitch = std::clamp(v[0], 0.01f, 8.0f);
							if (auto* engine = scene->GetAudio(); engine && x->voice) engine->SetPitch(x->voice, x->pitch);
							return 1;
						}
						return 0;
					case Property::SoundLoop: if (auto* x = r.TryGet<SoundComponent>(e)) { x->loop = v[0] != 0.0f; return 1; } return 0;
					case Property::PhysicsLayer:
						if (auto* p = r.TryGet<PhysicsComponent>(e)) {
							p->layer = std::clamp(static_cast<int>(v[0]), 0, PhysicsWorld::LAYER_COUNT - 1);
							const uint32_t b = Body(e);
							if (b != PhysicsWorld::INVALID_BODY) scene->physics->SetLayer(b, p->layer);
							return 1;
						}
						return 0;
					default: return 0;
					}
				}

				static void AddImpulse(uint64_t id, const float* linear, const float* angular) {
					Entity e;
					if (!Valid(id, e)) return;
					const uint32_t b = Body(e);
					if (b == PhysicsWorld::INVALID_BODY) return;
					scene->physics->AddImpulse(b, linear ? glm::vec3(linear[0], linear[1], linear[2]) : glm::vec3(0.0f),
						angular ? glm::vec3(angular[0], angular[1], angular[2]) : glm::vec3(0.0f));
				}

				static int32_t AddScript(uint64_t id, const char* className) {
					Entity e;
					if (!Valid(id, e) || !className) return 0;
					auto& r = Graph().GetRegistry();
					ScriptComponent* component = r.TryGet<ScriptComponent>(e);
					if (!component) component = &r.Add<ScriptComponent>(e);
					ScriptComponent::Entry entry;
					entry.className = className;
					component->scripts.push_back(std::move(entry));
					return 1;
				}

				static void SetNavTarget(uint64_t id, const float* target) {
					Entity e;
					if (Valid(id, e)) scene->SetNavTarget(e, glm::vec3(target[0], target[1], target[2]));
				}

				static int32_t Raycast(const float* origin, const float* direction, float maxDistance, uint64_t ignore, uint64_t* entity, float* hit) {
					*entity = 0;
					const glm::vec3 o(origin[0], origin[1], origin[2]);
					glm::vec3 d(direction[0], direction[1], direction[2]);
					if (glm::dot(d, d) < 1e-12f) return 0;
					d = glm::normalize(d);
					if (scene->physics && scene->physicsPlaying) {
						Entity skip;
						const uint32_t ignored = Valid(ignore, skip) ? Body(skip) : PhysicsWorld::INVALID_BODY;
						PhysicsWorld::RayHit result;
						if (!scene->physics->CastRay(o, d, maxDistance, ignored, result)) return 0;
						for (const auto& playing : scene->playingBodies) {
							if (playing.body == result.body) {
								*entity = Id(playing.entity);
								break;
							}
						}
						const float values[7] = { result.point.x, result.point.y, result.point.z, result.normal.x, result.normal.y, result.normal.z, result.distance };
						std::memcpy(hit, values, sizeof(values));
						return 1;
					}
					// Not playing: the ground only
					glm::vec3 point;
					if (!scene->RaycastGround(o, d, point) || glm::distance(o, point) > maxDistance) return 0;
					const float values[7] = { point.x, point.y, point.z, 0.0f, 1.0f, 0.0f, glm::distance(o, point) };
					std::memcpy(hit, values, sizeof(values));
					return 1;
				}

				static int32_t Edge(uint8_t now, uint8_t before, int32_t mode) {
					return mode == 0 ? now : mode == 1 ? (now && !before) : (!now && before);
				}
				static int32_t GetKey(int32_t scancode, int32_t mode) {
					if (scancode < 0 || scancode >= 512) return 0;
					if (scancode == SDL_SCANCODE_ESCAPE) scene->escapeAsked = std::chrono::steady_clock::now();
					const auto& input = scene->scriptInput;
					return Edge(input.keys[scancode], input.previousKeys[scancode], mode);
				}
				static int32_t GetMouseButton(int32_t button, int32_t mode) {
					if (button < 0 || button >= 3) return 0;
					const auto& input = scene->scriptInput;
					return Edge(input.buttons[button], input.previousButtons[button], mode);
				}
				static void GetMouse(float* v) {
					const auto& input = scene->scriptInput;
					v[0] = input.mouseDelta.x; v[1] = input.mouseDelta.y; v[2] = input.mousePosition.x; v[3] = input.mousePosition.y;
				}
				static void GetTime(double* v) {
					const auto& clock = scene->clock;
					v[0] = clock.time; v[1] = clock.delta; v[2] = clock.timeScale; v[3] = static_cast<double>(clock.frame);
				}
				static uint64_t GetGameCamera() { return Id(scene->FindGameCamera()); }

				// --- Queries ---

				static bool Playing() { return scene->physics && scene->physicsPlaying; }

				// The entity of a playing body (null for the ground)
				static Entity EntityOfBody(uint32_t body) {
					for (const auto& playing : scene->playingBodies) {
						if (playing.body == body) return playing.entity;
					}
					// A destructible's cluster or piece: the destructible
					auto found = scene->destructionBodies.find(body);
					if (found != scene->destructionBodies.end() && found->second.first < scene->destructibles.size()) {
						return scene->destructibles[found->second.first].entity;
					}
					return Entity{};
				}

				static PhysicsWorld::QueryFilter Filter(uint32_t layerMask, uint64_t ignore, int32_t triggers) {
					PhysicsWorld::QueryFilter filter;
					filter.layerMask = layerMask;
					filter.triggers = triggers != 0;
					Entity skip;
					if (Valid(ignore, skip)) filter.ignore = Body(skip);
					return filter;
				}

				static void WriteHit(const PhysicsWorld::RayHit& hit, uint64_t* entity, float* out) {
					*entity = Id(EntityOfBody(hit.body));
					const float values[7] = { hit.point.x, hit.point.y, hit.point.z, hit.normal.x, hit.normal.y, hit.normal.z, hit.distance };
					std::memcpy(out, values, sizeof(values));
				}

				static PhysicsWorld::QueryShape Shape(int32_t type, const float* size) {
					PhysicsWorld::QueryShape shape;
					switch (static_cast<Fox::Scripting::QueryShapeType>(type)) {
					case Fox::Scripting::QueryShapeType::Box:
						shape.type = PhysicsWorld::QueryShape::Type::Box;
						shape.halfExtents = glm::vec3(size[0], size[1], size[2]);
						break;
					case Fox::Scripting::QueryShapeType::Capsule:
						shape.type = PhysicsWorld::QueryShape::Type::Capsule;
						shape.radius = size[0];
						shape.halfHeight = size[1];
						break;
					default:
						shape.type = PhysicsWorld::QueryShape::Type::Sphere;
						shape.radius = size[0];
						break;
					}
					return shape;
				}

				static glm::quat Rotation(const float* q) {
					glm::quat rotation(q[3], q[0], q[1], q[2]);
					return glm::dot(rotation, rotation) > 1e-12f ? glm::normalize(rotation) : glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
				}

				static int32_t RaycastAll(const float* origin, const float* direction, float maxDistance, uint32_t layerMask, uint64_t ignore,
					int32_t triggers, uint64_t* entities, float* hits, int32_t capacity) {
					const glm::vec3 o(origin[0], origin[1], origin[2]);
					glm::vec3 d(direction[0], direction[1], direction[2]);
					if (glm::dot(d, d) < 1e-12f || capacity <= 0) return 0;
					d = glm::normalize(d);
					std::vector<PhysicsWorld::RayHit> found;
					if (Playing()) {
						const auto filter = Filter(layerMask, ignore, triggers);
						if (capacity == 1) {
							PhysicsWorld::RayHit hit;
							if (scene->physics->CastRay(o, d, maxDistance, filter, hit)) found.push_back(hit);
						}
						else {
							scene->physics->CastRayAll(o, d, maxDistance, filter, found);
						}
					}
					else if ((layerMask >> PhysicsWorld::GROUND_LAYER) & 1u) {
						// Not playing: the ground only
						glm::vec3 point;
						if (scene->RaycastGround(o, d, point) && glm::distance(o, point) <= maxDistance) {
							PhysicsWorld::RayHit hit;
							hit.point = point;
							hit.distance = glm::distance(o, point);
							found.push_back(hit);
						}
					}
					const int32_t count = static_cast<int32_t>(found.size());
					for (int32_t i = 0; i < std::min(count, capacity); i++) WriteHit(found[i], entities + i, hits + 7 * i);
					return count;
				}

				static int32_t ShapeCast(int32_t shape, const float* size, const float* origin, const float* rotation, const float* direction,
					float maxDistance, uint32_t layerMask, uint64_t ignore, int32_t triggers, uint64_t* entity, float* hit) {
					*entity = 0;
					glm::vec3 d(direction[0], direction[1], direction[2]);
					if (!Playing() || glm::dot(d, d) < 1e-12f) return 0;
					PhysicsWorld::RayHit result;
					if (!scene->physics->CastShape(Shape(shape, size), glm::vec3(origin[0], origin[1], origin[2]), Rotation(rotation), glm::normalize(d),
						maxDistance, Filter(layerMask, ignore, triggers), result)) {
						return 0;
					}
					WriteHit(result, entity, hit);
					return 1;
				}

				static int32_t Overlap(int32_t shape, const float* size, const float* center, const float* rotation, uint32_t layerMask,
					uint64_t ignore, int32_t triggers, uint64_t* entities, int32_t capacity) {
					if (!Playing()) return 0;
					std::vector<PhysicsWorld::RayHit> found;
					scene->physics->Overlap(Shape(shape, size), glm::vec3(center[0], center[1], center[2]), Rotation(rotation),
						Filter(layerMask, ignore, triggers), found);
					int32_t count = 0;
					for (const auto& hit : found) {
						const Entity e = EntityOfBody(hit.body);
						if (e.IsNull()) continue; // The ground
						if (count < capacity) entities[count] = Id(e);
						count++;
					}
					return count;
				}

				static int32_t GetLayerName(int32_t layer, char* buffer, int32_t capacity) {
					const std::string name = scene->environment.layers.Name(layer);
					if (buffer && capacity > 0) {
						const size_t n = std::min(name.size(), static_cast<size_t>(capacity - 1));
						std::memcpy(buffer, name.data(), n);
						buffer[n] = 0;
					}
					return static_cast<int32_t>(name.size());
				}

				// --- Input actions ---

				// Each unknown name once, so a typo is noticed without flooding the console
				static void Unknown(const char* kind, const char* name) {
					static std::set<std::string> told;
					if (told.insert(std::string(kind) + name).second) {
						std::cout << "Scripts: no input " << kind << " \"" << name << "\" (Window > Input Actions)\n";
					}
				}

				static int32_t GetAction(const char* name, int32_t mode) {
					if (!name) return 0;
					const auto* action = scene->inputActions.FindAction(name);
					if (!action) {
						Unknown("action", name);
						return 0;
					}
					const auto& input = scene->scriptInput;
					const bool now = Fox::Input::InputActions::AnyHeld(action->bindings, input.keys, input.buttons);
					const bool before = Fox::Input::InputActions::AnyHeld(action->bindings, input.previousKeys, input.previousButtons);
					return Edge(now ? 1 : 0, before ? 1 : 0, mode);
				}

				static float GetAxis(const char* name) {
					if (!name) return 0.0f;
					const auto* axis = scene->inputActions.FindAxis(name);
					if (!axis) {
						Unknown("axis", name);
						return 0.0f;
					}
					const auto& input = scene->scriptInput;
					const float positive = Fox::Input::InputActions::AnyHeld(axis->positive, input.keys, input.buttons) ? 1.0f : 0.0f;
					const float negative = Fox::Input::InputActions::AnyHeld(axis->negative, input.keys, input.buttons) ? 1.0f : 0.0f;
					return positive - negative;
				}

				// --- Sound ---

				static int64_t PlaySound(const char* file, int32_t spatial, const float* position, float volume, float pitch, int32_t loop,
					float minDistance, float maxDistance) {
					auto* engine = scene->GetAudio();
					if (!engine || !file) return 0;
					Fox::Audio::AudioEngine::PlayOptions options;
					options.volume = volume;
					options.pitch = pitch;
					options.loop = loop != 0;
					options.spatial = spatial != 0 && position;
					if (position) options.position = { position[0], position[1], position[2] };
					options.minDistance = minDistance;
					options.maxDistance = maxDistance;
					return engine->Play(file, options);
				}
				static void StopSound(int64_t sound, float fade) { if (auto* engine = scene->GetAudio()) engine->Stop(sound, fade); }
				static int32_t SoundIsPlaying(int64_t sound) { auto* engine = scene->GetAudio(); return engine && engine->IsPlaying(sound) ? 1 : 0; }
				static void SetSoundParameter(int64_t sound, int32_t parameter, const float* v) {
					auto* engine = scene->GetAudio();
					if (!engine) return;
					switch (parameter) {
					case 0: engine->SetVolume(sound, v[0]); break;
					case 1: engine->SetPitch(sound, v[0]); break;
					default: engine->SetPosition(sound, { v[0], v[1], v[2] }); break;
					}
				}
				static int64_t PlayMusic(const char* file, int32_t loop, float volume, float fade) {
					auto* engine = scene->GetAudio();
					return engine && file ? engine->PlayMusic(file, loop != 0, volume, fade) : 0;
				}
				static void StopMusic(float fade) { if (auto* engine = scene->GetAudio()) engine->StopMusic(fade); }
				static float GetBusVolume(int32_t bus) {
					auto* engine = scene->GetAudio();
					return engine ? engine->GetBusVolume(static_cast<Fox::Audio::AudioEngine::Bus>(std::clamp(bus, 0, 2))) : 0.0f;
				}
				static void SetBusVolume(int32_t bus, float volume) {
					if (auto* engine = scene->GetAudio()) engine->SetBusVolume(static_cast<Fox::Audio::AudioEngine::Bus>(std::clamp(bus, 0, 2)), volume);
				}
				static int32_t EntitySound(uint64_t id, int32_t action) {
					Entity e;
					if (!Valid(id, e)) return 0;
					switch (action) {
					case 0: return scene->PlayEntitySound(e) ? 1 : 0;
					case 1: scene->StopEntitySound(e); return 1;
					default: return scene->IsEntitySoundPlaying(e) ? 1 : 0;
					}
				}
				static void SetSoundFile(uint64_t id, const char* file) {
					Entity e;
					if (!Valid(id, e) || !file) return;
					if (auto* sound = Graph().GetRegistry().TryGet<SoundComponent>(e)) sound->file = file;
				}

				static void SetText(uint64_t id, const char* value) {
					Entity e;
					if (!Valid(id, e) || !value) return;
					if (auto* text = Graph().GetRegistry().TryGet<Fox::Scene::TextComponent>(e)) text->text = value;
				}

				static void PlayUIAnimation(uint64_t id, int32_t play) {
					Entity e;
					if (!Valid(id, e)) return;
					if (auto* animation = Graph().GetRegistry().TryGet<Fox::Scene::UIAnimationComponent>(e)) {
						if (play) animation->time = 0.0f;
						animation->playing = play != 0;
						animation->triggered = play != 0;
					}
				}

				static float CameraPathControl(int32_t action, const char* name, float value) {
					using Action = Fox::Scripting::CameraPathAction;
					auto& paths = scene->cameraManager;
					const std::string wanted = name ? name : "";
					auto find = [&]() {
						const auto& list = paths.GetPaths();
						for (int i = 0; i < static_cast<int>(list.size()); i++) if (list[i].name == wanted) return i;
						return -1;
					};
					switch (static_cast<Action>(action)) {
					case Action::Play: {
						if (!wanted.empty()) {
							const int index = find();
							if (index < 0) {
								std::cout << "Scripts: CameraPaths.Play(\"" << wanted << "\"): no camera path of that name\n";
								return 0.0f;
							}
							if (index != paths.GetActivePath()) {
								paths.SetActivePath(index);
								paths.SetTime(0.0f);
							}
						}
						return paths.Play() ? 1.0f : 0.0f;
					}
					case Action::Pause: paths.Stop(); return 1.0f;
					case Action::Stop: paths.Stop(); paths.SetTime(0.0f); return 1.0f;
					case Action::Seek: {
						paths.SetTime(value);
						// Paused: the view is put there at once
						if (!paths.IsPlaying() && paths.ActivePath() && paths.ActivePath()->IsFlyable()) {
							if (auto& camera = Fox::Graphics::Managers::Vulkan::SceneManager::Get().GetCurrentScene()->GetMainCamera()) {
								paths.ApplyPose(paths.GetTime(), *camera);
							}
						}
						return 1.0f;
					}
					case Action::IsPlaying: return paths.IsPlaying() ? 1.0f : 0.0f;
					case Action::Time: return paths.GetTime();
					case Action::Duration: {
						const int index = wanted.empty() ? paths.GetActivePath() : find();
						return index >= 0 && index < static_cast<int>(paths.GetPaths().size()) ? paths.GetPaths()[index].Duration() : 0.0f;
					}
					case Action::Find: return static_cast<float>(find());
					case Action::Count: return static_cast<float>(paths.GetPaths().size());
					}
					return 0.0f;
				}

				// The view's axes: right, up, and the tangent of half its vertical field of view
				static void ViewAxes(glm::vec3& right, glm::vec3& up, float& tanHalf) {
					const auto& view = scene->viewCamera;
					right = glm::cross(view.forward, view.up);
					right = glm::dot(right, right) > 1e-12f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
					up = glm::normalize(glm::cross(right, view.forward));
					tanHalf = std::tan(view.fovY * 0.5f);
				}

				static void ScreenToRay(const float* point, float* ray) {
					const auto& view = scene->viewCamera;
					const glm::vec2 size = glm::max(scene->scriptInput.displaySize, glm::vec2(1.0f));
					glm::vec3 right, up;
					float tanHalf;
					ViewAxes(right, up, tanHalf);
					const float x = (point[0] / size.x) * 2.0f - 1.0f;
					const float y = 1.0f - (point[1] / size.y) * 2.0f;
					const glm::vec3 direction = glm::normalize(view.forward + right * (x * tanHalf * view.aspect) + up * (y * tanHalf));
					ray[0] = view.position.x; ray[1] = view.position.y; ray[2] = view.position.z;
					ray[3] = direction.x; ray[4] = direction.y; ray[5] = direction.z;
				}

				static int32_t WorldToScreen(const float* point, float* screen) {
					const auto& view = scene->viewCamera;
					const glm::vec2 size = glm::max(scene->scriptInput.displaySize, glm::vec2(1.0f));
					glm::vec3 right, up;
					float tanHalf;
					ViewAxes(right, up, tanHalf);
					const glm::vec3 d = glm::vec3(point[0], point[1], point[2]) - view.position;
					const float depth = glm::dot(d, view.forward);
					screen[2] = depth;
					if (depth <= 1e-4f) {
						screen[0] = screen[1] = -1.0f;
						return 0;
					}
					const float x = glm::dot(d, right) / (depth * tanHalf * view.aspect);
					const float y = glm::dot(d, up) / (depth * tanHalf);
					screen[0] = (x + 1.0f) * 0.5f * size.x;
					screen[1] = (1.0f - y) * 0.5f * size.y;
					return 1;
				}

				static void GetScreenSize(float* size) {
					size[0] = scene->scriptInput.displaySize.x;
					size[1] = scene->scriptInput.displaySize.y;
				}

				static int32_t DamageDestructible(uint64_t id, const float* point, float amount, float radius) {
					Entity e;
					if (!Valid(id, e) || !point) return 0;
					return scene->DamageDestructible(e, glm::vec3(point[0], point[1], point[2]), amount, radius);
				}
				static int32_t Explode(const float* point, float radius, float damage, float speed) {
					if (!point) return 0;
					return scene->Explode(glm::vec3(point[0], point[1], point[2]), radius, damage, speed);
				}
				static float DestructibleControl(uint64_t id, int32_t action, float value) {
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					auto* d = Graph().GetRegistry().TryGet<Fox::Scene::DestructibleComponent>(e);
					if (!d) return 0.0f;
					MainRayTracingScene::DestructibleState state;
					scene->GetDestructibleState(e, state);
					using Action = Fox::Scripting::DestructibleAction;
					switch (static_cast<Action>(action)) {
					case Action::BreakAll: return static_cast<float>(scene->BreakDestructible(e));
					case Action::Repair: return scene->RepairDestructible(e) ? 1.0f : 0.0f;
					case Action::Pieces: return static_cast<float>(state.pieces);
					case Action::Broken: return static_cast<float>(state.broken);
					case Action::Clusters: return static_cast<float>(state.clusters);
					case Action::IsIntact: return state.intact ? 1.0f : 0.0f;
					case Action::GetStrength: return d->strength;
					case Action::SetStrength: d->strength = std::max(value, 0.001f); return d->strength;
					case Action::GetAnchored: return d->anchored ? 1.0f : 0.0f;
					case Action::SetAnchored: d->anchored = value != 0.0f; return value;
					}
					return 0.0f;
				}

				static float AnimatorControl(uint64_t id, int32_t action, const char* name, float value) {
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					auto* animator = Graph().GetRegistry().TryGet<Fox::Scene::AnimatorComponent>(e);
					if (!animator) return 0.0f;
					const std::string clip = name ? name : "";
					MainRayTracingScene::AnimatorState state;
					scene->GetAnimatorState(e, state);
					using Action = Fox::Scripting::AnimatorAction;
					switch (static_cast<Action>(action)) {
					case Action::Play: return scene->PlayAnimation(e, clip, value, -1) ? 1.0f : 0.0f;
					case Action::PlayLoop: return scene->PlayAnimation(e, clip, value, 1) ? 1.0f : 0.0f;
					case Action::PlayOnce: return scene->PlayAnimation(e, clip, value, 0) ? 1.0f : 0.0f;
					case Action::Stop: scene->StopAnimation(e, value); return 1.0f;
					case Action::Pause: scene->PauseAnimation(e, true); return 1.0f;
					case Action::Resume: scene->PauseAnimation(e, false); return 1.0f;
					case Action::IsPlaying: return state.playing && !state.paused ? 1.0f : 0.0f;
					case Action::IsPaused: return state.paused ? 1.0f : 0.0f;
					case Action::GetTime: return state.time;
					case Action::SetTime: scene->SeekAnimation(e, value); return value;
					case Action::Duration: {
						if (clip.empty()) return state.duration;
						for (const auto& loaded : animator->loaded) {
							if (loaded && (loaded->name == clip || loaded->file == clip)) return loaded->duration;
						}
						return 0.0f;
					}
					case Action::GetSpeed: return animator->speed;
					case Action::SetSpeed: animator->speed = value; return value;
					case Action::ClipCount: return static_cast<float>(animator->clips.size());
					case Action::HasClip: {
						for (const auto& loaded : animator->loaded) {
							if (loaded && (loaded->name == clip || loaded->file == clip)) return 1.0f;
						}
						return 0.0f;
					}
					case Action::JointCount: return static_cast<float>(state.joints);
					case Action::SetParameter: scene->SetAnimatorParameter(e, clip, value); return value;
					case Action::GetParameter: return scene->GetAnimatorParameter(e, clip);
					case Action::SetTrigger: scene->SetAnimatorParameter(e, clip, 1.0f); return 1.0f;
					case Action::PlayState: return scene->PlayAnimatorState(e, clip, value) ? 1.0f : 0.0f;
					case Action::HasStateMachine: return animator->stateMachine.enabled && !animator->stateMachine.states.empty() ? 1.0f : 0.0f;
					}
					return 0.0f;
				}
				static void SetIKTarget(Fox::Scene::IKTarget& target, uint64_t other, const char* joint, const float* v) {
					Entity o;
					target.entity.clear();
					target.point = v ? glm::vec3(v[0], v[1], v[2]) : glm::vec3(0.0f);
					if (Valid(other, o)) {
						target.bound = o;
						target.boundSet = true;
						target.joint = joint ? joint : "";
					}
					else {
						target.bound = Entity{};
						target.boundSet = false;
						target.joint.clear();
					}
				}

				static float CutsceneControl(int32_t action, const char* name, float value) {
					using Action = Fox::Scripting::CutsceneAction;
					const std::string wanted = name ? name : "";
					const int found = scene->FindCutscene(wanted);
					switch (static_cast<Action>(action)) {
					case Action::Play:
						if (found < 0) {
							std::cout << "Scripts: Cutscenes.Play(\"" << wanted << "\"): no cutscene of that name\n";
							return 0.0f;
						}
						return scene->PlayCutscene(found) ? 1.0f : 0.0f;
					case Action::Stop: scene->StopCutscene(); return 1.0f;
					case Action::Skip: scene->SkipCutscene(); return 1.0f;
					case Action::Pause: scene->PauseCutscene(value != 0.0f); return 1.0f;
					case Action::IsPlaying:
						return scene->IsCutscenePlaying() && (wanted.empty() || scene->GetPlayingCutscene() == wanted) ? 1.0f : 0.0f;
					case Action::Time: return scene->IsCutscenePlaying() ? scene->GetCutsceneTime() : 0.0f;
					case Action::Duration: {
						const int index = wanted.empty() ? scene->GetPlayingCutsceneIndex() : found;
						return index >= 0 ? scene->GetCutscenes()[index].duration : 0.0f;
					}
					case Action::Exists: return found >= 0 ? 1.0f : 0.0f;
					case Action::Count: return static_cast<float>(scene->GetCutscenes().size());
					case Action::Seek: scene->SeekCutscene(value); return 1.0f;
					case Action::IsPaused: return scene->IsCutscenePaused() ? 1.0f : 0.0f;
					default: return 0.0f;
					}
				}
				static int32_t GetPlayingCutscene(char* buffer, int32_t capacity) {
					if (!buffer || capacity <= 0) return 0;
					const std::string name = scene->GetPlayingCutscene();
					const int32_t length = static_cast<int32_t>(std::min<size_t>(name.size(), static_cast<size_t>(capacity - 1)));
					std::memcpy(buffer, name.data(), length);
					buffer[length] = 0;
					return length;
				}

				static float MorphControl(uint64_t id, int32_t action, const char* name, float value) {
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					const std::string target = name ? name : "";
					using Action = Fox::Scripting::MorphAction;
					const auto names = scene->GetMorphTargetNames(e);
					switch (static_cast<Action>(action)) {
					case Action::Get: return scene->GetMorphWeight(e, target);
					case Action::Count: return static_cast<float>(names.size());
					case Action::Has: return std::find(names.begin(), names.end(), target) != names.end() ? 1.0f : 0.0f;
					case Action::SetExpression: return scene->SetFaceExpression(e, target, value) ? 1.0f : 0.0f;
					case Action::Say: return scene->FaceSay(e, target, value) ? 1.0f : 0.0f;
					case Action::StopTalking: scene->FaceStopTalking(e); return 1.0f;
					case Action::IsTalking: return scene->FaceIsTalking(e) ? 1.0f : 0.0f;
					case Action::LookAt: return scene->SetFaceLookAt(e, target) ? 1.0f : 0.0f;
					case Action::GazeYaw:
					case Action::GazePitch: {
						Fox::Scene::FaceComponent* face = scene->EnsureFace(e);
						if (!face) return 0.0f;
						return scene->SetFaceGaze(e, static_cast<Action>(action) == Action::GazeYaw ? value : face->gazeYaw,
							static_cast<Action>(action) == Action::GazePitch ? value : face->gazePitch) ? 1.0f : 0.0f;
					}
					default: break;
					}
					auto& registry = Graph().GetRegistry();
					auto* morph = registry.TryGet<Fox::Scene::MorphComponent>(e);
					if (!morph) {
						if (static_cast<Action>(action) != Action::Set) return 0.0f;
						morph = &registry.Add<Fox::Scene::MorphComponent>(e); // Setting a weight adds one
					}
					auto weight = std::find_if(morph->weights.begin(), morph->weights.end(), [&](const auto& w) { return w.target == target; });
					switch (static_cast<Action>(action)) {
					case Action::Set:
						if (weight == morph->weights.end()) morph->weights.push_back({ target, value });
						else weight->weight = value;
						return value;
					case Action::Clear:
						if (weight != morph->weights.end()) morph->weights.erase(weight);
						return 1.0f;
					case Action::WaveOn:
						for (auto& wave : morph->waves) {
							if (wave.target == target) wave.enabled = value != 0.0f;
						}
						return value;
					case Action::GetEnabled: return morph->enabled ? 1.0f : 0.0f;
					case Action::SetEnabled: morph->enabled = value != 0.0f; return value;
					default: return 0.0f;
					}
				}

				static float IKControl(uint64_t id, int32_t action, const char* name, const float* v, uint64_t other, float value) {
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					auto* ik = Graph().GetRegistry().TryGet<Fox::Scene::IKComponent>(e);
					if (!ik) return 0.0f;
					const std::string text = name ? name : "";
					auto goal = [&]() -> Fox::Scene::IKComponent::Goal* {
						for (auto& g : ik->goals) {
							if (g.name == text) return &g;
						}
						return nullptr;
					};
					using Action = Fox::Scripting::IKAction;
					switch (static_cast<Action>(action)) {
					case Action::GetEnabled: return ik->enabled ? 1.0f : 0.0f;
					case Action::SetEnabled: ik->enabled = value != 0.0f; return value;
					case Action::GetWeight: return ik->weight;
					case Action::SetWeight: ik->weight = glm::clamp(value, 0.0f, 1.0f); return ik->weight;
					case Action::GetFeet: return ik->feet.enabled ? 1.0f : 0.0f;
					case Action::SetFeet: ik->feet.enabled = value != 0.0f; return value;
					case Action::LookAt: SetIKTarget(ik->lookAt.target, other, name, v); ik->lookAt.enabled = true; return 1.0f;
					case Action::StopLooking: ik->lookAt.enabled = false; return 1.0f;
					case Action::GetLookWeight: return ik->lookAt.weight;
					case Action::SetLookWeight: ik->lookAt.weight = glm::clamp(value, 0.0f, 1.0f); return ik->lookAt.weight;
					case Action::AimAt: SetIKTarget(ik->aim.target, other, name, v); ik->aim.enabled = true; ik->aim.aiming = true; return 1.0f;
					case Action::StopAiming: ik->aim.aiming = false; return 1.0f;
					case Action::GetAimWeight: return ik->aim.weight;
					case Action::SetAimWeight: ik->aim.weight = glm::clamp(value, 0.0f, 1.0f); return ik->aim.weight;
					case Action::SetWeapon: {
						Entity o;
						ik->aim.weapon = Valid(other, o) ? Graph().GetName(o) : std::string();
						ik->state.weaponFound = o;
						ik->state.weaponFoundName = ik->aim.weapon;
						if (Valid(other, o)) ik->aim.enabled = true;
						return 1.0f;
					}
					case Action::SetSupportHand: ik->aim.supportHand = value != 0.0f; return value;
					case Action::GoalTarget: {
						// name is the goal's here; the target's joint, if any, after a '|' ("Grab|Handle")
						const size_t bar = text.find('|');
						const std::string goalName = bar == std::string::npos ? text : text.substr(0, bar);
						const std::string joint = bar == std::string::npos ? std::string() : text.substr(bar + 1);
						for (auto& candidate : ik->goals) {
							if (candidate.name == goalName) {
								SetIKTarget(candidate.target, other, joint.c_str(), v);
								candidate.enabled = true;
								return 1.0f;
							}
						}
						return 0.0f;
					}
					case Action::GoalOff: { auto* g = goal(); if (!g) return 0.0f; g->enabled = false; return 1.0f; }
					case Action::GetGoalWeight: { auto* g = goal(); return g ? g->weight : 0.0f; }
					case Action::SetGoalWeight: { auto* g = goal(); if (!g) return 0.0f; g->weight = glm::clamp(value, 0.0f, 1.0f); return g->weight; }
					case Action::GoalCount: return static_cast<float>(ik->goals.size());
					case Action::HasGoal: return goal() ? 1.0f : 0.0f;
					case Action::IsLooking: return ik->state.lookBlend > 0.0f ? 1.0f : 0.0f;
					case Action::IsAiming: return ik->state.aimBlend > 0.0f ? 1.0f : 0.0f;
					}
					return 0.0f;
				}

				static int32_t GetAnimatorName(uint64_t id, int32_t what, int32_t index, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e) || !buffer || capacity <= 0) return 0;
					MainRayTracingScene::AnimatorState state;
					scene->GetAnimatorState(e, state);
					std::string name;
					if (what == 0) name = state.clip;
					else if (what == 1 && index >= 0 && static_cast<size_t>(index) < state.clips.size()) name = state.clips[index];
					else if (what == 2) {
						const std::vector<std::string> joints = scene->GetJointNames(e);
						if (index >= 0 && static_cast<size_t>(index) < joints.size()) name = joints[index];
					}
					else if (what == 3) name = state.state;
					const int32_t length = static_cast<int32_t>(std::min<size_t>(name.size(), static_cast<size_t>(capacity - 1)));
					std::memcpy(buffer, name.data(), length);
					buffer[length] = 0;
					return length;
				}
				static int32_t GetJointTransform(uint64_t id, const char* joint, float* t) {
					Entity e;
					glm::mat4 world;
					if (!Valid(id, e) || !joint || !t || !scene->GetJointTransform(e, joint, world)) return 0;
					const Transform transform = MainRayTracingScene::Decompose(world);
					const float values[10] = { transform.position.x, transform.position.y, transform.position.z,
						transform.rotation.x, transform.rotation.y, transform.rotation.z, transform.rotation.w,
						transform.scale.x, transform.scale.y, transform.scale.z };
					std::memcpy(t, values, sizeof(values));
					return 1;
				}

				static void SetUIState(uint64_t id, const char* state) {
					Entity e;
					if (!Valid(id, e) || !state) return;
					if (!Fox::UI::RequestUIState(*scene, e, state)) {
						std::cout << "Scripts: UI.SetState(\"" << state << "\"): no such state in a UI state machine\n";
					}
				}

				static int32_t GetUIState(uint64_t id, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e) || !buffer || capacity <= 0) return 0;
					for (Entity up = e; Graph().IsValid(up); up = Graph().GetParent(up)) {
						if (const auto* machine = Graph().GetRegistry().TryGet<Fox::Scene::UIStateMachineComponent>(up)) {
							const std::string& name = machine->requested.empty() ? machine->current : machine->requested;
							const int32_t length = static_cast<int32_t>(std::min<size_t>(name.size(), static_cast<size_t>(capacity - 1)));
							std::memcpy(buffer, name.data(), length);
							buffer[length] = 0;
							return length;
						}
					}
					return 0;
				}

				static int32_t PointerOverUI() { return Fox::UI::PointerOverButton() ? 1 : 0; }
				static int32_t PointerFree(int32_t value) {
					if (value >= 0) scene->scriptInput.pointerFree = value != 0;
					return scene->scriptInput.pointerFree ? 1 : 0;
				}
				// CursorAction (ScriptApi.h)
				static int32_t CursorControl(int32_t action, char* image, int32_t hotspotX, int32_t hotspotY) {
					auto& input = scene->scriptInput;
					switch (action) {
					case 0: // Set
						input.cursorSet = true;
						input.cursorImage = image ? image : "";
						input.cursorHotspotX = std::max(hotspotX, 0);
						input.cursorHotspotY = std::max(hotspotY, 0);
						return 1;
					case 1: // Reset: the scene's again
						input.cursorSet = false;
						input.cursorImage.clear();
						return 1;
					case 2: // Visible (hotspotX 0 / 1); < 0: just ask
						if (hotspotX >= 0) input.cursorHidden = hotspotX == 0;
						return input.cursorHidden ? 0 : 1;
					case 3: // The image in use now: its length into the buffer (image, capacity hotspotX)
					{
						const std::string& now = input.cursorSet ? input.cursorImage : scene->environment.cursor.image;
						char* buffer = image;
						if (!buffer || hotspotX <= 0) return static_cast<int32_t>(now.size());
						const int32_t length = std::min(static_cast<int32_t>(now.size()), hotspotX - 1);
						std::memcpy(buffer, now.data(), length);
						buffer[length] = 0;
						return length;
					}
					default:
						return 0;
					}
				}

				// Time of day: 0 enabled, 1 hour, 2 day length (settable); 3 sun elevation, 4 daylight, 5 sun azimuth
				static float TimeOfDayControl(int32_t action, int32_t set, float value) {
					auto& day = scene->environment.timeOfDay;
					if (set == 1) {
						switch (action) {
						case 0: day.enabled = value != 0.0f; break;
						case 1: day.hour = std::fmod(std::fmod(value, 24.0f) + 24.0f, 24.0f); break;
						case 2: day.dayLength = std::max(value, 0.0f); break;
						default: break;
						}
					}
					const auto& now = scene->daylight;
					switch (action) {
					case 0: return day.enabled ? 1.0f : 0.0f;
					case 1: return day.hour;
					case 2: return day.dayLength;
					case 3: return now.sunElevation;
					case 4: return now.daylight;
					case 5: return now.sunAzimuth;
					default: return 0.0f;
					}
				}

				// The culling grid (ScriptApi.h)
				static float GridCullControl(int32_t action, int32_t set, float value) {
					auto& grid = scene->environment.cullingGrid;
					if (set == 1 && action >= 0 && action <= 3) {
						// As the scene has it: put back when the game stops
						if (!scene->playCullingGrid) scene->playCullingGrid = grid;
						const auto& saved = *scene->playCullingGrid;
						switch (action) {
						case 0: grid.enabled = value != 0.0f; break;
						case 1: { // Over the ground the scene's grid covers
							const float size = std::max(value, 0.5f);
							grid.cellSizeX = grid.cellSizeZ = size;
							grid.columns = std::clamp(static_cast<int>(std::ceil(saved.columns * saved.cellSizeX / size)), 1, 4096);
							grid.rows = std::clamp(static_cast<int>(std::ceil(saved.rows * saved.cellSizeZ / size)), 1, 4096);
							break;
						}
						case 2: grid.margin = std::clamp(static_cast<int>(value), 0, 64); break;
						case 3: grid.viewDistance = std::max(value, 1.0f); break;
						}
					}
					const auto& stats = scene->GetGridCullStats();
					switch (action) {
					case 0: return grid.enabled ? 1.0f : 0.0f;
					case 1: return grid.cellSizeX;
					case 2: return static_cast<float>(grid.margin);
					case 3: return grid.viewDistance;
					case 4: return static_cast<float>(stats.activeCells);
					case 5: return static_cast<float>(stats.cells);
					case 6: return static_cast<float>(grid.enabled ? stats.keptInstances : scene->GetInstanceCount());
					case 7: return static_cast<float>(stats.culledInstances);
					case 8: return stats.milliseconds;
					default: return 0.0f;
					}
				}

				static float GpuTime(const char* section) {
					return scene->gpuTime ? scene->gpuTime(section ? section : "") : 0.0f;
				}

				// MaterialAction (ScriptApi.h)
				static float MaterialControl(uint64_t id, int32_t action, const char* fileText, const char* nameText, float* value, int32_t slot) {
					using Action = Fox::Scripting::MaterialAction;
					auto& library = scene->GetMaterialLibrary();
					const std::string file = fileText && fileText[0] ? Fox::Scene::Materials::MaterialLibrary::PathOf(fileText) : std::string();
					const std::string name = nameText ? nameText : "";
					auto defaultOf = [&](const std::string& material, glm::vec4& out) {
						const auto* graph = material.empty() ? nullptr : library.Graph(material);
						if (!graph) return false;
						const auto parameters = graph->Parameters();
						const auto it = parameters.find(name);
						if (it == parameters.end()) return false;
						out = it->second;
						const auto globals = library.GlobalParameters(material);
						if (const auto global = globals.find(name); global != globals.end()) out = global->second;
						return true;
					};
					switch (static_cast<Action>(action)) {
					case Action::SetGlobal:
						if (file.empty() || !value || !library.Graph(file)) return 0.0f;
						library.SetGlobalParameter(file, name, glm::vec4(value[0], value[1], value[2], value[3]));
						return 1.0f;
					case Action::GetGlobal: {
						glm::vec4 out(0.0f);
						const bool found = defaultOf(file, out);
						if (value) std::memcpy(value, &out.x, sizeof(float) * 4);
						return found ? 1.0f : 0.0f;
					}
					case Action::Exists:
						return !file.empty() && library.Graph(file) ? 1.0f : 0.0f;
					default:
						break;
					}

					Entity e;
					if (!Valid(id, e)) return 0.0f;
					auto& registry = Graph().GetRegistry();
					auto* component = registry.TryGet<Fox::Scene::MaterialComponent>(e);
					switch (static_cast<Action>(action)) {
					case Action::Has:
						return component ? 1.0f : 0.0f;
					case Action::SlotCount:
						return static_cast<float>(scene->GetMaterialSlotCount(e));
					case Action::Assign: {
						const size_t slots = scene->GetMaterialSlotCount(e);
						if (slots == 0) return 0.0f;
						if (!component) component = &registry.Add<Fox::Scene::MaterialComponent>(e, Fox::Scene::MaterialComponent{});
						if (slot < 0) {
							component->material = file;
							component->slots.clear();
						}
						else {
							if (component->slots.size() <= static_cast<size_t>(slot)) component->slots.resize(static_cast<size_t>(slot) + 1);
							component->slots[static_cast<size_t>(slot)] = file;
							while (!component->slots.empty() && component->slots.back().empty()) component->slots.pop_back();
						}
						if (!file.empty() && !library.Graph(file)) {
							std::cout << "Scripts: Material.Assign: cannot read " << file << "\n";
							return 0.0f;
						}
						return 1.0f;
					}
					case Action::Remove:
						if (component) registry.Remove<Fox::Scene::MaterialComponent>(e);
						return 1.0f;
					case Action::Enabled:
						if (!component) return 0.0f;
						if (slot >= 0) component->enabled = slot != 0;
						return component->enabled ? 1.0f : 0.0f;
					case Action::SetParameter:
						if (!component || !value) return 0.0f;
						component->parameters[name] = glm::vec4(value[0], value[1], value[2], value[3]);
						return 1.0f;
					case Action::ResetParameter:
						if (component) component->parameters.erase(name);
						return 1.0f;
					case Action::GetParameter: {
						glm::vec4 out(0.0f);
						bool found = false;
						if (component) {
							if (const auto own = component->parameters.find(name); own != component->parameters.end()) {
								out = own->second;
								found = true;
							}
							for (size_t i = 0; !found && i < std::max<size_t>(scene->GetMaterialSlotCount(e), 1); i++) {
								found = defaultOf(component->For(i), out);
							}
						}
						if (value) std::memcpy(value, &out.x, sizeof(float) * 4);
						return found ? 1.0f : 0.0f;
					}
					default:
						return 0.0f;
					}
				}

				static int32_t CopyText(const std::string& text, char* buffer, int32_t capacity) {
					if (!buffer || capacity <= 0) return static_cast<int32_t>(text.size());
					const int32_t length = std::min(static_cast<int32_t>(text.size()), capacity - 1);
					std::memcpy(buffer, text.data(), length);
					buffer[length] = 0;
					return length;
				}

				// ParticleAction (ScriptApi.h)
				static float ParticleControl(uint64_t id, int32_t action, const char* nameText, const char* text, float value, char* buffer, int32_t capacity) {
					using Action = Fox::Scripting::ParticleAction;
					using Fox::Scene::ParticleComponent;
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					auto& registry = Graph().GetRegistry();
					std::vector<ParticleComponent*> all;
					for (Entity sub : Graph().Subtree(e)) {
						if (auto* p = registry.TryGet<ParticleComponent>(sub)) all.push_back(p);
					}
					ParticleComponent* own = registry.TryGet<ParticleComponent>(e);
					const std::string name = nameText ? nameText : "";
					switch (static_cast<Action>(action)) {
					case Action::Has:
						return all.empty() ? 0.0f : 1.0f;
					case Action::Enabled:
						if (all.empty()) return 0.0f;
						if (value >= 0.0f) for (auto* p : all) p->enabled = value != 0.0f;
						return all.front()->enabled ? 1.0f : 0.0f;
					case Action::Restart:
						for (auto* p : all) p->restart = true;
						return all.empty() ? 0.0f : 1.0f;
					case Action::Paused:
						if (all.empty()) return 0.0f;
						if (value >= 0.0f) for (auto* p : all) p->paused = value != 0.0f;
						return all.front()->paused ? 1.0f : 0.0f;
					case Action::Burst:
						for (auto* p : all) p->burstNow += std::max(0, static_cast<int>(value));
						return all.empty() ? 0.0f : 1.0f;
					case Action::Speed:
						if (all.empty()) return 0.0f;
						if (value >= 0.0f) for (auto* p : all) p->playSpeed = std::min(value, 10.0f);
						return all.front()->playSpeed;
					case Action::Alive: {
						size_t alive = 0;
						for (auto* p : all) alive += static_cast<size_t>(std::count_if(p->particles.begin(), p->particles.end(),
							[](const Fox::Scene::Particle& particle) { return particle.alive; }));
						return static_cast<float>(alive);
					}
					case Action::SetSetting: {
						ParticleComponent* target = own ? own : (all.empty() ? nullptr : all.front());
						if (!target || name.empty()) return 0.0f;
						std::string error;
						const std::string patch = "{\"" + name + "\":" + (text && text[0] ? text : "null") + "}";
						if (!Fox::Scene::PatchParticleSettings(*target, patch, error)) {
							std::cout << "Scripts: Particles.Set(\"" << name << "\"): " << error << "\n";
							return 0.0f;
						}
						return 1.0f;
					}
					case Action::GetSetting: {
						const ParticleComponent* target = own ? own : (all.empty() ? nullptr : all.front());
						if (!target) return -1.0f;
						const nlohmann::json settings = nlohmann::json::parse(Fox::Scene::ParticleSettingsJson(*target));
						if (!settings.contains(name)) return -1.0f;
						return static_cast<float>(CopyText(settings[name].dump(), buffer, capacity));
					}
					case Action::UseEffect: {
						ParticleComponent* target = own ? own : (all.empty() ? nullptr : all.front());
						Fox::Scene::Particles::Effect effect;
						std::string error;
						if (!text || !Fox::Scene::Particles::Find(text, effect, error)) {
							std::cout << "Scripts: Particles.Use: " << error << "\n";
							return 0.0f;
						}
						if (!target) {
							target = &registry.Add<ParticleComponent>(e, effect.emitters.front().settings);
						}
						else {
							*target = effect.emitters.front().settings;
						}
						scene->MarkStructureChanged();
						return 1.0f;
					}
					default:
						return 0.0f;
					}
				}

				static uint64_t SpawnEffect(const char* name, const float* position, uint64_t parent) {
					if (!scene || !name) return 0;
					Fox::Scene::Particles::Effect effect;
					std::string error;
					if (!Fox::Scene::Particles::Find(name, effect, error)) {
						std::cout << "Scripts: Effects.Spawn: " << error << "\n";
						return 0;
					}
					const glm::vec3 at = position ? glm::vec3(position[0], position[1], position[2]) : glm::vec3(0.0f);
					const Entity root = scene->AddParticleEffect(effect, at);
					Entity p;
					if (Valid(parent, p)) Graph().SetParent(root, p, true);
					return Id(root);
				}

				static int32_t TextFont(uint64_t id, const char* set, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e)) return CopyText(std::string(), buffer, capacity);
					auto* text = Graph().GetRegistry().TryGet<Fox::Scene::TextComponent>(e);
					if (!text) return CopyText(std::string(), buffer, capacity);
					if (set) {
						std::string font = set;
						std::replace(font.begin(), font.end(), '\\', '/');
						// A bare name: the font of that name in Fonts/ (or its subfolders)
						if (!font.empty() && font.find('/') == std::string::npos) {
							for (const std::string& file : Fox::Text::ListFonts()) {
								const size_t slash = file.find_last_of('/');
								if (file.substr(slash == std::string::npos ? 0 : slash + 1) == font) { font = file; break; }
							}
						}
						text->font = font;
					}
					return CopyText(text->font.empty() ? Fox::Text::DefaultFont() : text->font, buffer, capacity);
				}

				static int32_t ListFonts(char* buffer, int32_t capacity) {
					std::string list;
					for (const std::string& file : Fox::Text::ListFonts()) list += file + "\n";
					return CopyText(list, buffer, capacity);
				}

				static int32_t ListEffects(char* buffer, int32_t capacity) {
					std::string list;
					for (const auto& effect : Fox::Scene::Particles::BuiltIn()) list += effect.name + "\n";
					for (const auto& file : Fox::Scene::Particles::ListFiles()) list += file + "\n";
					return CopyText(list, buffer, capacity);
				}

				static int32_t GetMaterialFile(uint64_t id, int32_t slot, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e)) return 0;
					const auto* component = Graph().GetRegistry().TryGet<Fox::Scene::MaterialComponent>(e);
					if (!component) return 0;
					const std::string& file = slot < 0 ? component->material : component->For(static_cast<size_t>(slot));
					if (!buffer || capacity <= 0) return static_cast<int32_t>(file.size());
					const int32_t length = std::min(static_cast<int32_t>(file.size()), capacity - 1);
					std::memcpy(buffer, file.data(), length);
					buffer[length] = 0;
					return length;
				}

				static int32_t UIClicked(uint64_t id) {
					Entity e;
					if (!Valid(id, e)) return 0;
					const auto* button = Graph().GetRegistry().TryGet<Fox::Scene::UIButtonComponent>(e);
					return button && button->clicked ? 1 : 0;
				}

				static float UIControl(uint64_t id, int32_t action, float* xy) {
					using Action = Fox::Scripting::UIAction;
					Entity e;
					if (!Valid(id, e) || !xy) return 0.0f;
					Fox::Scene::UILayout* layout = Fox::UI::ElementLayout(*scene, e);
					if (!layout) return 0.0f;
					auto& registry = Graph().GetRegistry();
					auto* draggable = registry.TryGet<Fox::Scene::UIDraggableComponent>(e);
					glm::vec2 position, size;
					switch (static_cast<Action>(action)) {
					case Action::GetOffset: xy[0] = layout->offset.x; xy[1] = layout->offset.y; return 1.0f;
					case Action::SetOffset: layout->offset = glm::vec2(xy[0], xy[1]); return 1.0f;
					case Action::GetPosition:
						if (!Fox::UI::ElementRect(e, position, size)) return 0.0f;
						xy[0] = position.x; xy[1] = position.y;
						return 1.0f;
					case Action::SetPosition: return Fox::UI::MoveElement(*scene, e, glm::vec2(xy[0], xy[1])) ? 1.0f : 0.0f;
					case Action::GetSize:
						if (!Fox::UI::ElementRect(e, position, size)) return 0.0f;
						xy[0] = size.x; xy[1] = size.y;
						return 1.0f;
					case Action::Contains: return Fox::UI::ElementContains(e, glm::vec2(xy[0], xy[1])) ? 1.0f : 0.0f;
					case Action::Draggable:
						if (xy[0] > 0.0f && !draggable) draggable = &registry.Add<Fox::Scene::UIDraggableComponent>(e);
						if (xy[0] >= 0.0f && draggable) draggable->enabled = xy[0] > 0.0f;
						return draggable && draggable->enabled ? 1.0f : 0.0f;
					case Action::Dragging: return draggable && draggable->dragging ? 1.0f : 0.0f;
					case Action::DragStarted: return draggable && draggable->started ? 1.0f : 0.0f;
					case Action::Dropped: return draggable && draggable->dropped ? 1.0f : 0.0f;
					case Action::SetSize: layout->size = glm::vec2(xy[0], xy[1]); return 1.0f;
					}
					return 0.0f;
				}

				// Scenes
				static int32_t LoadScene(const char* file, const char* at, int32_t keep, float fade, const char* text, const char* picture) {
					MainRayTracingScene::SceneRequest request;
					request.file = file ? file : "";
					request.at = at ? at : "";
					request.keep = keep != 0;
					request.fade = fade;
					request.text = text ? text : "";
					request.picture = picture ? picture : "";
					std::string error;
					if (!scene->RequestScene(request, error)) {
						Log(2, ("Scene.Load: " + error).c_str());
						return 0;
					}
					return 1;
				}
				static int32_t SceneControl(int32_t action, uint64_t id, const char* file) {
					using Fox::Scripting::SceneAction;
					Entity e;
					const std::string name = file ? file : "";
					switch (static_cast<SceneAction>(action)) {
					case SceneAction::Keep:
					case SceneAction::DontKeep:
						if (!Valid(id, e)) return 0;
						scene->KeepEntity(e, static_cast<SceneAction>(action) == SceneAction::Keep);
						return 1;
					case SceneAction::IsKept: return Valid(id, e) && scene->IsEntityKept(e) ? 1 : 0;
					case SceneAction::IsLoading: return scene->IsSwitchingScene() ? 1 : 0;
					case SceneAction::IsWaiting: return scene->IsSceneWaiting(name) ? 1 : 0;
					case SceneAction::Forget: scene->ForgetScene(name); return 1;
					}
					return 0;
				}
				// 0 set the strength (a; below 0: the scene's), 1 set the centre (a, b; a below 0: the scene's), 2 the strength
				// now, 3 and 4 the centre's x and y now; 5 set the view (a; below 0: the editor's), 6 the view set (-1 none);
				// 7 set the tone mapping (a: a ToneMapper; below 0: the scene's), 8 the tone mapping now
				static float BehaviorControl(uint64_t id, int32_t action, const char* name, float value) {
					Entity e;
					if (!Valid(id, e)) return 0.0f;
					if (action == 6) return Graph().GetRegistry().Has<Fox::Scene::BehaviorTreeComponent>(e) ? 1.0f : 0.0f;
					return scene->BehaviorControl(e, action, name ? name : "", value);
				}
				static int32_t GetBehaviorActive(uint64_t id, char* buffer, int32_t capacity) {
					Entity e;
					if (!Valid(id, e) || capacity <= 0) return 0;
					const auto* tree = Graph().GetRegistry().TryGet<Fox::Scene::BehaviorTreeComponent>(e);
					const std::string text = tree ? tree->active : std::string();
					const int32_t length = static_cast<int32_t>(std::min<size_t>(text.size(), static_cast<size_t>(capacity - 1)));
					std::memcpy(buffer, text.data(), length);
					buffer[length] = 0;
					return length;
				}
				static int32_t SetOutline(uint64_t id, const float* color3, float strength, float width) {
					Entity e;
					if (!Valid(id, e) || !color3) return 0;
					auto& registry = Graph().GetRegistry();
					int32_t count = 0;
					std::vector<Entity> stack{ e };
					while (!stack.empty()) {
						const Entity entity = stack.back();
						stack.pop_back();
						if (auto* mesh = registry.TryGet<MeshComponent>(entity)) {
							mesh->outlineColor = glm::clamp(glm::vec3(color3[0], color3[1], color3[2]), 0.0f, 1.0f);
							mesh->outlineStrength = std::clamp(strength, 0.0f, 1.0f);
							mesh->outlineWidth = std::clamp(width, 2.0f, 60.0f);
							count++;
						}
						const auto& children = Graph().GetChildren(entity);
						stack.insert(stack.end(), children.begin(), children.end());
					}
					return count;
				}
				static float GraphicsControl(int32_t action, float value) {
					return scene && scene->graphicsControl ? scene->graphicsControl(action, value) : 0.0f;
				}
				static float SceneMemory(const char* file, int32_t quality, int32_t resolution, int32_t part) {
					return scene && scene->sceneMemory && file ? scene->sceneMemory(file, quality, resolution, part) : -1.0f;
				}
				static float ZoomBlurControl(int32_t action, float a, float b) {
					auto& input = scene->GetScriptInput();
					const auto& image = scene->environment.image;
					switch (action) {
					case 0: input.zoomBlur = a < 0.0f ? -1.0f : std::min(a, 1.0f); return input.zoomBlur;
					case 1:
						input.zoomBlurCenterSet = a >= 0.0f;
						input.zoomBlurCenter = glm::vec2(a, b);
						return 1.0f;
					case 2: return input.zoomBlur >= 0.0f ? input.zoomBlur : image.zoomBlur;
					case 3: return input.zoomBlurCenterSet ? input.zoomBlurCenter.x : image.zoomBlurCenterX;
					case 4: return input.zoomBlurCenterSet ? input.zoomBlurCenter.y : image.zoomBlurCenterY;
					case 5: input.view = a < 0.0f ? -1 : std::min(static_cast<int>(a), 2); return static_cast<float>(input.view);
					case 6: return static_cast<float>(input.view);
					case 7:
						input.toneMapper = a < 0.0f ? -1
							: std::min(static_cast<int>(a), static_cast<int>(Fox::Graphics::Vulkan::PostProcessor::ToneMapper::Count) - 1);
						return static_cast<float>(input.toneMapper);
					case 8: return static_cast<float>(input.toneMapper >= 0 ? input.toneMapper : static_cast<int>(image.toneMapper));
					}
					return 0.0f;
				}

				static int32_t GetSceneFile(char* buffer, int32_t capacity) {
					const std::string& file = scene->GetScenePath();
					if (buffer && capacity > 0) {
						const size_t length = std::min(file.size(), static_cast<size_t>(capacity - 1));
						std::memcpy(buffer, file.data(), length);
						buffer[length] = 0;
					}
					return static_cast<int32_t>(file.size());
				}

				static uint64_t UIElement(int32_t what, uint64_t id, const float* xy) {
					Entity e{};
					const bool valid = Valid(id, e);
					Entity found{};
					if (what == 0 && xy) found = Fox::UI::ElementAt(*scene, glm::vec2(xy[0], xy[1]), valid ? e : Entity{});
					else if (what == 1 && valid) {
						if (const auto* draggable = Graph().GetRegistry().TryGet<Fox::Scene::UIDraggableComponent>(e)) found = draggable->droppedOn;
					}
					else if (what == 2) found = Fox::UI::DraggedElement();
					return Graph().IsValid(found) ? Id(found) : 0;
				}

				static int32_t LayerFromName(const char* name) {
					if (!name) return -1;
					for (int i = 0; i < PhysicsWorld::LAYER_COUNT; i++) {
						if (scene->environment.layers.Name(i) == name) return i;
					}
					return -1;
				}
			};

			namespace {
				// The Inspector's field values as a JSON object, for the scripting host
				std::string FieldsJson(const std::map<std::string, std::string>& fields) {
					nlohmann::json j = nlohmann::json::object();
					for (const auto& [name, value] : fields) {
						j[name] = value;
					}
					return j.dump();
				}
			}

			void MainRayTracingScene::InitializeScripts() {
				ScriptBindings::scene = this;
				Fox::Scripting::NativeApi api{};
				api.Log = ScriptBindings::Log;
				api.FindEntity = ScriptBindings::FindEntity;
				api.IsValid = ScriptBindings::IsValid;
				api.GetName = ScriptBindings::GetName;
				api.SetName = ScriptBindings::SetName;
				api.GetActive = ScriptBindings::GetActive;
				api.SetActive = ScriptBindings::SetActive;
				api.GetParent = ScriptBindings::GetParent;
				api.SetParent = ScriptBindings::SetParent;
				api.GetChildren = ScriptBindings::GetChildren;
				api.GetTransform = ScriptBindings::GetTransform;
				api.SetTransform = ScriptBindings::SetTransform;
				api.CreateEntity = ScriptBindings::CreateEntity;
				api.Spawn = ScriptBindings::Spawn;
				api.Duplicate = ScriptBindings::Duplicate;
				api.Destroy = ScriptBindings::Destroy;
				api.HasComponent = ScriptBindings::HasComponent;
				api.AddComponent = ScriptBindings::AddComponent;
				api.RemoveComponent = ScriptBindings::RemoveComponent;
				api.GetProperty = ScriptBindings::GetProperty;
				api.SetProperty = ScriptBindings::SetProperty;
				api.AddImpulse = ScriptBindings::AddImpulse;
				api.AddScript = ScriptBindings::AddScript;
				api.SetNavTarget = ScriptBindings::SetNavTarget;
				api.Raycast = ScriptBindings::Raycast;
				api.GetKey = ScriptBindings::GetKey;
				api.GetMouseButton = ScriptBindings::GetMouseButton;
				api.GetMouse = ScriptBindings::GetMouse;
				api.GetTime = ScriptBindings::GetTime;
				api.GetGameCamera = ScriptBindings::GetGameCamera;
				api.RaycastAll = ScriptBindings::RaycastAll;
				api.ShapeCast = ScriptBindings::ShapeCast;
				api.Overlap = ScriptBindings::Overlap;
				api.GetLayerName = ScriptBindings::GetLayerName;
				api.LayerFromName = ScriptBindings::LayerFromName;
				api.GetAction = ScriptBindings::GetAction;
				api.GetAxis = ScriptBindings::GetAxis;
				api.PlaySound = ScriptBindings::PlaySound;
				api.StopSound = ScriptBindings::StopSound;
				api.SoundIsPlaying = ScriptBindings::SoundIsPlaying;
				api.SetSoundParameter = ScriptBindings::SetSoundParameter;
				api.PlayMusic = ScriptBindings::PlayMusic;
				api.StopMusic = ScriptBindings::StopMusic;
				api.GetBusVolume = ScriptBindings::GetBusVolume;
				api.SetBusVolume = ScriptBindings::SetBusVolume;
				api.EntitySound = ScriptBindings::EntitySound;
				api.SetSoundFile = ScriptBindings::SetSoundFile;
				api.SetText = ScriptBindings::SetText;
				api.PlayUIAnimation = ScriptBindings::PlayUIAnimation;
				api.UIClicked = ScriptBindings::UIClicked;
				api.SetUIState = ScriptBindings::SetUIState;
				api.GetUIState = ScriptBindings::GetUIState;
				api.CameraPathControl = ScriptBindings::CameraPathControl;
				api.ScreenToRay = ScriptBindings::ScreenToRay;
				api.WorldToScreen = ScriptBindings::WorldToScreen;
				api.GetScreenSize = ScriptBindings::GetScreenSize;
				api.DamageDestructible = ScriptBindings::DamageDestructible;
				api.Explode = ScriptBindings::Explode;
				api.DestructibleControl = ScriptBindings::DestructibleControl;
				api.AnimatorControl = ScriptBindings::AnimatorControl;
				api.GetAnimatorName = ScriptBindings::GetAnimatorName;
				api.GetJointTransform = ScriptBindings::GetJointTransform;
				api.PointerOverUI = ScriptBindings::PointerOverUI;
				api.PointerFree = ScriptBindings::PointerFree;
				api.IKControl = ScriptBindings::IKControl;
				api.MorphControl = ScriptBindings::MorphControl;
				api.CutsceneControl = ScriptBindings::CutsceneControl;
				api.GetPlayingCutscene = ScriptBindings::GetPlayingCutscene;
				api.CursorControl = ScriptBindings::CursorControl;
				api.MaterialControl = ScriptBindings::MaterialControl;
				api.GetMaterialFile = ScriptBindings::GetMaterialFile;
				api.ParticleControl = ScriptBindings::ParticleControl;
				api.SpawnEffect = ScriptBindings::SpawnEffect;
				api.ListEffects = ScriptBindings::ListEffects;
				api.TimeOfDayControl = ScriptBindings::TimeOfDayControl;
				api.TextFont = ScriptBindings::TextFont;
				api.ListFonts = ScriptBindings::ListFonts;
				api.UIControl = ScriptBindings::UIControl;
				api.UIElement = ScriptBindings::UIElement;
				api.LoadScene = ScriptBindings::LoadScene;
				api.SceneControl = ScriptBindings::SceneControl;
				api.GetSceneFile = ScriptBindings::GetSceneFile;
				api.GridCullControl = ScriptBindings::GridCullControl;
				api.GpuTime = ScriptBindings::GpuTime;
				api.ZoomBlurControl = ScriptBindings::ZoomBlurControl;
				api.BehaviorControl = ScriptBindings::BehaviorControl;
				api.GetBehaviorActive = ScriptBindings::GetBehaviorActive;
				api.SetOutline = ScriptBindings::SetOutline;
				api.GraphicsControl = ScriptBindings::GraphicsControl;
				api.SceneMemory = ScriptBindings::SceneMemory;

				// The game's named input
				std::string inputError;
				if (!inputActions.Load(Fox::Input::InputActions::FILE, inputError)) {
					std::cout << "Input: " << inputError << " (using the defaults)\n";
					inputActions = Fox::Input::InputActions::Defaults();
				}

				scripts = std::make_unique<Fox::Scripting::ScriptHost>();
				if (!scripts->Initialize("Scripts", api)) {
					scriptsError = scripts->GetError();
					std::cout << "Scripts: off (" << scriptsError << ")\n";
				}
			}

			void MainRayTracingScene::UpdateScripts(float step) {
				Fox::Scripting::ScriptHost* host = GetScripts();
				if (!host) {
					return;
				}
				auto& registry = graph.GetRegistry();

				// Scripts that stopped belonging: their entity or script gone, or switched off
				for (auto it = runningScripts.begin(); it != runningScripts.end();) {
					const auto [instance, entity] = *it;
					bool keep = false;
					if (graph.IsValid(entity)) {
						if (const ScriptComponent* component = registry.TryGet<ScriptComponent>(entity); component && component->enabled) {
							keep = std::any_of(component->scripts.begin(), component->scripts.end(),
								[instance](const ScriptComponent::Entry& entry) { return entry.instance == instance; });
						}
					}
					if (!keep) {
						host->DestroyInstance(instance);
						it = runningScripts.erase(it);
					}
					else {
						++it;
					}
				}

				// Scripts not running yet (play just started, or added since): they start before their first update
				registry.Each<ScriptComponent>([&](Entity entity, ScriptComponent& component) {
					if (!component.enabled) {
						return;
					}
					for (auto& entry : component.scripts) {
						if (entry.instance == 0 && !entry.className.empty()) {
							entry.instance = host->CreateInstance(ScriptBindings::Id(entity), entry.className, FieldsJson(entry.fields));
							if (entry.instance == 0) {
								entry.instance = -1; // Not tried again until play starts again (or the scripts reload)
							}
							else {
								runningScripts[entry.instance] = entity;
							}
						}
					}
				});

				if (step > 0.0f) {
					host->Update(step);
				}
			}

			void MainRayTracingScene::DispatchContacts(const std::vector<Fox::Scene::PhysicsWorld::ContactEvent>& events) {
				Fox::Scripting::ScriptHost* host = GetScripts();
				if (!host || events.empty()) {
					return;
				}
				auto hasScripts = [&](Entity entity) {
					const ScriptComponent* component = graph.IsValid(entity) ? graph.GetRegistry().TryGet<ScriptComponent>(entity) : nullptr;
					return component && component->enabled && !component->scripts.empty();
				};
				for (const auto& event : events) {
					const Entity a = ScriptBindings::EntityOfBody(event.bodyA);
					const Entity b = ScriptBindings::EntityOfBody(event.bodyB);
					using Kind = Fox::Scripting::ContactKind;
					const Kind kind = event.trigger ? (event.begin ? Kind::TriggerEnter : Kind::TriggerExit)
						: (event.begin ? Kind::CollisionEnter : Kind::CollisionExit);
					// Each side: the normal points away from the other (event.normal runs from A to B)
					auto send = [&](Entity self, Entity other, const glm::vec3& normal) {
						if (!hasScripts(self)) return;
						const float data[7] = { event.point.x, event.point.y, event.point.z, normal.x, normal.y, normal.z, event.speed };
						host->Contact(ScriptBindings::Id(self), static_cast<int32_t>(kind), ScriptBindings::Id(other), data);
					};
					send(a, b, -event.normal);
					send(b, a, event.normal);
				}
			}

			void MainRayTracingScene::StopScripts() {
				if (Fox::Scripting::ScriptHost* host = GetScripts()) {
					host->StopAll();
				}
				runningScripts.clear();
				scriptInput.pointerFree = false;
				scriptInput.cursorSet = false;
				scriptInput.cursorImage.clear();
				scriptInput.cursorHidden = false;
				scriptInput.zoomBlur = -1.0f;
				scriptInput.zoomBlurCenterSet = false;
				scriptInput.view = -1;
				scriptInput.toneMapper = -1;
				graph.GetRegistry().Each<ScriptComponent>([](Entity, ScriptComponent& component) {
					for (auto& entry : component.scripts) {
						entry.instance = 0;
					}
				});
			}
		}
	}
}
