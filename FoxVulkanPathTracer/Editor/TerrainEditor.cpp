#include "FoxRenderer.h"

#include <filesystem>

namespace Fox {

	namespace Editor {

		namespace {
			const char* MODE_NAMES[] = { "Raise", "Lower", "Smooth", "Flatten", "Paint" };
			const char* MAP_NAMES[] = { "normal.png", "roughness.png", "metallic.png", "ao.png", "displacement.png" };
			const int RESOLUTIONS[] = { 129, 257, 513, 1025, 2049, 4097 };
			const int BLEND_RESOLUTIONS[] = { 256, 512, 1024, 2048 };

			// Folders holding a set of ground textures (an albedo.png), with forward slashes
			std::vector<std::string> ListTextureFolders(const std::string& root) {
				std::vector<std::string> result;
				for (const std::string& file : Fox::Core::Project::ListFiles(root, true)) { // The project's and the engine's
					if (std::filesystem::path(file).filename() == "albedo.png") {
						result.push_back(std::filesystem::path(file).parent_path().generic_string());
					}
				}
				std::sort(result.begin(), result.end());
				return result;
			}

			bool FileCombo(const char* label, std::string& value, const std::vector<std::string>& files) {
				bool changed = false;
				if (ImGui::BeginCombo(label, value.empty() ? "(none)" : value.c_str())) {
					if (ImGui::Selectable("(none)", value.empty())) {
						value.clear();
						changed = true;
					}
					for (const std::string& file : files) {
						if (ImGui::Selectable(file.c_str(), file == value)) {
							value = file;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				return changed;
			}

			int IndexOf(const int* values, int count, int value) {
				for (int i = 0; i < count; i++) {
					if (values[i] == value) return i;
				}
				return count - 1;
			}
		}

		bool TerrainEditor::PointUnderMouse(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse, glm::vec3& point) const {
			if (!scene.IsTerrainPlaced()) {
				return false;
			}
			glm::vec3 origin, direction;
			TransformGizmo::MouseRay(view, mouse, origin, direction);
			return scene.GetTerrain().Raycast(origin, direction, point);
		}

		bool TerrainEditor::MouseDown(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse) {
			if (pickingPatch && scene.IsTerrainPlaced()) {
				// Selecting a patch: the click is the pick (off the terrain: none)
				glm::vec3 point;
				Fox::Scene::Terrain& terrain = scene.GetTerrain();
				terrain.selectedPatch = PointUnderMouse(scene, view, mouse, point)
					? terrain.MeshPatchAt(point.x - terrain.settings.position.x, point.z - terrain.settings.position.z) : -1;
				pickingPatch = false;
				return true;
			}
			if (!brushActive) {
				return false;
			}
			glm::vec3 point;
			if (!PointUnderMouse(scene, view, mouse, point)) {
				return false; // Off the terrain: the click selects as usual
			}
			scene.GetTerrain().BeginStroke(point);
			stroking = true;
			hoverPoint = point;
			hovering = true;
			return true;
		}

		void TerrainEditor::Update(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse, float deltaTime, bool invert) {
			hovering = (brushActive || pickingPatch) && PointUnderMouse(scene, view, mouse, hoverPoint);
			hoverPatch = -1;
			if (pickingPatch && hovering) {
				const auto& terrain = scene.GetTerrain();
				hoverPatch = terrain.MeshPatchAt(hoverPoint.x - terrain.settings.position.x, hoverPoint.z - terrain.settings.position.z);
			}

			if (stroking && hovering) {
				Fox::Scene::TerrainBrush applied = brush;
				if (invert && brush.mode == Fox::Scene::TerrainBrushMode::Raise) applied.mode = Fox::Scene::TerrainBrushMode::Lower;
				else if (invert && brush.mode == Fox::Scene::TerrainBrushMode::Lower) applied.mode = Fox::Scene::TerrainBrushMode::Raise;
				// The painted layer's height map, when it is baked into the ground
				std::shared_ptr<const Fox::Scene::GrayImage> bake;
				if (applied.mode == Fox::Scene::TerrainBrushMode::Paint && applied.bakeDisplacement) {
					bake = scene.GetTerrainLayerHeight(applied.layer);
				}
				// Long frames (a scene rebuild) would make one huge dab
				scene.GetTerrain().ApplyBrush(applied, hoverPoint, std::min(deltaTime, 0.1f), bake.get());
			}
			if (strokeEnded) {
				scene.GetTerrain().EndStroke(); // It can be undone now
			}

			scene.ApplyTerrainEdits(strokeEnded);
			strokeEnded = false;
		}

		bool TerrainEditor::Undo(Scene& scene) {
			if (stroking || !scene.IsTerrainPlaced() || !scene.GetTerrain().Undo()) {
				return false;
			}
			// The heights and paint as they were; the acceleration structure built anew, as after a stroke
			scene.ApplyTerrainEdits(true);
			return true;
		}

		void TerrainEditor::DrawPatches(Scene& scene, const TransformGizmo::View& view, float uiScale) const {
			const Fox::Scene::Terrain& terrain = scene.GetTerrain();
			ImDrawList* draw = ImGui::GetBackgroundDrawList();
			// Its border lying on the ground, a point every grid cell (at most 128 a side), split where it leaves the view
			auto outline = [&](int patch, ImU32 color, float thickness) {
				if (patch < 0 || patch >= terrain.MeshPatchCount()) return;
				int c0, r0, c1, r1;
				terrain.MeshPatchRange(patch, c0, r0, c1, r1);
				const float half = terrain.settings.size * 0.5f, s = terrain.Spacing();
				const glm::vec2 corners[5] = { { c0, r0 }, { c1, r0 }, { c1, r1 }, { c0, r1 }, { c0, r0 } };
				std::vector<ImVec2> points;
				auto flush = [&] {
					if (points.size() > 1) draw->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_None, thickness);
					points.clear();
				};
				for (int edge = 0; edge < 4; edge++) {
					const glm::vec2 a = corners[edge], b = corners[edge + 1];
					const int steps = std::clamp(static_cast<int>(glm::length(b - a)), 1, 128);
					for (int k = 0; k <= steps; k++) {
						const glm::vec2 g = glm::mix(a, b, static_cast<float>(k) / steps);
						glm::vec3 p(terrain.settings.position.x - half + g.x * s, 0.0f, terrain.settings.position.z - half + g.y * s);
						if (!terrain.HeightAt(p.x, p.z, p.y)) continue;
						p.y += 0.05f;
						glm::vec2 pixel;
						if (TransformGizmo::Project(view, p, pixel)) points.push_back(ImVec2(pixel.x, pixel.y));
						else flush();
					}
				}
				flush();
			};
			if (pickingPatch && hoverPatch != terrain.selectedPatch) {
				outline(hoverPatch, IM_COL32(255, 255, 255, 170), 1.5f * uiScale);
			}
			if (terrain.SelectionValid()) {
				outline(terrain.selectedPatch, IM_COL32(80, 230, 255, 240), 3.0f * uiScale);
			}
		}

		void TerrainEditor::DrawBrush(Scene& scene, const TransformGizmo::View& view, float uiScale) const {
			if (!brushActive || !hovering) {
				return;
			}
			const Fox::Scene::Terrain& terrain = scene.GetTerrain();
			ImDrawList* draw = ImGui::GetBackgroundDrawList();

			// The rim and the edge of the hard core, lying on the ground
			auto ring = [&](float radius, ImU32 color, float thickness) {
				const int segments = 64;
				ImVec2 points[segments];
				int count = 0;
				for (int i = 0; i < segments; i++) {
					const float angle = glm::two_pi<float>() * i / segments;
					glm::vec3 p = hoverPoint + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * radius;
					float y;
					if (terrain.HeightAt(p.x, p.z, y)) {
						p.y = y + 0.05f;
					}
					glm::vec2 pixel;
					if (!TransformGizmo::Project(view, p, pixel)) {
						return;
					}
					points[count++] = ImVec2(pixel.x, pixel.y);
				}
				draw->AddPolyline(points, count, color, ImDrawFlags_Closed, thickness);
			};
			const bool paint = brush.mode == Fox::Scene::TerrainBrushMode::Paint;
			const ImU32 color = paint ? IM_COL32(120, 220, 255, 230) : IM_COL32(255, 210, 90, 230);
			ring(brush.radius, color, 2.0f * uiScale);
			if (brush.hardness > 0.05f) {
				ring(brush.radius * brush.hardness, (color & 0x00FFFFFF) | 0x80000000, 1.0f * uiScale);
			}
			glm::vec2 center;
			if (TransformGizmo::Project(view, hoverPoint, center)) {
				draw->AddCircleFilled(ImVec2(center.x, center.y), 3.0f * uiScale, color);
			}
		}

		bool TerrainEditor::DrawLayer(Fox::Scene::TerrainLayer& layer, int index) {
			bool changed = false;
			ImGui::PushID(index);
			char header[96];
			std::snprintf(header, sizeof(header), "Layer %d: %s###layer", index + 1, layer.name.c_str());
			if (ImGui::TreeNode(header)) {
				char name[64];
				std::snprintf(name, sizeof(name), "%s", layer.name.c_str());
				if (ImGui::InputText("Name", name, sizeof(name))) {
					layer.name = name;
				}

				// A whole set of textures at once
				if (ImGui::BeginCombo("Texture set", "(choose a folder)")) {
					for (const std::string& folder : folders) {
						if (ImGui::Selectable(folder.c_str())) {
							Fox::Scene::TerrainLayer loaded = Fox::Scene::TerrainLayer::FromFolder(folder);
							loaded.tiling = layer.tiling;
							loaded.tint = layer.tint;
							loaded.roughnessScale = layer.roughnessScale;
							loaded.normalStrength = layer.normalStrength;
							loaded.emissiveStrength = layer.emissiveStrength;
							layer = loaded;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Folders with an albedo.png, and those of normal.png, roughness.png, metallic.png, ao.png and\n"
					"displacement.png and emissive.png they have (a missing one reads as flat: no bumps, roughness 1, not metallic,\n"
					"no glow)");

				changed |= ImGui::SliderFloat("Tiling", &layer.tiling, 0.25f, 30.0f, "%.2f m per repeat", ImGuiSliderFlags_Logarithmic);
				changed |= ImGui::ColorEdit3("Tint", &layer.tint.x);
				changed |= ImGui::SliderFloat("Roughness", &layer.roughnessScale, 0.0f, 2.0f, "x %.2f");
				changed |= ImGui::SliderFloat("Normal strength", &layer.normalStrength, 0.0f, 3.0f, "%.2f");
				if (!layer.emissive.empty()) {
					changed |= ImGui::SliderFloat("Glow", &layer.emissiveStrength, 0.0f, 50.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
					ImGui::SetItemTooltip("Light given off: the emissive map's colour times this. Where the layer is painted the\n"
						"ground glows and lights its surroundings (updated when a stroke ends)");
				}

				// The maps it goes without (they read as neutral)
				std::string missing;
				const std::string* files[] = { &layer.normal, &layer.roughness, &layer.metallic, &layer.occlusion, &layer.height };
				for (int i = 0; i < IM_ARRAYSIZE(files); i++) {
					if (files[i]->empty()) {
						missing += (missing.empty() ? "" : ", ") + std::string(MAP_NAMES[i]);
					}
				}
				if (!missing.empty()) {
					ImGui::TextDisabled("No %s (neutral)", missing.c_str());
				}

				if (ImGui::TreeNode("Files")) {
					changed |= FileCombo("Albedo", layer.albedo, images);
					changed |= FileCombo("Normal", layer.normal, images);
					changed |= ImGui::Checkbox("OpenGL normal map (green up)", &layer.normalGreenUp);
					changed |= FileCombo("Roughness##file", layer.roughness, images);
					changed |= FileCombo("Metallic", layer.metallic, images);
					changed |= FileCombo("Ambient occlusion", layer.occlusion, images);
					changed |= FileCombo("Height", layer.height, images);
					ImGui::SetItemTooltip("Decides which layer shows where layers mix (higher wins)");
					changed |= FileCombo("Emissive", layer.emissive, images);
					ImGui::SetItemTooltip("Glowing ground (lava): its colour times Glow is the light given off");
					ImGui::TreePop();
				}
				ImGui::TreePop();
			}
			ImGui::PopID();
			return changed;
		}

		void TerrainEditor::Draw(Scene& scene, const TransformGizmo::View& view, glm::vec2 mouse, bool overUserInterface, bool* open, float uiScale) {
			if (!listed) {
				images = Fox::Scene::TextureLibrary::ListImages("Textures");
				folders = ListTextureFolders("Textures");
				listed = true;
			}

			if (!ImGui::Begin("Terrain", open)) {
				ImGui::End();
				return;
			}

			auto& environment = scene.GetEnvironment();
			if (ImGui::Checkbox("Terrain instead of the ground plane", &environment.terrain)) {
				scene.MarkStructureChanged();
				if (!environment.terrain) {
					brushActive = false;
				}
			}
			if (!environment.terrain) {
				ImGui::TextDisabled("The terrain starts flat at the ground height, all grass.");
				ImGui::End();
				return;
			}
			if (!scene.IsTerrainPlaced()) {
				ImGui::TextDisabled("Building...");
				ImGui::End();
				return;
			}

			Fox::Scene::Terrain& terrain = scene.GetTerrain();
			if (ImGui::Checkbox("Wireframe", &terrain.settings.wireframe)) {
				terrain.edits++;
			}
			ImGui::SetItemTooltip("The terrain's triangles' edges drawn over it, detail patches included (colour: Environment > Image)");

			// --- Brush ---
			ImGui::SeparatorText("Brush");
			ImGui::Checkbox("Brush on (B)", &brushActive);
			ImGui::SetItemTooltip("Left mouse on the terrain sculpts or paints; elsewhere clicks select objects as usual");
			int mode = static_cast<int>(brush.mode);
			for (int i = 0; i < IM_ARRAYSIZE(MODE_NAMES); i++) {
				if (i > 0) ImGui::SameLine();
				if (ImGui::RadioButton(MODE_NAMES[i], mode == i)) {
					brush.mode = static_cast<Fox::Scene::TerrainBrushMode>(i);
					brushActive = true;
				}
			}
			if (brush.mode == Fox::Scene::TerrainBrushMode::Paint) {
				// One button per layer, wrapping onto more rows as needed
				brush.layer = std::clamp(brush.layer, 0, terrain.settings.LayerCount() - 1);
				const ImGuiStyle& style = ImGui::GetStyle();
				const float right = ImGui::GetWindowPos().x + ImGui::GetWindowContentRegionMax().x;
				for (int i = 0; i < terrain.settings.LayerCount(); i++) {
					const char* label = terrain.settings.layers[i].name.empty() ? "Layer" : terrain.settings.layers[i].name.c_str();
					if (i > 0) {
						const float width = ImGui::CalcTextSize(label).x + style.FramePadding.x * 2.0f;
						const float lastRight = ImGui::GetItemRectMax().x;
						if (lastRight + style.ItemSpacing.x + width <= right) ImGui::SameLine();
					}
					ImGui::PushID(i);
					const bool chosen = brush.layer == i;
					if (chosen) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
					if (ImGui::Button(label)) {
						brush.layer = i;
					}
					if (chosen) ImGui::PopStyleColor();
					ImGui::PopID();
				}
			}
			ImGui::SliderFloat("Radius", &brush.radius, 0.25f, 100.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
			const bool heightMode = brush.mode == Fox::Scene::TerrainBrushMode::Raise || brush.mode == Fox::Scene::TerrainBrushMode::Lower;
			ImGui::SliderFloat("Strength", &brush.strength, 0.05f, 20.0f, heightMode ? "%.2f m/s" : "%.2f", ImGuiSliderFlags_Logarithmic);
			ImGui::SliderFloat("Hardness", &brush.hardness, 0.0f, 0.95f, "%.2f");
			ImGui::SetItemTooltip("0: the effect fades from the center; higher: full strength further out, then a short soft edge");
			if (brush.mode == Fox::Scene::TerrainBrushMode::Paint) {
				ImGui::Checkbox("Bake displacement", &brush.bakeDisplacement);
				ImGui::SetItemTooltip("While painting, the layer's height map (its displacement.png) shapes the ground too: white up,\n"
					"black down, mid grey unchanged. Where the layer already was, nothing more is added.\n"
					"Relief smaller than the spacing of the heights (Size section) cannot show: a finer grid holds more.");
				if (brush.bakeDisplacement) {
					ImGui::SliderFloat("Bake depth", &brush.bakeDepth, 0.01f, 3.0f, "%.2f m", ImGuiSliderFlags_Logarithmic);
					ImGui::SetItemTooltip("Meters from black to white in the height map");
					// Where the relief goes: detail patches finer than the height grid, or the grid itself
					const int factors[] = { 1, 4, 8, 16 };
					int factorIndex = 0;
					for (int i = 0; i < IM_ARRAYSIZE(factors); i++) {
						if (factors[i] == terrain.settings.detailFactor) factorIndex = i;
					}
					char labels[4][64];
					const char* items[4];
					for (int i = 0; i < IM_ARRAYSIZE(factors); i++) {
						if (factors[i] == 1) std::snprintf(labels[i], sizeof(labels[i]), "Height grid (%.2f m)", terrain.Spacing());
						else std::snprintf(labels[i], sizeof(labels[i]), "Detail x%d (%.1f cm)", factors[i], terrain.Spacing() / factors[i] * 100.0f);
						items[i] = labels[i];
					}
					if (ImGui::Combo("Bake detail", &factorIndex, items, IM_ARRAYSIZE(items)) && factors[factorIndex] != terrain.settings.detailFactor) {
						terrain.SetDetailFactor(factors[factorIndex]);
						scene.MarkStructureChanged(); // Other patch surfaces
					}
					ImGui::SetItemTooltip("Relief finer than the height grid goes into detail patches (%d x %d grid cells each, only where\n"
						"something is baked). Finer shows smaller rocks and cracks and takes more memory: x8 about 5 MB a patch,\n"
						"x16 about 20 MB. Changing it drops the baked detail.", Fox::Scene::TERRAIN_DETAIL_CHUNK_CELLS, Fox::Scene::TERRAIN_DETAIL_CHUNK_CELLS);
					if (terrain.HasDetail()) {
						ImGui::TextDisabled("%d detail patches (%.0f m each), %d surfaces", static_cast<int>(terrain.GetDetailPatches().size()),
							terrain.Spacing() * Fox::Scene::TERRAIN_DETAIL_CHUNK_CELLS, scene.GetTerrainDetailSurfaceCount());
					}
					const int layer = std::clamp(brush.layer, 0, terrain.settings.LayerCount() - 1);
					if (terrain.settings.layers[layer].height.empty()) {
						ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "This layer has no height map: nothing to bake");
					}
				}
			}
			// Baked relief (any layer, any mode): how much of it shows
			if (terrain.HasDetail() && !terrain.GetDetailPatches().empty()) {
				float strength = terrain.settings.detailStrength;
				if (ImGui::SliderFloat("Displacement strength", &strength, 0.0f, 3.0f, "%.2f")) {
					terrain.SetDetailStrength(strength); // The patches reshaped as it moves
				}
				if (ImGui::IsItemDeactivatedAfterEdit()) {
					strokeEnded = true; // Their acceleration structures built anew once it is let go
				}
				ImGui::SetItemTooltip("How much of the baked relief shows: 0 flat, 1 as baked, 2 twice as deep. The baked\n"
					"relief is kept, so it can be turned back any time. Bake depth sets how much new strokes add.");
			}
			ImGui::TextDisabled("Ctrl: lower / raise instead. [ ]: radius");
			ImGui::BeginDisabled(!terrain.CanUndo() || stroking);
			char undoLabel[48];
			std::snprintf(undoLabel, sizeof(undoLabel), "Undo stroke (%d)", terrain.UndoCount());
			if (ImGui::Button(undoLabel)) {
				Undo(scene);
			}
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("Ctrl+Z while the brush is on. Sculpting, painting and baking, the last stroke first (up to %d)",
				Fox::Scene::Terrain::UNDO_STROKES);

			// --- Layers ---
			ImGui::SeparatorText("Layers");
			bool layersChanged = false;
			for (int i = 0; i < terrain.settings.LayerCount(); i++) {
				layersChanged |= DrawLayer(terrain.settings.layers[i], i);
			}
			layersChanged |= ImGui::SliderFloat("Blend softness", &terrain.settings.blendSoftness, 0.01f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("Where layers mix, the higher of their height maps shows: small values give crisp edges along the shapes");
			if (layersChanged) {
				scene.ApplyTerrainLayers();
			}
			if (ImGui::SmallButton("Rescan textures")) {
				listed = false;
				// Ground types added to the terrain folder since: new layers (the terrain is rebuilt for them)
				if (terrain.settings.AddMissingLayers()) {
					terrain.UpdateLayerCount();
					scene.MarkStructureChanged();
				}
			}
			ImGui::SetItemTooltip("Every folder of %s with an albedo.png is a layer", Fox::Scene::TERRAIN_TEXTURE_FOLDER);
			// Any folder of textures (under Textures) as one more ground type
			ImGui::SameLine();
			ImGui::BeginDisabled(terrain.settings.LayerCount() >= Fox::Scene::TERRAIN_MAX_LAYERS);
			ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x);
			if (ImGui::BeginCombo("##addlayer", "Add layer...")) {
				for (const std::string& folder : folders) {
					if (ImGui::Selectable(folder.c_str())) {
						terrain.settings.layers.push_back(Fox::Scene::TerrainLayer::NamedFromFolder(folder));
						terrain.UpdateLayerCount();
						brush.layer = terrain.settings.LayerCount() - 1;
						scene.MarkStructureChanged();
					}
				}
				ImGui::EndCombo();
			}
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("A folder with an albedo.png (the other maps it has are used), painted nowhere yet; up to %d layers",
				Fox::Scene::TERRAIN_MAX_LAYERS);

			// --- Grid ---
			ImGui::SeparatorText("Size");
			if (ImGui::IsWindowAppearing()) {
				size = terrain.settings.size;
				resolution = terrain.settings.resolution;
				blendResolution = terrain.settings.blendResolution;
			}
			ImGui::DragFloat("Size", &size, 1.0f, 10.0f, 4000.0f, "%.0f m");
			int resolutionIndex = IndexOf(RESOLUTIONS, IM_ARRAYSIZE(RESOLUTIONS), resolution);
			if (ImGui::Combo("Heights", &resolutionIndex, "129 x 129\0" "257 x 257\0" "513 x 513\0" "1025 x 1025\0" "2049 x 2049\0" "4097 x 4097\0")) {
				resolution = RESOLUTIONS[resolutionIndex];
			}
			int blendIndex = IndexOf(BLEND_RESOLUTIONS, IM_ARRAYSIZE(BLEND_RESOLUTIONS), blendResolution);
			if (ImGui::Combo("Blend map", &blendIndex, "256 x 256\0" "512 x 512\0" "1024 x 1024\0" "2048 x 2048\0")) {
				blendResolution = BLEND_RESOLUTIONS[blendIndex];
			}
			ImGui::TextDisabled("%.2f m between heights, %.2f m per blend texel", size / (resolution - 1), size / blendResolution);
			const bool sizeChanged = size != terrain.settings.size || resolution != terrain.settings.resolution
				|| blendResolution != terrain.settings.blendResolution;
			// A grid too big for the GPU's free memory is refused: its build would run out and lose the GPU
			std::string tooBig;
			const bool fits = resolution <= terrain.settings.resolution || scene.TerrainResolutionFits(resolution, tooBig);
			ImGui::BeginDisabled(!sizeChanged || !fits);
			if (ImGui::Button("Apply size")) {
				terrain.settings.size = size;
				terrain.Resize(resolution, blendResolution);
				scene.MarkStructureChanged();
			}
			ImGui::EndDisabled();
			ImGui::SameLine();
			if (ImGui::Button("Reset flat")) {
				Fox::Scene::TerrainSettings settings = terrain.settings;
				terrain.Create(settings);
				scene.MarkStructureChanged();
			}
			ImGui::SetItemTooltip("Flat at its base height, the first layer everywhere");
			// Subdividing: a finer grid that keeps the shape (Apply size resamples it bilinearly instead)
			{
				const int n = terrain.settings.resolution, finer = 2 * n - 1;
				char label[64];
				std::snprintf(label, sizeof(label), "Subdivide (%d -> %d)", n, finer);
				ImGui::SameLine();
				std::string finerTooBig;
				const bool finerFits = finer <= Fox::Scene::Terrain::MAX_RESOLUTION && scene.TerrainResolutionFits(finer, finerTooBig);
				if (tooBig.empty()) tooBig = finerTooBig;
				ImGui::BeginDisabled(!finerFits || stroking);
				if (ImGui::Button(label)) {
					std::string error;
					if (terrain.Subdivide(error)) {
						resolution = terrain.settings.resolution;
						scene.MarkStructureChanged();
					}
				}
				ImGui::EndDisabled();
				ImGui::SetItemTooltip("Twice the heights along each side, half the spacing (%.2f m -> %.2f m): finer sculpting and\n"
					"baking. The new heights in between follow the curves of the ground, baked detail stays as it is.\n"
					"Mesh patches keep their size in meters. Strokes made before cannot be undone after it.\n"
					"Each step has four times the triangles: 1025 x 1025 is 2 M, 2049 x 2049 8 M, 4097 x 4097 34 M.",
					terrain.Spacing(), terrain.Spacing() * 0.5f);
			}
			if (!tooBig.empty()) {
				ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "Too big for this GPU: %s", tooBig.c_str());
			}

			// --- Mesh patches (grid culling) ---
			ImGui::SeparatorText("Patches");
			{
				const int cells = terrain.settings.resolution - 1;
				// Patch sizes in grid cells, multiples of the detail patches' so their seams meet
				const int sizes[] = { 32, 64, 128, 256, 512 };
				char labels[IM_ARRAYSIZE(sizes)][48];
				const char* items[IM_ARRAYSIZE(sizes)];
				int count = 0;
				for (int size : sizes) {
					if (size >= cells) break;
					const int side = (cells + size - 1) / size;
					std::snprintf(labels[count], sizeof(labels[count]), "%.0f m (%d x %d)", terrain.Spacing() * size, side, side);
					items[count] = labels[count];
					count++;
				}
				if (count == 0) {
					ImGui::TextDisabled("Too few heights to split");
				}
				else {
					patchSizeIndex = std::clamp(patchSizeIndex, 0, count - 1);
					const bool split = terrain.MeshPatchesPerSide() > 1;
					if (split) {
						for (int i = 0; i < count; i++) {
							if (sizes[i] == terrain.settings.meshPatchCells) patchSizeIndex = i;
						}
					}
					ImGui::Combo("Patch size", &patchSizeIndex, items, count);
					ImGui::SetItemTooltip("Smaller patches cull more closely, more of them cost a little more to manage");
					const bool changed = !split || sizes[patchSizeIndex] != terrain.settings.meshPatchCells;
					ImGui::BeginDisabled(!changed || stroking);
					if (ImGui::Button(split ? "Split again" : "Split into patches")) {
						terrain.SetMeshPatchCells(sizes[patchSizeIndex]);
						if (!scene.GetEnvironment().cullingGrid.enabled) {
							scene.FitCullingGridToTerrain(); // What splitting is for
						}
						scene.MarkStructureChanged();
					}
					ImGui::EndDisabled();
					ImGui::SetItemTooltip("The terrain's mesh in square patches, each its own object, so the culling grid\n"
						"(Environment > Culling grid) leaves out those out of view. Best once the terrain is ready:\n"
						"sculpting and painting still work on patches. Turns the culling grid on, fitted to them, if it is off.");
					ImGui::SameLine();
					ImGui::BeginDisabled(!split || stroking);
					if (ImGui::Button("One mesh")) {
						terrain.SetMeshPatchCells(0);
						scene.MarkStructureChanged();
					}
					ImGui::EndDisabled();
					ImGui::SetItemTooltip("The patches joined into one mesh again (the culling grid is left as it is)");
					const auto& grid = scene.GetEnvironment().cullingGrid;
					if (split) {
						ImGui::TextDisabled("%d patches, culling grid %s", scene.GetTerrainMeshPatchCount(), grid.enabled ? "on" : "off");
						ImGui::SameLine();
						if (ImGui::SmallButton("Fit culling grid")) {
							scene.FitCullingGridToTerrain();
						}
						ImGui::SetItemTooltip("The culling grid's cells on the patches (and a ring round them), turned on.\n"
							"Its view distance and margin: Environment > Culling grid.");
					}
				}

				// --- One patch at a time: select it, give it a finer grid, match the edges afterwards ---
				if (terrain.MeshPatchesPerSide() > 1) {
					if (!terrain.SelectionValid()) terrain.selectedPatch = -1;
					ImGui::BeginDisabled(stroking);
					if (ImGui::Button(pickingPatch ? "Click a patch on the terrain..." : "Select patch")) {
						pickingPatch = !pickingPatch;
					}
					ImGui::SetItemTooltip("The next click on the terrain selects the patch under it (outlined in cyan); the\n"
						"brushes then sculpt and paint only it. A click off the terrain selects none.");
					ImGui::SameLine();
					ImGui::BeginDisabled(!terrain.SelectionValid());
					if (ImGui::Button("Deselect")) {
						terrain.selectedPatch = -1;
					}
					ImGui::EndDisabled();
					ImGui::EndDisabled();

					if (terrain.SelectionValid()) {
						const int patch = terrain.selectedPatch, side = terrain.MeshPatchesPerSide();
						const int factor = terrain.FactorOf(patch);
						int c0, r0, c1, r1;
						terrain.MeshPatchRange(patch, c0, r0, c1, r1);
						ImGui::Text("Patch %d (column %d, row %d): %d x %d cells", patch, patch % side, patch / side, (c1 - c0) * factor, (r1 - r0) * factor);
						ImGui::TextDisabled("%.3f m between heights, %lld triangles", terrain.Spacing() / factor,
							static_cast<long long>(terrain.PatchTriangles(patch, factor)));

						const int factors[] = { 1, 2, 4, 8, 16 };
						const char* factorLabels[] = { "x1 (the main grid)", "x2", "x4", "x8", "x16" };
						for (int i = 0; i < IM_ARRAYSIZE(factors); i++) {
							if (factors[i] == factor && refineIndex == -1) refineIndex = i;
						}
						refineIndex = std::clamp(refineIndex, 0, IM_ARRAYSIZE(factors) - 1);
						ImGui::Combo("Refine", &refineIndex, factorLabels, IM_ARRAYSIZE(factors));
						ImGui::SetItemTooltip("This patch's own grid, so many times finer than the rest: smaller triangles for\n"
							"finer sculpting and baked relief. x1 puts it back into the main grid (finer shapes are lost).");
						const int wanted = factors[refineIndex];
						std::string why;
						bool fits = true;
						if (wanted > factor) {
							fits = scene.TerrainTrianglesFit(terrain.PatchTriangles(patch, wanted) - terrain.PatchTriangles(patch, factor), "Refining it", why);
						}
						ImGui::SameLine();
						ImGui::BeginDisabled(wanted == factor || !fits || stroking);
						if (ImGui::Button("Apply##refine")) {
							std::string error;
							if (terrain.RefinePatch(patch, wanted, error)) {
								scene.MarkStructureChanged();
							}
							else {
								patchError = error;
							}
						}
						ImGui::EndDisabled();
						ImGui::SetItemTooltip("Its heights are the ground as it is now, more of them. Clears the undo.");
						if (!fits) {
							ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "Too big for this GPU: %s", why.c_str());
						}
					}
					if (!patchError.empty()) {
						ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.2f, 1.0f), "%s", patchError.c_str());
					}
					if (!terrain.GetFinePatches().empty()) {
						ImGui::TextDisabled("%d refined patches, %lld triangles in all", static_cast<int>(terrain.GetFinePatches().size()),
							static_cast<long long>(terrain.TriangleCount()));
					}
					ImGui::BeginDisabled(stroking);
					if (ImGui::Button("Match edges (-x to +x, -z to +z)")) {
						terrain.MatchPatchEdges();
						scene.ApplyTerrainEdits(true);
						patchError.clear();
					}
					ImGui::EndDisabled();
					ImGui::SetItemTooltip("Neighbouring patches made to meet where they were sculpted apart: sweeping from -x\n"
						"to +x and from -z to +z, each patch's edge takes the heights of the one before it (at the\n"
						"coarser of the two spacings; the finer side follows in straight lines). Not undoable.");
				}
				else {
					pickingPatch = false;
				}
			}

			glm::vec3 position = terrain.settings.position;
			ImGui::DragFloat3("Center", &position.x, 0.05f, 0.0f, 0.0f, "%.2f");
			if (ImGui::IsItemEdited()) {
				terrain.settings.position = position;
			}
			if (ImGui::IsItemDeactivatedAfterEdit()) {
				scene.MarkStructureChanged();
			}

			ImGui::End();

			DrawPatches(scene, view, uiScale);
			if (!overUserInterface) {
				DrawBrush(scene, view, uiScale);
			}
		}
	}
}
