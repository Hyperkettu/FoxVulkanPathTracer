#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Fracture.h"

#include <algorithm>
#include <numeric>
#include <random>

namespace Fox {

	namespace Scene {

		namespace {
			using Face = Fracture::Face;

			float PolygonArea(const std::vector<glm::vec3>& polygon, const glm::vec3& normal) {
				glm::vec3 sum(0.0f);
				for (size_t i = 1; i + 1 < polygon.size(); i++) {
					sum += glm::cross(polygon[i] - polygon[0], polygon[i + 1] - polygon[0]);
				}
				return 0.5f * std::abs(glm::dot(sum, normal));
			}

			// The box as six faces, counter-clockwise from outside: corners (n +- u +- v) * half, with u x v = n
			std::vector<Face> BoxFaces(const glm::vec3& half) {
				const glm::vec3 axes[6][3] = {
					{ { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } },
					{ { -1, 0, 0 }, { 0, 0, 1 }, { 0, 1, 0 } },
					{ { 0, 1, 0 }, { 0, 0, 1 }, { 1, 0, 0 } },
					{ { 0, -1, 0 }, { 1, 0, 0 }, { 0, 0, 1 } },
					{ { 0, 0, 1 }, { 1, 0, 0 }, { 0, 1, 0 } },
					{ { 0, 0, -1 }, { 0, 1, 0 }, { 1, 0, 0 } },
				};
				std::vector<Face> faces(6);
				for (int f = 0; f < 6; f++) {
					const glm::vec3 &n = axes[f][0], &u = axes[f][1], &v = axes[f][2];
					faces[f].normal = n;
					faces[f].tag = f;
					faces[f].polygon = { (n - u - v) * half, (n + u - v) * half, (n + u + v) * half, (n - u + v) * half };
				}
				return faces;
			}

			// Cuts away what is in front of the plane (dot(n, p) > d); the cut gets a face tagged tag. False when the
			// plane misses the piece.
			bool Clip(std::vector<Face>& faces, const glm::vec3& n, float d, int tag, float eps) {
				bool cuts = false;
				for (const Face& face : faces) {
					for (const glm::vec3& p : face.polygon) {
						if (glm::dot(n, p) - d > eps) {
							cuts = true;
							break;
						}
					}
					if (cuts) break;
				}
				if (!cuts) {
					return false;
				}
				std::vector<glm::vec3> cap;
				std::vector<Face> kept;
				kept.reserve(faces.size() + 1);
				for (Face& face : faces) {
					std::vector<glm::vec3> polygon;
					const size_t count = face.polygon.size();
					for (size_t i = 0; i < count; i++) {
						const glm::vec3& a = face.polygon[i];
						const glm::vec3& b = face.polygon[(i + 1) % count];
						const float da = glm::dot(n, a) - d, db = glm::dot(n, b) - d;
						if (da <= eps) {
							polygon.push_back(a);
							if (da >= -eps) cap.push_back(a);
						}
						if ((da < -eps && db > eps) || (da > eps && db < -eps)) {
							const glm::vec3 p = a + (b - a) * (da / (da - db));
							polygon.push_back(p);
							cap.push_back(p);
						}
					}
					if (polygon.size() >= 3) {
						face.polygon = std::move(polygon);
						kept.push_back(std::move(face));
					}
				}
				// The cut's face: its corners in order around their centre
				std::vector<glm::vec3> unique;
				for (const glm::vec3& p : cap) {
					bool seen = false;
					for (const glm::vec3& q : unique) {
						if (glm::dot(p - q, p - q) < eps * eps * 4.0f) {
							seen = true;
							break;
						}
					}
					if (!seen) unique.push_back(p);
				}
				if (unique.size() >= 3) {
					glm::vec3 center(0.0f);
					for (const glm::vec3& p : unique) center += p;
					center /= static_cast<float>(unique.size());
					const glm::vec3 u = glm::normalize(std::abs(n.x) < 0.9f ? glm::cross(glm::vec3(1, 0, 0), n) : glm::cross(glm::vec3(0, 1, 0), n));
					const glm::vec3 v = glm::cross(n, u);
					std::sort(unique.begin(), unique.end(), [&](const glm::vec3& a, const glm::vec3& b) {
						return std::atan2(glm::dot(a - center, v), glm::dot(a - center, u)) < std::atan2(glm::dot(b - center, v), glm::dot(b - center, u));
					});
					Face face;
					face.polygon = std::move(unique);
					face.normal = n;
					face.tag = tag;
					kept.push_back(std::move(face));
				}
				faces = std::move(kept);
				return true;
			}
		}

