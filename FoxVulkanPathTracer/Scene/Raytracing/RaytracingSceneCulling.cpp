// Grid culling (RayTracingScene::SetGridCulling): only what lies in the grid cells the camera's view passes through
// (or, around a point, the cell a player stands in) is in the top level acceleration structure.
//
// The grid's cells are columns over the XZ plane, so the view's frustum (out to the view distance) is projected onto
// the plane: the convex hull of the camera and the four far corners. A cell is seen when its rectangle overlaps that
// hull (a separating axis test), then the seen cells grow by the margin. A summed area table of the cells in use
// answers "does this rectangle of cells hold one in use?" at once for each instance's bounds.

#include "FoxRenderer.h"

namespace Fox {
	namespace Scene {
		namespace RayTracing {

			namespace {
				// The convex hull of points on a plane, counter-clockwise (Andrew's monotone chain)
				std::vector<glm::vec2> ConvexHull(std::vector<glm::vec2> points) {
					std::sort(points.begin(), points.end(), [](const glm::vec2& a, const glm::vec2& b) { return a.x < b.x || (a.x == b.x && a.y < b.y); });
					if (points.size() < 3) {
						return points;
					}
					auto cross = [](const glm::vec2& o, const glm::vec2& a, const glm::vec2& b) {
						return (a.x - o.x) * (b.y - o.y) - (a.y - o.y) * (b.x - o.x);
					};
					std::vector<glm::vec2> hull(points.size() * 2);
					size_t k = 0;
					for (size_t i = 0; i < points.size(); i++) {
						while (k >= 2 && cross(hull[k - 2], hull[k - 1], points[i]) <= 0.0f) k--;
						hull[k++] = points[i];
					}
					for (size_t i = points.size() - 1, lower = k + 1; i-- > 0;) {
						while (k >= lower && cross(hull[k - 2], hull[k - 1], points[i]) <= 0.0f) k--;
						hull[k++] = points[i];
					}
					hull.resize(k > 1 ? k - 1 : k);
					return hull;
				}

				// Whether a rectangle overlaps a convex polygon (counter-clockwise): no edge of the polygon has the
				// whole rectangle outside it (the rectangle's own axes are tested by the caller's bounding box)
				bool RectOverlapsHull(const glm::vec2& lo, const glm::vec2& hi, const std::vector<glm::vec2>& hull) {
					if (hull.size() < 3) {
						return true; // Degenerate view: everything it spans counts
					}
					const glm::vec2 corners[4] = { lo, { hi.x, lo.y }, hi, { lo.x, hi.y } };
					for (size_t i = 0; i < hull.size(); i++) {
						const glm::vec2 a = hull[i], b = hull[(i + 1) % hull.size()];
						const glm::vec2 outward(b.y - a.y, a.x - b.x); // Right of a counter-clockwise edge: outside
						bool allOutside = true;
						for (const glm::vec2& c : corners) {
							if (glm::dot(outward, c - a) <= 0.0f) {
								allOutside = false;
								break;
							}
						}
						if (allOutside) {
							return false;
						}
					}
					return true;
				}

				// Bounds of a box under a matrix, on the XZ plane: (min x, min z, max x, max z)
				glm::vec4 BoundsXZ(const glm::mat4& matrix, const glm::vec3& lo, const glm::vec3& hi) {
					const glm::vec3 centre = (lo + hi) * 0.5f;
					const glm::vec3 extent = (hi - lo) * 0.5f;
					const glm::vec3 c(matrix * glm::vec4(centre, 1.0f));
					const glm::mat3 m(matrix);
					// Each world axis' half extent: the absolute matrix times the box's
					const float ex = std::abs(m[0][0]) * extent.x + std::abs(m[1][0]) * extent.y + std::abs(m[2][0]) * extent.z;
					const float ez = std::abs(m[0][2]) * extent.x + std::abs(m[1][2]) * extent.y + std::abs(m[2][2]) * extent.z;
					return glm::vec4(c.x - ex, c.z - ez, c.x + ex, c.z + ez);
				}
			}

