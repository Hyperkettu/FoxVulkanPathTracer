#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Particles/ParticleEffects.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Fox {

	namespace Scene {

		namespace Particles {

			namespace {
				using json = nlohmann::json;
				using P = ParticleComponent;

				json Vec(const glm::vec3& v) { return json::array({ v.x, v.y, v.z }); }
				glm::vec3 ReadVec(const json& j, const char* key, glm::vec3 fallback) {
					if (!j.contains(key) || !j[key].is_array() || j[key].size() < 3) return fallback;
					return glm::vec3(j[key][0].get<float>(), j[key][1].get<float>(), j[key][2].get<float>());
				}

				std::string Simplified(const std::string& name) {
					std::string s;
					for (char c : name) {
						if (std::isalnum(static_cast<unsigned char>(c))) s += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					}
					return s;
				}

				// Keys over a life
				std::vector<P::ColorKey> Colors(std::initializer_list<std::pair<float, glm::vec4>> keys) {
					std::vector<P::ColorKey> out;
					for (const auto& k : keys) out.push_back({ k.first, k.second });
					return out;
				}
				std::vector<P::SizeKey> Sizes(std::initializer_list<std::pair<float, float>> keys) {
					std::vector<P::SizeKey> out;
					for (const auto& k : keys) out.push_back({ k.first, k.second });
					return out;
				}

				P Custom() {
					P p;
					p.effect = P::Effect::Custom;
					p.light = false;
					p.windSpeed = 1.0f;
					return p;
				}

				// --- The emitters the presets are made of ---

				P Smoke(float scale = 1.0f, float darkness = 0.42f) {
					P p = Custom();
					p.maxParticles = 260; p.rate = 18.0f * std::sqrt(scale); p.lifetime = 7.0f; p.lifeVariation = 0.3f;
					p.size = 0.75f * scale; p.sizeVariation = 0.35f; p.speed = 0.9f * std::sqrt(scale); p.speedVariation = 0.3f;
					p.shape = P::Shape::Disc; p.shapeSize = glm::vec3(0.25f * scale); p.cone = 12.0f;
					p.gravity = 0.35f; p.drag = 0.35f; p.turbulence = 0.6f; p.turbulenceScale = 1.6f * scale; p.windSpeed = 2.5f;
					p.spinSpeed = 0.35f; p.look = P::Look::Lit; p.color = glm::vec3(darkness);
					p.colors = Colors({ { 0.0f, glm::vec4(glm::vec3(darkness * 0.8f), 0.0f) }, { 0.08f, glm::vec4(glm::vec3(darkness * 0.85f), 0.8f) },
						{ 0.5f, glm::vec4(glm::vec3(darkness * 1.05f), 0.5f) }, { 1.0f, glm::vec4(glm::vec3(darkness * 1.25f), 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.45f }, { 0.4f, 1.6f }, { 1.0f, 3.2f } });
					p.sprite = "Textures/particles/smoke_sheet.png"; p.columns = 4; p.rows = 4; p.flipbook = P::Flipbook::Random;
					p.castShadows = true; p.roughness = 1.0f; p.brightness = 0.0f;
					return p;
				}

				P Steam() {
					P p = Smoke(0.6f, 0.9f);
					p.rate = 38.0f; p.lifetime = 2.4f; p.speed = 1.7f; p.gravity = 0.9f; p.drag = 0.8f; p.turbulence = 1.0f; p.turbulenceScale = 0.8f;
					p.maxParticles = 160; p.windSpeed = 1.5f; p.castShadows = false; p.cone = 8.0f;
					p.colors = Colors({ { 0.0f, glm::vec4(0.95f, 0.95f, 0.95f, 0.0f) }, { 0.1f, glm::vec4(0.95f, 0.95f, 0.95f, 0.55f) },
						{ 1.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.3f }, { 1.0f, 4.0f } });
					return p;
				}

				P Embers(float scale = 1.0f) {
					P p = Custom();
					p.maxParticles = 220; p.rate = 26.0f * scale; p.lifetime = 3.0f; p.lifeVariation = 0.5f;
					p.size = 0.03f; p.sizeVariation = 0.5f; p.speed = 1.6f; p.speedVariation = 0.5f;
					p.shape = P::Shape::Disc; p.shapeSize = glm::vec3(0.35f * scale); p.cone = 25.0f;
					p.gravity = 0.5f; p.drag = 0.7f; p.turbulence = 2.6f; p.turbulenceScale = 0.7f; p.windSpeed = 2.0f;
					p.look = P::Look::Heat; p.cooling = 0.9f; p.brightness = 28.0f; p.flicker = 0.55f;
					p.render = P::Render::Stretched; p.stretch = 0.05f; p.sprite = "Textures/particles/soft.png";
					p.colors = Colors({ { 0.0f, glm::vec4(1.0f) }, { 0.85f, glm::vec4(1.0f) }, { 1.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) } });
					p.particleLights = true; p.litParticles = 6; p.particleLightIntensity = 0.25f;
					return p;
				}

				P Flames(float radius, float flameHeight, float size, float rate, float lightIntensity) {
					P p = P::Preset(P::Effect::Fire);
					p.spread = radius; p.flameHeight = flameHeight; p.size = size; p.rate = rate; p.lightIntensity = lightIntensity;
					p.speed = std::max(0.25f, std::sqrt(flameHeight) * 1.0f);
					p.maxParticles = static_cast<uint32_t>(std::clamp(rate * p.lifetime * 1.4f, 24.0f, 2000.0f));
					return p;
				}

				P Snow() {
					P p = Custom();
					p.maxParticles = 16000; p.rate = 1600.0f; p.lifetime = 16.0f; p.lifeVariation = 0.2f;
					p.size = 0.05f; p.sizeVariation = 0.45f; p.speed = 0.3f; p.direction = glm::vec3(0.0f, -1.0f, 0.0f); p.cone = 30.0f;
					// A box around the camera from just under it to ten metres up: falling everywhere from the start
					p.shape = P::Shape::Box; p.shapeSize = glm::vec3(12.0f, 5.5f, 12.0f); p.height = 4.0f; p.followCamera = true;
					p.gravity = -1.6f; p.drag = 1.5f; p.turbulence = 0.9f; p.turbulenceScale = 2.0f; p.windSpeed = 1.5f;
					p.spinSpeed = 1.5f; p.look = P::Look::Lit; p.color = glm::vec3(0.95f); p.roughness = 0.6f;
					p.sprite = "Textures/particles/soft.png";
					p.colors = Colors({ { 0.0f, glm::vec4(0.95f, 0.96f, 1.0f, 0.0f) }, { 0.04f, glm::vec4(0.95f, 0.96f, 1.0f, 1.0f) },
						{ 0.9f, glm::vec4(0.95f, 0.96f, 1.0f, 1.0f) }, { 1.0f, glm::vec4(0.95f, 0.96f, 1.0f, 0.0f) } });
					p.collision = P::Collision::Stick; p.ramp = 1.5f; p.softAlpha = true;
					return p;
				}

				P Ash() {
					P p = Snow();
					p.maxParticles = 9000; p.rate = 700.0f; p.size = 0.03f; p.gravity = -1.0f; p.turbulence = 1.4f;
					p.render = P::Render::Tumbling; p.sprite = "Textures/particles/flake.png"; p.spinSpeed = 3.0f;
					p.colors = Colors({ { 0.0f, glm::vec4(0.1f, 0.095f, 0.09f, 0.0f) }, { 0.05f, glm::vec4(0.12f, 0.11f, 0.1f, 1.0f) },
						{ 0.9f, glm::vec4(0.16f, 0.15f, 0.14f, 1.0f) }, { 1.0f, glm::vec4(0.16f, 0.15f, 0.14f, 0.0f) } });
					p.roughness = 1.0f; p.softAlpha = false; p.castShadows = false;
					return p;
				}

				P DustMotes() {
					P p = Custom();
					p.maxParticles = 900; p.rate = 70.0f; p.lifetime = 12.0f; p.size = 0.012f; p.sizeVariation = 0.5f;
					p.speed = 0.03f; p.cone = 180.0f; p.shape = P::Shape::Box; p.shapeSize = glm::vec3(3.0f, 1.5f, 3.0f); p.height = 1.5f;
					p.gravity = -0.01f; p.drag = 0.8f; p.turbulence = 0.08f; p.turbulenceScale = 1.5f; p.windSpeed = 0.1f;
					p.look = P::Look::Lit; p.color = glm::vec3(0.9f, 0.85f, 0.75f);
					p.colors = Colors({ { 0.0f, glm::vec4(0.9f, 0.85f, 0.75f, 0.0f) }, { 0.15f, glm::vec4(0.9f, 0.85f, 0.75f, 0.9f) },
						{ 0.85f, glm::vec4(0.9f, 0.85f, 0.75f, 0.9f) }, { 1.0f, glm::vec4(0.9f, 0.85f, 0.75f, 0.0f) } });
					p.sprite = "Textures/particles/soft.png"; p.roughness = 0.5f;
					return p;
				}

				P DustPuff() {
					P p = Smoke(0.6f, 0.55f);
					p.color = glm::vec3(0.55f, 0.48f, 0.4f);
					p.colors = Colors({ { 0.0f, glm::vec4(0.5f, 0.44f, 0.36f, 0.0f) }, { 0.05f, glm::vec4(0.5f, 0.44f, 0.36f, 0.8f) },
						{ 1.0f, glm::vec4(0.6f, 0.55f, 0.48f, 0.0f) } });
					p.rate = 0.0f; p.burst = 40; p.duration = 0.05f; p.loop = true; p.loopDelay = 2.5f;
					p.shape = P::Shape::Disc; p.shapeSize = glm::vec3(0.25f); p.radial = 0.85f; p.speed = 2.6f; p.drag = 3.0f;
					p.gravity = 0.15f; p.lifetime = 2.6f; p.sizes = Sizes({ { 0.0f, 0.5f }, { 1.0f, 2.6f } });
					return p;
				}

				P Fireworks() {
					P p = Custom();
					p.maxParticles = 2000; p.rate = 0.55f; p.burst = 260; p.lifetime = 2.3f; p.lifeVariation = 0.25f;
					p.size = 0.24f; p.sizeVariation = 0.3f; p.speed = 9.0f; p.speedVariation = 0.12f;
					p.shape = P::Shape::Sphere; p.shapeSize = glm::vec3(0.1f); p.fromSurface = true; p.radial = 1.0f;
					p.height = 22.0f; p.burstArea = glm::vec3(18.0f, 5.0f, 18.0f);
					p.gravity = -4.0f; p.drag = 1.5f; p.turbulence = 0.3f; p.windSpeed = 1.0f;
					p.look = P::Look::Glow; p.render = P::Render::Stretched; p.stretch = 0.07f; p.brightness = 140.0f; p.flicker = 0.55f;
					p.burstHue = true; p.color = glm::vec3(1.0f, 0.35f, 0.3f);
					p.colors = Colors({ { 0.0f, glm::vec4(1.0f) }, { 0.08f, glm::vec4(1.0f) }, { 0.75f, glm::vec4(1.0f) },
						{ 1.0f, glm::vec4(1.0f, 0.65f, 0.35f, 0.0f) } });
					p.sprite = "Textures/particles/soft.png";
					p.particleLights = true; p.litParticles = 10; p.particleLightIntensity = 4.0f;
					return p;
				}

				P Fountain() {
					P p = Custom();
					p.maxParticles = 2600; p.rate = 950.0f; p.lifetime = 2.0f; p.lifeVariation = 0.1f;
					p.size = 0.022f; p.sizeVariation = 0.4f; p.speed = 6.5f; p.speedVariation = 0.08f;
					p.shape = P::Shape::Disc; p.shapeSize = glm::vec3(0.05f); p.cone = 5.0f;
					p.gravity = -9.81f; p.drag = 0.1f; p.turbulence = 0.2f; p.windSpeed = 0.6f;
					p.look = P::Look::Liquid; p.render = P::Render::Stretched; p.stretch = 0.03f; p.roughness = 0.05f;
					p.color = glm::vec3(0.8f, 0.9f, 1.0f);
					p.sprite = "Textures/particles/soft.png"; p.collision = P::Collision::Die;
					p.colors = Colors({ { 0.0f, glm::vec4(0.8f, 0.9f, 1.0f, 0.9f) }, { 1.0f, glm::vec4(0.8f, 0.9f, 1.0f, 0.9f) } });
					return p;
				}

				// --- Waterfall splash: where falling water hits a pool. Each emitter is born over a strip as wide as the
				// fall (a box: x half its width, z half its depth), the entity at the water's surface, +Y up ---
				const glm::vec3 SPLASH_STRIP(1.2f, 0.0f, 0.35f);

				// Heavy drops thrown up out of the impact and falling back, streaked by their motion
				P SplashDrops() {
					P p = Custom();
					p.maxParticles = 2200; p.rate = 1300.0f; p.lifetime = 1.0f; p.lifeVariation = 0.35f;
					p.size = 0.036f; p.sizeVariation = 0.55f; p.speed = 5.0f; p.speedVariation = 0.45f;
					p.shape = P::Shape::Box; p.shapeSize = SPLASH_STRIP; p.cone = 38.0f; p.radial = 0.25f;
					p.gravity = -9.81f; p.drag = 0.35f; p.turbulence = 0.4f; p.windSpeed = 0.4f;
					p.look = P::Look::Liquid; p.render = P::Render::Stretched; p.stretch = 0.035f; p.roughness = 0.04f;
					p.color = glm::vec3(0.85f, 0.94f, 1.0f); p.sprite = "Textures/particles/soft.png";
					p.collision = P::Collision::Die;
					p.colors = Colors({ { 0.0f, glm::vec4(0.85f, 0.94f, 1.0f, 0.95f) }, { 1.0f, glm::vec4(0.85f, 0.94f, 1.0f, 0.8f) } });
					return p;
				}

				// Fine spray: a haze of tiny droplets blasted out wide and quickly slowed by the air
				P SplashSpray() {
					P p = Custom();
					p.maxParticles = 1800; p.rate = 1000.0f; p.lifetime = 1.4f; p.lifeVariation = 0.4f;
					p.size = 0.009f; p.sizeVariation = 0.5f; p.speed = 6.0f; p.speedVariation = 0.5f;
					p.shape = P::Shape::Box; p.shapeSize = SPLASH_STRIP; p.cone = 70.0f; p.radial = 0.45f;
					p.gravity = -3.0f; p.drag = 2.2f; p.turbulence = 1.6f; p.turbulenceScale = 0.6f; p.windSpeed = 1.2f;
					p.look = P::Look::Liquid; p.render = P::Render::Stretched; p.stretch = 0.02f; p.roughness = 0.03f;
					p.color = glm::vec3(0.9f, 0.96f, 1.0f); p.sprite = "Textures/particles/soft.png";
					p.collision = P::Collision::Die;
					p.colors = Colors({ { 0.0f, glm::vec4(0.9f, 0.96f, 1.0f, 0.9f) }, { 0.7f, glm::vec4(0.9f, 0.96f, 1.0f, 0.7f) },
						{ 1.0f, glm::vec4(0.9f, 0.96f, 1.0f, 0.0f) } });
					return p;
				}

				// Mist: the spray's cloud billowing up and drifting off, lit by what lights it
				P SplashMist() {
					P p = Custom();
					p.maxParticles = 320; p.rate = 55.0f; p.lifetime = 3.6f; p.lifeVariation = 0.35f;
					p.size = 0.55f; p.sizeVariation = 0.4f; p.speed = 2.0f; p.speedVariation = 0.5f;
					p.shape = P::Shape::Box; p.shapeSize = SPLASH_STRIP; p.cone = 60.0f; p.radial = 0.4f;
					p.gravity = 0.35f; p.drag = 1.4f; p.turbulence = 1.2f; p.turbulenceScale = 1.2f; p.windSpeed = 1.5f;
					p.look = P::Look::Lit; p.roughness = 1.0f; p.spinSpeed = 0.6f;
					p.color = glm::vec3(0.92f, 0.96f, 1.0f); p.sprite = "Textures/particles/smoke_sheet.png"; p.columns = 4; p.rows = 4;
					p.flipbook = P::Flipbook::Random;
					p.colors = Colors({ { 0.0f, glm::vec4(0.92f, 0.96f, 1.0f, 0.0f) }, { 0.12f, glm::vec4(0.92f, 0.96f, 1.0f, 0.22f) },
						{ 0.6f, glm::vec4(0.95f, 0.97f, 1.0f, 0.12f) }, { 1.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.5f }, { 1.0f, 3.8f } });
					return p;
				}

				// Foam: white froth spreading out over the pool from where the water lands, lying on it
				P SplashFoam() {
					P p = Custom();
					p.maxParticles = 220; p.rate = 50.0f; p.lifetime = 2.6f; p.lifeVariation = 0.35f;
					p.size = 0.5f; p.sizeVariation = 0.45f; p.speed = 0.9f; p.speedVariation = 0.6f;
					p.shape = P::Shape::Box; p.shapeSize = SPLASH_STRIP; p.cone = 0.0f; p.radial = 1.0f;
					p.direction = glm::vec3(0.0f, 0.0f, 1.0f);
					p.gravity = 0.0f; p.drag = 0.9f; p.turbulence = 0.3f; p.windSpeed = 0.0f;
					p.look = P::Look::Lit; p.render = P::Render::Flat; p.roughness = 0.9f; p.spinSpeed = 0.4f;
					p.color = glm::vec3(0.95f, 0.97f, 1.0f); p.sprite = "Textures/particles/smoke_sheet.png"; p.columns = 4; p.rows = 4;
					p.flipbook = P::Flipbook::Random;
					p.colors = Colors({ { 0.0f, glm::vec4(0.95f, 0.97f, 1.0f, 0.0f) }, { 0.15f, glm::vec4(0.95f, 0.97f, 1.0f, 0.75f) },
						{ 0.6f, glm::vec4(0.95f, 0.97f, 1.0f, 0.45f) }, { 1.0f, glm::vec4(0.95f, 0.97f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.6f }, { 1.0f, 1.9f } });
					return p;
				}

				P Bubbles() {
					P p = Custom();
					p.maxParticles = 300; p.rate = 22.0f; p.lifetime = 4.0f; p.size = 0.06f; p.sizeVariation = 0.6f;
					p.speed = 0.5f; p.cone = 25.0f; p.shape = P::Shape::Disc; p.shapeSize = glm::vec3(0.4f);
					p.gravity = 0.4f; p.drag = 1.2f; p.turbulence = 0.7f; p.turbulenceScale = 0.5f; p.windSpeed = 0.8f;
					p.look = P::Look::Liquid; p.roughness = 0.02f; p.color = glm::vec3(0.9f, 0.95f, 1.0f);
					p.sprite = "Textures/particles/bubble.png"; p.softAlpha = true;
					p.colors = Colors({ { 0.0f, glm::vec4(0.9f, 0.95f, 1.0f, 0.0f) }, { 0.1f, glm::vec4(0.9f, 0.95f, 1.0f, 1.0f) },
						{ 0.95f, glm::vec4(0.9f, 0.95f, 1.0f, 1.0f) }, { 1.0f, glm::vec4(0.9f, 0.95f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.6f }, { 1.0f, 1.2f } });
					return p;
				}

				P Confetti() {
					P p = Custom();
					p.maxParticles = 2200; p.rate = 0.4f; p.burst = 260; p.lifetime = 9.0f; p.lifeVariation = 0.2f;
					p.size = 0.035f; p.sizeVariation = 0.3f; p.speed = 7.0f; p.speedVariation = 0.4f;
					p.shape = P::Shape::Sphere; p.shapeSize = glm::vec3(0.1f); p.cone = 35.0f; p.radial = 0.35f;
					p.gravity = -9.81f; p.drag = 4.0f; p.turbulence = 3.0f; p.turbulenceScale = 0.6f; p.windSpeed = 1.5f;
					p.look = P::Look::Lit; p.render = P::Render::Tumbling; p.spinSpeed = 9.0f; p.sprite.clear();
					p.color = glm::vec3(0.95f, 0.2f, 0.25f); p.colorVariation = 1.0f; p.roughness = 0.45f;
					p.colors = Colors({ { 0.0f, glm::vec4(0.95f, 0.2f, 0.25f, 1.0f) }, { 0.92f, glm::vec4(0.95f, 0.2f, 0.25f, 1.0f) },
						{ 1.0f, glm::vec4(0.95f, 0.2f, 0.25f, 0.0f) } });
					p.softAlpha = false; p.castShadows = true; p.collision = P::Collision::Stick;
					return p;
				}

				P Portal() {
					P p = Custom();
					p.maxParticles = 800; p.rate = 240.0f; p.lifetime = 2.2f; p.lifeVariation = 0.3f;
					p.size = 0.06f; p.sizeVariation = 0.5f; p.speed = 0.25f;
					p.shape = P::Shape::Ring; p.shapeSize = glm::vec3(1.2f, 0.06f, 0.0f); p.cone = 180.0f;
					p.gravity = 0.0f; p.drag = 0.6f; p.vortex = 2.6f; p.attraction = 1.1f; p.turbulence = 0.3f; p.windSpeed = 0.0f;
					p.look = P::Look::Glow; p.brightness = 60.0f; p.flicker = 0.3f; p.color = glm::vec3(0.55f, 0.4f, 1.0f);
					p.colors = Colors({ { 0.0f, glm::vec4(0.35f, 0.6f, 1.0f, 0.0f) }, { 0.15f, glm::vec4(0.35f, 0.6f, 1.0f, 1.0f) },
						{ 0.7f, glm::vec4(0.8f, 0.4f, 1.0f, 1.0f) }, { 1.0f, glm::vec4(1.0f, 0.9f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 1.0f }, { 1.0f, 0.3f } });
					p.sprite = "Textures/particles/star.png"; p.spinSpeed = 2.0f;
					p.light = true; p.lightIntensity = 3.0f;
					return p;
				}

				P HealingAura() {
					P p = Custom();
					p.maxParticles = 500; p.rate = 110.0f; p.lifetime = 2.4f; p.size = 0.05f; p.sizeVariation = 0.5f;
					p.speed = 0.9f; p.cone = 6.0f; p.shape = P::Shape::Ring; p.shapeSize = glm::vec3(0.7f, 0.05f, 0.0f);
					p.gravity = 0.4f; p.drag = 0.4f; p.vortex = 1.4f; p.attraction = 0.15f; p.windSpeed = 0.0f;
					p.look = P::Look::Glow; p.brightness = 40.0f; p.flicker = 0.4f; p.color = glm::vec3(0.45f, 1.0f, 0.55f);
					p.colors = Colors({ { 0.0f, glm::vec4(0.4f, 1.0f, 0.5f, 0.0f) }, { 0.2f, glm::vec4(0.5f, 1.0f, 0.55f, 1.0f) },
						{ 0.7f, glm::vec4(1.0f, 0.95f, 0.5f, 1.0f) }, { 1.0f, glm::vec4(1.0f, 1.0f, 0.8f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.6f }, { 0.3f, 1.0f }, { 1.0f, 0.2f } });
					p.sprite = "Textures/particles/star.png"; p.spinSpeed = 1.5f;
					p.light = true; p.lightIntensity = 1.6f;
					return p;
				}

				// --- An explosion: a fireball, its smoke, burning debris and a dust ring, again every few seconds ---
				P Fireball() {
					P p = Custom();
					p.maxParticles = 120; p.rate = 0.0f; p.burst = 70; p.duration = 0.05f; p.loop = true; p.loopDelay = 4.0f;
					p.lifetime = 1.3f; p.lifeVariation = 0.4f; p.size = 0.9f; p.sizeVariation = 0.35f;
					p.speed = 6.0f; p.speedVariation = 0.5f; p.shape = P::Shape::Sphere; p.shapeSize = glm::vec3(0.4f); p.radial = 1.0f;
					p.gravity = 2.0f; p.drag = 3.5f; p.turbulence = 2.0f; p.turbulenceScale = 1.2f; p.windSpeed = 1.0f;
					p.look = P::Look::Heat; p.cooling = 2.2f; p.brightness = 2.6f; p.flicker = 0.15f;
					p.sprite = "Textures/particles/flame_sheet.png"; p.columns = 4; p.rows = 4; p.flipbook = P::Flipbook::OverLife;
					p.colors = Colors({ { 0.0f, glm::vec4(1.0f) }, { 0.4f, glm::vec4(1.0f, 1.0f, 1.0f, 0.85f) }, { 0.75f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) }, { 1.0f, glm::vec4(1.0f, 1.0f, 1.0f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.4f }, { 0.25f, 1.6f }, { 1.0f, 2.3f } });
					p.light = true; p.color = glm::vec3(1.0f, 0.55f, 0.25f); p.lightIntensity = 30.0f;
					p.particleLights = true; p.litParticles = 6; p.particleLightIntensity = 3.0f;
					return p;
				}
				P ExplosionSmoke() {
					P p = Smoke(1.3f, 0.13f);
					p.rate = 0.0f; p.burst = 45; p.delay = 0.12f; p.duration = 0.05f; p.loop = true; p.loopDelay = 3.88f;
					p.shape = P::Shape::Sphere; p.shapeSize = glm::vec3(0.6f); p.radial = 1.0f; p.speed = 3.5f; p.drag = 2.0f;
					p.gravity = 1.2f; p.turbulence = 1.0f; p.lifetime = 5.5f; p.maxParticles = 120;
					p.sizes = Sizes({ { 0.0f, 0.5f }, { 0.3f, 1.8f }, { 1.0f, 3.0f } });
					return p;
				}
				P Debris() {
					P p = Embers(1.0f);
					p.rate = 0.0f; p.burst = 110; p.duration = 0.05f; p.loop = true; p.loopDelay = 4.0f;
					p.shape = P::Shape::Sphere; p.shapeSize = glm::vec3(0.3f); p.radial = 0.8f; p.cone = 60.0f;
					p.speed = 11.0f; p.speedVariation = 0.6f; p.gravity = -9.81f; p.drag = 0.6f; p.turbulence = 0.3f;
					p.collision = P::Collision::Bounce; p.bounciness = 0.3f; p.lifetime = 1.8f; p.brightness = 40.0f; p.flicker = 0.3f;
					p.maxParticles = 260; p.particleLights = false;
					return p;
				}
				P Shockwave() {
					P p = Custom();
					p.maxParticles = 4; p.rate = 0.0f; p.burst = 1; p.duration = 0.05f; p.loop = true; p.loopDelay = 4.0f;
					p.lifetime = 0.8f; p.lifeVariation = 0.0f; p.size = 1.0f; p.sizeVariation = 0.0f; p.speed = 0.0f;
					p.shape = P::Shape::Point; p.gravity = 0.0f; p.drag = 0.0f; p.windSpeed = 0.0f; p.spinSpeed = 0.2f;
					p.look = P::Look::Lit; p.render = P::Render::Flat; p.sprite = "Textures/particles/ring.png";
					p.color = glm::vec3(0.55f, 0.5f, 0.45f);
					p.colors = Colors({ { 0.0f, glm::vec4(0.55f, 0.5f, 0.45f, 0.9f) }, { 1.0f, glm::vec4(0.6f, 0.55f, 0.5f, 0.0f) } });
					p.sizes = Sizes({ { 0.0f, 0.5f }, { 1.0f, 9.0f } });
					return p;
				}

				Emitter Part(const char* name, const P& settings, glm::vec3 offset = glm::vec3(0.0f), glm::vec3 rotation = glm::vec3(0.0f)) {
					Emitter e;
					e.name = name;
					e.settings = settings;
					e.offset = offset;
					e.rotation = rotation;
					return e;
				}

				Effect Make(const char* name, const char* category, const char* description, std::vector<Emitter> emitters) {
					Effect e;
					e.name = name;
					e.category = category;
					e.description = description;
					e.emitters = std::move(emitters);
					return e;
				}
			}

			ParticleComponent CustomDefaults() {
				P p = Custom();
				p.maxParticles = 400; p.rate = 40.0f; p.lifetime = 2.0f; p.size = 0.1f; p.speed = 1.5f; p.brightness = 10.0f;
				p.gravity = -2.0f;
				p.colors = Colors({ { 0.0f, glm::vec4(1.0f, 0.8f, 0.4f, 0.0f) }, { 0.1f, glm::vec4(1.0f, 0.8f, 0.4f, 1.0f) },
					{ 1.0f, glm::vec4(1.0f, 0.3f, 0.1f, 0.0f) } });
				return p;
			}

			const std::vector<Effect>& BuiltIn() {
				static const std::vector<Effect> effects = [] {
					std::vector<Effect> list;
					// Fire
					list.push_back(Make("Fire", "Fire", "Volumetric flames with licking sprites and a flickering light",
						{ Part("Fire", P::Preset(P::Effect::Fire)) }));
					list.push_back(Make("Campfire", "Fire", "A campfire: its flames, a column of smoke rising and drifting, and embers",
						{ Part("Flames", Flames(0.32f, 1.0f, 0.45f, 220.0f, 4.0f)), Part("Smoke", Smoke(0.8f), glm::vec3(0.0f, 1.0f, 0.0f)),
						  Part("Embers", Embers(0.8f), glm::vec3(0.0f, 0.25f, 0.0f)) }));
					list.push_back(Make("Bonfire", "Fire", "A big fire: tall flames, thick smoke and a storm of embers",
						{ Part("Flames", Flames(0.9f, 2.6f, 0.9f, 420.0f, 14.0f)), Part("Smoke", Smoke(1.8f, 0.3f), glm::vec3(0.0f, 2.4f, 0.0f)),
						  Part("Embers", Embers(2.2f), glm::vec3(0.0f, 0.6f, 0.0f)) }));
					{
						P torchSmoke = Smoke(0.35f, 0.3f);
						torchSmoke.rate = 9.0f; torchSmoke.maxParticles = 80; torchSmoke.lifetime = 4.0f;
						P torchEmbers = Embers(0.25f);
						torchEmbers.rate = 5.0f; torchEmbers.maxParticles = 40;
						P flames = Flames(0.08f, 0.42f, 0.17f, 110.0f, 2.2f);
						flames.windSpeed = 1.5f;
						list.push_back(Make("Torch", "Fire", "A torch's flame with a wisp of smoke and the odd ember (put it on a handle)",
							{ Part("Flame", flames), Part("Smoke", torchSmoke, glm::vec3(0.0f, 0.45f, 0.0f)),
							  Part("Embers", torchEmbers, glm::vec3(0.0f, 0.1f, 0.0f)) }));
					}
					{
						P candle = Flames(0.006f, 0.06f, 0.028f, 30.0f, 0.35f);
						candle.speed = 0.22f; candle.turbulence = 0.2f; candle.windSpeed = 0.15f; candle.lifetime = 0.35f;
						candle.color = glm::vec3(1.0f, 0.62f, 0.3f);
						list.push_back(Make("Candle", "Fire", "A candle's flame, calm and small", { Part("Flame", candle) }));
					}
					list.push_back(Make("Embers", "Fire", "Glowing embers rising on the heat, swirling and dying out", { Part("Embers", Embers()) }));
					list.push_back(Make("Explosion", "Fire", "A fireball blooming and rolling up into black smoke, burning debris and a dust ring (every few seconds)",
						{ Part("Fireball", Fireball(), glm::vec3(0.0f, 0.6f, 0.0f)), Part("Smoke", ExplosionSmoke(), glm::vec3(0.0f, 0.8f, 0.0f)),
						  Part("Debris", Debris(), glm::vec3(0.0f, 0.4f, 0.0f)), Part("Shockwave", Shockwave(), glm::vec3(0.0f, 0.03f, 0.0f)) }));
					// Smoke
					list.push_back(Make("Smoke", "Smoke", "A column of soft, lit smoke rising, spreading and drifting with the wind", { Part("Smoke", Smoke()) }));
					list.push_back(Make("Steam", "Smoke", "White steam rising fast and fading (a vent, a kettle, a hot spring)", { Part("Steam", Steam()) }));
					list.push_back(Make("Dust puff", "Smoke", "A burst of dust spreading low over the ground (an impact, a landing)", { Part("Dust", DustPuff()) }));
					list.push_back(Make("Dust motes", "Smoke", "Specks of dust drifting slowly in the air (catching sunbeams)", { Part("Dust motes", DustMotes()) }));
					list.push_back(Make("Ash", "Smoke", "Flakes of ash tumbling down", { Part("Ash", Ash()) }));
					// Weather
					list.push_back(Make("Snow", "Weather", "Snowflakes falling and swirling around the camera, settling on the ground", { Part("Snow", Snow()) }));
					list.push_back(Make("Rain", "Weather", "Rain streaks over the camera that wet the scene", { Part("Rain", P::Preset(P::Effect::Rain)) }));
					list.push_back(Make("Falling leaves", "Weather", "Leaves flying in the wind and fluttering down", { Part("Leaves", P::Preset(P::Effect::Leaves)) }));
					// Magic
					list.push_back(Make("Magic", "Magic", "Glowing sparks swirling up", { Part("Magic", P::Preset(P::Effect::Magic)) }));
					list.push_back(Make("Magic orbs", "Magic", "Glowing orbs and motes drifting over an area", { Part("Orbs", P::Preset(P::Effect::Orbs)) }));
					list.push_back(Make("Portal", "Magic", "A swirling ring of light drawn into its centre (stands upright)",
						{ Part("Portal", Portal(), glm::vec3(0.0f, 1.4f, 0.0f), glm::vec3(90.0f, 0.0f, 0.0f)) }));
					list.push_back(Make("Healing aura", "Magic", "Green and gold sparkles spiralling up from a ring at the feet", { Part("Aura", HealingAura()) }));
					// Celebration
					list.push_back(Make("Fireworks", "Celebration", "Shells bursting high in the sky, each its own colour, crackling as they fall", { Part("Fireworks", Fireworks()) }));
					list.push_back(Make("Confetti", "Celebration", "Bursts of tumbling paper confetti in every colour", { Part("Confetti", Confetti()) }));
					// Water
					list.push_back(Make("Fountain", "Water", "A jet of water drops arcing up and falling back", { Part("Fountain", Fountain()) }));
					list.push_back(Make("Bubbles", "Water", "Bubbles wobbling up and drifting", { Part("Bubbles", Bubbles()) }));
					list.push_back(Make("Waterfall splash", "Water",
						"Where a waterfall lands: drops thrown up, fine spray, billowing mist and foam spreading over the pool. Put it on "
						"the water's surface with its X along the fall; each emitter's Shape size x is half the fall's width",
						{ Part("Drops", SplashDrops()), Part("Spray", SplashSpray()), Part("Mist", SplashMist(), glm::vec3(0.0f, 0.2f, 0.0f)),
						  Part("Foam", SplashFoam(), glm::vec3(0.0f, 0.03f, 0.0f)) }));
					// Sparks
					list.push_back(Make("Sparks", "Sparks", "Bursts of bright sparks flying out and bouncing (welding, a short circuit)",
						{ Part("Sparks", P::Preset(P::Effect::Sparks), glm::vec3(0.0f, 1.5f, 0.0f)) }));
					return list;
				}();
				return effects;
			}

			std::vector<std::string> ListFiles() {
				std::vector<std::string> files;
				std::error_code ec;
				if (!std::filesystem::is_directory(FOLDER, ec)) {
					return files;
				}
				for (auto it = std::filesystem::recursive_directory_iterator(FOLDER, ec); !ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
					if (it->is_regular_file(ec) && it->path().extension() == EXTENSION) {
						files.push_back(it->path().generic_string());
					}
				}
				std::sort(files.begin(), files.end());
				return files;
			}

			std::string PathOf(const std::string& name) {
				std::string path = name;
				std::replace(path.begin(), path.end(), '\\', '/');
				if (path.find('/') != std::string::npos) {
					return path;
				}
				if (path.size() < 6 || path.substr(path.size() - 6) != EXTENSION) {
					path += EXTENSION;
				}
				return std::string(FOLDER) + "/" + path;
			}

			std::string ToJson(const Effect& effect, int indent) {
				json j;
				j["name"] = effect.name;
				if (!effect.category.empty()) j["category"] = effect.category;
				if (!effect.description.empty()) j["description"] = effect.description;
				j["emitters"] = json::array();
				for (const Emitter& e : effect.emitters) {
					json item;
					item["name"] = e.name;
					item["offset"] = Vec(e.offset);
					if (e.rotation != glm::vec3(0.0f)) item["rotation"] = Vec(e.rotation);
					item["particles"] = json::parse(ParticleSettingsJson(e.settings));
					j["emitters"].push_back(item);
				}
				return j.dump(indent);
			}

			bool FromJson(const std::string& text, Effect& effect, std::string& error) {
				try {
					const json j = json::parse(text);
					if (!j.is_object() || !j.contains("emitters") || !j["emitters"].is_array()) {
						error = "an effect is an object with an \"emitters\" array";
						return false;
					}
					Effect read;
					read.name = j.value("name", std::string("Effect"));
					read.category = j.value("category", std::string());
					read.description = j.value("description", std::string());
					for (const json& item : j["emitters"]) {
						Emitter e;
						e.name = item.value("name", std::string("Emitter"));
						e.offset = ReadVec(item, "offset", glm::vec3(0.0f));
						e.rotation = ReadVec(item, "rotation", glm::vec3(0.0f));
						if (item.contains("particles")) {
							std::string problem;
							if (!ReadParticleSettings(item["particles"].dump(), e.settings, problem)) {
								error = "emitter '" + e.name + "': " + problem;
								return false;
							}
						}
						read.emitters.push_back(std::move(e));
					}
					if (read.emitters.empty()) {
						error = "the effect has no emitters";
						return false;
					}
					effect = std::move(read);
					return true;
				}
				catch (const std::exception& e) {
					error = e.what();
					return false;
				}
			}

			bool Find(const std::string& name, Effect& effect, std::string& error) {
				const std::string wanted = Simplified(name);
				for (const Effect& e : BuiltIn()) {
					if (Simplified(e.name) == wanted) {
						effect = e;
						return true;
					}
				}
				const std::string path = PathOf(name);
				std::ifstream in(path, std::ios::binary);
				if (!in) {
					error = "no built-in effect or effect file '" + name + "' (" + path + ")";
					return false;
				}
				std::stringstream text;
				text << in.rdbuf();
				if (!FromJson(text.str(), effect, error)) {
					error = path + ": " + error;
					return false;
				}
				effect.file = path;
				return true;
			}

			bool Save(const Effect& effect, const std::string& path, std::string& error) {
				std::error_code ec;
				const std::filesystem::path target(path);
				if (target.has_parent_path()) {
					std::filesystem::create_directories(target.parent_path(), ec);
				}
				std::ofstream out(path, std::ios::binary);
				if (!out) {
					error = "cannot write " + path;
					return false;
				}
				out << ToJson(effect, 2) << "\n";
				return static_cast<bool>(out);
			}
		}
	}
}
