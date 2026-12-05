#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include <glm/glm.hpp>

#include "FoxVulkanPathTracer/Graphics/Vulkan/Vertex.h"

namespace Fox {

	namespace Scene {

		// A box broken up in advance into convex pieces (a Voronoi fracture, as Chaos makes its geometry collections):
		// seeds scattered in the box, each piece the part of the box nearer to its seed than to any other. Pieces
		// tile the box exactly, so drawn together they look like the whole box. Each knows the pieces it touches
		// (the connectivity graph breaking follows), whether it rests on the box's bottom (an anchor), and its chunk:
		// a coarser fracture of the same box (pieces of a chunk breaking off at once fly as one).
		//
		// Coordinates: the box is centred on the origin, size metres wide (x), high (y) and deep (z).
		struct Fracture {
			struct Settings {
				glm::vec3 size{ 1.0f };
				int pieces = 24;
				int chunks = 6;              // Coarser groups of pieces (0 or 1: none, every piece flies alone)
				uint32_t seed = 1;
				// Pieces smaller around this point (in the box's space), by bias 0 (even) .. 1 (most of them there)
				glm::vec3 detailCenter{ 0.0f };
				float detailBias = 0.0f;
			};

			struct Face {
				std::vector<glm::vec3> polygon; // Convex, counter-clockwise seen from outside
				glm::vec3 normal{ 0.0f };       // Outwards
				int tag = 0;                    // 0..5: a side of the box (+X -X +Y -Y +Z -Z); 6 + n: against piece n
				float area = 0.0f;
			};

			struct Piece {
				std::vector<Face> faces;
				std::vector<glm::vec3> points; // Its corners (for its convex hull)
				glm::vec3 centroid{ 0.0f };
				float volume = 0.0f;
				float radius = 0.0f;           // From its centroid to its farthest corner
				std::vector<int> neighbors;    // Pieces it touches (sharing a face)
				bool anchor = false;           // It rests on the box's bottom
				int chunk = 0;
			};

			Settings settings;
			std::vector<Piece> pieces;

			// Breaks the box up (pieces is clamped to 1..512)
			static std::shared_ptr<Fracture> Make(const Settings& settings);

			// A piece's triangles: its faces on the box's sides (outside) or within it (inside), flat shaded, with UVs
			// projected on the face's main axis (tiling: repeats per metre) and tangents for normal maps
			void Triangles(size_t piece, bool inside, float tiling, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
				std::vector<uint32_t>& indices) const;
		};
	}
}
