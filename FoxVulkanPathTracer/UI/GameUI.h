#pragma once

#include <functional>

namespace Fox {

	namespace UI {

		// The game's user interface: the screen-space texts (TextComponent, space Screen, style Flat) as vector text and
		// the sprites (SpriteComponent), drawn over the image (under the editor's windows).
		//   Layout (UILayout): each element anchored in its parent's rectangle (the screen, or the nearest UI element
		//     above it in the hierarchy, whose transform, alpha and tint it follows): a point, or stretched between two.
		//     Pixels are of the reference resolution (Environment > UI canvas), so the whole UI scales with the window.
		//     Parents are drawn before their children; siblings in order of their layer.
		//   Animation (UIAnimationComponent): position, scale, rotation, alpha and tint, in steps with easings.
		// Text is filled triangles of its glyph outlines with a one pixel anti-aliased edge; a fill image and a mask
		// (alpha, or brightness) can texture and cut it out, as they can sprites.
		//
		// texture: a bindless texture index as ImGui draws it
		// deltaTime: real seconds since the last frame (animations; they start over when the game starts or stops playing)
		// mouseOrigin, mouseDirection: the ray through the mouse (world UI canvases are clicked where it meets them)
		void DrawGameUI(Fox::Scene::RayTracing::MainRayTracingScene& scene, ImDrawList* list, ImVec2 display, float deltaTime,
			const std::function<ImTextureID(int)>& texture, const glm::vec3& mouseOrigin, const glm::vec3& mouseDirection);

		// A playing cutscene's letterbox bars, fade to black and subtitle, over everything else of the game
		void DrawCutsceneOverlay(Fox::Scene::RayTracing::MainRayTracingScene& scene, ImDrawList* list, ImVec2 display, const std::function<ImTextureID(int)>& texture);

		// Asks a UI layout state machine to go to a state (taken by the next UI frame, with its transition): spec is "State"
		// (the nearest machine above or on from, else the first that has the state) or "Machine: State" (the machine on
		// the entity of that name). False if there is no such state.
		bool RequestUIState(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::ECS::Entity from, const std::string& spec);

		// The screen's UI elements (sprites and screen texts) as last drawn, in screen pixels from its top left.
		// Where an element's pivot is, and its size; false if it was not drawn
		bool ElementRect(Fox::ECS::Entity entity, glm::vec2& position, glm::vec2& size);
		// Moves an element's pivot there (its layout's offset)
		bool MoveElement(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::ECS::Entity entity, const glm::vec2& position);
		Fox::Scene::UILayout* ElementLayout(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::ECS::Entity entity); // Null: not one
		bool ElementContains(Fox::ECS::Entity entity, const glm::vec2& point);
		// The topmost at a point, not ignore or what is under it
		Fox::ECS::Entity ElementAt(Fox::Scene::RayTracing::MainRayTracingScene& scene, const glm::vec2& point, Fox::ECS::Entity ignore);
		// The one the player drags now (UIDraggableComponent)
		Fox::ECS::Entity DraggedElement();

		// Selecting and moving elements with the mouse in the editor (not while the game plays)
		namespace Editing {
			extern bool enabled;
			bool IsElement(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::ECS::Entity entity);
			// The left button went down: the element a drag would move, to be selected (null: none there). One covering the
			// whole screen is passed through. The selected element is dragged also by the elements on it
			Fox::ECS::Entity Press(Fox::Scene::RayTracing::MainRayTracingScene& scene, const glm::vec2& mouse, Fox::ECS::Entity selected);
			// Every frame: moves it. Ctrl: in steps of ten pixels, Shift: along one axis. Returns an element to select (a
			// click that was not a drag), or null
			Fox::ECS::Entity Update(Fox::Scene::RayTracing::MainRayTracingScene& scene, const glm::vec2& mouse, bool down);
			// Outlines round the selected element and the one under the mouse, and the offset while dragging
			void Draw(Fox::Scene::RayTracing::MainRayTracingScene& scene, ImDrawList* list, Fox::ECS::Entity selected, const glm::vec2& mouse, bool hover, float scale);
			bool CanUndo();
			bool CanRedo();
			bool Undo(Fox::Scene::RayTracing::MainRayTracingScene& scene);
			bool Redo(Fox::Scene::RayTracing::MainRayTracingScene& scene);
		}

		// The mouse is over a UI button (last frame): the editor then leaves the click to it (no selecting through it)
		bool PointerOverButton();
		// Some UI button is on the screen (last frame): outside edit mode the pointer is then freed to click it
		bool ButtonsShown();

		// Frees what the UI keeps (the world canvases' draw lists): before ImGui's context is destroyed, whose shared
		// data their destructors still use
		void Shutdown();

		// An easing curve: t in 0..1 to the eased fraction (Back and Elastic overshoot)
		float Ease(Fox::Scene::UIAnimationComponent::Easing easing, float t);
		const char* EasingName(Fox::Scene::UIAnimationComponent::Easing easing);
	}
}
