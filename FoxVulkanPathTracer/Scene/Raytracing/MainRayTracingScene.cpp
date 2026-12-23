#include "FoxRenderer.h"

#include <filesystem>
#include <future>
#include <optional>
#include <random>
#include <set>
#include <unordered_set>
#include <unordered_map>

namespace Fox {

	namespace Scene {

			Fox::Graphics::Vulkan::Material SurfaceMaterial::ToMaterial() const {
				Fox::Graphics::Vulkan::Material material;
				material.baseColor[0] = color.r;
				material.baseColor[1] = color.g;
				material.baseColor[2] = color.b;
				material.roughness = roughness;
				material.metallic = metallic;
				material.transmission = transmission;
				if (transmission > 0.0f && ior > 0.0f) {
					material.ior = ior;
					const float attenuation[3] = { attenuationColor.r, attenuationColor.g, attenuationColor.b };
					material.SetAttenuation(attenuation, attenuationDistance);
				}
				const float strength = std::max(emissionStrength, 0.0f);
				for (int c = 0; c < 3; c++) {
					material.emissive[c] = std::max(emission[c], 0.0f) * strength;
				}
				return material;
			}

		namespace RayTracing {

			using Fox::Scene::MeshComponent;
			using Fox::Scene::LightComponent;

			void MainRayTracingScene::Initialize() {
				textureLibrary = std::make_unique<Fox::Scene::TextureLibrary>(device, physicalDevice, commandPool->Get(), queue);
				materialLibrary = std::make_unique<Fox::Scene::Materials::MaterialLibrary>(*textureLibrary,
					[this](int texture, int width, int height, std::vector<uint8_t> rgba) {
						UpdateTextureRegion(texture, 0, 0, static_cast<uint32_t>(width), static_cast<uint32_t>(height), std::move(rgba));
					});

				// The scene comes from its file; without one it starts empty (ground and sun only)
				// (A published game: its start scene)
				std::string error;
				const Fox::Platform::GameConfig& game = Fox::Platform::GetGameConfig();
				const std::string sceneFile = game.enabled && !game.scene.empty() ? game.scene : std::string(DEFAULT_SCENE_FILE);
				if (Fox::Core::Project::Exists(sceneFile)) {
					CameraPose camera;
					if (!LoadFromFile(sceneFile, camera, error)) {
						std::cout << "Scene: " << error << "\n";
					}
					else if (game.enabled && !game.sceneSource.empty()) {
						scenePath = game.sceneSource; // As the scripts know it
					}
				}
				else {
					CreateSun(graph);
					std::cout << "Scene: no " << sceneFile << ", starting with an empty scene\n";
				}

				// Sound, then C# scripts (Scripts/*.cs)
				audio = std::make_unique<Fox::Audio::AudioEngine>();
				InitializeScripts();

				if (!RebuildScene(error)) {
					std::cout << "Scene: " << error << "\n";
				}
			}

			namespace {
				std::string ModelKey(const std::string& file, bool displacement, const Fox::Graphics::Geometry::SurfaceDetail& detail = {}) {
					return file + (displacement ? "|displaced" : "") + (detail.Active() ? "|detail|" + detail.Key() : "");
				}

				// Displacement: glTF has no height maps, so the relief is reconstructed from the normal maps (see
				// Graphics/Geometry/Displacement.h). Default budget: up to 4 M triangles per model.
				Fox::Graphics::Geometry::DisplacementSettings ModelDisplacement(bool displacement) {
					Fox::Graphics::Geometry::DisplacementSettings settings;
					settings.enabled = displacement;
					return settings;
				}
			}

			Fox::Graphics::Geometry::Vulkan::Mesh& MainRayTracingScene::LoadModel(const std::string& file, bool displacement,
				const Fox::Graphics::Geometry::SurfaceDetail& detail) {
				const std::string key = ModelKey(file, displacement, detail);
				if (auto it = loadedModels.find(key); it != loadedModels.end()) {
					return *it->second;
				}

				auto mesh = std::make_unique<Fox::Graphics::Geometry::Vulkan::Mesh>(device, physicalDevice, queue, queueFamily);
				mesh->LoadFromGLTF(file, ModelDisplacement(displacement), detail);
				modelSources[key] = { file, displacement, detail };
				return *(loadedModels[key] = std::move(mesh));
			}

			void MainRayTracingScene::PrefetchAssets(const std::vector<Entity>& entities) {
				auto& registry = graph.GetRegistry();

				// Model files: of models and clutter, each once
				struct ModelToLoad {
					std::string file;
					bool displacement;
					Fox::Graphics::Geometry::SurfaceDetail detail;
				};
				std::vector<ModelToLoad> models;
				std::set<std::string> keys;
				auto model = [&](const std::string& file, bool displacement, const Fox::Graphics::Geometry::SurfaceDetail& detail = {}) {
					const std::string key = ModelKey(file, displacement, detail);
					if (!file.empty() && !loadedModels.count(key) && keys.insert(key).second) {
						models.push_back({ file, displacement, detail });
					}
				};
				// Image files: colour ones (read as RGBA) and grey ones (one channel), as the library reads them
				std::vector<std::string> colour, grey;
				auto surface = [&](const std::string& albedo, const std::string& normal, const std::vector<std::string>& greyFiles) {
					colour.push_back(albedo);
					colour.push_back(normal);
					grey.insert(grey.end(), greyFiles.begin(), greyFiles.end());
				};
				for (Entity entity : entities) {
					if (const MeshComponent* mesh = registry.TryGet<MeshComponent>(entity); mesh && mesh->type == MeshComponent::Type::Model) {
						model(mesh->file, mesh->displacement, mesh->detail);
					}
					if (const Fox::Scene::ClutterComponent* clutter = registry.TryGet<Fox::Scene::ClutterComponent>(entity); clutter && clutter->enabled) {
						model(clutter->model, false);
					}
					if (const Fox::Scene::FlockComponent* flock = registry.TryGet<Fox::Scene::FlockComponent>(entity); flock && flock->enabled) {
						model(flock->model, false);
					}
				}
				if (environment.terrain && terrain.IsCreated()) {
					for (const Fox::Scene::TerrainLayer& layer : terrain.settings.layers) {
						surface(layer.albedo, layer.normal, { layer.occlusion, layer.roughness, layer.metallic });
						colour.push_back(layer.height);
					}
				}
				std::set<const Tree*> trees;
				for (Entity entity : GetTreeEntities()) {
					const Tree* tree = GetTree(entity);
					if (tree && trees.insert(tree).second) {
						for (const Fox::Scene::SurfaceTextures* textures : { &tree->look.bark, &tree->look.leaf }) {
							surface(textures->albedo, textures->normal, { textures->occlusion, textures->roughness, textures->metallic, textures->displacement });
						}
					}
				}
				if (models.empty() && colour.empty() && grey.empty()) {
					return;
				}

				// The images on one thread (which decodes them on all cores), the models on this one (the same); a
				// file that fails is left for LoadModel, which reports it where it is used
				auto images = std::async(std::launch::async, [&]() { textureLibrary->Prefetch(colour, grey); });
				std::vector<std::optional<Fox::Graphics::Geometry::Vulkan::Mesh::ParsedGLTF>> parsed(models.size());
				Fox::Core::ParallelFor(models.size(), [&](size_t i) {
					try {
						parsed[i] = Fox::Graphics::Geometry::Vulkan::Mesh::ParseGLTF(models[i].file, ModelDisplacement(models[i].displacement), models[i].detail);
					}
					catch (const std::exception&) {
					}
				});
				images.get();

				// The GPU part, here: the models' textures are uploaded
				for (size_t i = 0; i < models.size(); i++) {
					if (parsed[i]) {
						auto mesh = std::make_unique<Fox::Graphics::Geometry::Vulkan::Mesh>(device, physicalDevice, queue, queueFamily);
						mesh->LoadFromParsed(std::move(*parsed[i]));
						parsed[i].reset();
						const std::string key = ModelKey(models[i].file, models[i].displacement, models[i].detail);
						loadedModels[key] = std::move(mesh);
						modelSources[key] = { models[i].file, models[i].displacement, models[i].detail };
					}
				}
			}

			bool MainRayTracingScene::HasTexturedWorld() {
				return environment.terrain || graph.GetRegistry().Count<MeshComponent>() > 0;
			}

			int MainRayTracingScene::ApplyTextureLimit() {
				using Fox::Graphics::Geometry::Vulkan::Mesh;
				auto& manager = Fox::Graphics::Managers::Vulkan::TextureManager::Get();
				const int maxBaked = static_cast<int>(std::min(manager.GetSizeLimit(), 2048u));
				if (maxBaked != materialLibrary->GetMaxBakedSize()) {
					// (What waits to be written into them has their old size; they are all made again)
					DropTextureUpdates([&](int texture) { return manager.IsBaked(static_cast<uint32_t>(texture)); });
					materialLibrary->SetMaxBakedSize(maxBaked);
				}

				// Models: the file parsed again, some at a time on all cores (their images take much memory decoded)
				int count = 0;
				std::vector<std::pair<Mesh*, const ModelSource*>> models;
				for (auto& [key, mesh] : loadedModels) {
					const auto source = modelSources.find(key);
					const auto& indices = mesh->GetTextureIndices();
					const auto shorts = std::count_if(indices.begin(), indices.end(), [&](uint32_t index) { return manager.IsShort(index); });
					if (source != modelSources.end() && shorts > 0) {
						models.emplace_back(mesh.get(), &source->second);
						count += static_cast<int>(shorts);
					}
				}
				constexpr size_t AT_ONCE = 8;
				for (size_t first = 0; first < models.size(); first += AT_ONCE) {
					const size_t n = std::min(AT_ONCE, models.size() - first);
					std::optional<Mesh::ParsedGLTF> parsed[AT_ONCE];
					Fox::Core::ParallelFor(n, [&](size_t i) {
						const ModelSource& source = *models[first + i].second;
						try {
							parsed[i] = Mesh::ParseGLTF(source.file, ModelDisplacement(source.displacement), source.detail);
						}
						catch (const std::exception&) { // Gone since: its textures stay as they are
						}
					});
					for (size_t i = 0; i < n; i++) {
						if (parsed[i]) {
							models[first + i].first->ReloadShortTextures(*parsed[i]);
						}
					}
				}
				return count + textureLibrary->ReloadShortTextures();
			}

			bool MainRayTracingScene::RebuildScene(std::string& error) {
				rebuildCount++;
				graph.UpdateTransforms();
				Clear();
				objectEntities.clear();
				rigged.clear();
				materialUsers.clear();
				std::string problems;

				auto& registry = graph.GetRegistry();
				const std::vector<Entity> entities = graph.DepthFirst();

				// Detailed variants of models that no mesh asks for any more (its sliders moved on): each can be
				// millions of triangles
				{
					std::set<std::string> wanted;
					registry.Each<MeshComponent>([&](Entity, MeshComponent& mesh) {
						if (mesh.type == MeshComponent::Type::Model) wanted.insert(ModelKey(mesh.file, mesh.displacement, mesh.detail));
					});
					bool waited = false;
					for (auto it = loadedModels.begin(); it != loadedModels.end();) {
						if (it->first.find("|detail|") != std::string::npos && !wanted.count(it->first)) {
							if (!waited) {
								vkDeviceWaitIdle(device); // The last frame may still read its textures
								waited = true;
							}
							modelBottoms.erase(it->first);
							modelSources.erase(it->first);
							it = loadedModels.erase(it);
						}
						else {
							++it;
						}
					}
				}
				// (As NodeMaterials asks for them)
				std::set<std::string> materialOwners;
				registry.Each<Fox::Scene::MaterialComponent>([&](Entity entity, Fox::Scene::MaterialComponent& component) {
					for (size_t slot = 0; !component.parameters.empty() && slot <= component.slots.size(); slot++) {
						materialOwners.insert(component.For(slot) + "\n" + MaterialOwner(entity));
					}
				});
				materialLibrary->ForgetOthers(materialOwners);
				PrefetchAssets(entities);
				auto placed = [&](Entity entity, MeshComponent& mesh, const glm::mat4& world) {
					mesh.object = GetObjectCount() - 1;
					mesh.placed = true;
					mesh.placedMatrix = world;
					mesh.shown = true;
					SetObjectTransform(mesh.object, graph.GetWorldTransform(entity)); // Exactly, when it can be
					objectEntities.resize(GetObjectCount());
					objectEntities[mesh.object] = entity;
				};

				// Static content: models and spheres, then the ground and sun. A placement can take up to three top
				// level instances (one per surface kind); half the room goes to them, the rest to trees.
				const size_t staticBudget = 8'192; // The rest: trees and clutter
				size_t leftOut = 0;
				for (Entity entity : entities) {
					MeshComponent* mesh = registry.TryGet<MeshComponent>(entity);
					if (!mesh) {
						continue;
					}
					mesh->placed = false;
					if (mesh->type != MeshComponent::Type::Tree && GetObjectCount() >= staticBudget) {
						leftOut++;
						continue;
					}
					const glm::mat4 world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					const std::string& name = graph.GetName(entity);

					if (mesh->type == MeshComponent::Type::Model) {
						if (mesh->file.empty()) {
							continue;
						}
						try {
							// Rigged (the file has a skin): a skinned mesh, posed by its Animator
							const auto& model = LoadModel(mesh->file, mesh->displacement, mesh->detail);
							// Node materials (a Material component) in place of the model's own
							Fox::Scene::MaterialComponent* nodeMaterial = registry.TryGet<Fox::Scene::MaterialComponent>(entity);
							std::vector<Fox::Graphics::Vulkan::Material> materials = model.GetMaterials();
							uint64_t variant = 0;
							const bool riggedModel = model.GetSkin() != nullptr;
							const bool custom = nodeMaterial && NodeMaterials(entity, *nodeMaterial, materials, &variant, false);
							bool placedRigged = false;
							if (riggedModel) {
								placedRigged = PlaceRigged(entity, mesh->file, model, world, name, problems, custom ? &materials : nullptr);
							}
							if (!placedRigged) {
								SetReserveGlow(nodeMaterial && GlowMayChange(*nodeMaterial));
								AddMesh(model, world, name, custom ? &materials : nullptr, variant);
								SetReserveGlow(false);
							}
							placed(entity, *mesh, world);
							if (nodeMaterial) {
								AddMaterialUser(entity, model.GetMaterials(), materials, placedRigged);
							}
						}
						catch (const std::exception& e) {
							problems += std::string(problems.empty() ? "" : "; ") + mesh->file + ": " + e.what();
						}
					}
					else if (mesh->IsShape()) {
						Fox::Graphics::Vulkan::Material material = mesh->material.ToMaterial();
						if (!mesh->material.emissionMap.empty() && mesh->material.emissionStrength > 0.0f) {
							material.emissiveTexture = textureLibrary->Texture(mesh->material.emissionMap, true);
						}
						Fox::Scene::MaterialComponent* nodeMaterial = registry.TryGet<Fox::Scene::MaterialComponent>(entity);
						std::vector<Fox::Graphics::Vulkan::Material> materials{ material };
						if (nodeMaterial) {
							NodeMaterials(entity, *nodeMaterial, materials, nullptr, false);
						}
						// As many segments as its size needs: 128 from half a metre up, fewer below (smooth normals hide the
						// facets). A glowing sphere's every triangle is a light, sampled and, as it moves, moved: 32 at most
						// below a metre (90 small glowing spheres at 128 made 1.45 million lights)
						const float worldRadius = mesh->radius * std::max({ glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2])) });
						const bool mayGlow = nodeMaterial && GlowMayChange(*nodeMaterial);
						SetReserveGlow(mayGlow);
						const bool glows = mayGlow || materials[0].emissive[0] > 0.0f || materials[0].emissive[1] > 0.0f || materials[0].emissive[2] > 0.0f;
						if (mesh->type == MeshComponent::Type::Sphere && !mesh->detail.Active()) {
							uint32_t segments = static_cast<uint32_t>(std::clamp(std::ceil(worldRadius * 256.0f), 24.0f, 128.0f));
							if (glows && worldRadius < 1.0f) {
								segments = std::min(segments, 32u);
							}
							AddSphere(glm::vec3(0.0f), mesh->radius, materials[0], name, segments);
						}
						else {
							// Cube, plane, cylinder, cone (Scene/Shapes.cpp); a sphere with surface detail. Subdivision adds
							// the detail, so a detailed shape starts from fewer segments around.
							std::vector<Fox::Graphics::Vulkan::Vertex> shapeVertices;
							std::vector<uint32_t> shapeIndices;
							uint32_t segments = Fox::Scene::ShapeSegments(worldRadius, glows);
							if (mesh->detail.iterations > 0) {
								segments = std::max(16u, segments >> std::min(mesh->detail.iterations, 2));
							}
							Fox::Scene::BuildShape(*mesh, segments, shapeVertices, shapeIndices);
							std::string detailProblem;
							Fox::Scene::ApplyShapeDetail(*mesh, shapeVertices, shapeIndices, &detailProblem);
							if (!detailProblem.empty()) {
								problems += std::string(problems.empty() ? "" : "; ") + name + ": " + detailProblem;
							}
							AddGeneratedObject(shapeVertices, shapeIndices, materials[0], glm::mat4(1.0f), name);
						}
						SetReserveGlow(false);
						placed(entity, *mesh, world);
						if (nodeMaterial) {
							AddMaterialUser(entity, { material }, materials, false);
						}
					}
				}

				if (leftOut > 0) {
					problems += std::string(problems.empty() ? "" : "; ") + std::to_string(leftOut) + " models and spheres left out (at most "
						+ std::to_string(staticBudget) + ")";
				}

				terrainPlaced = false;
				terrainGlowReserved = false;
				terrainPatchSurfaces.clear();
				terrainPatchEdited.clear();
				detailSurfaces.clear();
				detailSurfacePatch.clear();
				detailSurfaceEdited.clear();
				if (environment.terrain) {
					PlaceTerrain();
				}
				else if (environment.ground) {
					AddGroundPlane(environment.groundHeight, 2000.0f, environment.groundMaterial.ToMaterial());
				}

				// Clutter: on the ground just placed; particle effects
				PlaceClutter(entities, problems);
				PlaceFlocks(entities, problems);
				PlaceParticles(entities, problems);
				PlaceCloths(entities, problems);
				PlaceDestructibles(entities, problems);
				PlaceTexts(entities, problems);
				PlaceCanvases(entities);

				// Lights: one per entity with a light, dark while it is off (so turning it on needs no rebuild)
				for (Entity entity : entities) {
					LightComponent* light = registry.TryGet<LightComponent>(entity);
					if (!light) {
						continue;
					}
					if (light->type == LightComponent::Type::Area) {
						PlaceAreaLight(entity, *light);
						continue;
					}
					light->uploaded = light->ToLight(registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix,
						light->enabled && graph.IsActiveInHierarchy(entity));
					light->index = RayTracingScene::AddLight(light->uploaded);
					light->placed = true;
				}
				// Water: its surface (written by its simulation every frame), placed now; the simulations need the
				// scene's buffers, made by Build
				pendingWater.clear();
				for (Entity entity : entities) {
					if (Fox::Scene::WaterComponent* water = registry.TryGet<Fox::Scene::WaterComponent>(entity)) {
						water->placed = false;
						water->simulation = nullptr;
						if (water->enabled && graph.IsActiveInHierarchy(entity)) {
							PlaceWater(entity, *water);
						}
					}
				}
				objectEntities.resize(GetObjectCount());

				Build();
				structureChanged = false;

				for (PendingWater& pending : pendingWater) {
					Fox::Scene::WaterComponent& water = registry.Get<Fox::Scene::WaterComponent>(pending.entity);
					const SimulatedRange range = GetSimulatedRange(water.surface);
					const SimulatedRange spray = water.hasSpray ? GetSimulatedRange(water.spraySurface) : SimulatedRange{};
					water.simulation = std::make_shared<Fox::Scene::WaterSimulation>(device, physicalDevice, commandPool->Get(), queue,
						pending.grid, pending.bed, pending.depth, range.firstVertex, range.firstPrevious,
						GetVertexStorageBuffer(), GetBuildVertexBuffer(), GetPreviousPositionsBuffer(),
						pending.droplets, spray.firstVertex, spray.firstPrevious);
					water.placed = true;
				}
				pendingWater.clear();

				// Dynamic content: trees. Their objects went with the rest; until they are placed again they have none.
				registry.Each<MeshComponent>([](Entity, MeshComponent& mesh) {
					if (mesh.type == MeshComponent::Type::Tree) {
						mesh.placed = false;
						if (mesh.tree) {
							mesh.tree->placed = false;
						}
					}
				});
				std::string treeError;
				if (!ApplyTreeChanges(treeError)) {
					problems += std::string(problems.empty() ? "" : "; ") + treeError;
				}

				// Hidden entities stay placed, out of sight
				ForgetStalePlacements();
				SyncMeshes();
				objectsChanged = true;
				textureLibrary->DropPrefetched(); // What was not used

				error = problems;
				return problems.empty();
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddDecal(const glm::vec3& position, const std::string& image) {
				const Entity entity = graph.CreateEntity("Decal");
				Fox::Scene::Transform transform;
				transform.position = position + glm::vec3(0.0f, 0.25f, 0.0f);
				transform.rotation = RotationTowards(glm::vec3(0.0f, 1.0f, 0.0f)); // Its +Z up: it projects down
				graph.SetWorldTransform(entity, transform);
				Fox::Scene::DecalComponent decal;
				decal.image = image;
				decal.size = glm::vec3(2.0f, 2.0f, 1.0f);
				graph.GetRegistry().Add<Fox::Scene::DecalComponent>(entity, decal);
				return entity;
			}

			void MainRayTracingScene::SyncDecals() {
				struct Ordered { int layer; size_t order; GpuDecal decal; };
				std::vector<Ordered> decals;
				graph.GetRegistry().Each<Fox::Scene::DecalComponent>([&](Entity entity, Fox::Scene::DecalComponent& decal) {
					// Its images (loaded once, again when changed)
					if (decal.image != decal.loadedImage) {
						decal.loadedImage = decal.image;
						decal.imageTexture = -1;
						decal.problem.clear();
						if (!decal.image.empty()) {
							try { decal.imageTexture = textureLibrary->Texture(decal.image, true); }
							catch (const std::exception& e) { decal.problem = e.what(); }
						}
					}
					if (decal.normalMap != decal.loadedNormalMap) {
						decal.loadedNormalMap = decal.normalMap;
						decal.normalTexture = -1;
						if (!decal.normalMap.empty()) {
							try { decal.normalTexture = textureLibrary->Texture(decal.normalMap, false); }
							catch (const std::exception& e) { decal.problem = e.what(); }
						}
					}
					if (!decal.enabled || !graph.IsActiveInHierarchy(entity) || decal.opacity <= 0.0f) return;
					if (decal.imageTexture < 0 && decal.normalTexture < 0) return;

					const glm::mat4 world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					const glm::mat4 box = world * glm::scale(glm::mat4(1.0f), glm::max(decal.size, glm::vec3(1e-3f)));
					const glm::mat4 toBox = glm::inverse(box);
					GpuDecal gpu;
					for (int row = 0; row < 3; row++) {
						gpu.rows[row] = glm::vec4(toBox[0][row], toBox[1][row], toBox[2][row], toBox[3][row]);
					}
					auto axis = [&](int a) {
						const glm::vec3 v(world[a]);
						return glm::vec4(glm::dot(v, v) > 1e-12f ? glm::normalize(v) : glm::vec3(0.0f), 0.0f);
					};
					gpu.axisX = axis(0);
					gpu.axisY = axis(1);
					gpu.axisZ = axis(2);
					gpu.color = glm::vec4(decal.color, std::clamp(decal.opacity, 0.0f, 1.0f));
					gpu.imageTexture = decal.imageTexture;
					gpu.normalTexture = decal.normalTexture;
					gpu.roughness = std::clamp(decal.roughness, 0.0f, 1.0f);
					gpu.metallic = std::clamp(decal.metallic, 0.0f, 1.0f);
					gpu.normalStrength = decal.normalStrength;
					gpu.cosMaxAngle = std::cos(glm::radians(std::clamp(decal.maxAngle, 0.0f, 89.0f)));
					gpu.depthFade = std::clamp(decal.depthFade, 0.0f, 0.5f);
					gpu.flags = (decal.paintRoughness ? 1u : 0u) | (decal.paintMetallic ? 2u : 0u);
					decals.push_back({ decal.layer, decals.size(), gpu });
				});
				// By layer, in the hierarchy's order within one (a plain sort on both: the decals' vectors are over-aligned for stable_sort)
				std::sort(decals.begin(), decals.end(), [](const Ordered& a, const Ordered& b) { return a.layer != b.layer ? a.layer < b.layer : a.order < b.order; });
				std::vector<GpuDecal> list;
				list.reserve(decals.size());
				for (const Ordered& d : decals) list.push_back(d.decal);
				SetDecals(list);
			}

			void MainRayTracingScene::PlaceAreaLight(Entity entity, LightComponent& light) {
				// A unit square in the entity's XY plane, facing -Z: its normals and its triangles' winding both point
				// that way (the front a one-sided panel lights)
				std::vector<Fox::Graphics::Vulkan::Vertex> vertices(4);
				const glm::vec2 corners[4] = { { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } };
				for (int c = 0; c < 4; c++) {
					auto& v = vertices[c];
					v = Fox::Graphics::Vulkan::Vertex{};
					v.position[0] = corners[c].x; v.position[1] = corners[c].y; v.position[3] = 1.0f;
					v.normal[2] = -1.0f;
					v.uv[0] = corners[c].x + 0.5f; v.uv[1] = 0.5f - corners[c].y;
					v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
				}
				const std::vector<uint32_t> indices = { 0, 2, 1, 0, 3, 2 };
				Fox::Graphics::Vulkan::Material material{};
				material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = 0.8f; // A white diffuser
				material.roughness = 0.6f;
				const glm::vec3 emission = light.Emission();
				material.emissive[0] = emission.r; material.emissive[1] = emission.g; material.emissive[2] = emission.b;

				const glm::mat4 world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				const glm::mat4 panel = light.PanelMatrix(world);
				light.object = AddGeneratedObject(vertices, indices, material, panel, graph.GetName(entity));
				SetObjectLightsOneSided(light.object, !light.twoSided);
				SetObjectVisible(light.object, light.enabled && graph.IsActiveInHierarchy(entity));
				light.placedMatrix = panel;
				light.placedEmission = emission;
				light.placedTwoSided = light.twoSided;
				light.placed = true;
				objectEntities.resize(GetObjectCount());
				objectEntities[light.object] = entity; // A click on the panel selects its light
			}

