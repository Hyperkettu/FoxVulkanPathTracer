#pragma once

#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// The Paths window (Window > Paths): roads, trails and riverbeds laid into the terrain (TerrainPathComponent).
		// With its tool on, clicks in the view edit the selected path: a click on the terrain adds a point at its end
		// (a waypoint, once it has a generated route), dragging a point moves it, Shift + click on the path puts a point
		// in there, Ctrl + click takes one away. Generate makes a route over the ground through the waypoints; Apply
		// levels the ground along the path and paints its layer (a terrain stroke: Ctrl+Z with the terrain brush on takes
		// it back), and with Apply as I edit on, every change takes the last application back and applies it anew.
		class PathEditor {
		public:
			using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
			using Entity = Fox::ECS::Entity;

			void Draw(Scene& scene, TransformGizmo& gizmo, glm::vec3 spawn, bool* open, float uiScale);

			// The tool: clicks in the view go to it while it is on (and the window is open)
			bool IsActive() const { return active; }
			void SetActive(bool on) { active = on; if (!on) dragging = -1; }
			bool MouseDown(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, glm::vec2 mouse, bool shift, bool ctrl);
			void MouseUp() { if (dragging >= 0) released = true; }
			// Every frame: dragging, a route generated anew after a waypoint moved, and applying as edited
			void Update(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, glm::vec2 mouse, bool mouseHeld);
			// The selected path in the view: its centre line, its edges and its points
			void DrawOverlay(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, float uiScale) const;

			// The selected entity's path (nullptr: it has none)
			static Fox::Scene::TerrainPathComponent* Selected(Scene& scene, TransformGizmo& gizmo, Entity* entity = nullptr);
			// A new entity with an empty path, at a place (its points come with clicks)
			static Entity NewPath(Scene& scene, glm::vec3 at);
			// The selected path's route generated / laid into the terrain; false and why in the status
			bool Generate(Scene& scene, TransformGizmo& gizmo);
			bool Apply(Scene& scene, TransformGizmo& gizmo);
			// Its settings (the Inspector shows them too); true when one changed
			static bool DrawSettings(Scene& scene, Fox::Scene::TerrainPathComponent& path);
			const std::string& GetStatus() const { return status; }

		private:
			bool active = false;
			bool live = true;          // Apply as I edit
			bool autoGenerate = true;  // A moved waypoint makes the route anew
			// Being dragged: a point (or a waypoint), until the button is released
			int dragging = -1;
			bool draggingWaypoint = false;
			bool released = false;
			bool changed = false;      // Since it was last applied
			bool routeChanged = false; // A waypoint moved: generate before applying
			// The last application, taken back before the next while nothing else touched the terrain
			Entity appliedEntity{};
			uint64_t appliedEdits = 0;
			bool applied = false;
			std::string status;
			bool statusError = false;
			// Under the mouse: a point / waypoint, for the highlight
			mutable int hoverPoint = -1;
			mutable bool hoverWaypoint = false;

			bool PointUnderMouse(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse, glm::vec3& point) const;
			// The handle at a pixel (-1: none); waypoints first
			int HandleAt(const Fox::Scene::TerrainPathComponent& path, const TransformGizmo::View& view, glm::vec2 mouse, bool& waypoint) const;
			void SetStatus(const std::string& text, bool error) { status = text; statusError = error; }
			bool ApplyNow(Scene& scene, Entity entity, Fox::Scene::TerrainPathComponent& path);
		};
	}
}
