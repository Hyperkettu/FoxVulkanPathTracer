#pragma once

#include <algorithm>
#include <array>
#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// Layers a terrain blends between: one per channel (RGBA) of its blend maps, four layers to a map. The
		// shader has room for eight blend maps (Shaders/terrain.slang), so at most 32 layers.
		static constexpr int TERRAIN_LAYERS_PER_MAP = 4;
		static constexpr int TERRAIN_MAX_LAYERS = 32; // 8 blend maps (Shaders/terrain.slang)
		// Where the engine finds its ground types: every folder in it with an albedo.png is one (the other maps are
		// optional: a missing one reads as flat, see TerrainLayer)
		static constexpr const char* TERRAIN_TEXTURE_FOLDER = "Textures/terrain";

		struct GrayImage; // TextureLibrary.h

		// Baked relief lives in detail patches over the height grid: squares of this many grid cells, each with
		// TerrainSettings::detailFactor finer cells across every grid cell. Only where something was baked.
		static constexpr int TERRAIN_DETAIL_CHUNK_CELLS = 32;

		// The textures of one ground type, and how they lie on the terrain
		struct TerrainLayer {
			std::string name;
			std::string albedo, normal, roughness, metallic, occlusion, height; // Image files; empty = not used
			bool normalGreenUp = true;  // Normal map convention: OpenGL (true) or DirectX
			float tiling = 3.0f;        // Meters covered by one repeat of the textures
			glm::vec3 tint{ 1.0f };     // Multiplies the albedo
			float roughnessScale = 1.0f; // Multiplies the roughness texture
			float normalStrength = 1.0f;
			// Glowing ground (lava): emissive.png, its colour times this is the light it gives off. Empty: none.
			std::string emissive;
			float emissiveStrength = 4.0f;

			// albedo.png, normal.png, roughness.png, metallic.png, ao.png and displacement.png from a folder, those it
			// has. A missing map is left empty and reads as neutral: no normal map is a flat surface, no roughness map
			// roughness 1 (times the layer's roughness), no metallic map not metallic, no ao map unoccluded, no height
			// map mid grey (flat, for blending with the other layers and for baking).
			static TerrainLayer FromFolder(const std::string& folder);
			// The same, named after the folder ("dry_mud" -> "Dry mud"; the engine's own as they always were)
			static TerrainLayer NamedFromFolder(const std::string& folder);
			// Whether a folder can be a ground type: it has an albedo.png (the only map a layer needs)
			static bool IsUsableFolder(const std::string& folder);
			// The usable folders of TERRAIN_TEXTURE_FOLDER (forward slashes, sorted by name)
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
			// Baking displacement (TerrainBrush::bakeDisplacement): finer cells per grid cell in the detail patches it
			// makes (8: about 10 cm with the default grid). 1: the relief goes into the height grid itself.
			int detailFactor = 8;
			// How much of the baked detail shows: its relief times this (0: flat, 1: as baked). Changing it reshapes the
			// patches at once (SetDetailStrength), the baked relief itself is kept.
			float detailStrength = 1.0f;
			// Grid culling (Terrain window > Patches): the mesh split into square patches of this many grid cells, each
			// its own object, so the culling grid can leave out those out of view. 0: one mesh.
			int meshPatchCells = 0;
			// Its triangles' edges drawn over it (detail patches included)
			bool wireframe = false;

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
			// Paint: bake the layer's height map into the ground as it is painted: heights move towards the map's relief
			// (mid grey stays, white up, black down) as the layer's weight grows, so painting where the layer already
			// was adds nothing again. bakeDepth: meters from black to white.
			bool bakeDisplacement = false;
			float bakeDepth = 0.3f;
		};

		// A path laid into the ground (Terrain::ApplyPath; TerrainPathComponent makes one, Scene/TerrainPath.h)
		struct TerrainPathShape {
			// Its centre line, points close together (a metre or less): terrain space x and z (around the terrain's
			// centre) and as y the height its surface should have (above settings.position.y)
			std::vector<glm::vec3> centre;
			bool closed = false;
			float halfWidth = 1.5f;     // Metres from the centre line to its edge
			float shoulder = 2.5f;      // Metres past the edge over which it blends into the ground
			float flatten = 0.85f;      // 0..1: how far the ground goes to its height
			float depth = 0.0f;         // Metres below it the surface is sunk (fading out over the shoulder)
			int layer = -1;             // Painted along it (-1: none)
			float paint = 1.0f;
			float edgeSoftness = 0.8f;  // Metres the paint fades over at its edges
			float edgeNoise = 0.5f;     // 0..1: how ragged its edges are
			uint32_t seed = 1;
			// Relief baked where it is painted (nullptr: none): the map's value - 0.5 times strength, the map repeating
			// every tiling metres, along the path (u along it, v across) or in terrain space
			const GrayImage* displacement = nullptr;
			float displacementStrength = 0.12f;
			float displacementTiling = 2.0f;
			bool displacementAlongPath = true;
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
			// Twice as many heights along each side (513 -> 1025), half the spacing: the new heights in between follow
			// the curve of the ground (cubic), under baked detail they keep it exactly (bilinear) and the detail is kept
			// (at half the detail factor, the same spacing). False (and why) past 4097 heights.
			bool Subdivide(std::string& error);
			static constexpr int MAX_RESOLUTION = 4097;

			float Spacing() const { return settings.size / static_cast<float>(settings.resolution - 1); }

			// World height at a horizontal position; false outside the terrain
			bool HeightAt(float x, float z, float& y) const;
			// How much a layer is painted at a horizontal position (0..1, nearest blend texel); false outside the terrain
			bool LayerWeightAt(float x, float z, int layer, float& weight) const;

			// Glowing layers as light: triangles over the grid where they are painted, each with the emission it gives
			// off on average (terrain space, facing up, lifted above the baked relief). Cells are merged into larger
			// blocks until there are at most maxTriangles. layerGlow: each layer's average emission (0: none).
			struct GlowTriangle {
				glm::vec3 corner[3];
				glm::vec3 emission;
			};
			std::vector<GlowTriangle> GlowTriangles(const std::vector<glm::vec3>& layerGlow, size_t maxTriangles) const;
			// The average colour of an image (linear, from sRGB), loaded once
			static glm::vec3 AverageColor(const std::string& path);
			// Where a ray (world) first meets the terrain
			bool Raycast(const glm::vec3& origin, const glm::vec3& direction, glm::vec3& hit) const;

			// The whole mesh (terrain space: around the origin, place it at settings.position) and rows of it (columns
			// firstColumn..lastColumn, -1: to the last)
			void BuildMesh(std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const;
			void BuildRows(int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
				int firstColumn = 0, int lastColumn = -1) const;

			// --- Mesh patches (settings.meshPatchCells): the mesh in square pieces for grid culling ---
			// Patches along each side (1: one mesh); patch p is at column p % side, row p / side
			int MeshPatchesPerSide() const;
			int MeshPatchCount() const { return MeshPatchesPerSide() * MeshPatchesPerSide(); }
			// The grid vertices of a patch: columns c0..c1, rows r0..r1 (neighbours share their border vertices)
			void MeshPatchRange(int patch, int& c0, int& r0, int& c1, int& r1) const;
			void BuildMeshPatch(int patch, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const;
			// 0: one mesh again. Refined patches go back into the grid first (FoldFine).
			void SetMeshPatchCells(int cells);
			// The mesh patch at a terrain space point (-1: outside the terrain)
			int MeshPatchAt(float x, float z) const;

			// --- Refined patches: a mesh patch with a finer grid of its own (Terrain window > Patches > Refine) ---
			// Its heights at factor x finer spacing than the grid's, over its cells (edges included): the patch's mesh
			// is made of them instead of the grid. Brushes work on them at that spacing (only on it while the patch is
			// selected); MatchPatchEdges makes the neighbours meet again.
			struct FinePatch {
				int patch = -1;   // The mesh patch
				int factor = 1;   // Finer cells per grid cell
				int columns = 0, rows = 0; // Points along x and z
				glm::vec2 origin{ 0.0f };  // Terrain space of its first point
				float spacing = 1.0f;
				std::vector<float> heights; // Above settings.position.y, row major
				int dirtyRow0 = INT32_MAX, dirtyRow1 = -1;
			};
			static constexpr int MAX_FINE_FACTOR = 16;
			const std::vector<FinePatch>& GetFinePatches() const { return fine; }
			std::vector<FinePatch>& GetFinePatches() { return fine; }
			// Its refined grid (index in GetFinePatches), -1 when it uses the main grid
			int FineOf(int patch) const { return patch >= 0 && patch < static_cast<int>(patchFine.size()) ? patchFine[patch] : -1; }
			int FactorOf(int patch) const { const int f = FineOf(patch); return f < 0 ? 1 : fine[f].factor; }
			// A patch to a factor (powers of two up to MAX_FINE_FACTOR; 1: back into the grid). Its new heights are the
			// surface as it is now (baked detail inside it folded in, those detail patches removed). Clears the undo.
			bool RefinePatch(int patch, int factor, std::string& error);
			// Every refined patch back into the grid (before the grid or the patches change shape)
			void FoldFine();
			// The patches' shared edges made to meet, sweeping from -x to +x and from -z to +z: the corners take the
			// value of the patch furthest to -x and -z among those sharing it, each edge the heights of the patch before
			// it (-x or -z of it) at the coarser side's spacing, and the finer side follows them in straight lines
			void MatchPatchEdges();
			// The triangles of a patch as it is drawn (refined or not)
			int64_t PatchTriangles(int patch, int factor) const;
			int64_t TriangleCount() const;
			void BuildFinePatch(const FinePatch& patch, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const;
			void BuildFineRows(const FinePatch& patch, int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices) const;
			bool TakeDirtyFine(FinePatch& patch, int& firstRow, int& lastRow);
			// <scene>.terrain-fine.bin: the refined patches; nothing is written when there are none
			bool SaveFine(const std::string& path, std::string& error) const;
			bool LoadFine(const std::string& path, std::string& error);
			// Where baking puts relief, for how much to average the height map: the selected refined patch's spacing,
			// else the detail patches' or the grid's
			float BakeSpacing() const;

			// The patch the brushes are limited to (Terrain window > Patches; -1: none, the whole terrain). Not saved.
			int selectedPatch = -1;
			bool SelectionValid() const { return selectedPatch >= 0 && selectedPatch < MeshPatchCount(); }

			// Brush strokes: BeginStroke where the button went down (flatten keeps that height), then ApplyBrush
			// every frame for the time it was held, EndStroke when it is released (the stroke can then be undone).
			// bakeHeight: the painted layer's height map (TextureLibrary::Height, averaged down to about the height
			// grid's spacing) for brush.bakeDisplacement; nullptr: nothing is baked
			void BeginStroke(const glm::vec3& point);
			void ApplyBrush(const TerrainBrush& brush, const glm::vec3& point, float deltaTime, const GrayImage* bakeHeight = nullptr);
			void EndStroke();
			// A path into the ground in one go, inside a stroke (BeginStroke before, EndStroke after, then it can be undone):
			// the heights near it move to its level (the grid's, refined patches' and the baked detail's, which is flattened),
			// its layer is painted on it. The selected patch does not limit it.
			void ApplyPath(const TerrainPathShape& path);

			// Undo: the strokes' changes, the last first (heights and paint as they were before the stroke). Up to
			// UNDO_STROKES strokes; Create, Resize, loading and a change in the number of blend maps forget them.
			static constexpr int UNDO_STROKES = 32;
			bool CanUndo() const { return !undo.empty(); }
			int UndoCount() const { return static_cast<int>(undo.size()); }
			bool Undo();
			void ClearUndo();

			// What changed since the last call: rows of vertices [firstRow, lastRow], blend texels [x0, x1) x [y0, y1)
			bool TakeDirtyRows(int& firstRow, int& lastRow);

			// --- Detail patches (baked relief finer than the height grid) ---
			// A patch: TERRAIN_DETAIL_CHUNK_CELLS square grid cells at (chunkX, chunkZ) in chunks, fewer at the far edges
			// (cellsX, cellsZ). Its relief: an offset from the height grid (bilinear between grid points) at each of
			// DetailVerticesPerSide() squared points, the same count for every patch.
			struct DetailPatch {
				int chunkX = 0, chunkZ = 0;
				int cellsX = 0, cellsZ = 0;
				std::vector<float> offsets;
				int surface = -1; // The renderer's surface showing it (-1: none yet)
				int dirtyRow0 = INT32_MAX, dirtyRow1 = -1; // Its rows of points that changed
			};
			int DetailChunksPerSide() const { return (settings.resolution - 2) / TERRAIN_DETAIL_CHUNK_CELLS + 1; }
			int DetailVerticesPerSide() const { return TERRAIN_DETAIL_CHUNK_CELLS * std::max(settings.detailFactor, 1) + 1; }
			float DetailSpacing() const { return Spacing() / static_cast<float>(std::max(settings.detailFactor, 1)); }
			bool HasDetail() const { return settings.detailFactor > 1; }
			std::vector<DetailPatch>& GetDetailPatches() { return patches; }
			const std::vector<DetailPatch>& GetDetailPatches() const { return patches; }
			// Rows [firstRow, lastRow] of a patch's points as vertices (terrain space; past a smaller patch's cells
			// they fold onto its last row and column) and the triangles of its full grid
			void BuildDetailRows(const DetailPatch& patch, int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices) const;
			void BuildDetailIndices(std::vector<uint32_t>& indices) const;
			bool TakeDirtyDetail(DetailPatch& patch, int& firstRow, int& lastRow);
			// Another detail factor: the patches (and the undo, which records them) are dropped
			void SetDetailFactor(int factor);
			void SetDetailStrength(float strength);
			// <scene>.terrain-detail.bin: the patches; nothing is written when there are none
			bool SaveDetail(const std::string& path, std::string& error) const;
			bool LoadDetail(const std::string& path, std::string& error);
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

			// What a stroke changed: each height and blend texel it touched, as it was before (a texel: its weights
			// in every blend map, maps entries in a row)
			struct StrokeRecord {
				std::vector<uint32_t> heightIndex;
				std::vector<float> heightBefore;
				std::vector<uint32_t> blendIndex;
				std::vector<glm::vec4> blendBefore;
				size_t maps = 0;
				size_t Bytes() const {
					return heightIndex.size() * (sizeof(uint32_t) + sizeof(float)) + blendIndex.size() * sizeof(uint32_t) + blendBefore.size() * sizeof(glm::vec4);
				}
			};
			std::vector<StrokeRecord> undo;
			// The detail patches' offsets a stroke touched, as they were (patch index, point index)
			struct DetailRecord {
				std::vector<uint32_t> patch, point;
				std::vector<float> before;
			};
			std::vector<DetailRecord> detailUndo; // Beside undo, one per stroke
			DetailRecord detailStroke;
			std::vector<std::vector<uint32_t>> detailEntry; // Per patch, per point: its entry in detailStroke + 1
			void RecordDetail(size_t patch, size_t point);
			StrokeRecord stroke;
			bool recording = false;
			// Per height / blend texel: its entry in stroke + 1 (0: not touched yet in this stroke)
			std::vector<uint32_t> heightEntry;
			std::vector<uint32_t> blendEntry;
			void BakeDetail(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const GrayImage& map, int layer,
				const glm::vec4& clip);

			std::vector<DetailPatch> patches;
			std::vector<int> chunkPatch; // Per chunk (row major): its patch, -1 for none

			std::vector<FinePatch> fine;
			std::vector<int> patchFine; // Per mesh patch: its refined grid, -1 for none (empty: none at all)
			void IndexFine();
			float FineHeight(const FinePatch& patch, float x, float z) const;
			// The refined patches' points a stroke touched, as they were (fine index, point index)
			DetailRecord fineStroke;
			std::vector<DetailRecord> fineUndo; // Beside undo, one per stroke
			std::vector<std::vector<uint32_t>> fineEntry;
			void RecordFine(size_t index, size_t point);
			// A grid of heights the brushes work on: the main grid or a refined patch's (fineIndex >= 0)
			struct HeightView {
				float* data = nullptr;
				int columns = 0, rows = 0;
				glm::vec2 origin{ 0.0f };
				float spacing = 1.0f;
				int fineIndex = -1;
				// Only points inside this terrain space rectangle (min x, min z, max x, max z) are changed
				glm::vec4 clip{ -1e30f, -1e30f, 1e30f, 1e30f };
			};
			HeightView GridView();
			HeightView FineView(int index);
			void RecordView(const HeightView& view, size_t point);
			float StrokeStartOf(const HeightView& view, size_t point) const;
			// Sculpting (raise, lower, smooth, flatten) and baking on a view; the rows it changed
			bool SculptView(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const HeightView& view, int& row0, int& row1);
			bool BakeView(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const GrayImage& map, int layer,
				const HeightView& view, int& row0, int& row1);
			// The selected patch's rectangle (terrain space)
			glm::vec4 PatchRect(int patch) const;
			// Removes the detail patches inside grid cells [c0, c1] x [r0, r1]; false if one only partly is
			bool RemoveDetailIn(int c0, int r0, int c1, int r1);
			int PatchAt(int chunkX, int chunkZ) const;
			int AddPatch(int chunkX, int chunkZ);
			void ClearDetail();
			// The detail offset at a terrain space point (0 where there is no patch)
			float DetailOffset(float x, float z) const;
			// The height grid alone, bilinear, at grid coordinates (columns, rows)
			float GridHeight(float column, float row) const;
			// Whether every chunk around a grid point has a patch (the grid's own vertex is then hidden under them)
			bool HiddenByDetail(int column, int row) const;
			// Patches over grid cells [c0, c1] x [r0, r1]: their points there changed (the grid under them did)
			void MarkDetailOver(int c0, int r0, int c1, int r1);
			void RecordHeight(size_t index);
			void RecordBlend(size_t texel);
			// The weight a layer had at a blend texel when the stroke began
			float StrokeStartWeight(size_t texel, int layer) const;

			int dirtyRow0 = INT32_MAX, dirtyRow1 = -1;
			int dirtyX0 = INT32_MAX, dirtyY0 = INT32_MAX, dirtyX1 = -1, dirtyY1 = -1;
			mutable bool boundsValid = false;
			mutable float minHeight = 0.0f, maxHeight = 0.0f;

			float Height(int column, int row) const;
			float LocalHeight(float x, float z) const; // Bilinear, terrain space
			void HeightBounds() const;
			Fox::Graphics::Vulkan::Vertex MakeVertex(int column, int row) const;
			// The triangles of grid cells between vertex columns c0..c1 and rows r0..r1, vertices numbered row by row
			// over that rectangle
			void BuildGridIndices(int c0, int r0, int c1, int r1, std::vector<uint32_t>& indices) const;
		};
	}
}
