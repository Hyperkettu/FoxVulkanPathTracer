#pragma once

#include <string>
#include <vector>
#include <functional>

namespace Fox {

	namespace Editor {

		// The Content Browser (Window menu, or Ctrl+Space): the files the scene is made from, under Models/,
		// Materials/, Scenes/, Textures/ and Fonts/ of the project, and in a project of its own also the engine's
		// built-in ones (marked "engine"; Copy into Project makes one the project's own, to change it).
		//
		//   Models (.glb / .gltf)  double-click, or right-click > Add to Scene: a new entity in front of the camera.
		//                          Drag one onto an entity in the Hierarchy to add it as that entity's child.
		//   Materials (.foxmat)    drag one onto an object in the view, or onto an entity in the Hierarchy: it takes
		//                          that material (on every slot). Double-click: opens it in the Material Editor.
		//   Scenes (.json)         double-click, or right-click > Open: replaces the scene
		//   Images                 listed with their size on disk (for the tree and terrain materials)
		//   Fonts (.ttf / .otf)    double-click: a UI text in that font
		class ContentBrowser {
		public:
			// What the browser asks the editor to do
			struct Actions {
				std::function<void(const std::string& file, bool displacement)> addModel;
				std::function<void(const std::string& file)> openScene;
				std::function<void(const std::string& file)> addFont;
				std::function<void(const std::string& file)> openMaterial;
			};

			// Payload of a model dragged out of the browser
			static constexpr const char* MODEL_PAYLOAD = "FOX_MODEL_FILE";
			struct ModelPayload {
				char file[260];
				bool displacement;
			};

			// Payload of a material file dragged out of the browser (onto the view or the Hierarchy)
			static constexpr const char* MATERIAL_PAYLOAD = "FOX_MATERIAL_FILE";
			struct MaterialPayload {
				char file[260];
			};

			void Draw(bool* open, const Actions& actions, float uiScale);

			// Shows this folder (e.g. "Scenes") the next time it is drawn
			void ShowFolder(const std::string& folder);
			// Looks at the folder again (files were made in it)
			void Refresh() { scanned = false; }

		private:
			enum class Kind { Folder, Model, Material, Scene, Image, Font, Other };
			struct Entry {
				std::string path; // From the working directory, forward slashes
				std::string name;
				Kind kind = Kind::Other;
				uintmax_t size = 0;
				bool engine = false; // The engine's (the project has none of that path)
			};

			void Scan();
			void DrawFolderTree(const std::string& folder, int depth);
			void Activate(const Entry& entry, const Actions& actions);
			static Kind KindOf(const std::string& path, bool directory);
			static const char* KindTag(Kind kind);

			std::string folder = "Models";
			std::vector<Entry> entries;       // In the folder shown
			std::vector<std::string> roots{ "Models", "Materials", "Scenes", "Textures", "Fonts" };
			bool scanned = false;
			char filter[128] = {};
			bool displacement = false;
			std::string selected;
		};
	}
}
