#include "FoxRenderer.h"

namespace Fox {

	namespace Editor {

		using Fox::Scene::TerrainPathComponent;

		namespace {
			glm::vec2 Xz(const glm::vec3& p) { return glm::vec2(p.x, p.z); }

			// The layer whose name has one of the words (lower case), -1 if none
			int LayerNamed(const Fox::Scene::Terrain& terrain, std::initializer_list<const char*> words) {
				for (const char* word : words) {
					for (int i = 0; i < terrain.settings.LayerCount(); i++) {
						std::string name = terrain.settings.layers[i].name + " " + terrain.settings.layers[i].albedo;
						std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						if (name.find(word) != std::string::npos) return i;
					}
				}
				return -1;
			}

			// Where in a line of points (closed: round) a new one at p belongs: after the returned index
			size_t InsertAfter(const std::vector<glm::vec3>& points, bool closed, const glm::vec3& p) {
				const size_t n = points.size();
				const size_t segments = closed && n > 2 ? n : n - 1;
				size_t best = 0;
				float bestDistance = 1e30f;
				for (size_t i = 0; i < segments; i++) {
					const glm::vec2 a = Xz(points[i]), b = Xz(points[(i + 1) % n]);
					const glm::vec2 ab = b - a;
					const float t = glm::clamp(glm::dot(Xz(p) - a, ab) / std::max(glm::dot(ab, ab), 1e-8f), 0.0f, 1.0f);
					const float d = glm::length(Xz(p) - a - ab * t);
					if (d < bestDistance) {
						bestDistance = d;
						best = i;
					}
				}
				return best;
			}
		}

		TerrainPathComponent* PathEditor::Selected(Scene& scene, TransformGizmo& gizmo, Entity* entity) {
			auto& graph = scene.GetSceneGraph();
			const Entity selected = gizmo.GetSelected();
			if (selected.IsNull() || !graph.IsValid(selected)) return nullptr;
			if (entity) *entity = selected;
			return graph.GetRegistry().TryGet<TerrainPathComponent>(selected);
		}

		PathEditor::Entity PathEditor::NewPath(Scene& scene, glm::vec3 at) {
			auto& graph = scene.GetSceneGraph();
			int number = 1;
			graph.GetRegistry().Each<TerrainPathComponent>([&](Entity, TerrainPathComponent&) { number++; });
			const Entity entity = graph.CreateEntity("Path " + std::to_string(number));
			Fox::Scene::Transform transform;
			transform.position = at;
			graph.SetWorldTransform(entity, transform);
			TerrainPathComponent path;
			if (scene.IsTerrainPlaced()) {
				path.layer = LayerNamed(scene.GetTerrain(), { "mud", "dirt", "sand" });
			}
			graph.GetRegistry().Add<TerrainPathComponent>(entity, path);
			return entity;
		}

		bool PathEditor::PointUnderMouse(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse, glm::vec3& point) const {
			if (!scene.IsTerrainPlaced()) return false;
			glm::vec3 origin, direction;
			TransformGizmo::MouseRay(view, mouse, origin, direction);
			return scene.GetTerrain().Raycast(origin, direction, point);
		}

		int PathEditor::HandleAt(const TerrainPathComponent& path, const TransformGizmo::View& view, glm::vec2 mouse, bool& waypoint) const {
			const float reach = 10.0f;
			for (int pass = 0; pass < 2; pass++) {
				const std::vector<glm::vec3>& list = pass == 0 ? path.waypoints : path.points;
				int best = -1;
				float bestDistance = reach;
				for (int i = 0; i < static_cast<int>(list.size()); i++) {
					glm::vec2 pixel;
					if (!TransformGizmo::Project(view, list[i], pixel)) continue;
					const float d = glm::length(pixel - mouse);
					if (d < bestDistance) {
						bestDistance = d;
						best = i;
					}
				}
				if (best >= 0) {
					waypoint = pass == 0;
					return best;
				}
			}
			return -1;
		}

