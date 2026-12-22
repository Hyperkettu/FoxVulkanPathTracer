#include "FoxRenderer.h"

#include <filesystem>

namespace Fox {

	namespace Editor {

		const char* const SceneEditor::SPHERE_PRESETS[SceneEditor::SPHERE_PRESET_COUNT] = { "Glass", "Frosted glass", "Chrome", "Gold", "White plastic", "Lamp (glowing)", "Mirror" };

		std::vector<std::string> SceneEditor::ListModels(const std::string& folder) {
			std::vector<std::string> files;
			for (const std::string& file : Fox::Core::Project::ListFiles(folder, true)) { // The project's and the engine's
				std::string extension = std::filesystem::path(file).extension().string();
				std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (extension == ".glb" || extension == ".gltf") {
					files.push_back(file);
				}
			}
			std::sort(files.begin(), files.end());
			return files;
		}

		Fox::ECS::Entity SceneEditor::AddShapeOnGround(Scene& scene, Fox::Scene::MeshComponent::Type type, const glm::vec3& position) {
			Fox::Scene::MeshComponent probe;
			probe.type = type;
			Scene::SetShapeDefaults(probe);
			// Its bottom on the ground (a plane a little above it, so the two do not flicker)
			const float lift = type == Fox::Scene::MeshComponent::Type::Plane ? 0.01f : Fox::Scene::ShapeHalfExtents(probe).y;
			return scene.AddShapeObject(type, position + glm::vec3(0.0f, lift, 0.0f), probe.material);
		}

		Fox::Scene::SurfaceMaterial SceneEditor::SpherePreset(int preset) {
			Scene::SurfaceMaterial material;
			switch (preset) {
			case 0: // Clear glass with the faint green of thick window glass
				material.color = glm::vec3(1.0f);
				material.roughness = 0.0f;
				material.transmission = 1.0f;
				material.ior = 1.5f;
				material.attenuationColor = glm::vec3(0.80f, 0.94f, 0.90f);
				material.attenuationDistance = 2.0f;
				break;
			case 1:
				material.color = glm::vec3(1.0f);
				material.roughness = 0.25f;
				material.transmission = 1.0f;
				material.ior = 1.5f;
				break;
			case 2:
				material.color = glm::vec3(0.95f, 0.94f, 0.92f);
				material.roughness = 0.05f;
				material.metallic = 1.0f;
				break;
			case 3:
				material.color = glm::vec3(1.0f, 0.78f, 0.34f);
				material.roughness = 0.2f;
				material.metallic = 1.0f;
				break;
			case 5: // Warm white, like a frosted bulb
				material.color = glm::vec3(0.9f);
				material.roughness = 0.6f;
				material.emission = glm::vec3(1.0f, 0.8f, 0.55f);
				material.emissionStrength = 20.0f;
				break;
			case 6: // Silvered: perfectly smooth, so the sun and lamps show in it
				material.color = glm::vec3(0.93f, 0.93f, 0.92f);
				material.roughness = 0.0f;
				material.metallic = 1.0f;
				break;
			default:
				material.color = glm::vec3(0.85f);
				material.roughness = 0.4f;
				break;
			}
			return material;
		}

