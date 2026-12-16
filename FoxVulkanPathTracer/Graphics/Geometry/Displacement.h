#pragma once

#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

#include "FoxVulkanPathTracer/Core/Loaders/GLTFLoader.h"

namespace Fox {

	namespace Graphics {

		namespace Geometry {

			// Displacement mapping: surfaces are subdivided into small triangles when a model is loaded
			// and every vertex is moved along its normal by a height map. The result is real geometry,
			// so silhouettes, shadows and reflections all see the relief (unlike normal mapping).
			//
			// glTF has no slot for displacement maps, so the heights come from one of two places:
			//   1. A height map file assigned to a material by name (heightMaps below).
			//   2. Reconstructed from the material's normal map, for models that ship without height maps.
			struct DisplacementSettings {
				bool enabled = false;

				// Triangles are split until no edge is longer than this (model units, usually meters).
				// Smaller = finer relief and more triangles. This is the finest edge length used.
				float targetEdgeLength = 0.03f;

				// Upper bound for the triangle count of the displaced surfaces of one model. When the target
				// edge length would exceed it, the budget goes where it buys the most visible relief: each
				// surface gets an edge length between the target and 16x the target.
				uint32_t maxTriangles = 4'000'000;

				// --- Height maps provided as files ---
				struct HeightMap {
					std::string file;      // Any format stb_image reads; the red channel is used (8 or 16 bit)
					float scale = 0.05f;   // Height difference between black and white, in model units
					float midlevel = 0.5f; // The map value that leaves the surface where it is
				};

				// Key: glTF material name
				std::unordered_map<std::string, HeightMap> heightMaps;

				// --- Heights reconstructed from normal maps ---
				// Used for materials that have a normal map but no entry in heightMaps.
				bool deriveFromNormalMaps = true;

				// Multiplier for reconstructed heights. 1 = the relief the normal map physically describes.
				float derivedStrength = 1.0f;

				// Reconstructed reliefs are scaled down so they never move a vertex further than this.
				float derivedMaxHeight = 0.06f;
			};

			struct DisplacementStats {
				uint32_t displacedMaterials = 0;
				size_t trianglesBefore = 0; // Of the displaced surfaces only
				size_t trianglesAfter = 0;
				float edgeLength = 0.0f;    // Finest edge length used
			};

			// Surface detail of one mesh, chosen in the editor (MeshComponent::detail): its triangles are split in four
			// `iterations` times, the new vertices optionally rounded between the old ones (smoothing), then every
			// vertex is moved along its normal by a height map. Real geometry: silhouettes and shadows show it. A model
			// gets it when it loads (or baked into a new model file: GLTFLoader::BakeSurfaceDetail), a shape when it is
			// built.
			struct SurfaceDetail {
				int iterations = 0;       // Each one splits every triangle in four (0: the triangles stay)
				float smoothing = 0.0f;   // 0: the new vertices stay on the flat triangles; 1: rounded between the normals
				float strength = 0.0f;    // Lowest to highest point of the relief, model units (negative: inverted)
				std::string heightMap;    // Image (red channel; white is high). Empty: models use their normal maps
				float midlevel = 0.5f;    // The map value that leaves the surface in place (height maps only)
				float tiling = 1.0f;      // Repeats of the height map over the texture coordinates (height maps only)

				static constexpr int MAX_ITERATIONS = 8;
				// More triangles than this per mesh stops the iterations early
				static constexpr size_t MAX_TRIANGLES = 4'000'000;

				bool Displaces() const { return strength != 0.0f; }
				bool Active() const { return iterations > 0 || Displaces(); }
				// Identifies the result (models are loaded once per file and key). Empty when inactive.
				std::string Key() const;
				bool operator==(const SurfaceDetail& other) const { return Key() == other.Key(); }
			};

			struct SurfaceDetailStats {
				size_t trianglesBefore = 0;
				size_t trianglesAfter = 0;
				int iterations = 0;       // As done: fewer than asked when the triangle budget ran out
				std::string problem;      // A height map that could not be read
			};

			// Applies a SurfaceDetail to meshes one at a time, keeping the height fields it reads (per file and normal map)
			class SurfaceDetailer {
			public:
				explicit SurfaceDetailer(const SurfaceDetail& detail);
				~SurfaceDetailer();

				// The triangles of all the meshes to come, so the iterations stop where all of them together reach
				// SurfaceDetail::MAX_TRIANGLES (each mesh alone is held to it too)
				void PlanFor(size_t totalTriangles);

				// One mesh's vertices and triangles, in its own space; changed in place. Normals and tangents are
				// recomputed. normalMap: its material's (heights reconstructed from it when the detail has no height
				// map), by a key that tells maps apart (-1: none); uvScale: the material's texture tiling.
				void Apply(std::vector<Fox::Core::Loaders::GLTF::VertexData>& vertices, std::vector<uint32_t>& indices,
					int normalMapKey = -1, const std::function<const Fox::Core::Loaders::GLTF::TextureData*()>& normalMap = {},
					float normalScale = 1.0f, const float uvScale[2] = nullptr);

				const SurfaceDetailStats& Stats() const { return stats; }

			private:
				struct Fields;
				SurfaceDetail detail;
				int allowedIterations = 0;
				SurfaceDetailStats stats;
				std::unique_ptr<Fields> fields;
			};

			// Tessellates and displaces the surfaces of a loaded model in place. All arrays are the outputs of
			// GLTFLoader::LoadGLTFBinaryFile; submeshes and instances are parallel (one entry per primitive).
			DisplacementStats ApplyDisplacement(
				const DisplacementSettings& settings,
				std::vector<Fox::Core::Loaders::GLTF::VertexData>& vertices,
				std::vector<uint32_t>& indices,
				std::vector<Fox::Core::Loaders::GLTF::SubmeshData>& submeshes,
				std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& instances,
				const std::vector<Fox::Core::Loaders::GLTF::MaterialData>& materials,
				const std::vector<Fox::Core::Loaders::GLTF::TextureData>& textures);
		}
	}
}
