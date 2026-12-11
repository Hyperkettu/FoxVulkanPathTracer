#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// Layers a terrain blends between: one per channel (RGBA) of its blend maps, four layers to a map. The
		// shader has room for four blend maps (Shaders/terrain.slang), so at most 16 layers.
		static constexpr int TERRAIN_LAYERS_PER_MAP = 4;
		static constexpr int TERRAIN_MAX_LAYERS = 16;
		// Where the engine finds its ground types: every folder in it with all six textures is one
		static constexpr const char* TERRAIN_TEXTURE_FOLDER = "Textures/terrain";

		// The textures of one ground type, and how they lie on the terrain
		struct TerrainLayer {
			std::string name;
			std::string albedo, normal, roughness, metallic, occlusion, height; // Image files; empty = not used
			bool normalGreenUp = true;  // Normal map convention: OpenGL (true) or DirectX
			float tiling = 3.0f;        // Meters covered by one repeat of the textures
			glm::vec3 tint{ 1.0f };     // Multiplies the albedo
			float roughnessScale = 1.0f; // Multiplies the roughness texture
			float normalStrength = 1.0f;

			// albedo.png, normal.png, roughness.png, metallic.png, ao.png and displacement.png from a folder
			static TerrainLayer FromFolder(const std::string& folder);
			// Whether a folder has all six of them (what physically based rendering of a layer needs)
			static bool IsCompleteFolder(const std::string& folder);
			// The complete folders of TERRAIN_TEXTURE_FOLDER (forward slashes, sorted by name)
			static std::vector<std::string> AvailableFolders();
		};

		struct TerrainSettings {
			float size = 400.0f;        // Meters along each side (a square)
			int resolution = 513;       // Height samples (vertices) along each side
			int blendResolution = 1024; // Blend map texels along each side
			glm::vec3 position{ 0.0f, -3.73f, 0.0f }; // Center; heights are measured from its y
			// Layers meet along the shapes of their height maps (pebbles above sand, ...): how far into the
			// mix one layer still shows through another. Small: crisp edges; large: soft gradients.
			float blendSoftness = 0.15f;
			std::vector<TerrainLayer> layers = DefaultLayers();

			// Every ground type of TERRAIN_TEXTURE_FOLDER: grass, rock, badland and bumpy ground first (as layers
			// 1-4, which older scenes' blend maps paint), then the others by name
			static std::vector<TerrainLayer> DefaultLayers();
			// Adds a layer for each ground type of TERRAIN_TEXTURE_FOLDER that no layer uses yet (up to
			// TERRAIN_MAX_LAYERS); a new layer is painted nowhere. Returns whether any was added.
			bool AddMissingLayers();
			int LayerCount() const { return static_cast<int>(layers.size()); }
			// Blend maps the layers need
			int BlendMapCount() const { return std::max((LayerCount() + TERRAIN_LAYERS_PER_MAP - 1) / TERRAIN_LAYERS_PER_MAP, 1); }
			static TerrainSettings Defaults() { return TerrainSettings{}; }
		};

		enum class TerrainBrushMode { Raise, Lower, Smooth, Flatten, Paint };

		// A round brush with a smooth edge, applied continuously while the mouse button is held
		struct TerrainBrush {
			TerrainBrushMode mode = TerrainBrushMode::Raise;
			float radius = 6.0f;   // Meters
			float strength = 2.0f; // Raise / lower: meters per second at the center; others: rate per second
			float hardness = 0.2f; // 0: falls off from the center; towards 1: full strength out to the edge
			int layer = 0;         // Paint: which layer
		};

		// A height field with a blend map: heights on a square grid around settings.position, and per blend map
		// texel the weights of the layers (summing to 1). Edits mark what changed (TakeDirtyRows / TakeDirtyBlend)
		// so the renderer updates only that.
		class Terrain {
		public:
			TerrainSettings settings;
			uint64_t edits = 0; // Counts the brush's and the size changes (whether the scene has unsaved changes)

			// Flat at settings.position.y, the first layer everywhere
			void Create(const TerrainSettings& newSettings);
			bool IsCreated() const { return !heights.empty(); }
			// Changes the grid and blend map sizes, resampling what is there
			void Resize(int resolution, int blendResolution);

			float Spacing() const { return settings.size / static_cast<float>(settings.resolution - 1); }

			// World height at a horizontal position; false outside the terrain
			bool HeightAt(float x, float z, float& y) const;
			// How much a layer is painted at a horizontal position (0..1, nearest blend texel); false outside the terrain
			bool LayerWeightAt(float x, float z, int layer, float& weight) const;
			// Where a ray (world) first meets the terrain
			bool Raycast(const glm::vec3& origin, const glm::vec3& direction, glm::vec3& hit) const;

			// The whole mesh (terrain space: around the origin, place it at settings.position) and rows of it
			void BuildMesh(std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const;
			void BuildRows(int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices) const;

			// Brush strokes: BeginStroke where the button went down (flatten keeps that height), then ApplyBrush
			// every frame for the time it was held
			void BeginStroke(const glm::vec3& point);
			void ApplyBrush(const TerrainBrush& brush, const glm::vec3& point, float deltaTime);

			// What changed since the last call: rows of vertices [firstRow, lastRow], blend texels [x0, x1) x [y0, y1)
			bool TakeDirtyRows(int& firstRow, int& lastRow);
			bool TakeDirtyBlend(int& x0, int& y0, int& x1, int& y1);
			void MarkAllDirty();

			// Blend weights of one blend map (layers 4 * map .. 4 * map + 3) as 8 bit RGBA, of a region or of the whole map
			std::vector<uint8_t> BlendPixels(int map, int x0, int y0, int x1, int y1) const;
			// After settings.layers changed in number: keeps the weights of the layers that stay
			void UpdateLayerCount();

			// Heights: raw 32 bit floats with a small header. Blend maps: RGBA PNGs (editable in any paint program),
			// one per four layers. BlendFiles: the files for a path (the first is the path itself).
			bool SaveHeights(const std::string& path, std::string& error) const;
			bool LoadHeights(const std::string& path, std::string& error);
			std::vector<std::string> BlendFiles(const std::string& path) const;
			bool SaveBlend(const std::vector<std::string>& paths, std::string& error) const;
			// Missing files (an older scene's, from before its layers grew): those layers are painted nowhere
			bool LoadBlend(const std::vector<std::string>& paths, std::string& error);

			// The blend maps on the GPU (bindless indices), made by the scene and kept across rebuilds
			std::vector<int> blendTextures;
			int blendTextureResolution = 0;

		private:
			std::vector<float> heights;    // resolution x resolution, row major (rows along z), meters above position.y
			// Per blend map, blendResolution x blendResolution weights of its four layers; at each texel the
			// weights of all the layers sum to 1
			std::vector<std::vector<glm::vec4>> blend;
			float strokeHeight = 0.0f;

			int dirtyRow0 = INT32_MAX, dirtyRow1 = -1;
			int dirtyX0 = INT32_MAX, dirtyY0 = INT32_MAX, dirtyX1 = -1, dirtyY1 = -1;
			mutable bool boundsValid = false;
			mutable float minHeight = 0.0f, maxHeight = 0.0f;

			float Height(int column, int row) const;
			float LocalHeight(float x, float z) const; // Bilinear, terrain space
			void HeightBounds() const;
			Fox::Graphics::Vulkan::Vertex MakeVertex(int column, int row) const;
		};
	}
}