			void MainRayTracingScene::SyncLights() {
				auto& registry = graph.GetRegistry();
				registry.Each<LightComponent>([&](Entity entity, LightComponent& light) {
					if (!light.placed) {
						return;
					}
					// An area light: its panel follows the entity, its size, glow and sides, all without a rebuild
					if (light.type == LightComponent::Type::Area) {
						if (light.object >= GetObjectCount()) {
							return;
						}
						const glm::mat4 panel = light.PanelMatrix(registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix);
						if (panel != light.placedMatrix) {
							SetObjectTransform(light.object, Decompose(panel));
							light.placedMatrix = panel;
							objectsChanged = true;
						}
						const bool show = light.enabled && graph.IsActiveInHierarchy(entity);
						if (show != IsObjectVisible(light.object)) {
							SetObjectVisible(light.object, show);
							objectsChanged = true;
						}
						const glm::vec3 emission = light.Emission();
						if (emission != light.placedEmission) {
							SetObjectEmission(light.object, emission);
							light.placedEmission = emission;
							objectsChanged = true;
						}
						if (light.twoSided != light.placedTwoSided) {
							SetObjectLightsOneSided(light.object, !light.twoSided);
							light.placedTwoSided = light.twoSided;
							objectsChanged = true;
						}
						return;
					}
					const Fox::Graphics::Vulkan::Light now = light.ToLight(registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix,
						light.enabled && graph.IsActiveInHierarchy(entity));
					if (!LightComponent::Same(now, light.uploaded)) {
						SetLight(light.index, now);
						light.uploaded = now;
						objectsChanged = true;
					}
				});
			}

			glm::quat MainRayTracingScene::RotationTowards(const glm::vec3& towardsLight) {
				const glm::vec3 direction = glm::dot(towardsLight, towardsLight) > 1e-12f ? glm::normalize(towardsLight) : glm::vec3(0.0f, 1.0f, 0.0f);
				return glm::normalize(glm::rotation(glm::vec3(0.0f, 0.0f, 1.0f), direction));
			}

