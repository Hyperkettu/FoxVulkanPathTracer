#pragma once

#include <vector>
#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

namespace Fox {

	namespace Editor {

		// Interactive handles for moving, rotating and scaling the selected entity of a scene graph (in world space;
		// the entity's local transform is set to match).
		//
		//   Move:   drag an arrow to move along that world axis, or the center square to move in the view plane
		//   Rotate: drag a ring to rotate about that world axis
		//   Scale:  drag an axis to scale along that axis of the object, or the center square to scale uniformly
		//
		// All screen positions are in pixels of the displayed image, (0, 0) at the top left. The gizmo is
		// drawn as a 2D overlay on top of the rendered image (see BuildOverlay and OverlayRenderer).
		class TransformGizmo {
		public:
			enum class Mode { Translate, Rotate, Scale };

			// The camera the image was rendered with, matching the path tracer's primary rays
			struct View {
				glm::vec3 position;
				glm::vec3 forward;
				glm::vec3 right;
				glm::vec3 up;
				float tanHalfFov = 0.5f; // Vertical
				glm::vec2 size{ 1.0f };  // Pixels
				float uiScale = 0.0f;    // The editor's (display DPI, window size); 0: from the height (1 at 1080 lines)
			};

			struct OverlayVertex {
				glm::vec2 position; // Pixels
				glm::vec4 color;    // Straight alpha
			};

			void SetMode(Mode newMode) { mode = newMode; dragging = false; }
			Mode GetMode() const { return mode; }
			static const char* ModeName(Mode mode);

			// The selected entity (null: none). The editor windows show and change the same selection.
			void Select(Fox::ECS::Entity entity) { selected = entity; dragging = false; hovered = Handle::None; }
			Fox::ECS::Entity GetSelected() const { return selected; }

			// Returns true when a handle was grabbed (otherwise the click is free to select another object)
			bool MouseDown(glm::vec2 mouse, const View& view, Fox::Scene::SceneGraph& scene);

			// Updates the hovered handle, and the object's transform while dragging. snap: round to steps of
			// 0.25 m, 15 degrees or 0.1x
			void MouseMove(glm::vec2 mouse, const View& view, Fox::Scene::SceneGraph& scene, bool snap);

			void MouseUp() { dragging = false; }
			bool IsDragging() const { return dragging; }

			// Triangles drawing the gizmo of the selected object (nothing without a selection)
			void BuildOverlay(const View& view, const Fox::Scene::SceneGraph& scene, std::vector<OverlayVertex>& vertices) const;

			// Where a world point appears in the image (pixels); false behind the camera
			static bool Project(const View& view, const glm::vec3& point, glm::vec2& pixel);
			// The ray through a pixel (world space)
			static void MouseRay(const View& view, glm::vec2 mouse, glm::vec3& origin, glm::vec3& direction);

		private:
			enum class Handle { None = -1, X = 0, Y = 1, Z = 2, Center = 3 };

			struct Frame {
				glm::vec3 pivot;
				glm::vec3 axes[3];   // World axes (move, rotate) or the object's axes (scale)
				float length = 1.0f; // World length of a handle: constant on screen
				float uiScale = 1.0f; // Pixels scale with the image height (1 at 1080 lines)
			};

			Frame FrameOf(const View& view, const Fox::Scene::SceneGraph& scene) const;
			Handle HandleAt(glm::vec2 mouse, const View& view, const Frame& frame) const;
			std::vector<glm::vec3> RingPoints(const Frame& frame, int axis) const;

			static bool AxisParameter(const glm::vec3& rayOrigin, const glm::vec3& rayDirection, const glm::vec3& point, const glm::vec3& axis, float& parameter);

			Mode mode = Mode::Translate;
			Fox::ECS::Entity selected;
			bool IsMovable(const Fox::Scene::SceneGraph& scene) const { return scene.IsValid(selected) && scene.HasTransform(selected); }
			Handle hovered = Handle::None;

			// Drag state
			bool dragging = false;
			Handle active = Handle::None;
			Fox::Scene::RayTracing::RayTracingScene::ObjectTransform start;
			Frame startFrame;
			glm::vec2 startMouse{ 0.0f };
			float startParameter = 0.0f;
			glm::vec3 startPlanePoint{ 0.0f };

			// Rotation: dragging along the ring's direction on screen where it was grabbed turns the object
			glm::vec2 ringTangent{ 1.0f, 0.0f }; // Screen direction of increasing angle
			float pixelsPerRadian = 100.0f;
		};
	}
}
