#include "FoxRenderer.h"

namespace Fox {

	namespace Scene {

		namespace {
			struct Builder {
				std::vector<Fox::Graphics::Vulkan::Vertex>& vertices;
				std::vector<uint32_t>& indices;

				// up: the direction texture v grows towards (down the image), so normal maps bend the right way
				uint32_t Add(const glm::vec3& position, const glm::vec3& normal, const glm::vec2& uv, const glm::vec3& tangent, const glm::vec3& vDirection) {
					Fox::Graphics::Vulkan::Vertex vertex{};
					vertex.position[0] = position.x;
					vertex.position[1] = position.y;
					vertex.position[2] = position.z;
					vertex.position[3] = 1.0f;
					vertex.normal[0] = normal.x;
					vertex.normal[1] = normal.y;
					vertex.normal[2] = normal.z;
					vertex.uv[0] = uv.x;
					vertex.uv[1] = uv.y;
					vertex.tangent[0] = tangent.x;
					vertex.tangent[1] = tangent.y;
					vertex.tangent[2] = tangent.z;
					// The shaders' bitangent is cross(normal, tangent) times this: towards growing v
					vertex.tangent[3] = glm::dot(glm::cross(normal, tangent), vDirection) < 0.0f ? -1.0f : 1.0f;
					vertices.push_back(vertex);
					return static_cast<uint32_t>(vertices.size() - 1);
				}

				// Counter-clockwise seen from outside (where the normals point): refraction tells inside from outside by it
				void Triangle(uint32_t a, uint32_t b, uint32_t c) {
					auto position = [&](uint32_t i) { return glm::vec3(vertices[i].position[0], vertices[i].position[1], vertices[i].position[2]); };
					auto normal = [&](uint32_t i) { return glm::vec3(vertices[i].normal[0], vertices[i].normal[1], vertices[i].normal[2]); };
					const glm::vec3 face = glm::cross(position(b) - position(a), position(c) - position(a));
					if (glm::dot(face, glm::dot(face, face) > 0.0f ? normal(a) + normal(b) + normal(c) : glm::vec3(0.0f)) < 0.0f) {
						std::swap(b, c);
					}
					indices.insert(indices.end(), { a, b, c });
				}

				// A flat rectangle: centre, its normal, the axis u grows along and the axis up in the image (v grows
				// the other way), and its width and height along them
				void Rectangle(const glm::vec3& centre, const glm::vec3& normal, const glm::vec3& right, const glm::vec3& up,
					float width, float height, bool tiled, float tile) {
					const glm::vec2 repeats = tiled ? glm::vec2(width, height) / tile : glm::vec2(1.0f);
					uint32_t corner[4];
					for (int k = 0; k < 4; k++) {
						const float s = (k & 1) ? 1.0f : 0.0f, t = (k & 2) ? 1.0f : 0.0f; // t: up the face
						const glm::vec3 position = centre + right * ((s - 0.5f) * width) + up * ((t - 0.5f) * height);
						corner[k] = Add(position, normal, glm::vec2(s, 1.0f - t) * repeats, right, -up);
					}
					Triangle(corner[0], corner[1], corner[3]);
					Triangle(corner[0], corner[3], corner[2]);
				}

				// A flat disc (a cap), facing up or down
				void Disc(float y, float radius, bool facingUp, uint32_t segments, bool tiled, float tile) {
					const glm::vec3 normal(0.0f, facingUp ? 1.0f : -1.0f, 0.0f);
					auto uvOf = [&](float x, float z) {
						return tiled ? glm::vec2(x, facingUp ? z : -z) / tile
							: glm::vec2(0.5f + 0.5f * x / radius, 0.5f + 0.5f * (facingUp ? z : -z) / radius);
					};
					const glm::vec3 vDirection(0.0f, 0.0f, facingUp ? 1.0f : -1.0f);
					const uint32_t centre = Add(glm::vec3(0.0f, y, 0.0f), normal, uvOf(0.0f, 0.0f), glm::vec3(1.0f, 0.0f, 0.0f), vDirection);
					const uint32_t first = static_cast<uint32_t>(vertices.size());
					for (uint32_t i = 0; i <= segments; i++) {
						const float angle = glm::two_pi<float>() * i / segments;
						const float x = radius * std::cos(angle), z = radius * std::sin(angle);
						Add(glm::vec3(x, y, z), normal, uvOf(x, z), glm::vec3(1.0f, 0.0f, 0.0f), vDirection);
					}
					for (uint32_t i = 0; i < segments; i++) {
						Triangle(centre, first + i, first + i + 1);
					}
				}
			};
		}

