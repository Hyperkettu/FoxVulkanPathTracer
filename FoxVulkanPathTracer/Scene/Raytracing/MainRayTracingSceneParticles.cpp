#include "FoxRenderer.h"

// Custom particle emitters (ParticleComponent::Effect::Custom, Scene/ECS/Components.h), particle effects as assets
// (Scene/Particles/ParticleEffects.h: built-in presets and effect files, one entity or a root with an emitter entity
// each), and fire's volumetric flames (Shaders/volumes.slang).
//
// A custom emitter is a set of modules: born on a shape (in the entity's own axes, or around the camera), thrown along
// a direction within a cone or outwards from the centre; moved by gravity or buoyancy, drag towards the wind,
// curl-noise turbulence (divergence free: it swirls without bunching up), a vortex around the entity's up axis and an
// attraction to it; coloured, faded and sized over their life by keys; drawn as quads facing the camera, stretched
// along their motion, lying flat or tumbling, with a flipbook image. Their alpha is soft (stochastic: each ray sees
// a particle with the probability of its opacity, so they blend in any order) and their own colour and opacity ride
// in each quad's vertices (Shaders/common.slang, PARTICLE_TINTED). Lit particles (smoke) get rounded normals, so a
// flat quad shades like a puff.

#include "FoxVulkanPathTracer/Scene/Particles/ParticleEffects.h"

