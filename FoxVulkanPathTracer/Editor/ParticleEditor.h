#pragma once

#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// The particle editor window (Window > Particle Editor), in three parts:
		//   Library   the built-in effects by category (fire, campfire, torch, candle, explosion, smoke, steam, snow,
		//             fireworks, portal, ...) and the effect files (Effects/*.foxfx): click one to place it in front
		//             of the camera; and every emitter in the scene, to pick one.
		//   Effect    the effect being edited (the selected entity, or the composite it belongs to): its emitters,
		//             playback (play / pause, restart, burst, slow motion), how many particles live, adding emitters
		//             (from a preset or a blank one), duplicating and removing them, and saving it as an effect file.
		//   Modules   the selected emitter's settings, a section each: emission, shape, velocity, forces, lifetime
		//             and size (a curve over its life), colour (a gradient over its life), rendering, collision and
		//             lights. Edits are live.
		class ParticleEditor {
		public:
			void Draw(Fox::Scene::RayTracing::MainRayTracingScene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, bool* open, float uiScale);

			// Edits this entity's effect (the next time it is drawn)
			void Open(Fox::ECS::Entity entity) { requested = entity; hasRequest = true; }

		private:
			using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
			using Entity = Fox::ECS::Entity;

			void DrawLibrary(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, float uiScale);
			void DrawEffect(Scene& scene, TransformGizmo& gizmo, float uiScale);
			void DrawModules(Scene& scene, float uiScale);
			bool DrawGradient(Fox::Scene::ParticleComponent& particles, float uiScale);
			bool DrawSizeCurve(Fox::Scene::ParticleComponent& particles, float uiScale);

			// The effect's root for an entity: a composite's root when the entity is one of its emitters
			Entity RootOf(Scene& scene, Entity entity) const;
			std::vector<Entity> EmittersOf(Scene& scene, Entity root) const;

			Entity root{};
			Entity emitter{};
			Entity requested{};
			bool hasRequest = false;
			Entity lastSelected{};

			char filter[64] = "";
			char saveName[64] = "MyEffect";
			int selectedKey = 0;
			int selectedSizeKey = 0;
			int draggingKey = -1;
			int draggingSizeKey = -1;
			int burstCount = 50;
			std::vector<std::string> files;
			std::vector<std::string> sprites;
			double listedAt = -100.0;
			std::string status;
			bool statusIsError = false;
		};
	}
}