		uint32_t ShapeSegments(float worldRadius, bool glows) {
			uint32_t segments = static_cast<uint32_t>(std::clamp(std::ceil(worldRadius * 128.0f), 16.0f, 96.0f));
			if (glows && worldRadius < 1.0f) {
				segments = std::min(segments, 32u);
			}
			return segments;
		}

		glm::vec3 ShapeHalfExtents(const MeshComponent& mesh) {
			switch (mesh.type) {
			case MeshComponent::Type::Sphere: return glm::vec3(mesh.radius);
			case MeshComponent::Type::Cube: return glm::max(mesh.size, glm::vec3(1e-4f)) * 0.5f;
			case MeshComponent::Type::Plane: return glm::vec3(std::max(mesh.size.x, 1e-4f) * 0.5f, 0.0f, std::max(mesh.size.z, 1e-4f) * 0.5f);
			case MeshComponent::Type::Cylinder:
			case MeshComponent::Type::Cone: return glm::vec3(mesh.radius, mesh.height * 0.5f, mesh.radius);
			default: return glm::vec3(0.5f);
			}
		}

		void BuildShape(const MeshComponent& mesh, uint32_t segments, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
			std::vector<uint32_t>& indices) {
			vertices.clear();
			indices.clear();
			Builder build{ vertices, indices };
			const bool tiled = mesh.tiled;
			const float tile = std::max(mesh.tileSize, 1e-3f);
			segments = std::max(segments, 3u);
			const glm::vec3 X(1.0f, 0.0f, 0.0f), Y(0.0f, 1.0f, 0.0f), Z(0.0f, 0.0f, 1.0f);

			switch (mesh.type) {
			case MeshComponent::Type::Cube: {
				const glm::vec3 size = glm::max(mesh.size, glm::vec3(1e-4f));
				const glm::vec3 half = size * 0.5f;
				// The sides upright (up is +Y, right as seen from outside), the top and bottom with +X to the right
				build.Rectangle(Z * half.z, Z, X, Y, size.x, size.y, tiled, tile);
				build.Rectangle(-Z * half.z, -Z, -X, Y, size.x, size.y, tiled, tile);
				build.Rectangle(X * half.x, X, -Z, Y, size.z, size.y, tiled, tile);
				build.Rectangle(-X * half.x, -X, Z, Y, size.z, size.y, tiled, tile);
				build.Rectangle(Y * half.y, Y, X, -Z, size.x, size.z, tiled, tile);
				build.Rectangle(-Y * half.y, -Y, X, Z, size.x, size.z, tiled, tile);
				break;
			}
			case MeshComponent::Type::Plane: {
				const float width = std::max(mesh.size.x, 1e-4f), depth = std::max(mesh.size.z, 1e-4f);
				build.Rectangle(glm::vec3(0.0f), Y, X, -Z, width, depth, tiled, tile);
				break;
			}
			case MeshComponent::Type::Cylinder:
			case MeshComponent::Type::Cone: {
				const bool cone = mesh.type == MeshComponent::Type::Cone;
				const float radius = std::max(mesh.radius, 1e-4f), height = std::max(mesh.height, 1e-4f);
				const float top = 0.5f * height, bottom = -0.5f * height;
				// Around: u once round (tiled: by the length round the base); down: v from the top
				const float slant = cone ? std::sqrt(radius * radius + height * height) : height;
				const float around = tiled ? glm::two_pi<float>() * radius / tile : 1.0f;
				const float down = tiled ? slant / tile : 1.0f;
				auto sideNormal = [&](float angle) {
					// A cone leans in: its normal tilts up by how much it narrows
					return glm::normalize(cone ? glm::vec3(height * std::cos(angle), radius, height * std::sin(angle))
						: glm::vec3(std::cos(angle), 0.0f, std::sin(angle)));
				};
				auto tangentAt = [](float angle) { return glm::vec3(-std::sin(angle), 0.0f, std::cos(angle)); };
				const glm::vec3 downwards(0.0f, -1.0f, 0.0f);
				// Rows of vertices from the top down. A cone gets several: its side narrows to the tip, and one fan of
				// slender triangles would bend the textures into steps (each triangle maps them on its own)
				const uint32_t rows = cone ? 8u : 1u;
				const uint32_t columns = segments + 1;
				const uint32_t ring = static_cast<uint32_t>(vertices.size());
				for (uint32_t row = 0; row <= rows; row++) {
					const float t = static_cast<float>(row) / rows;
					const float y = top + (bottom - top) * t;
					const float rowRadius = cone ? radius * t : radius;
					for (uint32_t i = 0; i < columns; i++) {
						const float u = static_cast<float>(i) / segments;
						const float angle = glm::two_pi<float>() * u;
						if (cone && row == 0) {
							// The tip: one per segment, its normal halfway round it (a single one would shade it flat)
							const float middle = glm::two_pi<float>() * (i + 0.5f) / segments;
							build.Add(glm::vec3(0.0f, top, 0.0f), sideNormal(middle), glm::vec2((i + 0.5f) / segments * around, 0.0f), tangentAt(middle), downwards);
							continue;
						}
						const glm::vec3 position(rowRadius * std::cos(angle), y, rowRadius * std::sin(angle));
						build.Add(position, sideNormal(angle), glm::vec2(u * around, t * down), tangentAt(angle), downwards);
					}
				}
				for (uint32_t row = 0; row < rows; row++) {
					for (uint32_t i = 0; i < segments; i++) {
						const uint32_t a = ring + row * columns + i, c = a + 1; // Upper
						const uint32_t b = a + columns, d = b + 1;              // Lower
						build.Triangle(a, b, d);
						if (!(cone && row == 0)) {
							build.Triangle(a, d, c);
						}
					}
				}
				if (!cone) {
					build.Disc(top, radius, true, segments, tiled, tile);
				}
				build.Disc(bottom, radius, false, segments, tiled, tile);
				break;
			}
			case MeshComponent::Type::Sphere: {
				// As RayTracingScene::AddSphere makes it: rings of latitude from the north pole (+Y)
				const float radius = std::max(mesh.radius, 1e-4f);
				const uint32_t columns = segments, rows = std::max(segments / 2, 2u);
				for (uint32_t row = 0; row <= rows; row++) {
					const float v = static_cast<float>(row) / rows;
					const float theta = v * glm::pi<float>();
					for (uint32_t column = 0; column <= columns; column++) {
						const float u = static_cast<float>(column) / columns;
						const float phi = u * glm::two_pi<float>();
						const glm::vec3 normal(std::sin(theta) * std::cos(phi), std::cos(theta), std::sin(theta) * std::sin(phi));
						build.Add(normal * radius, normal, glm::vec2(u, v), glm::vec3(-std::sin(phi), 0.0f, std::cos(phi)), glm::vec3(0.0f, -1.0f, 0.0f));
					}
				}
				for (uint32_t row = 0; row < rows; row++) {
					for (uint32_t column = 0; column < columns; column++) {
						const uint32_t a = row * (columns + 1) + column, b = a + columns + 1;
						if (row > 0) indices.insert(indices.end(), { a, a + 1, b });
						if (row < rows - 1) indices.insert(indices.end(), { a + 1, b + 1, b });
					}
				}
				break;
			}
			default:
				break;
			}
		}

