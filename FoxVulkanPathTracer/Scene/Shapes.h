#pragma once

#include <cstdint>
#include <vector>

namespace Fox {

	namespace Scene {

		// Geometry of the generated shapes a MeshComponent can be (cube, plane, cylinder, cone; spheres are made by
		// RayTracingScene::AddSphere), centred on the origin. Faces are flat shaded, a cylinder's and a cone's sides
		// smooth. Triangles are counter-clockwise seen from outside, with tangents for normal maps.
		// segments: around a cylinder or cone (ShapeSegments).
		void BuildShape(const MeshComponent& mesh, uint32_t segments, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
			std::vector<uint32_t>& indices);

		// Around a round shape as large as worldRadius: enough that its outline looks round, fewer while it glows
		// (each glowing triangle is a light)
		uint32_t ShapeSegments(float worldRadius, bool glows);

		// Its half size along each axis (a box around it, centred on the origin)
		glm::vec3 ShapeHalfExtents(const MeshComponent& mesh);
	}
}
