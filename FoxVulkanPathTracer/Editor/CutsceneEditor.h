#pragma once

namespace Fox {

	namespace Editor {

		// The Cutscenes window: the scene's cutscenes (Scene/Cutscene.h). Their settings, camera keys (taken from the
		// view, shown in it), events, and a time slider that previews the camera in edit mode. While the game plays,
		// Play / Skip / Stop play the selected one for real.
		class CutsceneEditor {
		public:
			// Returns true when it put the camera somewhere else (the renderer drops its image history)
			bool Draw(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::Graphics::Vulkan::Camera& camera, bool* open, float uiScale);

		private:
			bool PreviewAt(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::Graphics::Vulkan::Camera& camera, float time);

			int selected = -1;
			float previewTime = 0.0f;
			bool previewing = false; // The camera preview runs (edit mode)
		};
	}
}
