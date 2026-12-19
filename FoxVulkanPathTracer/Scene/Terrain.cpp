#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/stb_image.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/stb_image_write.h"

#include <filesystem>
#include <fstream>
#include <mutex>
#include <unordered_map>

namespace Fox {

	namespace Scene {

		namespace {
			// The brush's smooth edge: 1 inside the hard core, easing to 0 at the rim. d: distance / radius.
			float Falloff(float d, float hardness) {
				const float t = glm::clamp((d - hardness) / std::max(1.0f - hardness, 1e-3f), 0.0f, 1.0f);
				return 1.0f - t * t * (3.0f - 2.0f * t);
			}

			// Bilinear resampling of a square grid of values to another size (corner samples stay at the corners)
			template<typename T>
			std::vector<T> ResampleCorners(const std::vector<T>& source, int from, int to) {
				std::vector<T> result(static_cast<size_t>(to) * to);
				for (int y = 0; y < to; y++) {
					for (int x = 0; x < to; x++) {
						const float fx = static_cast<float>(x) * (from - 1) / std::max(to - 1, 1);
						const float fy = static_cast<float>(y) * (from - 1) / std::max(to - 1, 1);
						const int x0 = std::min(static_cast<int>(fx), from - 2), y0 = std::min(static_cast<int>(fy), from - 2);
						const float tx = fx - x0, ty = fy - y0;
						auto at = [&](int i, int j) { return source[static_cast<size_t>(j) * from + i]; };
						result[static_cast<size_t>(y) * to + x] = (at(x0, y0) * (1 - tx) + at(x0 + 1, y0) * tx) * (1 - ty)
							+ (at(x0, y0 + 1) * (1 - tx) + at(x0 + 1, y0 + 1) * tx) * ty;
					}
				}
				return result;
			}

			const uint32_t HEIGHTS_MAGIC = 0x48584F46; // "FOXH"

			// The ground types the engine has always had: kept first, in this order, so the blend maps of scenes
			// made with them still paint the same layers
			struct KnownLayer { const char* folder; const char* name; float tiling; };
			const KnownLayer KNOWN_LAYERS[] = {
				{ "grasss", "Grass", 2.5f }, { "rocky", "Rock", 4.0f }, { "badland", "Badland", 4.0f }, { "bumpy", "Bumpy ground", 3.0f } };

			std::string Normalized(const std::string& path) {
				return path.empty() ? path : std::filesystem::path(path).lexically_normal().generic_string();
			}

			// A ground type of TERRAIN_TEXTURE_FOLDER as a layer: named and tiled as before if it is a known one
			TerrainLayer LayerForFolder(const std::string& folder) {
				TerrainLayer layer = TerrainLayer::FromFolder(folder);
				const std::string leaf = std::filesystem::path(folder).filename().string();
				for (const KnownLayer& known : KNOWN_LAYERS) {
					if (leaf == known.folder) {
						layer.name = known.name;
						layer.tiling = known.tiling;
						return layer;
					}
				}
				// "wasteland" -> "Wasteland", "dry_mud" -> "Dry mud"
				std::string name = leaf;
				std::replace(name.begin(), name.end(), '_', ' ');
				std::replace(name.begin(), name.end(), '-', ' ');
				if (!name.empty()) {
					name[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(name[0])));
				}
				layer.name = name;
				return layer;
			}
		}

		// --- Settings ---

		TerrainLayer TerrainLayer::FromFolder(const std::string& folder) {
			auto file = [&](const char* name) {
				const std::string path = folder + "/" + name;
				return Fox::Core::Project::Exists(path) ? path : std::string();
			};
			TerrainLayer layer;
			layer.name = std::filesystem::path(folder).filename().string();
			layer.albedo = file("albedo.png");
			layer.normal = file("normal.png");
			layer.roughness = file("roughness.png");
			layer.metallic = file("metallic.png");
			layer.occlusion = file("ao.png");
			layer.height = file("displacement.png");
			layer.emissive = file("emissive.png");
			return layer;
		}

		TerrainLayer TerrainLayer::NamedFromFolder(const std::string& folder) {
			return LayerForFolder(folder);
		}

		bool TerrainLayer::IsUsableFolder(const std::string& folder) {
			return Fox::Core::Project::Exists(folder + "/albedo.png"); // The project's or the engine's
		}

		std::vector<std::string> TerrainLayer::AvailableFolders() {
			std::vector<std::string> folders;
			for (const std::string& folder : Fox::Core::Project::ListFolders(TERRAIN_TEXTURE_FOLDER)) { // The project's and the engine's
				if (IsUsableFolder(folder)) {
					folders.push_back(folder);
				}
			}
			std::sort(folders.begin(), folders.end());
			return folders;
		}

		std::vector<TerrainLayer> TerrainSettings::DefaultLayers() {
			std::vector<std::string> folders = TerrainLayer::AvailableFolders();
			// The known ones first, in their old order
			std::vector<std::string> ordered;
			for (const KnownLayer& known : KNOWN_LAYERS) {
				const std::string folder = std::string(TERRAIN_TEXTURE_FOLDER) + "/" + known.folder;
				const auto it = std::find(folders.begin(), folders.end(), folder);
				if (it != folders.end()) {
					ordered.push_back(folder);
					folders.erase(it);
				}
			}
			ordered.insert(ordered.end(), folders.begin(), folders.end());

			std::vector<TerrainLayer> layers;
			for (const std::string& folder : ordered) {
				if (static_cast<int>(layers.size()) == TERRAIN_MAX_LAYERS) {
					break;
				}
				layers.push_back(LayerForFolder(folder));
			}
			if (layers.empty()) {
				// No ground textures at all: one plain layer (the blend map needs something to paint)
				TerrainLayer plain;
				plain.name = "Ground";
				layers.push_back(plain);
			}
			return layers;
		}

		bool TerrainSettings::AddMissingLayers() {
			bool added = false;
			for (const std::string& folder : TerrainLayer::AvailableFolders()) {
				if (LayerCount() >= TERRAIN_MAX_LAYERS) {
					break;
				}
				const std::string albedo = Normalized(folder + "/albedo.png");
				const bool used = std::any_of(layers.begin(), layers.end(),
					[&](const TerrainLayer& layer) { return Normalized(layer.albedo) == albedo; });
				if (!used) {
					layers.push_back(LayerForFolder(folder));
					added = true;
				}
			}
			return added;
		}

		// --- Grid ---

		void Terrain::Create(const TerrainSettings& newSettings) {
			settings = newSettings;
			settings.resolution = std::clamp(settings.resolution, 2, 4097);
			settings.blendResolution = std::clamp(settings.blendResolution, 2, 4096);
			if (settings.LayerCount() > TERRAIN_MAX_LAYERS) {
				settings.layers.resize(TERRAIN_MAX_LAYERS);
			}
			if (settings.layers.empty()) {
				settings.layers = TerrainSettings::DefaultLayers();
			}
			ClearUndo();
			ClearDetail();
			fine.clear();
			patchFine.clear();
			selectedPatch = -1;
			heights.assign(static_cast<size_t>(settings.resolution) * settings.resolution, 0.0f);
			const size_t texels = static_cast<size_t>(settings.blendResolution) * settings.blendResolution;
			blend.assign(static_cast<size_t>(settings.BlendMapCount()), std::vector<glm::vec4>(texels, glm::vec4(0.0f)));
			std::fill(blend[0].begin(), blend[0].end(), glm::vec4(1.0f, 0.0f, 0.0f, 0.0f));
			boundsValid = false;
			MarkAllDirty();
		}

		void Terrain::Resize(int resolution, int blendResolution) {
			edits++;
			if (resolution != settings.resolution) {
				FoldFine(); // Their patches move on another grid
				selectedPatch = -1;
			}
			ClearUndo();
			ClearDetail(); // Its chunks lie on the old grid
			resolution = std::clamp(resolution, 2, MAX_RESOLUTION);
			blendResolution = std::clamp(blendResolution, 2, 4096);
			if (resolution != settings.resolution) {
				// Mesh patches keep their size in meters
				if (settings.meshPatchCells > 0) {
					settings.meshPatchCells = std::max(static_cast<int>(std::lround(static_cast<double>(settings.meshPatchCells)
						* (resolution - 1) / (settings.resolution - 1))), 1);
				}
				heights = ResampleCorners(heights, settings.resolution, resolution);
				settings.resolution = resolution;
			}
			if (blendResolution != settings.blendResolution) {
				for (std::vector<glm::vec4>& map : blend) {
					map = ResampleCorners(map, settings.blendResolution, blendResolution);
				}
				settings.blendResolution = blendResolution;
			}
			boundsValid = false;
			MarkAllDirty();
		}

		bool Terrain::Subdivide(std::string& error) {
			const int n = settings.resolution;
			const int m = 2 * n - 1;
			if (m > MAX_RESOLUTION) {
				error = "At most " + std::to_string(MAX_RESOLUTION) + " heights along a side";
				return false;
			}
			FoldFine(); // Into the grid first: the subdivision keeps what they hold at the grid's new spacing
			selectedPatch = -1;
			const int factor = std::max(settings.detailFactor, 1);
			const int chunks = DetailChunksPerSide();
			// Whether an old grid cell lies under baked detail
			auto detailCell = [&](int column, int row) {
				column = std::clamp(column, 0, n - 2);
				row = std::clamp(row, 0, n - 2);
				return PatchAt(std::min(column / TERRAIN_DETAIL_CHUNK_CELLS, chunks - 1), std::min(row / TERRAIN_DETAIL_CHUNK_CELLS, chunks - 1)) >= 0;
			};
			// Catmull-Rom halfway between b and c
			auto middle = [](float a, float b, float c, float d) { return (-a + 9.0f * b + 9.0f * c - d) / 16.0f; };

			std::vector<float> result(static_cast<size_t>(m) * m);
			for (int J = 0; J < m; J++) {
				const int r = J / 2;
				const bool oddZ = (J & 1) != 0;
				for (int I = 0; I < m; I++) {
					const int c = I / 2;
					const bool oddX = (I & 1) != 0;
					float value;
					if (!oddX && !oddZ) {
						value = Height(c, r); // The old heights stay
					}
					else {
						// The old cells the point touches: under detail the grid stays as it was (the detail lies on it)
						bool detail = false;
						if (!patches.empty()) {
							for (int dz = oddZ ? 0 : -1; dz <= 0 && !detail; dz++) {
								for (int dx = oddX ? 0 : -1; dx <= 0 && !detail; dx++) {
									detail = detailCell(c + dx, r + dz);
								}
							}
						}
						if (detail) {
							value = GridHeight(c + (oddX ? 0.5f : 0.0f), r + (oddZ ? 0.5f : 0.0f));
						}
						else {
							auto along = [&](int row) {
								return oddX ? middle(Height(c - 1, row), Height(c, row), Height(c + 1, row), Height(c + 2, row)) : Height(c, row);
							};
							value = oddZ ? middle(along(r - 1), along(r), along(r + 1), along(r + 2)) : along(r);
						}
					}
					result[static_cast<size_t>(J) * m + I] = value;
				}
			}

			// The baked detail on the new grid: each patch becomes the four patches over its quarters, with the same
			// points (half the factor over half the spacing)
			std::vector<DetailPatch> old = std::move(patches);
			const int oldV = DetailVerticesPerSide();
			edits++;
			ClearUndo();
			ClearDetail();
			heights = std::move(result);
			settings.resolution = m;
			if (settings.meshPatchCells > 0) {
				settings.meshPatchCells *= 2; // The same size in meters
			}
			if (!old.empty() && factor == 2) {
				// Factor 1: the detail points are the new grid's own, the relief goes into it
				for (const DetailPatch& patch : old) {
					for (int b = 0; b <= patch.cellsZ * 2; b++) {
						for (int a = 0; a <= patch.cellsX * 2; a++) {
							const size_t at = static_cast<size_t>(patch.chunkZ * TERRAIN_DETAIL_CHUNK_CELLS * 2 + b) * m
								+ patch.chunkX * TERRAIN_DETAIL_CHUNK_CELLS * 2 + a;
							heights[at] += settings.detailStrength * patch.offsets[static_cast<size_t>(b) * oldV + a];
						}
					}
				}
				settings.detailFactor = 1;
			}
			else if (!old.empty() && factor % 2 == 0) {
				settings.detailFactor = factor / 2;
				const int v = DetailVerticesPerSide();
				const int half = TERRAIN_DETAIL_CHUNK_CELLS * factor / 2; // Old points across a quarter
				const int newChunks = DetailChunksPerSide();
				for (const DetailPatch& patch : old) {
					const int lastI = patch.cellsX * factor, lastJ = patch.cellsZ * factor;
					for (int j = 0; j < 2; j++) {
						for (int i = 0; i < 2; i++) {
							const int chunkX = patch.chunkX * 2 + i, chunkZ = patch.chunkZ * 2 + j;
							if (chunkX >= newChunks || chunkZ >= newChunks || patch.cellsX * 2 <= i * TERRAIN_DETAIL_CHUNK_CELLS
								|| patch.cellsZ * 2 <= j * TERRAIN_DETAIL_CHUNK_CELLS) {
								continue; // Past the terrain's edge
							}
							DetailPatch& quarter = patches[AddPatch(chunkX, chunkZ)];
							for (int b = 0; b < v; b++) {
								for (int a = 0; a < v; a++) {
									quarter.offsets[static_cast<size_t>(b) * v + a] =
										patch.offsets[static_cast<size_t>(std::min(j * half + b, lastJ)) * oldV + std::min(i * half + a, lastI)];
								}
							}
						}
					}
				}
			}
			// (An odd detail factor, only possible by editing a scene file: its detail is dropped)
			boundsValid = false;
			MarkAllDirty();
			return true;
		}

		int Terrain::MeshPatchesPerSide() const {
			const int cells = settings.resolution - 1;
			const int size = settings.meshPatchCells;
			return size <= 0 || size >= cells ? 1 : (cells + size - 1) / size;
		}