		std::shared_ptr<Fracture> Fracture::Make(const Settings& settingsIn) {
			auto fracture = std::make_shared<Fracture>();
			Settings& s = fracture->settings = settingsIn;
			s.size = glm::max(s.size, glm::vec3(0.01f));
			s.pieces = std::clamp(s.pieces, 1, 512);
			const glm::vec3 half = 0.5f * s.size;
			const float largest = std::max({ s.size.x, s.size.y, s.size.z });
			const float eps = 1e-5f * largest;

			// The seeds: scattered evenly (kept apart, against slivers), some drawn to the detail centre
			std::mt19937 random(s.seed * 2654435761u + 17u);
			std::uniform_real_distribution<float> unit(-1.0f, 1.0f);
			std::uniform_real_distribution<float> chance(0.0f, 1.0f);
			std::normal_distribution<float> gauss(0.0f, 1.0f);
			const float spacing = std::cbrt(s.size.x * s.size.y * s.size.z / static_cast<float>(s.pieces));
			const glm::vec3 focus = glm::clamp(s.detailCenter, -half, half);
			const float bias = std::clamp(s.detailBias, 0.0f, 1.0f);
			std::vector<glm::vec3> seeds;
			seeds.reserve(s.pieces);
			while (static_cast<int>(seeds.size()) < s.pieces) {
				glm::vec3 best(0.0f);
				float bestGap = -1.0f;
				const bool near = chance(random) < bias;
				const float wanted = (near ? 0.15f : 0.45f) * spacing;
				for (int attempt = 0; attempt < 40; attempt++) {
					glm::vec3 p = near ? focus + glm::vec3(gauss(random), gauss(random), gauss(random)) * (0.18f * largest)
						: glm::vec3(unit(random), unit(random), unit(random)) * half;
					p = glm::clamp(p, -half * 0.999f, half * 0.999f);
					float gap = 1e30f;
					for (const glm::vec3& q : seeds) gap = std::min(gap, glm::distance(p, q));
					if (gap > bestGap) {
						bestGap = gap;
						best = p;
					}
					if (gap >= wanted) break;
				}
				seeds.push_back(best);
			}

			// Each piece: the box, cut by the planes halfway to the other seeds, nearest first (once the next seed is
			// more than twice as far as the piece reaches, no plane can cut it any more)
			const int count = s.pieces;
			fracture->pieces.resize(count);
			std::vector<int> order(count);
			for (int i = 0; i < count; i++) {
				Piece& piece = fracture->pieces[i];
				std::vector<Face> faces = BoxFaces(half);
				std::iota(order.begin(), order.end(), 0);
				const glm::vec3 si = seeds[i];
				std::sort(order.begin(), order.end(), [&](int a, int b) { return glm::distance(si, seeds[a]) < glm::distance(si, seeds[b]); });
				float reach = glm::length(s.size);
				for (int j : order) {
					if (j == i) continue;
					const float distance = glm::distance(si, seeds[j]);
					if (distance * 0.5f > reach + eps) break;
					if (distance < 1e-6f) continue;
					const glm::vec3 n = (seeds[j] - si) / distance;
					if (Clip(faces, n, glm::dot(n, 0.5f * (si + seeds[j])), 6 + j, eps)) {
						reach = 0.0f;
						for (const Face& face : faces)
							for (const glm::vec3& p : face.polygon) reach = std::max(reach, glm::distance(si, p));
					}
				}
				// Faces worth keeping, and the piece's corners, volume and centre
				for (Face& face : faces) {
					face.area = PolygonArea(face.polygon, face.normal);
					if (face.area > eps * eps * 10.0f) piece.faces.push_back(std::move(face));
				}
				for (const Face& face : piece.faces) {
					for (const glm::vec3& p : face.polygon) {
						bool seen = false;
						for (const glm::vec3& q : piece.points) {
							if (glm::dot(p - q, p - q) < eps * eps * 4.0f) {
								seen = true;
								break;
							}
						}
						if (!seen) piece.points.push_back(p);
					}
				}
				glm::vec3 reference(0.0f);
				for (const glm::vec3& p : piece.points) reference += p;
				reference /= std::max<float>(1.0f, static_cast<float>(piece.points.size()));
				glm::vec3 weighted(0.0f);
				for (const Face& face : piece.faces) {
					for (size_t k = 1; k + 1 < face.polygon.size(); k++) {
						const glm::vec3 a = face.polygon[0] - reference, b = face.polygon[k] - reference, c = face.polygon[k + 1] - reference;
						const float volume = glm::dot(a, glm::cross(b, c)) / 6.0f;
						piece.volume += volume;
						weighted += volume * 0.25f * (reference + face.polygon[0] + face.polygon[k] + face.polygon[k + 1]); // The tetrahedron's centre
					}
				}
				piece.centroid = piece.volume > 1e-12f ? weighted / piece.volume : reference;
				for (const glm::vec3& p : piece.points) piece.radius = std::max(piece.radius, glm::distance(piece.centroid, p));
				for (const Face& face : piece.faces) {
					if (face.tag >= 6) piece.neighbors.push_back(face.tag - 6);
					if (face.tag == 3 && face.area > 1e-4f * s.size.x * s.size.z / count) piece.anchor = true;
				}
			}
			// Touching is mutual (a sliver of a face may have been dropped on one side only)
			for (int i = 0; i < count; i++) {
				for (int j : fracture->pieces[i].neighbors) {
					auto& other = fracture->pieces[j].neighbors;
					if (std::find(other.begin(), other.end(), i) == other.end()) other.push_back(i);
				}
			}

			// Chunks: the pieces nearest to each of a few of the seeds
			const int chunks = std::min(s.chunks, count);
			for (int i = 0; i < count; i++) {
				Piece& piece = fracture->pieces[i];
				if (chunks <= 1) {
					piece.chunk = i;
					continue;
				}
				float nearest = 1e30f;
				for (int c = 0; c < chunks; c++) {
					const float distance = glm::distance(piece.centroid, seeds[c * count / chunks]);
					if (distance < nearest) {
						nearest = distance;
						piece.chunk = c;
					}
				}
			}
			return fracture;
		}

