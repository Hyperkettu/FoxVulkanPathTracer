#pragma once

// Node materials as assets: material files (Materials/*.foxmat, a MaterialGraph as JSON) loaded once, compiled into
// the path tracer's material and its textures, and cached. Who uses them (Material components, the editor, scripts,
// MCP) asks Resolve for a file with parameter values; it compiles again when the graph or the values changed and
// writes the new baked texels into the textures it made before (same size), so live edits make no new textures.

#include "FoxVulkanPathTracer/Scene/Materials/MaterialCompiler.h"

#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		class TextureLibrary;

		namespace Materials {

			class MaterialLibrary {
			public:
				static constexpr const char* FOLDER = "Materials";
				static constexpr const char* EXTENSION = ".foxmat";

				// updateTexture: writes texels into a texture made before (the scene's UpdateTextureRegion)
				using UpdateTexture = std::function<void(int texture, int width, int height, std::vector<uint8_t> rgba)>;
				MaterialLibrary(TextureLibrary& textures, UpdateTexture updateTexture)
					: textures(textures), updateTexture(std::move(updateTexture)) {}

				// The graph of a material file, read once (nullptr, with the reason, when it cannot be read)
				const MaterialGraph* Graph(const std::string& file, std::string* error = nullptr);
				// Replaces a material's graph in memory (the editor and MCP edit live; Save writes it). lookChanged false: only
				// where the nodes are changed (nothing compiles again)
				void SetGraph(const std::string& file, const MaterialGraph& graph, bool lookChanged = true);
				bool Save(const std::string& file, std::string& error);
				// Reads the file again (dropping unsaved changes)
				bool Reload(const std::string& file, std::string& error);
				bool IsUnsaved(const std::string& file) const;

				// Changes whenever any material's graph or global parameters change
				uint64_t GetVersion() const { return version; }

				// Parameter values for everything using a material (scripts: Material.SetGlobalScalar); per-entity
				// values (the Material component) go over these
				void SetGlobalParameter(const std::string& file, const std::string& name, const glm::vec4& value);
				std::map<std::string, glm::vec4> GlobalParameters(const std::string& file) const;

				struct Resolved {
					bool ok = false;
					Fox::Graphics::Vulkan::Material material; // With its textures
					std::string problem;                      // Why not ok
					std::vector<std::string> messages;        // The compiler's notes
					std::vector<std::string> baked;
					double milliseconds = 0.0;
				};
				// The material of a file with parameter values over the file's and global ones. owner: who the baked
				// textures belong to; users with the same owner share (and rewrite) them, so give users with
				// parameters of their own an owner of their own (an entity), and "" otherwise.
				const Resolved& Resolve(const std::string& file, const std::map<std::string, glm::vec4>& parameters = {}, const std::string& owner = "");

				// Texels across that baked textures may have (the texture quality; 2048 at most). Those there are baked again
				// at once, in place: the device must be idle
				void SetMaxBakedSize(int texels);
				int GetMaxBakedSize() const { return maxBakedSize; }

				// The scene is made anew: what was baked for owners that are gone (entities of the scene before) is forgotten, and
				// its textures are used for the next ones. used: the file and owner of every user with an owner ("file\nowner")
				void ForgetOthers(const std::set<std::string>& used);

				// Material files under the folder (forward slashes, sorted)
				static std::vector<std::string> List();
				// "Materials/<name>.foxmat" for a bare name; other paths as they are
				static std::string PathOf(const std::string& name);

			private:
				TextureLibrary& textures;
				UpdateTexture updateTexture;
				uint64_t version = 1;
				int maxBakedSize = 2048;
				bool replacing = false; // SetMaxBakedSize: a texture of another size takes the old one's place

				struct Entry {
					MaterialGraph graph;
					uint64_t version = 1;
					bool unsaved = false;
					std::map<std::string, glm::vec4> globals;
				};
				std::map<std::string, Entry> entries;
				std::map<std::string, std::string> failures; // Files that could not be read, and why

				struct Slot {
					int texture = -1;
					int width = 0, height = 0;
					bool srgb = false;
				};
				struct Compiled {
					uint64_t version = 0;
					std::map<std::string, glm::vec4> parameters;
					Resolved resolved;
					std::string file, owner;
					Slot slots[4]; // Base colour, packed, normal, emissive
				};
				std::map<std::string, Compiled> compiled; // By file + owner

				std::vector<Slot> spares;                 // Textures whose owners are gone

				int TextureOf(const TextureSource& source, Slot& slot);
			};
		}
	}
}