#include <cstring>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using P = Fox::Scene::ParticleComponent;

				// Linear 0..1 red, green and blue, 8 bits each, as a whole number in a float (Shaders/common.slang,
				// UnpackParticleColor): exact, and never a NaN's bit pattern
				float PackColor(glm::vec3 c) {
					c = glm::clamp(c, glm::vec3(0.0f), glm::vec3(1.0f));
					const uint32_t r = static_cast<uint32_t>(c.r * 255.0f + 0.5f);
					const uint32_t g = static_cast<uint32_t>(c.g * 255.0f + 0.5f);
					const uint32_t b = static_cast<uint32_t>(c.b * 255.0f + 0.5f);
					return static_cast<float>(r + (g << 8) + (b << 16));
				}

				glm::vec4 ColorAt(const std::vector<P::ColorKey>& keys, float t, const glm::vec3& fallback) {
					if (keys.empty()) return glm::vec4(fallback, 1.0f);
					if (t <= keys.front().t) return keys.front().color;
					for (size_t i = 1; i < keys.size(); i++) {
						if (t <= keys[i].t) {
							const float span = std::max(keys[i].t - keys[i - 1].t, 1e-6f);
							return glm::mix(keys[i - 1].color, keys[i].color, (t - keys[i - 1].t) / span);
						}
					}
					return keys.back().color;
				}

				float SizeAt(const std::vector<P::SizeKey>& keys, float t) {
					if (keys.empty()) return 1.0f;
					if (t <= keys.front().t) return keys.front().size;
					for (size_t i = 1; i < keys.size(); i++) {
						if (t <= keys[i].t) {
							const float span = std::max(keys[i].t - keys[i - 1].t, 1e-6f);
							return glm::mix(keys[i - 1].size, keys[i].size, (t - keys[i - 1].t) / span);
						}
					}
					return keys.back().size;
				}

				// A colour's hue turned by turns (0..1) about the grey axis
				glm::vec3 TurnHue(const glm::vec3& c, float turns) {
					if (turns == 0.0f) return c;
					const float angle = turns * glm::two_pi<float>();
					const float cosA = std::cos(angle), sinA = std::sin(angle);
					const glm::vec3 k(0.57735026f);
					const glm::vec3 turned = c * cosA + glm::cross(k, c) * sinA + k * glm::dot(k, c) * (1.0f - cosA);
					return glm::max(turned, glm::vec3(0.0f));
				}

				glm::vec3 Hue(float h) {
					const glm::vec3 c = glm::clamp(glm::abs(glm::mod(h * 6.0f + glm::vec3(0.0f, 4.0f, 2.0f), 6.0f) - 3.0f) - 1.0f, 0.0f, 1.0f);
					return glm::mix(glm::vec3(1.0f), c, 0.85f);
				}

				// Curl of a field of sines: divergence-free swirls (eddies of about scale metres), drifting with time
				glm::vec3 Curl(glm::vec3 p, float time) {
					glm::vec3 sum(0.0f);
					float amplitude = 1.0f, f = 1.0f;
					for (int octave = 0; octave < 2; octave++) {
						const float t1 = 0.9f * time + 1.7f * octave, t2 = 1.1f * time + 4.1f * octave, t3 = 0.7f * time + 2.9f * octave;
						const glm::vec3 q = p * f + glm::vec3(3.1f, 7.3f, 1.9f) * static_cast<float>(octave);
						// A = (sin(y + t1) cos z, sin(z + t2) cos x, sin(x + t3) cos y); curl A
						const float dAz_dy = -std::sin(q.x + t3) * std::sin(q.y);
						const float dAy_dz = std::cos(q.z + t2) * std::cos(q.x);
						const float dAx_dz = -std::sin(q.y + t1) * std::sin(q.z);
						const float dAz_dx = std::cos(q.x + t3) * std::cos(q.y);
						const float dAy_dx = -std::sin(q.z + t2) * std::sin(q.x);
						const float dAx_dy = std::cos(q.y + t1) * std::cos(q.z);
						sum += amplitude * glm::vec3(dAz_dy - dAy_dz, dAx_dz - dAz_dx, dAy_dx - dAx_dy);
						amplitude *= 0.5f;
						f *= 2.3f;
					}
					return sum * 0.6f;
				}
			}

			std::string MainRayTracingScene::CustomParticleLook(const Fox::Scene::ParticleComponent& emitter) {
				if (emitter.effect == P::Effect::Fire) {
					return emitter.volumetric ? "volumetric" : "sprites"; // Its sprites glow less beside a volumetric flame
				}
				if (emitter.effect != P::Effect::Custom) {
					return std::string();
				}
				return std::to_string(static_cast<int>(emitter.look)) + "|" + emitter.sprite + "|" + (emitter.softAlpha ? "s" : "h")
					+ (emitter.castShadows ? "c" : "n") + "|" + std::to_string(emitter.roughness);
			}

			bool MainRayTracingScene::MakeCustomParticleMaterial(const Fox::Scene::ParticleComponent& emitter, Fox::Graphics::Vulkan::Material& material,
				std::string& problem) {
				material = Fox::Graphics::Vulkan::Material{};
				material.layerMaterial = -3; // Particles (Shaders/common.slang): colour, opacity, brightness per particle
				const bool glows = emitter.look == P::Look::Glow || emitter.look == P::Look::Heat;
				// Glowing: black but for its glow; lit and liquid: white (their colour is the particle's own)
				const float base = glows ? 0.0f : 1.0f;
				material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = base;
				material.baseColor[3] = 1.0f;
				const float emissive = glows ? 1.0f : 0.0f;
				material.emissive[0] = material.emissive[1] = material.emissive[2] = emissive;
				material.roughness = emitter.look == P::Look::Liquid ? std::clamp(emitter.roughness, 0.02f, 1.0f) : std::clamp(emitter.roughness, 0.05f, 1.0f);
				material.metallic = 0.0f;
				material.specularWeight = emitter.look == P::Look::Liquid ? 1.0f : emitter.look == P::Look::Lit ? 0.2f : 0.0f;
				if (!emitter.sprite.empty()) {
					material.baseColorTexture = textureLibrary->Texture(emitter.sprite, true);
					if (material.baseColorTexture < 0) {
						problem = "cannot read " + emitter.sprite;
						return false;
					}
					if (glows) {
						material.emissiveTexture = material.baseColorTexture;
					}
				}
				// Soft: negative (each point there with the probability of its alpha); else cut out
				material.alphaCutoff = emitter.softAlpha ? -0.3f : 0.3f;
				return true;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddParticleEffect(const Fox::Scene::Particles::Effect& effect, const glm::vec3& position) {
				if (effect.emitters.empty()) {
					return Entity{};
				}
				const bool single = effect.emitters.size() == 1 && effect.emitters[0].offset == glm::vec3(0.0f)
					&& effect.emitters[0].rotation == glm::vec3(0.0f);
				const Entity root = graph.CreateEntity(effect.name.empty() ? "Effect" : effect.name);
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(root, transform);
				if (single) {
					graph.GetRegistry().Add<Fox::Scene::ParticleComponent>(root, effect.emitters[0].settings);
				}
				else {
					for (const Fox::Scene::Particles::Emitter& part : effect.emitters) {
						// A child named like its effect would make the name ambiguous for scripts and tools
						std::string childName = part.name.empty() ? "Emitter" : part.name;
						if (childName == graph.GetName(root)) {
							childName += " emitter";
						}
						const Entity child = graph.CreateEntity(childName, root);
						Fox::Scene::Transform local;
						local.position = part.offset;
						local.rotation = glm::quat(glm::radians(part.rotation));
						graph.SetLocalTransform(child, local);
						graph.GetRegistry().Add<Fox::Scene::ParticleComponent>(child, part.settings);
					}
				}
				return root; // Its emitters are placed by UpdateParticles: on spare surfaces, or with a rebuild
			}

			namespace {
				// The spare particle surfaces each rebuild reserves (particles each), and spare lights
				// Mostly small: an effect is several emitters, of tens of particles each, and a few spells at once are dozens
				struct SlotSize { uint32_t particles, count; };
				constexpr SlotSize PARTICLE_SLOT_SIZES[] = { { 128, 48 }, { 256, 12 }, { 512, 8 }, { 1024, 5 }, { 2048, 2 }, { 4096, 1 } };
				constexpr uint32_t MAX_SLOT_PARTICLES = 4096;
				constexpr size_t SPARE_PARTICLE_LIGHTS = 64;
				constexpr uint32_t MAX_EXTRA_PARTICLE_SLOTS = 54; // Of 1024 particles each
				constexpr float MAX_PARTICLE_WAIT = 5.0f; // Seconds an emitter waits for a spare while playing, before a rebuild

				Fox::Graphics::Vulkan::Light DarkLight() {
					Fox::Graphics::Vulkan::Light light{};
					light.type = 1; // Point
					light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
					light.area = 0.1f;
					return light;
				}

				std::vector<Fox::Graphics::Vulkan::Vertex> HiddenQuads(uint32_t count) {
					std::vector<Fox::Graphics::Vulkan::Vertex> quads(static_cast<size_t>(count) * 4);
					const float hidden = std::numeric_limits<float>::quiet_NaN();
					for (Fox::Graphics::Vulkan::Vertex& v : quads) {
						v = Fox::Graphics::Vulkan::Vertex{};
						v.position[0] = v.position[1] = v.position[2] = hidden;
						v.position[3] = 1.0f;
					}
					return quads;
				}
			}

			void MainRayTracingScene::ReserveParticleSlots() {
				particleSlots.clear();
				spareParticleLights.clear();
				// A stand-in look: alpha tested like every particle look, so the surface's structures suit any of them
				// (its material is replaced when an emitter takes it)
				Fox::Graphics::Vulkan::Material material;
				material.layerMaterial = -3;
				material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = 0.0f;
				material.baseColor[3] = 1.0f;
				material.roughness = 1.0f;
				material.metallic = 0.0f;
				material.specularWeight = 0.0f;
				material.alphaCutoff = -0.3f;
				std::vector<uint32_t> sizes;
				for (const SlotSize& size : PARTICLE_SLOT_SIZES) sizes.insert(sizes.end(), size.count, size.particles);
				sizes.insert(sizes.end(), extraParticleSlots, 1024u);
				for (uint32_t capacity : sizes) {
					std::vector<uint32_t> indices;
					indices.reserve(static_cast<size_t>(capacity) * 6);
					for (uint32_t i = 0; i < capacity; i++) {
						const uint32_t b = i * 4;
						indices.insert(indices.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
					}
					ParticleSlot slot;
					slot.surface = AddSimulatedSurface(HiddenQuads(capacity), indices, material, "Particles (spare)");
					slot.capacity = capacity;
					SetObjectMask(GetSurfaceObject(slot.surface), INSTANCE_MASK_EFFECT); // Glows; casts no shadow
					particleSlots.push_back(std::move(slot));
				}
				objectEntities.resize(GetObjectCount());
				for (size_t i = 0; i < SPARE_PARTICLE_LIGHTS + 4 * extraParticleSlots; i++) {
					spareParticleLights.push_back(RayTracingScene::AddLight(DarkLight()));
				}
			}

			int MainRayTracingScene::ParticleSlotOf(size_t surface) const {
				for (size_t i = 0; i < particleSlots.size(); i++) {
					if (particleSlots[i].surface == surface) {
						return static_cast<int>(i);
					}
				}
				return -1;
			}

			bool MainRayTracingScene::OwnsParticleSurface(Entity entity, const Fox::Scene::ParticleComponent& emitter) const {
				if (emitter.surface == SIZE_MAX || emitter.surface >= GetSurfaceCount()) {
					return false;
				}
				const size_t object = GetSurfaceObject(emitter.surface);
				return object < objectEntities.size() && objectEntities[object] == entity;
			}

			void MainRayTracingScene::ClearParticleSurface(size_t surface, uint32_t capacity) {
				const std::vector<Fox::Graphics::Vulkan::Vertex> quads = HiddenQuads(capacity);
				UpdateSurfaceVertices(surface, 0, quads.data(), static_cast<uint32_t>(quads.size()));
				MarkSurfaceDeformed(surface, true);
			}

			void MainRayTracingScene::ReleaseParticles(Entity entity, Fox::Scene::ParticleComponent& emitter) {
				if (OwnsParticleSurface(entity, emitter)) {
					const int slot = ParticleSlotOf(emitter.surface);
					ClearParticleSurface(emitter.surface, slot >= 0 ? particleSlots[slot].capacity : emitter.capacity);
					// Its lights, dark, for the next emitter (a slot's are its emitter's)
					auto handBack = [this](size_t light) {
						SetLight(light, DarkLight());
						spareParticleLights.push_back(light);
					};
					if (slot >= 0) {
						for (size_t light : particleSlots[slot].lights) handBack(light);
						particleSlots[slot].lights.clear();
						particleSlots[slot].used = false;
						particleSlots[slot].owner = Entity{};
					}
					else {
						for (size_t light : emitter.lights) handBack(light);
						for (size_t light : emitter.particleLightIndices) handBack(light);
					}
					// A surface of its own (from the rebuild) stays empty until the next one; a spare is free again
					objectEntities[GetSurfaceObject(emitter.surface)] = Entity{};
				}
				emitter.surface = SIZE_MAX;
				emitter.lights.clear();
				emitter.particleLightIndices.clear();
				for (Fox::Scene::Particle& p : emitter.particles) p.alive = false;
				emitter.idle = true;
			}

			bool MainRayTracingScene::PlaceParticlesLive(Entity entity, Fox::Scene::ParticleComponent& emitter) {
				using Effect = Fox::Scene::ParticleComponent::Effect;
				uint32_t wanted = std::clamp<uint32_t>(emitter.maxParticles, 1, 16384);
				const bool owns = OwnsParticleSurface(entity, emitter);
				const int ownSlot = owns ? ParticleSlotOf(emitter.surface) : -1;
				const uint32_t ownCapacity = !owns ? 0 : ownSlot >= 0 ? particleSlots[ownSlot].capacity : emitter.capacity;

				// Where: its own surface while it has room, else the smallest free spare that does
				int slot = -1;
				size_t surface = SIZE_MAX;
				uint32_t capacity = 0;
				if (owns && wanted <= ownCapacity) {
					slot = ownSlot;
					surface = emitter.surface;
					capacity = ownCapacity;
				}
				else {
					for (size_t i = 0; i < particleSlots.size(); i++) {
						const ParticleSlot& candidate = particleSlots[i];
						if (!candidate.used && candidate.capacity >= wanted && (slot < 0 || candidate.capacity < capacity)) {
							slot = static_cast<int>(i);
							capacity = candidate.capacity;
						}
					}
					if (slot < 0) {
						// None free (or none big enough): the next rebuild reserves more spares
						const bool fits = wanted <= MAX_SLOT_PARTICLES;
						if (fits && emitter.waited <= 0.0f) {
							extraParticleSlots = std::min(MAX_EXTRA_PARTICLE_SLOTS, extraParticleSlots * 2 + 4);
						}
						// Edited: placed with a rebuild at once. While the game plays that would freeze it for seconds, over an
						// effect gone sooner than that: the largest spare left takes it, with fewer particles, or it waits for one
						if (!physicsPlaying || !fits) {
							return false;
						}
						for (size_t i = 0; i < particleSlots.size(); i++) {
							if (!particleSlots[i].used && particleSlots[i].capacity > capacity) {
								slot = static_cast<int>(i);
								capacity = particleSlots[i].capacity;
							}
						}
						if (slot < 0) {
							emitter.waited += std::max(frameTime, 1e-3f);
							return emitter.waited < MAX_PARTICLE_WAIT;
						}
						wanted = std::min(wanted, capacity);
					}
					surface = particleSlots[slot].surface;
				}

				// Its lights: one for fire and magic, one per orb of the first dozen; light emitting particles' after
				const size_t ownLights = owns ? emitter.lights.size() + emitter.particleLightIndices.size() : 0;
				size_t effectLights = 0, particleLights = 0;
				if (emitter.effect != Effect::Leaves && emitter.light) {
					effectLights = emitter.effect == Effect::Orbs ? std::min<size_t>(12, std::max<size_t>(1, wanted / 4)) : 1;
				}
				if (emitter.particleLights && emitter.effect != Effect::Orbs) {
					particleLights = static_cast<size_t>(std::clamp(emitter.litParticles, 0, std::min(64, static_cast<int>(wanted))));
				}
				// Too few spare lights: it lights fewer of its particles (its own light first) until the next rebuild,
				// which reserves more
				const size_t lightsFree = spareParticleLights.size() + ownLights;
				if (effectLights + particleLights > lightsFree) {
					extraParticleSlots = std::min(MAX_EXTRA_PARTICLE_SLOTS, extraParticleSlots * 2 + 4);
					effectLights = std::min(effectLights, lightsFree);
					particleLights = lightsFree - effectLights;
				}

				Fox::Graphics::Vulkan::Material material;
				std::string problem;
				bool made = false;
				try {
					made = MakeParticleMaterial(emitter, material, problem);
				}
				catch (const std::exception& e) {
					problem = e.what(); // An image that cannot be read (outside the rebuild nothing else would catch it)
				}

				// Off its old surface (and lights), onto the new one
				if (owns) {
					ReleaseParticles(entity, emitter);
				}
				emitter.waited = 0.0f;
				emitter.placed = true;
				emitter.placedEffect = emitter.effect;
				emitter.placedMax = emitter.maxParticles;
				emitter.placedTexture = emitter.texture;
				emitter.placedLook = CustomParticleLook(emitter);
				emitter.particles.assign(wanted, Fox::Scene::Particle{});
				emitter.idle = false;
				emitter.problem = problem;
				if (!made) {
					return true; // Not shown, as with the rebuild (the problem tells why)
				}
				ParticleSlot* taken = slot >= 0 ? &particleSlots[slot] : nullptr; // None: its own surface from the rebuild
				if (taken) {
					taken->used = true;
					taken->owner = entity;
				}
				SetMaterial(GetSurfaceMaterial(surface), material);
				ClearParticleSurface(surface, capacity);
				// Glowing particles cast no shadow; leaves and shadow casting custom ones do (their surface kind's mask)
				const bool shadows = emitter.effect == Effect::Leaves || (emitter.effect == Effect::Custom && emitter.castShadows);
				SetObjectMask(GetSurfaceObject(surface), shadows ? 0u : INSTANCE_MASK_EFFECT);
				objectEntities[GetSurfaceObject(surface)] = entity;
				emitter.surface = surface;
				emitter.capacity = capacity;
				const glm::vec3 origin(graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix[3]);
				for (size_t i = 0; i < effectLights + particleLights; i++) {
					const size_t light = spareParticleLights.back();
					spareParticleLights.pop_back();
					Fox::Graphics::Vulkan::Light dark = DarkLight();
					dark.position = origin; // Lit by UpdateParticles
					SetLight(light, dark);
					if (taken) taken->lights.push_back(light);
					(i < effectLights ? emitter.lights : emitter.particleLightIndices).push_back(light);
				}
				return true;
			}

			Fox::Scene::Particles::Effect MainRayTracingScene::GetParticleEffect(Entity entity) const {
				Fox::Scene::Particles::Effect effect;
				if (!graph.IsValid(entity)) {
					return effect;
				}
				effect.name = graph.GetName(entity);
				const glm::mat4 toRoot = glm::inverse(graph.GetWorldMatrix(entity));
				std::vector<Entity> stack{ entity };
				while (!stack.empty()) {
					const Entity e = stack.back();
					stack.pop_back();
					if (const auto* particles = graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(e)) {
						Fox::Scene::Particles::Emitter part;
						part.name = graph.GetName(e);
						const glm::mat4 local = toRoot * graph.GetWorldMatrix(e);
						part.offset = glm::vec3(local[3]);
						if (e != entity) {
							const glm::mat3 axes(glm::normalize(glm::vec3(local[0])), glm::normalize(glm::vec3(local[1])), glm::normalize(glm::vec3(local[2])));
							part.rotation = glm::degrees(glm::eulerAngles(glm::quat_cast(axes)));
							if (glm::length(part.rotation) < 1e-3f) part.rotation = glm::vec3(0.0f);
						}
						if (glm::length(part.offset) < 1e-5f) part.offset = glm::vec3(0.0f);
						part.settings = *particles;
						effect.emitters.push_back(std::move(part));
					}
					const auto children = graph.GetChildren(e);
					for (auto it = children.rbegin(); it != children.rend(); ++it) stack.push_back(*it);
				}
				return effect;
			}

			size_t MainRayTracingScene::CountParticles(Entity entity) const {
				const auto* particles = graph.IsValid(entity) ? graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(entity) : nullptr;
				if (!particles) return 0;
				return static_cast<size_t>(std::count_if(particles->particles.begin(), particles->particles.end(),
					[](const Fox::Scene::Particle& p) { return p.alive; }));
			}

			uint32_t MainRayTracingScene::FillFlameVolumes(Fox::Graphics::Vulkan::CameraUBO& constants, uint32_t count, size_t& found) const {
				const float windAngle = glm::radians(environment.windDirection);
				const glm::vec3 windDirection(std::cos(windAngle), 0.0f, std::sin(windAngle));
				graph.GetRegistry().Each<Fox::Scene::ParticleComponent>([&](Entity entity, const Fox::Scene::ParticleComponent& fire) {
					if (fire.effect != P::Effect::Fire || !fire.volumetric || !fire.enabled || fire.strength <= 0.0f || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					found++;
					if (count >= Fox::Graphics::Vulkan::MAX_VOLUMES) {
						return;
					}
					// The flame's box: as wide as the fire (and its sway), as tall as its flames, its base on the entity,
					// leaning downwind (sheared, so the base stays put)
					const glm::vec3 base(graph.GetWorldMatrix(entity)[3]);
					const float radius = std::max(fire.spread, 0.003f);
					const float height = fire.flameHeight > 0.0f ? fire.flameHeight : std::max(radius * 3.0f, 0.6f * fire.speed + radius * 1.5f);
					const float width = radius * 2.6f + height * 0.18f;
					const float strength = glm::clamp(fire.strength, 0.0f, 1.0f);
					const glm::vec3 lean = windDirection * (std::min(fire.windSpeed * 0.06f, 0.7f));
					glm::mat4 box(1.0f);
					box[0] = glm::vec4(width, 0.0f, 0.0f, 0.0f);
					box[1] = glm::vec4(lean.x * height, height * (0.55f + 0.45f * strength), lean.z * height, 0.0f);
					box[2] = glm::vec4(0.0f, 0.0f, width, 0.0f);
					box[3] = glm::vec4(base + glm::vec3(0.0f, 0.5f * height * (0.55f + 0.45f * strength) - 0.02f * radius, 0.0f)
						+ lean * (0.5f * height), 1.0f);
					const glm::mat4 toLocal = glm::inverse(box);
					Fox::Graphics::Vulkan::VolumeGPU& gpu = constants.volumes[count++];
					for (int row = 0; row < 3; row++) {
						gpu.rows[row] = glm::vec4(toLocal[0][row], toLocal[1][row], toLocal[2][row], toLocal[3][row]);
					}
					// Its glow per metre: the brighter the smaller (a thin flame is as bright as a thick one)
					const float glow = std::max(fire.brightness, 0.0f) * strength * 0.12f / std::sqrt(std::max(width, 0.01f));
					gpu.colorDensity = glm::vec4(0.12f, 0.1f, 0.09f, 0.9f / std::sqrt(std::max(width, 0.01f)));
					gpu.emission = glm::vec4(glm::vec3(glow), 0.0f);
					const float seed = static_cast<float>(entity.index % 97u) * 3.7f;
					gpu.motion = glm::vec4(seed, std::max(fire.speed, 0.1f) * 1.6f, 0.42f, height);
					gpu.shape = glm::vec4(glm::clamp(fire.turbulence, 0.0f, 1.5f), 0.0f, 0.0f, 1.0f);
				});
				return count;
			}

			void MainRayTracingScene::SimulateCustomParticles(Entity entity, Fox::Scene::ParticleComponent& emitter, float dt) {
				using Fox::Scene::Particle;
				const glm::mat4& world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				const glm::vec3 origin(world[3]);
				const bool active = graph.IsActiveInHierarchy(entity);
				const glm::vec3 camera = GetClusterLodView().cameraPosition;
				dt = std::min(dt, 0.1f);
				const glm::mat3 axes = emitter.followCamera ? glm::mat3(1.0f) : glm::mat3(world);
				const glm::vec3 upAxis = emitter.followCamera ? glm::vec3(0.0f, 1.0f, 0.0f)
					: (glm::dot(glm::vec3(world[1]), glm::vec3(world[1])) > 1e-10f ? glm::normalize(glm::vec3(world[1])) : glm::vec3(0.0f, 1.0f, 0.0f));
				const glm::vec3 center = (emitter.followCamera ? camera : origin) + upAxis * emitter.height;
				const float time = particleTime;

				auto random = [&emitter]() {
					uint32_t x = emitter.random ? emitter.random : 1u;
					x ^= x << 13; x ^= x >> 17; x ^= x << 5;
					emitter.random = x;
					return static_cast<float>(x & 0xFFFFFF) / static_cast<float>(0x1000000);
				};
				auto signedRandom = [&]() { return random() * 2.0f - 1.0f; };
				auto randomDirection = [&]() {
					const float z = signedRandom();
					const float a = random() * glm::two_pi<float>();
					const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
					return glm::vec3(r * std::cos(a), z, r * std::sin(a));
				};

				const float windAngle = glm::radians(environment.windDirection);
				Fox::Animation::WindSkeleton::Settings wind;
				wind.windDirection = glm::vec3(std::cos(windAngle), 0.0f, std::sin(windAngle));
				wind.windSpeed = std::max(emitter.windSpeed, 0.0f);
				auto windAt = [&](const glm::vec3& p) {
					return wind.windDirection * Fox::Animation::WindSkeleton::GustSpeed(wind, p, time);
				};
				auto floorAt = [this](const glm::vec3& p) {
					float y = GetGroundHeightAt(p.x, p.z);
					for (const Pond& pond : ponds) {
						if (std::abs(p.x - pond.centre.x) < pond.half.x && std::abs(p.z - pond.centre.z) < pond.half.y) {
							y = std::max(y, pond.centre.y);
						}
					}
					return y;
				};

				// --- When it gives off particles: its cycle (a delay, then for its duration; looping), eased by its ramp ---
				int pending = 0;
				auto newBurst = [&]() {
					emitter.burstCenter = glm::vec3(signedRandom(), signedRandom(), signedRandom()) * emitter.burstArea;
					emitter.burstColor = emitter.burstHue ? Hue(random()) : glm::vec3(1.0f);
				};
				bool emitting = active;
				emitter.cycleTime += dt;
				if (emitter.duration > 0.0f) {
					const float cycle = std::max(emitter.delay, 0.0f) + emitter.duration + std::max(emitter.loopDelay, 0.0f);
					if (emitter.loop && emitter.cycleTime >= cycle) {
						emitter.cycleTime = std::fmod(emitter.cycleTime, std::max(cycle, 1e-3f));
						emitter.cycleBurst = false;
					}
					emitting = active && emitter.cycleTime >= emitter.delay && emitter.cycleTime < emitter.delay + emitter.duration;
					if (emitting && !emitter.cycleBurst && emitter.burst > 0) {
						emitter.cycleBurst = true;
						newBurst();
						pending += emitter.burst;
					}
				}
				else {
					emitting = active && emitter.cycleTime >= emitter.delay;
				}
				const float want = emitting ? 1.0f : 0.0f;
				emitter.strength = emitter.ramp > 0.0f ? emitter.strength + glm::clamp(want - emitter.strength, -dt / emitter.ramp, dt / emitter.ramp) : want;
				if (emitter.strength > 0.0f && dt > 0.0f) {
					emitter.spawnCarry += std::max(emitter.rate, 0.0f) * emitter.strength * dt;
				}
				if (emitter.burst > 0 && emitter.duration <= 0.0f) {
					// For ever: bursts at random times, rate a second on average
					while (emitter.spawnCarry >= 1.0f) {
						emitter.spawnCarry -= 0.4f + 1.2f * random();
						newBurst();
						pending += emitter.burst;
					}
				}
				else if (emitter.burst <= 0 || emitter.duration > 0.0f) {
					const int steady = static_cast<int>(emitter.spawnCarry);
					emitter.spawnCarry -= static_cast<float>(steady);
					pending += emitter.burst > 0 ? 0 : steady;
				}
				if (emitter.burstNow > 0) {
					newBurst();
					pending += emitter.burstNow;
					emitter.burstNow = 0;
				}

				// --- Births ---
				const int frames = std::max(emitter.columns, 1) * std::max(emitter.rows, 1);
				const float cosCone = std::cos(glm::radians(glm::clamp(emitter.cone, 0.0f, 180.0f)));
				const glm::vec3 aim = glm::dot(emitter.direction, emitter.direction) > 1e-8f ? glm::normalize(emitter.direction) : glm::vec3(0.0f, 1.0f, 0.0f);
				glm::vec3 aimSide, aimUp;
				{
					const glm::vec3 helper = std::abs(aim.y) < 0.9f ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::vec3(1.0f, 0.0f, 0.0f);
					aimSide = glm::normalize(glm::cross(helper, aim));
					aimUp = glm::cross(aim, aimSide);
				}
				size_t next = 0;
				while (pending-- > 0) {
					while (next < emitter.particles.size() && emitter.particles[next].alive) next++;
					if (next == emitter.particles.size()) {
						emitter.spawnCarry = 0.0f; // Full: born when there is room
						break;
					}
					Particle& p = emitter.particles[next];
					p = Particle{};
					p.alive = true;
					p.life = std::max(emitter.lifetime * (1.0f + emitter.lifeVariation * signedRandom()), 0.02f);
					p.size = std::max(emitter.size * (1.0f + emitter.sizeVariation * signedRandom()), 0.0005f);
					p.seed = random();
					p.phase = random() * glm::two_pi<float>();
					p.rotation = random() * glm::two_pi<float>();
					p.rotationSpeed = emitter.spinSpeed * signedRandom();
					p.shade = emitter.colorVariation * signedRandom() * 0.5f;
					p.hue = emitter.burstColor;
					p.frame = emitter.flipbook == P::Flipbook::OverLife ? 0.0f : std::floor(random() * static_cast<float>(frames));

					// Where on its shape (its own axes, metres)
					glm::vec3 local(0.0f);
					glm::vec3 outwards(0.0f);
					const glm::vec3 s = emitter.shapeSize;
					switch (emitter.shape) {
					case P::Shape::Point:
						break;
					case P::Shape::Sphere:
					case P::Shape::Hemisphere: {
						glm::vec3 d = randomDirection();
						if (emitter.shape == P::Shape::Hemisphere) d.y = std::abs(d.y);
						local = d * (s.x * (emitter.fromSurface ? 1.0f : std::cbrt(random())));
						outwards = d;
						break;
					}
					case P::Shape::Box:
						local = glm::vec3(signedRandom(), signedRandom(), signedRandom()) * s;
						if (emitter.fromSurface) {
							const int axis = static_cast<int>(random() * 3.0f) % 3;
							local[axis] = (random() < 0.5f ? -1.0f : 1.0f) * s[axis];
						}
						outwards = glm::dot(local, local) > 1e-10f ? glm::normalize(local) : glm::vec3(0.0f, 1.0f, 0.0f);
						break;
					case P::Shape::Disc:
					case P::Shape::Cone: {
						const float a = random() * glm::two_pi<float>();
						const float r = s.x * (emitter.fromSurface ? 1.0f : std::sqrt(random()));
						local = glm::vec3(std::cos(a) * r, 0.0f, std::sin(a) * r);
						outwards = glm::vec3(std::cos(a), 0.0f, std::sin(a));
						break;
					}
					case P::Shape::Ring: {
						const float a = random() * glm::two_pi<float>();
						const glm::vec3 around(std::cos(a), 0.0f, std::sin(a));
						local = around * s.x + randomDirection() * (s.y * std::sqrt(random()));
						outwards = around;
						break;
					}
					case P::Shape::Line:
						local = glm::vec3(signedRandom() * s.x, 0.0f, 0.0f);
						outwards = glm::vec3(0.0f, 1.0f, 0.0f);
						break;
					}
					local += emitter.burstCenter;

					// Which way: within the cone around its direction, or outwards
					const float cosT = 1.0f - random() * (1.0f - cosCone);
					const float sinT = std::sqrt(std::max(0.0f, 1.0f - cosT * cosT));
					const float phi = random() * glm::two_pi<float>();
					glm::vec3 direction = aim * cosT + (aimSide * std::cos(phi) + aimUp * std::sin(phi)) * sinT;
					if (emitter.shape == P::Shape::Cone && s.x > 0.0f) {
						// Spreading from its base as a cone does: the further out, the more it leans out
						direction = glm::normalize(direction + outwards * (glm::length(glm::vec3(local.x, 0.0f, local.z)) / s.x)
							* std::tan(glm::radians(glm::clamp(emitter.cone, 0.0f, 80.0f))));
					}
					if (emitter.radial > 0.0f) {
						glm::vec3 out = local - emitter.burstCenter;
						out = glm::dot(out, out) > 1e-10f ? glm::normalize(out) : (glm::dot(outwards, outwards) > 0.0f ? outwards : randomDirection());
						const glm::vec3 mixed = glm::mix(direction, out, glm::clamp(emitter.radial, 0.0f, 1.0f));
						direction = glm::dot(mixed, mixed) > 1e-10f ? glm::normalize(mixed) : out;
					}
					glm::vec3 worldDirection = axes * direction;
					worldDirection = glm::dot(worldDirection, worldDirection) > 1e-12f ? glm::normalize(worldDirection) : glm::vec3(0.0f, 1.0f, 0.0f);
					p.position = center + axes * local;
					p.velocity = worldDirection * (emitter.speed * std::max(0.0f, 1.0f + emitter.speedVariation * signedRandom()));
					if (emitter.render == P::Render::Tumbling) {
						p.orientation = glm::angleAxis(random() * glm::two_pi<float>(), randomDirection());
						p.spin = randomDirection() * (emitter.spinSpeed * (0.5f + random()));
					}
					p.previousPosition = p.position;
					p.previousOrientation = p.orientation;
					p.previousSize = p.size;
				}

				// --- Motion ---
				const float dragFactor = 1.0f - std::exp(-std::max(emitter.drag, 0.0f) * dt);
				const float eddy = 1.0f / std::max(emitter.turbulenceScale, 0.01f);
				const glm::vec3 pivot = emitter.followCamera ? camera : origin;
				float glowSum = 0.0f;
				for (Particle& p : emitter.particles) {
					if (!p.alive) continue;
					p.previousPosition = p.position;
					p.previousOrientation = p.orientation;
					p.previousSize = p.size;
					p.age += dt;
					if (p.age >= p.life) {
						p.alive = false;
						continue;
					}
					glowSum += 1.0f - p.age / p.life;
					p.rotation += p.rotationSpeed * dt;
					if (p.landed) {
						continue; // Lying where it fell
					}
					glm::vec3 acceleration(0.0f, emitter.gravity, 0.0f);
					if (emitter.turbulence != 0.0f) {
						acceleration += Curl(p.position * eddy, time * 0.8f + p.seed * 0.0f) * emitter.turbulence;
					}
					if (emitter.attraction != 0.0f) {
						const glm::vec3 toward = pivot - p.position;
						const float distance = glm::length(toward);
						if (distance > 0.02f) acceleration += toward / distance * emitter.attraction;
					}
					p.velocity += acceleration * dt;
					if (dragFactor > 0.0f) {
						p.velocity += (windAt(p.position) - p.velocity) * dragFactor;
					}
					p.position += p.velocity * dt;
					if (emitter.vortex != 0.0f) {
						// Carried around its up axis
						const glm::vec3 offset = p.position - pivot;
						const glm::vec3 along = upAxis * glm::dot(offset, upAxis);
						p.position = pivot + along + glm::angleAxis(emitter.vortex * dt, upAxis) * (offset - along);
					}
					if (emitter.render == P::Render::Tumbling) {
						// Flutter: the air slows its spin a little, eddies kick it
						p.orientation = glm::normalize(p.orientation + (glm::quat(0.0f, p.spin) * p.orientation) * (0.5f * dt));
					}
					if (emitter.collision != P::Collision::None) {
						const float floor = floorAt(p.position) + 0.01f;
						if (p.position.y < floor && p.velocity.y < 0.0f) {
							if (emitter.collision == P::Collision::Die) {
								p.alive = false;
								continue;
							}
							p.position.y = floor;
							if (emitter.collision == P::Collision::Stick) {
								p.landed = true;
								p.velocity = glm::vec3(0.0f);
								p.age = std::max(p.age, p.life - std::max(2.5f, 0.35f * p.life)); // Lies a while, then fades
								const glm::vec3 forward = p.orientation * glm::vec3(0.0f, 0.0f, 1.0f);
								p.orientation = glm::angleAxis(std::atan2(forward.x, forward.z), glm::vec3(0.0f, 1.0f, 0.0f));
								p.previousOrientation = p.orientation;
							}
							else {
								p.velocity.y = -p.velocity.y * glm::clamp(emitter.bounciness, 0.0f, 1.0f);
								p.velocity.x *= 0.7f;
								p.velocity.z *= 0.7f;
								if (p.velocity.y < 0.3f) p.velocity.y = 0.0f;
								p.spin *= 0.5f;
							}
						}
					}
				}

				// --- Its lights: the emitter's, flickering with how many burn; the brightest particles' ---
				if (!emitter.lights.empty()) {
					Fox::Graphics::Vulkan::Light light{};
					light.type = 1;
					light.position = center + upAxis * std::max(emitter.size, 0.05f);
					light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
					light.area = std::max(emitter.shapeSize.x, 0.05f);
					const float expected = emitter.burst > 0 && (emitter.duration > 0.0f || emitter.rate < 2.0f)
						? 0.5f * static_cast<float>(emitter.burst) : 0.5f * std::max(emitter.rate, 1.0f) * std::max(emitter.lifetime, 0.05f);
					const float amount = std::min(glowSum / std::max(expected, 1.0f), 1.0f);
					const float flicker = 1.0f - emitter.flicker * 0.5f * (0.5f + 0.25f * std::sin(17.0f * time) + 0.25f * std::sin(41.0f * time + 1.3f));
					light.color = active ? emitter.color * (emitter.lightIntensity * amount * flicker) : glm::vec3(0.0f);
					SetLight(emitter.lights[0], light);
				}

				// (Particles are born into the first free places, so past the last one alive none show)
				size_t places = emitter.particles.size();
				while (places > 0 && !emitter.particles[places - 1].alive) places--;
				const bool anyAlive = places > 0;
				if (!anyAlive && emitter.idle) {
					return;
				}
				emitter.idle = !anyAlive;

				// --- The quads ---
				const float hidden = std::numeric_limits<float>::quiet_NaN();
				const size_t count = std::min(TakeShownQuads(emitter.surface, places), emitter.particles.size());
				thread_local std::vector<Fox::Graphics::Vulkan::Vertex> quads; // Kept: the room for them, frame after frame
				thread_local std::vector<glm::vec4> previous;
				quads.resize(count * 4);
				previous.resize(count * 4);
				std::vector<float> glows(count, 0.0f);
				std::vector<glm::vec3> glowColors(count, glm::vec3(0.0f));
				const glm::vec2 corners[4] = { { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } };
				const bool glowing = emitter.look == P::Look::Glow || emitter.look == P::Look::Heat;
				const bool lit = !glowing;
				const int columns = std::max(emitter.columns, 1), rows = std::max(emitter.rows, 1);
				const glm::vec3 flatRight = glm::normalize(axes * glm::vec3(1.0f, 0.0f, 0.0f) + glm::vec3(1e-6f));
				const glm::vec3 flatForward = glm::normalize(axes * glm::vec3(0.0f, 0.0f, 1.0f) + glm::vec3(1e-6f));
				const glm::vec3 flatUp = upAxis;
				for (size_t i = 0; i < count; i++) {
					const Particle& p = emitter.particles[i];
					Fox::Graphics::Vulkan::Vertex* v = &quads[i * 4];
					if (!p.alive) {
						for (int c = 0; c < 4; c++) {
							v[c] = Fox::Graphics::Vulkan::Vertex{};
							v[c].position[0] = v[c].position[1] = v[c].position[2] = hidden;
							previous[i * 4 + c] = glm::vec4(hidden, hidden, hidden, 1.0f);
						}
						continue;
					}
					const float t = glm::clamp(p.age / p.life, 0.0f, 1.0f);
					const glm::vec4 rgba = ColorAt(emitter.colors, t, emitter.color);
					const glm::vec3 color = TurnHue(glm::vec3(rgba) * p.hue, p.shade);
					const float alpha = glm::clamp(rgba.a * emitter.opacity, 0.0f, 1.0f);
					const float grow = SizeAt(emitter.sizes, t);
					const float previousT = glm::clamp((p.age - dt) / p.life, 0.0f, 1.0f);
					float size = p.size * grow;
					float previousSize = p.previousSize * SizeAt(emitter.sizes, previousT);
					float brightness = glowing ? std::max(emitter.brightness, 0.0f) : 0.0f;
					if (emitter.flicker > 0.0f) {
						const float n = 0.5f + 0.25f * std::sin(29.0f * time + 40.0f * p.seed) + 0.25f * std::sin(53.0f * time + 17.0f * p.seed);
						brightness *= 1.0f - glm::clamp(emitter.flicker, 0.0f, 1.0f) * n;
					}
					float shade = P::Look::Heat == emitter.look ? glm::clamp(1.0f - t * emitter.cooling, 0.0f, 1.0f) : -10.0f;

					// Its plane
					glm::vec3 right, up, normal, prevRight, prevUp;
					glm::vec3 toCamera = camera - p.position;
					toCamera = glm::dot(toCamera, toCamera) > 1e-10f ? glm::normalize(toCamera) : glm::vec3(0.0f, 0.0f, 1.0f);
					const bool lying = p.landed || emitter.render == P::Render::Flat;
					if (lying) {
						glm::vec3 r = flatRight, f = flatForward;
						if (p.landed && emitter.render == P::Render::Tumbling) {
							r = p.orientation * glm::vec3(1.0f, 0.0f, 0.0f);
							f = p.orientation * glm::vec3(0.0f, 0.0f, 1.0f);
						}
						const float c = std::cos(p.rotation), s = std::sin(p.rotation);
						right = r * c + f * s;
						up = f * c - r * s;
						normal = p.landed ? glm::vec3(0.0f, 1.0f, 0.0f) : flatUp;
						prevRight = right;
						prevUp = up;
					}
					else if (emitter.render == P::Render::Tumbling) {
						right = p.orientation * glm::vec3(1.0f, 0.0f, 0.0f);
						up = p.orientation * glm::vec3(0.0f, 0.0f, -1.0f);
						normal = p.orientation * glm::vec3(0.0f, 1.0f, 0.0f);
						prevRight = p.previousOrientation * glm::vec3(1.0f, 0.0f, 0.0f);
						prevUp = p.previousOrientation * glm::vec3(0.0f, 0.0f, -1.0f);
					}
					else if (emitter.render == P::Render::Stretched && glm::length(p.velocity) > 0.05f) {
						// Along its motion, as long as it travels in stretch seconds, turned about its length to face the camera
						const float speed = glm::length(p.velocity);
						const glm::vec3 axis = p.velocity / speed;
						glm::vec3 side = glm::cross(axis, toCamera);
						side = glm::dot(side, side) > 1e-10f ? glm::normalize(side) : glm::vec3(1.0f, 0.0f, 0.0f);
						normal = glm::normalize(glm::cross(side, axis));
						const float length = size + speed * std::max(emitter.stretch, 0.0f);
						right = side;
						up = axis * (length / std::max(size, 1e-5f));
						prevRight = right;
						prevUp = up;
					}
					else {
						normal = toCamera;
						glm::vec3 side = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal);
						side = glm::dot(side, side) > 1e-8f ? glm::normalize(side) : glm::vec3(1.0f, 0.0f, 0.0f);
						const glm::vec3 top = glm::cross(normal, side);
						const float c = std::cos(p.rotation), s = std::sin(p.rotation);
						right = side * c + top * s;
						up = top * c - side * s;
						prevRight = right;
						prevUp = up;
					}

					// Its frame of the flipbook
					int frame = 0;
					if (frames > 1) {
						if (emitter.flipbook == P::Flipbook::OverLife) {
							frame = static_cast<int>(t * static_cast<float>(frames) * std::max(emitter.flipbookSpeed, 0.0f)) % frames;
						}
						else if (emitter.flipbook == P::Flipbook::Random) {
							frame = static_cast<int>(p.frame) % frames;
						}
						else {
							frame = static_cast<int>(p.frame + p.age * std::max(emitter.flipbookSpeed, 0.0f)) % frames;
						}
					}
					const float u0 = static_cast<float>(frame % columns) / static_cast<float>(columns);
					const float v0 = static_cast<float>(frame / columns) / static_cast<float>(rows);

					glows[i] = brightness * alpha;
					glowColors[i] = emitter.look == P::Look::Heat ? glm::vec3(1.0f, 0.45f, 0.12f) * (0.3f + shade) : color;
					const float packed = PackColor(color);
					for (int c = 0; c < 4; c++) {
						const glm::vec3 at = p.position + (right * corners[c].x + up * corners[c].y) * size;
						const glm::vec3 was = p.previousPosition + (prevRight * corners[c].x + prevUp * corners[c].y) * previousSize;
						// Lit puffs: normals bent out towards the corners, so the quad shades round
						glm::vec3 n = normal;
						if (lit && !lying && emitter.render == P::Render::Billboard) {
							n = glm::normalize(normal + (right * corners[c].x + glm::normalize(up) * corners[c].y) * 1.4f);
						}
						Fox::Graphics::Vulkan::Vertex& vertex = v[c];
						vertex = Fox::Graphics::Vulkan::Vertex{};
						vertex.position[0] = at.x; vertex.position[1] = at.y; vertex.position[2] = at.z;
						vertex.position[3] = alpha; // Its opacity (Shaders/common.slang, IsAlphaHole)
						vertex.normal[0] = n.x; vertex.normal[1] = n.y; vertex.normal[2] = n.z;
						vertex.normal[3] = packed;  // Its colour
						vertex.uv[0] = u0 + (corners[c].x + 0.5f) / static_cast<float>(columns);
						vertex.uv[1] = v0 + (0.5f - corners[c].y) / static_cast<float>(rows);
						const glm::vec3 tangent = glm::normalize(right);
						vertex.tangent[0] = tangent.x; vertex.tangent[1] = tangent.y; vertex.tangent[2] = tangent.z; vertex.tangent[3] = 1.0f;
						vertex.pad[0] = brightness;
						vertex.pad[1] = shade;
						previous[i * 4 + c] = glm::vec4(was, 1.0f);
					}
				}

				if (!emitter.particleLightIndices.empty()) {
					std::vector<size_t> brightest;
					for (size_t i = 0; i < count; i++) {
						if (emitter.particles[i].alive && glows[i] > 0.01f) brightest.push_back(i);
					}
					const size_t litCount = std::min(brightest.size(), emitter.particleLightIndices.size());
					std::partial_sort(brightest.begin(), brightest.begin() + litCount, brightest.end(), [&](size_t a, size_t b) { return glows[a] > glows[b]; });
					// Their brightness relative to the emitter's: a light as bright as particleLightIntensity at full glow
					const float scale = std::max(emitter.particleLightIntensity, 0.0f) / std::max(emitter.brightness, 1e-3f);
					for (size_t l = 0; l < emitter.particleLightIndices.size(); l++) {
						Fox::Graphics::Vulkan::Light light{};
						light.type = 1;
						light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
						light.area = 0.5f * emitter.size;
						if (l < litCount) {
							const size_t i = brightest[l];
							light.position = emitter.particles[i].position;
							light.color = glowColors[i] * (glows[i] * scale);
						}
						else {
							light.position = origin;
							light.color = glm::vec3(0.0f);
						}
						SetLight(emitter.particleLightIndices[l], light);
					}
				}

				UpdateSurfaceVertices(emitter.surface, 0, quads.data(), static_cast<uint32_t>(quads.size()));
				UpdateSurfacePrevious(emitter.surface, previous.data(), static_cast<uint32_t>(previous.size()));
				MarkSurfaceDeformed(emitter.surface, true);
			}
		}
	}
}