		bool PathEditor::MouseDown(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, glm::vec2 mouse, bool shift, bool ctrl) {
			if (!active || !scene.IsTerrainPlaced()) return false;
			Entity entity;
			TerrainPathComponent* path = Selected(scene, gizmo, &entity);
			bool waypoint = false;
			const int handle = path ? HandleAt(*path, view, mouse, waypoint) : -1;
			if (handle >= 0) {
				if (ctrl) {
					std::vector<glm::vec3>& list = waypoint ? path->waypoints : path->points;
					list.erase(list.begin() + handle);
					if (waypoint) routeChanged = true;
					changed = true;
					return true;
				}
				dragging = handle;
				draggingWaypoint = waypoint;
				released = false;
				return true;
			}
			glm::vec3 hit;
			if (!PointUnderMouse(scene, view, mouse, hit)) return false; // Off the terrain: the click selects as usual
			if (!path) {
				entity = NewPath(scene, hit);
				gizmo.Select(entity);
				path = Selected(scene, gizmo);
				if (!path) return true;
				SetStatus("A new path: click on the terrain for its next points", false);
			}
			// With a route the clicks place its waypoints, the route follows
			const bool routed = path->waypoints.size() >= 2;
			std::vector<glm::vec3>& list = routed ? path->waypoints : path->points;
			if (shift && list.size() >= 2) {
				list.insert(list.begin() + InsertAfter(list, path->closed, hit) + 1, hit);
			}
			else {
				list.push_back(hit);
			}
			if (routed) routeChanged = true;
			changed = true;
			return true;
		}

		void PathEditor::Update(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, glm::vec2 mouse, bool mouseHeld) {
			Entity entity;
			TerrainPathComponent* path = scene.IsTerrainPlaced() ? Selected(scene, gizmo, &entity) : nullptr;
			hoverPoint = -1;
			if (!path) {
				dragging = -1;
				released = false;
				return;
			}
			if (active && dragging < 0) {
				bool waypoint = false;
				hoverPoint = HandleAt(*path, view, mouse, waypoint);
				hoverWaypoint = waypoint;
			}
			if (dragging >= 0) {
				std::vector<glm::vec3>& list = draggingWaypoint ? path->waypoints : path->points;
				glm::vec3 hit;
				if (dragging >= static_cast<int>(list.size())) {
					dragging = -1;
				}
				else if (PointUnderMouse(scene, view, mouse, hit) && glm::length(hit - list[dragging]) > 1e-4f) {
					list[dragging] = hit;
					changed = true;
					if (draggingWaypoint) routeChanged = true;
				}
				hoverPoint = dragging;
				hoverWaypoint = draggingWaypoint;
				if (released) {
					dragging = -1;
					released = false;
				}
			}
			// Once the mouse is let go: the route made anew, the ground shaped anew
			if (dragging >= 0 || mouseHeld) return;
			if (routeChanged && autoGenerate && path->waypoints.size() >= 2) {
				std::string error;
				if (Fox::Scene::TerrainPaths::Generate(scene.GetTerrain(), *path, error)) changed = true;
				else SetStatus(error, true);
			}
			routeChanged = false;
			if (changed && live) {
				ApplyNow(scene, entity, *path);
			}
			changed = false;
		}

		bool PathEditor::ApplyNow(Scene& scene, Entity entity, TerrainPathComponent& path) {
			Fox::Scene::Terrain& terrain = scene.GetTerrain();
			// This path's last application, as long as nothing else changed the terrain since
			const bool replacing = applied && appliedEntity == entity && terrain.edits == appliedEdits && terrain.CanUndo();
			if (replacing) {
				terrain.Undo();
			}
			const auto displacement = scene.GetTerrainPathDisplacement(path);
			const bool ok = path.enabled && Fox::Scene::TerrainPaths::Apply(terrain, path, displacement.get());
			if (replacing || ok) {
				scene.ApplyTerrainEdits(true);
			}
			applied = ok;
			appliedEntity = entity;
			appliedEdits = terrain.edits;
			if (ok) {
				char text[128];
				std::snprintf(text, sizeof(text), "Applied: %.0f m %s", Fox::Scene::TerrainPaths::Length(path.points, path.closed),
					replacing ? "(in place of the last time)" : "(Ctrl+Z with the terrain brush on takes it back)");
				SetStatus(text, false);
			}
			else if (path.points.size() < 2) {
				SetStatus("A path needs at least two points", false);
			}
			return ok;
		}

		bool PathEditor::Generate(Scene& scene, TransformGizmo& gizmo) {
			Entity entity;
			TerrainPathComponent* path = scene.IsTerrainPlaced() ? Selected(scene, gizmo, &entity) : nullptr;
			if (!path) {
				SetStatus("Select a path first (or make one)", true);
				return false;
			}
			std::string error;
			if (!Fox::Scene::TerrainPaths::Generate(scene.GetTerrain(), *path, error)) {
				SetStatus(error, true);
				return false;
			}
			char text[128];
			std::snprintf(text, sizeof(text), "Route: %.0f m through %zu waypoints, %zu points", Fox::Scene::TerrainPaths::Length(path->points, path->closed),
				path->waypoints.size(), path->points.size());
			SetStatus(text, false);
			changed = false;
			if (live) ApplyNow(scene, entity, *path);
			return true;
		}