		void ApplyShapeDetail(const MeshComponent& mesh, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
			std::vector<uint32_t>& indices, std::string* problem) {
			if (!mesh.detail.Active()) {
				return;
			}
			std::vector<Fox::Core::Loaders::GLTF::VertexData> data(vertices.size());
			for (size_t i = 0; i < vertices.size(); i++) {
				for (int c = 0; c < 3; c++) {
					data[i].position[c] = vertices[i].position[c];
					data[i].normal[c] = vertices[i].normal[c];
				}
				for (int c = 0; c < 4; c++) data[i].tangent[c] = vertices[i].tangent[c];
				data[i].texCoord[0] = vertices[i].uv[0];
				data[i].texCoord[1] = vertices[i].uv[1];
			}
			// A shape has no normal map of its own: without a height map it is only subdivided and rounded
			Fox::Graphics::Geometry::SurfaceDetailer detailer(mesh.detail);
			detailer.Apply(data, indices);
			if (problem) {
				*problem = detailer.Stats().problem;
			}
			vertices.assign(data.size(), Fox::Graphics::Vulkan::Vertex{});
			for (size_t i = 0; i < data.size(); i++) {
				for (int c = 0; c < 3; c++) {
					vertices[i].position[c] = data[i].position[c];
					vertices[i].normal[c] = data[i].normal[c];
				}
				vertices[i].position[3] = 1.0f;
				for (int c = 0; c < 4; c++) vertices[i].tangent[c] = data[i].tangent[c];
				vertices[i].uv[0] = data[i].texCoord[0];
				vertices[i].uv[1] = data[i].texCoord[1];
			}
		}
	}
}