			bool RayTracingScene::GetObjectWorldBounds(size_t object, glm::vec3& boundsMin, glm::vec3& boundsMax) const {
				if (object >= placements.size()) {
					return false;
				}
				const Placement& placement = placements[object];
				if (placement.record >= meshRecords.size() || !meshRecords[placement.record].hasBounds) {
					return false;
				}
				const MeshRecord& record = meshRecords[placement.record];
				const glm::mat4 matrix = placement.TracedMatrix();
				boundsMin = glm::vec3(std::numeric_limits<float>::max());
				boundsMax = glm::vec3(-std::numeric_limits<float>::max());
				auto add = [&](const glm::mat4& m) {
					for (int corner = 0; corner < 8; corner++) {
						const glm::vec3 local((corner & 1) ? record.boundsMax.x : record.boundsMin.x,
							(corner & 2) ? record.boundsMax.y : record.boundsMin.y,
							(corner & 4) ? record.boundsMax.z : record.boundsMin.z);
						const glm::vec3 world(m * glm::vec4(local, 1.0f));
						boundsMin = glm::min(boundsMin, world);
						boundsMax = glm::max(boundsMax, world);
					}
				};
				if (placement.items.empty()) {
					add(matrix);
				}
				else {
					for (const glm::mat4& item : placement.items) {
						add(matrix * item);
					}
				}
				return true;
			}

			bool RayTracingScene::IsObjectCulled(size_t object) const {
				if (object >= placements.size() || placements[object].instances.empty()) {
					return false;
				}
				const auto& of = placements[object].instances;
				return std::all_of(of.begin(), of.end(), [this](uint32_t i) { return i < instanceCulled.size() && instanceCulled[i]; });
			}

			void RayTracingScene::ComputeRecordBounds() {
				for (MeshRecord& record : meshRecords) {
					if (record.hasBounds) {
						continue;
					}
					uint32_t submeshCount = 0;
					for (int kind = 0; kind < SurfaceKindCount; kind++) submeshCount += record.count[kind];
					glm::vec3 lo(std::numeric_limits<float>::max()), hi(-std::numeric_limits<float>::max());
					bool any = false;
					for (uint32_t s = record.firstSubmesh; s < record.firstSubmesh + submeshCount && s < submeshes.size(); s++) {
						const auto& submesh = submeshes[s];
						const size_t end = std::min<size_t>(static_cast<size_t>(submesh.vertexOffset) + submesh.vertexCount, vertices.size());
						for (size_t v = submesh.vertexOffset; v < end; v++) {
							const glm::vec3 p(vertices[v].position[0], vertices[v].position[1], vertices[v].position[2]);
							lo = glm::min(lo, p);
							hi = glm::max(hi, p);
							any = true;
						}
					}
					if (!any && record.clusterMesh >= 0 && record.clusterMesh < static_cast<int>(clusterMeshes.size())) {
						// Traced through clusters: the sphere around them
						const glm::vec4 sphere = clusterMeshes[record.clusterMesh].bounds;
						if (sphere.w > 0.0f) {
							lo = glm::vec3(sphere) - glm::vec3(sphere.w);
							hi = glm::vec3(sphere) + glm::vec3(sphere.w);
							any = true;
						}
					}
					if (!any) {
						continue; // Nothing to measure: never culled
					}
					// A little room: trees lean in the wind, skinned meshes move away from their bind pose
					const glm::vec3 size = hi - lo;
					const float room = record.dynamic ? 0.5f : 0.05f;
					const glm::vec3 pad = size * room + glm::vec3(0.1f);
					record.boundsMin = lo - pad;
					record.boundsMax = hi + pad;
					record.hasBounds = true;
				}
			}