		void SceneEditor::Draw(Scene& scene, bool* open, float uiScale) {
			if (!ImGui::Begin("Environment", open)) {
				ImGui::End();
				return;
			}

			auto& environment = scene.GetEnvironment();
			bool changed = false;

			changed |= ImGui::Checkbox("Ground", &environment.ground);
			ImGui::SameLine();
			changed |= ImGui::Checkbox("Terrain instead", &environment.terrain);
			ImGui::SetItemTooltip("Sculpt and paint it in the Terrain window (Window menu)");
			changed |= ImGui::DragFloat("Ground height", &environment.groundHeight, 0.01f, -100.0f, 100.0f, "%.2f m");
			changed |= ImGui::ColorEdit3("Ground colour", &environment.groundMaterial.color.x);
			changed |= ImGui::SliderFloat("Ground roughness", &environment.groundMaterial.roughness, 0.0f, 1.0f, "%.2f");

			// The image's grade: live, saved with the scene
			ImGui::SeparatorText("Image");
			auto& image = environment.image;
			{
				using PostProcessor = Fox::Graphics::Vulkan::PostProcessor;
				int toneMapper = std::clamp(static_cast<int>(image.toneMapper), 0, static_cast<int>(PostProcessor::ToneMapper::Count) - 1);
				if (ImGui::Combo("Tone mapping", &toneMapper, PostProcessor::ToneMapperNames, static_cast<int>(PostProcessor::ToneMapper::Count))) {
					image.toneMapper = static_cast<PostProcessor::ToneMapper>(toneMapper);
				}
				ImGui::SetItemTooltip("How the scene's light becomes the screen's:\n"
					"AgX (default): steady hues, bright colours roll off to white\n"
					"ACES filmic: contrasty and saturated, film-like\n"
					"Uncharted 2 (Hable): soft highlights, a little flat\n"
					"Reinhard: simple, keeps hues, flatter\n"
					"Khronos PBR Neutral: colours as authored, for product shots\n"
					"Gran Turismo (Uchimura): a long linear middle, smooth toe and shoulder\n"
					"Scripts: Screen.ToneMapper");
			}
			ImGui::SliderFloat("Exposure", &image.exposure, -5.0f, 5.0f, "%+.2f EV");
			ImGui::SetItemTooltip("Light before the tone curve: +1 doubles it (keys 1 and 2: a third of a stop)");
			ImGui::SliderFloat("Brightness", &image.brightness, -0.5f, 0.5f, "%+.2f");
			ImGui::SetItemTooltip("Lifts or lowers the whole image, shadows included");
			ImGui::SliderFloat("Contrast", &image.contrast, 0.0f, 2.0f, "%.2f");
			ImGui::SetItemTooltip("About mid grey: below 1 flatter, above 1 punchier");
			ImGui::SliderFloat("Saturation", &image.saturation, 0.0f, 2.0f, "%.2f");
			ImGui::SetItemTooltip("0: black and white; 1: as rendered; above 1: more colourful");
			ImGui::SliderFloat("Bloom", &image.bloom, 0.0f, 0.5f, image.bloom > 0.0f ? "%.3f" : "off");
			ImGui::SetItemTooltip("Bright light glows into its surroundings (lamps, the sun on water, glowing crystals).\n"
				"How much of the image is that glow: 0.03 subtle, 0.1 strong, 0.3 dreamy");
			ImGui::ColorEdit3("Wireframe colour", &image.wireframeColor.x);
			ImGui::SetItemTooltip("The lines over meshes and terrain set to wireframe (the mesh's Wireframe, Terrain window > Wireframe)");
			ImGui::SliderFloat("Zoom blur", &image.zoomBlur, 0.0f, 1.0f, image.zoomBlur > 0.0f ? "%.3f" : "off");
			ImGui::SetItemTooltip("The image smeared towards a centre, more the further from it: a dash, a warp, a hit.\n"
				"0.05 a hint, 0.1 a dash, 0.3 a warp. Scripts: Screen.ZoomBlur");
			if (image.zoomBlur > 0.0f) {
				float center[2] = { image.zoomBlurCenterX, image.zoomBlurCenterY };
				if (ImGui::SliderFloat2("Zoom blur centre", center, 0.0f, 1.0f, "%.2f")) {
					image.zoomBlurCenterX = center[0];
					image.zoomBlurCenterY = center[1];
				}
				ImGui::SetItemTooltip("Where it stays sharp: 0..1 of the screen from the top left (0.5, 0.5 the middle)");
			}
			if (ImGui::Button("Reset image")) {
				image = Scene::ImageGrade{};
			}
			ImGui::SameLine();
			ImGui::TextDisabled("Saved with the scene");

			// The sky's image: any HDR (.hdr) under Textures, live, saved with the scene
			ImGui::SeparatorText("Sky");
			{
				static std::vector<std::string> maps;
				static double listedAt = -10.0;
				if (ImGui::GetTime() - listedAt > 2.0) {
					listedAt = ImGui::GetTime();
					maps.clear();
					for (const std::string& file : Fox::Core::Project::ListFiles("Textures", true)) { // The project's and the engine's
						std::string extension = std::filesystem::path(file).extension().string();
						std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						if (extension == ".hdr") {
							maps.push_back(file);
						}
					}
					std::sort(maps.begin(), maps.end());
				}
				if (ImGui::BeginCombo("Environment map", environment.environmentMap.c_str())) {
					for (const auto& map : maps) {
						if (ImGui::Selectable(map.c_str(), map == environment.environmentMap)) environment.environmentMap = map;
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("The image around the scene that lights it (an equirectangular .hdr under Textures)");
				ImGui::SliderFloat("Sky brightness", &environment.environmentIntensity, 0.0f, 4.0f, "%.2f");
				ImGui::SetItemTooltip("How much light the environment map gives (keys 9 and 0)");
			}

			// Time of day: the sun on its path, the moon at night, the sky darkening after sunset (live)
			ImGui::SeparatorText("Time of day");
			{
				auto& day = environment.timeOfDay;
				ImGui::Checkbox("Time of day", &day.enabled);
				ImGui::SetItemTooltip("The hour places and colours the sun (the \"Sun\" entity's light, else the first directional light):\n"
					"golden low in the sky, a dim blue moon at night, and the sky darkening from dusk to night");
				if (day.enabled) {
					const auto& now = scene.GetDaylight();
					ImGui::SameLine();
					ImGui::TextDisabled("%s, sun %+.0f deg", now.daylight > 0.98f ? "day" : now.daylight < 0.02f ? "night" : now.sunElevation >= 0.0f ? "low sun" : "twilight",
						now.sunElevation);
					const int minutes = static_cast<int>(day.hour * 60.0f + 0.5f) % (24 * 60);
					char clock[16];
					std::snprintf(clock, sizeof(clock), "%02d:%02d", minutes / 60, minutes % 60);
					ImGui::SliderFloat("Hour", &day.hour, 0.0f, 24.0f, clock);
					ImGui::SetItemTooltip("0 and 24: midnight, 12: noon");
					static const std::pair<const char*, float> moments[] = { { "Dawn", 5.5f }, { "Morning", 8.0f }, { "Noon", 12.0f },
						{ "Evening", 18.5f }, { "Dusk", 20.3f }, { "Night", 23.0f } };
					for (size_t i = 0; i < std::size(moments); ++i) {
						if (i > 0) ImGui::SameLine();
						if (ImGui::SmallButton(moments[i].first)) day.hour = moments[i].second;
					}
					ImGui::DragFloat("Day length", &day.dayLength, 5.0f, 0.0f, 86400.0f, day.dayLength > 0.0f ? "%.0f s a day" : "time stands still");
					ImGui::SetItemTooltip("Seconds of game time a whole day takes while the game plays (0: the hour stays)");
					ImGui::Checkbox("Time passes in edit mode", &day.runInEditor);
					if (ImGui::TreeNode("Sun, moon and sky")) {
						ImGui::SliderFloat("Latitude", &day.latitude, -89.0f, 89.0f, "%.0f deg");
						ImGui::SetItemTooltip("How high the sun climbs: 0 at the equator (overhead at noon), towards 90 near the poles");
						ImGui::SliderInt("Day of the year", &day.dayOfYear, 1, 365);
						ImGui::SetItemTooltip("The season: about 172 midsummer (long days, a high sun), 355 midwinter (north of the equator)");
						ImGui::SliderFloat("North", &day.north, -180.0f, 180.0f, "%.0f deg");
						ImGui::SetItemTooltip("Turns the compass: 0 has north towards -z, so the sun rises at +x");
						char sunName[128];
						std::snprintf(sunName, sizeof(sunName), "%s", day.sun.c_str());
						if (ImGui::InputText("Sun entity", sunName, sizeof(sunName))) day.sun = sunName;
						ImGui::DragFloat("Sun intensity", &day.sunIntensity, 0.1f, 0.0f, 1000.0f, "%.1f");
						ImGui::ColorEdit3("Sun colour", &day.sunColor.x);
						ImGui::DragFloat("Moonlight", &day.moonIntensity, 0.01f, 0.0f, 20.0f, "%.2f");
						ImGui::ColorEdit3("Moon colour", &day.moonColor.x);
						ImGui::SliderFloat("Night sky", &day.nightSky, 0.0f, 0.5f, "%.3f");
						ImGui::SetItemTooltip("The sky's brightness at night, of its daytime brightness");
						ImGui::ColorEdit3("Night sky colour", &day.nightTint.x);
						ImGui::ColorEdit3("Twilight colour", &day.twilightTint.x);
						ImGui::SliderFloat("Night exposure", &day.nightExposure, 0.0f, 4.0f, "%+.1f EV");
						ImGui::SetItemTooltip("Stops the image is brightened at night, so it stays readable: 0 for a truly dark night");
						ImGui::TreePop();
					}
				}
			}

			// One wind for every tree: live
			ImGui::SeparatorText("Wind");
			ImGui::SliderFloat("Wind towards", &environment.windDirection, -180.0f, 180.0f, "%.0f deg");
			ImGui::SetItemTooltip("Where the wind blows to (from +x towards +z): every tree leans and sways that way. Speed and gusts: Trees window > Wind");

			// The 2D UI's scaling with the window
			ImGui::SeparatorText("UI canvas");
			auto& canvas = environment.ui;
			ImGui::DragFloat2("Reference resolution", &canvas.referenceWidth, 1.0f, 64.0f, 8192.0f, "%.0f");
			ImGui::SetItemTooltip("The UI's pixels are of this resolution; on other windows it scales");
			ImGui::SliderFloat("Match width / height", &canvas.match, 0.0f, 1.0f, "%.2f");
			ImGui::SetItemTooltip("Scales with the window's width (0), height (1) or between the two");

			// Fog and clouds: live, no rebuild
			ImGui::SeparatorText("Fog");
			auto& fog = environment.fog;
			ImGui::Checkbox("Fog", &fog.enabled);
			if (fog.enabled) {
				ImGui::DragFloat("Fog density", &fog.density, 0.0005f, 0.0f, 2.0f, "%.4f /m");
				ImGui::SetItemTooltip("Extinction per metre at the base height: about 3 / density metres of visibility");
				ImGui::DragFloat("Height falloff", &fog.falloff, 0.001f, 0.0f, 5.0f, "%.3f /m");
				ImGui::SetItemTooltip("How fast it thins upwards: halves every 0.69 / falloff metres (0: even everywhere)");
				ImGui::DragFloat("Base height", &fog.baseHeight, 0.1f, -1000.0f, 10000.0f, "%.1f m");
				ImGui::ColorEdit3("Fog colour", &fog.color.x);
				ImGui::SetItemTooltip("What it scatters (the rest it absorbs): white fog is bright, grey fog is murky");
				ImGui::SliderFloat("Fog forward scattering", &fog.anisotropy, -0.9f, 0.95f, "%.2f");
				ImGui::SetItemTooltip("Towards 1: a bright halo around the sun and light shafts");
			}

			ImGui::SeparatorText("Clouds");
			auto& clouds = environment.clouds;
			ImGui::Checkbox("Clouds", &clouds.enabled);
			if (clouds.enabled) {
				ImGui::SameLine();
				ImGui::Checkbox("Cast shadows", &clouds.shadows);
				ImGui::SliderFloat("Coverage", &clouds.coverage, 0.0f, 1.0f, "%.2f");
				ImGui::DragFloat("Cloud density", &clouds.density, 0.001f, 0.0f, 1.0f, "%.3f /m");
				ImGui::DragFloat("Bottom", &clouds.bottom, 5.0f, -100.0f, 10000.0f, "%.0f m");
				ImGui::DragFloat("Top", &clouds.top, 5.0f, -100.0f, 15000.0f, "%.0f m");
				ImGui::DragFloat("Cloud size", &clouds.size, 5.0f, 10.0f, 20000.0f, "%.0f m");
				ImGui::DragFloat3("Wind (m/s)", &clouds.wind.x, 0.1f, -100.0f, 100.0f, "%.1f");
				ImGui::SliderFloat("Cloud forward scattering", &clouds.anisotropy, -0.9f, 0.95f, "%.2f");
				ImGui::SliderFloat("Whiteness", &clouds.albedo, 0.5f, 1.0f, "%.3f");
				ImGui::SetItemTooltip("Scattering albedo: real clouds are almost 1");
			}
			ImGui::TextDisabled("Smoke: Create > Effects > Smoke (a Volume component)");

			// The culling grid: live, no rebuild (the top level structure follows the view every frame)
			if (ImGui::CollapsingHeader("Culling grid")) {
				auto& grid = environment.cullingGrid;
				ImGui::Checkbox("Cull by grid", &grid.enabled);
				ImGui::SetItemTooltip("Only objects in the grid cells in use are in the acceleration structure:\n"
					"faster tracing in big scenes; objects culled cast no shadows and show in no reflections");
				ImGui::SameLine();
				ImGui::Checkbox("Show cells", &grid.show);
				ImGui::SetItemTooltip("Draws the grid over the ground in edit mode: seen cells green, margin cells yellow");
				const char* modes[] = { "Camera's view", "Player's cell" };
				ImGui::Combo("Cells in use", &grid.mode, modes, IM_ARRAYSIZE(modes));
				ImGui::SetItemTooltip("Camera's view: the cells the view passes through, out to the view distance, and the margin round them.\n"
					"Player's cell: the cell the player entity stands in (on the XZ plane, whatever its height) and its neighbours:\n"
					"margin 1 keeps the 3 x 3 cells round it, 2 the 5 x 5. Smaller cells keep less of the world in.");
				if (grid.mode == 1) {
					char player[128];
					std::snprintf(player, sizeof(player), "%s", grid.player.c_str());
					if (ImGui::InputText("Player entity", player, sizeof(player))) grid.player = player;
					ImGui::SetItemTooltip("The entity whose cell is used, by name (none such: the camera's position)");
					if (grid.enabled && !scene.IsCullingPlayerFound()) {
						ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.35f, 1.0f), "No entity called \"%s\": the camera's cell is used", grid.player.c_str());
					}
				}
				ImGui::DragFloat2("Grid corner (x, z)", &grid.originX, 1.0f, -100000.0f, 100000.0f, "%.1f m");
				float cellSize[2] = { grid.cellSizeX, grid.cellSizeZ };
				if (ImGui::DragFloat2("Cell size (x, z)", cellSize, 0.25f, 0.5f, 10000.0f, "%.2f m")) {
					grid.cellSizeX = std::max(cellSize[0], 0.5f);
					grid.cellSizeZ = std::max(cellSize[1], 0.5f);
				}
				int cells[2] = { grid.columns, grid.rows };
				if (ImGui::DragInt2("Cells (x, z)", cells, 0.25f, 1, 4096)) {
					grid.columns = std::clamp(cells[0], 1, 4096);
					grid.rows = std::clamp(cells[1], 1, 4096);
				}
				ImGui::TextDisabled("Covers %.0f x %.0f m, from (%.0f, %.0f) to (%.0f, %.0f)", grid.cellSizeX * grid.columns, grid.cellSizeZ * grid.rows,
					grid.originX, grid.originZ, grid.originX + grid.cellSizeX * grid.columns, grid.originZ + grid.cellSizeZ * grid.rows);
				if (grid.mode == 0) {
					ImGui::DragFloat("View distance", &grid.viewDistance, 1.0f, 1.0f, 100000.0f, "%.0f m");
					ImGui::SetItemTooltip("How far along the view cells count as seen (objects beyond: out)");
					ImGui::SliderInt("Margin (cells)", &grid.margin, 0, 8);
					ImGui::SetItemTooltip("Cells around the seen ones that stay in too: shadows and reflections from just out of view, no popping at the edges");
				}
				else {
					ImGui::SliderInt("Neighbours (cells)", &grid.margin, 0, 8);
					ImGui::SetItemTooltip("Cells on each side of the player's that stay in: 0 its cell alone, 1 the 3 x 3 round it, 2 the 5 x 5");
				}
				ImGui::Checkbox("Keep objects reaching outside the grid", &grid.keepOutside);
				ImGui::Checkbox("Editor: only near the camera", &grid.editorLimit);
				ImGui::SetItemTooltip("While editing, cells farther from the camera than this (across the ground, whatever its height) are left\n"
					"out whole, so huge scenes stay smooth to work in: fly closer to see them. The game is not affected.\n"
					"Also in Player's cell mode: the editor then shows what is round the camera, not round the player.");
				if (grid.editorLimit) {
					ImGui::DragFloat("Editor distance", &grid.editorDistance, 1.0f, 1.0f, 100000.0f, "%.0f m");
					ImGui::SetItemTooltip("From the camera to the nearest point of a cell; the view distance above still counts in Camera's view mode");
				}
				ImGui::Checkbox("Show frame times", &grid.showTimes);
				ImGui::SetItemTooltip("Writes the GPU's and the CPU's milliseconds and what the grid keeps over the view, while no game plays");
				static float fitCell = 32.0f;
				ImGui::SetNextItemWidth(110.0f * uiScale);
				ImGui::DragFloat("##fitCell", &fitCell, 0.5f, 1.0f, 1000.0f, "%.0f m cells");
				ImGui::SameLine();
				if (ImGui::Button("Fit to scene")) {
					scene.FitCullingGrid(fitCell);
				}
				ImGui::SetItemTooltip("The grid's corner and cells around every entity with a mesh, with a cell of room");
				if (grid.enabled) {
					const auto& stats = scene.GetGridCullStats();
					ImGui::Text("Cells in use: %u of %u", stats.activeCells, stats.cells);
					ImGui::Text("Instances: %u in the structure, %u culled (%u objects whole)", stats.keptInstances, stats.culledInstances, stats.culledObjects);
				}
			}

			// The game's own mouse pointer: an image from Textures/, in place of the system's arrow while the game plays
			// with the pointer free (and in a published game)
			if (ImGui::CollapsingHeader("Mouse cursor")) {
				auto& cursor = environment.cursor;
				static std::vector<std::string> images;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 3.0) {
					images = Fox::Scene::TextureLibrary::ListImages("Textures");
					listed = ImGui::GetTime();
				}
				if (ImGui::BeginCombo("Image##cursor", cursor.image.empty() ? "(the system's arrow)" : cursor.image.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("(the system's arrow)", cursor.image.empty())) cursor.image.clear();
					for (const std::string& image : images) {
						if (ImGui::Selectable(image.c_str(), image == cursor.image)) cursor.image = image;
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Shown while the game plays with the pointer free (UI buttons on the screen, or a script frees it),\n"
					"and in a published game. A png with transparency, e.g. 64 x 64 pixels.");
				ImGui::BeginDisabled(cursor.image.empty());
				int hotspot[2] = { cursor.hotspotX, cursor.hotspotY };
				if (ImGui::DragInt2("Hotspot (pixels)", hotspot, 0.25f, 0, 4096)) {
					cursor.hotspotX = std::max(hotspot[0], 0);
					cursor.hotspotY = std::max(hotspot[1], 0);
				}
				ImGui::SetItemTooltip("The pixel of the image that points, from its top left corner (0, 0: an arrow's tip there;\n"
					"the middle of the image for a crosshair)");
				ImGui::DragFloat("Size", &cursor.size, 0.25f, 4.0f, 256.0f, "%.0f px");
				ImGui::SetItemTooltip("The image's longer side on the screen");
				ImGui::Checkbox("Scale with the UI", &cursor.scaleWithUI);
				ImGui::SetItemTooltip("On: the size is at the UI canvas's resolution and grows and shrinks with the window like the UI.\n"
					"Off: the size is in the screen's own pixels.");
				ImGui::Checkbox("Preview over the scene", &Fox::Platform::MouseCursor::preview);
				ImGui::SetItemTooltip("The cursor in edit mode too, while the pointer is over the scene (not saved)");
				ImGui::EndDisabled();
				if (!Fox::Platform::MouseCursor::GetError().empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", Fox::Platform::MouseCursor::GetError().c_str());
				}
				ImGui::TextDisabled("Scripts: Cursor.Set(image, x, y), Cursor.Reset(), Cursor.Visible");
			}

			// Volumes (not saved with the scene: they are the listener's, not the scene's)
			if (auto* audio = scene.GetAudio(); audio && ImGui::CollapsingHeader("Audio")) {
				using Bus = Fox::Audio::AudioEngine::Bus;
				const char* names[] = { "Master volume", "Music volume", "Effects volume" };
				for (int bus = 0; bus < 3; bus++) {
					float volume = audio->GetBusVolume(static_cast<Bus>(bus));
					if (ImGui::SliderFloat(names[bus], &volume, 0.0f, 1.5f, "%.2f")) {
						audio->SetBusVolume(static_cast<Bus>(bus), volume);
					}
				}
			}

			// Physics layers: names, and which collide with which (live, also while playing)
			if (ImGui::CollapsingHeader("Collision layers")) {
				auto& layers = environment.layers;
				constexpr int COUNT = Fox::Scene::PhysicsWorld::LAYER_COUNT;
				ImGui::TextDisabled("Name a layer to use it. Ground: the ground plane or terrain.");
				for (int i = 0; i < COUNT; i++) {
					char name[64];
					std::snprintf(name, sizeof(name), "%s", layers.names[i].c_str());
					ImGui::PushID(i);
					ImGui::SetNextItemWidth(160.0f * uiScale);
					if (ImGui::InputText("##name", name, sizeof(name))) {
						layers.names[i] = name;
					}
					ImGui::SameLine();
					ImGui::TextDisabled("%d", i);
					ImGui::PopID();
				}
				// The matrix of the named layers: a tick where two layers collide
				std::vector<int> used;
				for (int i = 0; i < COUNT; i++) {
					if (!layers.names[i].empty()) used.push_back(i);
				}
				if (!used.empty() && ImGui::BeginTable("##matrix", static_cast<int>(used.size()) + 1,
					ImGuiTableFlags_Borders | ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_ScrollX)) {
					ImGui::TableSetupColumn("collides with");
					for (int j : used) {
						ImGui::TableSetupColumn(layers.names[j].c_str(), ImGuiTableColumnFlags_AngledHeader);
					}
					ImGui::TableAngledHeadersRow();
					ImGui::TableHeadersRow();
					for (int i : used) {
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(layers.names[i].c_str());
						for (int j : used) {
							ImGui::TableNextColumn();
							if (j < i) {
								continue; // The matrix is symmetric: its upper half is enough
							}
							bool collides = ((layers.collides[i] >> j) & 1u) != 0;
							ImGui::PushID(i * COUNT + j);
							if (ImGui::Checkbox("##c", &collides)) {
								const uint32_t bitJ = 1u << j, bitI = 1u << i;
								layers.collides[i] = collides ? (layers.collides[i] | bitJ) : (layers.collides[i] & ~bitJ);
								layers.collides[j] = collides ? (layers.collides[j] | bitI) : (layers.collides[j] & ~bitI);
							}
							ImGui::SetItemTooltip("%s and %s", layers.names[i].c_str(), layers.names[j].c_str());
							ImGui::PopID();
						}
					}
					ImGui::EndTable();
				}
			}

			ImGui::Spacing();
			ImGui::TextWrapped("The sun and other lights are entities with a Light component: select the Sun in the Hierarchy.");
			(void)uiScale;

			if (changed) {
				scene.MarkStructureChanged();
			}
			ImGui::End();
		}

