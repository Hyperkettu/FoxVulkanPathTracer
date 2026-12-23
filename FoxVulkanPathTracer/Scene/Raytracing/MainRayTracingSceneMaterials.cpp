#include "FoxRenderer.h"

// Node materials on the scene's entities: Material components (Scene/ECS/Components.h) give a model's material slots
// (or a sphere's one) materials from material files (Scene/Materials). They are applied as the scene is built, and
// afterwards edits to the material graphs, their global parameters and the components' parameters are written into
// the material buffer as they happen; only a change the acceleration structures depend on (opaque / glass, alpha
// testing, emission, which files) rebuilds.

#include <cstring>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			using Fox::Scene::MeshComponent;
			using Fox::Graphics::Vulkan::Material;

			namespace {
				bool Emits(const Material& m) {
					return m.emissive[0] > 0.0f || m.emissive[1] > 0.0f || m.emissive[2] > 0.0f;
				}

				// What the acceleration structures and lights were built from: emissive triangles are lights, so starting or
				// stopping to glow makes them again. A glow only brighter or dimmer (a script animating it) is not: the lights
				// take the new colour where they are (RayTracingScene::SetMaterialLights)
				// (glowReserved: its triangles have lights even while it is dark, so it starts and stops glowing freely.)
				bool SameStructure(const Material& a, const Material& b, bool glowReserved) {
					if (glowReserved && Emits(a) != Emits(b)) {
						return a.IsSolidGlass() == b.IsSolidGlass() && a.IsThinGlass() == b.IsThinGlass() && a.IsAlphaTested() == b.IsAlphaTested();
					}
					const bool sameGlow = !Emits(a) && !Emits(b) ? true : a.emissiveTexture == b.emissiveTexture;
					return a.IsSolidGlass() == b.IsSolidGlass() && a.IsThinGlass() == b.IsThinGlass()
						&& a.IsAlphaTested() == b.IsAlphaTested() && Emits(a) == Emits(b) && sameGlow;
				}

				void MakeOpaque(Material& m) {
					if (m.IsSolidGlass() || m.IsThinGlass()) {
						m.transmission = 0.0f; // Skinned meshes are opaque (see PlaceRigged)
					}
				}
			}

			std::string MainRayTracingScene::MaterialKey(const Fox::Scene::MaterialComponent& component) {
				std::string key = component.enabled ? "1" : "0";
				key += component.material;
				for (const std::string& slot : component.slots) {
					key += "\n" + slot;
				}
				// Parameters of its own give the entity materials of its own (another variant of the geometry)
				key += component.parameters.empty() ? "\nshared" : "\nown";
				return key;
			}

			bool MainRayTracingScene::GlowMayChange(const Fox::Scene::MaterialComponent& component) {
				if (!component.enabled) {
					return false;
				}
				for (size_t i = 0; i < std::max<size_t>(component.slots.size(), 1); i++) {
					const std::string& file = component.For(i);
					const Fox::Scene::Materials::MaterialGraph* graphOf = file.empty() ? nullptr : materialLibrary->Graph(file);
					if (graphOf && graphOf->GlowHasParameters()) {
						return true;
					}
				}
				return false;
			}

			std::string MainRayTracingScene::MaterialOwner(Entity entity) {
				return "entity " + std::to_string(entity.index) + "." + std::to_string(entity.generation);
			}

			bool MainRayTracingScene::NodeMaterials(Entity entity, Fox::Scene::MaterialComponent& component,
				std::vector<Material>& materials, uint64_t* variant, bool rigged) {
				component.problem.clear();
				if (variant) *variant = 0;
				if (!component.enabled) {
					return false;
				}
				const std::string owner = component.parameters.empty() ? std::string() : MaterialOwner(entity);

				uint64_t hash = 1469598103934665603ull; // FNV-1a over the files and the owner
				auto mix = [&hash](const std::string& text) {
					for (unsigned char c : text) { hash ^= c; hash *= 1099511628211ull; }
					hash ^= 0xffu; hash *= 1099511628211ull;
				};
				bool any = false;
				for (size_t i = 0; i < materials.size(); i++) {
					const std::string& file = component.For(i);
					mix(file);
					if (file.empty()) {
						continue;
					}
					const auto& resolved = materialLibrary->Resolve(file, component.parameters, owner);
					if (!resolved.ok) {
						if (component.problem.find(file) == std::string::npos) {
							component.problem += std::string(component.problem.empty() ? "" : "; ") + file + ": " + resolved.problem;
						}
						continue;
					}
					Material m = resolved.material;
					m.lightIndex = materials[i].lightIndex;
					if (rigged) MakeOpaque(m);
					materials[i] = m;
					any = true;
				}
				mix(owner);
				if (variant && any) {
					*variant = hash | 1u;
				}
				return any;
			}

			void MainRayTracingScene::AddMaterialUser(Entity entity, const std::vector<Material>& base, const std::vector<Material>& applied, bool rigged) {
				const Fox::Scene::MaterialComponent* component = graph.GetRegistry().TryGet<Fox::Scene::MaterialComponent>(entity);
				if (!component || GetObjectCount() == 0) {
					return;
				}
				MaterialUser user;
				user.entity = entity;
				user.object = GetObjectCount() - 1;
				user.rigged = rigged;
				user.key = MaterialKey(*component);
				user.base = base;
				user.applied = applied;
				if (rigged) {
					for (Material& m : user.applied) MakeOpaque(m);
				}
				user.libraryVersion = materialLibrary->GetVersion();
				user.parameters = component->parameters;
				materialUsers.push_back(std::move(user));
			}

			size_t MainRayTracingScene::GetMaterialSlotCount(Entity entity) {
				const MeshComponent* mesh = graph.IsValid(entity) ? graph.GetRegistry().TryGet<MeshComponent>(entity) : nullptr;
				if (!mesh) {
					return 0;
				}
				if (mesh->IsShape()) {
					return 1;
				}
				if (mesh->type != MeshComponent::Type::Model || mesh->file.empty()) {
					return 0;
				}
				try {
					return LoadModel(mesh->file, mesh->displacement, mesh->detail).GetMaterials().size();
				}
				catch (const std::exception&) {
					return 0;
				}
			}

			bool MainRayTracingScene::AssignMaterialFile(Entity entity, const std::string& file, int slot, std::string& error) {
				const size_t slots = GetMaterialSlotCount(entity);
				if (slots == 0) {
					error = graph.IsValid(entity) ? graph.GetName(entity) + " takes no materials (only models and spheres do)" : "No entity";
					return false;
				}
				if (slot >= static_cast<int>(slots)) {
					error = "The model has " + std::to_string(slots) + " material slots";
					return false;
				}
				if (!file.empty() && !materialLibrary->Graph(file, &error)) {
					return false;
				}
				auto& registry = graph.GetRegistry();
				Fox::Scene::MaterialComponent* component = registry.TryGet<Fox::Scene::MaterialComponent>(entity);
				if (!component) {
					component = &registry.Add<Fox::Scene::MaterialComponent>(entity, Fox::Scene::MaterialComponent{});
				}
				if (slot < 0) {
					component->material = file;
					component->slots.clear();
				}
				else {
					if (component->slots.size() <= static_cast<size_t>(slot)) {
						component->slots.resize(static_cast<size_t>(slot) + 1);
					}
					component->slots[static_cast<size_t>(slot)] = file;
					while (!component->slots.empty() && component->slots.back().empty()) {
						component->slots.pop_back();
					}
				}
				return true;
			}

			MainRayTracingScene::Entity MainRayTracingScene::FindMaterialTarget(Entity entity) {
				for (Entity e = entity; graph.IsValid(e); e = graph.GetParent(e)) {
					if (GetMaterialSlotCount(e) > 0) {
						return e;
					}
				}
				return {};
			}

			bool MainRayTracingScene::GetEntityBounds(Entity entity, glm::vec3& boundsMin, glm::vec3& boundsMax) const {
				if (!graph.IsValid(entity)) {
					return false;
				}
				boundsMin = glm::vec3(std::numeric_limits<float>::max());
				boundsMax = glm::vec3(-std::numeric_limits<float>::max());
				bool any = false;
				for (size_t object = 0; object < objectEntities.size(); object++) {
					const Entity owner = objectEntities[object];
					if (!graph.IsValid(owner) || (owner != entity && !graph.IsAncestorOf(entity, owner))) {
						continue;
					}
					glm::vec3 lo, hi;
					if (GetObjectWorldBounds(object, lo, hi)) {
						boundsMin = glm::min(boundsMin, lo);
						boundsMax = glm::max(boundsMax, hi);
						any = true;
					}
				}
				if (!any) {
					const glm::vec3 position(graph.GetWorldMatrix(entity)[3]);
					boundsMin = position - glm::vec3(0.5f);
					boundsMax = position + glm::vec3(0.5f);
				}
				return true;
			}

			void MainRayTracingScene::UpdateNodeMaterials() {
				if (structureChanged) {
					return;
				}
				auto& registry = graph.GetRegistry();

				// A component added to (or taken from) a placed model or sphere since the scene was built
				size_t users = 0;
				bool missing = false;
				registry.Each<Fox::Scene::MaterialComponent>([&](Entity entity, Fox::Scene::MaterialComponent&) {
					const MeshComponent* mesh = registry.TryGet<MeshComponent>(entity);
					if (!mesh || !mesh->placed || (mesh->type != MeshComponent::Type::Model && !mesh->IsShape())) {
						return;
					}
					users++;
					const bool known = std::any_of(materialUsers.begin(), materialUsers.end(),
						[entity](const MaterialUser& user) { return user.entity == entity; });
					missing = missing || !known;
				});
				if (missing || users != materialUsers.size()) {
					MarkStructureChanged();
					return;
				}

				const uint64_t version = materialLibrary->GetVersion();
				for (MaterialUser& user : materialUsers) {
					Fox::Scene::MaterialComponent* component = registry.TryGet<Fox::Scene::MaterialComponent>(user.entity);
					if (!component || MaterialKey(*component) != user.key) {
						MarkStructureChanged();
						return;
					}
					if (user.libraryVersion == version && user.parameters == component->parameters) {
						continue;
					}
					std::vector<Material> materials = user.base;
					NodeMaterials(user.entity, *component, materials, nullptr, user.rigged);
					user.libraryVersion = version;
					user.parameters = component->parameters;

					const uint32_t first = GetObjectFirstMaterial(user.object);
					for (size_t i = 0; i < materials.size() && i < user.applied.size(); i++) {
						// (Skinned meshes are never sampled as lights: nothing to make again for them)
						const bool glowReserved = user.rigged || HasMaterialLights(user.object, first + static_cast<uint32_t>(i));
						if (!SameStructure(materials[i], user.applied[i], glowReserved)) {
							MarkStructureChanged();
							return;
						}
					}
					for (size_t i = 0; i < materials.size() && i < user.applied.size(); i++) {
						if (std::memcmp(&materials[i], &user.applied[i], sizeof(Material)) == 0) {
							continue;
						}
						if (std::memcmp(materials[i].emissive, user.applied[i].emissive, sizeof(materials[i].emissive)) != 0) {
							SetMaterialLights(first + static_cast<uint32_t>(i),
								glm::vec3(materials[i].emissive[0], materials[i].emissive[1], materials[i].emissive[2]));
						}
						user.applied[i] = materials[i];
						Material m = materials[i];
						if (const Material* current = GetMaterial(first + static_cast<uint32_t>(i))) {
							m.lightIndex = current->lightIndex; // Given by the scene as it was built
						}
						SetMaterial(first + static_cast<uint32_t>(i), m);
					}
				}
			}
		}
	}
}