		bool PathEditor::Apply(Scene& scene, TransformGizmo& gizmo) {
			Entity entity;
			TerrainPathComponent* path = scene.IsTerrainPlaced() ? Selected(scene, gizmo, &entity) : nullptr;
			if (!path) {
				SetStatus("Select a path first (or make one)", true);
				return false;
			}
			changed = false;
			return ApplyNow(scene, entity, *path);
		}

		bool PathEditor::DrawSettings(Scene& scene, TerrainPathComponent& path) {
			bool changed = false;
			changed |= ImGui::Checkbox("On", &path.enabled);
			ImGui::SetItemTooltip("Off: applying it leaves the ground as it is");
			changed |= ImGui::Checkbox("Closed (a loop)", &path.closed);

			ImGui::SeparatorText("In the ground");
			changed |= ImGui::DragFloat("Width (m)", &path.width, 0.05f, 0.2f, 60.0f, "%.2f");
			changed |= ImGui::DragFloat("Shoulders (m)", &path.shoulder, 0.05f, 0.0f, 60.0f, "%.2f");
			ImGui::SetItemTooltip("On each side, how far it blends into the ground: gentle banks or a sharp cut");
			changed |= ImGui::SliderFloat("Levelling", &path.flatten, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("How far the ground goes to the path's level: 1 level across (a road), lower follows the ground (a trail)");
			changed |= ImGui::DragFloat("Sunk (m)", &path.depth, 0.01f, -5.0f, 10.0f, "%.2f");
			ImGui::SetItemTooltip("How far below the ground around it: worn in (a trail), a ditch, a riverbed; negative raises it (a causeway)");
			changed |= ImGui::DragFloat("Smoothing (m)", &path.smoothing, 0.25f, 0.0f, 200.0f, "%.1f");
			ImGui::SetItemTooltip("Its level is the ground's averaged over this far along it: fewer bumps, gentler grades");

			ImGui::SeparatorText("Surface");
			const Fox::Scene::Terrain* terrain = scene.IsTerrainPlaced() ? &scene.GetTerrain() : nullptr;
			const char* layerName = path.layer < 0 ? "(none)" : terrain && path.layer < terrain->settings.LayerCount()
				? terrain->settings.layers[path.layer].name.c_str() : "(missing)";
			if (ImGui::BeginCombo("Layer", layerName)) {
				if (ImGui::Selectable("(none)", path.layer < 0)) { path.layer = -1; changed = true; }
				for (int i = 0; terrain && i < terrain->settings.LayerCount(); i++) {
					ImGui::PushID(i);
					if (ImGui::Selectable(terrain->settings.layers[i].name.c_str(), path.layer == i)) { path.layer = i; changed = true; }
					ImGui::PopID();
				}
				ImGui::EndCombo();
			}
			ImGui::SetItemTooltip("The terrain layer painted along it (grass and other clutter on another layer thin out on it)");
			if (path.layer >= 0) {
				changed |= ImGui::SliderFloat("Paint", &path.paint, 0.0f, 1.0f, "%.2f");
				changed |= ImGui::DragFloat("Soft edges (m)", &path.edgeSoftness, 0.02f, 0.01f, 20.0f, "%.2f");
				changed |= ImGui::SliderFloat("Ragged edges", &path.edgeNoise, 0.0f, 1.0f, "%.2f");
			}

			ImGui::SeparatorText("Relief");
			changed |= ImGui::Checkbox("Displacement map", &path.displace);
			ImGui::SetItemTooltip("A height map baked into the ground where it is painted: stones, ruts, gravel\n"
				"(into the terrain's detail patches, finer than its grid, when it has them)");
			if (path.displace) {
				static std::vector<std::string> images;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 5.0) {
					images = Fox::Scene::TextureLibrary::ListImages("Textures");
					listed = ImGui::GetTime();
				}
				const bool layerHas = terrain && path.layer >= 0 && path.layer < terrain->settings.LayerCount()
					&& !terrain->settings.layers[path.layer].height.empty();
				const std::string fromLayer = layerHas ? "The layer's height map" : "The layer's height map (it has none)";
				if (ImGui::BeginCombo("Map", path.displacementMap.empty() ? fromLayer.c_str() : path.displacementMap.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable(fromLayer.c_str(), path.displacementMap.empty())) { path.displacementMap.clear(); changed = true; }
					for (const std::string& image : images) {
						if (ImGui::Selectable(image.c_str(), image == path.displacementMap)) { path.displacementMap = image; changed = true; }
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Mid grey stays, white up, black down");
				changed |= ImGui::DragFloat("Strength (m)", &path.displacementStrength, 0.005f, -2.0f, 2.0f, "%.3f");
				ImGui::SetItemTooltip("Metres from black to white (negative: inverted)");
				changed |= ImGui::DragFloat("Map size (m)", &path.displacementTiling, 0.05f, 0.1f, 100.0f, "%.2f");
				ImGui::SetItemTooltip("Metres one repeat of the map covers");
				changed |= ImGui::Checkbox("Along the path", &path.displacementAlongPath);
				ImGui::SetItemTooltip("Laid along it, following its turns (cobbles in rows); off: in world space");
			}

			ImGui::SeparatorText("Route");
			changed |= ImGui::DragFloat("Steepness cost", &path.slopeCost, 0.1f, 0.0f, 100.0f, "%.1f");
			ImGui::SetItemTooltip("How much climbing and sidehills cost against distance: 0 goes straight, high goes round hills");
			changed |= ImGui::DragFloat("Steepest (degrees)", &path.maxSlope, 0.25f, 2.0f, 80.0f, "%.1f");
			ImGui::SetItemTooltip("Steeper ground is avoided unless there is no other way");
			changed |= ImGui::SliderFloat("Meander", &path.meander, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("Wandering instead of the cheapest way: natural trails");
			changed |= ImGui::DragFloat("Point spacing (m)", &path.pointSpacing, 0.25f, 1.0f, 200.0f, "%.1f");
			int seed = static_cast<int>(path.seed);
			if (ImGui::InputInt("Seed", &seed)) { path.seed = static_cast<uint32_t>(std::max(seed, 0)); changed = true; }
			ImGui::SetItemTooltip("The pattern of the meander and the ragged edges");
			return changed;
		}

		void PathEditor::Draw(Scene& scene, TransformGizmo& gizmo, glm::vec3 spawn, bool* open, float uiScale) {
			if (!ImGui::Begin("Paths", open)) {
				ImGui::End();
				return;
			}
			if (!scene.GetEnvironment().terrain || !scene.IsTerrainPlaced()) {
				ImGui::TextWrapped("Paths are laid into the terrain: turn it on in Window > Terrain first.");
				active = false;
				ImGui::End();
				return;
			}
			auto& graph = scene.GetSceneGraph();
			Fox::Scene::Terrain& terrain = scene.GetTerrain();

			if (ImGui::Checkbox("Edit points in the view", &active) && !active) dragging = -1;
			ImGui::SetItemTooltip("Click on the terrain: a point at the end (a new path when none is selected)\n"
				"Drag a point: move it\nShift + click on the path: a point in between\nCtrl + click on a point: take it away");
			ImGui::SameLine();
			if (ImGui::Button("New path")) {
				gizmo.Select(NewPath(scene, spawn));
				active = true;
				SetStatus("A new path: click on the terrain for its points", false);
			}

			// The scene's paths
			ImGui::SeparatorText("Paths");
			Entity entity;
			TerrainPathComponent* path = Selected(scene, gizmo, &entity);
			int listed = 0;
			if (ImGui::BeginChild("##paths", ImVec2(0.0f, 90.0f * uiScale), ImGuiChildFlags_Borders)) {
				graph.GetRegistry().Each<TerrainPathComponent>([&](Entity e, TerrainPathComponent& p) {
					char label[160];
					std::snprintf(label, sizeof(label), "%s  (%.0f m, %zu points)##%u", graph.GetName(e).c_str(),
						Fox::Scene::TerrainPaths::Length(p.points, p.closed), p.points.size(), static_cast<unsigned>(listed));
					if (ImGui::Selectable(label, e == entity)) gizmo.Select(e);
					listed++;
				});
				if (listed == 0) ImGui::TextDisabled("None yet: New path, then click on the terrain");
			}
			ImGui::EndChild();

			if (path) {
				ImGui::SeparatorText(graph.GetName(entity).c_str());
				const bool routed = path->waypoints.size() >= 2;
				ImGui::TextDisabled("%zu points%s, %.0f m", path->points.size(),
					routed ? (" on a route through " + std::to_string(path->waypoints.size()) + " waypoints").c_str() : "",
					Fox::Scene::TerrainPaths::Length(path->points, path->closed));
				// Presets: the look of a few kinds of path
				if (ImGui::Button("Trail")) {
					path->width = 1.6f; path->shoulder = 1.2f; path->flatten = 0.55f; path->depth = 0.07f; path->smoothing = 6.0f;
					path->edgeSoftness = 0.6f; path->edgeNoise = 0.85f; path->meander = 0.5f; path->slopeCost = 6.0f; path->maxSlope = 30.0f;
					path->layer = LayerNamed(terrain, { "mud", "dirt", "sand" });
					path->displace = true; path->displacementMap.clear(); path->displacementStrength = 0.05f; path->displacementTiling = 1.5f;
					path->displacementAlongPath = false;
					changed = true;
				}
				ImGui::SetItemTooltip("Narrow, worn in, following the ground, ragged edges");
				ImGui::SameLine();
				if (ImGui::Button("Road")) {
					path->width = 5.0f; path->shoulder = 4.0f; path->flatten = 1.0f; path->depth = 0.0f; path->smoothing = 24.0f;
					path->edgeSoftness = 0.35f; path->edgeNoise = 0.1f; path->meander = 0.05f; path->slopeCost = 14.0f; path->maxSlope = 12.0f;
					path->layer = LayerNamed(terrain, { "cobble", "stone", "rock" });
					path->displace = true; path->displacementMap.clear(); path->displacementStrength = 0.1f; path->displacementTiling = 2.0f;
					path->displacementAlongPath = true;
					changed = true;
				}
				ImGui::SetItemTooltip("Wide, level across, gentle grades, clean edges");
				ImGui::SameLine();
				if (ImGui::Button("Riverbed")) {
					path->width = 4.0f; path->shoulder = 3.0f; path->flatten = 0.9f; path->depth = 0.9f; path->smoothing = 30.0f;
					path->edgeSoftness = 1.2f; path->edgeNoise = 0.7f; path->meander = 0.6f; path->slopeCost = 20.0f; path->maxSlope = 8.0f;
					path->layer = LayerNamed(terrain, { "sand", "mud" });
					path->displace = true; path->displacementMap.clear(); path->displacementStrength = 0.06f; path->displacementTiling = 3.0f;
					path->displacementAlongPath = false;
					changed = true;
				}
				ImGui::SetItemTooltip("Sunk deep, winding along the low ground (put water in it)");

				ImGui::SeparatorText("Make");
				ImGui::BeginDisabled(path->points.size() < 2 && path->waypoints.size() < 2);
				if (ImGui::Button(routed ? "Generate route again" : "Generate route")) Generate(scene, gizmo);
				ImGui::EndDisabled();
				ImGui::SetItemTooltip("The cheapest way over the ground through its waypoints (the first time: its points become the waypoints)");
				ImGui::SameLine();
				ImGui::BeginDisabled(path->points.size() < 2);
				if (ImGui::Button("Apply to terrain")) Apply(scene, gizmo);
				ImGui::EndDisabled();
				ImGui::SetItemTooltip("Levels the ground along it and paints its layer: one terrain stroke.\n"
					"Applied again it replaces the last time, as long as the terrain was not edited in between");
				ImGui::Checkbox("Apply as I edit", &live);
				ImGui::SetItemTooltip("Every change (points, settings) applies it anew in place of the last time");
				ImGui::SameLine();
				ImGui::Checkbox("Route follows waypoints", &autoGenerate);
				ImGui::SetItemTooltip("Moving, adding or taking away a waypoint generates the route again");
				if (routed && ImGui::SmallButton("Forget the waypoints")) {
					path->waypoints.clear();
					SetStatus("Its points are its own now: edit them one by one", false);
				}
				else if (!routed && path->points.size() >= 2 && ImGui::SmallButton("Points to waypoints")) {
					path->waypoints = path->points;
					SetStatus("Generate makes the route through them", false);
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("Reverse")) {
					std::reverse(path->points.begin(), path->points.end());
					std::reverse(path->waypoints.begin(), path->waypoints.end());
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("Clear points")) {
					path->points.clear();
					path->waypoints.clear();
					changed = true;
				}

				if (DrawSettings(scene, *path)) {
					changed = true;
					// The route's settings make it anew (when it has one), once the mouse is let go
					routeChanged = routeChanged || (routed && autoGenerate);
				}
			}
			else if (listed > 0) {
				ImGui::TextDisabled("Select a path to edit it");
			}

			if (!status.empty()) {
				ImGui::Spacing();
				if (statusError) ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.4f, 1.0f), "%s", status.c_str());
				else ImGui::TextWrapped("%s", status.c_str());
			}
			ImGui::End();
		}

		void PathEditor::DrawOverlay(Scene& scene, TransformGizmo& gizmo, const TransformGizmo::View& view, float uiScale) const {
			if (!scene.IsTerrainPlaced()) return;
			TerrainPathComponent* path = Selected(scene, gizmo);
			if (!path) return;
			const Fox::Scene::Terrain& terrain = scene.GetTerrain();
			ImDrawList* draw = ImGui::GetBackgroundDrawList();
			const ImU32 color = !path->enabled ? IM_COL32(160, 160, 160, 170) : active ? IM_COL32(255, 190, 70, 235) : IM_COL32(255, 190, 70, 150);
			const ImU32 edgeColor = (color & 0x00FFFFFF) | 0x90000000;
			auto ground = [&](glm::vec3 p) {
				float y;
				if (terrain.HeightAt(p.x, p.z, y)) p.y = y + 0.08f;
				return p;
			};
			auto polyline = [&](const std::vector<glm::vec3>& line, ImU32 c, float thickness, bool closed) {
				std::vector<ImVec2> pixels;
				auto flush = [&] {
					if (pixels.size() > 1) draw->AddPolyline(pixels.data(), static_cast<int>(pixels.size()), c, ImDrawFlags_None, thickness);
					pixels.clear();
				};
				for (size_t i = 0; i <= line.size(); i++) {
					if (i == line.size() && !closed) break;
					glm::vec2 pixel;
					if (TransformGizmo::Project(view, line[i % line.size()], pixel)) pixels.emplace_back(pixel.x, pixel.y);
					else flush();
				}
				flush();
			};
			if (path->points.size() >= 2) {
				const bool closed = path->closed && path->points.size() > 2;
				std::vector<glm::vec3> centre = Fox::Scene::TerrainPaths::Sample(path->points, path->closed, 1.0f);
				std::vector<glm::vec3> left(centre.size()), right(centre.size());
				const float half = path->width * 0.5f;
				for (size_t i = 0; i < centre.size(); i++) {
					const size_t a = i > 0 ? i - 1 : (closed ? centre.size() - 1 : 0);
					const size_t b = i + 1 < centre.size() ? i + 1 : (closed ? 0 : i);
					glm::vec2 tangent = Xz(centre[b]) - Xz(centre[a]);
					tangent = glm::dot(tangent, tangent) > 1e-8f ? glm::normalize(tangent) : glm::vec2(1.0f, 0.0f);
					const glm::vec3 side(-tangent.y, 0.0f, tangent.x);
					left[i] = ground(centre[i] + side * half);
					right[i] = ground(centre[i] - side * half);
					centre[i] = ground(centre[i]);
				}
				polyline(left, edgeColor, 1.0f * uiScale, closed);
				polyline(right, edgeColor, 1.0f * uiScale, closed);
				polyline(centre, color, 2.0f * uiScale, closed);
			}
			// The points; waypoints as larger diamonds
			for (int i = 0; i < static_cast<int>(path->points.size()); i++) {
				glm::vec2 pixel;
				if (!TransformGizmo::Project(view, path->points[i], pixel)) continue;
				const bool hovered = hoverPoint == i && !hoverWaypoint;
				draw->AddCircleFilled(ImVec2(pixel.x, pixel.y), (hovered ? 6.0f : 3.5f) * uiScale, hovered ? IM_COL32(255, 255, 255, 255) : color);
			}
			for (int i = 0; i < static_cast<int>(path->waypoints.size()); i++) {
				glm::vec2 pixel;
				if (!TransformGizmo::Project(view, path->waypoints[i], pixel)) continue;
				const bool hovered = hoverPoint == i && hoverWaypoint;
				const float r = (hovered ? 9.0f : 7.0f) * uiScale;
				const ImVec2 c(pixel.x, pixel.y);
				draw->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), hovered ? IM_COL32(255, 255, 255, 255) : IM_COL32(90, 200, 255, 235));
				draw->AddQuad(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), IM_COL32(20, 30, 40, 220), 1.5f * uiScale);
			}
		}
	}
}