		void SceneEditor::NewScene(Scene& scene, TransformGizmo& gizmo) {
			gizmo.Select({});
			scene.ClearContent();
			path.clear();
			trackIn = 5;
			SetStatus("New scene", false);
		}

		void SceneEditor::Open(Scene& scene, TransformGizmo& gizmo, const std::string& file) {
			Scene::CameraPose loaded;
			std::string error;
			if (scene.LoadFromFile(file, loaded, error)) {
				gizmo.Select({});
				path = file;
				trackIn = 5;
				SetStatus("Loading " + file + "...", false);
			}
			else {
				SetStatus(error, true);
			}
		}

		void SceneEditor::Save(Scene& scene, const Scene::CameraPose& camera, const std::string& file) {
			const std::string target = file.empty() ? path : file;
			if (target.empty()) {
				RequestSaveAs();
				return;
			}
			std::string error;
			if (scene.SaveToFile(target, camera, error)) {
				path = target;
				scene.SetScenePath(target);
				savedContent = scene.ContentText();
				trackIn = 0;
				SetStatus("Saved " + target, false);
			}
			else {
				SetStatus(error, true);
			}
		}

		// --- Unsaved changes ---

		void SceneEditor::TrackSaved(Scene& scene) {
			// A few frames after it loaded: what its first frames fill in is not a change
			if (trackIn > 0 && !scene.HasStructureChanged() && --trackIn == 0) {
				savedContent = scene.ContentText();
			}
		}

