#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Materials/MaterialLibrary.h"
#include "FoxVulkanPathTracer/Scene/TextureLibrary.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <sstream>

namespace Fox {

	namespace Scene {

		namespace Materials {

			const MaterialGraph* MaterialLibrary::Graph(const std::string& file, std::string* error) {
				if (auto it = entries.find(file); it != entries.end()) {
					return &it->second.graph;
				}
				if (auto it = failures.find(file); it != failures.end()) {
					if (error) *error = it->second;
					return nullptr;
				}
				std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(file)), std::ios::binary);
				std::string problem;
				Entry entry;
				if (!in) {
					problem = "cannot open " + file;
				}
				else {
					std::stringstream text;
					text << in.rdbuf();
					if (!entry.graph.FromJson(text.str(), problem)) {
						problem = file + ": " + problem;
					}
				}
				if (!problem.empty()) {
					failures[file] = problem;
					if (error) *error = problem;
					return nullptr;
				}
				entry.version = ++version;
				return &(entries[file] = std::move(entry)).graph;
			}

			void MaterialLibrary::SetGraph(const std::string& file, const MaterialGraph& graph, bool lookChanged) {
				const bool known = entries.count(file) > 0;
				Entry& entry = entries[file];
				entry.graph = graph;
				if (lookChanged || !known) {
					entry.version = ++version;
				}
				entry.unsaved = true;
				failures.erase(file);
			}

			bool MaterialLibrary::Save(const std::string& file, std::string& error) {
				auto it = entries.find(file);
				if (it == entries.end()) {
					error = "no material " + file;
					return false;
				}
				std::error_code ec;
				const std::filesystem::path path(file);
				if (path.has_parent_path()) {
					std::filesystem::create_directories(path.parent_path(), ec);
				}
				std::ofstream out(file, std::ios::binary | std::ios::trunc);
				if (!out) {
					error = "cannot write " + file;
					return false;
				}
				out << it->second.graph.ToJson();
				if (!out) {
					error = "cannot write " + file;
					return false;
				}
				it->second.unsaved = false;
				return true;
			}

			bool MaterialLibrary::Reload(const std::string& file, std::string& error) {
				std::map<std::string, glm::vec4> globals;
				if (auto it = entries.find(file); it != entries.end()) {
					globals = std::move(it->second.globals);
					entries.erase(it);
				}
				failures.erase(file);
				ClearImageCache();
				if (!Graph(file, &error)) {
					return false;
				}
				entries[file].globals = std::move(globals);
				return true;
			}

			bool MaterialLibrary::IsUnsaved(const std::string& file) const {
				auto it = entries.find(file);
				return it != entries.end() && it->second.unsaved;
			}

			void MaterialLibrary::SetGlobalParameter(const std::string& file, const std::string& name, const glm::vec4& value) {
				if (!Graph(file)) {
					return;
				}
				Entry& entry = entries[file];
				auto it = entry.globals.find(name);
				if (it != entry.globals.end() && it->second == value) {
					return;
				}
				entry.globals[name] = value;
				entry.version = ++version;
			}

			std::map<std::string, glm::vec4> MaterialLibrary::GlobalParameters(const std::string& file) const {
				auto it = entries.find(file);
				return it != entries.end() ? it->second.globals : std::map<std::string, glm::vec4>{};
			}

			int MaterialLibrary::TextureOf(const TextureSource& source, Slot& slot) {
				if (!source.file.empty()) {
					return textures.Texture(source.file, source.srgb);
				}
				if (!source.baked) {
					return -1;
				}
				const BakedImage& image = *source.baked;
				if (slot.texture >= 0 && slot.width == image.width && slot.height == image.height && slot.srgb == source.srgb) {
					updateTexture(slot.texture, image.width, image.height, image.rgba);
				}
				else if (replacing && slot.texture >= 0 && slot.srgb == source.srgb) {
					textures.ReplaceTexture(slot.texture, image.rgba, image.width, image.height, source.srgb);
					slot.width = image.width;
					slot.height = image.height;
				}
				else if (const auto spare = std::find_if(spares.begin(), spares.end(), [&](const Slot& s) {
					return s.width == image.width && s.height == image.height && s.srgb == source.srgb; }); spare != spares.end()) {
					if (slot.texture >= 0) std::swap(slot, *spare);
					else {
						slot = *spare;
						spares.erase(spare);
					}
					updateTexture(slot.texture, image.width, image.height, image.rgba);
				}
				else {
					// A new size (or the first bake): a texture of its own; the old one is for another to use (textures are never freed)
					if (slot.texture >= 0) spares.push_back(slot);
					slot.texture = textures.CreateTexture(image.rgba, image.width, image.height, source.srgb);
					slot.width = image.width;
					slot.height = image.height;
					slot.srgb = source.srgb;
				}
				Fox::Graphics::Managers::Vulkan::TextureManager::Get().SetBaked(static_cast<uint32_t>(slot.texture), static_cast<uint32_t>(image.fullSize));
				return slot.texture;
			}

