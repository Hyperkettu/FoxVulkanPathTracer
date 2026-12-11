#include "FoxRenderer.h"

namespace Fox {

	namespace Editor {

		namespace {
			using Fox::Graphics::Geometry::ClosedSpline;
			using Fox::Graphics::Geometry::OpenSpline;

			const ImU32 GRID_COLOR = IM_COL32(90, 90, 90, 255);
			const ImU32 REFERENCE_COLOR = IM_COL32(120, 120, 120, 160);
			const ImU32 CURVE_COLOR = IM_COL32(235, 235, 235, 255);
			const ImU32 POINT_COLOR = IM_COL32(80, 170, 255, 255);
			const ImU32 SELECTED_COLOR = IM_COL32(255, 210, 50, 255);
			const ImU32 BACKGROUND_COLOR = IM_COL32(25, 25, 28, 255);

			// A closed outline with lobes, like a buttressed trunk
			ClosedSpline Lobed(int lobes, float depth) {
				ClosedSpline spline;
				const int count = lobes * 2;
				for (int i = 0; i < count; i++) {
					const float angle = glm::two_pi<float>() * static_cast<float>(i) / static_cast<float>(count);
					const float radius = i % 2 == 0 ? 1.0f + depth : 1.0f - depth * 0.5f;
					spline.points.emplace_back(std::cos(angle) * radius, std::sin(angle) * radius);
				}
				return spline;
			}

			// The curve's offsets resampled to a new number of evenly spaced points
			std::vector<glm::vec2> Resampled(const std::vector<glm::vec2>& points, int count) {
				OpenSpline<glm::vec2> spline;
				spline.points = points;
				std::vector<glm::vec2> result(count);
				for (int i = 0; i < count; i++) {
					result[i] = spline.Evaluate(static_cast<float>(i) / static_cast<float>(std::max(count - 1, 1)));
				}
				return result;
			}
		}

		void TreeEditor::Draw(Scene& scene, TransformGizmo& gizmo, const glm::vec3& cameraPosition, const glm::vec3& cameraForward, bool* open, float uiScale) {
			const std::vector<Fox::ECS::Entity> trees = scene.GetTreeEntities();

			// A tree selected (in the scene or the hierarchy) becomes the one being edited
			if (scene.GetTree(gizmo.GetSelected())) {
				selected = gizmo.GetSelected();
			}
			if (!scene.GetTree(selected)) {
				selected = trees.empty() ? Fox::ECS::Entity{} : trees.front();
			}

			if (!ImGui::Begin("Trees", open)) {
				ImGui::End();
				return;
			}

			DrawTreeList(scene, gizmo, cameraPosition, cameraForward);

			if (Scene::Tree* edited = scene.GetTree(selected)) {
				Scene::Tree& tree = *edited;
				auto& shape = tree.shape;
				bool shapeChanged = false;   // Needs new geometry
				bool lookChanged = false;    // Materials only

				ImGui::Separator();
				ImGui::Text("%s", scene.GetSceneGraph().GetName(selected).c_str());
				if (const size_t instances = scene.CountUsers(&tree); instances > 1) {
					ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.4f, 1.0f), "%zu instances share this tree: changes apply to all of them", instances);
				}
				if (tree.mesh) {
					ImGui::SameLine();
					ImGui::TextDisabled("%zu triangles, %zu bones, generated in %.0f ms",
						tree.mesh->indices.size() / 3, tree.mesh->bones.size(), tree.generationSeconds * 1000.0f);
				}

				if (ImGui::CollapsingHeader("Placement", ImGuiTreeNodeFlags_DefaultOpen)) {
					DrawPlacement(scene, selected);
				}