		bool SceneEditor::HasUnsavedChanges(Scene& scene) {
			return trackIn == 0 && !Scene::SameContent(savedContent, scene.ContentText());
		}

		void SceneEditor::AskUnsaved(Scene& scene, const std::string& what, const std::function<void()>& unchanged, std::function<void()> action) {
			if (!HasUnsavedChanges(scene)) {
				if (unchanged) unchanged();
				else action();
				return;
			}
			unsavedWhat = what;
			unsavedAction = std::move(action);
			unsavedAsk = true;
		}

		void SceneEditor::DrawUnsaved(Scene& scene, const Scene::CameraPose& camera, float uiScale) {
			const char* title = "Unsaved changes";
			if (unsavedAsk) {
				unsavedAsk = false;
				ImGui::OpenPopup(title);
			}
			ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			if (!ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings)) {
				return;
			}
			ImGui::Text("%s has changes that are not saved.", path.empty() ? "The new scene" : path.c_str());
			ImGui::Text("%s would lose them.", unsavedWhat.c_str());
			ImGui::Spacing();
			const ImVec2 size(120.0f * uiScale, 0.0f);
			bool go = false, close = false;
			if (ImGui::Button("Save", size)) {
				close = true;
				if (path.empty()) {
					RequestSaveAs(); // It needs a name first
				}
				else {
					Save(scene, camera);
					go = !statusIsError;
				}
			}
			ImGui::SameLine();
			if (ImGui::Button("Don't Save", size)) {
				close = go = true;
			}
			ImGui::SameLine();
			if (ImGui::Button("Cancel", size)) {
				close = true;
			}
			if (close) {
				ImGui::CloseCurrentPopup();
			}
			ImGui::EndPopup();
			if (close) {
				const std::function<void()> action = std::move(unsavedAction);
				unsavedAction = nullptr;
				if (go && action) {
					action();
				}
			}
		}