		void Terrain::MeshPatchRange(int patch, int& c0, int& r0, int& c1, int& r1) const {
			const int cells = settings.resolution - 1;
			const int side = MeshPatchesPerSide();
			if (side == 1) {
				c0 = r0 = 0;
				c1 = r1 = cells;
				return;
			}
			const int size = settings.meshPatchCells;
			c0 = (patch % side) * size;
			r0 = (patch / side) * size;
			c1 = std::min(c0 + size, cells);
			r1 = std::min(r0 + size, cells);
		}

		void Terrain::SetMeshPatchCells(int cells) {
			cells = std::max(cells, 0);
			if (cells == settings.meshPatchCells) {
				return;
			}
			edits++;
			FoldFine(); // Their patches change
			selectedPatch = -1;
			settings.meshPatchCells = cells;
		}

		float Terrain::Height(int column, int row) const {
			const int n = settings.resolution;
			column = std::clamp(column, 0, n - 1);
			row = std::clamp(row, 0, n - 1);
			return heights[static_cast<size_t>(row) * n + column];
		}

		float Terrain::LocalHeight(float x, float z) const {
			// A refined patch: its own grid
			if (!fine.empty()) {
				const int f = FineOf(MeshPatchAt(x, z));
				if (f >= 0) {
					return FineHeight(fine[f], x, z);
				}
			}
			const int n = settings.resolution;
			const float half = settings.size * 0.5f;
			const float fx = glm::clamp((x + half) / Spacing(), 0.0f, static_cast<float>(n - 1));
			const float fz = glm::clamp((z + half) / Spacing(), 0.0f, static_cast<float>(n - 1));
			const int c = std::min(static_cast<int>(fx), n - 2), r = std::min(static_cast<int>(fz), n - 2);
			const float tx = fx - c, tz = fz - r;
			const float grid = glm::mix(glm::mix(Height(c, r), Height(c + 1, r), tx), glm::mix(Height(c, r + 1), Height(c + 1, r + 1), tx), tz);
			return patches.empty() ? grid : grid + DetailOffset(x, z);
		}

		float Terrain::GridHeight(float column, float row) const {
			const int n = settings.resolution;
			column = glm::clamp(column, 0.0f, static_cast<float>(n - 1));
			row = glm::clamp(row, 0.0f, static_cast<float>(n - 1));
			const int c = std::min(static_cast<int>(column), n - 2), r = std::min(static_cast<int>(row), n - 2);
			const float tx = column - c, tz = row - r;
			return glm::mix(glm::mix(Height(c, r), Height(c + 1, r), tx), glm::mix(Height(c, r + 1), Height(c + 1, r + 1), tx), tz);
		}

		// --- Detail patches ---

		int Terrain::PatchAt(int chunkX, int chunkZ) const {
			const int chunks = DetailChunksPerSide();
			if (chunkX < 0 || chunkZ < 0 || chunkX >= chunks || chunkZ >= chunks || chunkPatch.empty()) {
				return -1;
			}
			return chunkPatch[static_cast<size_t>(chunkZ) * chunks + chunkX];
		}

		int Terrain::AddPatch(int chunkX, int chunkZ) {
			const int chunks = DetailChunksPerSide();
			if (chunkPatch.size() != static_cast<size_t>(chunks) * chunks) {
				chunkPatch.assign(static_cast<size_t>(chunks) * chunks, -1);
			}
			if (const int existing = PatchAt(chunkX, chunkZ); existing >= 0) {
				return existing;
			}
			const int cells = settings.resolution - 1;
			DetailPatch patch;
			patch.chunkX = chunkX;
			patch.chunkZ = chunkZ;
			patch.cellsX = std::min(TERRAIN_DETAIL_CHUNK_CELLS, cells - chunkX * TERRAIN_DETAIL_CHUNK_CELLS);
			patch.cellsZ = std::min(TERRAIN_DETAIL_CHUNK_CELLS, cells - chunkZ * TERRAIN_DETAIL_CHUNK_CELLS);
			const int v = DetailVerticesPerSide();
			patch.offsets.assign(static_cast<size_t>(v) * v, 0.0f);
			patch.dirtyRow0 = 0;
			patch.dirtyRow1 = v - 1;
			patches.push_back(std::move(patch));
			const int index = static_cast<int>(patches.size()) - 1;
			chunkPatch[static_cast<size_t>(chunkZ) * chunks + chunkX] = index;
			// The grid's own vertices under it now hide (and those around them: their triangles reach under it)
			const int r0 = chunkZ * TERRAIN_DETAIL_CHUNK_CELLS, r1 = r0 + patches.back().cellsZ;
			dirtyRow0 = std::min(dirtyRow0, std::max(r0 - 1, 0));
			dirtyRow1 = std::max(dirtyRow1, std::min(r1 + 1, settings.resolution - 1));
			return index;
		}

		void Terrain::ClearDetail() {
			patches.clear();
			chunkPatch.clear();
			detailUndo.clear();
			detailStroke = DetailRecord{};
			detailEntry.clear();
		}

		void Terrain::SetDetailFactor(int factor) {
			factor = std::clamp(factor, 1, 32);
			if (factor == settings.detailFactor) {
				return;
			}
			edits++;
			const bool had = !patches.empty();
			ClearUndo();
			ClearDetail();
			settings.detailFactor = factor;
			if (had) {
				MarkAllDirty(); // The grid's hidden vertices come back
			}
		}

		float Terrain::DetailOffset(float x, float z) const {
			const float half = settings.size * 0.5f;
			const int n = settings.resolution;
			const float fx = glm::clamp((x + half) / Spacing(), 0.0f, static_cast<float>(n - 1));
			const float fz = glm::clamp((z + half) / Spacing(), 0.0f, static_cast<float>(n - 1));
			const int chunks = DetailChunksPerSide();
			const int chunkX = std::min(static_cast<int>(fx) / TERRAIN_DETAIL_CHUNK_CELLS, chunks - 1);
			const int chunkZ = std::min(static_cast<int>(fz) / TERRAIN_DETAIL_CHUNK_CELLS, chunks - 1);
			const int index = PatchAt(chunkX, chunkZ);
			if (index < 0) {
				return 0.0f;
			}
			const DetailPatch& patch = patches[index];
			const int factor = std::max(settings.detailFactor, 1);
			const int v = DetailVerticesPerSide();
			const float px = (fx - chunkX * TERRAIN_DETAIL_CHUNK_CELLS) * factor;
			const float pz = (fz - chunkZ * TERRAIN_DETAIL_CHUNK_CELLS) * factor;
			const int i = std::clamp(static_cast<int>(px), 0, v - 2), j = std::clamp(static_cast<int>(pz), 0, v - 2);
			const float tx = glm::clamp(px - i, 0.0f, 1.0f), tz = glm::clamp(pz - j, 0.0f, 1.0f);
			auto at = [&](int a, int b) { return patch.offsets[static_cast<size_t>(b) * v + a]; };
			return settings.detailStrength * glm::mix(glm::mix(at(i, j), at(i + 1, j), tx), glm::mix(at(i, j + 1), at(i + 1, j + 1), tx), tz);
		}

		void Terrain::SetDetailStrength(float strength) {
			strength = std::clamp(strength, 0.0f, 10.0f);
			if (strength == settings.detailStrength) {
				return;
			}
			edits++;
			settings.detailStrength = strength;
			boundsValid = false;
			for (DetailPatch& patch : patches) {
				patch.dirtyRow0 = 0;
				patch.dirtyRow1 = DetailVerticesPerSide() - 1;
			}
		}

		bool Terrain::HiddenByDetail(int column, int row) const {
			if (patches.empty()) {
				return false;
			}
			const int chunks = DetailChunksPerSide();
			auto around = [&](int at, int* out) {
				int count = 0;
				const int chunk = std::min(at / TERRAIN_DETAIL_CHUNK_CELLS, chunks - 1);
				out[count++] = chunk;
				if (at % TERRAIN_DETAIL_CHUNK_CELLS == 0 && at > 0 && at / TERRAIN_DETAIL_CHUNK_CELLS < chunks) {
					out[count++] = at / TERRAIN_DETAIL_CHUNK_CELLS - 1; // On a chunk border: the chunk before too
				}
				return count;
			};
			int xs[2], zs[2];
			const int nx = around(column, xs), nz = around(row, zs);
			for (int a = 0; a < nx; a++) {
				for (int b = 0; b < nz; b++) {
					if (PatchAt(xs[a], zs[b]) < 0) {
						return false;
					}
				}
			}
			return true;
		}

		void Terrain::MarkDetailOver(int c0, int r0, int c1, int r1) {
			const int factor = std::max(settings.detailFactor, 1);
			const int v = DetailVerticesPerSide();
			for (DetailPatch& patch : patches) {
				const int pc0 = patch.chunkX * TERRAIN_DETAIL_CHUNK_CELLS, pr0 = patch.chunkZ * TERRAIN_DETAIL_CHUNK_CELLS;
				if (c1 < pc0 || c0 > pc0 + patch.cellsX || r1 < pr0 || r0 > pr0 + patch.cellsZ) {
					continue;
				}
				// The normals reach a point further
				patch.dirtyRow0 = std::min(patch.dirtyRow0, std::clamp((r0 - pr0 - 1) * factor, 0, v - 1));
				patch.dirtyRow1 = std::max(patch.dirtyRow1, std::clamp((r1 - pr0 + 1) * factor, 0, v - 1));
			}
		}

		void Terrain::BuildDetailRows(const DetailPatch& patch, int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices) const {
			const int v = DetailVerticesPerSide();
			const int factor = std::max(settings.detailFactor, 1);
			const float half = settings.size * 0.5f;
			const float s = Spacing();
			const float ds = DetailSpacing();
			const int lastI = patch.cellsX * factor, lastJ = patch.cellsZ * factor;
			vertices.clear();
			vertices.reserve(static_cast<size_t>(lastRow - firstRow + 1) * v);
			for (int row = firstRow; row <= lastRow; row++) {
				for (int column = 0; column < v; column++) {
					const int i = std::min(column, lastI), j = std::min(row, lastJ); // Folded past a smaller patch's cells
					const float gc = patch.chunkX * TERRAIN_DETAIL_CHUNK_CELLS + static_cast<float>(i) / factor;
					const float gr = patch.chunkZ * TERRAIN_DETAIL_CHUNK_CELLS + static_cast<float>(j) / factor;
					const float x = -half + gc * s, z = -half + gr * s;
					Fox::Graphics::Vulkan::Vertex vertex{};
					vertex.position[0] = x;
					vertex.position[1] = GridHeight(gc, gr) + settings.detailStrength * patch.offsets[static_cast<size_t>(j) * v + i];
					vertex.position[2] = z;
					vertex.position[3] = 1.0f;
					// Central differences of the whole surface (across into the neighbouring patches)
					const float left = LocalHeight(x - ds, z), right = LocalHeight(x + ds, z);
					const float down = LocalHeight(x, z - ds), up = LocalHeight(x, z + ds);
					const glm::vec3 normal = glm::normalize(glm::vec3((left - right) / (2.0f * ds), 1.0f, (down - up) / (2.0f * ds)));
					const glm::vec3 tangent = glm::normalize(glm::vec3(1.0f, (right - left) / (2.0f * ds), 0.0f));
					for (int c = 0; c < 3; c++) {
						vertex.normal[c] = normal[c];
						vertex.tangent[c] = tangent[c];
					}
					vertex.tangent[3] = 1.0f;
					vertex.uv[0] = (x + half) / settings.size;
					vertex.uv[1] = (z + half) / settings.size;
					vertices.push_back(vertex);
				}
			}
		}

		void Terrain::BuildDetailIndices(std::vector<uint32_t>& indices) const {
			const int v = DetailVerticesPerSide();
			indices.clear();
			indices.reserve(static_cast<size_t>(v - 1) * (v - 1) * 6);
			for (int row = 0; row < v - 1; row++) {
				for (int column = 0; column < v - 1; column++) {
					const uint32_t a = static_cast<uint32_t>(row * v + column), b = a + 1, c = a + v, d = c + 1;
					if ((row + column) % 2 == 0) {
						indices.insert(indices.end(), { a, c, b, b, c, d });
					}
					else {
						indices.insert(indices.end(), { a, c, d, a, d, b });
					}
				}
			}
		}

		bool Terrain::TakeDirtyDetail(DetailPatch& patch, int& firstRow, int& lastRow) {
			if (patch.dirtyRow0 > patch.dirtyRow1) {
				return false;
			}
			firstRow = patch.dirtyRow0;
			lastRow = patch.dirtyRow1;
			patch.dirtyRow0 = INT32_MAX;
			patch.dirtyRow1 = -1;
			return true;
		}

		namespace {
			const uint32_t DETAIL_MAGIC = 0x44584F46; // "FOXD"
		}

		bool Terrain::SaveDetail(const std::string& path, std::string& error) const {
			std::ofstream out(path, std::ios::binary);
			if (!out) {
				error = "Cannot write " + path;
				return false;
			}
			const int32_t header[5] = { settings.resolution, TERRAIN_DETAIL_CHUNK_CELLS, settings.detailFactor, DetailVerticesPerSide(),
				static_cast<int32_t>(patches.size()) };
			out.write(reinterpret_cast<const char*>(&DETAIL_MAGIC), sizeof(DETAIL_MAGIC));
			out.write(reinterpret_cast<const char*>(header), sizeof(header));
			for (const DetailPatch& patch : patches) {
				const int32_t at[2] = { patch.chunkX, patch.chunkZ };
				out.write(reinterpret_cast<const char*>(at), sizeof(at));
				out.write(reinterpret_cast<const char*>(patch.offsets.data()), static_cast<std::streamsize>(patch.offsets.size() * sizeof(float)));
			}
			return static_cast<bool>(out);
		}