				if (ImGui::CollapsingHeader("Trunk", ImGuiTreeNodeFlags_DefaultOpen)) {
					shapeChanged |= ImGui::DragFloat("Height (m)", &shape.trunkLength, 0.05f, 1.0f, 30.0f, "%.2f");
					shapeChanged |= ImGui::DragFloat("Radius (m)", &shape.trunkRadius, 0.005f, 0.05f, 1.5f, "%.3f");
					shapeChanged |= ImGui::SliderFloat("Taper", &shape.trunkTaper, 0.05f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderInt("Segments", &shape.trunkCylinders, 2, 24);

					if (ImGui::BeginCombo("Style", "Choose a style...")) {
						const auto& styles = Fox::Graphics::Geometry::TRUNK_STYLES;
						for (size_t i = 0; i < styles.size(); i++) {
							if (ImGui::Selectable(styles[i])) {
								Fox::Graphics::Geometry::ApplyTrunkStyle(shape, i);
								shapeChanged = true;
							}
						}
						ImGui::EndCombo();
					}
					ImGui::SetItemTooltip("A ready-made trunk to start from: sets the radius over height, the surface, twist and irregularity");

					ImGui::SeparatorText("Radius over height");
					shapeChanged |= DrawProfile("trunkProfile", shape.trunkProfile, profilePoint, shape.trunkTaper, uiScale);

					ImGui::SeparatorText("Surface (unrolled: around and up the trunk)");
					shapeChanged |= DrawSurface(shape, uiScale);
					shapeChanged |= ImGui::SliderFloat("Surface on branches", &shape.surfaceOnBranches, 0.0f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Twist", &shape.trunkTwist, -2.0f, 2.0f, "%.2f turns");
					ImGui::SetItemTooltip("How far the cross-section, the surface and the bark wind around the trunk on the way up");
					shapeChanged |= ImGui::SliderFloat("Irregularity", &shape.irregularity, 0.0f, 0.5f, "%.2f");
					ImGui::SetItemTooltip("Random bulges and dents on the trunk and every branch (a new Seed gives new ones)");
					shapeChanged |= ImGui::SliderFloat("Irregularity size (m)", &shape.irregularityScale, 0.1f, 3.0f, "%.2f");

					ImGui::SeparatorText("Cross-section");
					shapeChanged |= DrawCrossSection(shape, uiScale);
					shapeChanged |= ImGui::SliderFloat("Shape at base", &shape.crossSectionBase, 0.0f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Shape at top", &shape.crossSectionTop, 0.0f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Shape on branches", &shape.branchCrossSection, 0.0f, 1.0f, "%.2f");

					ImGui::SeparatorText("Curve (centre line, base to top)");
					shapeChanged |= DrawTrunkCurve(shape, uiScale);
				}

				if (ImGui::CollapsingHeader("Branches")) {
					shapeChanged |= ImGui::SliderInt("Levels", &shape.branchLevels, 0, 3);
					shapeChanged |= ImGui::SliderFloat("First branch at", &shape.firstBranchHeight, 0.0f, 0.95f, "%.2f of height");
					shapeChanged |= ImGui::SliderInt("Per trunk segment", &shape.trunkBranches, 0, 6);
					shapeChanged |= ImGui::SliderInt("Per branch segment", &shape.branchBranches, 0, 6);
					shapeChanged |= ImGui::SliderFloat("Angle", &shape.branchAngle, 5.0f, 110.0f, "%.0f deg");
					shapeChanged |= ImGui::SliderFloat("Length ratio", &shape.branchLengthRatio, 0.1f, 1.2f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Thickness ratio", &shape.branchRadiusRatio, 0.1f, 0.9f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Towards light", &shape.upwardTendency, -0.3f, 0.5f, "%.2f");
					ImGui::SeparatorText("Radius along each branch");
					shapeChanged |= DrawProfile("branchProfile", shape.branchProfile, branchProfilePoint, 0.3f, uiScale);
				}

				if (ImGui::CollapsingHeader("Randomness")) {
					int seed = static_cast<int>(shape.seed);
					if (ImGui::InputInt("Seed", &seed)) {
						shape.seed = static_cast<uint32_t>(std::max(seed, 0));
						shapeChanged = true;
					}
					ImGui::SameLine();
					if (ImGui::Button("New")) {
						shape.seed = static_cast<uint32_t>(std::rand()) * 7919u + static_cast<uint32_t>(std::rand());
						shapeChanged = true;
					}
					shapeChanged |= ImGui::SliderFloat("Branch bending", &shape.bendiness, 0.0f, 0.6f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Trunk wander", &shape.trunkWander, 0.0f, 0.3f, "%.3f");
					shapeChanged |= ImGui::SliderFloat("Angle variation", &shape.angleVariation, 0.0f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Length variation", &shape.lengthVariation, 0.0f, 0.9f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Position variation", &shape.positionVariation, 0.0f, 1.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Spiral variation", &shape.azimuthVariation, 0.0f, 3.0f, "%.2f rad");
					shapeChanged |= ImGui::SliderFloat("Leaf size variation", &shape.leafSizeVariation, 0.0f, 0.9f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Leaf roll", &shape.leafRollVariation, 0.0f, 90.0f, "%.0f deg");
				}

				if (ImGui::CollapsingHeader("Leaves")) {
					shapeChanged |= ImGui::Checkbox("Leaves", &shape.leaves);
					shapeChanged |= ImGui::SliderInt("From branch level", &shape.leafLevel, 0, 3);
					shapeChanged |= ImGui::SliderInt("Per segment", &shape.leavesPerCylinder, 0, 8);
					shapeChanged |= ImGui::SliderFloat("Card size (m)", &shape.leafSize, 0.1f, 2.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Droop (m)", &shape.leafCurl, -0.2f, 0.4f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Leaf relief (m)", &shape.leafDisplacementScale, 0.0f, 0.15f, "%.3f");
				}

				if (ImGui::CollapsingHeader("Fruit")) {
					shapeChanged |= ImGui::Checkbox("Fruit", &shape.fruit);
					ImGui::TextDisabled("Clusters of berries on the outermost leafy twigs");
					shapeChanged |= ImGui::SliderFloat("Clusters per twig", &shape.fruitClusters, 0.0f, 4.0f, "%.2f");
					shapeChanged |= ImGui::SliderInt("Berries per cluster", &shape.fruitPerCluster, 1, 60);
					shapeChanged |= ImGui::SliderFloat("Berry radius (m)", &shape.fruitRadius, 0.005f, 0.15f, "%.3f");
					shapeChanged |= ImGui::SliderFloat("Size variation", &shape.fruitSizeVariation, 0.0f, 0.6f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Cluster radius (m)", &shape.fruitClusterSize, 0.0f, 0.6f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Hang (m)", &shape.fruitHang, 0.0f, 0.6f, "%.2f");
					lookChanged |= ImGui::ColorEdit3("Fruit color", &tree.look.fruitColor.x);
					lookChanged |= ImGui::SliderFloat("Fruit roughness", &tree.look.fruitRoughness, 0.0f, 1.0f, "%.2f");
				}

				if (ImGui::CollapsingHeader("Bark relief")) {
					shapeChanged |= ImGui::SliderFloat("Relief (m)", &shape.displacementScale, 0.0f, 0.4f, "%.3f");
					shapeChanged |= ImGui::SliderFloat("Texture size (m)", &shape.textureSize, 0.1f, 4.0f, "%.2f");
					shapeChanged |= ImGui::SliderFloat("Detail (m)", &shape.detailEdgeLength, 0.01f, 0.2f, "%.3f");
					shapeChanged |= ImGui::SliderFloat("Smooth below radius", &shape.minDisplacedRadius, 0.0f, 0.3f, "%.3f m");
				}

				if (ImGui::CollapsingHeader("Materials")) {
					auto& look = tree.look;
					ImGui::SeparatorText("Bark");
					lookChanged |= DrawTextures("bark", look.bark, shapeChanged);
					lookChanged |= ImGui::ColorEdit3("Bark tint", &look.barkTint.x);
					lookChanged |= ImGui::SliderFloat("Bark roughness", &look.barkRoughness, 0.0f, 1.0f, "%.2f");

					ImGui::SeparatorText("Leaves");
					lookChanged |= DrawTextures("leaf", look.leaf, shapeChanged);
					lookChanged |= ImGui::ColorEdit3("Leaf tint", &look.leafTint.x);
					lookChanged |= ImGui::SliderFloat("Leaf roughness", &look.leafRoughness, 0.0f, 1.0f, "%.2f");
					lookChanged |= ImGui::SliderFloat("Alpha cutoff", &look.alphaCutoff, 0.05f, 0.95f, "%.2f");
				}

				if (ImGui::CollapsingHeader("Wind")) {
					auto& wind = tree.wind;
					// Live: the springs pick these up every frame
					ImGui::TextDisabled("Direction: Environment window > Wind (one wind for all trees)");
					ImGui::SliderFloat("Speed (m/s)", &wind.windSpeed, 0.0f, 30.0f, "%.1f");
					ImGui::SliderFloat("Gusts", &wind.gustStrength, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Gust speed (m/s)", &wind.gustSpeed, 0.5f, 20.0f, "%.1f");
					ImGui::SliderFloat("Flutter", &wind.turbulence, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Response", &wind.response, 0.0f, 30.0f, "%.1f");
					ImGui::SliderFloat("Damping", &wind.dampingRatio, 0.01f, 1.0f, "%.2f");
					ImGui::SliderFloat("Trunk sway (Hz)", &wind.trunkFrequency, 0.1f, 2.0f, "%.2f");
					ImGui::SliderFloat("Twig sway (Hz)", &wind.maxFrequency, 0.5f, 8.0f, "%.2f");
					ImGui::SliderFloat("Max bend", &wind.maxAngle, 0.05f, 1.0f, "%.2f rad");
				}

				if (ImGui::CollapsingHeader("Growth")) {
					// Live, like the wind: the bones and the leaves' unfolding follow every frame
					auto& growth = tree.growth;
					if (ImGui::Checkbox("Grows", &growth.enabled) && growth.enabled) {
						tree.growthTime = 0.0f;
						tree.growthPaused = false;
					}
					ImGui::SetItemTooltip("From a sprout: the trunk rises, branches sprout and lengthen, then the leaves unfold");
					if (growth.enabled) {
						float progress = tree.GrowthProgress() * 100.0f;
						if (ImGui::SliderFloat("Grown", &progress, 0.0f, 100.0f, "%.0f %%")) {
							tree.growthTime = progress / 100.0f * std::max(growth.duration, 0.01f);
							tree.growthPaused = true; // Scrubbing holds it there
						}
						if (ImGui::Button(tree.growthPaused ? "Play" : "Pause")) {
							tree.growthPaused = !tree.growthPaused;
							if (!tree.growthPaused && tree.GrowthProgress() >= 1.0f) {
								tree.growthTime = 0.0f;
							}
						}
						ImGui::SameLine();
						if (ImGui::Button("Restart")) {
							tree.growthTime = 0.0f;
							tree.growthPaused = false;
						}
						ImGui::SameLine();
						ImGui::Checkbox("Loop", &growth.loop);
						ImGui::SliderFloat("Duration (s)", &growth.duration, 1.0f, 300.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
						ImGui::SliderFloat("Sprout size", &growth.startScale, 0.01f, 1.0f, "%.2f");
						ImGui::SetItemTooltip("Size of the tree when it starts, relative to the grown tree");
						ImGui::SliderFloat("Leaves follow by", &growth.leafLag, 0.0f, 1.0f, "%.2f");
						ImGui::SetItemTooltip("How far behind the growing branches the leaves unfold (a fraction of the tree)");
						ImGui::TextDisabled("Play (F5) grows it from the start; instances grow together");
					}
				}

				if (shapeChanged) {
					tree.regenerate = true;
				}
				if (shapeChanged || lookChanged) {
					scene.MarkTreesChanged();
				}
			}

			if (!status.empty()) {
				ImGui::Separator();
				if (statusIsError) {
					ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.35f, 1.0f), "%s", status.c_str());
				}
				else {
					ImGui::TextDisabled("%s", status.c_str());
				}
			}

			ImGui::End();
		}

		void TreeEditor::DrawTreeList(Scene& scene, TransformGizmo& gizmo, const glm::vec3& cameraPosition, const glm::vec3& cameraForward) {
			const std::vector<Fox::ECS::Entity> trees = scene.GetTreeEntities();
			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();

			// New trees stand on the ground in front of the camera
			auto inFront = [&]() {
				glm::vec3 forward(cameraForward.x, 0.0f, cameraForward.z);
				forward = glm::dot(forward, forward) > 1e-6f ? glm::normalize(forward) : glm::vec3(1.0f, 0.0f, 0.0f);
				glm::vec3 position = cameraPosition + forward * 12.0f;
				position.y = scene.GetGroundHeightAt(position.x, position.z);
				return position;
			};

			const Scene::Tree* tree = scene.GetTree(selected);
			if (ImGui::Button("Add tree")) {
				selected = scene.AddTree(inFront());
				gizmo.Select(selected);
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(!tree);
			if (ImGui::Button("Duplicate") && tree) {
				selected = scene.AddTree(inFront(), tree);
				gizmo.Select(selected);
			}
			ImGui::SetItemTooltip("A new tree with the same settings, edited on its own");
			ImGui::SameLine();
			if (ImGui::Button("Add Instance") && tree) {
				// The same tree once more: no new geometry, and edits change both
				const auto& mesh = graph.GetRegistry().Get<Fox::Scene::MeshComponent>(selected);
				Fox::Scene::Transform transform = graph.GetWorldTransform(selected);
				transform.position = inFront();
				selected = scene.AddTreeInstance(mesh.tree, transform, graph.GetName(selected));
				gizmo.Select(selected);
			}
			ImGui::SetItemTooltip("The same tree once more: it shares the geometry, and edits change every instance");
			ImGui::SameLine();
			if (ImGui::Button("Remove") && tree) {
				if (graph.IsAncestorOf(selected, gizmo.GetSelected())) {
					gizmo.Select({});
				}
				scene.DestroyEntity(selected);
				selected = {};
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			ImGui::Checkbox("Live update", &liveUpdate);
			ImGui::SetItemTooltip("Rebuild while dragging a control (otherwise when it is released)");

			// Room left for trees on the GPU
			const float used = static_cast<float>(scene.GetDynamicVertexCount()) / static_cast<float>(Scene::DYNAMIC_VERTEX_CAPACITY);
			const float usedIndices = static_cast<float>(scene.GetDynamicIndexCount()) / static_cast<float>(Scene::DYNAMIC_INDEX_CAPACITY);
			char overlay[64];
			std::snprintf(overlay, sizeof(overlay), "Tree geometry: %.0f%% of the room", std::max(used, usedIndices) * 100.0f);
			ImGui::ProgressBar(std::max(used, usedIndices), ImVec2(-1.0f, 0.0f), overlay);

			if (ImGui::BeginListBox("##trees", ImVec2(-1.0f, ImGui::GetTextLineHeightWithSpacing() * std::clamp(static_cast<float>(trees.size()), 2.0f, 6.0f)))) {
				// One row per tree, with how many instances it has (painted forests share a few trees)
				const Scene::Tree* selectedTree = scene.GetTree(selected);
				std::vector<const Scene::Tree*> listed;
				for (Fox::ECS::Entity entity : trees) {
					const Scene::Tree* rowTree = scene.GetTree(entity);
					if (std::find(listed.begin(), listed.end(), rowTree) != listed.end()) {
						continue;
					}
					listed.push_back(rowTree);
					const size_t instances = scene.CountUsers(rowTree);
					std::string label = graph.GetName(entity);
					if (instances > 1) {
						label += "  (" + std::to_string(instances) + " instances)";
					}
					ImGui::PushID(static_cast<int>(entity.index));
					if (ImGui::Selectable(label.c_str(), rowTree == selectedTree)) {
						selected = entity;
						gizmo.Select(entity);
					}
					ImGui::PopID();
				}
				ImGui::EndListBox();
			}
		}

		void TreeEditor::DrawPlacement(Scene& scene, Fox::ECS::Entity entity) {
			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
			char name[64];
			std::snprintf(name, sizeof(name), "%s", graph.GetName(entity).c_str());
			if (ImGui::InputText("Name", name, sizeof(name), ImGuiInputTextFlags_EnterReturnsTrue)) {
				graph.SetName(entity, name);
			}

			// Its entity, in the world: changes here take effect right away, as with the gizmos
			auto transform = graph.GetWorldTransform(entity);
			bool moved = ImGui::DragFloat3("Position", &transform.position.x, 0.05f, 0.0f, 0.0f, "%.2f");

			const glm::vec3 euler = glm::degrees(glm::eulerAngles(transform.rotation));
			float yaw = euler.y;
			if (ImGui::SliderFloat("Turn", &yaw, -180.0f, 180.0f, "%.0f deg")) {
				transform.rotation = glm::quat(glm::radians(glm::vec3(euler.x, yaw, euler.z)));
				moved = true;
			}

			float scale = transform.scale.y;
			if (ImGui::DragFloat("Scale", &scale, 0.01f, 0.05f, 20.0f, "%.2f")) {
				transform.scale = glm::vec3(scale);
				moved = true;
			}
			if (ImGui::Button("Stand on the ground")) {
				transform.position.y = scene.GetGroundHeightAt(transform.position.x, transform.position.z);
				moved = true;
			}
			if (moved) {
				graph.SetWorldTransform(entity, transform);
			}
		}

		bool TreeEditor::DrawCrossSection(Fox::Graphics::Geometry::TreeSettings& shape, float uiScale) {
			auto& points = shape.crossSection.points;
			bool changed = false;

			const float size = 220.0f * uiScale;
			const ImVec2 corner = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("##crossSection", ImVec2(size, size));
			ImDrawList* draw = ImGui::GetWindowDrawList();

			const ImVec2 center(corner.x + size * 0.5f, corner.y + size * 0.5f);
			const float unit = size * 0.33f; // Radius 1 (the trunk radius)
			auto toScreen = [&](glm::vec2 p) { return ImVec2(center.x + p.x * unit, center.y - p.y * unit); };
			auto fromScreen = [&](ImVec2 s) { return glm::vec2((s.x - center.x) / unit, (center.y - s.y) / unit); };

			draw->AddRectFilled(corner, ImVec2(corner.x + size, corner.y + size), BACKGROUND_COLOR);
			draw->AddLine(ImVec2(corner.x, center.y), ImVec2(corner.x + size, center.y), GRID_COLOR);
			draw->AddLine(ImVec2(center.x, corner.y), ImVec2(center.x, corner.y + size), GRID_COLOR);
			draw->AddCircle(center, unit, REFERENCE_COLOR, 64);

			// Grab the nearest control point, then drag it
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			if (ImGui::IsItemActivated()) {
				sectionPoint = -1;
				float best = 10.0f * uiScale;
				for (int i = 0; i < static_cast<int>(points.size()); i++) {
					const ImVec2 p = toScreen(points[i]);
					const float distance = std::hypot(p.x - mouse.x, p.y - mouse.y);
					if (distance < best) {
						best = distance;
						sectionPoint = i;
					}
				}
			}
			if (ImGui::IsItemActive() && sectionPoint >= 0 && sectionPoint < static_cast<int>(points.size())) {
				const glm::vec2 p = glm::clamp(fromScreen(mouse), glm::vec2(-1.45f), glm::vec2(1.45f));
				if (p != points[sectionPoint]) {
					points[sectionPoint] = p;
					changed = true;
				}
			}

			// The outline, as the generator evaluates it
			const int samples = 128;
			ImVec2 previous = toScreen(shape.crossSection.Evaluate(0.0f));
			for (int k = 1; k <= samples; k++) {
				const ImVec2 next = toScreen(shape.crossSection.Evaluate(static_cast<float>(k) / samples));
				draw->AddLine(previous, next, CURVE_COLOR, 2.0f * uiScale);
				previous = next;
			}
			for (int i = 0; i < static_cast<int>(points.size()); i++) {
				draw->AddCircleFilled(toScreen(points[i]), 5.0f * uiScale, i == sectionPoint ? SELECTED_COLOR : POINT_COLOR);
			}

			// Editing the set of points
			ImGui::SameLine();
			ImGui::BeginGroup();
			if (ImGui::Button("Add point")) {
				// Halfway along the outline after the selected point
				const int after = sectionPoint >= 0 ? sectionPoint : static_cast<int>(points.size()) - 1;
				const float t = (static_cast<float>(after) + 0.5f) / static_cast<float>(points.size());
				points.insert(points.begin() + after + 1, shape.crossSection.Evaluate(t));
				sectionPoint = after + 1;
				changed = true;
			}
			ImGui::BeginDisabled(points.size() <= 3 || sectionPoint < 0);
			if (ImGui::Button("Remove point") && sectionPoint >= 0 && sectionPoint < static_cast<int>(points.size())) {
				points.erase(points.begin() + sectionPoint);
				sectionPoint = -1;
				changed = true;
			}
			ImGui::EndDisabled();
			ImGui::Spacing();
			ImGui::TextDisabled("Presets");
			if (ImGui::Button("Round")) { shape.crossSection = ClosedSpline::Circle(8); changed = true; }
			if (ImGui::Button("Oval")) {
				shape.crossSection = ClosedSpline::Circle(8);
				for (auto& p : shape.crossSection.points) p *= glm::vec2(1.25f, 0.8f);
				changed = true;
			}
			if (ImGui::Button("Ribbed")) { shape.crossSection = Lobed(7, 0.12f); changed = true; }
			if (ImGui::Button("Buttressed")) { shape.crossSection = Lobed(5, 0.35f); changed = true; }
			ImGui::EndGroup();

			return changed;
		}

		// A radius over height: the silhouette, with a handle at each height to pull in or out
		bool TreeEditor::DrawProfile(const char* id, std::vector<float>& profile, int& point, float radiusTop, float uiScale) {
			using Fox::Graphics::Geometry::ProfileAt;
			if (profile.size() < 2) {
				profile = { 1.0f, 1.0f };
			}
			ImGui::PushID(id);
			bool changed = false;
			const int count = static_cast<int>(profile.size());
			const float size = 220.0f * uiScale, margin = 10.0f * uiScale;
			const float widest = 3.0f; // The canvas' edge, in plain radii
			const ImVec2 corner = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("##canvas", ImVec2(size, size));
			ImGui::SetItemTooltip("Drag a point sideways: the radius at that height");
			ImDrawList* draw = ImGui::GetWindowDrawList();
			const float center = corner.x + size * 0.5f, unit = (size * 0.5f - margin) / widest;
			auto toScreen = [&](float radius, float along) { return ImVec2(center + radius * unit, corner.y + size - margin - along * (size - 2.0f * margin)); };
			auto heightOf = [&](int i) { return static_cast<float>(i) / static_cast<float>(count - 1); };

			const ImVec2 mouse = ImGui::GetIO().MousePos;
			if (ImGui::IsItemActivated()) {
				point = -1;
				float best = 14.0f * uiScale;
				for (int i = 0; i < count; i++) {
					const ImVec2 p = toScreen(profile[i], heightOf(i));
					const float distance = std::hypot(p.x - mouse.x, p.y - mouse.y);
					if (distance < best) {
						best = distance;
						point = i;
					}
				}
			}
			if (ImGui::IsItemActive() && point >= 0 && point < count && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 1.0f)) {
				const float radius = glm::clamp((mouse.x - center) / unit, 0.1f, widest);
				if (radius != profile[point]) {
					profile[point] = radius;
					changed = true;
				}
			}

			draw->PushClipRect(corner, ImVec2(corner.x + size, corner.y + size), true);
			draw->AddRectFilled(corner, ImVec2(corner.x + size, corner.y + size), BACKGROUND_COLOR);
			const int samples = 64;
			// The silhouette, taper and all, under the curve
			for (int k = 0; k < samples; k++) {
				const float a = static_cast<float>(k) / samples, b = static_cast<float>(k + 1) / samples;
				const float ra = glm::mix(1.0f, radiusTop, a) * ProfileAt(profile, a), rb = glm::mix(1.0f, radiusTop, b) * ProfileAt(profile, b);
				draw->AddQuadFilled(toScreen(-ra, a), toScreen(ra, a), toScreen(rb, b), toScreen(-rb, b), IM_COL32(95, 75, 55, 255));
			}
			draw->AddLine(ImVec2(center, corner.y), ImVec2(center, corner.y + size), GRID_COLOR);
			draw->AddLine(toScreen(1.0f, 0.0f), toScreen(1.0f, 1.0f), REFERENCE_COLOR);
			ImVec2 previous = toScreen(ProfileAt(profile, 0.0f), 0.0f);
			for (int k = 1; k <= samples; k++) {
				const float along = static_cast<float>(k) / samples;
				const ImVec2 next = toScreen(ProfileAt(profile, along), along);
				draw->AddLine(previous, next, CURVE_COLOR, 2.0f * uiScale);
				previous = next;
			}
			for (int i = 0; i < count; i++) {
				draw->AddCircleFilled(toScreen(profile[i], heightOf(i)), 5.0f * uiScale, i == point ? SELECTED_COLOR : POINT_COLOR);
			}
			draw->PopClipRect();

			// The same curve through another number of points
			auto resample = [&](int points) {
				std::vector<float> result(points);
				for (int i = 0; i < points; i++) {
					result[i] = ProfileAt(profile, static_cast<float>(i) / static_cast<float>(points - 1));
				}
				profile = std::move(result);
				point = -1;
				changed = true;
			};
			ImGui::SameLine();
			ImGui::BeginGroup();
			ImGui::BeginDisabled(count >= 24);
			if (ImGui::Button("More points")) { resample(count + 1); }
			ImGui::EndDisabled();
			ImGui::BeginDisabled(count <= 2);
			if (ImGui::Button("Fewer points")) { resample(count - 1); }
			ImGui::EndDisabled();
			ImGui::Spacing();
			ImGui::TextDisabled("Presets");
			auto preset = [&](const char* label, std::vector<float> values) {
				if (ImGui::Button(label)) {
					profile = std::move(values);
					point = -1;
					changed = true;
				}
			};
			preset("Even", { 1.0f, 1.0f, 1.0f, 1.0f, 1.0f });
			preset("Flared", { 2.0f, 1.2f, 1.0f, 1.0f, 1.0f, 1.0f, 1.0f });
			preset("Bottle", { 1.6f, 2.2f, 2.4f, 2.1f, 1.5f, 1.1f, 1.0f });
			preset("Waist", { 1.5f, 1.0f, 0.65f, 0.65f, 1.0f, 1.3f });
			preset("Knobbly", { 1.5f, 0.9f, 1.25f, 0.85f, 1.25f, 0.85f, 1.2f, 0.9f, 1.1f });
			ImGui::EndGroup();
			ImGui::PopID();
			return changed;
		}

		// The surface's control points on the unrolled trunk: around it to the right, up it upwards, light where it
		// bulges out
		bool TreeEditor::DrawSurface(Fox::Graphics::Geometry::TreeSettings& shape, float uiScale) {
			using Fox::Graphics::Geometry::SurfaceAt;
			shape.surfaceColumns = std::clamp(shape.surfaceColumns, 3, 16);
			shape.surfaceRows = std::clamp(shape.surfaceRows, 2, 32);
			const int columns = shape.surfaceColumns, rows = shape.surfaceRows;
			const size_t needed = static_cast<size_t>(columns) * static_cast<size_t>(rows);
			if (shape.surface.size() != needed) {
				shape.surface.clear();
			}
			if (surfacePoint >= static_cast<int>(needed)) {
				surfacePoint = -1;
			}
			ImGui::PushID("surface");
			bool changed = false;
			const float size = 220.0f * uiScale, margin = 8.0f * uiScale, inner = size - 2.0f * margin;
			const ImVec2 corner = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("##canvas", ImVec2(size, size));
			ImGui::SetItemTooltip("Drag a point up to pull the bark out there, down to push it in");
			auto toScreen = [&](float u, float v) { return ImVec2(corner.x + margin + u * inner, corner.y + size - margin - v * inner); };
			auto placeOf = [&](int c, int r) { return toScreen((static_cast<float>(c) + 0.5f) / static_cast<float>(columns), static_cast<float>(r) / static_cast<float>(rows - 1)); };

			const ImVec2 mouse = ImGui::GetIO().MousePos;
			if (ImGui::IsItemActivated()) {
				surfacePoint = -1;
				float best = 14.0f * uiScale;
				for (int r = 0; r < rows; r++) {
					for (int c = 0; c < columns; c++) {
						const ImVec2 p = placeOf(c, r);
						const float distance = std::hypot(p.x - mouse.x, p.y - mouse.y);
						if (distance < best) {
							best = distance;
							surfacePoint = r * columns + c;
						}
					}
				}
			}
			auto set = [&](float value) {
				if (shape.surface.empty()) {
					shape.surface.assign(needed, 0.0f);
				}
				value = glm::clamp(value, -0.8f, 2.0f);
				if (shape.surface[surfacePoint] != value) {
					shape.surface[surfacePoint] = value;
					changed = true;
				}
			};
			const float value = surfacePoint >= 0 && !shape.surface.empty() ? shape.surface[surfacePoint] : 0.0f;
			if (ImGui::IsItemActive() && surfacePoint >= 0 && ImGui::GetIO().MouseDelta.y != 0.0f) {
				set(value - ImGui::GetIO().MouseDelta.y / (120.0f * uiScale));
			}

			ImDrawList* draw = ImGui::GetWindowDrawList();
			draw->AddRectFilled(corner, ImVec2(corner.x + size, corner.y + size), BACKGROUND_COLOR);
			const int cells = 44;
			for (int y = 0; y < cells; y++) {
				for (int x = 0; x < cells; x++) {
					const float u = (static_cast<float>(x) + 0.5f) / cells, v = (static_cast<float>(y) + 0.5f) / cells;
					const float bulge = SurfaceAt(shape, u - 0.5f / static_cast<float>(columns), v);
					const float light = glm::clamp(0.4f + (bulge > 0.0f ? bulge * 0.7f : bulge * 0.6f), 0.04f, 1.0f);
					const ImU32 color = IM_COL32(static_cast<int>(light * 235.0f), static_cast<int>(light * 190.0f), static_cast<int>(light * 140.0f), 255);
					draw->AddRectFilled(toScreen(static_cast<float>(x) / cells, static_cast<float>(y + 1) / cells), toScreen(static_cast<float>(x + 1) / cells, static_cast<float>(y) / cells), color);
				}
			}
			for (int r = 0; r < rows; r++) {
				for (int c = 0; c < columns; c++) {
					const bool chosen = r * columns + c == surfacePoint;
					draw->AddCircleFilled(placeOf(c, r), (chosen ? 5.0f : 3.0f) * uiScale, chosen ? SELECTED_COLOR : POINT_COLOR);
				}
			}

			ImGui::SameLine();
			ImGui::BeginGroup();
			// The same surface through another number of points
			auto resize = [&](int newColumns, int newRows) {
				std::vector<float> result;
				if (!shape.surface.empty()) {
					for (int r = 0; r < newRows; r++) {
						for (int c = 0; c < newColumns; c++) {
							result.push_back(SurfaceAt(shape, static_cast<float>(c) / static_cast<float>(newColumns), static_cast<float>(r) / static_cast<float>(newRows - 1)));
						}
					}
					changed = true;
				}
				shape.surface = std::move(result);
				shape.surfaceColumns = newColumns;
				shape.surfaceRows = newRows;
				surfacePoint = -1;
			};
			ImGui::PushItemWidth(90.0f * uiScale);
			float edited = value;
			ImGui::BeginDisabled(surfacePoint < 0);
			if (ImGui::DragFloat("Bulge", &edited, 0.005f, -0.8f, 2.0f, "%.2f") && surfacePoint >= 0) { set(edited); }
			ImGui::EndDisabled();
			int newColumns = columns, newRows = rows;
			if (ImGui::SliderInt("Around", &newColumns, 3, 16)) { resize(std::clamp(newColumns, 3, 16), rows); }
			if (ImGui::SliderInt("Up", &newRows, 2, 32)) { resize(shape.surfaceColumns, std::clamp(newRows, 2, 32)); }
			ImGui::PopItemWidth();
			ImGui::TextDisabled("Presets");
			auto fill = [&](const char* label, auto valueOf) {
				if (ImGui::Button(label)) {
					shape.surface.resize(static_cast<size_t>(shape.surfaceColumns) * static_cast<size_t>(shape.surfaceRows));
					for (size_t i = 0; i < shape.surface.size(); i++) {
						shape.surface[i] = valueOf(static_cast<int>(i) % shape.surfaceColumns, static_cast<int>(i) / shape.surfaceColumns);
					}
					changed = true;
				}
			};
			if (ImGui::Button("Smooth")) {
				changed |= !shape.surface.empty();
				shape.surface.clear();
			}
			ImGui::SameLine();
			fill("Ridges", [](int c, int) { return c % 2 == 0 ? 0.2f : -0.2f; });
			fill("Rings", [](int, int r) { return r % 2 == 0 ? 0.08f : -0.08f; });
			ImGui::SameLine();
			fill("Roots", [&](int c, int r) {
				const float foot = std::pow(std::max(1.0f - 2.0f * static_cast<float>(r) / static_cast<float>(shape.surfaceRows - 1), 0.0f), 2.0f);
				return (c % 2 == 0 ? 1.2f : -0.3f) * foot;
			});
			fill("Random", [](int, int) { return 0.6f * (static_cast<float>(std::rand()) / static_cast<float>(RAND_MAX) - 0.5f); });
			ImGui::EndGroup();
			ImGui::PopID();
			return changed;
		}

		bool TreeEditor::DrawTrunkCurve(Fox::Graphics::Geometry::TreeSettings& shape, float uiScale) {
			auto& points = shape.trunkCurve;
			if (points.size() < 2) {
				points = { glm::vec2(0.0f), glm::vec2(0.0f) };
			}
			bool changed = false;

			OpenSpline<glm::vec2> curve;
			curve.points = points;

			// Two views: front (x offsets) and side (z offsets); height runs up, offsets across (±range metres)
			const float width = 105.0f * uiScale;
			const float height = 220.0f * uiScale;
			float range = 1.0f;
			for (const auto& p : points) {
				range = std::max({ range, std::abs(p.x) * 1.25f, std::abs(p.y) * 1.25f });
			}

			ImDrawList* draw = ImGui::GetWindowDrawList();
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			const int count = static_cast<int>(points.size());

			for (int axis = 0; axis < 2; axis++) {
				if (axis == 1) {
					ImGui::SameLine();
				}
				const ImVec2 corner = ImGui::GetCursorScreenPos();
				ImGui::InvisibleButton(axis == 0 ? "##curveFront" : "##curveSide", ImVec2(width, height));

				const float margin = 10.0f * uiScale;
				auto toScreen = [&](float offset, float t) {
					return ImVec2(corner.x + width * 0.5f + offset / range * (width * 0.5f - margin), corner.y + height - margin - t * (height - 2.0f * margin));
				};

				draw->AddRectFilled(corner, ImVec2(corner.x + width, corner.y + height), BACKGROUND_COLOR);
				draw->AddLine(ImVec2(corner.x + width * 0.5f, corner.y), ImVec2(corner.x + width * 0.5f, corner.y + height), GRID_COLOR);
				draw->AddText(ImVec2(corner.x + 4.0f, corner.y + 2.0f), REFERENCE_COLOR, axis == 0 ? "front (x)" : "side (z)");

				if (ImGui::IsItemActivated()) {
					curvePoint = -1;
					float best = 10.0f * uiScale;
					for (int i = 0; i < count; i++) {
						const float t = static_cast<float>(i) / static_cast<float>(count - 1);
						const ImVec2 p = toScreen(points[i][axis], t);
						const float distance = std::hypot(p.x - mouse.x, p.y - mouse.y);
						if (distance < best) {
							best = distance;
							curvePoint = i;
							curveAxis = axis;
						}
					}
				}
				if (ImGui::IsItemActive() && curvePoint >= 0 && curvePoint < count && curveAxis == axis) {
					const float offset = (mouse.x - (corner.x + width * 0.5f)) / (width * 0.5f - margin) * range;
					const float clamped = glm::clamp(offset, -range, range);
					if (clamped != points[curvePoint][axis]) {
						points[curvePoint][axis] = clamped;
						changed = true;
					}
				}

				const int samples = 64;
				ImVec2 previous = toScreen(curve.Evaluate(0.0f)[axis], 0.0f);
				for (int k = 1; k <= samples; k++) {
					const float t = static_cast<float>(k) / samples;
					const ImVec2 next = toScreen(curve.Evaluate(t)[axis], t);
					draw->AddLine(previous, next, CURVE_COLOR, 2.0f * uiScale);
					previous = next;
				}
				for (int i = 0; i < count; i++) {
					const float t = static_cast<float>(i) / static_cast<float>(count - 1);
					draw->AddCircleFilled(toScreen(points[i][axis], t), 5.0f * uiScale, i == curvePoint && curveAxis == axis ? SELECTED_COLOR : POINT_COLOR);
				}
			}

			ImGui::SameLine();
			ImGui::BeginGroup();
			if (ImGui::Button("More points") && count < 16) {
				points = Resampled(points, count + 1);
				changed = true;
			}
			ImGui::BeginDisabled(count <= 2);
			if (ImGui::Button("Fewer points") && count > 2) {
				points = Resampled(points, count - 1);
				curvePoint = -1;
				changed = true;
			}
			ImGui::EndDisabled();
			if (ImGui::Button("Straight")) {
				for (auto& p : points) p = glm::vec2(0.0f);
				changed = true;
			}
			if (ImGui::Button("Lean")) {
				for (int i = 0; i < count; i++) {
					const float t = static_cast<float>(i) / static_cast<float>(count - 1);
					points[i] = glm::vec2(1.2f * t * t, 0.0f);
				}
				changed = true;
			}
			if (ImGui::Button("S-curve")) {
				for (int i = 0; i < count; i++) {
					const float t = static_cast<float>(i) / static_cast<float>(count - 1);
					points[i] = glm::vec2(0.5f * std::sin(t * glm::two_pi<float>()), 0.25f * std::sin(t * glm::pi<float>()));
				}
				changed = true;
			}
			ImGui::TextDisabled("±%.1f m", range);
			ImGui::EndGroup();

			return changed;
		}

		bool TreeEditor::TextureCombo(const char* label, std::string& file) {
			if (!imagesListed) {
				images = Fox::Scene::TextureLibrary::ListImages("Textures");
				imagesListed = true;
			}

			bool changed = false;
			const char* preview = file.empty() ? "(none)" : file.c_str();
			if (ImGui::BeginCombo(label, preview, ImGuiComboFlags_HeightLarge)) {
				if (ImGui::Selectable("(none)", file.empty())) {
					file.clear();
					changed = true;
				}
				for (const std::string& image : images) {
					if (ImGui::Selectable(image.c_str(), image == file)) {
						file = image;
						changed = true;
					}
				}
				ImGui::EndCombo();
			}
			return changed;
		}

		bool TreeEditor::DrawTextures(const char* id, Scene::SurfaceTextures& textures, bool& geometryChanged) {
			ImGui::PushID(id);
			bool changed = false;
			changed |= TextureCombo("Colour", textures.albedo);
			changed |= TextureCombo("Normal", textures.normal);
			changed |= TextureCombo("Roughness", textures.roughness);
			changed |= TextureCombo("Metallic", textures.metallic);
			changed |= TextureCombo("Occlusion", textures.occlusion);

			// These also shape the geometry: relief, card proportions and the tangent frame
			bool geometry = false;
			geometry |= TextureCombo("Displacement", textures.displacement);
			geometry |= ImGui::Checkbox("Normal map green up (OpenGL)", &textures.normalGreenUp);
			geometry |= ImGui::Checkbox("Invert displacement", &textures.invertDisplacement);
			if (ImGui::SmallButton("Rescan Textures folder")) {
				imagesListed = false;
			}
			ImGui::PopID();

			// The leaf colour's alpha and size shape the cards too
			if (changed && std::string(id) == "leaf") {
				geometry = true;
			}
			geometryChanged |= geometry;
			return changed || geometry;
		}

		void TreeEditor::Applied(Scene& scene, TransformGizmo& gizmo, bool succeeded, const std::string& error, float seconds) {
			if (!succeeded) {
				status = error;
				statusIsError = true;
				return;
			}

			char text[128];
			std::snprintf(text, sizeof(text), "%zu trees rebuilt in %.0f ms", scene.GetTreeEntities().size(), seconds * 1000.0f);
			status = text;
			statusIsError = false;
			(void)gizmo; // Selections are entities: they survive the rebuild
		}
	}
}