		void SceneEditor::RequestSaveAs() {
			saveAsOpen = true;
			saveAsFocus = true;
			std::snprintf(saveAsPath, sizeof(saveAsPath), "%s", path.empty() ? "Scenes/scene.json" : path.c_str());
		}

		void SceneEditor::DrawSaveAs(Scene& scene, const Scene::CameraPose& camera, float uiScale) {
			if (!saveAsOpen) {
				return;
			}
			const ImVec2 display = ImGui::GetIO().DisplaySize;
			ImGui::SetNextWindowPos(ImVec2(display.x * 0.5f, display.y * 0.35f), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			ImGui::SetNextWindowSize(ImVec2(480.0f * uiScale, 0.0f), ImGuiCond_Appearing);
			if (saveAsFocus) {
				ImGui::SetNextWindowFocus(); // The typing goes to it right away
			}
			if (ImGui::Begin("Save Scene As", &saveAsOpen, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings)) {
				ImGui::TextDisabled("Path from the working directory; Scenes/default.json is what the renderer starts with");
				if (saveAsFocus) {
					ImGui::SetKeyboardFocusHere();
					saveAsFocus = false;
				}
				ImGui::SetNextItemWidth(-1.0f);
				const bool enter = ImGui::InputText("##saveAsPath", saveAsPath, sizeof(saveAsPath), ImGuiInputTextFlags_EnterReturnsTrue);
				if (ImGui::Button("Save") || enter) {
					Save(scene, camera, saveAsPath);
					saveAsOpen = false;
				}
				ImGui::SameLine();
				if (ImGui::Button("Cancel")) {
					saveAsOpen = false;
				}
			}
			ImGui::End();
		}

		void SceneEditor::Rebuilt(bool succeeded, const std::string& error, float seconds) {
			if (!succeeded) {
				status = error;
				statusIsError = true;
				return;
			}
			char text[96];
			std::snprintf(text, sizeof(text), "Scene rebuilt in %.2f s", seconds);
			status = text;
			statusIsError = false;
		}
	}
}