			MainRayTracingScene::Entity MainRayTracingScene::CreateSun(Fox::Scene::SceneGraph& graph, const Sun& sun) {
				const Entity entity = graph.CreateEntity("Sun");
				Fox::Scene::Transform transform;
				transform.position = glm::vec3(0.0f, 20.0f, 0.0f); // Out of the way: a directional light's position does not matter
				transform.rotation = RotationTowards(sun.direction);
				graph.SetLocalTransform(entity, transform);

				LightComponent light;
				light.type = LightComponent::Type::Directional;
				light.color = sun.color;
				light.intensity = sun.intensity;
				light.angularRadius = sun.angularRadius;
				graph.GetRegistry().Add<LightComponent>(entity, std::move(light));
				return entity;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddLight(LightComponent::Type type, const glm::vec3& position, Entity parent) {
				const Entity entity = graph.CreateEntity(LightComponent::TypeName(type), parent);
				Fox::Scene::Transform transform;
				transform.position = position;
				transform.rotation = RotationTowards(glm::vec3(0.0f, 1.0f, 0.0f)); // Shining down
				graph.SetWorldTransform(entity, transform);
				AddLightComponent(entity, type);
				return entity;
			}

			LightComponent& MainRayTracingScene::AddLightComponent(Entity entity, LightComponent::Type type) {
				RemoveLightComponent(entity);
				LightComponent light;
				light.type = type;
				if (type == LightComponent::Type::Area) {
					light.color = glm::vec3(1.0f, 0.95f, 0.88f); // A soft panel, slightly warm
					light.intensity = 8.0f;                      // Radiance: a 1 m panel lights a floor 2 m below about as a 50 bulb would
					light.size = glm::vec2(1.0f, 1.0f);
				}
				else if (type != LightComponent::Type::Directional) {
					light.color = glm::vec3(1.0f, 0.85f, 0.65f); // Warm, like a bulb
					light.intensity = 50.0f;
					light.radius = 0.05f;
				}
				structureChanged = true; // Room for it in the light buffer
				return graph.GetRegistry().Add<LightComponent>(entity, std::move(light));
			}

			void MainRayTracingScene::RemoveLightComponent(Entity entity) {
				LightComponent* light = graph.GetRegistry().TryGet<LightComponent>(entity);
				if (!light) {
					return;
				}
				if (light->placed && light->type == LightComponent::Type::Area) {
					if (light->object < GetObjectCount()) {
						SetObjectVisible(light->object, false); // Out of sight (and dark) until the rebuild takes it out
					}
					objectsChanged = true;
				}
				else if (light->placed) {
					Fox::Graphics::Vulkan::Light dark = light->uploaded;
					dark.color = glm::vec3(0.0f); // Dark until the rebuild takes it out
					SetLight(light->index, dark);
					objectsChanged = true;
				}
				graph.GetRegistry().Remove<LightComponent>(entity);
				structureChanged = true;
			}

			void MainRayTracingScene::ForgetStalePlacements() {
				graph.GetRegistry().Each<MeshComponent>([&](Entity entity, MeshComponent& mesh) {
					if (mesh.placed && (mesh.object >= objectEntities.size() || objectEntities[mesh.object] != entity)) {
						mesh.placed = false;
						if (mesh.tree) {
							mesh.tree->placed = false;
						}
					}
				});
			}

			void MainRayTracingScene::SyncMeshes() {
				auto& registry = graph.GetRegistry();
				registry.Each<MeshComponent>([&](Entity entity, MeshComponent& mesh) {
					if (!mesh.placed || mesh.object >= GetObjectCount()) {
						return;
					}
					const glm::mat4& world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					if (world != mesh.placedMatrix) {
						SetObjectTransform(mesh.object, graph.GetWorldTransform(entity));
						mesh.placedMatrix = world;
						objectsChanged = true;
						meshesMoved = meshesMoved || !IsNavAgentPart(entity);
					}
					const bool show = mesh.enabled && graph.IsActiveInHierarchy(entity);
					if (show != IsObjectVisible(mesh.object)) {
						SetObjectVisible(mesh.object, show);
						objectsChanged = true;
						meshesMoved = meshesMoved || !IsNavAgentPart(entity);
					}
					mesh.shown = show;
					SetObjectWireframe(mesh.object, mesh.wireframe); // (Trees sharing one geometry: each entity its own object)
					SetObjectOutline(mesh.object, glm::vec4(mesh.outlineColor, mesh.outlineStrength), mesh.outlineWidth);
				});
				// The terrain's: every mesh patch and detail patch
				if (terrainPlaced) {
					for (size_t surface : terrainPatchSurfaces) SetSurfaceWireframe(surface, terrain.settings.wireframe);
					for (size_t surface : detailSurfaces) SetSurfaceWireframe(surface, terrain.settings.wireframe);
				}
			}

			void MainRayTracingScene::ClearContent() {
				StopPlay(false);
				vkDeviceWaitIdle(device); // The last frame may still use what goes with the entities (water)
				graph.Clear();
				CreateSun(graph);
				environment = Environment{};
				cameraManager.Clear();
				ResetTerrain();
				scenePath.clear();
				structureChanged = true;
				treesChanged = true;
			}

			MainRayTracingScene::Entity MainRayTracingScene::CreateEmpty(const std::string& name, Entity parent) {
				return graph.CreateEntity(name, parent);
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddModel(const std::string& file, bool displacement, const glm::vec3& position, Entity parent) {
				const Entity entity = graph.CreateEntity(std::filesystem::path(file).stem().string(), parent);
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);

				MeshComponent mesh;
				mesh.type = MeshComponent::Type::Model;
				mesh.file = file;
				mesh.displacement = displacement;
				MeshComponent& added = graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh));
				if (!PlaceLive(entity, added)) {
					MeshChanged(&added, nullptr);
				}
				return entity;
			}

			bool MainRayTracingScene::PlaceLive(Entity entity, MeshComponent& mesh) {
				// Only into a built scene that is not about to be rebuilt anyway, and a model it already has
				if (rebuildCount == 0 || structureChanged || mesh.type != MeshComponent::Type::Model || mesh.file.empty()
					|| graph.GetRegistry().Has<Fox::Scene::MaterialComponent>(entity)) {
					return false;
				}
				const auto model = loadedModels.find(ModelKey(mesh.file, mesh.displacement, mesh.detail));
				if (model == loadedModels.end()) {
					return false;
				}
				graph.UpdateTransforms();
				const glm::mat4 world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				if (!AddLivePlacement(*model->second, world, graph.GetName(entity))) {
					return false;
				}
				mesh.object = GetObjectCount() - 1;
				mesh.placed = true;
				mesh.placedMatrix = world;
				mesh.shown = true;
				SetObjectTransform(mesh.object, graph.GetWorldTransform(entity));
				objectEntities.resize(GetObjectCount());
				objectEntities[mesh.object] = entity;
				objectsChanged = true;
				return true;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddSphereObject(const glm::vec3& position, float radius, const SurfaceMaterial& material, Entity parent) {
				size_t spheres = 0;
				graph.GetRegistry().Each<MeshComponent>([&](Entity, MeshComponent& mesh) {
					spheres += mesh.type == MeshComponent::Type::Sphere ? 1 : 0;
				});
				const Entity entity = graph.CreateEntity("Sphere " + std::to_string(spheres + 1), parent);
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);

				MeshComponent mesh;
				mesh.type = MeshComponent::Type::Sphere;
				mesh.radius = radius;
				mesh.material = material;
				MeshChanged(&graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh)), nullptr);
				return entity;
			}

			void MainRayTracingScene::SetShapeDefaults(MeshComponent& mesh) {
				switch (mesh.type) {
				case MeshComponent::Type::Sphere: mesh.radius = 1.0f; break;
				case MeshComponent::Type::Cube: mesh.size = glm::vec3(1.0f); break;
				case MeshComponent::Type::Plane: mesh.size = glm::vec3(4.0f, 0.0f, 4.0f); break;
				case MeshComponent::Type::Cylinder: mesh.radius = 0.5f; mesh.height = 1.0f; break;
				case MeshComponent::Type::Cone: mesh.radius = 0.5f; mesh.height = 1.0f; break;
				default: return;
				}
				mesh.material.color = glm::vec3(0.85f);
				mesh.material.roughness = 0.4f;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddShapeObject(MeshComponent::Type type, const glm::vec3& position, const SurfaceMaterial& material, Entity parent) {
				size_t count = 0;
				graph.GetRegistry().Each<MeshComponent>([&](Entity, MeshComponent& mesh) {
					count += mesh.type == type ? 1 : 0;
				});
				const Entity entity = graph.CreateEntity(std::string(MeshComponent::TypeName(type)) + " " + std::to_string(count + 1), parent);
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);

				MeshComponent mesh;
				mesh.type = type;
				SetShapeDefaults(mesh);
				mesh.material = material;
				MeshChanged(&graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh)), nullptr);
				return entity;
			}

			MeshComponent& MainRayTracingScene::AddMeshComponent(Entity entity, MeshComponent::Type type) {
				MeshComponent mesh;
				mesh.type = type;
				if (type == MeshComponent::Type::Tree) {
					mesh.tree = std::make_shared<Tree>();
				}
				else if (MeshComponent::IsShape(type)) {
					SetShapeDefaults(mesh);
				}
				RemoveMeshComponent(entity);
				MeshComponent& added = graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh));
				MeshChanged(&added, nullptr);
				return added;
			}

			void MainRayTracingScene::RemoveMeshComponent(Entity entity) {
				MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
				if (!mesh) {
					return;
				}
				if (mesh->placed && mesh->object < GetObjectCount()) {
					SetObjectVisible(mesh->object, false); // Out of sight until the rebuild takes it out
				}
				const MeshComponent::Type type = mesh->type;
				graph.GetRegistry().Remove<MeshComponent>(entity);
				MeshChanged(nullptr, &type);
			}

			void MainRayTracingScene::MeshChanged(const MeshComponent* now, const MeshComponent::Type* previous) {
				auto affects = [&](MeshComponent::Type type) {
					if (type == MeshComponent::Type::Tree) {
						treesChanged = true;
					}
					else {
						structureChanged = true;
					}
				};
				if (now) {
					affects(now->type);
				}
				if (previous) {
					affects(*previous);
				}
			}

			void MainRayTracingScene::DestroyEntity(Entity entity) {
				if (!graph.IsValid(entity)) {
					return;
				}
				auto& registry = graph.GetRegistry();
				for (Entity e : graph.Subtree(entity)) {
					if (MeshComponent* mesh = registry.TryGet<MeshComponent>(e)) {
						// Out of sight right away; out of the scene with the rebuild
						const bool placed = mesh->placed && mesh->object < GetObjectCount();
						if (placed) {
							SetObjectVisible(mesh->object, false);
						}
						const MeshComponent::Type type = mesh->type;
						// While the game plays (a script destroying what it spawned) hidden is enough: no rebuild, no
						// hitch. Its placement goes with the next rebuild; stopping play puts the scene back anyway.
						if (!(physicsPlaying && placed && type != MeshComponent::Type::Tree)) {
							MeshChanged(nullptr, &type);
						}
					}
					RemoveLightComponent(e);
					if (Fox::Scene::ParticleComponent* particles = registry.TryGet<Fox::Scene::ParticleComponent>(e);
						particles && particles->surface != SIZE_MAX && OwnsParticleSurface(e, *particles)) {
						ReleaseParticles(e, *particles); // Its last particles would hang in the air until the next rebuild
					}
					if (Fox::Scene::WaterComponent* water = registry.TryGet<Fox::Scene::WaterComponent>(e); water && water->placed) {
						SetObjectVisible(GetSurfaceObject(water->surface), false); // Out of sight until the rebuild takes it out
						if (water->hasSpray) {
							SetObjectVisible(GetSurfaceObject(water->spraySurface), false);
						}
						water->simulation = nullptr;
						water->placed = false;
						structureChanged = true;
					}
				}
				graph.DestroyEntity(entity);
			}

			MainRayTracingScene::Entity MainRayTracingScene::DuplicateEntity(Entity entity, bool instanceTrees) {
				const Entity copy = graph.Duplicate(entity);
				if (!graph.IsValid(copy)) {
					return copy;
				}
				auto& registry = graph.GetRegistry();
				for (Entity e : graph.Subtree(copy)) {
					if (MeshComponent* mesh = registry.TryGet<MeshComponent>(e)) {
						// A placement of its own; a tree of its own too, unless it is an instance of the same tree
						mesh->placed = false;
						if (mesh->tree && !instanceTrees) {
							mesh->tree = mesh->tree->CloneSettings();
						}
						MeshChanged(mesh, nullptr);
					}
					if (LightComponent* light = registry.TryGet<LightComponent>(e)) {
						light->placed = false; // A light of its own, with the rebuild
						structureChanged = true;
					}
					if (Fox::Scene::WaterComponent* water = registry.TryGet<Fox::Scene::WaterComponent>(e)) {
						water->placed = false; // Water of its own, with the rebuild
						water->simulation = nullptr;
						structureChanged = true;
					}
				}
				graph.SetName(copy, graph.GetName(copy) + " (copy)");
				return copy;
			}

			MainRayTracingScene::Entity MainRayTracingScene::GetEntityOfObject(int object) const {
				if (object < 0 || static_cast<size_t>(object) >= objectEntities.size()) {
					return {};
				}
				const Entity entity = objectEntities[static_cast<size_t>(object)];
				return graph.IsValid(entity) ? entity : Entity{};
			}

			std::vector<MainRayTracingScene::Entity> MainRayTracingScene::GetTreeEntities() const {
				std::vector<Entity> result;
				for (Entity entity : graph.DepthFirst()) {
					const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
					if (mesh && mesh->type == MeshComponent::Type::Tree && mesh->tree) {
						result.push_back(entity);
					}
				}
				return result;
			}

			MainRayTracingScene::Tree* MainRayTracingScene::GetTree(Entity entity) {
				MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
				return mesh && mesh->type == MeshComponent::Type::Tree ? mesh->tree.get() : nullptr;
			}

			float MainRayTracingScene::AdvanceClock(float realDelta) {
				float step = 0.0f;
				if (!clock.paused) {
					step = std::min(realDelta, MAX_GAME_STEP) * clock.timeScale;
				}
				else if (clock.stepFrames > 0) {
					clock.stepFrames--;
					step = STEP_FRAME;
				}
				clock.delta = step;
				if (step > 0.0f) {
					clock.time += step;
					clock.frame++;
				}
				return step;
			}

			void MainRayTracingScene::Update(float dt) {
				// While playing everything moves on game time (paused: not at all); in edit mode on real time (water,
				// wind, growing trees)
				UpdateSceneSwitch(dt); // Its fade: on real time
				const float step = physicsPlaying ? AdvanceClock(dt) : dt;
				time += step;

				// The systems, in order:
				//   1. transforms        world matrices from the hierarchy (and the gizmos' edits)
				//   1b. scripts          C# OnStart / OnUpdate (playing)
				//   1c. path followers   along their splines (playing); behaviour trees act (playing)
				//   2. agents            walk their paths (edit mode: plan them)
				//   3. physics           fixed steps; dynamic bodies move their entities, kinematic ones follow
				//   4. render sync       meshes, lights and water placed as their entities are now
				//   5. animation         water simulation, wind in the trees, growing trees
				graph.UpdateTransforms();
				if (scripts && scripts->Poll(dt)) {
					// Hot reload: on real time, also while paused. Scripts whose class was missing try again.
					graph.GetRegistry().Each<Fox::Scene::ScriptComponent>([](Entity, Fox::Scene::ScriptComponent& component) {
						for (auto& entry : component.scripts) {
							if (entry.instance < 0) {
								entry.instance = 0;
							}
						}
					});
				}
				// Cutscene: its events and glides, and the input taken from the scripts while it blocks it
				UpdateCutscene(step);
				if (physicsPlaying) {
					UpdateScripts(step);
					graph.UpdateTransforms();
					UpdatePathFollowers(step);
					UpdateBehaviorTrees(step);
					graph.UpdateTransforms();
				}
				UpdateNavigation(step);
				if (physicsPlaying) {
					graph.UpdateTransforms();
					UpdatePhysics(step);
					graph.UpdateTransforms();
				}
				UpdateAnimators(step);
				SyncMeshes();
				SyncDestructibles();
				UpdateClutter(dt);
				UpdateFlocks(physicsPlaying ? step : dt);
				UpdateParticles(step);
				UpdateCloths(step);
				UpdateTexts();
				UpdateTimeOfDay(step);
				SyncLights();
				SyncDecals();
				UpdateNodeMaterials();
				UpdateAudio();
				UpdateWater(step);

				// Wind in every tree; it blows in world space, wherever a tree has been moved to. Instances of a tree
				// share its deformation: it is computed once, for its first placement.
				//
				// Level of detail: the wind is worth its cost (the skeleton here; on the GPU skinning every vertex and the
				// tree's acceleration structures) only where it shows. By its size on screen (pixels, its nearest
				// instance): every frame (600+), every 2nd (150+), every 4th (40+; with the time missed: the springs take
				// substeps), or standing still. Branches sway at a hertz or two, so even every 4th frame looks smooth.
				// Updates of the less frequent ones are spread over the frames; in between their shape is held (and
				// has no motion of its own, so the denoiser sees it still).
				std::unordered_set<const Tree*> blown;
				windStats = WindStats{};
				windFrame++;
				uint32_t treeIndex = 0;
				const auto& view = GetClusterLodView();
				const float windAngle = glm::radians(environment.windDirection);
				const glm::vec3 windDirection(std::cos(windAngle), 0.0f, std::sin(windAngle));
				// Instances tilt towards the wind about their base, around the horizontal axis across it
				const glm::vec3 leanAxis = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), windDirection));
				graph.GetRegistry().Each<MeshComponent>([&](Entity entity, MeshComponent& mesh) {
					Tree* tree = mesh.type == MeshComponent::Type::Tree ? mesh.tree.get() : nullptr;
					if (!tree || !tree->placed || !tree->skeleton || !mesh.placed || tree->handle.object >= GetObjectCount()
						|| !blown.insert(tree).second) {
						return;
					}
					// Growing: on to grown (or round again), unless paused
					if (tree->growth.enabled && !tree->growthPaused) {
						tree->growthTime += step;
						const float duration = std::max(tree->growth.duration, 0.01f);
						if (tree->growthTime > duration) {
							tree->growthTime = tree->growth.loop ? std::fmod(tree->growthTime, duration) : duration;
						}
					}
					tree->wind.windDirection = windDirection;

					// Every instance leans downwind on its own spring, every frame: only its traced transform changes
					std::vector<size_t> objects{ tree->handle.object };
					objects.insert(objects.end(), tree->handle.moreObjects.begin(), tree->handle.moreObjects.end());
					tree->leans.resize(objects.size());
					// Foliage push: colliders walking into an instance bend it away, on a spring of its own
					Fox::Scene::FoliageComponent* foliage = graph.GetRegistry().TryGet<Fox::Scene::FoliageComponent>(entity);
					if (foliage && !graph.IsActiveInHierarchy(entity)) foliage = nullptr;
					for (size_t i = 0; i < objects.size(); i++) {
						// (Culled by the grid: nothing sees it; its spring goes on from here when it is back)
						if (objects[i] >= GetObjectCount() || IsObjectCulled(objects[i])) continue;
						const ObjectTransform& placed = GetObjectTransform(objects[i]);
						const glm::vec3 base = placed.position;
						Fox::Animation::WindSkeleton::UpdateLean(tree->leans[i], tree->wind, base, time, step);
						glm::mat4 push(1.0f);
						if (foliage) {
							if (tree->size <= 0.0f && tree->mesh) {
								for (const auto& vertex : tree->mesh->vertices) {
									tree->size = std::max(tree->size, glm::length(glm::vec3(vertex.position[0], vertex.position[1], vertex.position[2])));
								}
							}
							const float scale = std::max({ placed.scale.x, placed.scale.y, placed.scale.z });
							const float height = std::max(foliage->height, tree->size) * scale;
							const glm::vec3 tilt = PushFoliageInstance(*foliage, i, base, glm::vec3(0.0f, 1.0f, 0.0f), height, step);
							const float angle = glm::length(tilt);
							if (angle > 1e-6f) push = glm::rotate(glm::mat4(1.0f), angle, tilt / angle);
						}
						const glm::mat4 sway = glm::translate(glm::mat4(1.0f), base) * push * glm::rotate(glm::mat4(1.0f), tree->leans[i].angle, leanAxis)
							* glm::translate(glm::mat4(1.0f), -base);
						SetObjectSway(objects[i], sway);
					}

					uint32_t interval = 1;
					if (windLevelOfDetail) {
						if (tree->size <= 0.0f && tree->mesh) {
							for (const auto& vertex : tree->mesh->vertices) {
								tree->size = std::max(tree->size, glm::length(glm::vec3(vertex.position[0], vertex.position[1], vertex.position[2])));
							}
						}
						float pixels = 0.0f;
						auto measure = [&](size_t object) {
							if (object >= GetObjectCount() || IsObjectCulled(object)) return; // (Culled: nothing sees it move)
							const ObjectTransform& placed = GetObjectTransform(object);
							const float scale = std::max({ placed.scale.x, placed.scale.y, placed.scale.z });
							const float distance = std::max(glm::distance(placed.position, view.cameraPosition), 0.1f);
							pixels = std::max(pixels, tree->size * scale * view.pixelScale / distance);
						};
						measure(tree->handle.object);
						for (size_t object : tree->handle.moreObjects) measure(object);
						interval = pixels >= 600.0f ? 1 : pixels >= 150.0f ? 2 : pixels >= 40.0f ? 4 : 0;
						const bool growing = tree->growth.enabled && !tree->growthPaused && tree->GrowthProgress() < 1.0f;
						if (interval == 0 && growing) {
							interval = 4; // Its shape changes: not still
						}
					}
					(interval == 1 ? windStats.every : interval == 2 ? windStats.half : interval == 4 ? windStats.quarter : windStats.still)++;

					tree->windPending += step;
					const bool due = interval > 0 && (windFrame + treeIndex++) % interval == 0;
					if (!due) {
						SetSkinUpdate(tree->handle.skinnedMesh, interval == 0 ? SkinUpdate::Freeze : SkinUpdate::Hold);
						return;
					}
					// At most a tenth of a second at once: a tree that stood still starts again calmly
					const float windStep = std::min(tree->windPending, 0.1f);
					tree->windPending = 0.0f;

					tree->skeleton->GetSettings() = tree->wind;
					tree->skeleton->SetGrowth(tree->GrowthProgress(), tree->growth);
					tree->skeleton->Update(windStep, time, GetObjectTransform(tree->handle.object).Matrix());
					SetJointMatrices(tree->handle.skinnedMesh, tree->skeleton->GetSkinMatrices());
					SetSkinGrowth(tree->handle.skinnedMesh, tree->skeleton->GetLeafFront(), tree->skeleton->GetLeafSpan());
					SetSkinUpdate(tree->handle.skinnedMesh, SkinUpdate::Deform);
				});
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddClutter(const glm::vec3& position) {
				const Entity entity = graph.CreateEntity("Grass");
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<Fox::Scene::ClutterComponent>(entity);
				structureChanged = true;
				return entity;
			}

			void MainRayTracingScene::MakeGrassTuft(const Fox::Scene::ClutterComponent& clutter, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
				std::vector<uint32_t>& indices) {
				// Blades: thin strips, widest at the base, bending out to one side, in a loose clump. Real geometry (no
				// alpha tested cards): opaque, so rays pass the gaps between blades at full speed.
				std::mt19937 rng(clutter.seed * 7919u + 17u);
				std::uniform_real_distribution<float> unit(0.0f, 1.0f);
				const float height = std::max(clutter.grassHeight, 0.01f);
				const int SEGMENTS = 4;
				for (int b = 0; b < std::clamp(clutter.blades, 1, 256); b++) {
					const float around = unit(rng) * glm::two_pi<float>();
					const float spread = std::sqrt(unit(rng)) * 0.25f * height;
					const glm::vec3 base(std::cos(around) * spread, 0.0f, std::sin(around) * spread);
					const float bladeHeight = height * (0.55f + 0.45f * unit(rng));
					const float width = height * 0.035f * (0.8f + 0.4f * unit(rng));
					const float facing = unit(rng) * glm::two_pi<float>();
					const glm::vec3 side(std::cos(facing), 0.0f, std::sin(facing));
					// Bends away from the clump's middle, more or less
					glm::vec3 out = glm::cross(side, glm::vec3(0.0f, 1.0f, 0.0f));
					if (glm::dot(out, base) < 0.0f) out = -out;
					const float bend = bladeHeight * (0.15f + 0.4f * unit(rng));

					const uint32_t first = static_cast<uint32_t>(vertices.size());
					for (int k = 0; k <= SEGMENTS; k++) {
						const float t = static_cast<float>(k) / SEGMENTS;
						const glm::vec3 centre = base + glm::vec3(0.0f, bladeHeight * t, 0.0f) + out * (bend * t * t);
						const glm::vec3 along = glm::normalize(glm::vec3(0.0f, bladeHeight, 0.0f) + out * (2.0f * bend * t));
						const glm::vec3 normal = glm::normalize(glm::cross(side, along));
						const float half = 0.5f * width * std::pow(1.0f - t, 0.8f);
						const int count = k < SEGMENTS ? 2 : 1;
						for (int c = 0; c < count; c++) {
							const float s = count == 1 ? 0.0f : (c == 0 ? -1.0f : 1.0f);
							const glm::vec3 p = centre + side * (s * half);
							Fox::Graphics::Vulkan::Vertex v{};
							v.position[0] = p.x; v.position[1] = p.y; v.position[2] = p.z; v.position[3] = 1.0f;
							v.normal[0] = normal.x; v.normal[1] = normal.y; v.normal[2] = normal.z;
							v.uv[0] = count == 1 ? 0.5f : static_cast<float>(c);
							v.uv[1] = t;
							v.tangent[0] = side.x; v.tangent[1] = side.y; v.tangent[2] = side.z; v.tangent[3] = 1.0f;
							vertices.push_back(v);
						}
					}
					for (int k = 0; k < SEGMENTS; k++) {
						const uint32_t l0 = first + 2 * k, r0 = l0 + 1;
						if (k < SEGMENTS - 1) {
							const uint32_t l1 = l0 + 2, r1 = l0 + 3;
							indices.insert(indices.end(), { l0, r0, l1, r0, r1, l1 });
						}
						else {
							indices.insert(indices.end(), { l0, r0, l0 + 2 });
						}
					}
				}
			}

			void MainRayTracingScene::PlaceClutter(const std::vector<Entity>& entities, std::string& problems) {
				auto& registry = graph.GetRegistry();

				// Bodies of water: no clutter on the ground under them (their rectangle, below their surface)
				ponds.clear();
				for (Entity entity : entities) {
					const Fox::Scene::WaterComponent* water = registry.TryGet<Fox::Scene::WaterComponent>(entity);
					if (water && water->enabled && graph.IsActiveInHierarchy(entity)) {
						ponds.push_back({ glm::vec3(registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix[3]), 0.5f * water->size });
					}
				}
				auto underWater = [this](const glm::vec3& p) {
					for (const Pond& pond : ponds) {
						if (std::abs(p.x - pond.centre.x) < pond.half.x && std::abs(p.z - pond.centre.z) < pond.half.y && p.y < pond.centre.y + 0.05f) {
							return true;
						}
					}
					return false;
				};
				for (Entity entity : entities) {
					Fox::Scene::ClutterComponent* clutter = registry.TryGet<Fox::Scene::ClutterComponent>(entity);
					if (!clutter) {
						continue;
					}
					const glm::mat4 world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					clutter->placed = true;
					clutter->placedEnabled = clutter->enabled;
					clutter->placedMatrix = world;
					clutter->movedAgo = -1.0f;
					clutter->object = SIZE_MAX;
					clutter->copies = 0;
					clutter->triangles = 0;
					clutter->problem.clear();
					clutter->positions.clear();
					clutter->shapes.clear();
					clutter->turns.clear();
					clutter->phases.clear();
					if (!clutter->enabled) {
						continue;
					}

					// --- Where: a jittered grid over the area (even, without a grid's look) ---
					const glm::vec3 centre(world[3]);
					glm::vec3 xAxis(world[0].x, 0.0f, world[0].z);
					xAxis = glm::dot(xAxis, xAxis) > 1e-8f ? glm::normalize(xAxis) : glm::vec3(1.0f, 0.0f, 0.0f);
					const glm::vec3 zAxis = glm::cross(xAxis, glm::vec3(0.0f, 1.0f, 0.0f));
					const glm::vec2 size = glm::max(clutter->size, glm::vec2(0.1f));
					const size_t MAX_COPIES = MAX_CLUTTER_INSTANCES;
					float cell = 1.0f / std::sqrt(std::clamp(clutter->density, 0.001f, 1000.0f));
					if (size.x * size.y / (cell * cell) > MAX_COPIES) {
						cell = std::sqrt(size.x * size.y / MAX_COPIES);
						clutter->problem = "thinned out: at most " + std::to_string(MAX_COPIES) + " copies";
					}
					const int nx = std::max(1, static_cast<int>(std::ceil(size.x / cell)));
					const int nz = std::max(1, static_cast<int>(std::ceil(size.y / cell)));

					std::mt19937 rng(clutter->seed);
					std::uniform_real_distribution<float> unit(0.0f, 1.0f);
					const float minSlopeCos = std::cos(glm::radians(std::clamp(clutter->maxSlope, 0.0f, 90.0f)));
					const float e = std::max(0.25f, cell * 0.5f);
					std::vector<glm::mat4> items;
					for (int iz = 0; iz < nz; iz++) {
						for (int ix = 0; ix < nx; ix++) {
							const float lx = -0.5f * size.x + (ix + unit(rng)) * size.x / nx;
							const float lz = -0.5f * size.y + (iz + unit(rng)) * size.y / nz;
							const float scaleRandom = unit(rng), turnRandom = unit(rng), phaseRandom = unit(rng), layerRandom = unit(rng), fadeRandom = unit(rng);
							// Thinning out towards the edges
							if (clutter->edgeFade > 0.0f) {
								const float inside = std::min(0.5f * size.x - std::abs(lx), 0.5f * size.y - std::abs(lz))
									/ (clutter->edgeFade * 0.5f * std::min(size.x, size.y));
								if (glm::smoothstep(0.0f, 1.0f, inside) <= fadeRandom) {
									continue;
								}
							}
							glm::vec3 p = centre + xAxis * lx + zAxis * lz;
							p.y = GetGroundHeightAt(p.x, p.z);
							const glm::vec3 normal = glm::normalize(glm::vec3(
								GetGroundHeightAt(p.x - e, p.z) - GetGroundHeightAt(p.x + e, p.z), 2.0f * e,
								GetGroundHeightAt(p.x, p.z - e) - GetGroundHeightAt(p.x, p.z + e)));
							if (normal.y < minSlopeCos || underWater(p)) {
								continue; // Too steep, or under water
							}
							// On its terrain layer only: all where it is painted fully, thinning out where it fades
							float weight = 1.0f;
							if (clutter->terrainLayer >= 0 && environment.terrain
								&& terrain.LayerWeightAt(p.x, p.z, clutter->terrainLayer, weight) && glm::smoothstep(0.3f, 0.7f, weight) <= layerRandom) {
								continue;
							}
							const float scale = glm::mix(clutter->minScale, clutter->maxScale, scaleRandom);
							const glm::quat tilt = glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f),
								glm::rotation(glm::vec3(0.0f, 1.0f, 0.0f), normal), glm::clamp(clutter->alignToGround, 0.0f, 1.0f));
							p.y -= clutter->sink * scale;
							const glm::mat4 shape = glm::mat4_cast(tilt) * glm::scale(glm::mat4(1.0f), glm::vec3(scale));
							const float turn = clutter->randomTurn ? turnRandom * glm::two_pi<float>() : 0.0f;
							clutter->positions.push_back(p);
							clutter->shapes.push_back(shape);
							clutter->turns.push_back(turn);
							clutter->phases.push_back(phaseRandom * glm::two_pi<float>());
							items.push_back(glm::translate(glm::mat4(1.0f), p) * shape * glm::rotate(glm::mat4(1.0f), turn, glm::vec3(0.0f, 1.0f, 0.0f)));
						}
					}
					if (items.empty()) {
						clutter->problem = "no ground flat enough here";
						continue;
					}

					// --- What: the model, or a tuft of grass ---
					const std::string name = graph.GetName(entity);
					try {
						if (clutter->model.empty()) {
							std::vector<Fox::Graphics::Vulkan::Vertex> tuftVertices;
							std::vector<uint32_t> tuftIndices;
							MakeGrassTuft(*clutter, tuftVertices, tuftIndices);
							Fox::Graphics::Vulkan::Material material;
							material.baseColor[0] = clutter->grassColor.r;
							material.baseColor[1] = clutter->grassColor.g;
							material.baseColor[2] = clutter->grassColor.b;
							material.roughness = 0.55f;
							material.specularWeight = 0.5f;
							clutter->object = AddInstancedSurface(tuftVertices, tuftIndices, material, std::move(items), name);
							clutter->triangles = tuftIndices.size() / 3;
						}
						else {
							const auto& mesh = LoadModel(clutter->model, false);
							clutter->object = AddInstancedMesh(mesh, std::move(items), name);
							clutter->triangles = mesh.GetIndices().size() / 3;
						}
					}
					catch (const std::exception& error) {
						clutter->problem = clutter->model + ": " + error.what();
						problems += std::string(problems.empty() ? "" : "; ") + name + ": " + clutter->problem;
						continue;
					}

					clutter->copies = static_cast<uint32_t>(GetObjectItems(clutter->object).size());
					if (clutter->copies < clutter->positions.size()) {
						clutter->problem = "the clutter budget is full: " + std::to_string(clutter->copies) + " of "
							+ std::to_string(clutter->positions.size()) + " copies placed";
						problems += std::string(problems.empty() ? "" : "; ") + name + ": " + clutter->problem;
						clutter->positions.resize(clutter->copies);
						clutter->shapes.resize(clutter->copies);
						clutter->turns.resize(clutter->copies);
						clutter->phases.resize(clutter->copies);
					}
					objectEntities.resize(GetObjectCount());
					objectEntities[clutter->object] = entity;
					if (!graph.IsActiveInHierarchy(entity)) {
						SetObjectVisible(clutter->object, false);
					}
				}
			}

			void MainRayTracingScene::UpdateClutter(float dt) {
				const glm::vec3 camera = GetClusterLodView().cameraPosition;
				const float windAngle = glm::radians(environment.windDirection);
				Fox::Animation::WindSkeleton::Settings wind;
				wind.windDirection = glm::vec3(std::cos(windAngle), 0.0f, std::sin(windAngle));
				const glm::vec3 leanAxis = glm::normalize(glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), wind.windDirection));
				const float SWAY_RANGE = 80.0f; // Metres: farther copies keep still (the motion would not show)

				graph.GetRegistry().Each<Fox::Scene::ClutterComponent>([&](Entity entity, Fox::Scene::ClutterComponent& clutter) {
					if (!clutter.placed || clutter.enabled != clutter.placedEnabled) {
						structureChanged = true;
						return;
					}
					if (clutter.object == SIZE_MAX || clutter.object >= GetObjectCount()) {
						return;
					}
					const bool show = graph.IsActiveInHierarchy(entity);
					if (show != IsObjectVisible(clutter.object)) {
						SetObjectVisible(clutter.object, show);
					}
					// Copies pushed aside by what moves through them (FoliageComponent): their tilts this frame
					std::vector<std::pair<uint32_t, glm::vec3>> pushed;
					if (Fox::Scene::FoliageComponent* foliage = graph.GetRegistry().TryGet<Fox::Scene::FoliageComponent>(entity);
						foliage && show && (foliage->enabled || !foliage->copies.empty())) {
						PushFoliageCopies(entity, clutter, *foliage, dt, pushed);
					}

					// Moved: the copies follow at once, and are scattered again over the ground there once it stops
					const glm::mat4& world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					if (world != clutter.placedMatrix) {
						const glm::mat4 delta = world * glm::inverse(clutter.placedMatrix);
						const ObjectTransform moved = Decompose(delta);
						const ObjectTransform& now = GetObjectTransform(clutter.object);
						if (moved.position != now.position || moved.rotation != now.rotation || moved.scale != now.scale) {
							SetObjectTransform(clutter.object, moved);
							clutter.movedAgo = 0.0f;
						}
					}
					if (clutter.movedAgo >= 0.0f) {
						clutter.movedAgo += dt;
						if (clutter.movedAgo > 0.5f) {
							structureChanged = true;
						}
					}

					// Turning to the camera and swaying: each copy's matrix, rebuilt
					if (!show || (!clutter.faceCamera && clutter.sway <= 0.0f && pushed.empty())) {
						return;
					}
					std::vector<glm::mat4>& items = EditObjectItems(clutter.object);
					const glm::mat4 toPlaced = glm::inverse(GetObjectTransform(clutter.object).Matrix());
					const glm::vec3 view = glm::vec3(toPlaced * glm::vec4(camera, 1.0f)); // The camera where the copies were placed
					const std::unordered_map<uint32_t, glm::vec3> tilts(pushed.begin(), pushed.end());
					// A pushed copy tilts about its base, away from the pusher (its world axis, turned into the placed space)
					auto pushTilt = [&](size_t i) {
						auto found = tilts.find(static_cast<uint32_t>(i));
						if (found == tilts.end()) return glm::mat4(1.0f);
						const float angle = glm::length(found->second);
						if (angle < 1e-6f) return glm::mat4(1.0f);
						glm::vec3 axis = glm::mat3(toPlaced) * (found->second / angle);
						return glm::length(axis) > 1e-8f ? glm::rotate(glm::mat4(1.0f), angle, glm::normalize(axis)) : glm::mat4(1.0f);
					};
					const bool onlyPushed = !clutter.faceCamera && clutter.sway <= 0.0f;
					const size_t count = onlyPushed ? pushed.size() : std::min(items.size(), clutter.positions.size());
					// On several threads: there are thousands, each on its own
					Fox::Core::ParallelRanges(count, 512, [&](size_t begin, size_t end) {
					for (size_t k = begin; k < end; k++) {
						const size_t i = onlyPushed ? pushed[k].first : k;
						if (i >= items.size() || i >= clutter.positions.size()) {
							continue;
						}
						const glm::vec3& p = clutter.positions[i];
						const float distanceSquared = glm::dot(p - view, p - view);
						const bool sways = clutter.sway > 0.0f && distanceSquared < SWAY_RANGE * SWAY_RANGE;
						const bool tilted = !tilts.empty() && tilts.count(static_cast<uint32_t>(i)) > 0;
						if (!clutter.faceCamera && !sways && !tilted) {
							continue;
						}
						const float turn = clutter.faceCamera ? std::atan2(view.x - p.x, view.z - p.z) : clutter.turns[i];
						// (Its shape has no translation, so rotations do for 3 x 3 matrices.) Turned about its up axis
						const glm::mat3 shape(clutter.shapes[i]);
						const float turnCos = std::cos(turn), turnSin = std::sin(turn);
						glm::mat3 matrix(shape[0] * turnCos - shape[2] * turnSin, shape[1], shape[0] * turnSin + shape[2] * turnCos);
						if (sways) {
							// Leaning with the gusts (light: no spring), and a flutter of its own
							const float lean = clutter.sway * (2.5f * Fox::Animation::WindSkeleton::LeanTarget(wind, p, time)
								+ 0.05f * std::sin(glm::two_pi<float>() * 1.4f * time + clutter.phases[i]));
							// About the horizontal axis (leanAxis.y is 0)
							const float c = std::cos(lean), s = std::sin(lean), x = leanAxis.x, z = leanAxis.z;
							const glm::mat3 leaning(glm::vec3(c + (1.0f - c) * x * x, s * z, (1.0f - c) * x * z),
								glm::vec3(-s * z, c, s * x), glm::vec3((1.0f - c) * x * z, -s * x, c + (1.0f - c) * z * z));
							matrix = leaning * matrix;
						}
						if (tilted) {
							matrix = glm::mat3(pushTilt(i)) * matrix;
						}
						items[i] = glm::mat4(glm::vec4(matrix[0], 0.0f), glm::vec4(matrix[1], 0.0f), glm::vec4(matrix[2], 0.0f), glm::vec4(p, 1.0f));
					}
					});
				});
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddParticles(const glm::vec3& position, Fox::Scene::ParticleComponent::Effect effect) {
				using Effect = Fox::Scene::ParticleComponent::Effect;
				const Entity entity = graph.CreateEntity(effect == Effect::Fire ? "Fire" : effect == Effect::Magic ? "Magic"
					: effect == Effect::Orbs ? "Magic orbs" : effect == Effect::Sparks ? "Sparks" : effect == Effect::Rain ? "Rain"
					: effect == Effect::Custom ? "Particles" : "Falling leaves");
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<Fox::Scene::ParticleComponent>(entity, Fox::Scene::ParticleComponent::Preset(effect));
				return entity; // Placed by UpdateParticles: on a spare surface, or with a rebuild
			}

			bool MainRayTracingScene::MakeParticleMaterial(const Fox::Scene::ParticleComponent& emitter, Fox::Graphics::Vulkan::Material& material,
				std::string& problem) {
				using Effect = Fox::Scene::ParticleComponent::Effect;
				Fox::Scene::TextureLibrary& library = *textureLibrary;
				material = Fox::Graphics::Vulkan::Material{};
				material.layerMaterial = -3; // Particles: brightness and heat per vertex (Shaders/common.slang)
				if (emitter.effect == Effect::Custom) {
					return MakeCustomParticleMaterial(emitter, material, problem);
				}
				else if (emitter.effect == Effect::Leaves) {
					// The albedo, and whatever other maps lie beside it (by their names)
					const std::string albedo = emitter.texture.empty() ? "Textures/vahtera/vahtera_leaf.png" : emitter.texture;
					Fox::Scene::SurfaceTextures maps;
					maps.albedo = albedo;
					const std::string folder = std::filesystem::path(albedo).parent_path().generic_string();
					for (const std::string& sibling : Fox::Core::Project::ListFiles(folder, false)) { // The project's and the engine's
						const std::filesystem::path entry = std::filesystem::path(sibling);
						std::string name = entry.filename().string();
						std::string ext = entry.extension().string();
						std::transform(name.begin(), name.end(), name.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						if ((ext != ".png" && ext != ".jpg" && ext != ".jpeg") || sibling == std::filesystem::path(albedo).generic_string()) {
							continue;
						}
						const std::string path = sibling;
						if (name.find("normal") != std::string::npos) maps.normal = path;
						else if (name.find("rough") != std::string::npos) maps.roughness = path;
						else if (name.find("metal") != std::string::npos) maps.metallic = path;
						else if (name.find("occlusion") != std::string::npos || name.find("_ao") != std::string::npos || name.find("ao.") == 0
							|| name.find("ambient") != std::string::npos) maps.occlusion = path;
					}
					material.baseColor[0] = emitter.color.r;
					material.baseColor[1] = emitter.color.g;
					material.baseColor[2] = emitter.color.b;
					material.roughness = 0.8f; // Leaves are matt: a glossy one lying flat would mirror the sky at grazing angles
					material.baseColorTexture = library.Texture(maps.albedo, true);
					if (material.baseColorTexture < 0) {
						problem = "cannot read " + maps.albedo;
						return false;
					}
					material.normalTexture = library.Texture(maps.normal, false);
					const bool packed = !(maps.occlusion.empty() && maps.roughness.empty() && maps.metallic.empty());
					if (packed) {
						const int texture = library.PackedOcclusionRoughnessMetallic(maps.occlusion, maps.roughness, maps.metallic);
						material.metallicRoughnessTexture = texture;
						material.occlusionTexture = maps.occlusion.empty() ? -1 : texture;
						material.roughness = 1.0f;
					}
					material.metallic = packed ? 1.0f : 0.0f;
					material.alphaCutoff = 0.5f;
					material.specularWeight = 0.25f;
				}
				else if (emitter.effect == Effect::Rain) {
					// Water streaks: pale and glossy, faintly glowing so they read in dim light; no shadows
					material.baseColor[0] = emitter.color.r;
					material.baseColor[1] = emitter.color.g;
					material.baseColor[2] = emitter.color.b;
					const float glow = std::max(emitter.brightness, 0.0f);
					material.emissive[0] = emitter.color.r * glow;
					material.emissive[1] = emitter.color.g * glow;
					material.emissive[2] = emitter.color.b * glow;
					material.baseColorTexture = library.Texture("Textures/particles/streak.png", true);
					material.emissiveTexture = material.baseColorTexture;
					material.alphaCutoff = 0.35f;
					material.roughness = 0.08f;
					material.specularWeight = 1.0f;
				}
				else {
					const bool fire = emitter.effect == Effect::Fire;
					const bool orbs = emitter.effect == Effect::Orbs;
					const bool sparks = emitter.effect == Effect::Sparks;
					// Fire: tongues of flame from a flipbook (4 x 4, over each one's life)
					const std::string sprite = fire ? "Textures/particles/flame_sheet.png" : orbs ? "Textures/particles/orb.png" : "Textures/particles/spark.png";
					// Sparks: white hot first (the emissive colour), their own colour as they die (the second, baseColor)
					// Fire with its volumetric flame: the sprites only lick around it
					const glm::vec3 glow = (fire || sparks ? glm::vec3(1.0f) : emitter.color) * std::max(emitter.brightness, 0.0f)
						* (fire && emitter.volumetric ? 0.45f : 1.0f);
					material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = fire ? 0.04f : 0.1f; // Soot, as it cools
					if (orbs || sparks) {
						// The second colour (Shaders/common.slang, PARTICLE_MATERIAL)
						const glm::vec3 second = orbs ? emitter.color2 : emitter.color;
						material.baseColor[0] = second.r;
						material.baseColor[1] = second.g;
						material.baseColor[2] = second.b;
					}
					material.emissive[0] = glow.r;
					material.emissive[1] = glow.g;
					material.emissive[2] = glow.b;
					material.baseColorTexture = library.Texture(sprite, true);
					material.emissiveTexture = material.baseColorTexture;
					material.alphaCutoff = fire ? -0.3f : orbs ? 0.5f : 0.25f; // Fire: soft (its sprites blend)
					material.roughness = 1.0f;
					material.specularWeight = 0.0f;
				}
				return true;
			}

			void MainRayTracingScene::PlaceParticles(const std::vector<Entity>& entities, std::string& problems) {
				using Effect = Fox::Scene::ParticleComponent::Effect;
				auto& registry = graph.GetRegistry();
				for (Entity entity : entities) {
					Fox::Scene::ParticleComponent* emitter = registry.TryGet<Fox::Scene::ParticleComponent>(entity);
					if (!emitter) {
						continue;
					}
					emitter->placed = true;
					emitter->placedEffect = emitter->effect;
					emitter->placedMax = emitter->maxParticles;
					emitter->placedTexture = emitter->texture;
					emitter->placedLook = CustomParticleLook(*emitter);
					emitter->surface = SIZE_MAX;
					emitter->waited = 0.0f;
					emitter->idle = false;
					emitter->lights.clear();
					emitter->particleLightIndices.clear();
					emitter->particles.assign(std::clamp<uint32_t>(emitter->maxParticles, 1, 16384), Fox::Scene::Particle{});
					emitter->capacity = static_cast<uint32_t>(emitter->particles.size());
					emitter->problem.clear();
					if (!emitter->enabled) {
						continue;
					}

					// --- Its look ---
					Fox::Graphics::Vulkan::Material material;
					bool made = false;
					try {
						made = MakeParticleMaterial(*emitter, material, emitter->problem);
					}
					catch (const std::exception& e) {
						emitter->problem = e.what();
					}
					if (!made) {
						problems += std::string(problems.empty() ? "" : "; ") + graph.GetName(entity) + ": " + emitter->problem;
						continue;
					}

					// --- A quad per particle, out of sight (NaN: no triangle) until it is born ---
					const uint32_t count = static_cast<uint32_t>(emitter->particles.size());
					const float hidden = std::numeric_limits<float>::quiet_NaN();
					std::vector<Fox::Graphics::Vulkan::Vertex> quadVertices(count * 4);
					for (Fox::Graphics::Vulkan::Vertex& v : quadVertices) {
						v = Fox::Graphics::Vulkan::Vertex{};
						v.position[0] = v.position[1] = v.position[2] = hidden;
						v.position[3] = 1.0f;
					}
					std::vector<uint32_t> quadIndices;
					quadIndices.reserve(count * 6);
					for (uint32_t i = 0; i < count; i++) {
						const uint32_t b = i * 4;
						quadIndices.insert(quadIndices.end(), { b, b + 1, b + 2, b, b + 2, b + 3 });
					}
					emitter->surface = AddSimulatedSurface(quadVertices, quadIndices, material, graph.GetName(entity));
					if (emitter->effect != Effect::Leaves && !(emitter->effect == Effect::Custom && emitter->castShadows)) {
						SetObjectMask(GetSurfaceObject(emitter->surface), INSTANCE_MASK_EFFECT); // Glows; casts no shadow
					}
					objectEntities.resize(GetObjectCount());
					objectEntities[GetSurfaceObject(emitter->surface)] = entity;

					// --- Its lights: one for fire and magic, one per orb of the first dozen ---
					if (emitter->effect != Effect::Leaves && emitter->light) {
						const size_t lightCount = emitter->effect == Effect::Orbs ? std::min<size_t>(12, OrbSlots(*emitter)) : 1;
						for (size_t i = 0; i < lightCount; i++) {
							Fox::Graphics::Vulkan::Light light{};
							light.type = 1; // Point
							light.position = glm::vec3(registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix[3]);
							light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
							light.area = emitter->effect == Effect::Orbs ? 0.5f * emitter->size : std::max(emitter->spread, 0.05f);
							light.color = glm::vec3(0.0f); // Lit by UpdateParticles
							emitter->lights.push_back(RayTracingScene::AddLight(light));
						}
					}
					// Light emitting particles: lights handed to the brightest each frame
					if (emitter->particleLights && emitter->effect != Effect::Orbs) {
						const int lit = std::clamp(emitter->litParticles, 0, std::min(64, static_cast<int>(emitter->particles.size())));
						for (int i = 0; i < lit; i++) {
							Fox::Graphics::Vulkan::Light light{};
							light.type = 1; // Point
							light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
							light.area = 0.5f * emitter->size;
							emitter->particleLightIndices.push_back(RayTracingScene::AddLight(light));
						}
					}
				}
				ReserveParticleSlots();
			}

			void MainRayTracingScene::UpdateParticles(float dt) {
				particleTime += dt;
				// How hard it rains (the strongest rain emitter), and the scene soaking up or drying
				rainNow = 0.0f;
				graph.GetRegistry().Each<Fox::Scene::ParticleComponent>([&](Entity, Fox::Scene::ParticleComponent& emitter) {
					if (emitter.effect == Fox::Scene::ParticleComponent::Effect::Rain && emitter.enabled) {
						rainNow = std::max(rainNow, emitter.strength * std::min(emitter.rate / 7000.0f, 1.5f));
					}
				});
				const float target = std::min(rainNow, 1.0f);
				const float rate = target > wetness ? 1.0f / 3.0f : 1.0f / 25.0f; // Soaks in seconds, dries in tens of them
				wetness += (target - wetness) * std::min(dt * rate * 3.0f, 1.0f);
				// Spare surfaces whose emitter is gone (its entity destroyed, its component removed): emptied and handed back
				for (ParticleSlot& slot : particleSlots) {
					if (!slot.used) {
						continue;
					}
					const Fox::Scene::ParticleComponent* owner = graph.IsValid(slot.owner)
						? graph.GetRegistry().TryGet<Fox::Scene::ParticleComponent>(slot.owner) : nullptr;
					if (owner && owner->surface == slot.surface) {
						continue;
					}
					ClearParticleSurface(slot.surface, slot.capacity);
					for (size_t light : slot.lights) {
						Fox::Graphics::Vulkan::Light dark{};
						dark.type = 1;
						dark.normal = glm::vec3(0.0f, -1.0f, 0.0f);
						SetLight(light, dark);
						spareParticleLights.push_back(light);
					}
					slot.lights.clear();
					slot.used = false;
					slot.owner = Entity{};
					if (GetSurfaceObject(slot.surface) < objectEntities.size()) {
						objectEntities[GetSurfaceObject(slot.surface)] = Entity{};
					}
				}
				// First what changes the scene (surfaces and lights given and taken), one emitter at a time; then they all
				// move, on several threads: each writes only its own particles, surface and lights
				struct Simulated {
					Entity entity;
					Fox::Scene::ParticleComponent* emitter;
					float step;
				};
				std::vector<Simulated> simulated;
				graph.GetRegistry().Each<Fox::Scene::ParticleComponent>([&](Entity entity, Fox::Scene::ParticleComponent& emitter) {
					// A copy of another emitter (a duplicated entity) has its settings but not its surface and lights
					if (emitter.surface != SIZE_MAX && !OwnsParticleSurface(entity, emitter)) {
						emitter.surface = SIZE_MAX;
						emitter.lights.clear();
						emitter.particleLightIndices.clear();
						emitter.placed = false;
					}
					// Switched off: out of sight at once, its surface and lights handed back
					if (!emitter.enabled) {
						if (emitter.surface != SIZE_MAX) {
							ReleaseParticles(entity, emitter);
						}
						return;
					}
					// New, switched on, another effect or look, room for more, another texture: on a spare surface at
					// once, or (none fits) with the rebuild
					if (!emitter.placed || emitter.effect != emitter.placedEffect || emitter.maxParticles != emitter.placedMax
						|| emitter.texture != emitter.placedTexture || CustomParticleLook(emitter) != emitter.placedLook
						|| (emitter.surface == SIZE_MAX && emitter.problem.empty())) {
						if (!PlaceParticlesLive(entity, emitter)) {
							structureChanged = true;
							return;
						}
					}
					if (emitter.surface == SIZE_MAX) {
						return;
					}
					// Asked to start over: none alive, its cycle from the start
					if (emitter.restart) {
						emitter.restart = false;
						for (Fox::Scene::Particle& p : emitter.particles) p.alive = false;
						emitter.cycleTime = 0.0f;
						emitter.cycleBurst = false;
						emitter.spawnCarry = 0.0f;
						emitter.idle = false;
					}
					const float step = emitter.paused ? 0.0f : dt * std::clamp(emitter.playSpeed, 0.0f, 10.0f);
					simulated.push_back({ entity, &emitter, step });
				});
				// The largest first, so none of them is left for last
				std::sort(simulated.begin(), simulated.end(), [](const Simulated& a, const Simulated& b) {
					return a.emitter->particles.size() > b.emitter->particles.size(); });
				Fox::Core::ParallelRanges(simulated.size(), 1, [&](size_t begin, size_t end) {
					for (size_t i = begin; i < end; i++) {
						Fox::Scene::ParticleComponent& emitter = *simulated[i].emitter;
						if (emitter.effect == Fox::Scene::ParticleComponent::Effect::Custom) {
							SimulateCustomParticles(simulated[i].entity, emitter, simulated[i].step);
							continue;
						}
						if (emitter.burstNow > 0) {
							emitter.spawnCarry += emitter.burst > 0 ? 1.0f : static_cast<float>(emitter.burstNow);
							emitter.burstNow = 0;
						}
						SimulateParticles(simulated[i].entity, emitter, simulated[i].step);
					}
				});
			}

			void MainRayTracingScene::SimulateParticles(Entity entity, Fox::Scene::ParticleComponent& emitter, float dt) {
				using Effect = Fox::Scene::ParticleComponent::Effect;
				using Fox::Scene::Particle;
				const glm::mat4& world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				const glm::vec3 origin(world[3]);
				const bool active = graph.IsActiveInHierarchy(entity);
				dt = std::min(dt, 0.1f);

				// A small fast random generator of its own (xorshift)
				auto random = [&emitter]() {
					uint32_t x = emitter.random ? emitter.random : 1u;
					x ^= x << 13; x ^= x >> 17; x ^= x << 5;
					emitter.random = x;
					return static_cast<float>(x & 0xFFFFFF) / static_cast<float>(0x1000000);
				};

				// The scene's wind, gusting
				const float windAngle = glm::radians(environment.windDirection);
				Fox::Animation::WindSkeleton::Settings wind;
				wind.windDirection = glm::vec3(std::cos(windAngle), 0.0f, std::sin(windAngle));
				wind.windSpeed = std::max(emitter.windSpeed, 0.0f);
				auto windAt = [&](const glm::vec3& p) {
					return wind.windDirection * Fox::Animation::WindSkeleton::GustSpeed(wind, p, particleTime);
				};
				auto floorAt = [this](const glm::vec3& p) {
					float y = GetGroundHeightAt(p.x, p.z);
					for (const Pond& pond : ponds) {
						if (std::abs(p.x - pond.centre.x) < pond.half.x && std::abs(p.z - pond.centre.z) < pond.half.y) {
							y = std::max(y, pond.centre.y); // Floats on the water
						}
					}
					return y;
				};

				// --- Births: at its rate, eased in and out over its ramp when it is switched on and off ---
				const float want = active ? 1.0f : 0.0f;
				emitter.strength = emitter.ramp > 0.0f ? emitter.strength + glm::clamp(want - emitter.strength, -dt / emitter.ramp, dt / emitter.ramp) : want;
				if (emitter.strength > 0.0f && dt > 0.0f) {
					emitter.spawnCarry += std::max(emitter.rate, 0.0f) * emitter.strength * dt;
				}
				const glm::vec3 center = emitter.followCamera ? GetClusterLodView().cameraPosition : origin;
				size_t next = 0;
				const size_t orbSlots = OrbSlots(emitter);
				size_t nextOrb = 0, nextMote = orbSlots;
				// Steady: one at a time; in bursts: a whole burst whenever one is due (at random times, rate a second on average)
				int pending = 0;
				if (emitter.burst > 0) {
					while (emitter.spawnCarry >= 1.0f) {
						emitter.spawnCarry -= 0.4f + 1.2f * random();
						pending += emitter.burst;
					}
				}
				else {
					pending = static_cast<int>(emitter.spawnCarry);
					emitter.spawnCarry -= static_cast<float>(pending);
				}
				const glm::vec3 away = glm::dot(glm::vec3(world[2]), glm::vec3(world[2])) > 1e-8f ? glm::normalize(glm::vec3(world[2])) : glm::vec3(0.0f, 1.0f, 0.0f);
				while (pending-- > 0) {
					size_t slot;
					bool mote = false;
					if (emitter.effect == Effect::Orbs) {
						// Orbs in the first slots (the lit ones first), motes after: a mote three times in four
						mote = random() < 0.75f;
						size_t& cursor = mote ? nextMote : nextOrb;
						const size_t end = mote ? emitter.particles.size() : orbSlots;
						while (cursor < end && emitter.particles[cursor].alive) cursor++;
						if (cursor >= end) {
							continue; // That kind is full
						}
						slot = cursor;
					}
					else {
						while (next < emitter.particles.size() && emitter.particles[next].alive) next++;
						if (next == emitter.particles.size()) {
							emitter.spawnCarry = 0.0f; // Full: born when there is room
							break;
						}
						slot = next;
					}
					Particle& p = emitter.particles[slot];
					p = Particle{};
					p.alive = true;
					p.life = std::max(emitter.lifetime, 0.05f) * (0.7f + 0.6f * random());
					p.phase = random() * glm::two_pi<float>();
					p.size = emitter.size * (0.75f + 0.5f * random());
					const float angle = random() * glm::two_pi<float>();
					if (emitter.effect == Effect::Fire) {
						const float r = std::sqrt(random()) * emitter.spread;
						(void)center;
						p.position = origin + glm::vec3(std::cos(angle) * r, 0.05f, std::sin(angle) * r);
						// Its sideways jitter in proportion to the fire's size (a candle's flame barely sways)
						const float k = std::clamp(emitter.spread / 0.35f, 0.02f, 4.0f);
						p.velocity = glm::vec3((random() - 0.5f) * 0.3f * k, emitter.speed * (0.7f + 0.6f * random()), (random() - 0.5f) * 0.3f * k);
						p.spin.x = (random() - 0.5f) * 2.0f;
					}
					else if (emitter.effect == Effect::Magic) {
						p.position = origin + glm::vec3(std::cos(angle) * emitter.spread, 0.1f + random() * 0.3f, std::sin(angle) * emitter.spread);
						p.spin.x = angle; // Its angle around the axis
					}
					else if (emitter.effect == Effect::Rain) {
						// Over the area around the camera, high up, falling at its speed with the wind; drifted upwind so
						// the wind carries it over the area
						const glm::vec3 blow = windAt(center) * 0.6f;
						const float fall = emitter.speed * (0.9f + 0.2f * random());
						const float height = std::max(emitter.height, 1.0f) * (0.25f + 0.75f * random());
						p.position = center + glm::vec3((random() * 2.0f - 1.0f) * emitter.spread, height, (random() * 2.0f - 1.0f) * emitter.spread)
							- blow * (height / fall);
						p.velocity = glm::vec3(0.0f, -fall, 0.0f) + blow;
						p.size = emitter.size * (0.7f + 0.6f * random());
						p.life = emitter.lifetime;
					}
					else if (emitter.effect == Effect::Sparks) {
						// Out from the entity (away from a wall it is on), every way a little, somewhat upwards
						const glm::vec3 scatter = glm::normalize(glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) + glm::vec3(1e-4f));
						const glm::vec3 direction = glm::normalize(scatter * 1.1f + away + glm::vec3(0.0f, 0.35f, 0.0f));
						p.position = origin + scatter * (emitter.spread * random());
						p.velocity = direction * (emitter.speed * (0.35f + 0.9f * random()));
						p.size = emitter.size * (0.6f + 0.8f * random());
					}
					else if (emitter.effect == Effect::Orbs) {
						p.mote = mote;
						p.shade = random();
						p.position = origin + glm::vec3((random() * 2.0f - 1.0f) * emitter.spread, 0.0f, (random() * 2.0f - 1.0f) * emitter.spread);
						p.hover = mote ? 0.2f + 2.5f * random() : std::max(emitter.height, 0.1f) * (0.5f + random());
						p.position.y = floorAt(p.position) + p.hover;
						if (mote) {
							p.life *= 0.4f;
							p.size = emitter.size * 0.22f * (0.6f + 0.8f * random());
						}
					}
					else {
						p.position = origin + glm::vec3((random() * 2.0f - 1.0f) * emitter.spread, emitter.height + random() * 1.5f,
							(random() * 2.0f - 1.0f) * emitter.spread);
						const glm::vec3 axis = glm::normalize(glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) + glm::vec3(1e-4f));
						p.orientation = glm::angleAxis(random() * glm::two_pi<float>(), axis);
						p.velocity = windAt(p.position) * 0.5f + glm::vec3(random() - 0.5f, random() - 0.5f, random() - 0.5f) * emitter.speed;
					}
					p.previousPosition = p.position;
					p.previousOrientation = p.orientation;
					p.previousSize = p.size;
				}

				// --- Motion ---
				float glowSum = 0.0f;
				for (Particle& p : emitter.particles) {
					if (!p.alive) continue;
					p.previousPosition = p.position;
					p.previousOrientation = p.orientation;
					p.previousSize = p.size;
					p.age += dt;
					if (p.age >= p.life) {
						p.alive = false;
						continue;
					}
					const float t = p.age / p.life;

					if (emitter.effect == Effect::Fire) {
						// Buoyant and turbulent, carried off by the wind as it rises; swelling, then shrinking to soot
						const glm::vec3 turbulence(std::sin(7.0f * particleTime + p.phase), 0.0f, std::cos(6.0f * particleTime + 1.7f * p.phase));
						const float k = std::clamp(emitter.spread / 0.35f, 0.02f, 4.0f); // Smaller fires: gentler, in proportion
						p.velocity += (glm::vec3(0.0f, 2.5f * std::sqrt(k), 0.0f) + turbulence * (1.8f * k)) * dt;
						p.velocity += (windAt(p.position) * 0.35f - glm::vec3(p.velocity.x, 0.0f, p.velocity.z)) * std::min(1.5f * dt, 1.0f);
						p.position += p.velocity * dt;
						p.spin.x += 0.0f;
						glowSum += 1.0f - t;
					}
					else if (emitter.effect == Effect::Magic) {
						// Swirling up around the axis, the ring breathing in and out
						const float radius = emitter.spread * (1.0f - 0.5f * t) * (1.0f + 0.15f * std::sin(3.0f * p.age + p.phase));
						p.spin.x += emitter.speed / std::max(radius, 0.05f) * dt;
						const glm::vec3 drift = windAt(origin) * (0.3f * p.age);
						p.position = origin + drift + glm::vec3(std::cos(p.spin.x) * radius, 0.1f + 1.2f * t * emitter.speed * 0.6f, std::sin(p.spin.x) * radius);
						glowSum += 1.0f - t;
					}
					else if (emitter.effect == Effect::Rain) {
						if (!p.landed) {
							p.position += p.velocity * dt;
							const float floor = floorAt(p.position);
							if (p.position.y <= floor) {
								// A splash where it lands: a short-lived crown of spray
								p.landed = true;
								p.position.y = floor + 0.01f;
								p.age = 0.0f;
								p.life = 0.14f + 0.08f * (0.5f + 0.5f * std::sin(p.phase * 7.0f));
								p.previousPosition = p.position;
							}
						}
					}
					else if (emitter.effect == Effect::Sparks) {
						// Falling, slowed by the air, bouncing off the ground (losing most of their speed)
						p.velocity.y -= 9.81f * dt;
						p.velocity *= 1.0f - std::min(1.2f * dt, 1.0f);
						p.velocity += (windAt(p.position) - glm::vec3(p.velocity.x, 0.0f, p.velocity.z)) * std::min(0.2f * dt, 1.0f);
						p.position += p.velocity * dt;
						const float floor = floorAt(p.position) + 0.02f;
						if (p.position.y < floor && p.velocity.y < 0.0f) {
							p.position.y = floor;
							p.velocity.y = -p.velocity.y * 0.35f;
							p.velocity.x *= 0.6f;
							p.velocity.z *= 0.6f;
						}
						glowSum += 1.0f - t;
					}
					else if (emitter.effect == Effect::Orbs) {
						// Wandering slowly where its own currents take it, a breath of wind, hovering and bobbing over the ground
						const float s = std::max(emitter.speed, 0.0f) * (p.mote ? 0.6f : 1.0f);
						const glm::vec3 wander(std::sin(0.37f * p.age + p.phase) + 0.5f * std::sin(0.91f * p.age + 2.0f * p.phase), 0.0f,
							std::cos(0.29f * p.age + 1.3f * p.phase) + 0.5f * std::cos(0.83f * p.age + 3.0f * p.phase));
						const glm::vec3 wanted = wander * s + windAt(p.position) * 0.15f;
						p.velocity += (wanted - p.velocity) * std::min(0.8f * dt, 1.0f);
						p.position += p.velocity * dt;
						const float bob = (p.mote ? 0.1f : 0.25f) * std::sin(1.1f * p.age + p.phase);
						const float target = floorAt(p.position) + p.hover + bob;
						p.position.y += (target - p.position.y) * std::min(1.5f * dt, 1.0f);
						glowSum += 1.0f - t;
					}
					else if (!p.landed) {
						// --- A leaf: a rigid plate in the wind ---
						const float RHO = 1.2f;            // Air, kg/m^3
						const float AREA_FILL = 0.6f;      // The leaf covers this much of its quad
						const float AREAL_DENSITY = 0.15f; // kg/m^2 of leaf
						const float NORMAL_COEFFICIENT = 1.2f, FRICTION_COEFFICIENT = 0.05f;
						const float area = AREA_FILL * p.size * p.size;
						const float mass = AREAL_DENSITY * area;
						// A square plate's moments of inertia about its centre (body axes: x and z in the plane, y its normal)
						const glm::vec3 inertia(mass * p.size * p.size / 12.0f, mass * p.size * p.size / 6.0f, mass * p.size * p.size / 12.0f);

						const int substeps = std::clamp(static_cast<int>(std::ceil(dt / (1.0f / 600.0f))), 1, 60);
						const float h = dt / static_cast<float>(substeps);
						const glm::vec3 air = windAt(p.position) + 0.4f * glm::vec3(std::sin(1.3f * particleTime + p.phase), 0.3f * std::sin(2.1f * particleTime + 2.0f * p.phase),
							std::cos(1.1f * particleTime + 3.0f * p.phase)); // Gusts and eddies
						for (int s = 0; s < substeps; s++) {
							const glm::vec3 normal = p.orientation * glm::vec3(0.0f, 1.0f, 0.0f);
							const glm::vec3 relative = air - p.velocity; // The air as the leaf feels it
							const float speed = glm::length(relative);
							glm::vec3 force(0.0f, -9.81f * mass, 0.0f);
							glm::vec3 torque(0.0f);
							if (speed > 1e-4f) {
								const glm::vec3 flow = relative / speed;
								const float facing = glm::dot(normal, flow); // cos of the angle between the normal and the flow
								// The area facing the flow (projected): the pressure on it pushes along the normal
								const float projectedArea = area * std::abs(facing);
								const glm::vec3 pressure = (0.5f * RHO * NORMAL_COEFFICIENT * projectedArea * speed * speed * (facing >= 0.0f ? 1.0f : -1.0f)) * normal;
								const glm::vec3 inPlane = relative - normal * glm::dot(normal, relative);
								const glm::vec3 friction = 0.5f * RHO * FRICTION_COEFFICIENT * area * speed * inPlane;
								force += pressure + friction;
								// The centre of pressure: upwind of the middle by up to a quarter of the leaf, the more the flow
								// runs along it; at the middle when it meets the leaf head-on. The pressure there turns the leaf.
								const float inPlaneLength = glm::length(inPlane);
								if (inPlaneLength > 1e-5f) {
									const glm::vec3 upwind = -inPlane / inPlaneLength;
									const glm::vec3 lever = upwind * (0.25f * p.size * (1.0f - std::abs(facing)));
									torque += glm::cross(lever, pressure);
								}
							}
							// The air resists turning, as it resists moving (in proportion to the area)
							const float spinSpeed = glm::length(p.spin);
							torque -= p.spin * (0.02f * RHO * area * p.size * p.size * (speed + 0.5f * p.size * spinSpeed));

							p.velocity += force / mass * h;
							p.position += p.velocity * h;

							// Rigid body rotation in the leaf's own frame (with the gyroscopic term)
							const glm::quat toBody = glm::conjugate(p.orientation);
							const glm::vec3 spinBody = toBody * p.spin;
							const glm::vec3 torqueBody = toBody * torque;
							const glm::vec3 angular = (torqueBody - glm::cross(spinBody, inertia * spinBody)) / inertia;
							p.spin = p.orientation * (spinBody + angular * h);
							const float maxSpin = 40.0f;
							if (glm::length(p.spin) > maxSpin) p.spin *= maxSpin / glm::length(p.spin);
							p.orientation = glm::normalize(p.orientation + (glm::quat(0.0f, p.spin) * p.orientation) * (0.5f * h));
						}

						// Landing: lies flat (turned as it was about the up axis) on the ground or the water
						const float floor = floorAt(p.position);
						if (p.position.y < floor + 0.01f) {
							p.position.y = floor + 0.01f;
							p.landed = true;
							p.velocity = glm::vec3(0.0f);
							p.spin = glm::vec3(0.0f);
							const glm::vec3 forward = p.orientation * glm::vec3(0.0f, 0.0f, 1.0f);
							const float yaw = std::atan2(forward.x, forward.z);
							p.orientation = glm::angleAxis(yaw, glm::vec3(0.0f, 1.0f, 0.0f));
							p.previousOrientation = p.orientation;
						}
					}
				}

				// --- The light: flickering with the flames (or the sparks) ---
				// Orbs: a light each (the first ones), following it, in its shade, fading with it
				auto orbFade = [](const Particle& p) {
					return glm::clamp(std::min(p.age, p.life - p.age) / 1.5f, 0.0f, 1.0f);
				};
				auto orbPulse = [this](const Particle& p) {
					return p.mote ? 0.4f + 0.6f * std::pow(0.5f + 0.5f * std::sin(9.0f * particleTime + 7.0f * p.phase), 3.0f)
						: 0.8f + 0.2f * std::sin(2.3f * p.age + p.phase);
				};
				if (emitter.effect == Effect::Orbs) {
					for (size_t i = 0; i < emitter.lights.size() && i < emitter.particles.size(); i++) {
						const Particle& p = emitter.particles[i];
						Fox::Graphics::Vulkan::Light light{};
						light.type = 1;
						light.position = p.alive ? p.position : origin;
						light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
						light.area = 0.5f * emitter.size;
						const glm::vec3 shade = glm::mix(emitter.color, emitter.color2, p.shade);
						light.color = (active && emitter.light && p.alive) ? shade * (emitter.lightIntensity * orbFade(p) * orbPulse(p)) : glm::vec3(0.0f);
						SetLight(emitter.lights[i], light);
					}
				}
				else if (!emitter.lights.empty()) {
					Fox::Graphics::Vulkan::Light light{};
					light.type = 1;
					light.position = origin + glm::vec3(0.0f, emitter.effect == Effect::Fire ? 0.5f : 0.7f, 0.0f);
					light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
					light.area = std::max(emitter.spread, 0.05f);
					const float flicker = emitter.effect == Effect::Fire
						? 0.75f + 0.15f * std::sin(17.0f * particleTime) + 0.1f * std::sin(41.0f * particleTime + 1.3f)
						: 0.9f + 0.1f * std::sin(9.0f * particleTime);
					const float amount = emitter.particles.empty() ? 0.0f : std::min(glowSum / (0.5f * std::max(emitter.rate, 1.0f) * emitter.lifetime), 1.0f);
					light.color = (active && emitter.light) ? emitter.color * (emitter.lightIntensity * flicker * amount) : glm::vec3(0.0f);
					SetLight(emitter.lights[0], light);
				}

				// --- Nothing to show (an emitter switched off, like rain that has stopped): once its surface shows nothing,
				// it is left as it is: no quads, no upload, no rebuilt structure, and its lights stay dark ---
				// (Particles are born into the first free places, so past the last one alive none show)
				size_t places = emitter.particles.size();
				while (places > 0 && !emitter.particles[places - 1].alive) places--;
				const bool anyAlive = places > 0;
				if (!anyAlive && emitter.idle) {
					return;
				}
				emitter.idle = !anyAlive; // This frame writes the empty surface (and the dark lights) one last time

				// --- The quads ---
				const glm::vec3 camera = GetClusterLodView().cameraPosition;
				const float hidden = std::numeric_limits<float>::quiet_NaN();
				const size_t count = std::min(TakeShownQuads(emitter.surface, places), emitter.particles.size());
				thread_local std::vector<Fox::Graphics::Vulkan::Vertex> quads; // Kept: the room for them, frame after frame
				thread_local std::vector<glm::vec4> previous;
				quads.resize(count * 4);
				previous.resize(count * 4);
				std::vector<float> glows(count, 0.0f);          // Each particle's brightness now (light emitting particles)
				std::vector<glm::vec3> glowColors(count, glm::vec3(0.0f));
				const glm::vec2 corners[4] = { { -0.5f, -0.5f }, { 0.5f, -0.5f }, { 0.5f, 0.5f }, { -0.5f, 0.5f } };
				for (size_t i = 0; i < count; i++) {
					const Particle& p = emitter.particles[i];
					Fox::Graphics::Vulkan::Vertex* v = &quads[i * 4];
					if (!p.alive) {
						for (int c = 0; c < 4; c++) {
							v[c] = Fox::Graphics::Vulkan::Vertex{};
							v[c].position[0] = v[c].position[1] = v[c].position[2] = hidden;
							previous[i * 4 + c] = glm::vec4(hidden, hidden, hidden, 1.0f);
						}
						continue;
					}
					const float t = p.age / p.life;
					glm::vec3 right, up, normal, prevRight, prevUp;
					float size = p.size, previousSize = p.previousSize;
					float brightness = 1.0f, heat = -1.0f, opacity = 1.0f;
					if (emitter.effect == Effect::Leaves) {
						right = p.orientation * glm::vec3(1.0f, 0.0f, 0.0f);
						up = p.orientation * glm::vec3(0.0f, 0.0f, -1.0f);
						normal = p.orientation * glm::vec3(0.0f, 1.0f, 0.0f);
						prevRight = p.previousOrientation * glm::vec3(1.0f, 0.0f, 0.0f);
						prevUp = p.previousOrientation * glm::vec3(0.0f, 0.0f, -1.0f);
						const float fade = glm::clamp((p.life - p.age) / 0.6f, 0.0f, 1.0f); // Shrinks away at the end
						size *= fade;
						previousSize *= glm::clamp((p.life - p.age + dt) / 0.6f, 0.0f, 1.0f);
						brightness = 0.0f;
					}
					else if (emitter.effect == Effect::Rain) {
						// A streak along its fall, as wide as a drop and as long as its fall in a 1/30 s exposure, turned
						// about its own length to face the camera; landed, a splash: a short burst up from where it fell
						glm::vec3 axis = p.landed ? glm::vec3(0.0f, 1.0f, 0.0f) : glm::normalize(p.velocity);
						glm::vec3 toCamera = camera - p.position;
						glm::vec3 side = glm::cross(axis, toCamera);
						side = glm::dot(side, side) > 1e-10f ? glm::normalize(side) : glm::vec3(1.0f, 0.0f, 0.0f);
						normal = glm::normalize(glm::cross(side, axis));
						float length;
						if (p.landed) {
							const float grow = std::sqrt(t);
							length = 0.03f + 0.09f * grow;
							size = p.size * (1.5f + 4.0f * grow);
							brightness = 1.0f - t;
						}
						else {
							length = glm::length(p.velocity) / 30.0f;
							brightness = 1.0f;
						}
						// The quad's corners are (+-0.5 size across, +-0.5 length along)
						right = side;
						up = axis * (length / std::max(size, 1e-4f));
						prevRight = right;
						prevUp = up;
						previousSize = size;
						heat = -1.0f;
					}
					else {
						// Facing the camera, turned in its plane
						normal = camera - p.position;
						normal = glm::dot(normal, normal) > 1e-8f ? glm::normalize(normal) : glm::vec3(0.0f, 0.0f, 1.0f);
						glm::vec3 side = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), normal);
						side = glm::dot(side, side) > 1e-8f ? glm::normalize(side) : glm::vec3(1.0f, 0.0f, 0.0f);
						const glm::vec3 top = glm::cross(normal, side);
						const float turn = emitter.effect == Effect::Fire ? 0.3f * std::sin(p.phase + 2.0f * p.age) : p.phase + 3.0f * p.age;
						right = side * std::cos(turn) + top * std::sin(turn);
						up = top * std::cos(turn) - side * std::sin(turn);
						prevRight = right;
						prevUp = up;
						if (emitter.effect == Effect::Fire) {
							// Swells as it rises, then shrinks; cools from white-yellow through orange to red, then soot
							const float swell = (0.6f + 0.9f * std::sin(glm::pi<float>() * std::min(t * 1.1f, 1.0f))) * (emitter.volumetric ? 0.6f : 1.0f);
							size *= swell;
							previousSize *= swell;
							heat = glm::clamp((emitter.volumetric ? 0.85f : 1.0f) - 1.15f * t, 0.0f, 1.0f);
							brightness = glm::clamp(1.0f - t, 0.0f, 1.0f) * (0.85f + 0.15f * std::sin(23.0f * particleTime + p.phase));
							opacity = glm::clamp(heat * 3.0f, 0.0f, 1.0f) * glm::clamp(t * 6.0f, 0.0f, 1.0f); // Fading in, and out as it cools: no soot
						}
						else if (emitter.effect == Effect::Orbs) {
							// Fading in and out, pulsing (motes twinkle); its shade between the two colours
							const float fade = orbFade(p);
							brightness = fade * orbPulse(p);
							size *= std::sqrt(fade);
							previousSize = size;
							heat = -1.0f - p.shade;
						}
						else if (emitter.effect == Effect::Sparks) {
							// White hot, cooling to its colour; dimming fast, flickering
							brightness = std::pow(1.0f - t, 1.5f) * (0.7f + 0.3f * std::sin(37.0f * particleTime + 5.0f * p.phase));
							size *= 1.0f - 0.5f * t;
							previousSize = size;
							heat = -1.0f - std::min(t * 1.6f, 1.0f);
						}
						else {
							const float twinkle = 0.7f + 0.3f * std::sin(13.0f * particleTime + 5.0f * p.phase);
							brightness = glm::clamp(std::min(t * 6.0f, (1.0f - t) * 2.0f), 0.0f, 1.0f) * twinkle;
							size *= 0.5f + 0.5f * (1.0f - t);
							previousSize = size;
						}
					}
					// What it gives off now: its brightness in its colour (as the shader colours it)
					glows[i] = brightness;
					if (emitter.effect == Effect::Fire) {
						const float h = glm::clamp(heat, 0.0f, 1.0f);
						const glm::vec3 red(0.55f, 0.06f, 0.01f), orange(1.0f, 0.38f, 0.07f), yellow(1.0f, 0.82f, 0.45f);
						glowColors[i] = (h < 0.5f ? glm::mix(red * glm::clamp(h * 4.0f, 0.0f, 1.0f), orange, glm::clamp((h - 0.25f) * 4.0f, 0.0f, 1.0f))
							: glm::mix(orange, yellow, (h - 0.5f) * 2.0f)) * (0.4f + 1.6f * h * h);
					}
					else if (emitter.effect == Effect::Sparks) {
						glowColors[i] = glm::mix(glm::vec3(1.0f), emitter.color, glm::clamp(-1.0f - heat, 0.0f, 1.0f));
					}
					else if (emitter.effect == Effect::Orbs) {
						glowColors[i] = glm::mix(emitter.color, emitter.color2, p.shade);
					}
					else {
						glowColors[i] = emitter.color;
					}
					for (int c = 0; c < 4; c++) {
						const glm::vec3 at = p.position + (right * corners[c].x + up * corners[c].y) * size;
						const glm::vec3 was = p.previousPosition + (prevRight * corners[c].x + prevUp * corners[c].y) * previousSize;
						Fox::Graphics::Vulkan::Vertex& vertex = v[c];
						vertex = Fox::Graphics::Vulkan::Vertex{};
						vertex.position[0] = at.x; vertex.position[1] = at.y; vertex.position[2] = at.z; vertex.position[3] = opacity;
						vertex.normal[0] = normal.x; vertex.normal[1] = normal.y; vertex.normal[2] = normal.z;
						vertex.uv[0] = corners[c].x + 0.5f;
						vertex.uv[1] = 0.5f - corners[c].y; // Top of the image up
						if (emitter.effect == Effect::Fire) {
							const int frame = std::min(static_cast<int>(t * 16.0f), 15);
							vertex.uv[0] = (static_cast<float>(frame % 4) + vertex.uv[0]) * 0.25f;
							vertex.uv[1] = (static_cast<float>(frame / 4) + vertex.uv[1]) * 0.25f;
						}
						vertex.tangent[0] = right.x; vertex.tangent[1] = right.y; vertex.tangent[2] = right.z; vertex.tangent[3] = 1.0f;
						vertex.pad[0] = brightness;
						vertex.pad[1] = heat;
						previous[i * 4 + c] = glm::vec4(was, 1.0f);
					}
				}
				// --- Light emitting particles: the brightest ones light what is around them ---
				if (!emitter.particleLightIndices.empty()) {
					std::vector<size_t> brightest;
					for (size_t i = 0; i < count; i++) {
						if (emitter.particles[i].alive && glows[i] > 0.01f) brightest.push_back(i);
					}
					const size_t lit = std::min(brightest.size(), emitter.particleLightIndices.size());
					std::partial_sort(brightest.begin(), brightest.begin() + lit, brightest.end(), [&](size_t a, size_t b) { return glows[a] > glows[b]; });
					for (size_t l = 0; l < emitter.particleLightIndices.size(); l++) {
						Fox::Graphics::Vulkan::Light light{};
						light.type = 1;
						light.normal = glm::vec3(0.0f, -1.0f, 0.0f);
						light.area = 0.5f * emitter.size;
						if (l < lit) {
							const size_t i = brightest[l];
							light.position = emitter.particles[i].position;
							light.color = glowColors[i] * (glows[i] * std::max(emitter.particleLightIntensity, 0.0f));
						}
						else {
							light.position = origin;
							light.color = glm::vec3(0.0f); // Dark (no particle bright enough)
						}
						SetLight(emitter.particleLightIndices[l], light);
					}
				}

				UpdateSurfaceVertices(emitter.surface, 0, quads.data(), static_cast<uint32_t>(quads.size()));
				UpdateSurfacePrevious(emitter.surface, previous.data(), static_cast<uint32_t>(previous.size()));
				MarkSurfaceDeformed(emitter.surface, true); // They fly far: built anew every frame
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddText(const glm::vec3& position, Fox::Scene::TextComponent::Space space,
				Fox::Scene::TextComponent::Style style, bool billboard, const std::string& font, Entity parent) {
				using Fox::Scene::TextComponent;
				const bool screen = space == TextComponent::Space::Screen;
				const Entity entity = graph.CreateEntity(screen ? (style == TextComponent::Style::Flat ? "UI text" : "UI 3D text")
					: style == TextComponent::Style::Extruded ? "3D text" : billboard ? "Billboard text" : "Text", screen ? parent : Entity{});
				Fox::Scene::Transform transform;
				transform.position = position + glm::vec3(0.0f, 1.0f, 0.0f);
				graph.SetWorldTransform(entity, transform);
				TextComponent text;
				text.space = space;
				text.style = style;
				text.billboard = billboard;
				text.font = font;
				text.text = screen ? "Score: 0" : "Hello";
				text.size = screen ? (style == TextComponent::Style::Flat ? 64.0f : 90.0f) : 1.0f;
				if (style == TextComponent::Style::Extruded) {
					text.color = glm::vec4(0.95f, 0.75f, 0.3f, 1.0f); // Gold
					text.metallic = 1.0f;
					text.roughness = 0.3f;
				}
				graph.GetRegistry().Add<TextComponent>(entity, text);
				structureChanged = true;
				return entity;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddWorldCanvas(const glm::vec3& position, bool billboard) {
				const Entity entity = graph.CreateEntity(billboard ? "World UI (billboard)" : "World UI");
				Fox::Scene::Transform transform;
				transform.position = position + glm::vec3(0.0f, 1.5f, 0.0f);
				graph.SetWorldTransform(entity, transform);
				Fox::Scene::UICanvasComponent canvas;
				canvas.billboard = billboard;
				graph.GetRegistry().Add<Fox::Scene::UICanvasComponent>(entity, canvas);
				// A panel filling it, and a title
				const Entity panel = graph.CreateEntity("Panel", entity);
				Fox::Scene::SpriteComponent sprite;
				sprite.color = glm::vec4(0.06f, 0.07f, 0.1f, 0.9f);
				sprite.keepAspect = false;
				sprite.layout.anchorMin = glm::vec2(0.0f);
				sprite.layout.anchorMax = glm::vec2(1.0f);
				sprite.layout.size = glm::vec2(0.0f);
				graph.GetRegistry().Add<Fox::Scene::SpriteComponent>(panel, sprite);
				const Entity title = graph.CreateEntity("Title", panel);
				Fox::Scene::TextComponent text;
				text.space = Fox::Scene::TextComponent::Space::Screen;
				text.text = "Hello world";
				text.size = 120.0f;
				text.layout.anchorMin = text.layout.anchorMax = glm::vec2(0.5f);
				graph.GetRegistry().Add<Fox::Scene::TextComponent>(title, text);
				structureChanged = true;
				return entity;
			}

			std::string MainRayTracingScene::CanvasKey(const Fox::Scene::UICanvasComponent& canvas) {
				if (!canvas.enabled) return "off";
				std::ostringstream key;
				key << canvas.resolution.x << 'x' << canvas.resolution.y << '|' << canvas.width << '|' << canvas.glow;
				return key.str();
			}

			void MainRayTracingScene::PlaceCanvases(const std::vector<Entity>& entities) {
				auto& registry = graph.GetRegistry();
				for (Entity entity : entities) {
					Fox::Scene::UICanvasComponent* canvas = registry.TryGet<Fox::Scene::UICanvasComponent>(entity);
					if (!canvas) continue;
					canvas->placed = true;
					canvas->placedKey = CanvasKey(*canvas);
					canvas->object = SIZE_MAX;
					canvas->drawnHash = 0;
					if (!canvas->enabled) continue;
					// Its picture: transparent until the UI draws it (UI/GameUI.cpp); a texture of its own, kept while its size is
					const int width = std::clamp(static_cast<int>(canvas->resolution.x), 16, 4096);
					const int height = std::clamp(static_cast<int>(canvas->resolution.y), 16, 4096);
					if (canvas->texture < 0 || static_cast<int>(canvas->pixels.size()) != width * height * 4) {
						canvas->pixels.assign(static_cast<size_t>(width) * height * 4, 0);
						canvas->texture = textureLibrary->CreateTexture(canvas->pixels, width, height, true);
					}
					// The panel: a quad facing +Z, centred on the entity
					const float w = std::max(canvas->width, 0.01f), h = w * static_cast<float>(height) / static_cast<float>(width);
					std::vector<Fox::Graphics::Vulkan::Vertex> quad(4);
					const glm::vec2 corners[4] = { { -0.5f, 0.5f }, { 0.5f, 0.5f }, { 0.5f, -0.5f }, { -0.5f, -0.5f } };
					for (int c = 0; c < 4; c++) {
						auto& v = quad[c];
						v = Fox::Graphics::Vulkan::Vertex{};
						v.position[0] = corners[c].x * w; v.position[1] = corners[c].y * h; v.position[3] = 1.0f;
						v.normal[2] = 1.0f;
						v.uv[0] = corners[c].x + 0.5f; v.uv[1] = 0.5f - corners[c].y;
						v.tangent[0] = 1.0f; v.tangent[3] = 1.0f;
					}
					Fox::Graphics::Vulkan::Material material;
					material.baseColorTexture = canvas->texture;
					material.emissiveTexture = canvas->glow > 0.0f ? canvas->texture : -1;
					const float glow = std::max(canvas->glow, 0.0f);
					material.emissive[0] = material.emissive[1] = material.emissive[2] = glow;
					material.alphaCutoff = 0.5f;   // Its see-through parts are holes
					material.roughness = 0.85f;
					material.specularWeight = 0.2f;
					const glm::mat4 world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
					canvas->object = AddGeneratedObject(quad, { 0u, 1u, 2u, 0u, 2u, 3u }, material, world, graph.GetName(entity));
					objectEntities.resize(GetObjectCount());
					objectEntities[canvas->object] = entity;
					if (!graph.IsActiveInHierarchy(entity)) SetObjectVisible(canvas->object, false);
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddSprite(Entity parent, bool panel) {
				const Entity entity = graph.CreateEntity(panel ? "UI panel" : "UI sprite", parent);
				Fox::Scene::SpriteComponent sprite;
				if (panel) {
					// A dark, see-through box to hold other elements
					sprite.color = glm::vec4(0.05f, 0.06f, 0.08f, 0.6f);
					sprite.layout.size = glm::vec2(640.0f, 360.0f);
					sprite.keepAspect = false;
				}
				graph.GetRegistry().Add<Fox::Scene::SpriteComponent>(entity, sprite);
				return entity;
			}

			void MainRayTracingScene::SetViewCamera(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up, float fovY, float aspect) {
				viewCamera.position = position;
				viewCamera.forward = glm::normalize(forward);
				viewCamera.up = glm::normalize(up);
				viewCamera.fovY = fovY;
				viewCamera.aspect = aspect;
			}

			std::string MainRayTracingScene::TextKey(const Fox::Scene::TextComponent& text) {
				using Fox::Scene::TextComponent;
				if (!text.enabled) return "off";
				if (text.space == TextComponent::Space::Screen && text.style == TextComponent::Style::Flat) return "ui"; // Drawn, not geometry
				std::ostringstream key;
				key << text.text << '|' << (text.font.empty() ? "default:" + Fox::Text::DefaultFont() : text.font) << '|' << static_cast<int>(text.space) << static_cast<int>(text.style) << '|' << text.size << '|'
					<< text.align << '|' << text.lineSpacing << '|' << text.letterSpacing << '|' << text.color.r << ',' << text.color.g << ',' << text.color.b
					<< '|' << text.fill << '|' << text.mask << '|' << text.roughness << '|' << text.metallic << '|' << text.emission << '|' << text.depth
					<< '|' << text.subdivisions << '|' << text.displacement << '|' << text.displacementScale << '|' << text.layout.pivot.x << ',' << text.layout.pivot.y;
				return key.str();
			}

			void MainRayTracingScene::PlaceTexts(const std::vector<Entity>& entities, std::string& problems) {
				using Fox::Scene::TextComponent;
				auto& registry = graph.GetRegistry();
				for (Entity entity : entities) {
					TextComponent* text = registry.TryGet<TextComponent>(entity);
					if (!text) continue;
					text->placed = true;
					text->placedKey = TextKey(*text);
					text->object = SIZE_MAX;
					text->triangles = 0;
					text->problem.clear();
					const bool screen = text->space == TextComponent::Space::Screen;
					if (!text->enabled || (screen && text->style == TextComponent::Style::Flat)) {
						continue; // Off, or drawn by the UI
					}
					const std::string fontFile = text->font.empty() ? Fox::Text::DefaultFont() : text->font;
					auto font = Fox::Text::Font::Get(fontFile);
					if (!font) {
						text->problem = fontFile.empty() ? "no font in Fonts/" : "cannot read " + fontFile;
						problems += std::string(problems.empty() ? "" : "; ") + graph.GetName(entity) + ": " + text->problem;
						continue;
					}
					try {
						// The outlines fine enough for a close look (a thousandth of an em), filled, as a mesh
						const Fox::Text::Layout layout = Fox::Text::LayOut(*font, text->text, static_cast<Fox::Text::Align>(std::clamp(text->align, 0, 2)),
							text->lineSpacing, text->letterSpacing, 0.001f);
						const Fox::Text::Fill fill = Fox::Text::TriangulateLayout(*font, layout, 0.001f);
						if (fill.triangles.empty()) continue;
						Fox::Text::MeshOptions options;
						const float size = screen ? 1.0f : std::max(text->size, 0.001f); // On the screen scaled with the view
						options.size = size;
						options.pivot = text->layout.pivot;
						const bool extruded = text->style == TextComponent::Style::Extruded;
						options.depth = extruded ? std::max(text->depth, 0.0f) * size : 0.0f;
						std::shared_ptr<const Fox::Scene::GrayImage> height;
						if (extruded) {
							options.subdivisions = text->subdivisions;
							if (!text->displacement.empty()) {
								height = textureLibrary->Height(text->displacement, 1, false, "", 0.5f);
								options.displacement = height.get();
								options.displacementScale = text->displacementScale * size;
							}
						}
						std::vector<Fox::Graphics::Vulkan::Vertex> vertices;
						std::vector<uint32_t> indices;
						Fox::Text::BuildMesh(layout, fill, options, vertices, indices);

						Fox::Graphics::Vulkan::Material material;
						material.baseColor[0] = text->color.r;
						material.baseColor[1] = text->color.g;
						material.baseColor[2] = text->color.b;
						material.roughness = text->roughness;
						material.metallic = text->metallic;
						for (int c = 0; c < 3; c++) material.emissive[c] = text->color[c] * std::max(text->emission, 0.0f);
						if (!text->fill.empty() || !text->mask.empty()) {
							material.baseColorTexture = textureLibrary->MaskedTexture(text->fill, text->mask, true);
							material.emissiveTexture = text->emission > 0.0f ? material.baseColorTexture : -1;
							if (!text->mask.empty()) material.alphaCutoff = 0.5f;
						}
						if (screen) {
							// Its glow lights nothing in the world (it is not there): a particle material, full brightness
							material.layerMaterial = -3;
							for (auto& v : vertices) { v.pad[0] = 1.0f; v.pad[1] = -1.0f; }
						}
						const glm::mat4 world = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
						text->object = AddGeneratedObject(vertices, indices, material, screen ? glm::mat4(1.0f) : world, graph.GetName(entity));
						text->triangles = indices.size() / 3;
						if (screen) {
							SetObjectMask(text->object, INSTANCE_MASK_UI);
						}
						objectEntities.resize(GetObjectCount());
						objectEntities[text->object] = entity;
						if (!graph.IsActiveInHierarchy(entity)) {
							SetObjectVisible(text->object, false);
						}
					}
					catch (const std::exception& error) {
						text->problem = error.what();
						problems += std::string(problems.empty() ? "" : "; ") + graph.GetName(entity) + ": " + text->problem;
					}
				}
			}

			void MainRayTracingScene::UpdateTexts() {
				using Fox::Scene::TextComponent;
				// World UI canvases: made again when their size or glow change; following their entities
				graph.GetRegistry().Each<Fox::Scene::UICanvasComponent>([&](Entity entity, Fox::Scene::UICanvasComponent& canvas) {
					if (!canvas.placed || CanvasKey(canvas) != canvas.placedKey) {
						structureChanged = true;
						return;
					}
					if (canvas.object == SIZE_MAX || canvas.object >= GetObjectCount()) return;
					const bool show = graph.IsActiveInHierarchy(entity);
					if (show != IsObjectVisible(canvas.object)) SetObjectVisible(canvas.object, show);
					if (!canvas.billboard) SetObjectTransform(canvas.object, graph.GetWorldTransform(entity));
				});
				graph.GetRegistry().Each<TextComponent>([&](Entity entity, TextComponent& text) {
					if (!text.placed || TextKey(text) != text.placedKey) {
						structureChanged = true; // Its geometry or look changed: made again with the rebuild
						return;
					}
					if (text.object == SIZE_MAX || text.object >= GetObjectCount()) return;
					const bool show = graph.IsActiveInHierarchy(entity);
					if (show != IsObjectVisible(text.object)) SetObjectVisible(text.object, show);
					// In the world and not turning: where its entity is (the others follow the camera: UpdateViewObjects)
					if (text.space == TextComponent::Space::World && !text.billboard) {
						SetObjectTransform(text.object, graph.GetWorldTransform(entity));
					}
				});
			}

			void MainRayTracingScene::UpdateViewObjects() {
				using Fox::Scene::TextComponent;
				const ViewCamera& view = viewCamera;
				const glm::vec3 right = glm::normalize(glm::cross(view.forward, view.up));
				const glm::vec3 up = glm::normalize(glm::cross(right, view.forward));
				// Billboard canvases: turning to face the camera, upright
				graph.GetRegistry().Each<Fox::Scene::UICanvasComponent>([&](Entity entity, Fox::Scene::UICanvasComponent& canvas) {
					if (!canvas.billboard || canvas.object == SIZE_MAX || canvas.object >= GetObjectCount()) return;
					ObjectTransform transform = graph.GetWorldTransform(entity);
					glm::vec3 toCamera = view.position - transform.position;
					if (glm::dot(toCamera, toCamera) < 1e-8f) return;
					toCamera = glm::normalize(toCamera);
					const glm::vec3 worldUp = std::abs(toCamera.y) > 0.999f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
					transform.rotation = glm::quatLookAt(-toCamera, worldUp);
					SetObjectTransform(canvas.object, transform);
				});
				graph.GetRegistry().Each<TextComponent>([&](Entity entity, TextComponent& text) {
					if (text.object == SIZE_MAX || text.object >= GetObjectCount()) return;
					if (text.space == TextComponent::Space::Screen) {
						// Held in front of the camera where its screen position is, facing it, as big as its size in pixels
						const float height = 2.0f * SCREEN_TEXT_DISTANCE * std::tan(0.5f * view.fovY);
						const float width = height * view.aspect;
						ObjectTransform transform;
						// Its anchor (on the screen) and offset (reference pixels)
						const glm::vec2 at = text.layout.anchorMin + text.layout.offset
							/ glm::vec2(environment.ui.referenceWidth, environment.ui.referenceHeight);
						transform.position = view.position + view.forward * SCREEN_TEXT_DISTANCE
							+ right * ((at.x - 0.5f) * width) + up * ((0.5f - at.y) * height);
						transform.rotation = glm::quat_cast(glm::mat3(right, up, -view.forward));
						transform.scale = glm::vec3(std::max(text.size, 0.01f) * height / 1080.0f);
						SetObjectTransform(text.object, transform);
					}
					else if (text.billboard) {
						// Turning to face the camera, upright
						ObjectTransform transform = graph.GetWorldTransform(entity);
						glm::vec3 toCamera = view.position - transform.position;
						if (glm::dot(toCamera, toCamera) < 1e-8f) return;
						toCamera = glm::normalize(toCamera);
						const glm::vec3 worldUp = std::abs(toCamera.y) > 0.999f ? glm::vec3(0.0f, 0.0f, 1.0f) : glm::vec3(0.0f, 1.0f, 0.0f);
						transform.rotation = glm::quatLookAt(-toCamera, worldUp);
						SetObjectTransform(text.object, transform);
					}
				});

				// The culling grid: what this view keeps in the acceleration structure (after the moves above)
				const CullingGrid& settings = environment.cullingGrid;
				CullGrid grid;
				grid.enabled = settings.enabled;
				grid.origin = glm::vec2(settings.originX, settings.originZ);
				grid.cellSize = glm::vec2(settings.cellSizeX, settings.cellSizeZ);
				grid.cells = glm::ivec2(settings.columns, settings.rows);
				grid.viewDistance = settings.viewDistance;
				grid.margin = settings.margin;
				grid.keepOutside = settings.keepOutside;
				grid.aroundPoint = settings.mode == 1;
				if (settings.editorLimit && !physicsPlaying) {
					// Editing: what lies around the camera, in either mode (the player may stand far from what is edited)
					grid.maxDistance = std::max(settings.editorDistance, 1.0f);
					grid.aroundPoint = false;
				}
				CullView cullView;
				cullView.position = view.position;
				cullView.forward = view.forward;
				cullView.up = view.up;
				cullView.fovY = view.fovY;
				cullView.aspect = view.aspect;
				// Mode 1: where the player stands (its entity's world position), else the camera
				cullView.point = view.position;
				cullingPlayerFound = false;
				if (grid.enabled && settings.mode == 1) {
					const Entity player = FindNamedEntity(settings.player, cullingPlayer, cullingPlayerName);
					if (graph.IsValid(player) && graph.HasTransform(player)) {
						cullView.point = glm::vec3(graph.GetWorldMatrix(player)[3]);
						cullingPlayerFound = true;
					}
				}
				SetGridCulling(grid, cullView);
			}

			void MainRayTracingScene::FitCullingGrid(float cellSize) {
				CullingGrid& settings = environment.cullingGrid;
				cellSize = std::max(cellSize, 0.5f);
				glm::vec2 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
				graph.GetRegistry().Each<MeshComponent>([&](Entity entity, MeshComponent&) {
					if (!graph.HasTransform(entity)) return;
					const glm::vec3 p(graph.GetWorldMatrix(entity)[3]);
					lo = glm::min(lo, glm::vec2(p.x, p.z));
					hi = glm::max(hi, glm::vec2(p.x, p.z));
				});
				if (lo.x > hi.x) {
					lo = glm::vec2(-cellSize * 4.0f);
					hi = glm::vec2(cellSize * 4.0f);
				}
				// A cell of room all round (objects reach past their origins)
				lo = glm::floor(lo / cellSize) * cellSize - glm::vec2(cellSize);
				hi = glm::ceil(hi / cellSize) * cellSize + glm::vec2(cellSize);
				settings.originX = lo.x;
				settings.originZ = lo.y;
				settings.cellSizeX = cellSize;
				settings.cellSizeZ = cellSize;
				settings.columns = std::clamp(static_cast<int>(std::round((hi.x - lo.x) / cellSize)), 1, 4096);
				settings.rows = std::clamp(static_cast<int>(std::round((hi.y - lo.y) / cellSize)), 1, 4096);
			}

			bool MainRayTracingScene::TerrainResolutionFits(int resolution, std::string& why) const {
				auto triangles = [](int n) { return 2ll * (n - 1) * (n - 1); };
				const int64_t current = terrainPlaced ? terrain.TriangleCount() : 0;
				char what[64];
				std::snprintf(what, sizeof(what), "%d x %d heights", resolution, resolution);
				return TerrainTrianglesFit(triangles(std::clamp(resolution, 2, Fox::Scene::Terrain::MAX_RESOLUTION)) - current, what, why);
			}

			bool MainRayTracingScene::TerrainTrianglesFit(int64_t extraTriangles, const std::string& what, std::string& why) const {
				const int64_t free = videoMemoryFree ? videoMemoryFree() : -1;
				const int64_t extra = extraTriangles * TERRAIN_BYTES_PER_TRIANGLE;
				if (free < 0 || extra * 3 / 2 <= free) {
					return true;
				}
				char text[200];
				std::snprintf(text, sizeof(text), "%s need about %.1f GB more GPU memory, %.1f GB is free", what.c_str(), extra * 1.5 / 1e9, free / 1e9);
				why = text;
				return false;
			}

			void MainRayTracingScene::FitCullingGridToTerrain() {
				CullingGrid& settings = environment.cullingGrid;
				const int side = terrain.MeshPatchesPerSide();
				const float cell = side > 1 ? terrain.Spacing() * terrain.settings.meshPatchCells : terrain.settings.size;
				const float half = terrain.settings.size * 0.5f;
				settings.originX = terrain.settings.position.x - half - cell;
				settings.originZ = terrain.settings.position.z - half - cell;
				settings.cellSizeX = cell;
				settings.cellSizeZ = cell;
				settings.columns = side + 2;
				settings.rows = side + 2;
				settings.enabled = true;
			}

			float MainRayTracingScene::GetGroundHeight() const {
				return environment.groundHeight;
			}

			float MainRayTracingScene::GetGroundHeightAt(float x, float z) const {
				float y = environment.groundHeight;
				if (environment.terrain && terrain.HeightAt(x, z, y)) {
					return y;
				}
				return environment.groundHeight;
			}

			// --- Terrain ---

			void MainRayTracingScene::ResetTerrain() {
				// The blend map textures stay: a terrain made later reuses them
				std::vector<int> textures = std::move(terrain.blendTextures);
				const int resolution = terrain.blendTextureResolution;
				terrain = Fox::Scene::Terrain{};
				terrain.blendTextures = std::move(textures);
				terrain.blendTextureResolution = resolution;
			}

			Fox::Graphics::Vulkan::Material MainRayTracingScene::TerrainSurfaceMaterial() const {
				// Read by Shaders/terrain.slang: the blend maps (layers 1-4, 5-8, 9-12, 13-16) as base colour,
				// metallic roughness, normal and emissive textures, -1 past the last; the blend softness in
				// occlusionStrength; layerMaterial is set by AddEditableSurface
				Fox::Graphics::Vulkan::Material material;
				const int maps = terrain.settings.BlendMapCount();
				auto map = [&](int index) {
					return index < maps && index < static_cast<int>(terrain.blendTextures.size()) ? terrain.blendTextures[index] : -1;
				};
				material.baseColorTexture = map(0);
				material.metallicRoughnessTexture = map(1);
				material.normalTexture = map(2);
				material.emissiveTexture = map(3);
				// Blend maps 5-8 (layers 17-32): in the material after the layers' (TerrainLayerMaterials), its index
				// set where the materials are placed (TerrainSurfaceIndices)
				material.occlusionTexture = -1;
				material.roughness = 1.0f;
				material.metallic = 0.0f;
				material.occlusionStrength = std::max(terrain.settings.blendSoftness, 0.001f);
				return material;
			}

			Fox::Graphics::Vulkan::Material MainRayTracingScene::TerrainSurfaceMaterialAt(uint32_t index) const {
				Fox::Graphics::Vulkan::Material material = TerrainSurfaceMaterial();
				material.layerMaterial = static_cast<int>(index + 1);
				material.occlusionTexture = static_cast<int>(index + 1 + terrain.settings.LayerCount());
				// Its glow is sampled as lights (UpdateTerrainGlow): raygen counts it only where light sampling could not
				material.lightIndex = terrainGlowReserved ? -3 : -1; // TERRAIN_GLOW_LIGHT_INDEX (common.slang)
				return material;
			}

			bool MainRayTracingScene::TerrainGlows() const {
				return std::any_of(terrain.settings.layers.begin(), terrain.settings.layers.end(),
					[](const Fox::Scene::TerrainLayer& layer) { return !layer.emissive.empty() && layer.emissiveStrength > 0.0f; });
			}

			void MainRayTracingScene::UpdateTerrainGlow() {
				if (!terrainPlaced || !terrainGlowReserved) {
					return;
				}
				std::vector<glm::vec3> layerGlow;
				for (const Fox::Scene::TerrainLayer& layer : terrain.settings.layers) {
					layerGlow.push_back(layer.emissive.empty() ? glm::vec3(0.0f)
						: Fox::Scene::Terrain::AverageColor(layer.emissive) * layer.emissiveStrength);
				}
				std::vector<Fox::Graphics::Vulkan::Light> glow;
				for (const auto& triangle : terrain.GlowTriangles(layerGlow, TERRAIN_GLOW_LIGHTS)) {
					Fox::Graphics::Vulkan::Light light{};
					light.type = static_cast<int>(Fox::Core::Loaders::GLTF::LightType::EmissiveTriangle);
					light.position = triangle.corner[0];
					light.tangentX = triangle.corner[1] - triangle.corner[0];
					light.tangentY = triangle.corner[2] - triangle.corner[0];
					light.color = triangle.emission;
					light.material = -1; // Its colour as it is
					light.oneSided = 1.0f; // Upwards only: the ground right under it gets none
					glow.push_back(light);
				}
				SetSurfaceLights(terrainSurface, glow);
			}

			std::vector<Fox::Graphics::Vulkan::Material> MainRayTracingScene::TerrainLayerMaterials() {
				Fox::Scene::TextureLibrary& library = *textureLibrary;
				std::vector<Fox::Graphics::Vulkan::Material> layers;
				for (const Fox::Scene::TerrainLayer& layer : terrain.settings.layers) {
					// How Shaders/terrain.slang reads a layer: albedo, normal map, packed occlusion / roughness /
					// metallic as for any material; the height map in emissiveTexture; repeats per meter in uvScale;
					// uvRotation 1 for a DirectX normal map
					Fox::Graphics::Vulkan::Material material;
					material.baseColor[0] = layer.tint.r;
					material.baseColor[1] = layer.tint.g;
					material.baseColor[2] = layer.tint.b;
					material.baseColorTexture = library.Texture(layer.albedo, true);
					material.normalTexture = library.Texture(layer.normal, false);
					material.normalScale = layer.normalStrength;
					const bool packed = !(layer.occlusion.empty() && layer.roughness.empty() && layer.metallic.empty());
					if (packed) {
						const int texture = library.PackedOcclusionRoughnessMetallic(layer.occlusion, layer.roughness, layer.metallic);
						material.metallicRoughnessTexture = texture;
					}
					// Its occlusion map's share (0: none); occlusionTexture holds the emissive map, emissive its strength
					material.occlusionStrength = layer.occlusion.empty() ? 0.0f : 1.0f;
					material.occlusionTexture = layer.emissive.empty() ? -1 : library.Texture(layer.emissive, true);
					material.emissive[0] = material.emissive[1] = material.emissive[2] = layer.emissive.empty() ? 0.0f : layer.emissiveStrength;
					material.metallic = packed ? 1.0f : 0.0f;
					material.roughness = layer.roughnessScale;
					material.emissiveTexture = library.Texture(layer.height, false);
					const float repeats = 1.0f / std::max(layer.tiling, 0.01f);
					material.uvScale[0] = repeats;
					material.uvScale[1] = repeats;
					material.uvRotation = layer.normalGreenUp ? 0.0f : 1.0f;
					layers.push_back(material);
				}
				// Last: the blend maps 5-8 in the four textures the terrain material holds maps 1-4 in (read by
				// Shaders/terrain.slang through the terrain material's occlusionTexture)
				Fox::Graphics::Vulkan::Material more;
				const int maps = terrain.settings.BlendMapCount();
				auto map = [&](int index) {
					return index < maps && index < static_cast<int>(terrain.blendTextures.size()) ? terrain.blendTextures[index] : -1;
				};
				more.baseColorTexture = map(4);
				more.metallicRoughnessTexture = map(5);
				more.normalTexture = map(6);
				more.emissiveTexture = map(7);
				more.emissive[0] = more.emissive[1] = more.emissive[2] = 0.0f;
				layers.push_back(more);
				return layers;
			}

			void MainRayTracingScene::PlaceTerrain() {
				if (!terrain.IsCreated()) {
					// Flat at the height of the ground plane it replaces, all grass
					Fox::Scene::TerrainSettings settings = Fox::Scene::TerrainSettings::Defaults();
					settings.position.y = environment.groundHeight;
					terrain.Create(settings);
				}

				// The blend map textures: made once per size, then only their changed texels are uploaded
				const int blendSize = terrain.settings.blendResolution;
				const int maps = terrain.settings.BlendMapCount();
				if (terrain.blendTextureResolution != blendSize) {
					terrain.blendTextures.clear();
				}
				bool made = false;
				for (int map = 0; map < maps; map++) {
					const std::vector<uint8_t> pixels = terrain.BlendPixels(map, 0, 0, blendSize, blendSize);
					if (map >= static_cast<int>(terrain.blendTextures.size())) {
						terrain.blendTextures.push_back(textureLibrary->CreateTexture(pixels, blendSize, blendSize));
						made = true;
					}
					else if (made) {
						// Kept from an earlier terrain of this size, while others were made: brought up to date too
						UpdateTextureRegion(terrain.blendTextures[map], 0, 0, blendSize, blendSize, pixels);
					}
				}
				terrain.blendTextureResolution = blendSize;
				if (made) {
					int x0, y0, x1, y1;
					terrain.TakeDirtyBlend(x0, y0, x1, y1); // Uploaded with them
				}

				// One mesh, or a surface per mesh patch (each its own object for grid culling): the first carries the
				// layer materials and the glow lights, the others share them
				const int patchCount = terrain.MeshPatchCount();
				const glm::mat4 terrainTransform = glm::translate(glm::mat4(1.0f), terrain.settings.position);
				std::vector<Fox::Graphics::Vulkan::Vertex> terrainVertices;
				std::vector<uint32_t> terrainIndices;
				// A refined patch from its own grid
				auto buildPatch = [&](int patch) {
					const int f = terrain.FineOf(patch);
					if (f >= 0) terrain.BuildFinePatch(terrain.GetFinePatches()[f], terrainVertices, terrainIndices);
					else terrain.BuildMeshPatch(patch, terrainVertices, terrainIndices);
				};
				buildPatch(0);
				terrainSurface = AddEditableSurface(terrainVertices, terrainIndices, TerrainSurfaceMaterial(), TerrainLayerMaterials(),
					terrainTransform, patchCount > 1 ? "Terrain patch" : "Terrain");
				terrainPatchSurfaces.assign(1, terrainSurface);
				terrainPlaced = true;
				terrainGlowReserved = TerrainGlows();
				if (terrainGlowReserved) {
					ReserveSurfaceLights(terrainSurface, TERRAIN_GLOW_LIGHTS);
					UpdateTerrainGlow();
				}
				SetMaterial(GetSurfaceMaterial(terrainSurface), TerrainSurfaceMaterialAt(GetSurfaceMaterial(terrainSurface)));
				const Fox::Graphics::Vulkan::Material shared = TerrainSurfaceMaterialAt(GetSurfaceMaterial(terrainSurface));
				for (int patch = 1; patch < patchCount; patch++) {
					buildPatch(patch);
					// The first patch's material: one for all of them (a material each would run out at 64 x 64)
					terrainPatchSurfaces.push_back(AddEditableSurface(terrainVertices, terrainIndices, shared, {}, terrainTransform, "Terrain patch",
						static_cast<int>(GetSurfaceMaterial(terrainSurface))));
				}
				terrainPatchEdited.assign(terrainPatchSurfaces.size(), 0);
				int first, last;
				terrain.TakeDirtyRows(first, last); // The mesh is current
				navHeights.clear();
				for (auto& refined : terrain.GetFinePatches()) {
					terrain.TakeDirtyFine(refined, first, last);
				}
				PlaceTerrainDetail();
			}

			void MainRayTracingScene::PlaceTerrainDetail() {
				detailSurfaces.clear();
				detailSurfacePatch.clear();
				detailSurfaceEdited.clear();
				detailNeedsSurfaces = false;
				auto& patches = terrain.GetDetailPatches();
				for (auto& patch : patches) {
					patch.surface = -1;
				}
				if (!terrain.HasDetail()) {
					return;
				}
				// The terrain's own material, its layers shared: the patches show the same ground
				Fox::Graphics::Vulkan::Material material = TerrainSurfaceMaterialAt(GetSurfaceMaterial(terrainSurface));
				std::vector<uint32_t> indices;
				terrain.BuildDetailIndices(indices);
				const int v = terrain.DetailVerticesPerSide();
				const glm::mat4 transform = glm::translate(glm::mat4(1.0f), terrain.settings.position);
				std::vector<Fox::Graphics::Vulkan::Vertex> vertices;
				const int count = static_cast<int>(patches.size()) + SPARE_DETAIL_SURFACES;
				for (int k = 0; k < count; k++) {
					if (k < static_cast<int>(patches.size())) {
						terrain.BuildDetailRows(patches[k], 0, v - 1, vertices);
						patches[k].surface = k;
						int first, last;
						terrain.TakeDirtyDetail(patches[k], first, last); // Current
					}
					else {
						// A spare: every point at one spot far below, out of sight (no area, nothing to hit)
						Fox::Graphics::Vulkan::Vertex hidden{};
						hidden.position[1] = -10000.0f;
						hidden.position[3] = 1.0f;
						hidden.normal[1] = 1.0f;
						vertices.assign(static_cast<size_t>(v) * v, hidden);
					}
					// One material for all the detail surfaces (the first one's)
					detailSurfaces.push_back(AddEditableSurface(vertices, indices, material, {}, transform, "Terrain detail",
						detailSurfaces.empty() ? -1 : static_cast<int>(GetSurfaceMaterial(detailSurfaces.front()))));
					detailSurfacePatch.push_back(k < static_cast<int>(patches.size()) ? k : -1);
					detailSurfaceEdited.push_back(0);
				}
			}

			void MainRayTracingScene::ApplyTerrainDetail(bool strokeEnded) {
				auto& patches = terrain.GetDetailPatches();
				const int v = terrain.DetailVerticesPerSide();
				std::vector<Fox::Graphics::Vulkan::Vertex> rows;
				for (size_t p = 0; p < patches.size(); p++) {
					auto& patch = patches[p];
					if (patch.surface < 0) {
						// New: a spare surface takes it, or the scene makes room with its next rebuild
						const auto spare = std::find(detailSurfacePatch.begin(), detailSurfacePatch.end(), -1);
						if (spare == detailSurfacePatch.end()) {
							detailNeedsSurfaces = true;
							continue;
						}
						patch.surface = static_cast<int>(spare - detailSurfacePatch.begin());
						*spare = static_cast<int>(p);
						patch.dirtyRow0 = 0;
						patch.dirtyRow1 = v - 1;
					}
					int first, last;
					if (terrain.TakeDirtyDetail(patch, first, last)) {
						terrain.BuildDetailRows(patch, first, last, rows);
						UpdateSurfaceVertices(detailSurfaces[patch.surface], static_cast<uint32_t>(first) * v, rows.data(), static_cast<uint32_t>(rows.size()));
						if (first == 0 && last == v - 1) {
							InvalidateSurfaceBounds(detailSurfaces[patch.surface]); // A spare that just took its place
						}
						detailSurfaceEdited[patch.surface] = 1;
					}
				}
				if (strokeEnded) {
					for (size_t k = 0; k < detailSurfaces.size(); k++) {
						if (detailSurfaceEdited[k]) {
							RebuildSurface(detailSurfaces[k]);
							detailSurfaceEdited[k] = 0;
						}
					}
					if (detailNeedsSurfaces) {
						detailNeedsSurfaces = false;
						MarkStructureChanged(); // More surfaces, and spares again
					}
				}
			}

			void MainRayTracingScene::ApplyTerrainLayers() {
				if (!terrainPlaced) {
					return;
				}
				const uint32_t index = GetSurfaceMaterial(terrainSurface);
				const Fox::Graphics::Vulkan::Material surface = TerrainSurfaceMaterialAt(index);
				SetMaterial(index, surface);
				const std::vector<Fox::Graphics::Vulkan::Material> layers = TerrainLayerMaterials();
				for (size_t i = 0; i < layers.size(); i++) {
					SetMaterial(index + 1 + static_cast<uint32_t>(i), layers[i]);
				}
				for (size_t detail : detailSurfaces) {
					SetMaterial(GetSurfaceMaterial(detail), surface); // The same blend maps and layers
				}
				for (size_t p = 1; p < terrainPatchSurfaces.size(); p++) {
					SetMaterial(GetSurfaceMaterial(terrainPatchSurfaces[p]), surface);
				}
				if (TerrainGlows() && !terrainGlowReserved) {
					MarkStructureChanged(); // Room for its lights
				}
				UpdateTerrainGlow();
			}

			std::shared_ptr<const Fox::Scene::GrayImage> MainRayTracingScene::GetTerrainLayerHeight(int layer) {
				if (layer < 0 || layer >= terrain.settings.LayerCount() || terrain.settings.layers[layer].height.empty()) {
					return nullptr;
				}
				const Fox::Scene::TerrainLayer& settings = terrain.settings.layers[layer];
				return GetTerrainHeightMap(settings.height, settings.tiling);
			}

			std::shared_ptr<const Fox::Scene::GrayImage> MainRayTracingScene::GetTerrainHeightMap(const std::string& file, float tiling) {
				if (file.empty()) {
					return nullptr;
				}
				try {
					// Its full size first (loaded once), for how many of its texels fall between two heights
					const auto full = textureLibrary->Height(file, 1, false, "", 0.5f);
					if (!full || full->width == 0) {
						return nullptr;
					}
					// Baked at the spacing it goes to: a selected refined patch's, the detail patches' or the grid's
					const float spacing = terrain.BakeSpacing();
					const float texelsPerSpacing = full->width * spacing / std::max(tiling, 0.01f);
					int factor = 1;
					while (factor * 2 <= texelsPerSpacing * 0.5f && full->width / (factor * 2) >= 4) {
						factor *= 2;
					}
					return factor == 1 ? full : textureLibrary->Height(file, factor, false, "", 0.5f);
				}
				catch (const std::exception&) {
					return nullptr;
				}
			}

			std::shared_ptr<const Fox::Scene::GrayImage> MainRayTracingScene::GetTerrainPathDisplacement(const Fox::Scene::TerrainPathComponent& path) {
				if (!path.displace) {
					return nullptr;
				}
				std::string file = path.displacementMap;
				if (file.empty() && path.layer >= 0 && path.layer < terrain.settings.LayerCount()) {
					file = terrain.settings.layers[path.layer].height;
				}
				return GetTerrainHeightMap(file, path.displacementTiling);
			}

			void MainRayTracingScene::ApplyTerrainEdits(bool strokeEnded) {
				if (!terrainPlaced) {
					return;
				}
				if (strokeEnded) {
					InvalidatePaths(); // The ground changed under them
				}
				int first, last;
				if (terrain.TakeDirtyRows(first, last)) {
					navHeights.clear();
					// The rows of each mesh patch they cross
					std::vector<Fox::Graphics::Vulkan::Vertex> rows;
					for (size_t p = 0; p < terrainPatchSurfaces.size(); p++) {
						if (terrain.FineOf(static_cast<int>(p)) >= 0) continue; // Its own grid (below)
						int c0, r0, c1, r1;
						terrain.MeshPatchRange(static_cast<int>(p), c0, r0, c1, r1);
						const int a = std::max(first, r0), b = std::min(last, r1);
						if (a > b) continue;
						terrain.BuildRows(a, b, rows, c0, c1);
						UpdateSurfaceVertices(terrainPatchSurfaces[p], static_cast<uint32_t>(a - r0) * static_cast<uint32_t>(c1 - c0 + 1),
							rows.data(), static_cast<uint32_t>(rows.size()));
						terrainPatchEdited[p] = 1;
					}
				}
				// Refined patches: their rows that changed
				for (auto& refined : terrain.GetFinePatches()) {
					if (refined.patch < 0 || refined.patch >= static_cast<int>(terrainPatchSurfaces.size())) continue;
					if (terrain.TakeDirtyFine(refined, first, last)) {
						std::vector<Fox::Graphics::Vulkan::Vertex> rows;
						terrain.BuildFineRows(refined, first, last, rows);
						UpdateSurfaceVertices(terrainPatchSurfaces[refined.patch], static_cast<uint32_t>(first) * static_cast<uint32_t>(refined.columns),
							rows.data(), static_cast<uint32_t>(rows.size()));
						terrainPatchEdited[refined.patch] = 1;
					}
				}
				int x0, y0, x1, y1;
				if (terrain.TakeDirtyBlend(x0, y0, x1, y1)) {
					// Painting one layer moves the weights of all the others: every blend map changes there
					const int maps = std::min(terrain.settings.BlendMapCount(), static_cast<int>(terrain.blendTextures.size()));
					for (int map = 0; map < maps; map++) {
						UpdateTextureRegion(terrain.blendTextures[map], x0, y0, x1 - x0, y1 - y0, terrain.BlendPixels(map, x0, y0, x1, y1));
					}
				}
				if (strokeEnded) {
					for (size_t p = 0; p < terrainPatchSurfaces.size(); p++) {
						if (terrainPatchEdited[p]) {
							RebuildSurface(terrainPatchSurfaces[p]);
							terrainPatchEdited[p] = 0;
						}
					}
				}
				ApplyTerrainDetail(strokeEnded);
				if (strokeEnded) {
					UpdateTerrainGlow(); // Where the glowing layers are now
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddTree(const glm::vec3& position, const Tree* copyOf, Entity parent) {
				Fox::Scene::Transform transform;
				if (copyOf) {
					// Turned and sized as the tree it copies
					for (Entity other : GetTreeEntities()) {
						if (GetTree(other) == copyOf) {
							transform = graph.GetWorldTransform(other);
						}
					}
				}
				transform.position = position;

				const Entity entity = graph.CreateEntity("Tree " + std::to_string(GetTreeEntities().size() + 1), parent);
				graph.SetWorldTransform(entity, transform);

				MeshComponent mesh;
				mesh.type = MeshComponent::Type::Tree;
				mesh.tree = copyOf ? copyOf->CloneSettings() : std::make_shared<Tree>();
				MeshChanged(&graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh)), nullptr);
				return entity;
			}

			std::vector<Fox::Graphics::Vulkan::Material> MainRayTracingScene::MaterialsFor(const TreeLook& look) {
				Fox::Scene::TextureLibrary& library = *textureLibrary;

				// Colour (sRGB) and normal map as they are; occlusion, roughness and metallic packed into one
				// texture the glTF way (R occlusion, G roughness, B metallic)
				auto surface = [&](const SurfaceTextures& textures, const glm::vec3& tint, float roughness) {
					Fox::Graphics::Vulkan::Material material;
					material.baseColor[0] = tint.r;
					material.baseColor[1] = tint.g;
					material.baseColor[2] = tint.b;
					material.roughness = roughness;
					material.baseColorTexture = library.Texture(textures.albedo, true);
					material.normalTexture = library.Texture(textures.normal, false);

					const bool packed = !(textures.occlusion.empty() && textures.roughness.empty() && textures.metallic.empty());
					if (packed) {
						const int texture = library.PackedOcclusionRoughnessMetallic(textures.occlusion, textures.roughness, textures.metallic);
						material.metallicRoughnessTexture = texture;
						material.occlusionTexture = textures.occlusion.empty() ? -1 : texture;
					}
					material.metallic = packed ? 1.0f : 0.0f; // The factor multiplies the texture
					return material;
				};

				Fox::Graphics::Vulkan::Material bark = surface(look.bark, look.barkTint, look.barkRoughness);
				Fox::Graphics::Vulkan::Material leaf = surface(look.leaf, look.leafTint, look.leafRoughness);
				leaf.alphaCutoff = look.alphaCutoff;

				// The leaf alpha builds the opacity micromaps
				if (leaf.baseColorTexture >= 0 && !HasAlphaMask(leaf.baseColorTexture)) {
					if (const auto* alpha = library.Alpha(look.leaf.albedo)) {
						SetAlphaMask(leaf.baseColorTexture, *alpha);
					}
				}

				// Fruit: a plain colour, glossy
				Fox::Graphics::Vulkan::Material fruit;
				fruit.baseColor[0] = look.fruitColor.r;
				fruit.baseColor[1] = look.fruitColor.g;
				fruit.baseColor[2] = look.fruitColor.b;
				fruit.roughness = look.fruitRoughness;
				fruit.metallic = 0.0f;
				return { bark, leaf, fruit };
			}

			void MainRayTracingScene::GenerateTreeMesh(Tree& tree) {
				const auto start = std::chrono::steady_clock::now();
				Fox::Scene::TextureLibrary& library = *textureLibrary;

				Fox::Graphics::Geometry::TreeSettings settings = tree.shape;
				settings.normalMapGreenUp = tree.look.bark.normalGreenUp;
				settings.leafNormalMapGreenUp = tree.look.leaf.normalGreenUp;

				// Height maps: averaged down to about the triangle size (finer detail would only alias between the
				// vertices; the normal maps carry it). Leaves are flat outside their alpha.
				settings.height = nullptr;
				if (auto bark = library.Height(tree.look.bark.displacement, 16, tree.look.bark.invertDisplacement, "", settings.displacementMidlevel)) {
					settings.height = [bark](float u, float v) { return bark->Sample(u, v); };
				}
				settings.leafHeight = nullptr;
				if (auto leaf = library.Height(tree.look.leaf.displacement, 32, tree.look.leaf.invertDisplacement, tree.look.leaf.albedo, settings.leafDisplacementMidlevel)) {
					settings.leafHeight = [leaf](float u, float v) { return leaf->Sample(u, v); };
				}

				// Cards keep the leaf texture's proportions
				if (const auto* alpha = library.Alpha(tree.look.leaf.albedo); alpha && alpha->height > 0) {
					settings.leafAspect = static_cast<float>(alpha->width) / static_cast<float>(alpha->height);
				}

				tree.mesh = std::make_shared<Fox::Graphics::Geometry::SkinnedMesh>(Fox::Graphics::Geometry::GenerateTree(settings));

				// Cluster level of detail: part 0 is the bark, part 1 the leaf cards, part 2 the fruit
				tree.lod = nullptr;
				if (ClusterLodEnabled()) {
					Fox::Platform::Splash::SetStatus("Building the trees' level of detail");
					tree.lod = std::make_shared<Fox::Graphics::Geometry::ClusterLod>(Fox::Graphics::Geometry::BuildClusterLod(*tree.mesh, { false, true, false }));
					const auto& lod = *tree.lod;
					std::cout << "Cluster LOD: " << lod.clusters.size() << " clusters in " << lod.levels.size() << " levels, "
						<< lod.TriangleCount() << " triangles, " << lod.addedVertices << " vertices added (leaf cards), " << lod.buildSeconds * 1000.0f << " ms\n";
					for (size_t l = 0; l < lod.levels.size(); l++) {
						uint32_t triangles = 0;
						for (uint32_t c = 0; c < lod.levels[l].clusterCount; c++) {
							triangles += lod.clusters[lod.levels[l].firstCluster + c].triangleCount;
						}
						std::cout << "  level " << l << ": " << lod.levels[l].clusterCount << " clusters, " << triangles << " triangles, error "
							<< lod.levels[l].minSelfError << "\n";
					}
				}
				tree.skeleton = std::make_unique<Fox::Animation::WindSkeleton>(tree.mesh->bones, tree.wind);
				tree.size = 0.0f; // Measured again
				tree.regenerate = false;
				tree.generationSeconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
			}

			bool MainRayTracingScene::ApplyTreeChanges(std::string& error) {
				treesChanged = false;
				if (GetLivePlacementCount() > 0) {
					structureChanged = true; // Places them again, with the trees (the trees' rebuild would drop them)
					return true;
				}
				graph.UpdateTransforms();
				auto& registry = graph.GetRegistry();
				try {
					// Entities sharing a tree are instances of it: its geometry is generated, stored and deformed once
					const std::vector<Entity> entities = GetTreeEntities();
					std::vector<Tree*> trees;
					std::vector<std::vector<Entity>> users;
					std::unordered_map<Tree*, size_t> indexOf;
					for (Entity entity : entities) {
						Tree* tree = GetTree(entity);
						auto [it, added] = indexOf.emplace(tree, trees.size());
						if (added) {
							trees.push_back(tree);
							users.emplace_back();
						}
						users[it->second].push_back(entity);
					}

					std::vector<DynamicMesh> meshes;
					for (size_t t = 0; t < trees.size(); t++) {
						Tree& tree = *trees[t];
						if (tree.regenerate || !tree.mesh) {
							GenerateTreeMesh(tree);
						}

						DynamicMesh mesh;
						mesh.mesh = tree.mesh.get();
						mesh.lod = tree.lod.get();
						mesh.materials = MaterialsFor(tree.look);
						mesh.transform = graph.GetWorldTransform(users[t][0]);
						mesh.name = graph.GetName(users[t][0]);
						for (size_t u = 1; u < users[t].size(); u++) {
							mesh.moreTransforms.push_back(graph.GetWorldTransform(users[t][u]));
							mesh.moreNames.push_back(graph.GetName(users[t][u]));
						}
						meshes.push_back(std::move(mesh));
					}

					const std::vector<DynamicMeshHandle> handles = RebuildDynamicMeshes(meshes);

					// The previous trees' objects are gone (or someone else's now). Only theirs: lights, cloths,
					// destructibles, texts... keep theirs (clicks in the view select them)
					for (Entity& entity : objectEntities) {
						if (!graph.IsValid(entity)) {
							entity = Entity{};
							continue;
						}
						const MeshComponent* mesh = registry.TryGet<MeshComponent>(entity);
						if (mesh && mesh->type == MeshComponent::Type::Tree) {
							entity = Entity{};
						}
					}
					objectEntities.resize(GetObjectCount());

					for (size_t t = 0; t < trees.size(); t++) {
						trees[t]->handle = handles[t];
						trees[t]->placed = true;
						for (size_t u = 0; u < users[t].size(); u++) {
							const Entity entity = users[t][u];
							MeshComponent& mesh = registry.Get<MeshComponent>(entity);
							mesh.placed = true;
							mesh.object = u == 0 ? handles[t].object : handles[t].moreObjects[u - 1];
							mesh.placedMatrix = registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
							objectEntities[mesh.object] = entity;
						}
					}
					ForgetStalePlacements();
					SyncMeshes();
					objectsChanged = true;
					return true;
				}
				catch (const std::exception& e) {
					error = e.what();
					return false;
				}
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddTreeInstance(const std::shared_ptr<Tree>& tree, const Fox::Scene::Transform& transform,
				const std::string& name, Entity parent, bool rebuild) {
				const Entity entity = graph.CreateEntity(name, parent);
				graph.SetWorldTransform(entity, transform);
				MeshComponent mesh;
				mesh.type = MeshComponent::Type::Tree;
				mesh.tree = tree;
				MeshComponent& added = graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh));
				if (rebuild) {
					MeshChanged(&added, nullptr);
				}
				return entity;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddModelInstance(const std::string& file, bool displacement, const Fox::Scene::Transform& transform,
				const std::string& name, Entity parent, bool rebuild) {
				const Entity entity = graph.CreateEntity(name, parent);
				graph.SetWorldTransform(entity, transform);
				MeshComponent mesh;
				mesh.type = MeshComponent::Type::Model;
				mesh.file = file;
				mesh.displacement = displacement;
				MeshComponent& added = graph.GetRegistry().Add<MeshComponent>(entity, std::move(mesh));
				if (rebuild) {
					MeshChanged(&added, nullptr);
				}
				return entity;
			}

			bool MainRayTracingScene::BakeSurfaceDetail(Entity entity, std::string& file, std::string& error) {
				MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
				if (!mesh || !(mesh->type == MeshComponent::Type::Model || mesh->IsShape())) {
					error = "only a model or a shape can be baked";
					return false;
				}
				if (!mesh->detail.Active()) {
					error = "it has no surface detail (Subdivisions and Strength are 0)";
					return false;
				}
				if (mesh->type == MeshComponent::Type::Model && mesh->file.empty()) {
					error = "it has no model file";
					return false;
				}

				// Models/Baked/<the model's or the entity's name>.glb in the project, numbered when that is taken
				std::string stem = mesh->type == MeshComponent::Type::Model ? std::filesystem::path(mesh->file).stem().string() : graph.GetName(entity);
				for (char& c : stem) {
					if (!std::isalnum(static_cast<unsigned char>(c)) && c != '-' && c != '_') c = '-';
				}
				if (stem.empty()) stem = "Baked";
				const std::filesystem::path root = Fox::Core::Project::ProjectRoot();
				for (int n = 1;; n++) {
					file = "Models/Baked/" + stem + (n > 1 ? "-" + std::to_string(n) : std::string()) + ".glb";
					std::error_code ignored;
					if (!std::filesystem::exists(root / file, ignored) && !Fox::Core::Project::Exists(file)) break;
				}
				const std::string path = (root / file).string();

				Fox::Graphics::Geometry::SurfaceDetailStats stats;
				if (mesh->type == MeshComponent::Type::Model) {
					if (!Fox::Core::Loaders::GLTF::GLTFLoader::BakeSurfaceDetail(mesh->file, path, mesh->detail, error, &stats)) {
						return false;
					}
				}
				else {
					// The shape as it is drawn (a glowing one's segments too), with its material
					const SurfaceMaterial& surface = mesh->material;
					const bool glows = surface.emissionStrength > 0.0f;
					uint32_t segments = Fox::Scene::ShapeSegments(mesh->radius, glows);
					if (mesh->detail.iterations > 0) {
						segments = std::max(16u, segments >> std::min(mesh->detail.iterations, 2));
					}
					std::vector<Fox::Graphics::Vulkan::Vertex> vertices;
					std::vector<uint32_t> indices;
					Fox::Scene::BuildShape(*mesh, segments, vertices, indices);
					Fox::Scene::ApplyShapeDetail(*mesh, vertices, indices, &stats.problem);
					std::vector<Fox::Core::Loaders::GLTF::VertexData> data(vertices.size());
					for (size_t i = 0; i < vertices.size(); i++) {
						for (int c = 0; c < 3; c++) {
							data[i].position[c] = vertices[i].position[c];
							data[i].normal[c] = vertices[i].normal[c];
						}
						for (int c = 0; c < 4; c++) data[i].tangent[c] = vertices[i].tangent[c];
						data[i].texCoord[0] = vertices[i].uv[0];
						data[i].texCoord[1] = vertices[i].uv[1];
					}
					Fox::Core::Loaders::GLTF::MaterialData material;
					material.name = graph.GetName(entity);
					material.baseColorFactor[0] = surface.color.r;
					material.baseColorFactor[1] = surface.color.g;
					material.baseColorFactor[2] = surface.color.b;
					material.roughnessFactor = surface.roughness;
					material.metallicFactor = surface.metallic;
					if (glows) {
						material.emissiveFactor[0] = surface.emission.r;
						material.emissiveFactor[1] = surface.emission.g;
						material.emissiveFactor[2] = surface.emission.b;
						material.emissiveStrength = surface.emissionStrength;
					}
					material.transmissionFactor = surface.transmission;
					material.ior = surface.ior;
					material.attenuationDistance = surface.attenuationDistance;
					material.attenuationColor[0] = surface.attenuationColor.r;
					material.attenuationColor[1] = surface.attenuationColor.g;
					material.attenuationColor[2] = surface.attenuationColor.b;
					if (!Fox::Core::Loaders::GLTF::GLTFLoader::WriteMeshFile(path, data, indices, material, glows ? surface.emissionMap : std::string(), error)) {
						return false;
					}
				}
				std::cout << "Baked surface detail into " << file << (stats.problem.empty() ? "" : " (" + stats.problem + ")") << "\n";

				// The entity draws the baked file now, with no detail of its own (a Material component stays: slot 0)
				const MeshComponent::Type previous = mesh->type;
				mesh->type = MeshComponent::Type::Model;
				mesh->file = file;
				mesh->displacement = false;
				mesh->detail = {};
				MeshChanged(mesh, &previous);
				return true;
			}

			float MainRayTracingScene::GetModelBottom(const std::string& file, bool displacement, const Fox::Graphics::Geometry::SurfaceDetail& detail) {
				const std::string key = ModelKey(file, displacement, detail);
				if (auto it = modelBottoms.find(key); it != modelBottoms.end()) {
					return it->second;
				}
				float bottom = 0.0f;
				try {
					const auto& vertices = LoadModel(file, displacement, detail).GetVertices();
					if (!vertices.empty()) {
						bottom = std::numeric_limits<float>::max();
						for (const auto& vertex : vertices) {
							bottom = std::min(bottom, vertex.position[1]);
						}
					}
				}
				catch (const std::exception& e) {
					std::cout << "Model " << file << ": " << e.what() << "\n";
				}
				modelBottoms[key] = bottom;
				return bottom;
			}

			// --- Water ---

			void MainRayTracingScene::PlaceWater(Entity entity, Fox::Scene::WaterComponent& water) {
				const glm::mat4 world = graph.GetRegistry().Get<Fox::Scene::WorldTransformComponent>(entity).matrix;
				const glm::vec3 center(world[3]);
				water.placedMatrix = world;

				Fox::Scene::WaterSimulation::Grid grid;
				grid.cellSize = std::max(water.cellSize, 0.02f);
				grid.width = std::clamp(static_cast<uint32_t>(std::round(water.size.x / grid.cellSize)), 4u, 512u);
				grid.depth = std::clamp(static_cast<uint32_t>(std::round(water.size.y / grid.cellSize)), 4u, 512u);
				grid.cellSize = std::max(water.size.x / grid.width, water.size.y / grid.depth); // Whole cells over the size
				grid.origin = glm::vec3(center.x - 0.5f * grid.width * grid.cellSize, center.y, center.z - 0.5f * grid.depth * grid.cellSize);

				// The bed under every cell, and the water up to the entity's height
				PendingWater pending;
				pending.entity = entity;
				pending.grid = grid;
				const uint32_t cells = grid.width * grid.depth;
				pending.bed.resize(cells);
				pending.depth.resize(cells);
				std::vector<Fox::Graphics::Vulkan::Vertex> surfaceVertices(cells);
				for (uint32_t j = 0; j < grid.depth; j++) {
					for (uint32_t i = 0; i < grid.width; i++) {
						const uint32_t c = j * grid.width + i;
						const float x = grid.origin.x + (i + 0.5f) * grid.cellSize, z = grid.origin.z + (j + 0.5f) * grid.cellSize;
						const float bed = GetGroundHeightAt(x, z);
						pending.bed[c] = bed;
						pending.depth[c] = std::max(center.y - bed, 0.0f);
						Fox::Graphics::Vulkan::Vertex& vertex = surfaceVertices[c];
						vertex = {};
						vertex.position[0] = x;
						vertex.position[1] = pending.depth[c] > 0.0f ? center.y : bed - 0.05f;
						vertex.position[2] = z;
						vertex.position[3] = 1.0f;
						vertex.normal[1] = 1.0f;
						vertex.uv[0] = (i + 0.5f) / grid.width;
						vertex.uv[1] = (j + 0.5f) / grid.depth;
					}
				}
				std::vector<uint32_t> surfaceIndices;
				surfaceIndices.reserve(static_cast<size_t>(grid.width - 1) * (grid.depth - 1) * 6);
				for (uint32_t j = 0; j + 1 < grid.depth; j++) {
					for (uint32_t i = 0; i + 1 < grid.width; i++) {
						const uint32_t a = j * grid.width + i, b = a + 1, c = a + grid.width, d = c + 1;
						surfaceIndices.insert(surfaceIndices.end(), { a, c, b, b, c, d }); // Facing up
					}
				}

				water.surface = AddSimulatedSurface(surfaceVertices, surfaceIndices, water.ToMaterial(), graph.GetName(entity));

				// Spray: a little octahedron per droplet, inactive (NaN corners) until thrown
				water.hasSpray = water.sprayDroplets > 0;
				if (water.hasSpray) {
					const uint32_t droplets = std::min(water.sprayDroplets, 65536u);
					std::vector<Fox::Graphics::Vulkan::Vertex> dropletVertices(static_cast<size_t>(droplets) * 6);
					for (auto& vertex : dropletVertices) {
						vertex = {};
						vertex.position[0] = std::numeric_limits<float>::quiet_NaN(); // Inactive until thrown
						vertex.position[1] = center.y;
						vertex.position[2] = center.z;
						vertex.position[3] = 1.0f;
						vertex.normal[1] = 1.0f;
					}
					// Corners +x, -x, +y, -y, +z, -z
					const uint32_t faces[8][3] = { { 2, 4, 0 }, { 2, 0, 5 }, { 2, 5, 1 }, { 2, 1, 4 }, { 3, 0, 4 }, { 3, 5, 0 }, { 3, 1, 5 }, { 3, 4, 1 } };
					std::vector<uint32_t> dropletIndices;
					dropletIndices.reserve(static_cast<size_t>(droplets) * 24);
					for (uint32_t d = 0; d < droplets; d++) {
						for (const auto& face : faces) {
							for (uint32_t corner : face) {
								dropletIndices.push_back(d * 6 + corner);
							}
						}
					}
					// A droplet is clear water, but spray is many of them, smaller than a pixel: light bounces between them
					// and scatters every way, so it looks white. (Clear glass this small also traps a path tracer's rays
					// by total internal reflection until they run out of bounces, and turns black.)
					Fox::Graphics::Vulkan::Material droplet;
					droplet.baseColor[0] = droplet.baseColor[1] = droplet.baseColor[2] = 0.9f;
					droplet.roughness = 0.3f;
					droplet.metallic = 0.0f;
					droplet.transmission = 0.0f;
					droplet.ior = 1.333f;
					water.spraySurface = AddSimulatedSurface(dropletVertices, dropletIndices, droplet, graph.GetName(entity) + " spray");
					pending.droplets = droplets;
				}
				pendingWater.push_back(std::move(pending));
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddWater(const glm::vec3& position, Entity parent) {
				const Entity entity = graph.CreateEntity("Water", parent);
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<Fox::Scene::WaterComponent>(entity);
				structureChanged = true;
				return entity;
			}

			void MainRayTracingScene::WaterLookChanged(Entity entity) {
				const Fox::Scene::WaterComponent* water = graph.GetRegistry().TryGet<Fox::Scene::WaterComponent>(entity);
				if (water && water->placed) {
					SetMaterial(GetSurfaceMaterial(water->surface), water->ToMaterial());
				}
			}

			bool MainRayTracingScene::SplashWater(const glm::vec3& origin, const glm::vec3& direction) {
				bool splashed = false;
				graph.GetRegistry().Each<Fox::Scene::WaterComponent>([&](Entity, Fox::Scene::WaterComponent& water) {
					if (splashed || !water.placed || !water.splashOnClick || !water.simulation || std::abs(direction.y) < 1e-6f) {
						return;
					}
					// Where the ray meets the water's level, if that is over it
					const auto& grid = water.simulation->GetGrid();
					const float t = (grid.origin.y - origin.y) / direction.y;
					if (t <= 0.0f) {
						return;
					}
					const glm::vec3 point = origin + direction * t;
					const float x = point.x - grid.origin.x, z = point.z - grid.origin.z;
					if (x < 0.0f || z < 0.0f || x > grid.width * grid.cellSize || z > grid.depth * grid.cellSize) {
						return;
					}
					water.simulation->AddDrop(x, z, std::max(0.8f, 4.0f * grid.cellSize), 0.2f);
					splashed = true;
				});
				return splashed;
			}

			void MainRayTracingScene::UpdateWater(float dt) {
				frameTime = dt;
				auto& registry = graph.GetRegistry();
				std::uniform_real_distribution<float> unit(0.0f, 1.0f);
				bool moved = false;
				registry.Each<Fox::Scene::WaterComponent>([&](Entity entity, Fox::Scene::WaterComponent& water) {
					// Turned on or off (itself or what it is under): placed anew
					const bool wanted = water.enabled && graph.IsActiveInHierarchy(entity);
					if (wanted != water.placed) {
						if (water.placed) {
							SetObjectVisible(GetSurfaceObject(water.surface), false);
							if (water.hasSpray) {
								SetObjectVisible(GetSurfaceObject(water.spraySurface), false);
							}
							water.simulation = nullptr;
							water.placed = false;
						}
						structureChanged = true;
						return;
					}
					if (!water.placed || !water.simulation) {
						return;
					}
					if (registry.Get<Fox::Scene::WorldTransformComponent>(entity).matrix != water.placedMatrix) {
						moved = true;
					}

					if (water.pace == Fox::Scene::WaterComponent::Pace::Paused) {
						return; // Drops would pile up, and all fall when it is next seen
					}

					// Rain, and the gusts of the wind (cat's paws): little dips that the water spreads as waves. Their
					// number follows a Poisson process over the water's area.
					const auto& grid = water.simulation->GetGrid();
					const float area = grid.width * grid.cellSize * grid.depth * grid.cellSize;
					auto scatter = [&](float rate, float radius, float amount) {
						float expected = rate * area * dt;
						while (expected > 0.0f) {
							if (unit(waterRandom) < std::min(expected, 1.0f)) {
								water.simulation->AddDrop(unit(waterRandom) * grid.width * grid.cellSize, unit(waterRandom) * grid.depth * grid.cellSize,
									radius * (0.6f + 0.8f * unit(waterRandom)), amount * (0.5f + unit(waterRandom)));
							}
							expected -= 1.0f;
						}
					};
					scatter(water.rain + 2.0f * rainNow, water.dropSize, water.dropStrength); // Its own rain, and the scene's
					// Wind ruffles the water in proportion to the square of its speed (its pressure on the surface)
					const float wind = water.windSpeed;
					scatter(0.004f * wind * wind * water.gust, std::max(1.5f, 6.0f * grid.cellSize), 0.0004f * wind * wind);
				});

				// Moved water is placed anew once it has stayed put for a moment (not on every step of a drag)
				if (moved) {
					waterMovedFor = 0.0f;
				}
				else if (waterMovedFor >= 0.0f) {
					waterMovedFor += dt;
					if (waterMovedFor > 0.3f) {
						waterMovedFor = -1.0f;
						structureChanged = true;
					}
				}
			}

			Fox::Scene::WaterComponent::Pace MainRayTracingScene::WaterPace(Fox::Scene::WaterComponent& water) const {
				using Pace = Fox::Scene::WaterComponent::Pace;
				constexpr float NEAR_DISTANCE = 12.0f;  // Metres: near enough for mirrors, windows and its own spray to show it
				constexpr float PAUSE_DISTANCE = 60.0f; // Beyond this not even a reflection shows that it stands still
				const auto& simulation = *water.simulation;
				// Just placed, it settles (a river gets going) before anyone comes to see it
				if (water.alwaysUpdate || water.floatingFor > 0.0f || simulation.SimulatedTime() < (water.current ? 30.0f : 10.0f)) {
					return Pace::Full;
				}
				if (IsObjectCulled(GetSurfaceObject(water.surface))) {
					return Pace::Paused; // The culling grid took it out: no ray meets it
				}

				// The view's sides, a little wider than it is (a fast turn, a sway of the camera)
				const glm::vec3 forward = viewCamera.forward;
				const glm::vec3 right = glm::normalize(glm::cross(forward, viewCamera.up));
				const glm::vec3 up = glm::cross(right, forward);
				const float tanY = 1.15f * std::tan(viewCamera.fovY * 0.5f), tanX = tanY * viewCamera.aspect;
				const glm::vec3 sides[5] = { forward, glm::normalize(forward * tanX + right), glm::normalize(forward * tanX - right),
					glm::normalize(forward * tanY + up), glm::normalize(forward * tanY - up) };
				float nearest = std::numeric_limits<float>::max();
				for (const auto& part : simulation.WetParts()) {
					const glm::vec3 centre = (part.low + part.high) * 0.5f - viewCamera.position, half = (part.high - part.low) * 0.5f;
					bool seen = true;
					for (const glm::vec3& side : sides) {
						if (glm::dot(side, centre) + glm::dot(glm::abs(side), half) < -1.0f) {
							seen = false;
							break;
						}
					}
					if (seen) {
						return Pace::Full;
					}
					nearest = std::min(nearest, glm::length(glm::max(glm::abs(centre) - half, glm::vec3(0.0f))));
				}
				return nearest < NEAR_DISTANCE ? Pace::Full : nearest < PAUSE_DISTANCE ? Pace::Slow : Pace::Paused;
			}

			void MainRayTracingScene::RecordSimulations(VkCommandBuffer cmd, uint32_t frameSlot) {
				graph.GetRegistry().Each<Fox::Scene::WaterComponent>([&](Entity, Fox::Scene::WaterComponent& water) {
					if (!water.placed || !water.simulation) {
						return;
					}
					// Out of sight it is left as it is, or updated in every fourth frame: its surface keeps its structure
					using Pace = Fox::Scene::WaterComponent::Pace;
					water.floatingFor = water.simulation->TakeFloating() ? 0.5f : std::max(water.floatingFor - frameTime, 0.0f);
					const Pace pace = WaterPace(water);
					if (pace != water.pace) {
						static const bool debug = SDL_getenv("FOX_WATER_DEBUG") != nullptr;
						if (debug) {
							std::cout << "Water " << water.surface << ": " << (pace == Pace::Full ? "every frame" : pace == Pace::Slow ? "every fourth frame" : "paused") << std::endl;
						}
						water.pace = pace;
					}
					if (pace == Pace::Paused) {
						water.skippedTime = 0.0f;
						return;
					}
					water.skippedTime += frameTime;
					if (pace == Pace::Slow && ++water.skippedFrames < 4) {
						return;
					}
					const float step = water.skippedTime; // (At most a twentieth of a second is simulated: slower, where no one looks)
					water.skippedFrames = 0;
					water.skippedTime = 0.0f;

					// Wind stress over the water's density: (air density / water density) * drag coefficient * speed^2
					const float stress = (1.2f / 1000.0f) * 1.3e-3f * water.windSpeed * water.windSpeed;
					const float angle = glm::radians(water.windDirection);
					Fox::Scene::WaterSimulation::Parameters parameters;
					parameters.viscosity = water.viscosity;
					parameters.friction = water.friction;
					parameters.wind = glm::vec2(std::cos(angle), std::sin(angle)) * stress;
					parameters.gust = water.gust;
					parameters.windSpeed = water.windSpeed;
					parameters.windAngle = angle;
					parameters.waves = water.waves;
					parameters.foamAmount = water.foam;
					parameters.foamLifetime = water.foamLifetime;
					parameters.sprayAmount = water.spray;
					parameters.dropletSize = water.dropletSize;
					if (water.current) {
						// The ends from the water's centre; the simulation's x, z are from its corner
						const glm::vec3 center(water.placedMatrix[3]);
						const glm::vec3 corner = water.simulation->GetGrid().origin;
						parameters.inflow = glm::vec2(center.x + water.inflow.x - corner.x, center.z + water.inflow.y - corner.z);
						parameters.outflow = glm::vec2(center.x + water.outflow.x - corner.x, center.z + water.outflow.y - corner.z);
						parameters.inflowLevel = center.y + water.inflowRise;
						parameters.outflowLevel = center.y - water.outflowDrop;
						parameters.flowRadius = std::max(water.flowRadius, water.simulation->GetGrid().cellSize);
					}
					water.simulation->Record(cmd, step, parameters, frameSlot);
					MarkSurfaceDeformed(water.surface);
					if (water.hasSpray) {
						// Droplets fly far: built anew every frame while any fly. The count read back is a few frames old,
						// so it keeps building a few frames after it reads none (the last droplets' landing is written)
						const uint32_t flying = water.simulation->FlyingDroplets();
						water.sprayQuietFrames = flying == 0 ? water.sprayQuietFrames + 1 : 0;
						if (water.sprayQuietFrames <= 6) {
							MarkSurfaceDeformed(water.spraySurface, true);
						}
					}
				});
			}

			// --- Physics ---

			namespace {
				// Position, rotation and scale of a world matrix (no shear)
				void DecomposeWorld(const glm::mat4& m, glm::vec3& position, glm::quat& rotation, glm::vec3& scale) {
					position = glm::vec3(m[3]);
					scale = glm::vec3(glm::length(glm::vec3(m[0])), glm::length(glm::vec3(m[1])), glm::length(glm::vec3(m[2])));
					const glm::mat3 r(glm::vec3(m[0]) / std::max(scale.x, 1e-8f), glm::vec3(m[1]) / std::max(scale.y, 1e-8f),
						glm::vec3(m[2]) / std::max(scale.z, 1e-8f));
					rotation = glm::normalize(glm::quat_cast(r));
				}

				bool SameMatrix(const glm::mat4& a, const glm::mat4& b) {
					for (int c = 0; c < 4; c++) {
						if (glm::any(glm::greaterThan(glm::abs(a[c] - b[c]), glm::vec4(1e-4f)))) {
							return false;
						}
					}
					return true;
				}
			}

			bool MainRayTracingScene::DescribeBody(Entity entity, const Fox::Scene::PhysicsComponent& component, Fox::Scene::PhysicsWorld::BodyDesc& desc) {
				using PhysicsComponent = Fox::Scene::PhysicsComponent;
				using World = Fox::Scene::PhysicsWorld;
				glm::vec3 scale;
				DecomposeWorld(graph.GetWorldMatrix(entity), desc.position, desc.rotation, scale);
				const float widest = std::max({ scale.x, scale.y, scale.z });

				desc.motion = component.motion == PhysicsComponent::Motion::Static ? World::Motion::Static
					: component.motion == PhysicsComponent::Motion::Kinematic ? World::Motion::Kinematic : World::Motion::Dynamic;
				desc.mass = component.mass;
				desc.density = std::max(component.density, 1.0f);
				desc.friction = component.friction;
				desc.restitution = component.restitution;
				desc.linearDamping = component.linearDamping;
				desc.angularDamping = component.angularDamping;
				desc.continuous = component.continuous;
				desc.layer = std::clamp(component.layer, 0, World::LAYER_COUNT - 1);
				desc.trigger = component.trigger;
				desc.user = (static_cast<uint64_t>(entity.generation) << 32) | entity.index;
				desc.center = component.center * scale;
				desc.halfExtents = component.halfExtents * scale;
				desc.radius = component.radius * widest;
				desc.halfHeight = component.halfHeight * scale.y;

				// What the entity shows decides the automatic shape
				const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity);
				PhysicsComponent::Shape shape = component.shape;
				if (shape == PhysicsComponent::Shape::Auto) {
					if (mesh && mesh->type == MeshComponent::Type::Sphere) {
						shape = PhysicsComponent::Shape::Sphere;
						desc.radius = mesh->radius * widest;
						desc.center = glm::vec3(0.0f);
					}
					else if (mesh && (mesh->type == MeshComponent::Type::Cube || mesh->type == MeshComponent::Type::Plane)) {
						// Its box (a plane: a thin one, its top the plane)
						shape = PhysicsComponent::Shape::Box;
						const bool plane = mesh->type == MeshComponent::Type::Plane;
						desc.halfExtents = glm::max(Fox::Scene::ShapeHalfExtents(*mesh), glm::vec3(0.0f, plane ? 0.02f : 0.0f, 0.0f)) * scale;
						desc.center = glm::vec3(0.0f, plane ? -0.02f * scale.y : 0.0f, 0.0f);
					}
					else if (mesh && (mesh->type == MeshComponent::Type::Cylinder || mesh->type == MeshComponent::Type::Cone)) {
						shape = PhysicsComponent::Shape::ConvexHull; // Its own points
						desc.center = glm::vec3(0.0f);
					}
					else if (mesh && mesh->type == MeshComponent::Type::Model) {
						shape = component.motion == PhysicsComponent::Motion::Static ? PhysicsComponent::Shape::Mesh : PhysicsComponent::Shape::ConvexHull;
					}
					else if (mesh && mesh->type == MeshComponent::Type::Tree && mesh->tree) {
						// The trunk: a capsule as thick as its middle, standing on the entity's origin
						const auto& trunk = mesh->tree->shape;
						const float horizontal = std::max(scale.x, scale.z);
						shape = PhysicsComponent::Shape::Capsule;
						desc.radius = std::max(0.02f, trunk.MeanTrunkRadius() * horizontal);
						const float height = trunk.trunkLength * scale.y;
						desc.halfHeight = std::max(0.01f, 0.5f * height - desc.radius);
						desc.center = glm::vec3(0.0f, 0.5f * height, 0.0f);
					}
					else {
						shape = PhysicsComponent::Shape::Box;
					}
				}

				switch (shape) {
				case PhysicsComponent::Shape::Sphere: desc.shape = World::ShapeType::Sphere; break;
				case PhysicsComponent::Shape::Capsule: desc.shape = World::ShapeType::Capsule; break;
				case PhysicsComponent::Shape::ConvexHull:
				case PhysicsComponent::Shape::Mesh: {
					if (mesh && mesh->IsShape() && mesh->type != MeshComponent::Type::Sphere) {
						// A shape's own corners (24 around: a hull needs no more)
						std::vector<Fox::Graphics::Vulkan::Vertex> shapeVertices;
						std::vector<uint32_t> shapeIndices;
						Fox::Scene::BuildShape(*mesh, 24, shapeVertices, shapeIndices);
						const bool triangles = shape == PhysicsComponent::Shape::Mesh;
						desc.shape = triangles ? World::ShapeType::Mesh : World::ShapeType::ConvexHull;
						for (const auto& v : shapeVertices) {
							desc.points.push_back(glm::vec3(v.position[0], v.position[1], v.position[2]) * scale);
						}
						if (triangles) {
							desc.indices = shapeIndices;
						}
						char key[160];
						std::snprintf(key, sizeof(key), "shape|%d|%d|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f|%.4f", static_cast<int>(mesh->type), triangles ? 1 : 0,
							mesh->size.x, mesh->size.y, mesh->size.z, mesh->radius, mesh->height, scale.x, scale.y, scale.z);
						desc.cacheKey = key;
						break;
					}
					if (!mesh || mesh->type != MeshComponent::Type::Model || mesh->file.empty()) {
						desc.shape = World::ShapeType::Box; // Nothing to take the points from
						break;
					}
					// From the model without displacement (its relief is far finer than collisions need), its parts where
					// its glTF nodes put them, as it is rendered
					const ModelShape* model = ModelShapeOf(mesh->file);
					if (!model) {
						std::cout << "Physics: " << mesh->file << " could not be loaded, using a box\n";
						desc.shape = World::ShapeType::Box;
						break;
					}
					const bool triangles = shape == PhysicsComponent::Shape::Mesh;
					desc.shape = triangles ? World::ShapeType::Mesh : World::ShapeType::ConvexHull;
					desc.points.reserve(model->positions.size());
					for (const glm::vec3& p : model->positions) {
						desc.points.push_back(p * scale);
					}
					if (triangles) {
						desc.indices = model->indices;
					}
					char key[96];
					std::snprintf(key, sizeof(key), "|%d|%.4f|%.4f|%.4f", triangles ? 1 : 0, scale.x, scale.y, scale.z);
					desc.cacheKey = mesh->file + key;
					break;
				}
				default: desc.shape = World::ShapeType::Box; break;
				}
				return true;
			}

			bool MainRayTracingScene::AddPlayingBody(Entity entity, Fox::Scene::PhysicsComponent& component) {
				Fox::Scene::PhysicsWorld::BodyDesc desc;
				DescribeBody(entity, component, desc);
				// An agent walks: its body follows it and pushes, as a kinematic one
				const auto* agent = graph.GetRegistry().TryGet<Fox::Scene::NavAgentComponent>(entity);
				const bool walks = agent && agent->enabled;
				if (walks && desc.motion == Fox::Scene::PhysicsWorld::Motion::Dynamic) {
					desc.motion = Fox::Scene::PhysicsWorld::Motion::Kinematic;
				}
				std::string bodyError;
				const uint32_t body = physics->AddBody(desc, bodyError);
				if (body == Fox::Scene::PhysicsWorld::INVALID_BODY) {
					std::cout << "Physics: no body for " << graph.GetName(entity) << " (" << bodyError << ")\n";
					failedBodies.insert(entity);
					return false;
				}
				component.body = body;
				PlayingBody playing;
				playing.entity = entity;
				playing.body = body;
				playing.motion = walks && component.motion == Fox::Scene::PhysicsComponent::Motion::Dynamic
					? Fox::Scene::PhysicsComponent::Motion::Kinematic : component.motion;
				glm::vec3 position;
				glm::quat rotation;
				DecomposeWorld(graph.GetWorldMatrix(entity), position, rotation, playing.scale);
				playing.written = graph.GetWorldMatrix(entity);
				const auto info = physics->GetBodyInfo(body);
				playing.extent = std::max(info.extent, 0.05f);
				playing.floats = component.floats && !component.trigger && component.motion == Fox::Scene::PhysicsComponent::Motion::Dynamic;
				playing.waterDrag = component.waterDrag;
				playing.buoyancy = info.mass > 0.0f && info.volume > 0.0f ? 1000.0f / (info.mass / info.volume) : 1.0f;
				playingBodies.push_back(playing);
				return true;
			}

			bool MainRayTracingScene::StartPhysics(std::string& error) {
				if (physicsPlaying) {
					return true;
				}
				if (!physics) {
					physics = std::make_unique<Fox::Scene::PhysicsWorld>();
				}
				physics->Reset();
				playingBodies.clear();
				destructibles.clear();
				destructionBodies.clear();
				breakEvents.clear();
				playSnapshot.clear();
				graph.ApplyEditorHiding(false); // The game has everything in it
				graph.UpdateTransforms();

				// The ground: the terrain as a height field, or the ground plane
				if (environment.terrain && terrainPlaced && terrain.IsCreated()) {
					const uint32_t samples = 512; // A multiple of the block size; resampled from the terrain's heights
					const float size = terrain.settings.size;
					const float spacing = size / static_cast<float>(samples - 1);
					const glm::vec2 corner(terrain.settings.position.x - 0.5f * size, terrain.settings.position.z - 0.5f * size);
					std::vector<float> heights(static_cast<size_t>(samples) * samples);
					for (uint32_t z = 0; z < samples; z++) {
						for (uint32_t x = 0; x < samples; x++) {
							float y = environment.groundHeight;
							terrain.HeightAt(corner.x + x * spacing, corner.y + z * spacing, y);
							heights[static_cast<size_t>(z) * samples + x] = y;
						}
					}
					physics->AddHeightField(heights, samples, corner, spacing);
				}
				else if (environment.ground) {
					physics->AddGroundPlane(environment.groundHeight);
				}

				// Every entity's transform, to put back when it stops
				for (Entity entity : graph.DepthFirst()) {
					if (graph.HasTransform(entity)) {
						playSnapshot.emplace_back(entity, graph.GetLocalTransform(entity));
					}
				}

				// The bodies
				size_t failed = 0;
				failedBodies.clear();
				graph.GetRegistry().Each<Fox::Scene::PhysicsComponent>([&](Entity entity, Fox::Scene::PhysicsComponent& component) {
					component.body = Fox::Scene::PhysicsWorld::INVALID_BODY;
					if (component.enabled && graph.IsActiveInHierarchy(entity) && !Breaks(entity) && !AddPlayingBody(entity, component)) {
						failed++;
					}
				});
				// Destructibles: whole, each one body until something breaks it
				UpdateDestructionMembers();
				physics->Optimize();
				physicsPlaying = true;
				StartNavigation();
				physics->TakeContactEvents(); // Nothing touched yet
				// Growing trees start from a sprout
				graph.GetRegistry().Each<MeshComponent>([](Entity, MeshComponent& mesh) {
					if (mesh.type == MeshComponent::Type::Tree && mesh.tree && mesh.tree->growth.enabled) {
						mesh.tree->growthTime = 0.0f;
						mesh.tree->growthPaused = false;
					}
				});
				std::cout << "Physics: playing, " << playingBodies.size() << " bodies" << (failed ? " (some failed, see above)" : "") << "\n";
				size_t agents = 0;
				graph.GetRegistry().Each<Fox::Scene::NavAgentComponent>([&](Entity, Fox::Scene::NavAgentComponent& agent) {
					agents += agent.enabled ? 1 : 0;
				});
				(void)agents;
				(void)error;
				return true;
			}

			void MainRayTracingScene::StopPhysics() {
				if (!physicsPlaying) {
					return;
				}
				physicsPlaying = false;
				graph.ApplyEditorHiding(true);
				for (const auto& [entity, transform] : playSnapshot) {
					if (graph.IsValid(entity) && graph.HasTransform(entity)) {
						graph.SetLocalTransform(entity, transform);
					}
				}
				graph.GetRegistry().Each<Fox::Scene::PhysicsComponent>([](Entity, Fox::Scene::PhysicsComponent& component) {
					component.body = Fox::Scene::PhysicsWorld::INVALID_BODY;
				});
				playSnapshot.clear();
				playingBodies.clear();
				StopDestruction();
				if (physics) {
					physics->Reset();
				}
				graph.UpdateTransforms();
				InvalidatePaths(); // Planned again from where they are back at
				std::cout << "Physics: stopped (everything is back where it was)\n";
			}

			void MainRayTracingScene::UpdatePhysics(float dt) {
				if (!physics) {
					return;
				}
				using Motion = Fox::Scene::PhysicsComponent::Motion;

				// Entities that got a body while it plays (created by hand or by the game, or switched on) join in
				bool added = false;
				graph.GetRegistry().Each<Fox::Scene::PhysicsComponent>([&](Entity entity, Fox::Scene::PhysicsComponent& component) {
					if (component.body == Fox::Scene::PhysicsWorld::INVALID_BODY && component.enabled && graph.IsActiveInHierarchy(entity)
						&& !failedBodies.count(entity) && !Breaks(entity)) {
						added |= AddPlayingBody(entity, component);
					}
				});
				const size_t destructionBodiesBefore = destructionBodies.size();
				UpdateDestructionMembers();
				added |= destructionBodies.size() > destructionBodiesBefore;
				if (added) {
					physics->Optimize();
				}

				// Entities gone or switched off leave; dynamic ones moved by hand (the gizmo) go where they were put,
				// thrown with the speed they were moved at
				for (size_t i = 0; i < playingBodies.size();) {
					PlayingBody& playing = playingBodies[i];
					const auto* component = graph.IsValid(playing.entity) ? graph.GetRegistry().TryGet<Fox::Scene::PhysicsComponent>(playing.entity) : nullptr;
					if (!component || !component->enabled || component->body != playing.body || !graph.IsActiveInHierarchy(playing.entity)) {
						physics->RemoveBody(playing.body);
						playingBodies.erase(playingBodies.begin() + i);
						continue;
					}
					const glm::mat4 world = graph.GetWorldMatrix(playing.entity);
					if (playing.motion == Motion::Dynamic && !SameMatrix(world, playing.written)) {
						glm::vec3 position, scale;
						glm::quat rotation;
						DecomposeWorld(world, position, rotation, scale);
						const glm::vec3 moved = (position - glm::vec3(playing.written[3])) / std::max(dt, 1e-3f);
						physics->SetTransform(playing.body, position, rotation);
						physics->SetVelocity(playing.body, glm::clamp(moved, glm::vec3(-20.0f), glm::vec3(20.0f)), glm::vec3(0.0f));
						playing.written = world;
						playing.hasStates = false; // Drawn where it was put, not on the way there
					}
					i++;
				}

				// The water bodies to float in
				std::vector<Fox::Scene::WaterSimulation*> waters;
				graph.GetRegistry().Each<Fox::Scene::WaterComponent>([&](Entity, Fox::Scene::WaterComponent& water) {
					if (water.placed && water.simulation) {
						waters.push_back(water.simulation.get());
					}
				});
				auto sampleWater = [&](const glm::vec3& at, glm::vec3& point, glm::vec3& normal, glm::vec3& flow, Fox::Scene::WaterSimulation*& in) {
					for (auto* water : waters) {
						float height;
						glm::vec2 velocity;
						if (water->SampleSurface(at.x, at.z, height, normal, velocity)) {
							point = glm::vec3(at.x, height, at.z);
							flow = glm::vec3(velocity.x, 0.0f, velocity.y);
							in = water;
							return true;
						}
					}
					return false;
				};

				// The collision matrix as it is now (it can be edited while playing)
				{
					uint32_t masks[Fox::Scene::PhysicsWorld::LAYER_COUNT];
					for (int i = 0; i < Fox::Scene::PhysicsWorld::LAYER_COUNT; i++) {
						masks[i] = environment.layers.collides[i];
					}
					physics->SetLayerMatrix(masks);
				}

				physics->Step(dt, [&](float step) {
					DestructionBeforeStep();
					for (PlayingBody& playing : playingBodies) {
						if (playing.motion == Motion::Dynamic) {
							// The state this step starts from: the earlier of the two drawn between
							physics->GetTransform(playing.body, playing.previousPosition, playing.previousRotation);
						}
						if (playing.motion == Motion::Kinematic) {
							// It follows its entity (the gizmo, or its parent moving it)
							glm::vec3 position, scale;
							glm::quat rotation;
							DecomposeWorld(graph.GetWorldMatrix(playing.entity), position, rotation, scale);
							physics->MoveKinematic(playing.body, position, rotation, step);
						}
						else if (playing.motion == Motion::Dynamic && playing.floats && !waters.empty()) {
							glm::vec3 position, point, normal, flow;
							glm::quat rotation;
							Fox::Scene::WaterSimulation* water = nullptr;
							physics->GetTransform(playing.body, position, rotation);
							if (sampleWater(position, point, normal, flow, water)) {
								water->NoteFloating();
								physics->ApplyBuoyancy(playing.body, point, normal, playing.buoyancy, playing.waterDrag, 0.4f * playing.waterDrag, flow, step);
							}
						}
					}
				});

				// Where the dynamic bodies are now, drawn between their last two steps' states by how far time is into the
				// next step; splashes where they hit the water, a wake where they move through it
				const float between = physics->Interpolation();
				for (PlayingBody& playing : playingBodies) {
					if (playing.motion != Motion::Dynamic) {
						continue;
					}
					glm::vec3 position;
					glm::quat rotation;
					physics->GetTransform(playing.body, position, rotation);
					if (!playing.hasStates) {
						playing.previousPosition = position; // New, or put somewhere by hand: no motion to draw yet
						playing.previousRotation = rotation;
						playing.hasStates = true;
					}
					playing.currentPosition = position;
					playing.currentRotation = rotation;
					Fox::Scene::Transform world;
					world.position = glm::mix(playing.previousPosition, playing.currentPosition, between);
					world.rotation = glm::slerp(playing.previousRotation, playing.currentRotation, between);
					world.scale = playing.scale;
					graph.SetWorldTransform(playing.entity, world);
					playing.written = world.Matrix();

					if (waters.empty()) {
						continue;
					}
					glm::vec3 point, normal, flow;
					Fox::Scene::WaterSimulation* water = nullptr;
					const bool over = sampleWater(position, point, normal, flow, water);
					const float submerged = over ? physics->SubmergedFraction(playing.body, point, normal) : 0.0f;
					const bool inWater = submerged > 0.0f;
					if (inWater) {
						water->NoteFloating();
						const glm::vec3 velocity = physics->GetLinearVelocity(playing.body);
						const auto& grid = water->GetGrid();
						const float x = position.x - grid.origin.x, z = position.z - grid.origin.z;
						const float radius = std::max(playing.extent * 1.5f, 2.0f * grid.cellSize);
						if (!playing.inWater && velocity.y < -1.0f) {
							// Hitting the water: a dip as deep as it is hard, and the foam and spray that come with it
							water->AddDrop(x, z, radius, std::min(0.5f, 0.04f * -velocity.y * (0.5f + playing.extent)));
						}
						const glm::vec2 through(velocity.x - flow.x, velocity.z - flow.z);
						const float speed = glm::length(through);
						playing.wakeTimer += dt;
						if (submerged < 0.95f && speed > 0.8f && playing.wakeTimer > 0.12f) {
							water->AddDrop(x, z, radius, std::min(0.15f, 0.012f * speed * (0.5f + playing.extent)));
							playing.wakeTimer = 0.0f;
						}
					}
					playing.inWater = inWater;
				}

				// Destructibles: where their clusters are, debris fading
				UpdateDestruction(dt);

				// Last: hits strain destructibles; scripts hear what touched and parted, and what broke (they may destroy
				// or add things: bodies follow next frame)
				const std::vector<Fox::Scene::PhysicsWorld::ContactEvent> contacts = physics->TakeContactEvents();
				DestructionContacts(contacts);
				DispatchContacts(contacts);
				DispatchBreaks();
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddPhysicsBall(const glm::vec3& position) {
				SurfaceMaterial material{ glm::vec3(0.75f, 0.12f, 0.08f), 0.35f };
				const Entity entity = AddSphereObject(position, 0.4f, material);
				graph.SetName(entity, "Ball");
				auto& body = graph.GetRegistry().Add<Fox::Scene::PhysicsComponent>(entity);
				body.restitution = 0.5f;
				body.density = 300.0f;
				return entity;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddPhysicsCrate(const glm::vec3& position) {
				const Entity entity = AddModel("Models/box.glb", false, position);
				graph.SetName(entity, "Box");
				// Scaled to a metre across, whatever size the model is
				if (const ModelShape* model = ModelShapeOf("Models/box.glb")) {
					const glm::vec3 extent = model->high - model->low;
					const float size = std::max({ extent.x, extent.y, extent.z });
					if (size > 1e-4f) {
						Fox::Scene::Transform transform = graph.GetLocalTransform(entity);
						transform.scale = glm::vec3(1.0f / size);
						graph.SetLocalTransform(entity, transform);
					}
				}
				auto& body = graph.GetRegistry().Add<Fox::Scene::PhysicsComponent>(entity);
				body.density = 600.0f; // Wood
				return entity;
			}

			size_t MainRayTracingScene::CountUsers(const Tree* tree) const {
				size_t count = 0;
				graph.GetRegistry().Each<MeshComponent>([&](Entity, const MeshComponent& mesh) {
					count += mesh.type == MeshComponent::Type::Tree && mesh.tree.get() == tree ? 1 : 0;
				});
				return count;
			}
		}
	}
}