		bool Terrain::LoadDetail(const std::string& path, std::string& error) {
			ClearDetail();
			std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(path)), std::ios::binary);
			uint32_t magic = 0;
			int32_t header[5] = {};
			in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
			in.read(reinterpret_cast<char*>(header), sizeof(header));
			if (!in || magic != DETAIL_MAGIC) {
				error = "Not a terrain detail file: " + path;
				return false;
			}
			if (header[0] != settings.resolution || header[1] != TERRAIN_DETAIL_CHUNK_CELLS || header[2] != settings.detailFactor
				|| header[3] != DetailVerticesPerSide() || header[4] < 0) {
				return true; // Of another grid (changed by hand): the relief is not used
			}
			const int chunks = DetailChunksPerSide();
			for (int k = 0; k < header[4]; k++) {
				int32_t at[2] = {};
				in.read(reinterpret_cast<char*>(at), sizeof(at));
				if (!in || at[0] < 0 || at[1] < 0 || at[0] >= chunks || at[1] >= chunks) {
					error = "Damaged terrain detail file: " + path;
					ClearDetail();
					return false;
				}
				DetailPatch& patch = patches[AddPatch(at[0], at[1])];
				in.read(reinterpret_cast<char*>(patch.offsets.data()), static_cast<std::streamsize>(patch.offsets.size() * sizeof(float)));
			}
			if (!in) {
				error = "Damaged terrain detail file: " + path;
				ClearDetail();
				return false;
			}
			MarkAllDirty();
			return true;
		}

		bool Terrain::HeightAt(float x, float z, float& y) const {
			if (!IsCreated()) {
				return false;
			}
			const float half = settings.size * 0.5f;
			const float lx = x - settings.position.x, lz = z - settings.position.z;
			if (std::abs(lx) > half || std::abs(lz) > half) {
				return false;
			}
			y = settings.position.y + LocalHeight(lx, lz);
			return true;
		}

		bool Terrain::LayerWeightAt(float x, float z, int layer, float& weight) const {
			if (!IsCreated() || layer < 0 || layer / TERRAIN_LAYERS_PER_MAP >= static_cast<int>(blend.size())) {
				return false;
			}
			const float half = settings.size * 0.5f;
			const float lx = x - settings.position.x, lz = z - settings.position.z;
			if (std::abs(lx) > half || std::abs(lz) > half) {
				return false;
			}
			const int resolution = settings.blendResolution;
			const int column = std::clamp(static_cast<int>((lx + half) / settings.size * resolution), 0, resolution - 1);
			const int row = std::clamp(static_cast<int>((lz + half) / settings.size * resolution), 0, resolution - 1);
			weight = blend[layer / TERRAIN_LAYERS_PER_MAP][static_cast<size_t>(row) * resolution + column][layer % TERRAIN_LAYERS_PER_MAP];
			return true;
		}

		glm::vec3 Terrain::AverageColor(const std::string& path) {
			static std::mutex mutex;
			static std::unordered_map<std::string, glm::vec3> cache;
			std::lock_guard lock(mutex);
			if (const auto it = cache.find(path); it != cache.end()) {
				return it->second;
			}
			glm::dvec3 sum(0.0);
			size_t count = 0;
			int width = 0, height = 0, channels = 0;
			if (stbi_uc* pixels = stbi_load(Fox::Core::Project::Resolve(path).c_str(), &width, &height, &channels, STBI_rgb)) {
				auto linear = [](stbi_uc v) {
					const double c = v / 255.0;
					return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
				};
				const int step = std::max(1, std::min(width, height) / 256);
				for (int y = 0; y < height; y += step) {
					for (int x = 0; x < width; x += step) {
						const stbi_uc* p = pixels + (static_cast<size_t>(y) * width + x) * 3;
						sum += glm::dvec3(linear(p[0]), linear(p[1]), linear(p[2]));
						count++;
					}
				}
				stbi_image_free(pixels);
			}
			const glm::vec3 average = count > 0 ? glm::vec3(sum / static_cast<double>(count)) : glm::vec3(0.0f);
			cache[path] = average;
			return average;
		}

		std::vector<Terrain::GlowTriangle> Terrain::GlowTriangles(const std::vector<glm::vec3>& layerGlow, size_t maxTriangles) const {
			std::vector<GlowTriangle> triangles;
			if (!IsCreated() || blend.empty()) {
				return triangles;
			}
			std::vector<int> glowing;
			for (size_t l = 0; l < layerGlow.size() && static_cast<int>(l) < settings.LayerCount(); l++) {
				if (glm::dot(layerGlow[l], glm::vec3(1.0f)) > 0.0f && l / TERRAIN_LAYERS_PER_MAP < blend.size()) {
					glowing.push_back(static_cast<int>(l));
				}
			}
			if (glowing.empty()) {
				return triangles;
			}

			// Each grid cell's emission: the glowing layers' by their share of the paint at four points in it
			const int n = settings.resolution;
			const int cells = n - 1;
			const int m = settings.blendResolution;
			auto weightAt = [&](int layer, float u, float v) {
				const int x = std::clamp(static_cast<int>(u * m), 0, m - 1), y = std::clamp(static_cast<int>(v * m), 0, m - 1);
				return blend[layer / TERRAIN_LAYERS_PER_MAP][static_cast<size_t>(y) * m + x][layer % TERRAIN_LAYERS_PER_MAP];
			};
			auto totalAt = [&](float u, float v) {
				const int x = std::clamp(static_cast<int>(u * m), 0, m - 1), y = std::clamp(static_cast<int>(v * m), 0, m - 1);
				float sum = 0.0f;
				for (const auto& map : blend) {
					const glm::vec4& w = map[static_cast<size_t>(y) * m + x];
					sum += w.x + w.y + w.z + w.w;
				}
				return sum;
			};
			std::vector<glm::vec3> cellGlow(static_cast<size_t>(cells) * cells, glm::vec3(0.0f));
			size_t glowingCells = 0;
			for (int r = 0; r < cells; r++) {
				for (int c = 0; c < cells; c++) {
					glm::vec3 sum(0.0f);
					for (int k = 0; k < 4; k++) {
						const float u = (c + 0.25f + 0.5f * (k & 1)) / cells, v = (r + 0.25f + 0.5f * (k >> 1)) / cells;
						const float total = totalAt(u, v);
						if (total <= 0.0f) continue;
						for (int layer : glowing) {
							sum += layerGlow[layer] * (weightAt(layer, u, v) / total);
						}
					}
					cellGlow[static_cast<size_t>(r) * cells + c] = sum * 0.25f;
					if (glm::dot(sum, glm::vec3(1.0f)) > 1e-4f) glowingCells++;
				}
			}
			if (glowingCells == 0) {
				return triangles;
			}

			// Blocks of cells, as large as needed to stay within the budget (two triangles a block)
			int block = 1;
			auto countBlocks = [&](int size) {
				size_t count = 0;
				for (int r = 0; r < cells; r += size) {
					for (int c = 0; c < cells; c += size) {
						bool any = false;
						for (int j = r; j < std::min(r + size, cells) && !any; j++)
							for (int i = c; i < std::min(c + size, cells) && !any; i++)
								any = glm::dot(cellGlow[static_cast<size_t>(j) * cells + i], glm::vec3(1.0f)) > 1e-4f;
						count += any ? 1 : 0;
					}
				}
				return count;
			};
			while (block < cells && countBlocks(block) * 2 > maxTriangles) {
				block *= 2;
			}

			// Above the baked relief, so that the ground under a light does not hide it
			float lift = 0.02f;
			for (const DetailPatch& patch : patches) {
				for (float offset : patch.offsets) lift = std::max(lift, offset * settings.detailStrength + 0.02f);
			}
			const float half = settings.size * 0.5f, s = Spacing();
			for (int r = 0; r < cells; r += block) {
				for (int c = 0; c < cells; c += block) {
					const int c1 = std::min(c + block, cells), r1 = std::min(r + block, cells);
					glm::vec3 sum(0.0f);
					for (int j = r; j < r1; j++)
						for (int i = c; i < c1; i++)
							sum += cellGlow[static_cast<size_t>(j) * cells + i];
					if (glm::dot(sum, glm::vec3(1.0f)) <= 1e-4f) continue;
					const glm::vec3 emission = sum / static_cast<float>((c1 - c) * (r1 - r)); // The same power over the block
					auto corner = [&](int i, int j) { return glm::vec3(-half + i * s, Height(i, j) + lift, -half + j * s); };
					const glm::vec3 a = corner(c, r), b = corner(c1, r), d = corner(c, r1), e = corner(c1, r1);
					// First edge along z, second along x: the normal (their cross product) faces up
					triangles.push_back({ { a, d, b }, emission });
					triangles.push_back({ { e, b, d }, emission });
				}
			}
			return triangles;
		}

		void Terrain::HeightBounds() const {
			if (boundsValid) {
				return;
			}
			const auto [low, high] = std::minmax_element(heights.begin(), heights.end());
			minHeight = *low;
			maxHeight = *high;
			// The detail patches reach above and below the grid
			float detailLow = 0.0f, detailHigh = 0.0f;
			for (const DetailPatch& patch : patches) {
				const auto [a, b] = std::minmax_element(patch.offsets.begin(), patch.offsets.end());
				detailLow = std::min(detailLow, *a);
				detailHigh = std::max(detailHigh, *b);
			}
			const float strength = settings.detailStrength;
			minHeight += std::min(detailLow * strength, detailHigh * strength);
			maxHeight += std::max(detailLow * strength, detailHigh * strength);
			for (const FinePatch& patch : fine) {
				const auto [a, b] = std::minmax_element(patch.heights.begin(), patch.heights.end());
				minHeight = std::min(minHeight, *a);
				maxHeight = std::max(maxHeight, *b);
			}
			boundsValid = true;
		}

		bool Terrain::Raycast(const glm::vec3& worldOrigin, const glm::vec3& direction, glm::vec3& hit) const {
			if (!IsCreated() || glm::dot(direction, direction) < 1e-12f) {
				return false;
			}
			HeightBounds();
			const glm::vec3 origin = worldOrigin - settings.position;
			const glm::vec3 d = glm::normalize(direction);
			const float half = settings.size * 0.5f;

			// The part of the ray inside the terrain's bounding box
			const glm::vec3 boxMin(-half, minHeight - 0.01f, -half), boxMax(half, maxHeight + 0.01f, half);
			float tNear = 0.0f, tFar = 1e6f;
			for (int axis = 0; axis < 3; axis++) {
				if (std::abs(d[axis]) < 1e-9f) {
					if (origin[axis] < boxMin[axis] || origin[axis] > boxMax[axis]) {
						return false;
					}
					continue;
				}
				float t0 = (boxMin[axis] - origin[axis]) / d[axis];
				float t1 = (boxMax[axis] - origin[axis]) / d[axis];
				if (t0 > t1) std::swap(t0, t1);
				tNear = std::max(tNear, t0);
				tFar = std::min(tFar, t1);
			}
			if (tNear > tFar) {
				return false;
			}

			// March in steps of half a grid cell until the ray is below the surface, then bisect
			auto above = [&](float t) {
				const glm::vec3 p = origin + d * t;
				return p.y - LocalHeight(p.x, p.z);
			};
			const float step = Spacing() * 0.5f;
			float previousT = tNear;
			float previous = above(tNear);
			if (previous < 0.0f) {
				return false; // Starts below the ground
			}
			for (float t = tNear + step; t <= tFar + step; t += step) {
				const float current = above(std::min(t, tFar));
				if (current <= 0.0f) {
					float a = previousT, b = std::min(t, tFar);
					for (int i = 0; i < 16; i++) {
						const float m = 0.5f * (a + b);
						(above(m) > 0.0f ? a : b) = m;
					}
					hit = settings.position + origin + d * b;
					return true;
				}
				previousT = std::min(t, tFar);
				previous = current;
			}
			return false;
		}

		// --- Mesh ---

		Fox::Graphics::Vulkan::Vertex Terrain::MakeVertex(int column, int row) const {
			const int n = settings.resolution;
			const float s = Spacing();
			const float half = settings.size * 0.5f;

			Fox::Graphics::Vulkan::Vertex vertex{};
			vertex.position[0] = -half + column * s;
			// Under detail patches all round, far below them: they show the ground there (the grid keeps its triangles,
			// so it does not have to be rebuilt as patches come)
			vertex.position[1] = Height(column, row) - (HiddenByDetail(column, row) ? 20.0f : 0.0f);
			vertex.position[2] = -half + row * s;
			vertex.position[3] = 1.0f;

			// Central differences (one sided at the edges)
			const float left = Height(column - 1, row), right = Height(column + 1, row);
			const float down = Height(column, row - 1), up = Height(column, row + 1);
			const float dx = s * static_cast<float>(std::min(column + 1, n - 1) - std::max(column - 1, 0));
			const float dz = s * static_cast<float>(std::min(row + 1, n - 1) - std::max(row - 1, 0));
			const glm::vec3 normal = glm::normalize(glm::vec3((left - right) / dx, 1.0f, (down - up) / dz));
			const glm::vec3 tangent = glm::normalize(glm::vec3(1.0f, (right - left) / dx, 0.0f));
			for (int c = 0; c < 3; c++) {
				vertex.normal[c] = normal[c];
				vertex.tangent[c] = tangent[c];
			}
			vertex.tangent[3] = 1.0f;

			// The blend map covers the terrain once; the layer textures are projected from the position instead
			vertex.uv[0] = static_cast<float>(column) / (n - 1);
			vertex.uv[1] = static_cast<float>(row) / (n - 1);
			return vertex;
		}

		void Terrain::BuildRows(int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
			int firstColumn, int lastColumn) const {
			const int n = settings.resolution;
			if (lastColumn < 0) {
				lastColumn = n - 1;
			}
			vertices.clear();
			vertices.reserve(static_cast<size_t>(lastRow - firstRow + 1) * (lastColumn - firstColumn + 1));
			for (int row = firstRow; row <= lastRow; row++) {
				for (int column = firstColumn; column <= lastColumn; column++) {
					vertices.push_back(MakeVertex(column, row));
				}
			}
		}

		void Terrain::BuildMesh(std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const {
			const int n = settings.resolution;
			BuildRows(0, n - 1, vertices);
			BuildGridIndices(0, 0, n - 1, n - 1, indices);
		}

		void Terrain::BuildMeshPatch(int patch, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const {
			int c0, r0, c1, r1;
			MeshPatchRange(patch, c0, r0, c1, r1);
			BuildRows(r0, r1, vertices, c0, c1);
			BuildGridIndices(c0, r0, c1, r1, indices);
		}

		void Terrain::BuildGridIndices(int c0, int r0, int c1, int r1, std::vector<uint32_t>& indices) const {
			const int w = c1 - c0 + 1;
			indices.clear();
			indices.reserve(static_cast<size_t>(c1 - c0) * (r1 - r0) * 6);
			for (int row = r0; row < r1; row++) {
				for (int column = c0; column < c1; column++) {
					const uint32_t a = static_cast<uint32_t>((row - r0) * w + column - c0); // (x, z)
					const uint32_t b = a + 1;                                               // (x + 1, z)
					const uint32_t c = a + w;                                               // (x, z + 1)
					const uint32_t d = c + 1;                                               // (x + 1, z + 1)
					// Counter-clockwise from above. The diagonal alternates (by the whole grid's parity, so patches
					// match the single mesh), so slopes look the same in every direction.
					if ((row + column) % 2 == 0) {
						indices.insert(indices.end(), { a, c, b, b, c, d });
					}
					else {
						indices.insert(indices.end(), { a, c, d, a, d, b });
					}
				}
			}
		}

		// --- Brushes ---

		void Terrain::BeginStroke(const glm::vec3& point) {
			strokeHeight = point.y - settings.position.y;
			if (recording) {
				EndStroke(); // A stroke whose release was missed
			}
			stroke = StrokeRecord{};
			stroke.maps = blend.size();
			heightEntry.assign(heights.size(), 0u);
			blendEntry.assign(blend.empty() ? 0 : blend[0].size(), 0u);
			detailStroke = DetailRecord{};
			detailEntry.assign(patches.size(), {});
			fineStroke = DetailRecord{};
			fineEntry.assign(fine.size(), {});
			recording = true;
		}

		void Terrain::EndStroke() {
			if (!recording) {
				return;
			}
			recording = false;
			if (!stroke.heightIndex.empty() || !stroke.blendIndex.empty() || !detailStroke.patch.empty() || !fineStroke.patch.empty()) {
				undo.push_back(std::move(stroke));
				detailUndo.push_back(std::move(detailStroke));
				fineUndo.push_back(std::move(fineStroke));
				// The oldest go first: past UNDO_STROKES strokes, or a quarter of a gigabyte of records
				size_t bytes = 0;
				for (const StrokeRecord& record : undo) bytes += record.Bytes();
				while (undo.size() > 1 && (undo.size() > static_cast<size_t>(UNDO_STROKES) || bytes > (256u << 20))) {
					bytes -= undo.front().Bytes();
					undo.erase(undo.begin());
					if (!detailUndo.empty()) detailUndo.erase(detailUndo.begin());
					if (!fineUndo.empty()) fineUndo.erase(fineUndo.begin());
				}
			}
			stroke = StrokeRecord{};
			detailStroke = DetailRecord{};
			detailEntry.clear();
			fineStroke = DetailRecord{};
			fineEntry.clear();
			heightEntry.clear();
			heightEntry.shrink_to_fit();
			blendEntry.clear();
			blendEntry.shrink_to_fit();
		}

		void Terrain::ClearUndo() {
			undo.clear();
			detailUndo.clear();
			fineUndo.clear();
			fineStroke = DetailRecord{};
			fineEntry.clear();
			detailStroke = DetailRecord{};
			detailEntry.clear();
			recording = false;
			stroke = StrokeRecord{};
			heightEntry.clear();
			blendEntry.clear();
		}

		void Terrain::RecordHeight(size_t index) {
			if (!recording || index >= heightEntry.size() || heightEntry[index] != 0) {
				return;
			}
			stroke.heightIndex.push_back(static_cast<uint32_t>(index));
			stroke.heightBefore.push_back(heights[index]);
			heightEntry[index] = static_cast<uint32_t>(stroke.heightIndex.size());
		}

		void Terrain::RecordDetail(size_t patch, size_t point) {
			if (!recording) {
				return;
			}
			if (detailEntry.size() < patches.size()) {
				detailEntry.resize(patches.size());
			}
			std::vector<uint32_t>& entries = detailEntry[patch];
			if (entries.empty()) {
				entries.assign(patches[patch].offsets.size(), 0u);
			}
			if (entries[point] != 0) {
				return;
			}
			detailStroke.patch.push_back(static_cast<uint32_t>(patch));
			detailStroke.point.push_back(static_cast<uint32_t>(point));
			detailStroke.before.push_back(patches[patch].offsets[point]);
			entries[point] = static_cast<uint32_t>(detailStroke.patch.size());
		}

		void Terrain::RecordBlend(size_t texel) {
			if (!recording || texel >= blendEntry.size() || blendEntry[texel] != 0 || blend.size() != stroke.maps) {
				return;
			}
			stroke.blendIndex.push_back(static_cast<uint32_t>(texel));
			for (const std::vector<glm::vec4>& map : blend) {
				stroke.blendBefore.push_back(map[texel]);
			}
			blendEntry[texel] = static_cast<uint32_t>(stroke.blendIndex.size());
		}

		float Terrain::StrokeStartWeight(size_t texel, int layer) const {
			const size_t map = static_cast<size_t>(layer / TERRAIN_LAYERS_PER_MAP);
			const int channel = layer % TERRAIN_LAYERS_PER_MAP;
			if (map >= blend.size() || texel >= blend[map].size()) {
				return 0.0f;
			}
			if (recording && texel < blendEntry.size() && blendEntry[texel] != 0 && map < stroke.maps) {
				return stroke.blendBefore[static_cast<size_t>(blendEntry[texel] - 1) * stroke.maps + map][channel];
			}
			return blend[map][texel][channel];
		}

		bool Terrain::Undo() {
			if (recording) {
				EndStroke();
			}
			if (undo.empty()) {
				return false;
			}
			const StrokeRecord record = std::move(undo.back());
			undo.pop_back();
			edits++;
			if (!detailUndo.empty()) {
				const DetailRecord detail = std::move(detailUndo.back());
				detailUndo.pop_back();
				const int v = DetailVerticesPerSide();
				for (size_t i = 0; i < detail.patch.size(); i++) {
					if (detail.patch[i] >= patches.size()) continue;
					DetailPatch& patch = patches[detail.patch[i]];
					if (detail.point[i] >= patch.offsets.size()) continue;
					patch.offsets[detail.point[i]] = detail.before[i];
					const int row = static_cast<int>(detail.point[i] / v);
					patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(row - 1, 0));
					patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(row + 1, v - 1));
				}
			}
			if (!fineUndo.empty()) {
				const DetailRecord refined = std::move(fineUndo.back());
				fineUndo.pop_back();
				for (size_t i = 0; i < refined.patch.size(); i++) {
					if (refined.patch[i] >= fine.size()) continue;
					FinePatch& patch = fine[refined.patch[i]];
					if (refined.point[i] >= patch.heights.size()) continue;
					patch.heights[refined.point[i]] = refined.before[i];
					const int row = static_cast<int>(refined.point[i] / patch.columns);
					patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(row - 1, 0));
					patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(row + 1, patch.rows - 1));
				}
				if (!refined.patch.empty()) boundsValid = false;
			}
			const int n = settings.resolution;
			for (size_t i = 0; i < record.heightIndex.size(); i++) {
				const uint32_t index = record.heightIndex[i];
				if (index >= heights.size()) continue;
				heights[index] = record.heightBefore[i];
				const int row = static_cast<int>(index / n);
				dirtyRow0 = std::min(dirtyRow0, std::max(row - 1, 0));
				dirtyRow1 = std::max(dirtyRow1, std::min(row + 1, n - 1));
			}
			if (!record.heightIndex.empty()) {
				boundsValid = false;
				if (!patches.empty()) {
					MarkDetailOver(0, dirtyRow0, n - 1, dirtyRow1); // The grid under them changed
				}
			}
			if (record.maps == blend.size()) {
				const int m = settings.blendResolution;
				for (size_t i = 0; i < record.blendIndex.size(); i++) {
					const uint32_t texel = record.blendIndex[i];
					if (blend.empty() || texel >= blend[0].size()) continue;
					for (size_t map = 0; map < blend.size(); map++) {
						blend[map][texel] = record.blendBefore[i * record.maps + map];
					}
					const int x = static_cast<int>(texel % m), y = static_cast<int>(texel / m);
					dirtyX0 = std::min(dirtyX0, x);
					dirtyY0 = std::min(dirtyY0, y);
					dirtyX1 = std::max(dirtyX1, x + 1);
					dirtyY1 = std::max(dirtyY1, y + 1);
				}
			}
			return true;
		}

		void Terrain::ApplyBrush(const TerrainBrush& brush, const glm::vec3& point, float deltaTime, const GrayImage* bakeHeight) {
			if (!IsCreated() || brush.radius <= 0.0f || deltaTime <= 0.0f) {
				return;
			}
			edits++;
			const float half = settings.size * 0.5f;
			const glm::vec2 center(point.x - settings.position.x, point.z - settings.position.z);
			// A selected patch: the brush works on it alone (its refined grid, or the main grid's points inside it)
			const bool selected = SelectionValid();
			const glm::vec4 clip = selected ? PatchRect(selectedPatch) : glm::vec4(-1e30f, -1e30f, 1e30f, 1e30f);
			const int selectedFine = selected ? FineOf(selectedPatch) : -1;
			auto inClip = [&](const glm::vec2& p) { return p.x >= clip.x - 1e-4f && p.y >= clip.y - 1e-4f && p.x <= clip.z + 1e-4f && p.y <= clip.w + 1e-4f; };
			// The refined patches the brush reaches (only the selected one while one is)
			std::vector<int> fineTouched;
			for (int f = 0; f < static_cast<int>(fine.size()); f++) {
				if (selected && f != selectedFine) continue;
				const glm::vec4 r = PatchRect(fine[f].patch);
				const glm::vec2 closest = glm::clamp(center, glm::vec2(r.x, r.y), glm::vec2(r.z, r.w));
				if (glm::length(closest - center) < brush.radius) fineTouched.push_back(f);
			}
			auto markFine = [&](int f, int row0, int row1) {
				FinePatch& patch = fine[f];
				patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(row0 - 1, 0));
				patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(row1 + 1, patch.rows - 1));
				boundsValid = false;
			};

			if (brush.mode == TerrainBrushMode::Paint) {
				const int paintedLayer = std::clamp(brush.layer, 0, settings.LayerCount() - 1);
				// Baking first: the vertices read the layer's weight from before the stroke (StrokeStartWeight)
				if (brush.bakeDisplacement && bakeHeight && bakeHeight->width > 0 && bakeHeight->height > 0) {
					for (int f : fineTouched) {
						int row0, row1;
						if (BakeView(brush, center, deltaTime, *bakeHeight, paintedLayer, FineView(f), row0, row1)) markFine(f, row0, row1);
					}
					if (selectedFine < 0) {
						if (HasDetail()) {
							BakeDetail(brush, center, deltaTime, *bakeHeight, paintedLayer, clip); // Into detail patches, finer than the grid
						}
						else {
							HeightView grid = GridView();
							grid.clip = clip;
							int row0, row1;
							if (BakeView(brush, center, deltaTime, *bakeHeight, paintedLayer, grid, row0, row1)) {
								dirtyRow0 = std::min(dirtyRow0, std::max(row0 - 1, 0));
								dirtyRow1 = std::max(dirtyRow1, std::min(row1 + 1, settings.resolution - 1));
								boundsValid = false;
							}
						}
					}
				}
				const int m = settings.blendResolution;
				const float texel = settings.size / m;
				const int x0 = std::max(static_cast<int>(std::floor((center.x - brush.radius + half) / texel)), 0);
				const int x1 = std::min(static_cast<int>(std::ceil((center.x + brush.radius + half) / texel)), m - 1);
				const int y0 = std::max(static_cast<int>(std::floor((center.y - brush.radius + half) / texel)), 0);
				const int y1 = std::min(static_cast<int>(std::ceil((center.y + brush.radius + half) / texel)), m - 1);
				const int layer = std::clamp(brush.layer, 0, settings.LayerCount() - 1);
				const int targetMap = layer / TERRAIN_LAYERS_PER_MAP;
				glm::vec4 target(0.0f);
				target[layer % TERRAIN_LAYERS_PER_MAP] = 1.0f;
				const size_t maps = blend.size();
				bool changed = false;
				for (int y = y0; y <= y1; y++) {
					for (int x = x0; x <= x1; x++) {
						const glm::vec2 p(-half + (x + 0.5f) * texel, -half + (y + 0.5f) * texel);
						const float d = glm::length(p - center) / brush.radius;
						if (d >= 1.0f || !inClip(p)) {
							continue;
						}
						// Towards the layer, the others fading in proportion: the weights keep summing to 1
						const float amount = 1.0f - std::exp(-brush.strength * deltaTime * Falloff(d, brush.hardness));
						const size_t texel = static_cast<size_t>(y) * m + x;
						RecordBlend(texel);
						for (size_t map = 0; map < maps; map++) {
							glm::vec4& weights = blend[map][texel];
							weights = glm::mix(weights, static_cast<int>(map) == targetMap ? target : glm::vec4(0.0f), amount);
						}
						changed = true;
					}
				}
				if (changed) {
					dirtyX0 = std::min(dirtyX0, x0);
					dirtyY0 = std::min(dirtyY0, y0);
					dirtyX1 = std::max(dirtyX1, x1 + 1);
					dirtyY1 = std::max(dirtyY1, y1 + 1);
				}
				return;
			}

			// Sculpting: the refined patches it reaches at their own spacing, and the main grid (unless the selected
			// patch is refined: then only it)
			for (int f : fineTouched) {
				int row0, row1;
				if (SculptView(brush, center, deltaTime, FineView(f), row0, row1)) markFine(f, row0, row1);
			}
			if (selectedFine >= 0) {
				return;
			}
			HeightView grid = GridView();
			grid.clip = clip;
			int row0, row1;
			if (SculptView(brush, center, deltaTime, grid, row0, row1)) {
				// Normals of the neighbouring rows change too
				const int n = settings.resolution;
				dirtyRow0 = std::min(dirtyRow0, std::max(row0 - 1, 0));
				dirtyRow1 = std::max(dirtyRow1, std::min(row1 + 1, n - 1));
				boundsValid = false;
				const float s = Spacing();
				const int c0 = std::max(static_cast<int>(std::floor((center.x - brush.radius + half) / s)), 0);
				const int c1 = std::min(static_cast<int>(std::ceil((center.x + brush.radius + half) / s)), n - 1);
				MarkDetailOver(c0, row0, c1, row1); // Patches ride on the grid
			}
		}

		namespace {
			// Smooth noise in 0..1 (value noise on a lattice, smoothstep between)
			float PathNoise(glm::vec2 p, uint32_t seed) {
				auto hash = [seed](int x, int y) {
					uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + seed * 2246822519u;
					h = (h ^ (h >> 13)) * 1274126177u;
					return static_cast<float>((h ^ (h >> 16)) & 0xFFFFu) / 65535.0f;
				};
				const glm::vec2 cell = glm::floor(p);
				const glm::vec2 f = p - cell;
				const glm::vec2 u = f * f * (3.0f - 2.0f * f);
				const int x = static_cast<int>(cell.x), y = static_cast<int>(cell.y);
				return glm::mix(glm::mix(hash(x, y), hash(x + 1, y), u.x), glm::mix(hash(x, y + 1), hash(x + 1, y + 1), u.x), u.y);
			}

			// The nearest point of a path's centre line to points on the ground, its segments in buckets of a grid
			class PathNearest {
			public:
				PathNearest(const TerrainPathShape& path, float reach) : centre(path.centre) {
					const size_t n = centre.size();
					segments = path.closed && n > 2 ? n : n - 1;
					along.assign(n + 1, 0.0f);
					for (size_t i = 0; i < segments; i++) {
						along[i + 1] = along[i] + glm::length(Xz(Next(i)) - Xz(centre[i]));
					}
					lo = hi = Xz(centre[0]);
					for (const glm::vec3& c : centre) {
						lo = glm::min(lo, Xz(c));
						hi = glm::max(hi, Xz(c));
					}
					lo -= reach;
					hi += reach;
					cell = std::max(reach, 1.0f);
					columns = std::max(static_cast<int>(std::ceil((hi.x - lo.x) / cell)), 1);
					rows = std::max(static_cast<int>(std::ceil((hi.y - lo.y) / cell)), 1);
					buckets.assign(static_cast<size_t>(columns) * rows, {});
					for (size_t i = 0; i < segments; i++) {
						const glm::vec2 a = Xz(centre[i]), b = Xz(Next(i));
						const glm::ivec2 c0 = CellOf(glm::min(a, b) - reach), c1 = CellOf(glm::max(a, b) + reach);
						for (int r = c0.y; r <= c1.y; r++) {
							for (int c = c0.x; c <= c1.x; c++) {
								buckets[static_cast<size_t>(r) * columns + c].push_back(static_cast<uint32_t>(i));
							}
						}
					}
				}

				// The rectangle (min x, min z, max x, max z) it reaches
				glm::vec4 Bounds() const { return glm::vec4(lo.x, lo.y, hi.x, hi.y); }

				// Distance to the centre line, its height there and how far along it
				bool Find(glm::vec2 p, float& distance, float& height, float& at, float* side = nullptr) const {
					if (p.x < lo.x || p.y < lo.y || p.x > hi.x || p.y > hi.y) {
						return false;
					}
					const glm::ivec2 c = CellOf(p);
					const std::vector<uint32_t>& bucket = buckets[static_cast<size_t>(c.y) * columns + c.x];
					float best = 1e30f;
					for (uint32_t i : bucket) {
						const glm::vec2 a = Xz(centre[i]), b = Xz(Next(i));
						const glm::vec2 ab = b - a;
						const float t = glm::clamp(glm::dot(p - a, ab) / std::max(glm::dot(ab, ab), 1e-8f), 0.0f, 1.0f);
						const float d2 = glm::dot(p - a - ab * t, p - a - ab * t);
						if (d2 < best) {
							best = d2;
							height = glm::mix(centre[i].y, Next(i).y, t);
							at = glm::mix(along[i], along[i + 1], t);
							if (side) *side = ab.x * (p.y - a.y) - ab.y * (p.x - a.x) >= 0.0f ? 1.0f : -1.0f;
						}
					}
					distance = std::sqrt(best);
					return !bucket.empty();
				}

			private:
				const std::vector<glm::vec3>& centre;
				size_t segments = 0;
				std::vector<float> along;
				glm::vec2 lo{ 0.0f }, hi{ 0.0f };
				float cell = 1.0f;
				int columns = 1, rows = 1;
				std::vector<std::vector<uint32_t>> buckets;

				static glm::vec2 Xz(const glm::vec3& p) { return glm::vec2(p.x, p.z); }
				const glm::vec3& Next(size_t i) const { return centre[(i + 1) % centre.size()]; }
				glm::ivec2 CellOf(glm::vec2 p) const {
					return glm::ivec2(std::clamp(static_cast<int>((p.x - lo.x) / cell), 0, columns - 1), std::clamp(static_cast<int>((p.y - lo.y) / cell), 0, rows - 1));
				}
			};
		}

		void Terrain::ApplyPath(const TerrainPathShape& path) {
			if (!IsCreated() || path.centre.size() < 2 || path.halfWidth <= 0.0f) {
				return;
			}
			edits++;
			const float half = settings.size * 0.5f;
			const float shoulder = std::max(path.shoulder, 0.0f);
			const float softness = std::max(path.edgeSoftness, 0.01f);
			const float raggedness = glm::clamp(path.edgeNoise, 0.0f, 1.0f) * 0.4f;
			// The paint's edge wanders out to this far
			const float paintReach = path.halfWidth * (1.0f + raggedness) + softness;
			const float reach = std::max(path.halfWidth + shoulder, paintReach) + 0.01f;
			const PathNearest nearest(path, reach);
			const glm::vec4 bounds = nearest.Bounds();
			const float flatten = glm::clamp(path.flatten, 0.0f, 1.0f);

			// How much of the path's level a point at this distance gets (1 on it, easing to 0 past the shoulder), and
			// how deep it is sunk there
			auto shapeWeight = [&](float d) {
				if (d <= path.halfWidth) return 1.0f;
				if (shoulder <= 0.0f) return 0.0f;
				const float t = glm::clamp((d - path.halfWidth) / shoulder, 0.0f, 1.0f);
				return 1.0f - t * t * (3.0f - 2.0f * t);
			};
			auto targetAt = [&](float height, float d) {
				const float inside = glm::clamp(1.0f - (d - path.halfWidth) / std::max(shoulder * 0.5f, 0.01f), 0.0f, 1.0f);
				return height - path.depth * inside;
			};

			// Where it is painted (and its relief goes): 1 inside, fading over the soft edge, which wanders with the noise
			auto coverage = [&](glm::vec2 p, float d) {
				const float wave = (PathNoise(p / 5.0f, path.seed) - 0.5f) * 2.0f;
				const float bite = (PathNoise(p / 0.9f, path.seed + 7u) - 0.5f) * 2.0f;
				const float edge = path.halfWidth * (1.0f + raggedness * (0.6f * wave + 0.4f * bite));
				const float t = glm::clamp((d - edge) / softness + 0.5f, 0.0f, 1.0f);
				return 1.0f - t * t * (3.0f - 2.0f * t);
			};
			// Its relief at a point: the map along the path (or in terrain space), times the coverage
			const GrayImage* map = path.displacement && path.displacement->width > 0 && path.displacementStrength != 0.0f ? path.displacement : nullptr;
			const float tiling = std::max(path.displacementTiling, 0.01f);
			auto relief = [&](glm::vec2 p, float d, float at, float side) {
				if (!map) return 0.0f;
				const float c = coverage(p, d);
				if (c <= 0.0f) return 0.0f;
				const glm::vec2 uv = path.displacementAlongPath ? glm::vec2(at, side * d + path.halfWidth) / tiling : p / tiling;
				return (map->Sample(uv.x, uv.y) - 0.5f) * path.displacementStrength * c;
			};

			// Heights: the main grid and every refined patch it crosses (with the relief when no detail patch takes it)
			auto shapeView = [&](const HeightView& view, bool withRelief, int& row0, int& row1) {
				const float s = view.spacing;
				const int c0 = std::max(static_cast<int>(std::floor((bounds.x - view.origin.x) / s)), 0);
				const int c1 = std::min(static_cast<int>(std::ceil((bounds.z - view.origin.x) / s)), view.columns - 1);
				const int r0 = std::max(static_cast<int>(std::floor((bounds.y - view.origin.y) / s)), 0);
				const int r1 = std::min(static_cast<int>(std::ceil((bounds.w - view.origin.y) / s)), view.rows - 1);
				row0 = INT32_MAX;
				row1 = -1;
				withRelief = withRelief && map;
				if (flatten <= 0.0f && path.depth == 0.0f && !withRelief) {
					return false;
				}
				for (int r = r0; r <= r1; r++) {
					for (int c = c0; c <= c1; c++) {
						const glm::vec2 p = view.origin + glm::vec2(c, r) * s;
						float d, height, at, side = 1.0f;
						if (!nearest.Find(p, d, height, at, &side) || d >= reach) {
							continue;
						}
						const float w = d < path.halfWidth + shoulder ? flatten * shapeWeight(d) : 0.0f;
						const float bump = withRelief ? relief(p, d, at, side) : 0.0f;
						if (w <= 0.0f && bump == 0.0f) continue;
						const size_t index = static_cast<size_t>(r) * view.columns + c;
						RecordView(view, index);
						view.data[index] = glm::mix(view.data[index], targetAt(height, d), w) + bump;
						row0 = std::min(row0, r);
						row1 = std::max(row1, r);
					}
				}
				return row1 >= 0;
			};
			for (int f = 0; f < static_cast<int>(fine.size()); f++) {
				const glm::vec4 r = PatchRect(fine[f].patch);
				if (r.z < bounds.x || r.x > bounds.z || r.w < bounds.y || r.y > bounds.w) continue;
				int row0, row1;
				if (shapeView(FineView(f), true, row0, row1)) {
					FinePatch& patch = fine[f];
					patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(row0 - 1, 0));
					patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(row1 + 1, patch.rows - 1));
					boundsValid = false;
				}
			}
			{
				int row0, row1;
				if (shapeView(GridView(), !HasDetail(), row0, row1)) {
					const int n = settings.resolution;
					const float s = Spacing();
					dirtyRow0 = std::min(dirtyRow0, std::max(row0 - 1, 0));
					dirtyRow1 = std::max(dirtyRow1, std::min(row1 + 1, n - 1));
					boundsValid = false;
					const int c0 = std::max(static_cast<int>(std::floor((bounds.x + half) / s)), 0);
					const int c1 = std::min(static_cast<int>(std::ceil((bounds.z + half) / s)), n - 1);
					MarkDetailOver(c0, row0, c1, row1);
				}
			}
			// Baked detail rides on the grid: flattened where the path is (its stones would stick through), and the path's
			// relief goes there, finer than the grid: patches are made where it has none yet (not over refined patches)
			const float chunkSize = TERRAIN_DETAIL_CHUNK_CELLS * Spacing();
			if (map && HasDetail()) {
				const int chunks = DetailChunksPerSide();
				const int k0x = std::clamp(static_cast<int>(std::floor((bounds.x + half) / chunkSize)), 0, chunks - 1);
				const int k1x = std::clamp(static_cast<int>(std::floor((bounds.z + half) / chunkSize)), 0, chunks - 1);
				const int k0z = std::clamp(static_cast<int>(std::floor((bounds.y + half) / chunkSize)), 0, chunks - 1);
				const int k1z = std::clamp(static_cast<int>(std::floor((bounds.w + half) / chunkSize)), 0, chunks - 1);
				const float ds = DetailSpacing();
				for (int kz = k0z; kz <= k1z; kz++) {
					for (int kx = k0x; kx <= k1x; kx++) {
						if (PatchAt(kx, kz) >= 0) continue;
						const glm::vec2 lo(-half + kx * chunkSize, -half + kz * chunkSize);
						if (!fine.empty() && FineOf(MeshPatchAt(lo.x + chunkSize * 0.5f, lo.y + chunkSize * 0.5f)) >= 0) continue;
						// Only where the painted part reaches into it (a coarse look over its points)
						bool reached = false;
						for (float z = 0.0f; z <= chunkSize && !reached; z += ds * 4.0f) {
							for (float x = 0.0f; x <= chunkSize && !reached; x += ds * 4.0f) {
								float d, height, at;
								reached = nearest.Find(lo + glm::vec2(x, z), d, height, at) && d < paintReach;
							}
						}
						if (reached) AddPatch(kx, kz);
					}
				}
			}
			if (!patches.empty() && (flatten > 0.0f || map)) {
				const int factor = std::max(settings.detailFactor, 1);
				const int v = DetailVerticesPerSide();
				const float ds = DetailSpacing();
				for (size_t index = 0; index < patches.size(); index++) {
					DetailPatch& patch = patches[index];
					const glm::vec2 origin(-half + patch.chunkX * chunkSize, -half + patch.chunkZ * chunkSize);
					if (origin.x > bounds.z || origin.y > bounds.w || origin.x + chunkSize < bounds.x || origin.y + chunkSize < bounds.y) continue;
					int j0 = v, j1 = -1;
					for (int j = 0; j <= patch.cellsZ * factor; j++) {
						for (int i = 0; i <= patch.cellsX * factor; i++) {
							const glm::vec2 p = origin + glm::vec2(i, j) * ds;
							float d, height, at, side = 1.0f;
							if (!nearest.Find(p, d, height, at, &side) || d >= reach) continue;
							const float w = d < path.halfWidth + shoulder ? flatten * shapeWeight(d) : 0.0f;
							const float bump = relief(p, d, at, side);
							if (w <= 0.0f && bump == 0.0f) continue;
							const size_t point = static_cast<size_t>(j) * v + i;
							RecordDetail(index, point);
							patch.offsets[point] = patch.offsets[point] * (1.0f - w) + bump;
							j0 = std::min(j0, j);
							j1 = std::max(j1, j);
						}
					}
					if (j1 >= 0) {
						patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(j0 - 1, 0));
						patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(j1 + 1, v - 1));
						boundsValid = false;
					}
				}
			}

			// Paint: the layer along it, its edges wandering with the noise
			if (path.layer < 0 || path.layer >= settings.LayerCount() || path.paint <= 0.0f || blend.empty()) {
				return;
			}
			const int m = settings.blendResolution;
			const float texelSize = settings.size / m;
			const int x0 = std::max(static_cast<int>(std::floor((bounds.x + half) / texelSize)), 0);
			const int x1 = std::min(static_cast<int>(std::ceil((bounds.z + half) / texelSize)), m - 1);
			const int y0 = std::max(static_cast<int>(std::floor((bounds.y + half) / texelSize)), 0);
			const int y1 = std::min(static_cast<int>(std::ceil((bounds.w + half) / texelSize)), m - 1);
			const int targetMap = path.layer / TERRAIN_LAYERS_PER_MAP;
			glm::vec4 target(0.0f);
			target[path.layer % TERRAIN_LAYERS_PER_MAP] = 1.0f;
			const float paint = glm::clamp(path.paint, 0.0f, 1.0f);
			bool changed = false;
			for (int y = y0; y <= y1; y++) {
				for (int x = x0; x <= x1; x++) {
					const glm::vec2 p(-half + (x + 0.5f) * texelSize, -half + (y + 0.5f) * texelSize);
					float d, height, at;
					if (!nearest.Find(p, d, height, at) || d >= paintReach) continue;
					// The edge: in and out along the way (large waves and small bites)
					const float amount = paint * coverage(p, d);
					if (amount <= 0.0f) continue;
					const size_t texel = static_cast<size_t>(y) * m + x;
					RecordBlend(texel);
					for (size_t map = 0; map < blend.size(); map++) {
						glm::vec4& weights = blend[map][texel];
						weights = glm::mix(weights, static_cast<int>(map) == targetMap ? target : glm::vec4(0.0f), amount);
					}
					changed = true;
				}
			}
			if (changed) {
				dirtyX0 = std::min(dirtyX0, x0);
				dirtyY0 = std::min(dirtyY0, y0);
				dirtyX1 = std::max(dirtyX1, x1 + 1);
				dirtyY1 = std::max(dirtyY1, y1 + 1);
			}
		}

		namespace {
			// A height map as the terrain shader lays it on ground facing up: repeating, bilinear
			float SampleRepeating(const GrayImage& map, float u, float v) {
				const float x = (u - std::floor(u)) * map.width - 0.5f;
				const float y = (v - std::floor(v)) * map.height - 0.5f;
				const int x0 = static_cast<int>(std::floor(x)), y0 = static_cast<int>(std::floor(y));
				const float fx = x - x0, fy = y - y0;
				auto at = [&](int i, int j) {
					i = ((i % map.width) + map.width) % map.width;
					j = ((j % map.height) + map.height) % map.height;
					return map.values[static_cast<size_t>(j) * map.width + i];
				};
				return glm::mix(glm::mix(at(x0, y0), at(x0 + 1, y0), fx), glm::mix(at(x0, y0 + 1), at(x0 + 1, y0 + 1), fx), fy);
			}
		}

		void Terrain::BakeDetail(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const GrayImage& map, int layer,
			const glm::vec4& clip) {
			const float half = settings.size * 0.5f;
			const float s = Spacing();
			const int factor = std::max(settings.detailFactor, 1);
			const int v = DetailVerticesPerSide();
			const float tiling = std::max(settings.layers[layer].tiling, 0.01f);
			const int m = settings.blendResolution;
			const float texelSize = settings.size / m;
			const int chunks = DetailChunksPerSide();
			const float chunkSize = TERRAIN_DETAIL_CHUNK_CELLS * s;
			// Every chunk the brush reaches (its rim included: neighbours without a patch keep the grid's height there)
			const float reach = brush.radius + DetailSpacing();
			const int k0x = std::clamp(static_cast<int>(std::floor((center.x - reach + half) / chunkSize)), 0, chunks - 1);
			const int k1x = std::clamp(static_cast<int>(std::floor((center.x + reach + half) / chunkSize)), 0, chunks - 1);
			const int k0z = std::clamp(static_cast<int>(std::floor((center.y - reach + half) / chunkSize)), 0, chunks - 1);
			const int k1z = std::clamp(static_cast<int>(std::floor((center.y + reach + half) / chunkSize)), 0, chunks - 1);
			bool changed = false;
			for (int kz = k0z; kz <= k1z; kz++) {
				for (int kx = k0x; kx <= k1x; kx++) {
					const glm::vec2 lo(-half + kx * chunkSize, -half + kz * chunkSize);
					const glm::vec2 closest = glm::clamp(center, lo, lo + glm::vec2(chunkSize));
					if (glm::length(closest - center) > reach) {
						continue;
					}
					// Not over refined patches (their own grid holds their relief), nor outside the selected patch
					if (!fine.empty() && FineOf(MeshPatchAt(lo.x + chunkSize * 0.5f, lo.y + chunkSize * 0.5f)) >= 0) {
						continue;
					}
					if (lo.x >= clip.z || lo.y >= clip.w || lo.x + chunkSize <= clip.x || lo.y + chunkSize <= clip.y) {
						continue;
					}
					const int index = AddPatch(kx, kz);
					DetailPatch& patch = patches[index];
					const float originX = lo.x, originZ = lo.y;
					const float ds = DetailSpacing();
					const int i0 = std::clamp(static_cast<int>(std::floor((center.x - brush.radius - originX) / ds)), 0, patch.cellsX * factor);
					const int i1 = std::clamp(static_cast<int>(std::ceil((center.x + brush.radius - originX) / ds)), 0, patch.cellsX * factor);
					const int j0 = std::clamp(static_cast<int>(std::floor((center.y - brush.radius - originZ) / ds)), 0, patch.cellsZ * factor);
					const int j1 = std::clamp(static_cast<int>(std::ceil((center.y + brush.radius - originZ) / ds)), 0, patch.cellsZ * factor);
					bool touched = false;
					for (int j = j0; j <= j1; j++) {
						for (int i = i0; i <= i1; i++) {
							const glm::vec2 p(originX + i * ds, originZ + j * ds);
							const float d = glm::length(p - center) / brush.radius;
							if (d >= 1.0f || p.x < clip.x - 1e-4f || p.y < clip.y - 1e-4f || p.x > clip.z + 1e-4f || p.y > clip.w + 1e-4f) {
								continue;
							}
							const size_t point = static_cast<size_t>(j) * v + i;
							RecordDetail(static_cast<size_t>(index), point);
							// From where the stroke began, less where the layer was already painted (and baked)
							float base = patch.offsets[point];
							if (recording && static_cast<size_t>(index) < detailEntry.size() && !detailEntry[index].empty() && detailEntry[index][point] != 0) {
								base = detailStroke.before[detailEntry[index][point] - 1];
							}
							const int tx = std::clamp(static_cast<int>((p.x + half) / texelSize), 0, m - 1);
							const int ty = std::clamp(static_cast<int>((p.y + half) / texelSize), 0, m - 1);
							const float before = StrokeStartWeight(static_cast<size_t>(ty) * m + tx, layer);
							const float relief = (SampleRepeating(map, p.x / tiling, p.y / tiling) - 0.5f) * brush.bakeDepth;
							const float target = base + relief * (1.0f - before);
							const float amount = 1.0f - std::exp(-brush.strength * deltaTime * Falloff(d, brush.hardness));
							patch.offsets[point] = glm::mix(patch.offsets[point], target, amount);
							touched = true;
						}
					}
					if (touched) {
						patch.dirtyRow0 = std::min(patch.dirtyRow0, std::max(j0 - 1, 0));
						patch.dirtyRow1 = std::max(patch.dirtyRow1, std::min(j1 + 1, v - 1));
						changed = true;
					}
				}
			}
			if (changed) {
				boundsValid = false;
			}
		}

		// --- Brushes on a grid of heights (the main grid or a refined patch's) ---

		Terrain::HeightView Terrain::GridView() {
			HeightView view;
			view.data = heights.data();
			view.columns = view.rows = settings.resolution;
			view.origin = glm::vec2(-settings.size * 0.5f);
			view.spacing = Spacing();
			return view;
		}

		Terrain::HeightView Terrain::FineView(int index) {
			FinePatch& patch = fine[index];
			HeightView view;
			view.data = patch.heights.data();
			view.columns = patch.columns;
			view.rows = patch.rows;
			view.origin = patch.origin;
			view.spacing = patch.spacing;
			view.fineIndex = index;
			return view;
		}

		void Terrain::RecordView(const HeightView& view, size_t point) {
			if (view.fineIndex < 0) RecordHeight(point);
			else RecordFine(static_cast<size_t>(view.fineIndex), point);
		}

		float Terrain::StrokeStartOf(const HeightView& view, size_t point) const {
			if (view.fineIndex < 0) {
				return recording && point < heightEntry.size() && heightEntry[point] != 0 ? stroke.heightBefore[heightEntry[point] - 1] : heights[point];
			}
			const size_t f = static_cast<size_t>(view.fineIndex);
			if (recording && f < fineEntry.size() && !fineEntry[f].empty() && fineEntry[f][point] != 0) {
				return fineStroke.before[fineEntry[f][point] - 1];
			}
			return view.data[point];
		}

		void Terrain::RecordFine(size_t index, size_t point) {
			if (!recording || index >= fine.size()) {
				return;
			}
			if (fineEntry.size() < fine.size()) {
				fineEntry.resize(fine.size());
			}
			std::vector<uint32_t>& entries = fineEntry[index];
			if (entries.empty()) {
				entries.assign(fine[index].heights.size(), 0u);
			}
			if (entries[point] != 0) {
				return;
			}
			fineStroke.patch.push_back(static_cast<uint32_t>(index));
			fineStroke.point.push_back(static_cast<uint32_t>(point));
			fineStroke.before.push_back(fine[index].heights[point]);
			entries[point] = static_cast<uint32_t>(fineStroke.patch.size());
		}

		bool Terrain::SculptView(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const HeightView& view, int& row0, int& row1) {
			const float s = view.spacing;
			const int c0 = std::max(static_cast<int>(std::floor((std::max(center.x - brush.radius, view.clip.x) - view.origin.x) / s)), 0);
			const int c1 = std::min(static_cast<int>(std::ceil((std::min(center.x + brush.radius, view.clip.z) - view.origin.x) / s)), view.columns - 1);
			const int r0 = std::max(static_cast<int>(std::floor((std::max(center.y - brush.radius, view.clip.y) - view.origin.y) / s)), 0);
			const int r1 = std::min(static_cast<int>(std::ceil((std::min(center.y + brush.radius, view.clip.w) - view.origin.y) / s)), view.rows - 1);
			if (c0 > c1 || r0 > r1) {
				return false;
			}
			auto at = [&](int c, int r) {
				return view.data[static_cast<size_t>(std::clamp(r, 0, view.rows - 1)) * view.columns + std::clamp(c, 0, view.columns - 1)];
			};
			// Smoothing averages the heights as they were before this step
			std::vector<float> before;
			const int width = c1 - c0 + 3;
			if (brush.mode == TerrainBrushMode::Smooth) {
				before.reserve(static_cast<size_t>(width) * (r1 - r0 + 3));
				for (int r = r0 - 1; r <= r1 + 1; r++) {
					for (int c = c0 - 1; c <= c1 + 1; c++) {
						before.push_back(at(c, r));
					}
				}
			}
			auto previous = [&](int c, int r) { return before[static_cast<size_t>(r - r0 + 1) * width + (c - c0 + 1)]; };
			bool changed = false;
			for (int r = r0; r <= r1; r++) {
				for (int c = c0; c <= c1; c++) {
					const glm::vec2 p = view.origin + glm::vec2(c, r) * s;
					const float d = glm::length(p - center) / brush.radius;
					if (d >= 1.0f || p.x < view.clip.x - 1e-4f || p.y < view.clip.y - 1e-4f || p.x > view.clip.z + 1e-4f || p.y > view.clip.w + 1e-4f) {
						continue;
					}
					const float w = Falloff(d, brush.hardness);
					const size_t index = static_cast<size_t>(r) * view.columns + c;
					RecordView(view, index);
					float& h = view.data[index];
					switch (brush.mode) {
					case TerrainBrushMode::Raise:
						h += brush.strength * deltaTime * w;
						break;
					case TerrainBrushMode::Lower:
						h -= brush.strength * deltaTime * w;
						break;
					case TerrainBrushMode::Smooth: {
						float sum = 0.0f;
						for (int j = -1; j <= 1; j++) {
							for (int i = -1; i <= 1; i++) {
								sum += previous(c + i, r + j);
							}
						}
						h = glm::mix(h, sum / 9.0f, 1.0f - std::exp(-4.0f * brush.strength * deltaTime * w));
						break;
					}
					case TerrainBrushMode::Flatten:
						h = glm::mix(h, strokeHeight, 1.0f - std::exp(-brush.strength * deltaTime * w));
						break;
					default:
						break;
					}
					changed = true;
				}
			}
			row0 = r0;
			row1 = r1;
			return changed;
		}

		bool Terrain::BakeView(const TerrainBrush& brush, const glm::vec2& center, float deltaTime, const GrayImage& map, int layer,
			const HeightView& view, int& row0, int& row1) {
			const float s = view.spacing;
			const float half = settings.size * 0.5f;
			const int c0 = std::max(static_cast<int>(std::floor((std::max(center.x - brush.radius, view.clip.x) - view.origin.x) / s)), 0);
			const int c1 = std::min(static_cast<int>(std::ceil((std::min(center.x + brush.radius, view.clip.z) - view.origin.x) / s)), view.columns - 1);
			const int r0 = std::max(static_cast<int>(std::floor((std::max(center.y - brush.radius, view.clip.y) - view.origin.y) / s)), 0);
			const int r1 = std::min(static_cast<int>(std::ceil((std::min(center.y + brush.radius, view.clip.w) - view.origin.y) / s)), view.rows - 1);
			if (c0 > c1 || r0 > r1) {
				return false;
			}
			const float tiling = std::max(settings.layers[layer].tiling, 0.01f);
			const int m = settings.blendResolution;
			const float texelSize = settings.size / m;
			bool changed = false;
			for (int r = r0; r <= r1; r++) {
				for (int c = c0; c <= c1; c++) {
					const glm::vec2 p = view.origin + glm::vec2(c, r) * s;
					const float d = glm::length(p - center) / brush.radius;
					if (d >= 1.0f || p.x < view.clip.x - 1e-4f || p.y < view.clip.y - 1e-4f || p.x > view.clip.z + 1e-4f || p.y > view.clip.w + 1e-4f) {
						continue;
					}
					const size_t index = static_cast<size_t>(r) * view.columns + c;
					RecordView(view, index);
					// Where the stroke began: the height then, and how much of the layer was there (painted and baked
					// before: that much of its relief is in the ground already)
					const float base = StrokeStartOf(view, index);
					const int tx = std::clamp(static_cast<int>((p.x + half) / texelSize), 0, m - 1);
					const int ty = std::clamp(static_cast<int>((p.y + half) / texelSize), 0, m - 1);
					const float before = StrokeStartWeight(static_cast<size_t>(ty) * m + tx, layer);
					const float relief = (SampleRepeating(map, p.x / tiling, p.y / tiling) - 0.5f) * brush.bakeDepth;
					const float target = base + relief * (1.0f - before);
					// As fast as the paint itself: the relief is fully in when the layer is
					const float amount = 1.0f - std::exp(-brush.strength * deltaTime * Falloff(d, brush.hardness));
					view.data[index] = glm::mix(view.data[index], target, amount);
					changed = true;
				}
			}
			row0 = r0;
			row1 = r1;
			return changed;
		}

		// --- Refined patches ---

		int Terrain::MeshPatchAt(float x, float z) const {
			const float half = settings.size * 0.5f;
			if (std::abs(x) > half || std::abs(z) > half) {
				return -1;
			}
			const int side = MeshPatchesPerSide();
			if (side == 1) {
				return 0;
			}
			const float patchSize = Spacing() * settings.meshPatchCells;
			const int px = std::clamp(static_cast<int>((x + half) / patchSize), 0, side - 1);
			const int pz = std::clamp(static_cast<int>((z + half) / patchSize), 0, side - 1);
			return pz * side + px;
		}

		glm::vec4 Terrain::PatchRect(int patch) const {
			int c0, r0, c1, r1;
			MeshPatchRange(patch, c0, r0, c1, r1);
			const float half = settings.size * 0.5f, s = Spacing();
			return glm::vec4(-half + c0 * s, -half + r0 * s, -half + c1 * s, -half + r1 * s);
		}

		void Terrain::IndexFine() {
			patchFine.clear();
			if (fine.empty()) {
				return;
			}
			patchFine.assign(static_cast<size_t>(MeshPatchCount()), -1);
			for (size_t f = 0; f < fine.size(); f++) {
				if (fine[f].patch >= 0 && fine[f].patch < static_cast<int>(patchFine.size())) {
					patchFine[fine[f].patch] = static_cast<int>(f);
				}
			}
		}

		float Terrain::FineHeight(const FinePatch& patch, float x, float z) const {
			const float fx = glm::clamp((x - patch.origin.x) / patch.spacing, 0.0f, static_cast<float>(patch.columns - 1));
			const float fz = glm::clamp((z - patch.origin.y) / patch.spacing, 0.0f, static_cast<float>(patch.rows - 1));
			const int c = std::min(static_cast<int>(fx), patch.columns - 2), r = std::min(static_cast<int>(fz), patch.rows - 2);
			const float tx = fx - c, tz = fz - r;
			auto at = [&](int i, int j) { return patch.heights[static_cast<size_t>(j) * patch.columns + i]; };
			return glm::mix(glm::mix(at(c, r), at(c + 1, r), tx), glm::mix(at(c, r + 1), at(c + 1, r + 1), tx), tz);
		}

		int64_t Terrain::PatchTriangles(int patch, int factor) const {
			int c0, r0, c1, r1;
			MeshPatchRange(patch, c0, r0, c1, r1);
			return 2ll * (c1 - c0) * factor * (r1 - r0) * factor;
		}

		int64_t Terrain::TriangleCount() const {
			int64_t count = 0;
			for (int p = 0; p < MeshPatchCount(); p++) {
				count += PatchTriangles(p, FactorOf(p));
			}
			return count;
		}

		float Terrain::BakeSpacing() const {
			if (SelectionValid() && FineOf(selectedPatch) >= 0) {
				return fine[FineOf(selectedPatch)].spacing;
			}
			return HasDetail() ? DetailSpacing() : Spacing();
		}

		bool Terrain::RemoveDetailIn(int c0, int r0, int c1, int r1) {
			if (patches.empty()) {
				return true;
			}
			std::vector<DetailPatch> kept;
			for (DetailPatch& patch : patches) {
				const int pc0 = patch.chunkX * TERRAIN_DETAIL_CHUNK_CELLS, pr0 = patch.chunkZ * TERRAIN_DETAIL_CHUNK_CELLS;
				const int pc1 = pc0 + patch.cellsX, pr1 = pr0 + patch.cellsZ;
				const bool overlaps = pc0 < c1 && pc1 > c0 && pr0 < r1 && pr1 > r0;
				const bool inside = pc0 >= c0 && pc1 <= c1 && pr0 >= r0 && pr1 <= r1;
				if (overlaps && !inside) {
					return false;
				}
				if (!overlaps) kept.push_back(std::move(patch));
			}
			patches = std::move(kept);
			const int chunks = DetailChunksPerSide();
			chunkPatch.assign(static_cast<size_t>(chunks) * chunks, -1);
			for (size_t k = 0; k < patches.size(); k++) {
				patches[k].surface = -1;
				chunkPatch[static_cast<size_t>(patches[k].chunkZ) * chunks + patches[k].chunkX] = static_cast<int>(k);
			}
			if (patches.empty()) chunkPatch.clear();
			return true;
		}

		bool Terrain::RefinePatch(int patch, int factor, std::string& error) {
			if (patch < 0 || patch >= MeshPatchCount()) {
				error = "No such patch";
				return false;
			}
			if (factor < 1 || factor > MAX_FINE_FACTOR || (factor & (factor - 1)) != 0) {
				error = "The factor is 1, 2, 4, 8 or 16";
				return false;
			}
			if (factor == FactorOf(patch)) {
				return true;
			}
			int c0, r0, c1, r1;
			MeshPatchRange(patch, c0, r0, c1, r1);
			const float half = settings.size * 0.5f, s = Spacing();
			// Baked detail inside it goes into its heights (LocalHeight includes it): only whole detail patches
			if (!patches.empty()) {
				for (const DetailPatch& d : patches) {
					const int pc0 = d.chunkX * TERRAIN_DETAIL_CHUNK_CELLS, pr0 = d.chunkZ * TERRAIN_DETAIL_CHUNK_CELLS;
					const int pc1 = pc0 + d.cellsX, pr1 = pr0 + d.cellsZ;
					if (pc0 < c1 && pc1 > c0 && pr0 < r1 && pr1 > r0 && !(pc0 >= c0 && pc1 <= c1 && pr0 >= r0 && pr1 <= r1)) {
						error = "Baked detail crosses this patch's edge: use a patch size that is a multiple of 32 grid cells";
						return false;
					}
				}
			}
			const int existing = FineOf(patch);
			if (factor == 1) {
				// Back into the grid: its points take the surface's height there
				const FinePatch& old = fine[existing];
				for (int r = r0; r <= r1; r++) {
					for (int c = c0; c <= c1; c++) {
						heights[static_cast<size_t>(r) * settings.resolution + c] = FineHeight(old, -half + c * s, -half + r * s);
					}
				}
				fine.erase(fine.begin() + existing);
			}
			else {
				FinePatch refined;
				refined.patch = patch;
				refined.factor = factor;
				refined.columns = (c1 - c0) * factor + 1;
				refined.rows = (r1 - r0) * factor + 1;
				refined.origin = glm::vec2(-half + c0 * s, -half + r0 * s);
				refined.spacing = s / factor;
				refined.heights.resize(static_cast<size_t>(refined.columns) * refined.rows);
				for (int j = 0; j < refined.rows; j++) {
					for (int i = 0; i < refined.columns; i++) {
						refined.heights[static_cast<size_t>(j) * refined.columns + i] =
							LocalHeight(refined.origin.x + i * refined.spacing, refined.origin.y + j * refined.spacing);
					}
				}
				refined.dirtyRow0 = 0;
				refined.dirtyRow1 = refined.rows - 1;
				if (existing >= 0) fine[existing] = std::move(refined);
				else fine.push_back(std::move(refined));
			}
			RemoveDetailIn(c0, r0, c1, r1);
			IndexFine();
			edits++;
			ClearUndo();
			boundsValid = false;
			MarkAllDirty();
			return true;
		}

		void Terrain::FoldFine() {
			if (fine.empty()) {
				return;
			}
			const float half = settings.size * 0.5f, s = Spacing();
			for (const FinePatch& patch : fine) {
				int c0, r0, c1, r1;
				MeshPatchRange(patch.patch, c0, r0, c1, r1);
				for (int r = r0; r <= r1; r++) {
					for (int c = c0; c <= c1; c++) {
						heights[static_cast<size_t>(r) * settings.resolution + c] = FineHeight(patch, -half + c * s, -half + r * s);
					}
				}
			}
			fine.clear();
			patchFine.clear();
			fineUndo.clear();
			fineStroke = DetailRecord{};
			fineEntry.clear();
			boundsValid = false;
			MarkAllDirty();
		}

		void Terrain::MatchPatchEdges() {
			const int side = MeshPatchesPerSide();
			if (side < 2) {
				return;
			}
			const int n = settings.resolution;
			edits++;
			// A patch's height at grid coordinates (column, row) on its border, and setting it there
			auto get = [&](int patch, float column, float row) {
				const int f = FineOf(patch);
				if (f < 0) return GridHeight(column, row);
				const FinePatch& p = fine[f];
				int c0, r0, c1, r1;
				MeshPatchRange(patch, c0, r0, c1, r1);
				const int i = std::clamp(static_cast<int>(std::lround((column - c0) * p.factor)), 0, p.columns - 1);
				const int j = std::clamp(static_cast<int>(std::lround((row - r0) * p.factor)), 0, p.rows - 1);
				return p.heights[static_cast<size_t>(j) * p.columns + i];
			};
			auto set = [&](int patch, float column, float row, float value) {
				const int f = FineOf(patch);
				if (f < 0) {
					const int c = static_cast<int>(std::lround(column)), r = static_cast<int>(std::lround(row));
					heights[static_cast<size_t>(r) * n + c] = value;
					dirtyRow0 = std::min(dirtyRow0, std::max(r - 1, 0));
					dirtyRow1 = std::max(dirtyRow1, std::min(r + 1, n - 1));
					return;
				}
				FinePatch& p = fine[f];
				int c0, r0, c1, r1;
				MeshPatchRange(patch, c0, r0, c1, r1);
				const int i = std::clamp(static_cast<int>(std::lround((column - c0) * p.factor)), 0, p.columns - 1);
				const int j = std::clamp(static_cast<int>(std::lround((row - r0) * p.factor)), 0, p.rows - 1);
				p.heights[static_cast<size_t>(j) * p.columns + i] = value;
				p.dirtyRow0 = std::min(p.dirtyRow0, std::max(j - 1, 0));
				p.dirtyRow1 = std::max(p.dirtyRow1, std::min(j + 1, p.rows - 1));
			};
			const int cells = settings.meshPatchCells;
			// Corners: the value of the patch furthest to -x and -z that has the corner
			for (int kz = 1; kz < side; kz++) {
				for (int kx = 1; kx < side; kx++) {
					const float column = static_cast<float>(std::min(kx * cells, n - 1)), row = static_cast<float>(std::min(kz * cells, n - 1));
					const int sharing[4] = { (kz - 1) * side + kx - 1, (kz - 1) * side + kx, kz * side + kx - 1, kz * side + kx };
					const float value = get(sharing[0], column, row);
					for (int patch : sharing) set(patch, column, row, value);
				}
			}
			// Edges, from -x to +x and from -z to +z: each takes the patch before it as it is, at the coarser spacing
			auto matchEdge = [&](int before, int after, bool vertical) {
				int c0, r0, c1, r1;
				MeshPatchRange(after, c0, r0, c1, r1);
				const float fixed = static_cast<float>(vertical ? c0 : r0);
				const int from = vertical ? r0 : c0, to = vertical ? r1 : c1;
				const int coarse = std::min(FactorOf(before), FactorOf(after));
				const int count = (to - from) * coarse;
				std::vector<float> values(static_cast<size_t>(count) + 1);
				for (int k = 0; k <= count; k++) {
					const float along = from + static_cast<float>(k) / coarse;
					values[k] = vertical ? get(before, fixed, along) : get(before, along, fixed);
				}
				for (int patch : { before, after }) {
					const int factor = FactorOf(patch);
					for (int k = 0; k <= (to - from) * factor; k++) {
						const float t = static_cast<float>(k) * coarse / factor; // In coarse points
						const int a = std::min(static_cast<int>(t), count);
						const int b = std::min(a + 1, count);
						const float value = glm::mix(values[a], values[b], t - a);
						const float along = from + static_cast<float>(k) / factor;
						if (vertical) set(patch, fixed, along, value);
						else set(patch, along, fixed, value);
					}
				}
			};
			for (int pz = 0; pz < side; pz++) {
				for (int px = 0; px < side; px++) {
					const int patch = pz * side + px;
					if (px > 0) matchEdge(patch - 1, patch, true);
					if (pz > 0) matchEdge(patch - side, patch, false);
				}
			}
			boundsValid = false;
			if (!patches.empty()) {
				MarkDetailOver(0, 0, n - 1, n - 1);
			}
		}

		void Terrain::BuildFineRows(const FinePatch& patch, int firstRow, int lastRow, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices) const {
			const float half = settings.size * 0.5f;
			const float ds = patch.spacing;
			vertices.clear();
			vertices.reserve(static_cast<size_t>(lastRow - firstRow + 1) * patch.columns);
			for (int j = firstRow; j <= lastRow; j++) {
				for (int i = 0; i < patch.columns; i++) {
					const float x = patch.origin.x + i * ds, z = patch.origin.y + j * ds;
					Fox::Graphics::Vulkan::Vertex vertex{};
					vertex.position[0] = x;
					vertex.position[1] = patch.heights[static_cast<size_t>(j) * patch.columns + i];
					vertex.position[2] = z;
					vertex.position[3] = 1.0f;
					// Central differences, inside the patch from its own heights, across its edges from the neighbours'
					auto h = [&](int a, int b) {
						if (a >= 0 && b >= 0 && a < patch.columns && b < patch.rows) return patch.heights[static_cast<size_t>(b) * patch.columns + a];
						return LocalHeight(patch.origin.x + a * ds, patch.origin.y + b * ds);
					};
					const float left = h(i - 1, j), right = h(i + 1, j), down = h(i, j - 1), up = h(i, j + 1);
					const glm::vec3 normal = glm::normalize(glm::vec3((left - right) / (2.0f * ds), 1.0f, (down - up) / (2.0f * ds)));
					const glm::vec3 tangent = glm::normalize(glm::vec3(1.0f, (right - left) / (2.0f * ds), 0.0f));
					for (int c = 0; c < 3; c++) {
						vertex.normal[c] = normal[c];
						vertex.tangent[c] = tangent[c];
					}
					vertex.tangent[3] = 1.0f;
					vertex.uv[0] = (x + half) / settings.size;
					vertex.uv[1] = (z + half) / settings.size;
					vertices.push_back(vertex);
				}
			}
		}

		void Terrain::BuildFinePatch(const FinePatch& patch, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices) const {
			BuildFineRows(patch, 0, patch.rows - 1, vertices);
			const int w = patch.columns;
			indices.clear();
			indices.reserve(static_cast<size_t>(patch.columns - 1) * (patch.rows - 1) * 6);
			for (int row = 0; row < patch.rows - 1; row++) {
				for (int column = 0; column < patch.columns - 1; column++) {
					const uint32_t a = static_cast<uint32_t>(row * w + column), b = a + 1, c = a + w, d = c + 1;
					if ((row + column) % 2 == 0) indices.insert(indices.end(), { a, c, b, b, c, d });
					else indices.insert(indices.end(), { a, c, d, a, d, b });
				}
			}
		}

		bool Terrain::TakeDirtyFine(FinePatch& patch, int& firstRow, int& lastRow) {
			if (patch.dirtyRow0 > patch.dirtyRow1) {
				return false;
			}
			firstRow = patch.dirtyRow0;
			lastRow = patch.dirtyRow1;
			patch.dirtyRow0 = INT32_MAX;
			patch.dirtyRow1 = -1;
			return true;
		}

		namespace {
			const uint32_t FINE_MAGIC = 0x50584F46; // "FOXP"
		}

		bool Terrain::SaveFine(const std::string& path, std::string& error) const {
			std::ofstream out(path, std::ios::binary);
			if (!out) {
				error = "Cannot write " + path;
				return false;
			}
			const int32_t header[3] = { settings.resolution, settings.meshPatchCells, static_cast<int32_t>(fine.size()) };
			out.write(reinterpret_cast<const char*>(&FINE_MAGIC), sizeof(FINE_MAGIC));
			out.write(reinterpret_cast<const char*>(header), sizeof(header));
			for (const FinePatch& patch : fine) {
				const int32_t at[2] = { patch.patch, patch.factor };
				out.write(reinterpret_cast<const char*>(at), sizeof(at));
				out.write(reinterpret_cast<const char*>(patch.heights.data()), static_cast<std::streamsize>(patch.heights.size() * sizeof(float)));
			}
			return static_cast<bool>(out);
		}

		bool Terrain::LoadFine(const std::string& path, std::string& error) {
			fine.clear();
			patchFine.clear();
			std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(path)), std::ios::binary);
			uint32_t magic = 0;
			int32_t header[3] = {};
			in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
			in.read(reinterpret_cast<char*>(header), sizeof(header));
			if (!in || magic != FINE_MAGIC) {
				error = "Not a terrain patch file: " + path;
				return false;
			}
			if (header[0] != settings.resolution || header[1] != settings.meshPatchCells || header[2] < 0) {
				return true; // Of another grid (changed by hand): not used
			}
			const float half = settings.size * 0.5f, s = Spacing();
			for (int k = 0; k < header[2]; k++) {
				int32_t at[2] = {};
				in.read(reinterpret_cast<char*>(at), sizeof(at));
				if (!in || at[0] < 0 || at[0] >= MeshPatchCount() || at[1] < 2 || at[1] > MAX_FINE_FACTOR) {
					error = "Damaged terrain patch file: " + path;
					fine.clear();
					return false;
				}
				int c0, r0, c1, r1;
				MeshPatchRange(at[0], c0, r0, c1, r1);
				FinePatch patch;
				patch.patch = at[0];
				patch.factor = at[1];
				patch.columns = (c1 - c0) * patch.factor + 1;
				patch.rows = (r1 - r0) * patch.factor + 1;
				patch.origin = glm::vec2(-half + c0 * s, -half + r0 * s);
				patch.spacing = s / patch.factor;
				patch.heights.resize(static_cast<size_t>(patch.columns) * patch.rows);
				in.read(reinterpret_cast<char*>(patch.heights.data()), static_cast<std::streamsize>(patch.heights.size() * sizeof(float)));
				patch.dirtyRow0 = 0;
				patch.dirtyRow1 = patch.rows - 1;
				fine.push_back(std::move(patch));
			}
			if (!in) {
				error = "Damaged terrain patch file: " + path;
				fine.clear();
				return false;
			}
			IndexFine();
			boundsValid = false;
			return true;
		}

		// --- Changes ---

		void Terrain::MarkAllDirty() {
			dirtyRow0 = 0;
			dirtyRow1 = settings.resolution - 1;
			dirtyX0 = 0;
			dirtyY0 = 0;
			dirtyX1 = settings.blendResolution;
			dirtyY1 = settings.blendResolution;
		}

		bool Terrain::TakeDirtyRows(int& firstRow, int& lastRow) {
			if (dirtyRow0 > dirtyRow1) {
				return false;
			}
			firstRow = dirtyRow0;
			lastRow = dirtyRow1;
			dirtyRow0 = INT32_MAX;
			dirtyRow1 = -1;
			return true;
		}

		bool Terrain::TakeDirtyBlend(int& x0, int& y0, int& x1, int& y1) {
			if (dirtyX0 >= dirtyX1 || dirtyY0 >= dirtyY1) {
				return false;
			}
			x0 = dirtyX0;
			y0 = dirtyY0;
			x1 = dirtyX1;
			y1 = dirtyY1;
			dirtyX0 = dirtyY0 = INT32_MAX;
			dirtyX1 = dirtyY1 = -1;
			return true;
		}

		std::vector<uint8_t> Terrain::BlendPixels(int map, int x0, int y0, int x1, int y1) const {
			const int m = settings.blendResolution;
			std::vector<uint8_t> pixels(static_cast<size_t>(x1 - x0) * (y1 - y0) * 4);
			size_t at = 0;
			for (int y = y0; y < y1; y++) {
				for (int x = x0; x < x1; x++) {
					const glm::vec4& weights = blend[map][static_cast<size_t>(y) * m + x];
					for (int c = 0; c < 4; c++) {
						pixels[at++] = static_cast<uint8_t>(std::lround(glm::clamp(weights[c], 0.0f, 1.0f) * 255.0f));
					}
				}
			}
			return pixels;
		}

		void Terrain::UpdateLayerCount() {
			if (static_cast<size_t>(settings.BlendMapCount()) != blend.size()) {
				ClearUndo(); // Its records hold a texel's weights of every map there was
			}
			if (settings.LayerCount() > TERRAIN_MAX_LAYERS) {
				settings.layers.resize(TERRAIN_MAX_LAYERS);
			}
			const size_t maps = static_cast<size_t>(settings.BlendMapCount());
			if (blend.empty()) {
				return;
			}
			const size_t texels = blend[0].size();
			blend.resize(maps, std::vector<glm::vec4>(texels, glm::vec4(0.0f)));
			// Layers gone: what they had goes to the first layer, the weights still summing to 1
			for (size_t i = 0; i < texels; i++) {
				float sum = 0.0f;
				for (size_t map = 0; map < maps; map++) {
					for (int c = 0; c < TERRAIN_LAYERS_PER_MAP; c++) {
						if (static_cast<int>(map) * TERRAIN_LAYERS_PER_MAP + c >= settings.LayerCount()) {
							blend[map][i][c] = 0.0f;
						}
						sum += blend[map][i][c];
					}
				}
				blend[0][i].x += std::max(1.0f - sum, 0.0f);
			}
			MarkAllDirty();
		}

		// --- Files ---

		bool Terrain::SaveHeights(const std::string& path, std::string& error) const {
			std::ofstream out(path, std::ios::binary);
			if (!out) {
				error = "Cannot write " + path;
				return false;
			}
			const int32_t resolution = settings.resolution;
			out.write(reinterpret_cast<const char*>(&HEIGHTS_MAGIC), sizeof(HEIGHTS_MAGIC));
			out.write(reinterpret_cast<const char*>(&resolution), sizeof(resolution));
			out.write(reinterpret_cast<const char*>(heights.data()), static_cast<std::streamsize>(heights.size() * sizeof(float)));
			return static_cast<bool>(out);
		}

		bool Terrain::LoadHeights(const std::string& path, std::string& error) {
			ClearUndo();
			std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve(path)), std::ios::binary);
			uint32_t magic = 0;
			int32_t resolution = 0;
			in.read(reinterpret_cast<char*>(&magic), sizeof(magic));
			in.read(reinterpret_cast<char*>(&resolution), sizeof(resolution));
			if (!in || magic != HEIGHTS_MAGIC || resolution < 2 || resolution > 4097) {
				error = "Not a terrain height file: " + path;
				return false;
			}
			std::vector<float> values(static_cast<size_t>(resolution) * resolution);
			in.read(reinterpret_cast<char*>(values.data()), static_cast<std::streamsize>(values.size() * sizeof(float)));
			if (!in) {
				error = "Truncated terrain height file: " + path;
				return false;
			}
			heights = std::move(values);
			settings.resolution = resolution;
			fine.clear();
			patchFine.clear();
			boundsValid = false;
			MarkAllDirty();
			return true;
		}

		std::vector<std::string> Terrain::BlendFiles(const std::string& path) const {
			// scene.terrain-blend.png, then scene.terrain-blend-2.png (layers 5-8), ...
			std::vector<std::string> files{ path };
			const std::filesystem::path base(path);
			for (int map = 1; map < settings.BlendMapCount(); map++) {
				std::filesystem::path file = base;
				file.replace_filename(base.stem().string() + "-" + std::to_string(map + 1) + base.extension().string());
				files.push_back(file.generic_string());
			}
			return files;
		}

		bool Terrain::SaveBlend(const std::vector<std::string>& paths, std::string& error) const {
			const int m = settings.blendResolution;
			for (size_t map = 0; map < blend.size() && map < paths.size(); map++) {
				const std::vector<uint8_t> pixels = BlendPixels(static_cast<int>(map), 0, 0, m, m);
				if (!stbi_write_png(paths[map].c_str(), m, m, 4, pixels.data(), m * 4)) {
					error = "Cannot write " + paths[map];
					return false;
				}
			}
			return true;
		}

		bool Terrain::LoadBlend(const std::vector<std::string>& paths, std::string& error) {
			ClearUndo();
			const size_t maps = static_cast<size_t>(settings.BlendMapCount());
			std::vector<std::vector<glm::vec4>> loaded(maps);
			int size = 0;
			for (size_t map = 0; map < maps && map < paths.size(); map++) {
				std::error_code exists;
				if (map > 0 && !std::filesystem::is_regular_file(std::filesystem::path(Fox::Core::Project::Resolve(paths[map])), exists)) {
					continue; // Layers added since the scene was saved
				}
				int width = 0, height = 0, channels = 0;
				stbi_uc* pixels = stbi_load(Fox::Core::Project::Resolve(paths[map]).c_str(), &width, &height, &channels, STBI_rgb_alpha);
				if (!pixels) {
					error = "Cannot read " + paths[map];
					return false;
				}
				if (width != height || width < 2 || (size != 0 && width != size)) {
					stbi_image_free(pixels);
					error = "The blend maps must be square and of one size: " + paths[map];
					return false;
				}
				size = width;
				loaded[map].resize(static_cast<size_t>(width) * height);
				for (size_t i = 0; i < loaded[map].size(); i++) {
					loaded[map][i] = glm::vec4(pixels[i * 4], pixels[i * 4 + 1], pixels[i * 4 + 2], pixels[i * 4 + 3]);
				}
				stbi_image_free(pixels);
			}
			if (size == 0) {
				error = "No blend map";
				return false;
			}
			const size_t texels = static_cast<size_t>(size) * size;
			for (std::vector<glm::vec4>& map : loaded) {
				map.resize(texels, glm::vec4(0.0f));
			}
			// Weights summing to 1 over all the layers; channels past the last layer are dropped
			for (size_t i = 0; i < texels; i++) {
				float sum = 0.0f;
				for (size_t map = 0; map < maps; map++) {
					for (int c = 0; c < TERRAIN_LAYERS_PER_MAP; c++) {
						if (static_cast<int>(map) * TERRAIN_LAYERS_PER_MAP + c >= settings.LayerCount()) {
							loaded[map][i][c] = 0.0f;
						}
						sum += loaded[map][i][c];
					}
				}
				for (size_t map = 0; map < maps; map++) {
					loaded[map][i] = sum > 0.0f ? loaded[map][i] / sum : glm::vec4(map == 0 ? 1.0f : 0.0f, 0.0f, 0.0f, 0.0f);
				}
			}
			blend = std::move(loaded);
			settings.blendResolution = size;
			MarkAllDirty();
			return true;
		}
	}
}
