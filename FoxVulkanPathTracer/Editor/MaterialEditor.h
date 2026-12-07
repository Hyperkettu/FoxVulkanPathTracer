#pragma once

#include <map>
#include <set>
#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// The material editor window (Window > Material Editor), a node editor like Unreal's: the material files on the
		// left, the graph in the middle, the selected node's values (or the compiled material) on the right.
		//
		// Canvas: drag with the middle mouse button (or Space + left) to pan, the wheel zooms. Drag from a pin to a pin
		// to link them; drag from a linked input to move its link; drop a link on nothing to add a node there; Alt +
		// click a pin to break its links. Right click adds a node (type to search). Delete removes the selected nodes,
		// Ctrl+D duplicates them, F frames the graph.
		//
		// Edits go to the material library at once (MaterialLibrary::SetGraph): everything using the material changes
		// live. Save writes the file.
		class MaterialEditor {
		public:
			void Draw(Fox::Scene::RayTracing::MainRayTracingScene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, bool* open, float uiScale);

			// Opens a material file in the editor (the next time it is drawn)
			void Open(const std::string& file) { requestedFile = file; }

		private:
			using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
			using Graph = Fox::Scene::Materials::MaterialGraph;

			void DrawFileList(Scene& scene, float uiScale);
			void DrawCanvas(Scene& scene, float uiScale);
			void DrawDetails(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, float uiScale);
			bool DrawNodeValues(Fox::Scene::Materials::MaterialNode& node);
			void DrawAddMenu(Scene& scene);

			void Load(Scene& scene, const std::string& file);
			void Changed();                  // The graph was edited
			void Push(Scene& scene, bool force); // Into the library (live)
			void Frame(const glm::vec2& size);

			std::string file;                // Being edited ("" none)
			std::string requestedFile;
			Graph graph;
			uint64_t libraryVersion = 0;     // The library's when the graph was last read or pushed
			bool pending = false;            // Edited, not yet in the library
			bool moved = false;              // Nodes moved (the layout only), not yet in the library
			double lastPush = 0.0;
			std::string status;
			bool statusIsError = false;

			// Canvas
			glm::vec2 pan{ 0.0f };
			float zoom = 1.0f;
			bool frameNext = false;
			std::set<int> selection;
			int draggingNodes = 0;          // 1 while selected nodes are dragged
			bool linking = false;
			int linkNode = 0;
			std::string linkPin;
			bool linkFromOutput = true;
			bool boxSelecting = false;
			glm::vec2 boxStart{ 0.0f };

			// Add menu
			bool openAddMenu = false;
			glm::vec2 addPosition{ 0.0f };  // Where the node goes (canvas)
			char search[64] = "";
			int addFromNode = 0;            // The link being dropped, to connect the new node to
			std::string addFromPin;
			bool addFromOutput = true;

			// Files
			std::vector<std::string> files;
			std::vector<std::string> images;
			double listedAt = -100.0;
			char newName[64] = "NewMaterial";
			int newTemplate = 0;
		};
	}
}