		void Fracture::Triangles(size_t pieceIndex, bool inside, float tiling, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
			std::vector<uint32_t>& indices) const {
			const Piece& piece = pieces[pieceIndex];
			for (const Face& face : piece.faces) {
				if ((face.tag >= 6) != inside) {
					continue;
				}
				// UVs projected along the face's main axis, upright on the sides
				const glm::vec3 n = face.normal;
				const glm::vec3 a = glm::abs(n);
				glm::vec3 U, V;
				if (a.x >= a.y && a.x >= a.z) {
					U = glm::vec3(0.0f, 0.0f, n.x > 0.0f ? -1.0f : 1.0f);
					V = glm::vec3(0.0f, -1.0f, 0.0f);
				}
				else if (a.y >= a.z) {
					U = glm::vec3(1.0f, 0.0f, 0.0f);
					V = glm::vec3(0.0f, 0.0f, n.y > 0.0f ? 1.0f : -1.0f);
				}
				else {
					U = glm::vec3(n.z > 0.0f ? 1.0f : -1.0f, 0.0f, 0.0f);
					V = glm::vec3(0.0f, -1.0f, 0.0f);
				}
				glm::vec3 tangent = U - n * glm::dot(U, n);
				tangent = glm::dot(tangent, tangent) > 1e-8f ? glm::normalize(tangent) : glm::vec3(1.0f, 0.0f, 0.0f);
				const float handedness = glm::dot(glm::cross(n, tangent), V) >= 0.0f ? 1.0f : -1.0f;

				const uint32_t first = static_cast<uint32_t>(vertices.size());
				for (const glm::vec3& p : face.polygon) {
					Fox::Graphics::Vulkan::Vertex vertex{};
					vertex.position[0] = p.x;
					vertex.position[1] = p.y;
					vertex.position[2] = p.z;
					vertex.normal[0] = n.x;
					vertex.normal[1] = n.y;
					vertex.normal[2] = n.z;
					vertex.uv[0] = glm::dot(p, U) * tiling;
					vertex.uv[1] = glm::dot(p, V) * tiling;
					vertex.tangent[0] = tangent.x;
					vertex.tangent[1] = tangent.y;
					vertex.tangent[2] = tangent.z;
					vertex.tangent[3] = handedness;
					vertices.push_back(vertex);
				}
				for (uint32_t k = 1; k + 1 < face.polygon.size(); k++) {
					indices.insert(indices.end(), { first, first + k, first + k + 1 });
				}
			}
		}
	}
}