			void RayTracingScene::SetGridCulling(const CullGrid& settings, const CullView& view) {
				// Off: everything back in
				if (!settings.enabled) {
					if (std::any_of(instanceCulled.begin(), instanceCulled.end(), [](uint8_t c) { return c != 0; })) {
						tlasDirty = true;
					}
					instanceCulled.assign(instances.size(), 0);
					activeCells.clear();
					gridCullStats = GridCullStats{};
					return;
				}

				const auto started = std::chrono::steady_clock::now();
				ComputeRecordBounds(); // Those made after the build (the trees' clusters)

				const int columns = std::clamp(settings.cells.x, 1, 4096);
				const int rows = std::clamp(settings.cells.y, 1, 4096);
				const glm::vec2 cellSize = glm::max(settings.cellSize, glm::vec2(0.01f));
				const glm::vec2 origin = settings.origin;
				const int margin = std::clamp(settings.margin, 0, 64);

				// --- The view on the plane ---
				const float distance = std::max(settings.viewDistance, 0.1f);
				const glm::vec3 forward = glm::normalize(view.forward);
				glm::vec3 right = glm::cross(forward, view.up);
				right = glm::dot(right, right) > 1e-8f ? glm::normalize(right) : glm::vec3(1.0f, 0.0f, 0.0f);
				const glm::vec3 up = glm::normalize(glm::cross(right, forward));
				const float halfHeight = std::tan(std::clamp(view.fovY, 0.01f, 3.1f) * 0.5f) * distance;
				const float halfWidth = halfHeight * std::max(view.aspect, 0.01f);
				const glm::vec3 centre = view.position + forward * distance;
				std::vector<glm::vec2> points = { glm::vec2(view.position.x, view.position.z) };
				for (float sx : { -1.0f, 1.0f }) {
					for (float sy : { -1.0f, 1.0f }) {
						const glm::vec3 corner = centre + right * (sx * halfWidth) + up * (sy * halfHeight);
						points.emplace_back(corner.x, corner.z);
					}
				}
				const std::vector<glm::vec2> hull = ConvexHull(points);
				glm::vec2 hullLo(std::numeric_limits<float>::max()), hullHi(-std::numeric_limits<float>::max());
				for (const glm::vec2& p : points) {
					hullLo = glm::min(hullLo, p);
					hullHi = glm::max(hullHi, p);
				}

				// --- The cells it passes through ---
				std::vector<uint8_t> seen(static_cast<size_t>(columns) * rows, 0);
				auto cellOf = [&](float x, float z, int& cx, int& cz) {
					cx = static_cast<int>(std::floor((x - origin.x) / cellSize.x));
					cz = static_cast<int>(std::floor((z - origin.y) / cellSize.y));
				};
				int x0, z0, x1, z1;
				if (settings.aroundPoint) {
					// Only the point's own cell (none when it is off the grid: then only what reaches outside stays)
					hullLo = hullHi = glm::vec2(view.point.x, view.point.z);
				}
				cellOf(hullLo.x, hullLo.y, x0, z0);
				cellOf(hullHi.x, hullHi.y, x1, z1);
				x0 = std::max(x0, 0);
				z0 = std::max(z0, 0);
				x1 = std::min(x1, columns - 1);
				z1 = std::min(z1, rows - 1);
				for (int z = z0; z <= z1; z++) {
					for (int x = x0; x <= x1; x++) {
						const glm::vec2 lo = origin + glm::vec2(x, z) * cellSize;
						if (settings.aroundPoint || RectOverlapsHull(lo, lo + cellSize, hull)) {
							seen[static_cast<size_t>(z) * columns + x] = 1;
						}
					}
				}

				// Grown by the margin (along rows, then along columns)
				activeCells = seen;
				if (margin > 0) {
					std::vector<uint8_t> grown(activeCells.size(), 0);
					for (int z = 0; z < rows; z++) {
						for (int x = 0; x < columns; x++) {
							if (!seen[static_cast<size_t>(z) * columns + x]) continue;
							for (int dx = std::max(x - margin, 0); dx <= std::min(x + margin, columns - 1); dx++) grown[static_cast<size_t>(z) * columns + dx] = 1;
						}
					}
					for (int x = 0; x < columns; x++) {
						for (int z = 0; z < rows; z++) {
							if (!grown[static_cast<size_t>(z) * columns + x]) continue;
							for (int dz = std::max(z - margin, 0); dz <= std::min(z + margin, rows - 1); dz++) {
								uint8_t& cell = activeCells[static_cast<size_t>(dz) * columns + x];
								if (!cell) cell = 2;
							}
						}
					}
				}

				// Far cells out, seen or not: a cell's nearest point to the camera across the plane decides
				if (settings.maxDistance > 0.0f) {
					const glm::vec2 eye(view.position.x, view.position.z);
					const float reach = settings.maxDistance * settings.maxDistance;
					for (int z = 0; z < rows; z++) {
						for (int x = 0; x < columns; x++) {
							uint8_t& cell = activeCells[static_cast<size_t>(z) * columns + x];
							if (!cell) continue;
							const glm::vec2 lo = origin + glm::vec2(x, z) * cellSize;
							const glm::vec2 away = glm::clamp(eye, lo, lo + cellSize) - eye;
							if (glm::dot(away, away) > reach) cell = 0;
						}
					}
				}

				// Summed area table: cells in use in [0, x) x [0, z)
				std::vector<uint32_t> table(static_cast<size_t>(columns + 1) * (rows + 1), 0);
				uint32_t inUse = 0;
				for (int z = 0; z < rows; z++) {
					uint32_t rowSum = 0;
					for (int x = 0; x < columns; x++) {
						const uint32_t used = activeCells[static_cast<size_t>(z) * columns + x] ? 1u : 0u;
						rowSum += used;
						inUse += used;
						table[static_cast<size_t>(z + 1) * (columns + 1) + x + 1] = table[static_cast<size_t>(z) * (columns + 1) + x + 1] + rowSum;
					}
				}
				// Out of the structure: bounds (min x, min z, max x, max z) overlapping no cell in use
				auto culledBounds = [&](const glm::vec4& b) {
					int bx0, bz0, bx1, bz1;
					cellOf(b.x, b.y, bx0, bz0);
					cellOf(b.z, b.w, bx1, bz1);
					const bool reachesOutside = bx0 < 0 || bz0 < 0 || bx1 >= columns || bz1 >= rows;
					if (reachesOutside && settings.keepOutside) {
						return false;
					}
					bx0 = std::max(bx0, 0);
					bz0 = std::max(bz0, 0);
					bx1 = std::min(bx1, columns - 1);
					bz1 = std::min(bz1, rows - 1);
					if (bx0 > bx1 || bz0 > bz1) {
						return true; // Wholly outside (and outside does not stay)
					}
					const auto at = [&](int x, int z) { return table[static_cast<size_t>(z) * (columns + 1) + x]; };
					const uint32_t count = at(bx1 + 1, bz1 + 1) - at(bx0, bz1 + 1) - at(bx1 + 1, bz0) + at(bx0, bz0);
					return count == 0;
				};

				// --- Each instance ---
				const size_t before = instanceCulled.size();
				instanceCulled.resize(instances.size(), 0);
				bool changed = before != instances.size();
				GridCullStats stats;
				stats.cells = static_cast<uint32_t>(columns * rows);
				stats.activeCells = inUse;
				for (Placement& placement : placements) {
					const MeshRecord& record = meshRecords[placement.record];
					const glm::mat4 matrix = placement.TracedMatrix();
					uint32_t out = 0;
					if (!record.hasBounds) {
						for (uint32_t instance : placement.instances) {
							if (instance < instanceCulled.size() && instanceCulled[instance]) {
								instanceCulled[instance] = 0;
								changed = true;
							}
						}
						stats.keptInstances += static_cast<uint32_t>(placement.instances.size());
						continue;
					}
					// Bounds again only when the placement moved
					const bool moved = matrix != placement.cullMatrix || (!placement.items.empty() && placement.cullItemBounds.size() != placement.items.size());
					if (moved) {
						placement.cullMatrix = matrix;
						if (placement.items.empty()) {
							placement.cullBounds = BoundsXZ(matrix, record.boundsMin, record.boundsMax);
						}
						else {
							placement.cullItemBounds.resize(placement.items.size());
							for (size_t i = 0; i < placement.items.size(); i++) {
								placement.cullItemBounds[i] = BoundsXZ(matrix * placement.items[i], record.boundsMin, record.boundsMax);
							}
						}
					}
					if (placement.items.empty()) {
						const uint8_t culled = culledBounds(placement.cullBounds) ? 1 : 0;
						for (uint32_t instance : placement.instances) {
							if (instance >= instanceCulled.size()) continue;
							changed = changed || instanceCulled[instance] != culled;
							instanceCulled[instance] = culled;
						}
						out = culled ? static_cast<uint32_t>(placement.instances.size()) : 0;
					}
					else {
						// Each copy on its own: a scattered field keeps only the copies in view
						std::vector<int8_t> itemCulled(placement.items.size(), -1);
						for (size_t k = 0; k < placement.instances.size(); k++) {
							const uint32_t instance = placement.instances[k];
							const uint32_t item = k < placement.instanceItems.size() ? placement.instanceItems[k] : 0;
							if (instance >= instanceCulled.size() || item >= itemCulled.size()) continue;
							if (itemCulled[item] < 0) itemCulled[item] = culledBounds(placement.cullItemBounds[item]) ? 1 : 0;
							const uint8_t culled = static_cast<uint8_t>(itemCulled[item]);
							changed = changed || instanceCulled[instance] != culled;
							instanceCulled[instance] = culled;
							out += culled;
						}
					}
					stats.culledInstances += out;
					stats.keptInstances += static_cast<uint32_t>(placement.instances.size()) - out;
					if (out > 0 && out == placement.instances.size()) {
						stats.culledObjects++;
					}
				}
				stats.milliseconds = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count();
				gridCullStats = stats;
				if (changed) {
					tlasDirty = true; // The structure is built again with the instances now in
				}
			}
		}
	}
}