			const MaterialLibrary::Resolved& MaterialLibrary::Resolve(const std::string& file, const std::map<std::string, glm::vec4>& parameters, const std::string& owner) {
				Compiled& state = compiled[file + "\n" + owner];
				std::string error;
				const MaterialGraph* graph = Graph(file, &error);
				if (!graph) {
					state.version = 0;
					state.resolved = Resolved{};
					state.resolved.problem = error;
					return state.resolved;
				}
				const Entry& entry = entries[file];
				std::map<std::string, glm::vec4> values = entry.globals;
				for (const auto& [name, value] : parameters) {
					values[name] = value;
				}
				if (state.version == entry.version && state.parameters == values) {
					return state.resolved;
				}

				CompiledMaterial result = Compile(*graph, values, maxBakedSize);
				state.file = file;
				state.owner = owner;
				Resolved resolved;
				resolved.ok = result.ok;
				resolved.messages = std::move(result.messages);
				resolved.baked = std::move(result.baked);
				resolved.milliseconds = result.milliseconds;
				if (!result.ok) {
					resolved.problem = resolved.messages.empty() ? "the material does not compile" : resolved.messages.front();
				}
				else {
					try {
						Fox::Graphics::Vulkan::Material& m = result.material;
						m.baseColorTexture = TextureOf(result.baseColor, state.slots[0]);
						const int packed = TextureOf(result.packed, state.slots[1]);
						m.metallicRoughnessTexture = packed;
						m.occlusionTexture = m.occlusionStrength > 0.0f ? packed : -1;
						m.normalTexture = TextureOf(result.normal, state.slots[2]);
						m.emissiveTexture = TextureOf(result.emissive, state.slots[3]);
						resolved.material = m;
					}
					catch (const std::exception& e) {
						resolved.ok = false;
						resolved.problem = e.what();
					}
				}
				state.version = entry.version;
				state.parameters = std::move(values);
				state.resolved = std::move(resolved);
				return state.resolved;
			}

			void MaterialLibrary::SetMaxBakedSize(int texels) {
				texels = std::clamp(texels, 64, 2048);
				if (texels == maxBakedSize) {
					return;
				}
				maxBakedSize = texels;
				replacing = true;
				for (auto& [key, state] : compiled) {
					const bool baked = std::any_of(std::begin(state.slots), std::end(state.slots), [](const Slot& slot) { return slot.texture >= 0; });
					if (baked && state.version != 0) {
						const std::map<std::string, glm::vec4> parameters = state.parameters;
						state.version = 0;
						Resolve(state.file, parameters, state.owner);
					}
				}
				replacing = false;
				for (const Slot& spare : spares) { // They would keep their size
					textures.ReplaceTexture(spare.texture, std::vector<uint8_t>(4 * 4 * 4, 255), 4, 4, spare.srgb);
					Fox::Graphics::Managers::Vulkan::TextureManager::Get().SetBaked(static_cast<uint32_t>(spare.texture), 4);
				}
				spares.clear();
			}

			void MaterialLibrary::ForgetOthers(const std::set<std::string>& used) {
				for (auto it = compiled.begin(); it != compiled.end();) {
					if (it->second.owner.empty() || used.count(it->first)) {
						++it;
						continue;
					}
					for (const Slot& slot : it->second.slots) {
						if (slot.texture >= 0) spares.push_back(slot);
					}
					it = compiled.erase(it);
				}
			}

			std::vector<std::string> MaterialLibrary::List() {
				std::vector<std::string> files;
				for (const std::string& file : Fox::Core::Project::ListFiles(FOLDER, true)) { // The project's and the engine's
					if (std::filesystem::path(file).extension() == EXTENSION) {
						files.push_back(file);
					}
				}
				std::sort(files.begin(), files.end());
				return files;
			}

			std::string MaterialLibrary::PathOf(const std::string& name) {
				if (name.empty() || name.find('/') != std::string::npos || name.find('\\') != std::string::npos) {
					std::string path = name;
					std::replace(path.begin(), path.end(), '\\', '/');
					return path;
				}
				const bool hasExtension = name.size() > 7 && name.compare(name.size() - 7, 7, EXTENSION) == 0;
				return std::string(FOLDER) + "/" + name + (hasExtension ? "" : EXTENSION);
			}
		}
	}
}
