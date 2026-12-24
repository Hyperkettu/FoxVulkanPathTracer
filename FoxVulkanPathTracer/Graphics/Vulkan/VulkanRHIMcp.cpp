// The editor's tools for AI agents (Editor/McpServer.h): what a person does in the editor, as MCP tools. Window > AI
// Agent (MCP) turns the server on. Tools run here, on the main thread, between frames (UpdateMcp); some reply a frame
// or two later: once the scene is rebuilt, once a screenshot is taken, once a menu command has run.

#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"
#include "FoxVulkanPathTracer/Core/TinyGLTF/stb_image_write.h"

#include <filesystem>
#include <fstream>
#include <sstream>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace Managers = Fox::Graphics::Managers::Vulkan;

			namespace {
				using json = nlohmann::json;
				using Mcp = Fox::Editor::McpServer;
				using Entity = Fox::ECS::Entity;
				using Window = Fox::Editor::EditorShell::Window;

				// --- Entities as numbers: as scripts see them (generation << 32 | index + 1; 0 is none) ---

				uint64_t IdOf(Entity entity) {
					return entity.IsNull() ? 0 : (static_cast<uint64_t>(entity.generation) << 32) | (static_cast<uint64_t>(entity.index) + 1);
				}
				Entity EntityOfId(uint64_t id) {
					Entity entity;
					if (id != 0) {
						entity.index = static_cast<uint32_t>(id & 0xffffffffu) - 1;
						entity.generation = static_cast<uint32_t>(id >> 32);
					}
					return entity;
				}

				std::string Lower(std::string text) {
					std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					return text;
				}

				json Vec(const glm::vec3& v) {
					auto round = [](float x) { return std::round(static_cast<double>(x) * 10000.0) / 10000.0; };
					return json::array({ round(v.x), round(v.y), round(v.z) });
				}
				bool ReadVec(const json& args, const char* key, glm::vec3& out) {
					if (!args.contains(key) || !args[key].is_array() || args[key].size() < 3) {
						return false;
					}
					out = glm::vec3(args[key][0].get<float>(), args[key][1].get<float>(), args[key][2].get<float>());
					return true;
				}

				std::string Base64(const std::vector<unsigned char>& bytes) {
					static const char* table = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
					std::string out;
					out.reserve((bytes.size() + 2) / 3 * 4);
					for (size_t i = 0; i < bytes.size(); i += 3) {
						const uint32_t n = (static_cast<uint32_t>(bytes[i]) << 16) | (i + 1 < bytes.size() ? static_cast<uint32_t>(bytes[i + 1]) << 8 : 0)
							| (i + 2 < bytes.size() ? bytes[i + 2] : 0);
						out += table[(n >> 18) & 63];
						out += table[(n >> 12) & 63];
						out += i + 1 < bytes.size() ? table[(n >> 6) & 63] : '=';
						out += i + 2 < bytes.size() ? table[n & 63] : '=';
					}
					return out;
				}

				// Fields of a script are kept as text, as the Inspector edits them
				std::string FieldText(const json& value) {
					return value.is_string() ? value.get<std::string>() : value.dump();
				}

				// Files the agent may read and write: inside the project folder (the working directory)
				bool ProjectPath(const std::string& relative, std::filesystem::path& out, std::string& error) {
					namespace fs = std::filesystem;
					std::error_code failed;
					const fs::path root = fs::weakly_canonical(fs::current_path(), failed);
					const fs::path candidate = fs::weakly_canonical(root / fs::path(relative), failed);
					if (failed) {
						error = "Bad path: " + relative;
						return false;
					}
					const std::string rootText = root.generic_string();
					const std::string text = candidate.generic_string();
					if (text.size() < rootText.size() || text.compare(0, rootText.size(), rootText) != 0) {
						error = "Only files inside the project folder (" + rootText + ") can be used: " + relative;
						return false;
					}
					out = candidate;
					return true;
				}
				std::string RelativeToProject(const std::filesystem::path& path) {
					std::error_code failed;
					const auto relative = std::filesystem::relative(path, std::filesystem::current_path(), failed);
					return failed ? path.generic_string() : relative.generic_string();
				}

				// Schemas, short
				json Prop(const char* type, const char* description) {
					return { { "type", type }, { "description", description } };
				}
				const json ENTITY_REF = {
					{ "type", { "integer", "string" } },
					{ "description", "The entity: its id (from list_entities), its name, or a path of names (\"Parent/Child\")" },
				};
				json Vec3Prop(const char* description) {
					return { { "type", "array" }, { "items", { { "type", "number" } } }, { "minItems", 3 }, { "maxItems", 3 }, { "description", description } };
				}
				std::string Schema(json properties = json::object(), json required = json::array()) {
					json schema = { { "type", "object" }, { "properties", std::move(properties) } };
					if (!required.empty()) schema["required"] = std::move(required);
					return schema.dump();
				}

				json ParseArgs(const std::string& text) {
					try {
						json j = json::parse(text);
						return j.is_object() ? j : json::object();
					}
					catch (...) {
						return json::object();
					}
				}
			}

			// --- The tools ---

			void VulkanRHI::RegisterMcpTools() {
				using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
				std::vector<Mcp::Tool> tools;

				auto add = [&](const char* name, const char* title, const char* description, std::string schema, bool readOnly,
					std::function<void(const json&, Mcp::Reply)> run) {
					Mcp::Tool tool;
					tool.name = name;
					tool.title = title;
					tool.description = description;
					tool.inputSchema = std::move(schema);
					tool.readOnly = readOnly;
					tool.run = [run = std::move(run)](const std::string& arguments, Mcp::Reply reply) { run(ParseArgs(arguments), reply); };
					tools.push_back(std::move(tool));
				};
				auto replyJson = [](Mcp::Reply& reply, const json& value) { reply(Mcp::Result::Text(value.dump(1, '\t'))); };

				// The entity an argument names, or an error said
				auto resolve = [this](const json& args, const char* key, Entity& entity, Mcp::Reply& reply) -> bool {
					auto& graph = raytracingScene->GetSceneGraph();
					if (!args.contains(key) || args[key].is_null()) {
						reply(Mcp::Result::Error(std::string("Missing \"") + key + "\": an entity id or name"));
						return false;
					}
					const json& ref = args[key];
					// All digits: an id. One string to look through (get<std::string>() makes a new copy each call, so its
					// begin and end must come from the same one)
					const std::string* text = ref.is_string() ? &ref.get_ref<const std::string&>() : nullptr;
					if (ref.is_number_integer() || (text && !text->empty()
						&& std::all_of(text->begin(), text->end(), [](char c) { return c >= '0' && c <= '9'; }))) {
						const uint64_t id = ref.is_number_integer() ? ref.get<uint64_t>() : std::stoull(ref.get<std::string>());
						entity = EntityOfId(id);
						if (!graph.IsValid(entity)) {
							reply(Mcp::Result::Error("No entity with id " + std::to_string(id) + " (ids change when the scene is loaded again or play stops: list_entities)"));
							return false;
						}
						return true;
					}
					if (!ref.is_string()) {
						reply(Mcp::Result::Error(std::string("\"") + key + "\" is an entity id or name"));
						return false;
					}
					const std::string name = ref.get<std::string>();
					std::vector<Entity> found;
					if (name.find('/') != std::string::npos) {
						// A path from a root
						std::stringstream parts(name);
						std::string part;
						const std::vector<Entity>* level = &graph.GetRoots();
						Entity at;
						bool ok = true;
						while (std::getline(parts, part, '/')) {
							Entity next;
							for (Entity e : *level) {
								if (graph.GetName(e) == part) {
									next = e;
									break;
								}
							}
							if (next.IsNull()) {
								ok = false;
								break;
							}
							at = next;
							level = &graph.GetChildren(at);
						}
						if (ok && !at.IsNull()) found.push_back(at);
					}
					else {
						for (Entity e : graph.DepthFirst()) {
							if (graph.GetName(e) == name) found.push_back(e);
						}
						if (found.empty()) {
							for (Entity e : graph.DepthFirst()) {
								if (Lower(graph.GetName(e)) == Lower(name)) found.push_back(e);
							}
						}
					}
					if (found.empty()) {
						reply(Mcp::Result::Error("No entity named \"" + name + "\" (list_entities shows them)"));
						return false;
					}
					if (found.size() > 1) {
						std::string ids;
						for (Entity e : found) ids += (ids.empty() ? "" : ", ") + std::to_string(IdOf(e));
						reply(Mcp::Result::Error("Several entities are named \"" + name + "\" (ids " + ids + "): give the id"));
						return false;
					}
					entity = found[0];
					return true;
				};

				// An entity, briefly
				auto describe = [this](Entity entity, bool components) {
					auto& scene = *raytracingScene;
					auto& graph = scene.GetSceneGraph();
					json j = { { "id", IdOf(entity) }, { "name", graph.GetName(entity) } };
					if (!graph.IsActive(entity)) j["active"] = false;
					if (graph.IsHiddenInEditor(entity)) j["hidden"] = true;
					if (graph.HasTransform(entity)) {
						j["position"] = Vec(glm::vec3(graph.GetWorldMatrix(entity)[3]));
					}
					if (components) {
						json keys = json::array();
						const json all = json::parse(scene.GetComponentsJson(entity)); // Kept: items() refers to it
						for (auto& [key, value] : all.items()) {
							if (key != "transform") keys.push_back(key);
						}
						if (!keys.empty()) j["components"] = keys;
					}
					return j;
				};

				// Replies once the scene has been rebuilt (if it is to be), with what the rebuild said if it failed
				auto settle = [this](Mcp::Reply reply, json result) {
					McpWait wait;
					wait.frames = 1;
					wait.untilBuilt = true;
					wait.done = [reply, result](const std::string& problem) mutable {
						if (!problem.empty()) result["rebuild_error"] = problem;
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					};
					mcpWaits.push_back(std::move(wait));
				};

				auto camera = [] { return Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera(); };

				// --- The scene ---

				add("get_scene_info", "Scene overview",
					"What the editor has open: the scene file, how many entities, whether the game is playing (and paused, its time), "
					"the cutscenes and camera paths, the selected entity, the editor camera, the component types an entity can have, "
					"and whether scripts compiled. Call this first.",
					Schema(), true, [this, replyJson, camera](const json&, Mcp::Reply reply) {
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						const auto& clock = scene.GetClock();
						json cutscenes = json::array();
						for (const auto& c : scene.GetCutscenes()) cutscenes.push_back(c.name);
						json paths = json::array();
						for (const auto& p : scene.GetCameraManager().GetPaths()) paths.push_back(p.name);
						auto cam = camera();
						json info = {
							{ "scene_file", sceneEditor.GetPath().empty() ? json(nullptr) : json(sceneEditor.GetPath()) },
							{ "unsaved_changes", sceneEditor.HasUnsavedChanges(scene) },
							{ "playing_scene", scene.IsPlaying() ? json(scene.GetScenePath()) : json(nullptr) }, // Another one after a script's Scene.Load
							{ "project_folder", std::filesystem::current_path().generic_string() },
							{ "engine_folder", Fox::Core::Project::EngineRoot().generic_string() }, // Built-in assets, read where the project has none
							{ "entities", graph.GetRegistry().GetEntityCount() },
							{ "playing", scene.IsPlaying() },
							{ "edit_mode", editMode },
							{ "cutscenes", cutscenes },
							{ "camera_paths", paths },
							{ "component_types", Scene::GetComponentKeys() },
							{ "editor_camera", { { "position", Vec(cam->GetPosition()) }, { "forward", Vec(cam->GetForward()) },
								{ "looking_through_game_camera", LooksThroughGameCamera() } } },
							{ "ground_height", scene.GetEnvironment().groundHeight },
							{ "units", "metres; y is up; rotations are Euler angles in degrees" },
						};
						if (scene.IsPlaying()) {
							info["game"] = { { "time", clock.time }, { "frame", clock.frame }, { "paused", clock.paused }, { "time_scale", clock.timeScale } };
							if (scene.IsCutscenePlaying()) info["cutscene_playing"] = { { "name", scene.GetPlayingCutscene() }, { "time", scene.GetCutsceneTime() } };
						}
						if (scene.GetEnvironment().cullingGrid.enabled) {
							const auto& cull = scene.GetGridCullStats();
							info["culling_grid"] = { { "cells_in_use", cull.activeCells }, { "cells", cull.cells },
								{ "instances_kept", cull.keptInstances }, { "instances_culled", cull.culledInstances }, { "objects_culled", cull.culledObjects },
								{ "cpu_milliseconds", cull.milliseconds } };
						}
						const auto geometry = scene.GetGeometryStats();
						info["acceleration_structure"] = { { "tlas_instances", geometry.tlasInstances }, { "visible_instances", geometry.visibleInstances },
							{ "traced_triangles", geometry.tracedTriangles } };
						const auto compression = Managers::TextureManager::Get().GetCompression();
						info["textures"] = { { "quality", Managers::TextureQualityName(textureQuality) }, { "mib", Managers::TextureManager::Get().GetBindlessTextureBytes() >> 20 }, { "compressed", compression.textures },
							{ "compression_saves_mib", compression.savedBytes >> 20 } };
						const Entity selected = gizmo.GetSelected();
						if (graph.IsValid(selected)) info["selected"] = { { "id", IdOf(selected) }, { "name", graph.GetName(selected) } };
						if (auto* scripts = scene.GetScripts()) {
							try {
								const json scriptInfo = json::parse(scripts->GetInfo());
								info["scripts"] = { { "classes", scriptInfo.contains("classes") ? scriptInfo["classes"].size() : 0 },
									{ "errors", scriptInfo.value("errors", json::array()) } };
							}
							catch (...) {}
						}
						else {
							info["scripts"] = { { "unavailable", scene.GetScriptsError() } };
						}
						bool isError = false;
						const std::string status = sceneEditor.GetStatus(isError);
						if (!status.empty()) info["editor_status"] = isError ? "error: " + status : status;
						replyJson(reply, info);
					});

				add("new_scene", "New scene", "Clears the scene: no entities, the default environment. Unsaved changes are lost.",
					Schema(), false, [this, settle](const json&, Mcp::Reply reply) {
						if (raytracingScene->IsPlaying()) TogglePlay();
						sceneEditor.NewScene(*raytracingScene, gizmo);
						settle(reply, { { "ok", true } });
					});

				add("open_scene", "Open scene", "Loads a scene file (Scenes/*.json) in place of the scene open now (unsaved changes are lost).",
					Schema({ { "file", Prop("string", "The scene file, relative to the project folder, e.g. Scenes/my_yard.json") } }, { "file" }), false,
					[this, settle](const json& args, Mcp::Reply reply) {
						const std::string file = args.value("file", "");
						std::filesystem::path path;
						std::string error;
						if (!ProjectPath(file, path, error)) return reply(Mcp::Result::Error(error));
						if (!std::filesystem::exists(path) && !Fox::Core::Project::Exists(file)) return reply(Mcp::Result::Error("No such file: " + file));
						if (raytracingScene->IsPlaying()) TogglePlay();
						sceneEditor.Open(*raytracingScene, gizmo, file);
						bool isError = false;
						const std::string status = sceneEditor.GetStatus(isError);
						if (isError) return reply(Mcp::Result::Error(status));
						settle(reply, { { "opened", file } });
					});

				add("save_scene", "Save scene",
					"Saves the scene to its file, or to file (which becomes its file). While the game plays, the scene as it was before play is saved.",
					Schema({ { "file", Prop("string", "Where to save, relative to the project folder (Scenes/name.json). Leave out: the scene's own file") } }),
					false, [this, camera](const json& args, Mcp::Reply reply) {
						const std::string file = args.value("file", sceneEditor.GetPath());
						if (file.empty()) return reply(Mcp::Result::Error("The scene has no file yet: give file (e.g. Scenes/my_game.json)"));
						std::filesystem::path path;
						std::string error;
						if (!ProjectPath(file, path, error)) return reply(Mcp::Result::Error(error));
						auto cam = camera();
						Fox::Scene::RayTracing::MainRayTracingScene::CameraPose pose;
						pose.position = raytracingScene->IsPlaying() ? editorView.position : cam->GetPosition();
						pose.target = pose.position + (raytracingScene->IsPlaying() ? editorView.forward : cam->GetForward());
						sceneEditor.Save(*raytracingScene, pose, file);
						bool isError = false;
						const std::string status = sceneEditor.GetStatus(isError);
						if (isError) return reply(Mcp::Result::Error(status));
						reply(Mcp::Result::Text("Saved " + file));
					});

				add("get_environment", "Get environment",
					"The scene's environment as JSON: sky, sun disc, ground, fog, clouds, terrain, image grading, wind and more.",
					Schema(), true, [this](const json&, Mcp::Reply reply) {
						std::string error;
						const std::string text = raytracingScene->GetSectionJson("environment", error);
						reply(text.empty() ? Mcp::Result::Error(error) : Mcp::Result::Json(text));
					});

				add("set_environment", "Set environment",
					"Changes the environment: the fields given are merged into it (nested objects too), the rest stay. See get_environment for the fields.",
					Schema({ { "values", { { "type", "object" }, { "description", "Fields to change, as get_environment shows them" } } },
						{ "replace", Prop("boolean", "true: values is the whole environment (fields left out get their defaults)") } }, { "values" }),
					false, [this, settle](const json& args, Mcp::Reply reply) {
						std::string error;
						json environment = args.value("replace", false) ? json::object() : json::parse(raytracingScene->GetSectionJson("environment", error));
						environment.merge_patch(args.value("values", json::object()));
						if (!raytracingScene->SetSectionJson("environment", environment.dump(), error)) return reply(Mcp::Result::Error(error));
						settle(reply, { { "ok", true } });
					});

				add("terrain", "Terrain",
					"Reads and changes the terrain's grid (the environment's terrain must be on). subdivide: twice the heights along each "
					"side, keeping the shape and the baked detail. patch_cells: split the mesh into square patches of this many grid cells "
					"for grid culling (0: one mesh). fit_culling_grid: the culling grid's cells on the patches, turned on. "
					"The answer: size, resolution, spacing, patches.",
					Schema({ { "subdivide", Prop("boolean", "Subdivide once") },
						{ "resolution", Prop("integer", "Heights along a side (resampled bilinearly, as Apply size), up to 4097") },
						{ "blend_resolution", Prop("integer", "Blend map texels along a side, up to 4096") },
						{ "patch_cells", Prop("integer", "Grid cells along a patch's side (0: one mesh)") },
						{ "fit_culling_grid", Prop("boolean", "Fit the culling grid to the patches and turn it on") },
						{ "wireframe", Prop("boolean", "Its triangles' edges drawn over it (colour: environment image.wireframeColor)") },
						{ "select_patch", Prop("integer", "The mesh patch the brush works on alone (-1: none). Patch p is at column p % side, row p / side, from -x, -z") },
						{ "refine", Prop("integer", "The selected patch's own grid: 1 (the main grid), 2, 4, 8 or 16 times finer") },
						{ "match_edges", Prop("boolean", "Make the patches' edges meet, sweeping from -x to +x and -z to +z") },
						{ "stroke", { { "type", "object" }, { "description",
							"A brush stroke held for a while: mode (raise, lower, smooth, flatten), x, z (world), radius, strength, seconds "
							"(default 0.5), hardness. Limited to the selected patch while one is" } } } }),
					false, [this, settle](const json& args, Mcp::Reply reply) {
						if (!raytracingScene->GetEnvironment().terrain || !raytracingScene->IsTerrainPlaced()) {
							return reply(Mcp::Result::Error("No terrain: turn on the environment's terrain first"));
						}
						auto& terrain = raytracingScene->GetTerrain();
						bool changed = false;
						std::string tooBig;
						const int wanted = args.value("resolution", terrain.settings.resolution) * (args.value("subdivide", false) ? 2 : 1)
							- (args.value("subdivide", false) ? 1 : 0);
						if (!raytracingScene->TerrainResolutionFits(wanted, tooBig)) return reply(Mcp::Result::Error(tooBig));
						if (args.contains("resolution") || args.contains("blend_resolution")) {
							terrain.Resize(args.value("resolution", terrain.settings.resolution), args.value("blend_resolution", terrain.settings.blendResolution));
							changed = true;
						}
						if (args.value("subdivide", false)) {
							std::string error;
							if (!terrain.Subdivide(error)) return reply(Mcp::Result::Error(error));
							changed = true;
						}
						if (args.contains("patch_cells")) {
							const int before = terrain.settings.meshPatchCells;
							terrain.SetMeshPatchCells(args.value("patch_cells", 0));
							changed = changed || terrain.settings.meshPatchCells != before;
						}
						if (args.value("fit_culling_grid", false)) {
							raytracingScene->FitCullingGridToTerrain();
						}
						if (args.contains("wireframe")) {
							terrain.settings.wireframe = args.value("wireframe", false);
							terrain.edits++;
						}
						if (args.contains("select_patch")) {
							terrain.selectedPatch = std::clamp(args.value("select_patch", -1), -1, terrain.MeshPatchCount() - 1);
						}
						if (args.contains("refine")) {
							if (!terrain.SelectionValid()) return reply(Mcp::Result::Error("Select a patch first (select_patch)"));
							const int factor = args.value("refine", 1);
							const int patch = terrain.selectedPatch;
							std::string why;
							if (factor > terrain.FactorOf(patch) && !raytracingScene->TerrainTrianglesFit(
								terrain.PatchTriangles(patch, factor) - terrain.PatchTriangles(patch, terrain.FactorOf(patch)), "Refining it", why)) {
								return reply(Mcp::Result::Error(why));
							}
							if (!terrain.RefinePatch(patch, factor, why)) return reply(Mcp::Result::Error(why));
							changed = true;
						}
						bool edited = false;
						if (args.value("match_edges", false)) {
							terrain.MatchPatchEdges();
							edited = true;
						}
						if (args.contains("stroke")) {
							const json& s = args["stroke"];
							Fox::Scene::TerrainBrush brush;
							const std::string mode = s.value("mode", std::string("raise"));
							brush.mode = mode == "lower" ? Fox::Scene::TerrainBrushMode::Lower : mode == "smooth" ? Fox::Scene::TerrainBrushMode::Smooth
								: mode == "flatten" ? Fox::Scene::TerrainBrushMode::Flatten : Fox::Scene::TerrainBrushMode::Raise;
							brush.radius = s.value("radius", brush.radius);
							brush.strength = s.value("strength", brush.strength);
							brush.hardness = s.value("hardness", brush.hardness);
							glm::vec3 point(s.value("x", 0.0f), 0.0f, s.value("z", 0.0f));
							if (!terrain.HeightAt(point.x, point.z, point.y)) return reply(Mcp::Result::Error("The stroke is off the terrain"));
							terrain.BeginStroke(point);
							const float seconds = std::clamp(s.value("seconds", 0.5f), 0.0f, 30.0f);
							for (float t = 0.0f; t < seconds; t += 1.0f / 60.0f) {
								terrain.ApplyBrush(brush, point, 1.0f / 60.0f);
							}
							terrain.EndStroke();
							edited = true;
						}
						if (edited && !changed) {
							raytracingScene->ApplyTerrainEdits(true);
						}
						const json result = { { "size", terrain.settings.size }, { "resolution", terrain.settings.resolution },
							{ "spacing", terrain.Spacing() }, { "patch_cells", terrain.settings.meshPatchCells },
							{ "patches", terrain.MeshPatchCount() }, { "detail_factor", terrain.settings.detailFactor },
							{ "detail_patches", terrain.GetDetailPatches().size() },
							{ "culling_grid", raytracingScene->GetEnvironment().cullingGrid.enabled },
							{ "wireframe", terrain.settings.wireframe }, { "selected_patch", terrain.selectedPatch },
							{ "selected_factor", terrain.SelectionValid() ? terrain.FactorOf(terrain.selectedPatch) : 0 },
							{ "refined_patches", terrain.GetFinePatches().size() }, { "triangles", terrain.TriangleCount() } };
						if (!changed) return reply(Mcp::Result::Text(result.dump(1, '\t')));
						raytracingScene->MarkStructureChanged();
						settle(reply, result);
					});


				add("time_of_day", "Time of day",
					"Reads and sets the time of day: the hour moves the sun (golden when low, a blue moon at night) and the sky darkens "
					"after sunset. Fields given change; the answer is the state now: hour, sun elevation and azimuth, daylight (0 night .. 1 day). "
					"More settings (latitude, season, moon, night sky): set_environment's timeOfDay.",
					Schema({ { "enabled", Prop("boolean", "The time of day lights the scene") },
						{ "hour", Prop("number", "0..24 (12: noon)") },
						{ "day_length", Prop("number", "Seconds of game time a whole day takes while playing (0: the hour stays)") },
						{ "run_in_editor", Prop("boolean", "Time passes in edit mode too") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						auto& day = raytracingScene->GetEnvironment().timeOfDay;
						if (args.contains("enabled")) day.enabled = args["enabled"].get<bool>();
						if (args.contains("hour")) day.hour = std::fmod(std::fmod(args["hour"].get<float>(), 24.0f) + 24.0f, 24.0f);
						if (args.contains("day_length")) day.dayLength = std::max(args["day_length"].get<float>(), 0.0f);
						if (args.contains("run_in_editor")) day.runInEditor = args["run_in_editor"].get<bool>();
						const bool changed = args.contains("enabled") || args.contains("hour") || args.contains("day_length") || args.contains("run_in_editor");
						const auto answer = [this]() {
							const auto& day = raytracingScene->GetEnvironment().timeOfDay;
							const auto& now = raytracingScene->GetDaylight();
							return json{ { "enabled", day.enabled }, { "hour", day.hour }, { "day_length", day.dayLength }, { "run_in_editor", day.runInEditor },
								{ "sun_elevation", now.sunElevation }, { "sun_azimuth", now.sunAzimuth }, { "daylight", now.daylight },
								{ "sky_brightness", now.skyScale }, { "moon", now.moon },
								{ "phase", !day.enabled ? "off" : now.daylight > 0.98f ? "day" : now.daylight < 0.02f ? "night" : now.sunElevation >= 0.0f ? "low sun" : "twilight" } };
						};
						if (!changed) return reply(Mcp::Result::Text(answer().dump(1, '\t')));
						// After a frame, so the sun and sky have followed the hour
						McpWait wait;
						wait.frames = 2;
						wait.done = [reply, answer](const std::string&) { reply(Mcp::Result::Text(answer().dump(1, '\t'))); };
						mcpWaits.push_back(std::move(wait));
					});

				// --- Entities ---

				add("list_entities", "List entities",
					"The scene's entities as a tree: id, name, world position and component types. Ids are how other tools name "
					"entities (names work too when unique). Ids change when the scene is loaded or play stops.",
					Schema({ { "root", ENTITY_REF }, { "depth", Prop("integer", "How many levels below the roots (or root) to show; default all") },
						{ "filter", Prop("string", "Only entities whose name contains this (any case), as a flat list") } }),
					true, [this, resolve, describe, replyJson](const json& args, Mcp::Reply reply) {
						auto& graph = raytracingScene->GetSceneGraph();
						const int depthLimit = args.value("depth", 1000);
						if (args.contains("filter") && args["filter"].is_string() && !args["filter"].get<std::string>().empty()) {
							const std::string needle = Lower(args["filter"].get<std::string>());
							json list = json::array();
							for (Entity e : graph.DepthFirst()) {
								if (Lower(graph.GetName(e)).find(needle) != std::string::npos) {
									json j = describe(e, true);
									const Entity parent = graph.GetParent(e);
									if (graph.IsValid(parent)) j["parent"] = graph.GetName(parent);
									list.push_back(j);
								}
							}
							return replyJson(reply, list);
						}
						std::function<json(Entity, int)> tree = [&](Entity e, int depth) {
							json j = describe(e, true);
							const auto& children = graph.GetChildren(e);
							if (!children.empty()) {
								if (depth >= depthLimit) {
									j["children_count"] = children.size();
								}
								else {
									json list = json::array();
									for (Entity child : children) list.push_back(tree(child, depth + 1));
									j["children"] = list;
								}
							}
							return j;
						};
						json list = json::array();
						if (args.contains("root") && !args["root"].is_null()) {
							Entity root;
							if (!resolve(args, "root", root, reply)) return;
							list.push_back(tree(root, 0));
						}
						else {
							for (Entity e : graph.GetRoots()) list.push_back(tree(e, 1));
						}
						replyJson(reply, list);
					});

				add("get_entity", "Get entity",
					"Everything about an entity: name, active, parent, children, world transform and all its components as JSON "
					"(the same JSON set_component takes).",
					Schema({ { "entity", ENTITY_REF } }, { "entity" }), true,
					[this, resolve, replyJson](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						json j = { { "id", IdOf(e) }, { "name", graph.GetName(e) }, { "active", graph.IsActive(e) },
							{ "active_in_hierarchy", graph.IsActiveInGame(e) }, { "hidden", graph.IsHiddenInEditor(e) } };
						const Entity parent = graph.GetParent(e);
						j["parent"] = graph.IsValid(parent) ? json({ { "id", IdOf(parent) }, { "name", graph.GetName(parent) } }) : json(nullptr);
						json children = json::array();
						for (Entity c : graph.GetChildren(e)) children.push_back({ { "id", IdOf(c) }, { "name", graph.GetName(c) } });
						j["children"] = children;
						if (graph.HasTransform(e)) {
							const auto world = graph.GetWorldTransform(e);
							j["world_transform"] = { { "position", Vec(world.position) }, { "rotation", Vec(glm::degrees(glm::eulerAngles(world.rotation))) },
								{ "scale", Vec(world.scale) } };
						}
						j["components"] = json::parse(scene.GetComponentsJson(e));
						if (scene.IsRigged(e)) {
							Fox::Scene::RayTracing::MainRayTracingScene::AnimatorState state;
							if (scene.GetAnimatorState(e, state)) {
								j["animation_playing"] = state.clip;
							}
							const auto morphs = scene.GetMorphTargetNames(e);
							if (!morphs.empty()) j["morph_targets"] = morphs;
							j["joint_count"] = scene.GetJointNames(e).size();
						}
						if (scene.PrefabRootOf(e) == e) j["prefab_overrides"] = scene.GetPrefabOverrides(e);
						replyJson(reply, j);
					});

				add("describe_component", "Describe component",
					"A component type's fields with their default values, as JSON (what set_component takes). Without component: "
					"the component types there are.",
					Schema({ { "component", Prop("string", "A component type: transform, mesh, light, physics, script, animator, ik, morph, sound, "
						"camera, navAgent, water, particles, cloth, text, sprite, ... (get_scene_info lists them)") } }), true,
					[replyJson](const json& args, Mcp::Reply reply) {
						const std::string key = args.value("component", "");
						if (key.empty()) {
							return replyJson(reply, { { "component_types", Scene::GetComponentKeys() },
								{ "notes", "mesh.type is model (file: a .glb/.gltf in Models), sphere, cube, plane, cylinder, cone or tree. "
									"A model or shape mesh takes \"detail\": { iterations (0-8, each splits every triangle in four), smoothing (0-1), "
									"strength (metres, lowest to highest), heightMap (image; empty: a model's normal maps), midlevel, tiling } "
									"(bake_surface_detail writes it into a model file). light.type: directional, point, spot, area. "
									"physics.motion: 0 static, 1 dynamic, 2 kinematic. A script component lists C# classes with their fields." } });
						}
						std::string error;
						const std::string text = Scene::GetDefaultComponentJson(key, error);
						reply(text.empty() ? Mcp::Result::Error(error) : Mcp::Result::Json(text));
					});

				add("create_entity", "Create entity",
					"Makes a new entity with a name, a place and any components (JSON by component type, as describe_component and "
					"get_entity show them). Returns its id.",
					Schema({ { "name", Prop("string", "Its name") }, { "parent", ENTITY_REF },
						{ "position", Vec3Prop("World position (metres)") }, { "rotation", Vec3Prop("Euler angles, degrees") },
						{ "scale", Vec3Prop("Scale (default 1 1 1)") },
						{ "components", { { "type", "object" }, { "description", "Components by type, e.g. { \"mesh\": { \"type\": \"model\", \"file\": \"Models/box.glb\" }, \"physics\": { \"motion\": 1 } }" } } },
						{ "select", Prop("boolean", "Select it in the editor (default true)") } }, { "name" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						Entity parent;
						if (args.contains("parent") && !args["parent"].is_null() && !resolve(args, "parent", parent, reply)) return;
						const Entity e = graph.CreateEntity(args.value("name", std::string("Entity")), parent);
						Fox::Scene::Transform transform;
						ReadVec(args, "position", transform.position);
						glm::vec3 euler(0.0f);
						if (ReadVec(args, "rotation", euler)) transform.rotation = glm::quat(glm::radians(euler));
						ReadVec(args, "scale", transform.scale);
						graph.SetWorldTransform(e, transform);
						std::string problems;
						bool rebuild = false;
						if (args.contains("components") && args["components"].is_object()) {
							for (auto& [key, value] : args["components"].items()) {
								std::string error;
								if (!scene.SetComponentJson(e, key, value.dump(), error)) problems += error + "\n";
								rebuild = rebuild || key != "transform";
							}
						}
						if (args.value("select", true)) gizmo.Select(e);
						json result = { { "id", IdOf(e) }, { "name", graph.GetName(e) } };
						if (!problems.empty()) result["problems"] = problems;
						if (rebuild) settle(reply, result);
						else reply(Mcp::Result::Text(result.dump(1, '\t')));
					});

				add("update_entity", "Update entity",
					"Renames, turns on or off, re-parents and moves an entity. Only what is given changes.",
					Schema({ { "entity", ENTITY_REF }, { "name", Prop("string", "New name") }, { "active", Prop("boolean", "On or off (off: hidden, no physics, no scripts)") },
						{ "hidden", Prop("boolean", "Hidden while editing only, with everything under it, e.g. a UI in the way of the view (the eye in the Hierarchy). Not saved; the game shows it") },
						{ "parent", { { "type", { "integer", "string", "null" } }, { "description", "New parent (id or name); null: a root" } } },
						{ "position", Vec3Prop("Position (metres)") }, { "rotation", Vec3Prop("Euler angles, degrees") }, { "scale", Vec3Prop("Scale") },
						{ "local", Prop("boolean", "position, rotation and scale are relative to the parent (default false: world)") } }, { "entity" }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& graph = raytracingScene->GetSceneGraph();
						if (args.contains("name") && args["name"].is_string()) graph.SetName(e, args["name"].get<std::string>());
						if (args.contains("active") && args["active"].is_boolean()) {
							graph.SetActive(e, args["active"].get<bool>());
							raytracingScene->MarkStructureChanged();
						}
						if (args.contains("hidden") && args["hidden"].is_boolean()) graph.SetHiddenInEditor(e, args["hidden"].get<bool>());
						if (args.contains("parent")) {
							Entity parent;
							if (!args["parent"].is_null() && !(args["parent"].is_string() && args["parent"].get<std::string>().empty())) {
								if (!resolve(args, "parent", parent, reply)) return;
							}
							if (!graph.SetParent(e, parent, true)) return reply(Mcp::Result::Error("Cannot put it there (under itself?)"));
						}
						const bool local = args.value("local", false);
						if (graph.HasTransform(e) && (args.contains("position") || args.contains("rotation") || args.contains("scale"))) {
							Fox::Scene::Transform transform = local ? graph.GetLocalTransform(e) : graph.GetWorldTransform(e);
							ReadVec(args, "position", transform.position);
							glm::vec3 euler;
							if (ReadVec(args, "rotation", euler)) transform.rotation = glm::quat(glm::radians(euler));
							ReadVec(args, "scale", transform.scale);
							if (local) graph.SetLocalTransform(e, transform);
							else graph.SetWorldTransform(e, transform);
						}
						graph.UpdateTransforms();
						const auto world = graph.HasTransform(e) ? graph.GetWorldTransform(e) : Fox::Scene::Transform{};
						reply(Mcp::Result::Text(json({ { "id", IdOf(e) }, { "name", graph.GetName(e) }, { "position", Vec(world.position) } }).dump()));
					});

				add("set_component", "Set component",
					"Gives an entity a component, or changes the one it has: the fields given are merged into it (nested objects "
					"too; arrays are replaced). describe_component shows the fields. The scene is rebuilt to show it.",
					Schema({ { "entity", ENTITY_REF }, { "component", Prop("string", "The component type (mesh, light, physics, script, ...)") },
						{ "value", { { "type", "object" }, { "description", "Its fields (JSON as get_entity shows)" } } },
						{ "replace", Prop("boolean", "true: value is the whole component (fields left out get their defaults)") } },
						{ "entity", "component", "value" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						const std::string key = args.value("component", "");
						json value = json::object();
						if (!args.value("replace", false)) {
							const json all = json::parse(scene.GetComponentsJson(e));
							if (all.contains(key)) value = all[key];
						}
						value.merge_patch(args.value("value", json::object()));
						std::string error;
						if (!scene.SetComponentJson(e, key, value.dump(), error)) return reply(Mcp::Result::Error(error));
						json result = { { "id", IdOf(e) }, { "component", key }, { "value", json::parse(scene.GetComponentsJson(e)).value(key, json()) } };
						if (!error.empty()) result["warning"] = error;
						if (key == "transform") reply(Mcp::Result::Text(result.dump(1, '\t')));
						else settle(reply, result);
					});

				add("remove_component", "Remove component", "Takes a component off an entity.",
					Schema({ { "entity", ENTITY_REF }, { "component", Prop("string", "The component type") } }, { "entity", "component" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						std::string error;
						if (!raytracingScene->RemoveComponentJson(e, args.value("component", ""), error)) return reply(Mcp::Result::Error(error));
						settle(reply, { { "removed", args.value("component", "") } });
					});

				add("delete_entity", "Delete entity", "Deletes an entity and everything below it.",
					Schema({ { "entity", ENTITY_REF } }, { "entity" }), false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						const std::string name = raytracingScene->GetSceneGraph().GetName(e);
						if (gizmo.GetSelected() == e || raytracingScene->GetSceneGraph().IsAncestorOf(e, gizmo.GetSelected())) gizmo.Select({});
						raytracingScene->DestroyEntity(e);
						settle(reply, { { "deleted", name } });
					});

				add("duplicate_entity", "Duplicate entity", "Copies an entity with everything below it, beside the original. Returns the copy's id.",
					Schema({ { "entity", ENTITY_REF }, { "position", Vec3Prop("Where the copy goes (world); default where the original is") } }, { "entity" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& graph = raytracingScene->GetSceneGraph();
						const Entity copy = raytracingScene->DuplicateEntity(e);
						glm::vec3 position;
						if (graph.IsValid(copy) && graph.HasTransform(copy) && ReadVec(args, "position", position)) {
							auto transform = graph.GetWorldTransform(copy);
							transform.position = position;
							graph.SetWorldTransform(copy, transform);
						}
						gizmo.Select(copy);
						settle(reply, { { "id", IdOf(copy) }, { "name", graph.GetName(copy) } });
					});

				add("add_model", "Add model",
					"Places a 3D model (a .glb or .gltf file, e.g. from list_files Models) as a new entity. Rigged models can then get "
					"an animator component to play their clips.",
					Schema({ { "file", Prop("string", "The model file, relative to the project folder (Models/...)") },
						{ "position", Vec3Prop("World position; default on the ground in front of the editor camera") },
						{ "name", Prop("string", "Its name (default the file's)") }, { "parent", ENTITY_REF } }, { "file" }),
					false, [this, resolve, settle, camera](const json& args, Mcp::Reply reply) {
						const std::string file = args.value("file", "");
						std::filesystem::path path;
						std::string error;
						if (!ProjectPath(file, path, error)) return reply(Mcp::Result::Error(error));
						if (!std::filesystem::exists(path) && !Fox::Core::Project::Exists(file)) return reply(Mcp::Result::Error("No such file: " + file));
						Entity parent;
						if (args.contains("parent") && !args["parent"].is_null() && !resolve(args, "parent", parent, reply)) return;
						glm::vec3 position;
						if (!ReadVec(args, "position", position)) {
							auto cam = camera();
							glm::vec3 forward = cam->GetForward();
							forward.y = 0.0f;
							forward = glm::dot(forward, forward) > 1e-6f ? glm::normalize(forward) : glm::vec3(1.0f, 0.0f, 0.0f);
							position = cam->GetPosition() + forward * 12.0f;
							position.y = raytracingScene->GetGroundHeightAt(position.x, position.z);
						}
						const Entity e = raytracingScene->AddModel(RelativeToProject(path), false, position, parent);
						if (args.contains("name") && args["name"].is_string()) raytracingScene->GetSceneGraph().SetName(e, args["name"].get<std::string>());
						gizmo.Select(e);
						settle(reply, { { "id", IdOf(e) }, { "name", raytracingScene->GetSceneGraph().GetName(e) }, { "position", Vec(position) } });
					});

				add("select_entity", "Select entity", "Selects an entity in the editor (the Inspector shows it), or nothing.",
					Schema({ { "entity", { { "type", { "integer", "string", "null" } }, { "description", "Id or name; null: nothing" } } } }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (args.contains("entity") && !args["entity"].is_null()) {
							if (!resolve(args, "entity", e, reply)) return;
						}
						gizmo.Select(e);
						reply(Mcp::Result::Text(e.IsNull() ? "Nothing selected" : "Selected " + raytracingScene->GetSceneGraph().GetName(e)));
					});

				add("set_editor_camera", "Move editor camera",
					"Moves the editor's camera (what screenshot shows when the game camera is not looked through): to a position "
					"looking at a point, or to look at an entity from a distance.",
					Schema({ { "position", Vec3Prop("Where the camera is") }, { "target", Vec3Prop("The point it looks at") },
						{ "entity", ENTITY_REF }, { "distance", Prop("number", "With entity: how far from it (default 6 m)") },
						{ "direction", Vec3Prop("With entity: the way the camera looks (default down at it from the front-side)") } }),
					false, [this, resolve, camera](const json& args, Mcp::Reply reply) {
						auto cam = camera();
						glm::vec3 position = cam->GetPosition(), target = position + cam->GetForward();
						if (args.contains("entity") && !args["entity"].is_null()) {
							Entity e;
							if (!resolve(args, "entity", e, reply)) return;
							target = glm::vec3(raytracingScene->GetSceneGraph().GetWorldMatrix(e)[3]);
							glm::vec3 direction(-0.55f, -0.4f, -0.75f);
							ReadVec(args, "direction", direction);
							if (glm::dot(direction, direction) < 1e-6f) direction = glm::vec3(0.0f, -0.4f, -1.0f);
							position = target - glm::normalize(direction) * args.value("distance", 6.0f);
						}
						ReadVec(args, "position", position);
						ReadVec(args, "target", target);
						if (glm::distance(position, target) < 1e-4f) target = position + glm::vec3(0.0f, 0.0f, -1.0f);
						cam->SetPosition(position);
						cam->SetCameraTarget(target);
						if (raytracingScene->IsPlaying() && LooksThroughGameCamera()) cameraEjected = true; // A free camera while playing
						ResetHistory();
						reply(Mcp::Result::Text(json({ { "position", Vec(position) }, { "target", Vec(target) } }).dump()));
					});

				// --- Prefabs ---

				add("list_prefabs", "List prefabs", "The prefab files (Prefabs/*.prefab.json) and how many instances each has in the scene.",
					Schema(), true, [this, replyJson](const json&, Mcp::Reply reply) {
						json list = json::array();
						for (const std::string& file : raytracingScene->ListPrefabs()) {
							list.push_back({ { "file", file }, { "instances", raytracingScene->CountPrefabInstances(file) } });
						}
						replyJson(reply, list);
					});

				add("instantiate_prefab", "Instantiate prefab", "Places an instance of a prefab. Returns its id.",
					Schema({ { "file", Prop("string", "The prefab file (Prefabs/Name.prefab.json)") }, { "position", Vec3Prop("World position") },
						{ "parent", ENTITY_REF } }, { "file", "position" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity parent;
						if (args.contains("parent") && !args["parent"].is_null() && !resolve(args, "parent", parent, reply)) return;
						glm::vec3 position(0.0f);
						ReadVec(args, "position", position);
						std::string error;
						const Entity e = raytracingScene->InstantiatePrefab(args.value("file", ""), position, parent, error);
						if (e.IsNull()) return reply(Mcp::Result::Error(error.empty() ? "Could not instantiate it" : error));
						gizmo.Select(e);
						settle(reply, { { "id", IdOf(e) }, { "name", raytracingScene->GetSceneGraph().GetName(e) } });
					});

				add("create_prefab", "Create prefab",
					"Saves an entity and everything below it as a prefab file; the entity becomes its first instance.",
					Schema({ { "entity", ENTITY_REF }, { "name", Prop("string", "The prefab's name (default the entity's)") } }, { "entity" }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						std::string file, error;
						if (!raytracingScene->CreatePrefab(e, args.value("name", raytracingScene->GetSceneGraph().GetName(e)), file, error)) {
							return reply(Mcp::Result::Error(error));
						}
						reply(Mcp::Result::Text("Saved " + file));
					});

				// --- Play ---

				add("play", "Play",
					"Starts the game (as F5 does) on a copy of the scene: physics, scripts, animation, navigation run. What changes "
					"while playing is undone by stop. Use wait, press_keys and screenshot to see what happens.",
					Schema(), false, [this](const json&, Mcp::Reply reply) {
						if (raytracingScene->IsPlaying()) return reply(Mcp::Result::Text("Already playing"));
						Defer([this, reply]() mutable {
							if (!raytracingScene->IsPlaying()) TogglePlay();
							if (!raytracingScene->IsPlaying()) {
								const auto lines = Fox::Editor::Log::Recent(3, "Play:");
								reply(Mcp::Result::Error("Play did not start" + (lines.empty() ? std::string() : ": " + lines.back())));
								return;
							}
							reply(Mcp::Result::Text(std::string("Playing") + (raytracingScene->FindGameCamera() ? " (looking through the game camera)" : "")));
						});
					});

				add("stop", "Stop", "Stops the game; the scene goes back to how it was before play.",
					Schema(), false, [this](const json&, Mcp::Reply reply) {
						if (!raytracingScene->IsPlaying()) return reply(Mcp::Result::Text("Not playing"));
						Defer([this, reply]() mutable {
							if (raytracingScene->IsPlaying()) TogglePlay();
							reply(Mcp::Result::Text("Stopped"));
						});
					});

				add("set_play_state", "Pause / speed / step",
					"While playing: pause or resume, set the game speed, or step some frames (1/60 s each, then paused).",
					Schema({ { "paused", Prop("boolean", "Pause (true) or resume") }, { "time_scale", Prop("number", "Game speed (1 normal, 0..16)") },
						{ "step_frames", Prop("integer", "Step this many frames, then stay paused") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						auto& scene = *raytracingScene;
						if (!scene.IsPlaying()) return reply(Mcp::Result::Error("The game is not playing (play first)"));
						if (args.contains("time_scale")) scene.SetTimeScale(args["time_scale"].get<float>());
						if (args.contains("paused")) scene.SetPaused(args["paused"].get<bool>());
						const int steps = std::clamp(args.value("step_frames", 0), 0, 600);
						for (int i = 0; i < steps; i++) scene.StepFrame();
						const auto& clock = scene.GetClock();
						reply(Mcp::Result::Text(json({ { "time", clock.time }, { "paused", clock.paused }, { "time_scale", clock.timeScale } }).dump()));
					});

				add("wait", "Wait",
					"Lets the editor run for a while (the game too, while playing) before replying: to let things happen before a "
					"screenshot or get_entity. Replies with the game's time.",
					Schema({ { "seconds", Prop("number", "Real seconds to wait (up to 60)") }, { "frames", Prop("integer", "Or at least this many frames") } }),
					true, [this](const json& args, Mcp::Reply reply) {
						McpWait wait;
						wait.seconds = std::clamp(args.value("seconds", 0.0), 0.0, 60.0);
						wait.frames = std::clamp(args.value("frames", wait.seconds > 0.0 ? 0 : 1), 0, 3600);
						wait.done = [this, reply](const std::string&) mutable {
							json state = { { "playing", raytracingScene->IsPlaying() } };
							if (raytracingScene->IsPlaying()) state["game_time"] = raytracingScene->GetClock().time;
							reply(Mcp::Result::Text(state.dump()));
						};
						mcpWaits.push_back(std::move(wait));
					});

				add("press_keys", "Press keys",
					"Holds keys down for the game's scripts (Fox.Input and the input actions) as if the player pressed them, for "
					"seconds (default a short tap), then lets go. Replies once they are let go. Key names as SDL names them: "
					"W, A, S, D, Space, Return, Escape, Left Shift, Left Ctrl, Up, Down, Left, Right, E, 1, F...",
					Schema({ { "keys", { { "type", "array" }, { "items", { { "type", "string" } } }, { "description", "Key names, held together" } } },
						{ "seconds", Prop("number", "How long they are held (default 0.1, up to 30)") } }, { "keys" }),
					false, [this](const json& args, Mcp::Reply reply) {
						std::vector<int> codes;
						std::string unknown;
						for (const json& key : args.value("keys", json::array())) {
							if (!key.is_string()) continue;
							const SDL_Scancode code = SDL_GetScancodeFromName(key.get<std::string>().c_str());
							if (code == SDL_SCANCODE_UNKNOWN) unknown += (unknown.empty() ? "" : ", ") + key.get<std::string>();
							else codes.push_back(static_cast<int>(code));
						}
						if (!unknown.empty()) return reply(Mcp::Result::Error("Unknown key names: " + unknown));
						if (codes.empty()) return reply(Mcp::Result::Error("No keys given"));
						const float seconds = std::clamp(args.value("seconds", 0.1f), 0.0f, 30.0f);
						for (int code : codes) {
							mcpKeys[code] = std::max(mcpKeys[code], seconds);
						}
						McpWait wait;
						wait.seconds = seconds + 0.05;
						wait.frames = 2;
						wait.done = [this, reply](const std::string&) mutable {
							reply(Mcp::Result::Text(raytracingScene->IsPlaying() ? "Pressed and released" : "Pressed (the game is not playing: only play mode scripts read keys)"));
						};
						mcpWaits.push_back(std::move(wait));
					});

				add("screenshot", "Screenshot",
					"A picture of what the editor shows: the game's view (through the game camera while playing) with the game's UI. "
					"Editor windows are left out unless editor_windows is true.",
					Schema({ { "max_width", Prop("integer", "Largest width in pixels (default 1280; smaller is cheaper)") },
						{ "editor_windows", Prop("boolean", "Include the editor's windows and gizmos (default false)") },
						{ "wait_frames", Prop("integer", "Frames to let pass first, so changes show (default 3)") } }),
					true, [this](const json& args, Mcp::Reply reply) {
						if (!screenshotSupported) {
							return reply(Mcp::Result::Error("This display cannot be copied from (its swapchain images do not allow it)"));
						}
						McpShot shot;
						shot.reply = reply;
						shot.maxWidth = std::clamp(args.value("max_width", 1280), 64, 4096);
						shot.editorWindows = args.value("editor_windows", false);
						shot.framesLeft = std::clamp(args.value("wait_frames", 3), 0, 600);
						mcpShots.push_back(std::move(shot));
					});

				// --- Scripts ---

				add("list_scripts", "List scripts",
					"The C# script classes (Scripts/*.cs) that compiled, their public fields (set per entity in add_script) and "
					"compile errors, and the script files.",
					Schema(), true, [this, replyJson](const json&, Mcp::Reply reply) {
						auto* scripts = raytracingScene->GetScripts();
						json result = json::object();
						if (!scripts) {
							result["unavailable"] = raytracingScene->GetScriptsError();
						}
						else {
							try {
								result = json::parse(scripts->GetInfo());
							}
							catch (...) {
								result["info"] = scripts->GetInfo();
							}
						}
						json files = json::array();
						std::error_code failed;
						for (const auto& entry : std::filesystem::directory_iterator("Scripts", failed)) {
							if (entry.path().extension() == ".cs") files.push_back("Scripts/" + entry.path().filename().string());
						}
						result["files"] = files;
						replyJson(reply, result);
					});

				add("write_script", "Write script",
					"Saves a C# script (Scripts/<name>.cs) and compiles the scripts again: replies with compile errors, if any. A "
					"script is a class deriving Fox.Script (using Fox;) with OnStart(), OnUpdate(float deltaTime) and event methods "
					"(OnCollisionEnter, OnTriggerEnter, OnCutsceneEvent, ...); public fields show in the editor. Read an existing "
					"script (read_file Scripts/...) for the API in use, and Scripting/FoxScripting/Engine.cs for all of it. Other scenes: "
					"Scene.Load(\"level2\", at: \"Entrance\", keep: true) goes on there, Scene.Keep(Entity) brings an entity along, "
					"GameData.Set/Get hold values across scenes, OnSceneChanged(string scene) tells a script that came along.",
					Schema({ { "name", Prop("string", "The file's name without .cs (usually the class name)") },
						{ "source", Prop("string", "The whole C# source") } }, { "name", "source" }),
					false, [this, replyJson](const json& args, Mcp::Reply reply) {
						std::string name = args.value("name", "");
						if (name.size() > 3 && name.substr(name.size() - 3) == ".cs") name.resize(name.size() - 3);
						if (name.empty() || name.find_first_of("/\\:.") != std::string::npos) {
							return reply(Mcp::Result::Error("name is a file name without folders, e.g. PlayerController"));
						}
						std::filesystem::create_directories("Scripts");
						const std::string file = "Scripts/" + name + ".cs";
						{
							std::ofstream out(file, std::ios::binary);
							if (!out) return reply(Mcp::Result::Error("Cannot write " + file));
							out << args.value("source", "");
						}
						auto* scripts = raytracingScene->GetScripts();
						if (!scripts) return reply(Mcp::Result::Text("Saved " + file + ", but scripts are not available: " + raytracingScene->GetScriptsError()));
						scripts->Reload();
						json result = { { "saved", file } };
						try {
							const json info = json::parse(scripts->GetInfo());
							result["errors"] = info.value("errors", json::array());
							json classes = json::array();
							for (const json& c : info.value("classes", json::array())) classes.push_back(c.is_object() ? json(c.value("name", c.dump())) : c);
							result["classes"] = classes;
						}
						catch (...) {}
						replyJson(reply, result);
					});

				add("reload_scripts", "Reload scripts", "Compiles the scripts again (as saving one does) and replies with errors, if any.",
					Schema(), false, [this, replyJson](const json&, Mcp::Reply reply) {
						auto* scripts = raytracingScene->GetScripts();
						if (!scripts) return reply(Mcp::Result::Error("Scripts are not available: " + raytracingScene->GetScriptsError()));
						scripts->Reload();
						try {
							replyJson(reply, { { "errors", json::parse(scripts->GetInfo()).value("errors", json::array()) } });
						}
						catch (...) {
							reply(Mcp::Result::Text("Reloaded"));
						}
					});

				add("add_script", "Add script",
					"Attaches a script class to an entity (its script component lists it), with values for its public fields.",
					Schema({ { "entity", ENTITY_REF }, { "class", Prop("string", "The class name (list_scripts)") },
						{ "fields", { { "type", "object" }, { "description", "Field values by field name (numbers, text, true/false, [x, y, z])" } } } },
						{ "entity", "class" }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& registry = raytracingScene->GetSceneGraph().GetRegistry();
						auto* component = registry.TryGet<Fox::Scene::ScriptComponent>(e);
						if (!component) component = &registry.Add<Fox::Scene::ScriptComponent>(e);
						Fox::Scene::ScriptComponent::Entry entry;
						entry.className = args.value("class", "");
						if (entry.className.empty()) return reply(Mcp::Result::Error("class is needed"));
						const json fields = args.value("fields", json::object()); // Kept: items() refers to it
						for (auto& [key, value] : fields.items()) {
							entry.fields[key] = FieldText(value);
						}
						auto existing = std::find_if(component->scripts.begin(), component->scripts.end(),
							[&](const auto& s) { return s.className == entry.className; });
						if (existing != component->scripts.end()) {
							for (auto& [key, value] : entry.fields) existing->fields[key] = value;
							return reply(Mcp::Result::Text(entry.className + " was already on it: its fields were updated"));
						}
						component->scripts.push_back(std::move(entry));
						std::string note;
						if (auto* scripts = raytracingScene->GetScripts()) {
							const std::string info = scripts->GetInfo();
							if (info.find("\"" + args.value("class", "") + "\"") == std::string::npos) note = " (no compiled class of that name yet: list_scripts)";
						}
						reply(Mcp::Result::Text("Added " + args.value("class", "") + note));
					});

				// --- Cutscenes and camera paths ---

				add("get_cutscenes", "Get cutscenes",
					"The scene's cutscenes as JSON: each has a name, duration, settings (letterbox, fades, skippable, playOnStart), "
					"camera keys (time, position, target, fov, cut, ease, lookAt entity, path) and events (time, type: animation, "
					"stopAnimation, walkTo, moveTo, teleport, lookAt, stopLooking, morph, sound, stopSound, subtitle, show, hide, script).",
					Schema(), true, [this](const json&, Mcp::Reply reply) {
						std::string error;
						reply(Mcp::Result::Json(raytracingScene->GetSectionJson("cutscenes", error)));
					});

				add("set_cutscene", "Set cutscene",
					"Adds a cutscene, or replaces the one of the same name (the JSON as get_cutscenes shows one).",
					Schema({ { "cutscene", { { "type", "object" }, { "description", "The cutscene: { \"name\": ..., \"duration\": ..., \"camera\": [...], \"events\": [...] }" } } } },
						{ "cutscene" }),
					false, [this](const json& args, Mcp::Reply reply) {
						const json cutscene = args.value("cutscene", json::object());
						const std::string name = cutscene.value("name", "");
						if (name.empty()) return reply(Mcp::Result::Error("The cutscene needs a name"));
						std::string error;
						json all = json::parse(raytracingScene->GetSectionJson("cutscenes", error));
						bool replaced = false;
						for (json& c : all) {
							if (c.value("name", "") == name) {
								c = cutscene;
								replaced = true;
							}
						}
						if (!replaced) all.push_back(cutscene);
						if (!raytracingScene->SetSectionJson("cutscenes", all.dump(), error)) return reply(Mcp::Result::Error(error));
						reply(Mcp::Result::Text((replaced ? "Replaced " : "Added ") + name));
					});

				add("delete_cutscene", "Delete cutscene", "Removes a cutscene.",
					Schema({ { "name", Prop("string", "Its name") } }, { "name" }), false, [this](const json& args, Mcp::Reply reply) {
						std::string error;
						json all = json::parse(raytracingScene->GetSectionJson("cutscenes", error));
						const size_t before = all.size();
						json kept = json::array();
						for (const json& c : all) {
							if (c.value("name", "") != args.value("name", "")) kept.push_back(c);
						}
						if (kept.size() == before) return reply(Mcp::Result::Error("No cutscene named " + args.value("name", "")));
						raytracingScene->SetSectionJson("cutscenes", kept.dump(), error);
						reply(Mcp::Result::Text("Deleted"));
					});

				add("cutscene_control", "Play / stop cutscene",
					"Plays a cutscene (the game must be playing: play first), or stops, skips, pauses or resumes the one playing.",
					Schema({ { "action", { { "type", "string" }, { "enum", { "play", "stop", "skip", "pause", "resume" } } } },
						{ "name", Prop("string", "With play: the cutscene") } }, { "action" }),
					false, [this](const json& args, Mcp::Reply reply) {
						auto& scene = *raytracingScene;
						const std::string action = args.value("action", "");
						if (action == "play") {
							const int index = scene.FindCutscene(args.value("name", ""));
							if (index < 0) return reply(Mcp::Result::Error("No cutscene named " + args.value("name", "")));
							if (!scene.PlayCutscene(index)) return reply(Mcp::Result::Error("Cutscenes play only while the game plays: play first"));
							return reply(Mcp::Result::Text("Playing " + args.value("name", "")));
						}
						if (!scene.IsCutscenePlaying()) return reply(Mcp::Result::Error("No cutscene is playing"));
						if (action == "stop") scene.StopCutscene();
						else if (action == "skip") scene.SkipCutscene();
						else if (action == "pause") scene.PauseCutscene(true);
						else if (action == "resume") scene.PauseCutscene(false);
						else return reply(Mcp::Result::Error("action: play, stop, skip, pause or resume"));
						reply(Mcp::Result::Text("Done"));
					});

				add("get_camera_paths", "Get camera paths", "The scene's camera paths (flights through keys) as JSON.",
					Schema(), true, [this](const json&, Mcp::Reply reply) {
						std::string error;
						reply(Mcp::Result::Json(raytracingScene->GetSectionJson("cameraPaths", error)));
					});

				add("set_camera_paths", "Set camera paths", "Replaces the scene's camera paths (JSON as get_camera_paths shows).",
					Schema({ { "paths", { { "type", "array" }, { "items", { { "type", "object" } } } } } }, { "paths" }),
					false, [this](const json& args, Mcp::Reply reply) {
						std::string error;
						if (!raytracingScene->SetSectionJson("cameraPaths", args.value("paths", json::array()).dump(), error)) return reply(Mcp::Result::Error(error));
						reply(Mcp::Result::Text("Done"));
					});

				// --- Files ---

				add("list_files", "List files",
					"Files of the project folder: models (Models), scenes (Scenes), scripts (Scripts), prefabs (Prefabs), sounds "
					"(Sounds), textures (Textures), animations (Animations), fonts (Fonts) and settings (Settings).",
					Schema({ { "folder", Prop("string", "A folder, relative to the project folder (default: the folders above)") },
						{ "pattern", Prop("string", "Only names containing this (any case), e.g. .glb") },
						{ "recursive", Prop("boolean", "Look in folders inside it too (default true)") } }),
					true, [replyJson](const json& args, Mcp::Reply reply) {
						namespace fs = std::filesystem;
						const std::string folder = args.value("folder", "");
						const std::string pattern = Lower(args.value("pattern", ""));
						const bool recursive = args.value("recursive", true);
						std::vector<std::string> folders;
						if (folder.empty()) {
							folders = { "Models", "Scenes", "Scripts", "Prefabs", "Sounds", "Textures", "Animations", "Fonts", "Settings" };
						}
						else {
							folders = { folder };
						}
						json result = json::object();
						size_t total = 0;
						for (const std::string& f : folders) {
							fs::path path;
							std::string error;
							if (!ProjectPath(f, path, error)) return reply(Mcp::Result::Error(error));
							std::error_code failed;
							const std::string relativeFolder = RelativeToProject(path);
							if (!fs::is_directory(path, failed) && !fs::is_directory(Fox::Core::Project::EnginePath(relativeFolder), failed)) {
								if (!folder.empty()) return reply(Mcp::Result::Error("No such folder: " + f));
								continue;
							}
							// The project's files and the engine's built-in ones (the project's where both have one)
							json files = json::array();
							for (const std::string& relative : Fox::Core::Project::ListFiles(relativeFolder, recursive)) {
								if (total >= 2000) break;
								if (!pattern.empty() && Lower(relative).find(pattern) == std::string::npos) continue;
								// Blender's backups and editor caches are noise
								const std::string extension = Lower(fs::path(relative).extension().string());
								if (extension.rfind(".blend1", 0) == 0) continue;
								files.push_back(relative);
								total++;
							}
							if (!files.empty()) result[f] = files;
						}
						if (total >= 2000) result["note"] = "Only the first 2000 files: narrow it with folder or pattern";
						replyJson(reply, result);
					});

				add("read_file", "Read file", "A text file of the project folder (a script, a scene, a prefab, settings, ...), up to 1 MB.",
					Schema({ { "path", Prop("string", "Relative to the project folder") } }, { "path" }), true,
					[](const json& args, Mcp::Reply reply) {
						std::filesystem::path path;
						std::string error;
						if (!ProjectPath(args.value("path", ""), path, error)) return reply(Mcp::Result::Error(error));
						std::ifstream in(path, std::ios::binary);
						if (!in) in.open(std::filesystem::path(Fox::Core::Project::Resolve(RelativeToProject(path))), std::ios::binary); // The engine's
						if (!in) return reply(Mcp::Result::Error("Cannot read " + args.value("path", "")));
						std::string text((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
						if (text.size() > (1u << 20)) return reply(Mcp::Result::Error("Larger than 1 MB"));
						if (text.find('\0') != std::string::npos) return reply(Mcp::Result::Error("Not a text file"));
						if (text.size() >= 3 && static_cast<unsigned char>(text[0]) == 0xEF) text.erase(0, 3); // A BOM
						reply(Mcp::Result::Text(text));
					});

				add("write_file", "Write file",
					"Writes a text file in the project folder: a scene, a prefab, settings (.json), a script (.cs; write_script also "
					"compiles), notes (.txt, .md). Scene files open with open_scene.",
					Schema({ { "path", Prop("string", "Relative to the project folder") }, { "content", Prop("string", "The whole text") } }, { "path", "content" }),
					false, [](const json& args, Mcp::Reply reply) {
						std::filesystem::path path;
						std::string error;
						if (!ProjectPath(args.value("path", ""), path, error)) return reply(Mcp::Result::Error(error));
						const std::string extension = Lower(path.extension().string());
						if (extension != ".json" && extension != ".cs" && extension != ".txt" && extension != ".md") {
							return reply(Mcp::Result::Error("Only .json, .cs, .txt and .md files can be written"));
						}
						std::error_code failed;
						std::filesystem::create_directories(path.parent_path(), failed);
						std::ofstream out(path, std::ios::binary);
						if (!out) return reply(Mcp::Result::Error("Cannot write " + args.value("path", "")));
						const std::string content = args.value("content", "");
						out << content;
						reply(Mcp::Result::Text("Wrote " + std::to_string(content.size()) + " bytes to " + RelativeToProject(path)));
					});

				// --- Projects ---

				add("create_project", "Create project",
					"Makes a new game project in a folder of its own (File > New Project): FoxProject.json, the asset folders, a "
					".gitignore and Scripts/Scripts.csproj. A project's files are its own; the engine's built-in assets are used "
					"wherever it has no file of that path. With open, the editor then starts again on it: this connection ends, and "
					"the new editor takes MCP connections once it has loaded (save the scene first).",
					Schema({ { "folder", Prop("string", "The project's folder: a full path, outside the engine's folder (made if needed)") },
						{ "name", Prop("string", "The project's name (default: the folder's)") },
						{ "open", Prop("boolean", "Open it now (default false)") } }, { "folder" }),
					false, [this, replyJson](const json& args, Mcp::Reply reply) {
						const std::filesystem::path folder(args.value("folder", ""));
						std::string error;
						if (!Fox::Core::Project::Create(folder, args.value("name", ""), error)) return reply(Mcp::Result::Error(error));
						json result = { { "folder", std::filesystem::weakly_canonical(std::filesystem::absolute(folder)).generic_string() } };
						if (args.value("open", false)) {
							std::string message;
							if (!Fox::Editor::ProjectWindow::Switch(folder, message)) return reply(Mcp::Result::Error(message));
							quitConfirmed = true; // No one to ask about unsaved changes
							result["opening"] = true;
						}
						replyJson(reply, result);
					});

				// --- Publishing ---

				add("generate_model", "Generate 3D model",
					"Makes a textured 3D model (Models/<name>.glb in the project) from a description, or from images of it, with the TRELLIS.2 "
					"plugin (which is to be enabled in Window > Plugins, and needs a graphics card with 24 GB of memory). It takes minutes: "
					"this only starts it, generate_model_status tells how it goes.",
					Schema({ { "text", Prop("string", "What the model is. Needed if there is no front image") },
						{ "front", Prop("string", "The image of its front (PNG, JPG, BMP or TGA; from the project's folder)") },
						{ "side", Prop("string", "The image of its side (optional)") },
						{ "back", Prop("string", "The image of its back (optional)") },
						{ "side_faces_left", Prop("boolean", "In the side image its front is at the left (default true); false: at the right") },
						{ "apply_text", Prop("boolean", "With both text and images: the images are redrawn to match the text first (default true)") },
						{ "name", Prop("string", "The file's name (default: from the text or the front image)") },
						{ "quality", { { "type", "string" }, { "enum", { "fast", "standard", "high" } }, { "description", "Default standard" } } },
						{ "triangles", Prop("integer", "At most (default: the quality's, 150000 to 300000)") },
						{ "seed", Prop("integer", "Another makes another model of the same (default 42)") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						Fox::Editor::TrellisGenerator::Request request;
						std::string error;
						request.text = args.value("text", std::string());
						for (const auto& [key, image] : { std::make_pair("front", &request.front), std::make_pair("side", &request.side),
							std::make_pair("back", &request.back) }) {
							const std::string file = args.value(key, std::string());
							if (!file.empty() && !ProjectPath(file, *image, error)) return reply(Mcp::Result::Error(error));
						}
						request.sideFacesLeft = args.value("side_faces_left", true);
						request.applyText = args.value("apply_text", true);
						request.name = args.value("name", std::string());
						const std::string quality = args.value("quality", std::string("standard"));
						request.quality = quality == "fast" ? Fox::Editor::TrellisGenerator::Quality::Fast
							: quality == "high" ? Fox::Editor::TrellisGenerator::Quality::High : Fox::Editor::TrellisGenerator::Quality::Standard;
						request.faces = args.value("triangles", 0);
						request.seed = static_cast<uint32_t>(std::max(args.value("seed", 42), 0));
						if (!trellis.Generate(request, error)) return reply(Mcp::Result::Error(error));
						reply(Mcp::Result::Text("Started. generate_model_status tells how it goes."));
					});

				add("generate_model_status", "Generate 3D model status",
					"How generate_model goes: whether it is running, at which stage, and the model it made last or why it failed. With cancel "
					"it is stopped.",
					Schema({ { "cancel", Prop("boolean", "Stop it") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						if (args.value("cancel", false)) trellis.Cancel();
						const auto status = trellis.GetStatus();
						json result = { { "running", status.task != Fox::Editor::TrellisGenerator::Status::Task::None }, { "failed", status.failed },
							{ "message", status.message }, { "model", status.model } };
						if (result["running"]) {
							result["stage"] = status.stage;
							result["seconds"] = status.seconds;
							if (status.progress >= 0.0f) result["stage_progress"] = status.progress;
						}
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					});

				add("generate_speech", "Generate speech",
					"Says a text in a voice made from a description of it, with the Qwen3-TTS plugin (which is to be enabled in Window > "
					"Plugins). This only starts it, generate_speech_status tells how it goes. What it says is a take: listen to it in Window > "
					"Generate Speech, or give a name to save it into the project (Sounds/Speech/<name>.wav).",
					Schema({ { "text", Prop("string", "What to say") },
						{ "voice", Prop("string", "Who says it and how: gender, age, pitch, timbre, accent, emotion, pace, loudness (\"An old man with a raspy, low voice, speaking slowly in a mysterious tone.\")") },
						{ "language", Prop("string", "English, Chinese, Japanese, Korean, German, French, Russian, Portuguese, Spanish or Italian (default: as the text is)") },
						{ "name", Prop("string", "Saves it with this file name; without: only a take") },
						{ "seed", Prop("integer", "Another makes another voice of the same description (default: a random one)") },
						{ "variation", Prop("number", "How freely it speaks, 0.3 to 1.3 (default 0.9)") },
						{ "processor", Prop("boolean", "On the processor instead of the graphics card: slower, but needs no video memory (default false)") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						Fox::Editor::SpeechGenerator::Request request;
						std::string error;
						request.text = args.value("text", std::string());
						request.voice = args.value("voice", std::string());
						request.language = args.value("language", std::string());
						request.saveAs = args.value("name", std::string());
						request.seed = args.value("seed", -1);
						request.variation = args.value("variation", 0.9f);
						request.processor = args.value("processor", false);
						if (!speech.Generate(request, error)) return reply(Mcp::Result::Error(error));
						reply(Mcp::Result::Text("Started. generate_speech_status tells how it goes."));
					});

				add("generate_speech_status", "Generate speech status",
					"How generate_speech goes: whether it is running, at which stage, the last result or why it failed, and the takes made. "
					"With cancel it is stopped; with save (a take's number) that take is saved into the project.",
					Schema({ { "cancel", Prop("boolean", "Stop it") }, { "save", Prop("integer", "The take to save") },
						{ "name", Prop("string", "Its file name (default: from its text)") } }),
					false, [this](const json& args, Mcp::Reply reply) {
						if (args.value("cancel", false)) speech.Cancel();
						if (args.contains("save")) {
							std::string error;
							if (speech.Save(args.value("save", 0), args.value("name", std::string()), error).empty()) return reply(Mcp::Result::Error(error));
						}
						const auto status = speech.GetStatus();
						json result = { { "running", status.task != Fox::Editor::SpeechGenerator::Status::Task::None }, { "failed", status.failed },
							{ "message", status.message }, { "takes", json::array() } };
						if (result["running"]) {
							result["stage"] = status.stage;
							result["seconds"] = status.seconds;
							if (status.progress >= 0.0f) result["stage_progress"] = status.progress;
						}
						for (const auto& take : speech.GetTakes()) {
							result["takes"].push_back({ { "take", take.number }, { "text", take.request.text }, { "voice", take.request.voice },
								{ "seed", take.request.seed }, { "length_seconds", take.seconds }, { "saved", take.saved } });
						}
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					});

				add("publish_game", "Publish game",
					"Makes the project into a game that runs without the editor, starting with start_scene (File > Publish Game): a folder with "
					"the executable, its libraries and the assets the game uses (or all of them), and optionally a Windows installer "
					"(Inno Setup 6) beside it, with a splash image and icon of its own if given. Replies when it is done, with what went in, what was left out and files the game names "
					"that are missing.",
					Schema({ { "name", Prop("string", "The game's name (its executable's and folder's)") },
						{ "folder", Prop("string", "Where it goes, from the project's folder, outside it (default ../Published/<name>)") },
						{ "start_scene", Prop("string", "The scene file the game starts with (Scenes/name.json), as last saved; the open scene's file, or \"\": the open scene as it is now. Default: the one chosen in the Publish Game window, else the open scene") },
						{ "fullscreen", Prop("boolean", "Starts fullscreen (default true)") },
						{ "only_used_assets", Prop("boolean", "Only the assets the game uses (default true); false: every asset file") },
						{ "all_scenes", Prop("boolean", "Every scene of the project (default false: the start scene and those the scripts and scenes name)") },
						{ "installer", Prop("boolean", "Also a setup program (default false)") },
						{ "version", Prop("string", "The installer's version (default 1.0.0)") },
						{ "publisher", Prop("string", "The installer's publisher") },
						{ "splash", Prop("string", "The splash screen's image (PNG, JPG...; from the project's folder or a full path; default: the Fox Engine logo)") },
						{ "icon", Prop("string", "The game's icon: an .ico, or an image made into one (default: the Fox Engine icon)") } }, { "name" }),
					false, [this](const json& args, Mcp::Reply reply) {
						Fox::Editor::GamePublisher::Options options;
						options.name = args.value("name", std::string("Game"));
						options.folder = args.value("folder", std::string());
						if (options.folder.empty()) {
							std::string safe;
							for (char c : options.name) if (std::isalnum(static_cast<unsigned char>(c)) || c == ' ' || c == '-' || c == '_') safe += c;
							options.folder = "../Published/" + (safe.empty() ? std::string("Game") : safe);
						}
						options.startScene = args.value("start_scene", Fox::Core::Project::StartScene());
						options.fullscreen = args.value("fullscreen", true);
						options.onlyUsedAssets = args.value("only_used_assets", true);
						options.allScenes = args.value("all_scenes", false);
						options.installer = args.value("installer", false);
						options.version = args.value("version", std::string("1.0.0"));
						options.publisher = args.value("publisher", std::string());
						options.splash = args.value("splash", std::string());
						options.icon = args.value("icon", std::string());
						std::string error;
						if (!publisher.Publish(PublishContext(), options, error)) return reply(Mcp::Result::Error(error));
						McpWait wait;
						wait.frames = 1;
						wait.until = [this] { return !publisher.IsBusy(); };
						wait.done = [this, reply](const std::string&) mutable {
							const auto status = publisher.GetStatus();
							if (!status.succeeded) return reply(Mcp::Result::Error(status.message));
							json result = { { "folder", status.folder }, { "message", status.message },
								{ "start_scene", status.startScene }, { "other_scenes", status.otherScenes }, { "asset_files", status.assetFiles }, { "asset_megabytes", status.assetBytes / (1024.0 * 1024.0) },
								{ "left_out_files", status.leftOutFiles }, { "left_out_megabytes", status.leftOutBytes / (1024.0 * 1024.0) },
								{ "missing", status.missing } };
							if (!status.installer.empty()) result["installer"] = status.installer;
							reply(Mcp::Result::Text(result.dump(1, '\t')));
						};
						mcpWaits.push_back(std::move(wait));
					});

				// --- The editor ---

				add("get_log", "Get log",
					"The engine's recent output (what Window > Log shows): script Debug.Log lines, errors, loading, play. Use since "
					"(the line number a previous call returned) to get only what is new.",
					Schema({ { "count", Prop("integer", "Lines (default 60, up to 1000)") }, { "filter", Prop("string", "Only lines containing this") },
						{ "errors_only", Prop("boolean", "Only errors and warnings") }, { "since", Prop("integer", "Only lines after this line number") } }),
					true, [replyJson](const json& args, Mcp::Reply reply) {
						const auto lines = Fox::Editor::Log::Recent(static_cast<size_t>(std::clamp(args.value("count", 60), 1, 1000)),
							args.value("filter", ""), args.value("errors_only", false), args.value("since", uint64_t(0)));
						std::string text;
						for (const auto& line : lines) text += line + "\n";
						json result = { { "line_number", Fox::Editor::Log::LineCount() }, { "lines", text } };
						replyJson(reply, result);
					});

				add("list_editor_commands", "List editor commands",
					"Every command of the editor's menus (File, Edit, Create, Play, Physics, Window, Render, Camera, Help), with "
					"whether it can run now. Create commands put the new entity in front of the editor camera and select it.",
					Schema({ { "filter", Prop("string", "Only commands whose path contains this (any case)") } }), true,
					[this](const json& args, Mcp::Reply reply) {
						McpCommand command;
						command.list = true;
						command.filter = Lower(args.value("filter", ""));
						command.reply = reply;
						if (!editMode) SetEditMode(true); // The menus are built in edit mode
						mcpCommands.push_back(std::move(command));
					});

				add("run_editor_command", "Run editor command",
					"Runs a menu command by its path, as clicking it does (e.g. \"Create/Light/Point Light\", \"Create/Physics/Box\", "
					"\"Edit/Drop to Ground\", \"Render/Vsync\"). Commands acting on the selection use the selected entity "
					"(select_entity). Replies with what is selected after it ran.",
					Schema({ { "path", Prop("string", "The command's path, as list_editor_commands shows it") } }, { "path" }),
					false, [this](const json& args, Mcp::Reply reply) {
						McpCommand command;
						command.path = args.value("path", "");
						command.reply = reply;
						if (!editMode) SetEditMode(true);
						mcpCommands.push_back(std::move(command));
					});

				// --- Node materials (Scene/Materials, Window > Material Editor) ---

				// A value for a node's input or setting: a number (every channel), an array of up to four, or text
				auto nodeValue = [](const json& value, Fox::Scene::Materials::NodeValue& out) {
					if (value.is_string()) {
						out.text = value.get<std::string>();
						return true;
					}
					if (value.is_boolean()) {
						out.number = glm::vec4(value.get<bool>() ? 1.0f : 0.0f);
						return true;
					}
					if (value.is_number()) {
						out.number = glm::vec4(value.get<float>());
						return true;
					}
					if (value.is_array() && !value.empty() && value.size() <= 4) {
						glm::vec4 v(0.0f, 0.0f, 0.0f, 1.0f);
						for (size_t i = 0; i < value.size(); i++) {
							if (!value[i].is_number()) return false;
							v[static_cast<int>(i)] = value[i].get<float>();
						}
						out.number = v;
						return true;
					}
					return false;
				};

				// What a material compiles into
				auto compiledInfo = [this](const std::string& file) {
					const auto& resolved = raytracingScene->GetMaterialLibrary().Resolve(file);
					json j = { { "ok", resolved.ok } };
					if (!resolved.ok) {
						j["problem"] = resolved.problem;
						return j;
					}
					const auto& m = resolved.material;
					j["surface"] = m.IsSolidGlass() ? "solid glass" : m.IsThinGlass() ? "thin glass" : m.IsAlphaTested() ? "alpha tested" : "opaque";
					j["base_color"] = json::array({ m.baseColor[0], m.baseColor[1], m.baseColor[2], m.baseColor[3] });
					j["roughness"] = m.roughness;
					j["metallic"] = m.metallic;
					j["transmission"] = m.transmission;
					j["ior"] = m.ior;
					j["emissive"] = Vec(glm::vec3(m.emissive[0], m.emissive[1], m.emissive[2]));
					j["textures"] = { { "base_color", m.baseColorTexture >= 0 }, { "occlusion_roughness_metallic", m.metallicRoughnessTexture >= 0 },
						{ "normal", m.normalTexture >= 0 }, { "emissive", m.emissiveTexture >= 0 } };
					j["baked"] = resolved.baked;
					j["milliseconds"] = std::round(resolved.milliseconds * 10.0) / 10.0;
					if (!resolved.messages.empty()) j["messages"] = resolved.messages;
					return j;
				};
				auto materialReply = [this, compiledInfo](const std::string& file, bool withGraph) {
					auto& library = raytracingScene->GetMaterialLibrary();
					json j = { { "file", file } };
					if (const auto* graph = library.Graph(file)) {
						if (withGraph) j["graph"] = json::parse(graph->ToJson());
						j["unsaved"] = library.IsUnsaved(file);
						json parameters = json::object();
						for (const auto& [name, value] : graph->Parameters()) parameters[name] = json::array({ value.x, value.y, value.z, value.w });
						if (!parameters.empty()) j["parameters"] = parameters;
					}
					j["compiled"] = compiledInfo(file);
					return j;
				};
				// A choice setting's text must be one of its options
				auto choiceProblem = [](const Fox::Scene::Materials::NodeType& type, const std::string& name, const Fox::Scene::Materials::NodeValue& value) {
					for (const auto& setting : type.settings) {
						if (name == setting.name && setting.kind == Fox::Scene::Materials::SettingKind::Choice) {
							const std::string options = setting.text;
							if (!value.text.empty() && ("|" + options + "|").find("|" + value.text + "|") == std::string::npos) {
								return std::string(name) + " is one of " + options;
							}
						}
					}
					return std::string();
				};
				const json MATERIAL_REF = Prop("string", "A material file (\"Materials/Glass.foxmat\") or just its name (\"Glass\")");

				add("list_materials", "List materials",
					"The node material files (Materials/*.foxmat) and the templates create_material makes them from. Materials are graphs "
					"of nodes (list_material_nodes) ending in a Material Output fed by a surface node (Path Traced PBR, Glass, Tinted "
					"Glass, Frosted Glass, Water, Metal, Mirror, Plastic, Emissive, Blend); entities get them through a Material component (assign_material).",
					Schema(), true, [this, replyJson](const json&, Mcp::Reply reply) {
						auto& library = raytracingScene->GetMaterialLibrary();
						json files = json::array();
						for (const std::string& file : Fox::Scene::Materials::MaterialLibrary::List()) {
							json entry = { { "file", file } };
							std::string error;
							if (!library.Graph(file, &error)) entry["error"] = error;
							else if (library.IsUnsaved(file)) entry["unsaved"] = true;
							files.push_back(entry);
						}
						json templates = json::array();
						for (const auto& [name, title] : Fox::Scene::Materials::MaterialGraph::Templates()) templates.push_back({ { "name", name }, { "title", title } });
						replyJson(reply, { { "materials", files }, { "templates", templates } });
					});

				add("list_material_nodes", "List material nodes",
					"Every kind of node a material graph can have: its type id, category, inputs and outputs (pin names, types and "
					"defaults) and settings. Pin types: float, color, vector (convert into each other), material (surface nodes into "
					"the output). An input left unlinked uses the value typed into the node.",
					Schema({ { "category", Prop("string", "Only this category (Inputs, Textures, Math, Utility, Surfaces, Output)") } }),
					true, [replyJson](const json& args, Mcp::Reply reply) {
						using namespace Fox::Scene::Materials;
						const std::string category = args.value("category", "");
						auto pinType = [](PinType type) {
							switch (type) {
							case PinType::Float: return "float";
							case PinType::Color: return "color";
							case PinType::Vector: return "vector";
							default: return "material";
							}
						};
						auto pins = [&](const std::vector<PinDef>& list, bool withDefaults) {
							json out = json::array();
							for (const PinDef& pin : list) {
								json p = { { "name", pin.name }, { "type", pinType(pin.type) } };
								if (withDefaults && pin.type != PinType::Material) {
									p["default"] = pin.type == PinType::Float ? json(pin.value.x) : json::array({ pin.value.x, pin.value.y, pin.value.z, pin.value.w });
									if (pin.min < pin.max) p["range"] = json::array({ pin.min, pin.max });
								}
								if (pin.tooltip[0]) p["about"] = pin.tooltip;
								out.push_back(p);
							}
							return out;
						};
						static const char* kinds[] = { "float", "color", "vector2", "bool", "file", "name", "choice" };
						json nodes = json::array();
						for (const NodeType& type : NodeTypes()) {
							if (!category.empty() && Lower(category) != Lower(type.category)) continue;
							json n = { { "type", type.id }, { "title", type.title }, { "category", type.category }, { "description", type.description },
								{ "inputs", pins(type.inputs, true) }, { "outputs", pins(type.outputs, false) } };
							json settings = json::array();
							for (const SettingDef& setting : type.settings) {
								json s = { { "name", setting.name }, { "kind", kinds[static_cast<int>(setting.kind)] } };
								if (setting.kind == SettingKind::Choice) s["options"] = setting.text;
								else if (setting.kind == SettingKind::File || setting.kind == SettingKind::Name) s["default"] = setting.text;
								else if (setting.kind == SettingKind::Float || setting.kind == SettingKind::Bool) s["default"] = setting.value.x;
								else s["default"] = json::array({ setting.value.x, setting.value.y, setting.value.z });
								if (setting.tooltip[0]) s["about"] = setting.tooltip;
								settings.push_back(s);
							}
							if (!settings.empty()) n["settings"] = settings;
							nodes.push_back(n);
						}
						replyJson(reply, { { "nodes", nodes },
							{ "values", "set_value / add_node values: a number (fills every channel), an array of up to 4 numbers (colours: [r, g, b]), or text (file, name, choice settings)" } });
					});

				add("get_material", "Get material",
					"A material's graph (nodes with ids, types, positions and typed-in values; links from node output to node input), "
					"its parameters, and what it compiles into for the path tracer (surface kind, factors, which channels were baked into textures, notes).",
					Schema({ { "material", MATERIAL_REF } }, { "material" }), true,
					[this, materialReply, replyJson](const json& args, Mcp::Reply reply) {
						const std::string file = Fox::Scene::Materials::MaterialLibrary::PathOf(args.value("material", ""));
						std::string error;
						if (!raytracingScene->GetMaterialLibrary().Graph(file, &error)) return reply(Mcp::Result::Error(error));
						replyJson(reply, materialReply(file, true));
					});

				add("create_material", "Create material",
					"Makes a material file from a template (list_materials shows them: pbr, textured_pbr, glass, tinted_glass, "
					"frosted_glass, water, metal, gold, mirror, plastic, emissive, diamond, ice) and saves it. Edit it with edit_material.",
					Schema({ { "name", Prop("string", "Its name (Materials/<name>.foxmat) or a path under Materials/") },
						{ "template", Prop("string", "The template (default pbr)") },
						{ "overwrite", Prop("boolean", "Replace a material of that name (default false)") } }, { "name" }),
					false, [this, materialReply, replyJson](const json& args, Mcp::Reply reply) {
						auto& library = raytracingScene->GetMaterialLibrary();
						const std::string file = Fox::Scene::Materials::MaterialLibrary::PathOf(args.value("name", ""));
						if (file.empty()) return reply(Mcp::Result::Error("Give the material a name"));
						std::error_code ec;
						if (!args.value("overwrite", false) && std::filesystem::exists(file, ec)) {
							return reply(Mcp::Result::Error(file + " already exists (overwrite: true replaces it)"));
						}
						Fox::Scene::Materials::MaterialGraph graph;
						const std::string name = args.value("template", "pbr");
						if (!Fox::Scene::Materials::MaterialGraph::FromTemplate(name, graph)) return reply(Mcp::Result::Error("No template \"" + name + "\" (list_materials)"));
						library.SetGraph(file, graph);
						std::string error;
						if (!library.Save(file, error)) return reply(Mcp::Result::Error(error));
						replyJson(reply, materialReply(file, true));
					});

				add("edit_material", "Edit material",
					"Edits a material's graph with a list of operations, applied in order (all or nothing). Everything using the "
					"material changes at once. Operations: "
					"{\"op\":\"add_node\",\"type\":\"texture\",\"x\":-300,\"y\":0,\"label\":\"tex\",\"values\":{\"File\":\"Textures/x.png\"}} (label: "
					"to refer to the new node in later operations of the same call; replies with its id); "
					"{\"op\":\"remove_node\",\"node\":3}; "
					"{\"op\":\"connect\",\"from\":\"tex\",\"output\":\"RGB\",\"to\":2,\"input\":\"Base Color\"} (replaces what fed the input); "
					"{\"op\":\"disconnect\",\"node\":2,\"input\":\"Base Color\"}; "
					"{\"op\":\"set_value\",\"node\":2,\"name\":\"Roughness\",\"value\":0.3} (an unlinked input's value or a setting; colours [r,g,b]); "
					"{\"op\":\"move\",\"node\":2,\"x\":0,\"y\":0}. Nodes are referred to by id (get_material) or label.",
					Schema({ { "material", MATERIAL_REF },
						{ "operations", { { "type", "array" }, { "items", { { "type", "object" } } }, { "description", "The operations" } } },
						{ "save", Prop("boolean", "Write the file too (default true)") } }, { "material", "operations" }),
					false, [this, nodeValue, choiceProblem, materialReply, replyJson](const json& args, Mcp::Reply reply) {
						using namespace Fox::Scene::Materials;
						auto& library = raytracingScene->GetMaterialLibrary();
						const std::string file = MaterialLibrary::PathOf(args.value("material", ""));
						std::string error;
						const MaterialGraph* current = library.Graph(file, &error);
						if (!current) return reply(Mcp::Result::Error(error));
						MaterialGraph graph = *current;
						std::map<std::string, int> labels;
						json added = json::object();
						auto nodeOf = [&](const json& ref, int& id) {
							if (ref.is_number_integer()) id = ref.get<int>();
							else if (ref.is_string() && labels.count(ref.get<std::string>())) id = labels[ref.get<std::string>()];
							else if (ref.is_string() && !ref.get_ref<const std::string&>().empty() && std::all_of(ref.get_ref<const std::string&>().begin(),
								ref.get_ref<const std::string&>().end(), [](char c) { return c >= '0' && c <= '9'; })) id = std::stoi(ref.get<std::string>());
							else return false;
							return graph.Find(id) != nullptr;
						};
						const json operations = args.value("operations", json::array());
						for (size_t i = 0; i < operations.size(); i++) {
							const json& op = operations[i];
							const std::string kind = op.value("op", "");
							const std::string where = "operation " + std::to_string(i + 1) + " (" + kind + "): ";
							auto fail = [&](const std::string& why) { reply(Mcp::Result::Error(where + why + ". Nothing was changed.")); };
							if (kind == "add_node") {
								const std::string type = op.value("type", "");
								if (type == "output" && graph.Output()) return fail("the graph has a Material Output already");
								const int id = graph.Add(type, glm::vec2(op.value("x", 0.0f), op.value("y", 0.0f)));
								if (!id) return fail("no node type \"" + type + "\" (list_material_nodes)");
								MaterialNode* node = graph.Find(id);
								const NodeType* nodeType = FindNodeType(type);
								const json values = op.value("values", json::object()); // Kept: items() refers to it
								for (const auto& [name, value] : values.items()) {
									bool known = false;
									for (const PinDef& pin : nodeType->inputs) known = known || name == pin.name;
									for (const SettingDef& setting : nodeType->settings) known = known || name == setting.name;
									if (!known) return fail("a " + type + " node has no input or setting \"" + name + "\" (list_material_nodes)");
									if (!nodeValue(value, node->values[name])) return fail("bad value for " + name);
									if (const std::string why = choiceProblem(*nodeType, name, node->values[name]); !why.empty()) return fail(why);
								}
								const std::string label = op.value("label", "");
								if (!label.empty()) {
									labels[label] = id;
									added[label] = id;
								}
								else {
									added[std::to_string(i + 1)] = id;
								}
							}
							else if (kind == "remove_node") {
								int id = 0;
								if (!nodeOf(op.value("node", json()), id)) return fail("no such node");
								graph.Remove(id);
							}
							else if (kind == "connect") {
								int from = 0, to = 0;
								if (!nodeOf(op.value("from", json()), from)) return fail("no node \"from\"");
								if (!nodeOf(op.value("to", json()), to)) return fail("no node \"to\"");
								std::string why;
								const MaterialNode* source = graph.Find(from);
								const NodeType* sourceType = FindNodeType(source->type);
								std::string output = op.value("output", "");
								if (output.empty() && sourceType && !sourceType->outputs.empty()) output = sourceType->outputs[0].name;
								if (!graph.Connect(from, output, to, op.value("input", ""), &why)) return fail(why.empty() ? "cannot link those pins" : why);
							}
							else if (kind == "disconnect") {
								int id = 0;
								if (!nodeOf(op.value("node", json()), id)) return fail("no such node");
								graph.Disconnect(id, op.value("input", ""));
							}
							else if (kind == "set_value") {
								int id = 0;
								if (!nodeOf(op.value("node", json()), id)) return fail("no such node");
								MaterialNode* node = graph.Find(id);
								const NodeType* type = FindNodeType(node->type);
								const std::string name = op.value("name", "");
								bool known = false;
								if (type) {
									for (const PinDef& pin : type->inputs) known = known || name == pin.name;
									for (const SettingDef& setting : type->settings) known = known || name == setting.name;
								}
								if (!known) return fail("the node has no input or setting \"" + name + "\" (list_material_nodes)");
								if (!nodeValue(op.value("value", json()), node->values[name])) return fail("bad value");
								if (const std::string why = choiceProblem(*type, name, node->values[name]); !why.empty()) return fail(why);
							}
							else if (kind == "move") {
								int id = 0;
								if (!nodeOf(op.value("node", json()), id)) return fail("no such node");
								graph.Find(id)->position = glm::vec2(op.value("x", 0.0f), op.value("y", 0.0f));
							}
							else {
								return fail("unknown operation (add_node, remove_node, connect, disconnect, set_value, move)");
							}
						}
						library.SetGraph(file, graph);
						if (args.value("save", true) && !library.Save(file, error)) return reply(Mcp::Result::Error(error));
						json result = materialReply(file, true);
						if (!added.empty()) result["added_nodes"] = added;
						replyJson(reply, result);
					});

				add("set_material_graph", "Set material graph",
					"Replaces a material's whole graph (JSON as get_material shows it under \"graph\": {\"version\":1,\"nodes\":[...],"
					"\"links\":[...]}), making the material if there is none. Saves it unless save is false.",
					Schema({ { "material", MATERIAL_REF }, { "graph", { { "type", "object" }, { "description", "The graph" } } },
						{ "save", Prop("boolean", "Write the file too (default true)") } }, { "material", "graph" }),
					false, [this, materialReply, replyJson](const json& args, Mcp::Reply reply) {
						auto& library = raytracingScene->GetMaterialLibrary();
						const std::string file = Fox::Scene::Materials::MaterialLibrary::PathOf(args.value("material", ""));
						if (file.empty()) return reply(Mcp::Result::Error("Give the material"));
						Fox::Scene::Materials::MaterialGraph graph;
						std::string error;
						if (!graph.FromJson(args.value("graph", json::object()).dump(), error)) return reply(Mcp::Result::Error(error));
						library.SetGraph(file, graph);
						if (args.value("save", true) && !library.Save(file, error)) return reply(Mcp::Result::Error(error));
						replyJson(reply, materialReply(file, true));
					});

				add("assign_material", "Assign material",
					"Gives an entity (a model or a sphere) a node material through its Material component: on every material slot, "
					"or on one slot of its model. An empty material puts the model's own back on that slot.",
					Schema({ { "entity", ENTITY_REF }, { "material", MATERIAL_REF },
						{ "slot", Prop("integer", "The model's material slot (default -1: every slot)") } }, { "entity", "material" }),
					false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						const size_t slots = scene.GetMaterialSlotCount(e);
						if (slots == 0) return reply(Mcp::Result::Error("Only models and spheres take node materials"));
						const std::string name = args.value("material", "");
						const std::string file = name.empty() ? std::string() : Fox::Scene::Materials::MaterialLibrary::PathOf(name);
						std::string error;
						if (!scene.AssignMaterialFile(e, file, args.value("slot", -1), error)) return reply(Mcp::Result::Error(error));
						scene.MarkStructureChanged();
						settle(reply, { { "id", IdOf(e) }, { "material", json::parse(scene.GetComponentsJson(e)).value("material", json()) }, { "slots", slots } });
					});

				add("set_material_parameter", "Set material parameter",
					"Sets a Scalar or Color Parameter of a material: for one entity (its Material component; it then has copies of "
					"its own) or, without an entity, for everything using the material file. Shows at once, without a rebuild.",
					Schema({ { "entity", ENTITY_REF }, { "material", MATERIAL_REF },
						{ "name", Prop("string", "The parameter's name") },
						{ "value", { { "type", { "number", "array" } }, { "description", "A number, or a colour [r, g, b]" } } },
						{ "reset", Prop("boolean", "Remove the entity's own value (back to the material's)") } }, { "name" }),
					false, [this, resolve, nodeValue, replyJson](const json& args, Mcp::Reply reply) {
						auto& scene = *raytracingScene;
						const std::string name = args.value("name", "");
						Fox::Scene::Materials::NodeValue value;
						const bool reset = args.value("reset", false);
						if (!reset && (!args.contains("value") || !nodeValue(args["value"], value) || !value.text.empty())) {
							return reply(Mcp::Result::Error("\"value\": a number or [r, g, b]"));
						}
						if (args.contains("entity")) {
							Entity e;
							if (!resolve(args, "entity", e, reply)) return;
							auto* component = scene.GetSceneGraph().GetRegistry().TryGet<Fox::Scene::MaterialComponent>(e);
							if (!component) return reply(Mcp::Result::Error("The entity has no Material component (assign_material)"));
							if (reset) component->parameters.erase(name);
							else component->parameters[name] = value.number;
							replyJson(reply, { { "id", IdOf(e) }, { "parameters", json::parse(scene.GetComponentsJson(e))["material"].value("parameters", json::object()) } });
							return;
						}
						const std::string file = Fox::Scene::Materials::MaterialLibrary::PathOf(args.value("material", ""));
						std::string error;
						const auto* graph = scene.GetMaterialLibrary().Graph(file, &error);
						if (!graph) return reply(Mcp::Result::Error(file.empty() ? "Give an entity or a material" : error));
						if (!graph->Parameters().count(name)) return reply(Mcp::Result::Error("The material has no parameter \"" + name + "\""));
						scene.GetMaterialLibrary().SetGlobalParameter(file, name, value.number);
						replyJson(reply, { { "material", file }, { "name", name }, { "value", json::array({ value.number.x, value.number.y, value.number.z, value.number.w }) } });
					});

				add("open_material_editor", "Open material editor", "Shows a material in the editor's Material Editor window.",
					Schema({ { "material", MATERIAL_REF } }), false, [this](const json& args, Mcp::Reply reply) {
						if (!editMode) SetEditMode(true);
						shell.SetOpen(Window::Materials, true);
						const std::string name = args.value("material", "");
						if (!name.empty()) materialEditor.Open(Fox::Scene::Materials::MaterialLibrary::PathOf(name));
						reply(Mcp::Result::Text("Material Editor open"));
					});

				// --- Particles ---

				static const char* PARTICLE_SETTINGS_HELP =
					"Settings (JSON, as get_particles shows them): effect (fire, magic, leaves, orbs, sparks, rain, custom), enabled, "
					"maxParticles, rate (per s; with burst > 0: bursts per s), burst, lifetime, size (m), speed (m/s), color, brightness, "
					"windSpeed, light, lightIntensity, particleLights, litParticles, particleLightIntensity, ramp, followCamera, playSpeed. "
					"Fire: spread (radius), volumetric, flameHeight, turbulence (0..1.5). Custom emitters: shape (point, sphere, "
					"hemisphere, box, disc, ring, cone, line), shapeSize [x,y,z], fromSurface, height, direction [x,y,z], cone (deg), "
					"radial (0..1 outwards), speedVariation, lifeVariation, sizeVariation, gravity (m/s2 up: -9.81 falls, + rises), "
					"drag, turbulence (curl noise m/s2), turbulenceScale (m), vortex (rad/s), attraction, spinSpeed, colors "
					"([{t, color:[r,g,b,a]}] over life; alpha = opacity), sizes ([{t, size}] times size over life), colorVariation, "
					"burstHue, look (glow, lit, heat, liquid), render (billboard, stretched, flat, tumbling), stretch, sprite (an image "
					"in Textures/particles: soft, smoke_sheet (4x4), flame_sheet (4x4), star, ring, snowflake, flake, bubble, spark, "
					"streak, orb; \"\" a plain square), columns, rows, flipbook (overLife, random, loop), flipbookSpeed, softAlpha, "
					"opacity, castShadows, roughness, flicker, cooling, collision (none, bounce, die, stick), bounciness, duration "
					"(s, 0 for ever), loop, delay, loopDelay, burstArea [x,y,z].";

				auto effectJson = [](const Fox::Scene::Particles::Effect& effect, bool full) {
					json j = { { "name", effect.name }, { "category", effect.category }, { "description", effect.description } };
					if (!effect.file.empty()) j["file"] = effect.file;
					json emitters = json::array();
					for (const auto& e : effect.emitters) {
						json item = { { "name", e.name }, { "offset", { e.offset.x, e.offset.y, e.offset.z } } };
						if (e.rotation != glm::vec3(0.0f)) item["rotation"] = { e.rotation.x, e.rotation.y, e.rotation.z };
						if (full) item["particles"] = json::parse(Fox::Scene::ParticleSettingsJson(e.settings));
						emitters.push_back(item);
					}
					j["emitters"] = emitters;
					return j;
				};

				add("list_particle_effects", "List particle effects",
					"The particle effects that can be placed (spawn_particle_effect): the built-in ones by category (fire: Fire with a "
					"volumetric flame, Campfire, Bonfire, Torch, Candle, Embers, Explosion; smoke: Smoke, Steam, Dust puff, Dust motes, "
					"Ash; weather: Snow, Rain, Falling leaves; magic: Magic, Magic orbs, Portal, Healing aura; Fireworks, Confetti, "
					"Fountain, Bubbles, Sparks) with their emitters, and the effect files (Effects/*.foxfx). full: every emitter's settings.",
					Schema({ { "full", Prop("boolean", "Include each emitter's settings (default false)") } }), true,
					[replyJson, effectJson](const json& args, Mcp::Reply reply) {
						const bool full = args.value("full", false);
						json builtIn = json::array();
						for (const auto& effect : Fox::Scene::Particles::BuiltIn()) builtIn.push_back(effectJson(effect, full));
						json files = json::array();
						for (const std::string& file : Fox::Scene::Particles::ListFiles()) {
							Fox::Scene::Particles::Effect effect;
							std::string error;
							if (Fox::Scene::Particles::Find(file, effect, error)) files.push_back(effectJson(effect, full));
							else files.push_back({ { "file", file }, { "error", error } });
						}
						replyJson(reply, { { "builtIn", builtIn }, { "files", files } });
					});

				add("spawn_particle_effect", "Place particle effect",
					"Places a particle effect (a built-in one by name, or an effect file) in the scene: one entity, or a root entity with "
					"an emitter entity under it each (a campfire: flames, smoke, embers). Returns the root's id and its emitters.",
					Schema({ { "effect", Prop("string", "A built-in effect's name (list_particle_effects) or an effect file") },
						{ "position", Vec3Prop("World position (default: in front of the editor camera)") },
						{ "parent", ENTITY_REF }, { "name", Prop("string", "The root entity's name (default: the effect's)") },
						{ "select", Prop("boolean", "Select it in the editor (default true)") } }, { "effect" }),
					false, [this, resolve, settle, camera](const json& args, Mcp::Reply reply) {
						Fox::Scene::Particles::Effect effect;
						std::string error;
						if (!Fox::Scene::Particles::Find(args.value("effect", ""), effect, error)) return reply(Mcp::Result::Error(error));
						glm::vec3 position(0.0f);
						if (!ReadVec(args, "position", position)) {
							const auto cam = camera();
							position = cam ? cam->GetPosition() + cam->GetForward() * 6.0f : glm::vec3(0.0f);
						}
						Entity parent;
						if (args.contains("parent") && !args["parent"].is_null() && !resolve(args, "parent", parent, reply)) return;
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						const Entity root = scene.AddParticleEffect(effect, position);
						if (graph.IsValid(parent)) graph.SetParent(root, parent, true);
						if (args.contains("name") && args["name"].is_string()) graph.SetName(root, args["name"].get<std::string>());
						if (args.value("select", true)) gizmo.Select(root);
						json emitters = json::array();
						for (Entity e : graph.Subtree(root)) {
							if (graph.GetRegistry().Has<Fox::Scene::ParticleComponent>(e)) emitters.push_back({ { "id", IdOf(e) }, { "name", graph.GetName(e) } });
						}
						settle(reply, { { "id", IdOf(root) }, { "name", graph.GetName(root) }, { "emitters", emitters } });
					});

				add("get_particles", "Get particles",
					"The particle effect of an entity: each emitter under it (the entity itself or its descendants) with its settings and "
					"how many particles are alive.",
					Schema({ { "entity", ENTITY_REF } }, { "entity" }), true, [this, resolve, replyJson](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						json emitters = json::array();
						for (Entity sub : graph.Subtree(e)) {
							const auto* p = graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(sub);
							if (!p) continue;
							json item = { { "id", IdOf(sub) }, { "name", graph.GetName(sub) }, { "alive", scene.CountParticles(sub) },
								{ "room", p->particles.size() }, { "paused", p->paused }, { "settings", json::parse(Fox::Scene::ParticleSettingsJson(*p)) } };
							if (!p->problem.empty()) item["problem"] = p->problem;
							emitters.push_back(item);
						}
						if (emitters.empty()) return reply(Mcp::Result::Error(graph.GetName(e) + " gives off no particles"));
						replyJson(reply, { { "entity", IdOf(e) }, { "emitters", emitters } });
					});

				{
					static std::string setDescription = std::string("Changes settings of an emitter's particles (the fields given; the rest "
						"stay). The entity is an emitter (an entity with particles); a composite's root changes its first emitter unless "
						"emitter names one under it. Edits are live; a few (look, sprite, softAlpha, castShadows, maxParticles, effect) "
						"rebuild it. ") + PARTICLE_SETTINGS_HELP;
					add("set_particles", "Set particles", setDescription.c_str(),
						Schema({ { "entity", ENTITY_REF }, { "emitter", Prop("string", "With a composite: the emitter's name under it") },
							{ "settings", { { "type", "object" }, { "description", "The settings to change" } } },
							{ "add", Prop("boolean", "Give the entity a particle component if it has none (default false)") } }, { "entity", "settings" }),
						false, [this, resolve, settle](const json& args, Mcp::Reply reply) {
							Entity e;
							if (!resolve(args, "entity", e, reply)) return;
							auto& graph = raytracingScene->GetSceneGraph();
							auto& registry = graph.GetRegistry();
							Entity target{};
							const std::string emitterName = args.value("emitter", "");
							for (Entity sub : graph.Subtree(e)) {
								if (!registry.Has<Fox::Scene::ParticleComponent>(sub)) continue;
								if (emitterName.empty() ? true : graph.GetName(sub) == emitterName) { target = sub; break; }
							}
							if (!graph.IsValid(target)) {
								if (!args.value("add", false) || !emitterName.empty()) {
									return reply(Mcp::Result::Error(emitterName.empty() ? graph.GetName(e) + " has no particles (add: true gives it some)"
										: "No emitter named " + emitterName + " under " + graph.GetName(e)));
								}
								target = e;
								registry.Add<Fox::Scene::ParticleComponent>(e, Fox::Scene::Particles::CustomDefaults()); // Placed by the next frame
							}
							auto& particles = registry.Get<Fox::Scene::ParticleComponent>(target);
							std::string error;
							if (!args.contains("settings") || !args["settings"].is_object()
								|| !Fox::Scene::PatchParticleSettings(particles, args["settings"].dump(), error)) {
								return reply(Mcp::Result::Error(error.empty() ? "settings must be an object" : error));
							}
							settle(reply, { { "id", IdOf(target) }, { "name", graph.GetName(target) },
								{ "settings", json::parse(Fox::Scene::ParticleSettingsJson(particles)) } });
						});
				}

				add("particle_control", "Control particles",
					"Plays an entity's particle effect (it and every emitter under it): pause, play, restart (every particle gone and "
					"each cycle from the start: an explosion goes off again), burst (value: how many at once from each emitter), speed "
					"(value: simulation speed, 1 normal), enable, disable.",
					Schema({ { "entity", ENTITY_REF },
						{ "action", { { "type", "string" }, { "enum", { "pause", "play", "restart", "burst", "speed", "enable", "disable" } } } },
						{ "value", Prop("number", "burst: how many; speed: how fast") } }, { "entity", "action" }),
					false, [this, resolve, replyJson](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						auto& graph = scene.GetSceneGraph();
						const std::string action = args.value("action", "");
						const float value = args.value("value", action == "burst" ? 50.0f : 1.0f);
						size_t emitters = 0, alive = 0;
						for (Entity sub : graph.Subtree(e)) {
							auto* p = graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(sub);
							if (!p) continue;
							emitters++;
							alive += scene.CountParticles(sub);
							if (action == "pause") p->paused = true;
							else if (action == "play") p->paused = false;
							else if (action == "restart") p->restart = true;
							else if (action == "burst") p->burstNow += std::max(0, static_cast<int>(value));
							else if (action == "speed") p->playSpeed = std::clamp(value, 0.0f, 10.0f);
							else if (action == "enable") p->enabled = true;
							else if (action == "disable") p->enabled = false;
							else return reply(Mcp::Result::Error("Unknown action " + action));
						}
						if (emitters == 0) return reply(Mcp::Result::Error(graph.GetName(e) + " gives off no particles"));
						replyJson(reply, { { "ok", true }, { "emitters", emitters }, { "alive", alive } });
					});

				add("save_particle_effect", "Save particle effect",
					"Saves an entity's particle effect (its emitters, at their offsets from it) as an effect file (Effects/<name>.foxfx), "
					"to be placed again (spawn_particle_effect, the Particle Editor's library, scripts' Effects.Spawn).",
					Schema({ { "entity", ENTITY_REF }, { "name", Prop("string", "The effect's name (its file name)") },
						{ "category", Prop("string", "Shown in the library (default Saved)") }, { "description", Prop("string", "What it is") } },
						{ "entity", "name" }),
					false, [this, resolve, replyJson](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						Fox::Scene::Particles::Effect effect = raytracingScene->GetParticleEffect(e);
						if (effect.emitters.empty()) return reply(Mcp::Result::Error("It gives off no particles"));
						effect.name = args.value("name", effect.name);
						effect.category = args.value("category", std::string("Saved"));
						effect.description = args.value("description", std::string());
						const std::string path = Fox::Scene::Particles::PathOf(effect.name);
						std::string error;
						if (!Fox::Scene::Particles::Save(effect, path, error)) return reply(Mcp::Result::Error(error));
						replyJson(reply, { { "file", path }, { "emitters", effect.emitters.size() } });
					});

				{
					static std::string createDescription = std::string("Makes a new particle effect from emitters you describe and saves it as an "
						"effect file (Effects/<name>.foxfx); place it with spawn_particle_effect (or give position to place it now). Each "
						"emitter: { name, offset [x,y,z], rotation [deg], base (optional: a built-in effect whose first emitter it starts "
						"from), settings { ... } (the particle settings to change) }. Without base an emitter starts as a custom one (effect: custom). ") + PARTICLE_SETTINGS_HELP;
					add("create_particle_effect", "Create particle effect", createDescription.c_str(),
						Schema({ { "name", Prop("string", "Its name (its file name)") }, { "category", Prop("string", "Library category") },
							{ "description", Prop("string", "What it is") },
							{ "emitters", { { "type", "array" }, { "description", "Its emitters" }, { "items", { { "type", "object" } } } } },
							{ "position", Vec3Prop("Place it here too") } }, { "name", "emitters" }),
						false, [this, settle, replyJson](const json& args, Mcp::Reply reply) {
							Fox::Scene::Particles::Effect effect;
							effect.name = args.value("name", std::string("Effect"));
							effect.category = args.value("category", std::string("Saved"));
							effect.description = args.value("description", std::string());
							if (!args.contains("emitters") || !args["emitters"].is_array() || args["emitters"].empty()) {
								return reply(Mcp::Result::Error("emitters: an array of at least one emitter"));
							}
							for (const json& item : args["emitters"]) {
								Fox::Scene::Particles::Emitter part;
								part.name = item.value("name", std::string("Emitter"));
								ReadVec(item, "offset", part.offset);
								ReadVec(item, "rotation", part.rotation);
								part.settings = Fox::Scene::Particles::CustomDefaults();
								std::string error;
								if (item.contains("base") && item["base"].is_string()) {
									Fox::Scene::Particles::Effect base;
									if (!Fox::Scene::Particles::Find(item["base"].get<std::string>(), base, error)) {
										return reply(Mcp::Result::Error("emitter " + part.name + ": " + error));
									}
									part.settings = base.emitters.front().settings;
								}
								for (const auto& [key, value] : item.items()) {
									if (key != "name" && key != "offset" && key != "rotation" && key != "base" && key != "settings" && key != "particles") {
										return reply(Mcp::Result::Error("emitter " + part.name + ": unknown field '" + key
											+ "' (name, offset, rotation, base, settings)"));
									}
								}
								// "settings" as set_particles calls them ("particles" also taken)
								const char* settingsKey = item.contains("settings") ? "settings" : "particles";
								if (item.contains(settingsKey) && (!item[settingsKey].is_object()
									|| !Fox::Scene::PatchParticleSettings(part.settings, item[settingsKey].dump(), error))) {
									return reply(Mcp::Result::Error("emitter " + part.name + ": " + (error.empty() ? "settings must be an object" : error)));
								}
								effect.emitters.push_back(std::move(part));
							}
							const std::string path = Fox::Scene::Particles::PathOf(effect.name);
							std::string error;
							if (!Fox::Scene::Particles::Save(effect, path, error)) return reply(Mcp::Result::Error(error));
							json result = { { "file", path }, { "emitters", effect.emitters.size() } };
							glm::vec3 position;
							if (ReadVec(args, "position", position)) {
								const Entity root = raytracingScene->AddParticleEffect(effect, position);
								gizmo.Select(root);
								result["id"] = IdOf(root);
								return settle(reply, result);
							}
							replyJson(reply, result);
						});
				}

				add("bake_surface_detail", "Bake surface detail",
					"Writes a model's or shape's surface detail (its mesh's \"detail\": iterations of subdivision, smoothing, and a "
					"displacement of strength metres by heightMap, or by a model's own normal maps) into a new model file in "
					"Models/Baked, and makes the entity use that file with no detail of its own. Returns the file.",
					Schema({ { "entity", ENTITY_REF } }), false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						std::string file, error;
						if (!raytracingScene->BakeSurfaceDetail(e, file, error)) {
							reply(Mcp::Result::Error("Could not bake: " + error));
							return;
						}
						reply(Mcp::Result::Text("Baked into " + file));
					});

				add("open_particle_editor", "Open particle editor", "Shows the Particle Editor window, editing an entity's effect if one is given.",
					Schema({ { "entity", ENTITY_REF } }), false, [this, resolve](const json& args, Mcp::Reply reply) {
						if (!editMode) SetEditMode(true);
						shell.SetOpen(Window::Particles, true);
						if (args.contains("entity") && !args["entity"].is_null()) {
							Entity e;
							if (!resolve(args, "entity", e, reply)) return;
							gizmo.Select(e);
							particleEditor.Open(e);
						}
						reply(Mcp::Result::Text("Particle Editor open"));
					});

				add("terrain_path", "Terrain path",
					"Roads, trails and riverbeds laid into the terrain (the component terrainPath: width, shoulder, flatten, depth, layer, "
					"slopeCost, maxSlope, meander, ...; set it with set_component). waypoints: where its route goes through, [x, z] or "
					"[x, y, z] world (put on the ground). generate: the route over the terrain through them (gentle slopes preferred) "
					"becomes its points. apply: the ground levelled along it and its layer painted, in place of its last application "
					"while the terrain was not edited since. The entity gets the component if it has none. The answer: its points, "
					"length and what happened.",
					Schema({ { "entity", ENTITY_REF },
						{ "waypoints", { { "type", "array" }, { "description", "Waypoints, each [x, z] or [x, y, z]" },
							{ "items", { { "type", "array" }, { "items", { { "type", "number" } } } } } } },
						{ "points", { { "type", "array" }, { "description", "Its spline's points by hand instead, each [x, z] or [x, y, z] (waypoints forgotten)" },
							{ "items", { { "type", "array" }, { "items", { { "type", "number" } } } } } } },
						{ "layer", { { "description", "The terrain layer painted along it: its name (or part of it, any case) or index; -1 none" } } },
						{ "generate", Prop("boolean", "Generate the route through the waypoints") },
						{ "apply", Prop("boolean", "Lay it into the terrain") } }, { "entity" }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						if (!scene.GetEnvironment().terrain || !scene.IsTerrainPlaced()) {
							return reply(Mcp::Result::Error("No terrain: turn on the environment's terrain first"));
						}
						auto& registry = scene.GetSceneGraph().GetRegistry();
						if (!registry.Has<Fox::Scene::TerrainPathComponent>(e)) registry.Add<Fox::Scene::TerrainPathComponent>(e);
						auto& path = registry.Get<Fox::Scene::TerrainPathComponent>(e);
						auto& terrain = scene.GetTerrain();
						auto readPoints = [&](const json& list, std::vector<glm::vec3>& out) -> bool {
							out.clear();
							for (const json& p : list) {
								if (!p.is_array() || p.size() < 2) return false;
								glm::vec3 v = p.size() >= 3 ? glm::vec3(p[0].get<float>(), p[1].get<float>(), p[2].get<float>())
									: glm::vec3(p[0].get<float>(), 0.0f, p[1].get<float>());
								if (!terrain.HeightAt(v.x, v.z, v.y)) return false;
								out.push_back(v);
							}
							return true;
						};
						if (args.contains("waypoints") && !readPoints(args["waypoints"], path.waypoints)) {
							return reply(Mcp::Result::Error("waypoints: each [x, z] or [x, y, z], on the terrain"));
						}
						if (args.contains("points")) {
							if (!readPoints(args["points"], path.points)) return reply(Mcp::Result::Error("points: each [x, z] or [x, y, z], on the terrain"));
							path.waypoints.clear();
						}
						if (args.contains("layer")) {
							const json& layer = args["layer"];
							if (layer.is_number_integer()) {
								path.layer = std::clamp(layer.get<int>(), -1, terrain.settings.LayerCount() - 1);
							}
							else if (layer.is_string()) {
								const std::string wanted = Lower(layer.get<std::string>());
								path.layer = -1;
								for (int i = 0; i < terrain.settings.LayerCount() && path.layer < 0; i++) {
									if (Lower(terrain.settings.layers[i].name).find(wanted) != std::string::npos) path.layer = i;
								}
								if (path.layer < 0) {
									std::string names;
									for (const auto& l : terrain.settings.layers) names += (names.empty() ? "" : ", ") + l.name;
									return reply(Mcp::Result::Error("No terrain layer named \"" + layer.get<std::string>() + "\". Layers: " + names));
								}
							}
						}
						gizmo.Select(e);
						bool ok = true;
						if (args.value("generate", false)) ok = pathEditor.Generate(scene, gizmo);
						if (ok && args.value("apply", false)) ok = pathEditor.Apply(scene, gizmo);
						const json result = { { "id", IdOf(e) }, { "points", path.points.size() }, { "waypoints", path.waypoints.size() },
							{ "length", Fox::Scene::TerrainPaths::Length(path.points, path.closed) }, { "status", pathEditor.GetStatus() },
							{ "layer", path.layer >= 0 && path.layer < terrain.settings.LayerCount() ? json(terrain.settings.layers[path.layer].name) : json(nullptr) } };
						if (!ok) return reply(Mcp::Result::Error(result.dump(1, '\t')));
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					});

				add("face", "Face",
					"Facial expressions and talking on an entity whose model has morph targets (the component face: expressions and "
					"visemes as sets of target weights, blinking; the defaults for its model's targets are made when it gets one). "
					"expression: shows one by name (empty: Neutral), at weight, blended over blend seconds. say: a line of text its "
					"mouth moves through (lip sync from the letters), over duration seconds (0: its speech rate), at intensity. "
					"stop: stops talking. look_at: the eyes follow an entity (\"Camera\": the view; empty: the gaze); gaze: [yaw, pitch] "
					"degrees the eyes turn to (+ yaw to its left, + pitch up). Works in edit mode too (the face's inEditor). The answer: "
					"its expressions, visemes, what it shows, where its eyes look and whether it talks.",
					Schema({ { "entity", ENTITY_REF },
						{ "expression", Prop("string", "An expression's name (Neutral, Happy, Laughing, Sad, Angry, Surprised, Scared, Sleepy, Suspicious, or its own)") },
						{ "weight", Prop("number", "How much of the expression (default 1)") },
						{ "blend", Prop("number", "Seconds to blend into it (default: the face's blend time)") },
						{ "say", Prop("string", "A line to say") },
						{ "duration", Prop("number", "Seconds the line takes (0: its speech rate)") },
						{ "intensity", Prop("number", "How far the mouth moves (default 1)") },
						{ "stop", Prop("boolean", "Stop talking") },
						{ "look_at", Prop("string", "An entity the eyes follow, \"Camera\" for the view, empty for the gaze") },
						{ "gaze", { { "type", "array" }, { "description", "[yaw, pitch] degrees the eyes turn to" }, { "items", { { "type", "number" } } } } } },
						{ "entity" }),
					false, [this, resolve](const json& args, Mcp::Reply reply) {
						Entity e;
						if (!resolve(args, "entity", e, reply)) return;
						auto& scene = *raytracingScene;
						if (scene.GetMorphTargetNames(e).empty()) {
							return reply(Mcp::Result::Error("Its model has no morph targets (shape keys) for a face to move"));
						}
						Fox::Scene::FaceComponent* face = scene.EnsureFace(e);
						if (!face) return reply(Mcp::Result::Error("No such entity"));
						if (args.contains("expression")) {
							const std::string name = args["expression"].get<std::string>();
							if (!scene.SetFaceExpression(e, name, args.value("weight", 1.0f), args.value("blend", -1.0f))) {
								std::string names;
								for (const auto& pose : face->expressions) names += (names.empty() ? "" : ", ") + pose.name;
								return reply(Mcp::Result::Error("No expression named \"" + name + "\". Expressions: " + names));
							}
						}
						if (args.value("stop", false)) scene.FaceStopTalking(e);
						if (args.contains("gaze") && args["gaze"].is_array() && args["gaze"].size() >= 2) {
							scene.SetFaceGaze(e, args["gaze"][0].get<float>(), args["gaze"][1].get<float>());
						}
						if (args.contains("look_at")) scene.SetFaceLookAt(e, args["look_at"].get<std::string>());
						if (args.contains("say")) scene.FaceSay(e, args["say"].get<std::string>(), args.value("duration", 0.0f), args.value("intensity", 1.0f));
						json expressions = json::array(), visemes = json::array();
						for (const auto& pose : face->expressions) expressions.push_back(pose.name);
						for (const auto& pose : face->visemes) visemes.push_back(pose.name);
						const json result = { { "id", IdOf(e) }, { "expressions", expressions }, { "visemes", visemes },
							{ "expression", face->expression }, { "weight", face->expressionWeight }, { "talking", face->state.talking },
							{ "line", face->state.talking ? json(face->state.line) : json(nullptr) },
							{ "speech_seconds", face->state.speechLength }, { "blink_targets", face->blinkTargets },
							{ "look_at", face->lookAt }, { "gaze", { face->gazeYaw, face->gazePitch } },
							{ "eyes_now", { face->state.eyeYaw, face->state.eyePitch } },
							{ "eye_targets", { { "left", face->eyeLeft }, { "right", face->eyeRight }, { "up", face->eyeUp }, { "down", face->eyeDown } } } };
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					});

				mcp.SetTools(std::move(tools));
			}

			// --- Every frame ---

			void VulkanRHI::UpdateMcp(float deltaTime) {
				if (!mcpInitialized) {
					mcpInitialized = true;
					// A published game has no editor and no server
					if (Fox::Platform::GetGameConfig().enabled) {
						return;
					}
					mcpSettings = Fox::Editor::McpServer::LoadSettings();
					RegisterMcpTools();
					if (mcpSettings.enabled && !mcp.Start(mcpSettings, mcpError)) {
						std::cout << "MCP: " << mcpError << "\n";
					}
				}
				if (!mcp.IsRunning() && mcpWaits.empty() && mcpShots.empty() && mcpCommands.empty() && mcpKeys.empty()) {
					return;
				}

				mcp.Pump();

				// Keys held for the agent
				for (auto it = mcpKeys.begin(); it != mcpKeys.end();) {
					it->second -= deltaTime;
					it = it->second <= 0.0f ? mcpKeys.erase(it) : std::next(it);
				}

				// Waits that are over
				for (auto& wait : mcpWaits) {
					wait.seconds -= deltaTime;
					wait.frames--;
				}
				const bool building = raytracingScene->HasStructureChanged() || raytracingScene->HaveTreesChanged();
				for (size_t i = 0; i < mcpWaits.size();) {
					McpWait& wait = mcpWaits[i];
					if (wait.frames > 0 || wait.seconds > 0.0 || (wait.untilBuilt && building) || (wait.until && !wait.until())) {
						i++;
						continue;
					}
					std::string problem;
					if (wait.untilBuilt) {
						bool isError = false;
						const std::string status = sceneEditor.GetStatus(isError);
						if (isError) problem = status;
					}
					auto done = std::move(wait.done);
					mcpWaits.erase(mcpWaits.begin() + i);
					done(problem);
				}

				// A screenshot due this frame: taken as the frame is drawn
				for (auto& shot : mcpShots) {
					shot.framesLeft--;
				}
				screenshotThisFrame = std::any_of(mcpShots.begin(), mcpShots.end(), [](const McpShot& shot) { return shot.framesLeft <= 0; });
				screenshotHidesEditor = screenshotThisFrame && std::none_of(mcpShots.begin(), mcpShots.end(),
					[](const McpShot& shot) { return shot.framesLeft <= 0 && shot.editorWindows; });
			}

			void VulkanRHI::RunMcpCommands() {
				// After BuildMenus: this frame's commands are there
				std::vector<McpCommand> commands;
				commands.swap(mcpCommands);
				auto& graph = raytracingScene->GetSceneGraph();
				for (McpCommand& command : commands) {
					const auto& all = shell.GetCommands();
					if (command.list) {
						nlohmann::json list = nlohmann::json::array();
						for (const auto& c : all) {
							if (c.path.empty() || c.path.back() == '-' || c.path.back() == '/' || !c.run) continue;
							if (!command.filter.empty() && Lower(c.path).find(command.filter) == std::string::npos) continue;
							nlohmann::json entry = { { "path", c.path } };
							if (!c.enabled) entry["enabled"] = false;
							if (c.checked >= 0) entry["checked"] = c.checked == 1;
							if (!c.shortcut.empty()) entry["shortcut"] = c.shortcut;
							list.push_back(entry);
						}
						command.reply(Mcp::Result::Text(list.dump(1, '\t')));
						continue;
					}
					const Fox::Editor::EditorShell::Command* found = nullptr;
					for (const auto& c : all) {
						if (c.path == command.path) found = &c;
					}
					if (!found) {
						// Any case, or the end of a path ("Point Light")
						std::vector<const Fox::Editor::EditorShell::Command*> matches;
						const std::string wanted = Lower(command.path);
						for (const auto& c : all) {
							const std::string path = Lower(c.path);
							if (path == wanted || (path.size() > wanted.size() && path.compare(path.size() - wanted.size(), wanted.size(), wanted) == 0
								&& path[path.size() - wanted.size() - 1] == '/')) {
								matches.push_back(&c);
							}
						}
						if (matches.size() == 1) found = matches[0];
						else if (matches.size() > 1) {
							std::string paths;
							for (auto* m : matches) paths += "\n" + m->path;
							command.reply(Mcp::Result::Error("Several commands match:" + paths));
							continue;
						}
					}
					if (!found || !found->run) {
						command.reply(Mcp::Result::Error("No command \"" + command.path + "\" (list_editor_commands lists them)"));
						continue;
					}
					if (!found->enabled) {
						command.reply(Mcp::Result::Error(found->path + " cannot run now (does it need a selected entity? select_entity)"));
						continue;
					}
					const std::string path = found->path;
					found->run();
					// What it made or chose shows a frame later (deferred commands run between frames)
					McpWait wait;
					wait.frames = 2;
					wait.untilBuilt = true;
					auto reply = command.reply;
					wait.done = [this, reply, path](const std::string& problem) mutable {
						auto& graph = raytracingScene->GetSceneGraph();
						nlohmann::json result = { { "ran", path } };
						const Entity selected = gizmo.GetSelected();
						if (graph.IsValid(selected)) result["selected"] = { { "id", IdOf(selected) }, { "name", graph.GetName(selected) } };
						bool isError = false;
						const std::string status = sceneEditor.GetStatus(isError);
						if (!problem.empty()) result["rebuild_error"] = problem;
						else if (!status.empty()) result["status"] = status;
						reply(Mcp::Result::Text(result.dump(1, '\t')));
					};
					mcpWaits.push_back(std::move(wait));
				}
				(void)graph;
			}

			void VulkanRHI::RecordScreenshotCopy(VkCommandBuffer cmd, uint32_t imageIndex) {
				const VkExtent2D extent = capabilities.currentExtent;
				const VkDeviceSize size = static_cast<VkDeviceSize>(extent.width) * extent.height * 4;
				if (!screenshotBuffer || screenshotBufferSize < size) {
					screenshotBuffer = std::make_unique<Buffer>(device, physicalDevice, size, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
						VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
					screenshotBufferSize = size;
				}
				const VkImage image = swapchain->GetImage(imageIndex);
				VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
				barrier.srcAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
				barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
				barrier.oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
				barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				barrier.image = image;
				barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

				VkBufferImageCopy region{};
				region.imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 };
				region.imageExtent = { extent.width, extent.height, 1 };
				vkCmdCopyImageToBuffer(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, screenshotBuffer->Get(), 1, &region);

				barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
				barrier.dstAccessMask = 0;
				barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
				barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
				screenshotRecorded = true;
				screenshotExtent = extent;
			}

			void VulkanRHI::FinishScreenshots() {
				if (!screenshotRecorded) {
					return;
				}
				screenshotRecorded = false;
				screenshotThisFrame = false;
				vkQueueWaitIdle(graphicsQueue);

				const uint32_t width = screenshotExtent.width, height = screenshotExtent.height;
				std::vector<unsigned char> pixels(static_cast<size_t>(width) * height * 4);
				std::memcpy(pixels.data(), screenshotBuffer->Map(), pixels.size());
				screenshotBuffer->Unmap();
				const bool bgra = surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM || surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB;

				// Every shot due now gets this frame, at its size
				for (size_t i = 0; i < mcpShots.size();) {
					McpShot& shot = mcpShots[i];
					if (shot.framesLeft > 0) {
						i++;
						continue;
					}
					const uint32_t outWidth = std::min<uint32_t>(width, static_cast<uint32_t>(shot.maxWidth));
					const uint32_t outHeight = std::max<uint32_t>(1, static_cast<uint32_t>(static_cast<uint64_t>(height) * outWidth / std::max(width, 1u)));
					std::vector<unsigned char> rgb(static_cast<size_t>(outWidth) * outHeight * 3);
					// Each pixel the average of the ones it covers
					for (uint32_t y = 0; y < outHeight; y++) {
						const uint32_t y0 = y * height / outHeight, y1 = std::max(y0 + 1, (y + 1) * height / outHeight);
						for (uint32_t x = 0; x < outWidth; x++) {
							const uint32_t x0 = x * width / outWidth, x1 = std::max(x0 + 1, (x + 1) * width / outWidth);
							uint32_t sum[3] = {};
							for (uint32_t sy = y0; sy < y1; sy++) {
								for (uint32_t sx = x0; sx < x1; sx++) {
									const unsigned char* p = &pixels[(static_cast<size_t>(sy) * width + sx) * 4];
									sum[0] += bgra ? p[2] : p[0];
									sum[1] += p[1];
									sum[2] += bgra ? p[0] : p[2];
								}
							}
							const uint32_t count = (y1 - y0) * (x1 - x0);
							unsigned char* out = &rgb[(static_cast<size_t>(y) * outWidth + x) * 3];
							for (int c = 0; c < 3; c++) out[c] = static_cast<unsigned char>(sum[c] / count);
						}
					}
					std::vector<unsigned char> png;
					stbi_write_png_to_func([](void* context, void* data, int size) {
						auto* bytes = static_cast<std::vector<unsigned char>*>(context);
						bytes->insert(bytes->end(), static_cast<unsigned char*>(data), static_cast<unsigned char*>(data) + size);
					}, &png, static_cast<int>(outWidth), static_cast<int>(outHeight), 3, rgb.data(), static_cast<int>(outWidth * 3));

					std::string caption = std::to_string(outWidth) + "x" + std::to_string(outHeight);
					if (raytracingScene->IsPlaying()) {
						char time[64];
						std::snprintf(time, sizeof(time), ", playing, game time %.2f s", raytracingScene->GetClock().time);
						caption += time;
						caption += LooksThroughGameCamera() ? ", through the game camera" : ", free camera";
					}
					else {
						caption += ", editing (editor camera)";
					}
					shot.reply(png.empty() ? Mcp::Result::Error("Could not encode the picture") : Mcp::Result::Image(Base64(png), caption));
					mcpShots.erase(mcpShots.begin() + i);
				}
			}

			// --- Window > AI Agent (MCP) ---

			void VulkanRHI::DrawMcpWindow(bool* open) {
				if (!ImGui::Begin("AI Agent (MCP)", open)) {
					ImGui::End();
					return;
				}
				const bool running = mcp.IsRunning();
				auto save = [this] {
					std::string error;
					if (!Fox::Editor::McpServer::SaveSettings(mcpSettings, error)) mcpError = error;
				};

				ImGui::TextWrapped("Lets an AI agent (Claude Code, Claude Desktop or another MCP client) build and test the game with "
					"the editor: the scene, entities and components, play mode, scripts, cutscenes, files, screenshots and every menu command.");
				ImGui::Spacing();

				bool enabled = running;
				if (ImGui::Checkbox("Enable MCP server", &enabled)) {
					mcpError.clear();
					if (enabled) {
						if (mcpSettings.requireToken && mcpSettings.token.empty()) mcpSettings.token = Fox::Editor::McpServer::MakeToken();
						mcpSettings.enabled = mcp.Start(mcpSettings, mcpError);
					}
					else {
						mcp.Stop();
						mcpSettings.enabled = false;
					}
					save();
				}
				ImGui::SetItemTooltip("Listens on this computer only (127.0.0.1). Stays on the next time the editor starts.");

				ImGui::SameLine();
				if (running) {
					const bool active = mcp.HasRecentClient(10.0);
					ImGui::TextColored(active ? ImVec4(0.45f, 0.9f, 0.45f, 1.0f) : ImVec4(0.9f, 0.8f, 0.4f, 1.0f), active ? "Agent connected" : "Waiting for an agent");
				}
				else {
					ImGui::TextDisabled("Off");
				}
				if (!mcpError.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", mcpError.c_str());
				}

				ImGui::BeginDisabled(running);
				int port = mcpSettings.port;
				ImGui::SetNextItemWidth(120.0f * uiScale);
				if (ImGui::InputInt("Port", &port, 0, 0)) {
					mcpSettings.port = std::clamp(port, 1, 65535);
					save();
				}
				if (ImGui::Checkbox("Require a token", &mcpSettings.requireToken)) {
					if (mcpSettings.requireToken && mcpSettings.token.empty()) mcpSettings.token = Fox::Editor::McpServer::MakeToken();
					save();
				}
				ImGui::SetItemTooltip("Clients send it as \"Authorization: Bearer <token>\": other programs on this computer cannot use the editor without it.");
				ImGui::EndDisabled();
				if (running) {
					ImGui::SameLine();
					ImGui::TextDisabled("(stop the server to change these)");
				}

				const std::string url = "http://127.0.0.1:" + std::to_string(mcpSettings.port) + "/mcp";
				ImGui::SeparatorText("Connect an agent");
				ImGui::Text("Server URL: %s", url.c_str());
				ImGui::SameLine();
				if (ImGui::SmallButton("Copy##url")) ImGui::SetClipboardText(url.c_str());

				const std::string header = mcpSettings.requireToken ? " --header \"Authorization: Bearer " + mcpSettings.token + "\"" : std::string();
				const std::string claudeCode = "claude mcp add --transport http fox-engine " + url + header;
				ImGui::TextDisabled("Claude Code (in a terminal):");
				ImGui::TextWrapped("%s", claudeCode.c_str());
				if (ImGui::SmallButton("Copy command")) ImGui::SetClipboardText(claudeCode.c_str());

				nlohmann::json config = { { "mcpServers", { { "fox-engine", { { "type", "http" }, { "url", url } } } } } };
				if (mcpSettings.requireToken) config["mcpServers"]["fox-engine"]["headers"] = { { "Authorization", "Bearer " + mcpSettings.token } };
				const std::string configText = config.dump(2);
				ImGui::TextDisabled("Or a client's JSON configuration (.mcp.json):");
				ImGui::SameLine();
				if (ImGui::SmallButton("Copy JSON")) ImGui::SetClipboardText(configText.c_str());
				if (mcpSettings.requireToken) {
					ImGui::TextDisabled("Token:");
					ImGui::SameLine();
					ImGui::TextUnformatted(mcpSettings.token.c_str());
					ImGui::SameLine();
					ImGui::BeginDisabled(running);
					if (ImGui::SmallButton("New token")) {
						mcpSettings.token = Fox::Editor::McpServer::MakeToken();
						save();
					}
					ImGui::EndDisabled();
				}

				ImGui::SeparatorText("Activity");
				if (running) {
					const std::string client = mcp.GetClientName();
					ImGui::Text("%s   |   %llu tool calls   |   %zu tools", client.empty() ? "No agent yet" : client.c_str(),
						static_cast<unsigned long long>(mcp.GetCallCount()), mcp.GetToolCount());
				}
				if (ImGui::SmallButton("Clear")) mcp.ClearActivity();
				ImGui::BeginChild("##mcpActivity", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
				const auto activity = mcp.GetActivity();
				for (const auto& entry : activity) {
					ImGui::TextDisabled("%s", entry.time.c_str());
					ImGui::SameLine();
					if (entry.isError) ImGui::TextColored(ImVec4(1.0f, 0.5f, 0.45f, 1.0f), "%s", entry.text.c_str());
					else ImGui::TextUnformatted(entry.text.c_str());
				}
				if (!activity.empty() && activity.size() != mcpActivitySeen) {
					ImGui::SetScrollHereY(1.0f);
					mcpActivitySeen = activity.size();
				}
				ImGui::EndChild();
				ImGui::End();
			}
		}
	}
}
