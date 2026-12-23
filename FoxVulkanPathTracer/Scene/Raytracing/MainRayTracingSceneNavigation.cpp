// Navigation: agents (NavAgentComponent) walking over the ground on paths found with A* (Scene/Navigation.h)

#include "FoxRenderer.h"

#include <chrono>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using Fox::Scene::NavAgentComponent;
				using Fox::Scene::MeshComponent;
				const glm::vec3 UP(0.0f, 1.0f, 0.0f);
				constexpr int MAX_CELLS = 1024; // A side of the grid at most

				// Whether a triangle (seen from above) overlaps the square from low to high: separating axes
				bool TriangleOverlapsSquare(const glm::vec2 (&v)[3], const glm::vec2& low, const glm::vec2& high) {
					if (std::max({ v[0].x, v[1].x, v[2].x }) < low.x || std::min({ v[0].x, v[1].x, v[2].x }) > high.x
						|| std::max({ v[0].y, v[1].y, v[2].y }) < low.y || std::min({ v[0].y, v[1].y, v[2].y }) > high.y) {
						return false;
					}
					const glm::vec2 corners[4] = { low, glm::vec2(high.x, low.y), high, glm::vec2(low.x, high.y) };
					for (int e = 0; e < 3; e++) {
						const glm::vec2 edge = v[(e + 1) % 3] - v[e];
						const glm::vec2 axis(-edge.y, edge.x);
						if (glm::dot(axis, axis) < 1e-14f) {
							continue;
						}
						float t0 = 1e30f, t1 = -1e30f, s0 = 1e30f, s1 = -1e30f;
						for (int i = 0; i < 3; i++) {
							const float t = glm::dot(v[i], axis);
							t0 = std::min(t0, t);
							t1 = std::max(t1, t);
						}
						for (const glm::vec2& corner : corners) {
							const float t = glm::dot(corner, axis);
							s0 = std::min(s0, t);
							s1 = std::max(s1, t);
						}
						if (t1 < s0 || s1 < t0) {
							return false;
						}
					}
					return true;
				}

				float WrapAngle(float angle) {
					while (angle > glm::pi<float>()) angle -= glm::two_pi<float>();
					while (angle < -glm::pi<float>()) angle += glm::two_pi<float>();
					return angle;
				}
			}

			bool MainRayTracingScene::RaycastGround(const glm::vec3& origin, const glm::vec3& direction, glm::vec3& hit) const {
				if (environment.terrain && terrainPlaced) {
					return terrain.Raycast(origin, direction, hit);
				}
				if (!environment.ground || std::abs(direction.y) < 1e-6f) {
					return false;
				}
				const float t = (environment.groundHeight - origin.y) / direction.y;
				if (t <= 0.0f) {
					return false;
				}
				hit = origin + direction * t;
				return true;
			}

			bool MainRayTracingScene::IsNavAgentPart(Entity entity) const {
				for (Entity e = entity; graph.IsValid(e); e = graph.GetParent(e)) {
					const NavAgentComponent* agent = graph.GetRegistry().TryGet<NavAgentComponent>(e);
					if (agent && agent->enabled) {
						return true;
					}
				}
				return false;
			}

			const MainRayTracingScene::ModelShape* MainRayTracingScene::ModelShapeOf(const std::string& file) {
				auto found = modelShapes.find(file);
				if (found != modelShapes.end()) {
					return found->second.get();
				}
				std::shared_ptr<ModelShape> shape;
				try {
					const auto& model = LoadModel(file, false);
					shape = std::make_shared<ModelShape>();
					const auto& vertices = model.GetVertices();
					shape->positions.reserve(vertices.size());
					for (const auto& vertex : vertices) {
						shape->positions.emplace_back(vertex.position[0], vertex.position[1], vertex.position[2]);
					}
					// Each submesh where its node puts it (as RayTracingScene::AddMeshGeometry bakes it)
					const auto& submeshes = model.GetSubmeshesForGPU();
					const auto& instances = model.GetInstanceData();
					for (size_t i = 0; i < submeshes.size() && i < instances.size(); i++) {
						const glm::mat4& node = instances[i].transform;
						if (node == glm::mat4(1.0f)) {
							continue;
						}
						const size_t first = submeshes[i].vertexOffset;
						const size_t end = std::min(shape->positions.size(), first + submeshes[i].vertexCount);
						for (size_t v = first; v < end; v++) {
							shape->positions[v] = glm::vec3(node * glm::vec4(shape->positions[v], 1.0f));
						}
					}
					shape->indices.assign(model.GetIndices().begin(), model.GetIndices().end());
					shape->low = glm::vec3(1e30f);
					shape->high = glm::vec3(-1e30f);
					for (const glm::vec3& p : shape->positions) {
						shape->low = glm::min(shape->low, p);
						shape->high = glm::max(shape->high, p);
					}
					if (shape->positions.empty() || shape->indices.size() < 3) {
						shape.reset();
					}
				}
				catch (const std::exception& e) {
					std::cout << "Navigation: " << file << " could not be loaded (" << e.what() << "): not an obstacle\n";
					shape.reset();
				}
				modelShapes[file] = shape;
				return shape.get();
			}

			void MainRayTracingScene::MakeNavSpans(const MeshComponent& mesh, NavFootprint& footprint, float cell, const glm::ivec2& first, const glm::ivec2& last) {
				footprint.spans.clear();
				const glm::mat4& world = footprint.world;
				const float halfCell = 0.5f * cell;
				auto cellCentre = [&](int c, int r) { return navOrigin + (glm::vec2(c, r) + 0.5f) * cell; };

				if (footprint.rough) {
					for (int r = first.y; r <= last.y; r++) {
						for (int c = first.x; c <= last.x; c++) {
							footprint.spans.push_back({ c, r, footprint.low.y, footprint.high.y });
						}
					}
				}
				else if (mesh.type == MeshComponent::Type::Sphere) {
					const glm::vec3 centre(world[3]);
					const float radius = 0.5f * (footprint.high.y - footprint.low.y);
					for (int r = first.y; r <= last.y; r++) {
						for (int c = first.x; c <= last.x; c++) {
							// Its nearest point of the cell to the centre (a disc as wide as the cell around it)
							const float d = std::max(0.0f, glm::distance(cellCentre(c, r), glm::vec2(centre.x, centre.z)) - halfCell * 1.4142f);
							if (d < radius) {
								const float half = std::sqrt(radius * radius - d * d);
								footprint.spans.push_back({ c, r, centre.y - half, centre.y + half });
							}
						}
					}
				}
				else if (!footprint.shape) {
					// A trunk or a box: where the upright line through the cell's centre is inside it
					const glm::vec3 low(-footprint.dimensions.x, mesh.type == MeshComponent::Type::Tree ? footprint.dimensions.w : -footprint.dimensions.y, -footprint.dimensions.z);
					const glm::vec3 high(footprint.dimensions.x, footprint.dimensions.y, footprint.dimensions.z);
					const glm::mat4 toLocal = glm::inverse(world);
					const glm::vec3 up(toLocal[1]);
					for (int r = first.y; r <= last.y; r++) {
						for (int c = first.x; c <= last.x; c++) {
							const glm::vec2 p = cellCentre(c, r);
							float y0 = footprint.low.y, y1 = footprint.high.y;
							const glm::vec3 a(toLocal * glm::vec4(p.x, y0, p.y, 1.0f));
							float t0 = 0.0f, t1 = y1 - y0;
							for (int axis = 0; axis < 3 && t0 <= t1; axis++) {
								if (std::abs(up[axis]) < 1e-9f) {
									if (a[axis] < low[axis] || a[axis] > high[axis]) {
										t1 = -1.0f;
									}
									continue;
								}
								const float ta = (low[axis] - a[axis]) / up[axis], tb = (high[axis] - a[axis]) / up[axis];
								t0 = std::max(t0, std::min(ta, tb));
								t1 = std::min(t1, std::max(ta, tb));
							}
							if (t0 <= t1) {
								footprint.spans.push_back({ c, r, y0 + t0, y0 + t1 });
							}
						}
					}
				}
				else {
					// Every triangle is in the cells it covers (from above), at its heights there. A cell's heights that
					// touch are one: a few per cell are left of any number of triangles
					const ModelShape& shape = *footprint.shape;
					std::vector<glm::vec3> placed(shape.positions.size());
					for (size_t i = 0; i < placed.size(); i++) {
						placed[i] = glm::vec3(world * glm::vec4(shape.positions[i], 1.0f));
					}
					const int columns = last.x - first.x + 1, rows = last.y - first.y + 1;
					std::vector<std::vector<glm::vec2>> cells(static_cast<size_t>(columns) * rows);
					auto add = [&](int c, int r, float low, float high) {
						auto& heights = cells[static_cast<size_t>(r - first.y) * columns + (c - first.x)];
						for (size_t i = 0; i < heights.size();) {
							if (heights[i].x <= high && heights[i].y >= low) {
								low = std::min(low, heights[i].x);
								high = std::max(high, heights[i].y);
								heights[i] = heights.back();
								heights.pop_back();
								i = 0; // (Wider now: perhaps it touches one passed over before)
							}
							else {
								i++;
							}
						}
						heights.emplace_back(low, high);
					};
					for (size_t t = 0; t + 2 < shape.indices.size(); t += 3) {
						const glm::vec3& a = placed[shape.indices[t]];
						const glm::vec3& b = placed[shape.indices[t + 1]];
						const glm::vec3& d = placed[shape.indices[t + 2]];
						const float top = std::max({ a.y, b.y, d.y }), bottom = std::min({ a.y, b.y, d.y });
						const glm::vec2 flat[3] = { glm::vec2(a.x, a.z), glm::vec2(b.x, b.z), glm::vec2(d.x, d.z) };
						const glm::ivec2 low = glm::max(glm::ivec2(glm::floor((glm::min(glm::min(flat[0], flat[1]), flat[2]) - navOrigin) / cell)), first);
						const glm::ivec2 high = glm::min(glm::ivec2(glm::floor((glm::max(glm::max(flat[0], flat[1]), flat[2]) - navOrigin) / cell)), last);
						if (low.x > high.x || low.y > high.y) {
							continue;
						}
						const glm::vec3 normal = glm::cross(b - a, d - a);
						const float length = glm::length(normal);
						// Not steep: its height over the cell from its plane; steep (a wall): all of its heights
						const bool sloped = length > 0.0f && std::abs(normal.y) > 0.2f * length;
						auto planeHeight = [&](float x, float z) {
							return glm::clamp(a.y - (normal.x * (x - a.x) + normal.z * (z - a.z)) / normal.y, bottom, top);
						};
						const bool single = low == high;
						for (int r = low.y; r <= high.y; r++) {
							for (int c = low.x; c <= high.x; c++) {
								const glm::vec2 centre = cellCentre(c, r);
								const glm::vec2 from = centre - halfCell, to = centre + halfCell;
								if (!single && !TriangleOverlapsSquare(flat, from, to)) {
									continue;
								}
								float spanLow = bottom, spanHigh = top;
								if (sloped) {
									const float h[4] = { planeHeight(from.x, from.y), planeHeight(to.x, from.y), planeHeight(from.x, to.y), planeHeight(to.x, to.y) };
									spanLow = std::min({ h[0], h[1], h[2], h[3] });
									spanHigh = std::max({ h[0], h[1], h[2], h[3] });
								}
								add(c, r, spanLow, spanHigh);
							}
						}
					}
					for (int r = 0; r < rows; r++) {
						for (int c = 0; c < columns; c++) {
							for (const glm::vec2& heights : cells[static_cast<size_t>(r) * columns + c]) {
								footprint.spans.push_back({ first.x + c, first.y + r, heights.x, heights.y });
							}
						}
					}
				}
				footprint.spans.shrink_to_fit();
				footprint.made = true;
			}

			std::shared_ptr<Fox::Scene::NavigationGrid> MainRayTracingScene::BuildNavigationGrid(Entity agent, const NavAgentComponent& settings, bool onTerrain,
				const glm::ivec2& first, int columns, int rows, float cell, size_t& obstacles) {
				auto& registry = graph.GetRegistry();
				auto gridPointer = std::make_shared<Fox::Scene::NavigationGrid>();
				auto& grid = *gridPointer;
				grid.Create(navOrigin + glm::vec2(first) * cell, columns, rows, cell);

				// The ground: a terrain's heights are kept, for all of its cells
				if (onTerrain) {
					const int side = std::max(1, static_cast<int>(std::ceil(terrain.settings.size / cell)));
					if (navHeights.size() > 4) {
						navHeights.clear();
					}
					std::vector<float>& heights = navHeights[cell];
					if (heights.size() != static_cast<size_t>(side) * side) {
						heights.resize(static_cast<size_t>(side) * side);
						for (int r = 0; r < side; r++) {
							for (int c = 0; c < side; c++) {
								const glm::vec2 p = navOrigin + (glm::vec2(c, r) + 0.5f) * cell;
								heights[static_cast<size_t>(r) * side + c] = GetGroundHeightAt(p.x, p.y);
							}
						}
					}
					for (int r = 0; r < rows; r++) {
						for (int c = 0; c < columns; c++) {
							const int x = glm::clamp(first.x + c, 0, side - 1), z = glm::clamp(first.y + r, 0, side - 1);
							grid.Height(c, r) = heights[static_cast<size_t>(z) * side + x];
						}
					}
				}
				else {
					for (int r = 0; r < rows; r++) {
						for (int c = 0; c < columns; c++) {
							grid.Height(c, r) = environment.groundHeight;
						}
					}
				}

				const float step = std::max(settings.maxStep, 0.0f);
				const float height = std::max(settings.height, step + 0.05f);

				// Obstacles: what stands up into the space it walks through, higher above the ground than a step and
				// lower than its head. Models by their triangles, spheres by their sphere, trees by their trunk, and
				// physics bodies where they are now. Not agents: they move.
				if (navFootprints.size() > 4) {
					navFootprints.clear();
				}
				auto& footprints = navFootprints[cell];
				if (footprints.size() > 2 * registry.Count<MeshComponent>() + 64) {
					footprints.clear(); // Mostly of entities that are gone
				}
				const glm::ivec2 end = first + glm::ivec2(columns, rows) - 1;
				const float halfCell = 0.5f * cell;
				registry.Each<MeshComponent>([&](Entity entity, MeshComponent& mesh) {
					if (!mesh.enabled) {
						return;
					}
					const bool isTree = mesh.type == MeshComponent::Type::Tree;
					const ModelShape* shape = nullptr;
					glm::vec4 dimensions(0.0f); // Half its size (w: where a trunk starts)
					if (isTree) {
						if (!mesh.tree) {
							return;
						}
						const auto& trunk = mesh.tree->shape;
						const float radius = std::max(0.05f, trunk.trunkRadius * 0.5f * (1.0f + trunk.trunkTaper));
						dimensions = glm::vec4(radius, trunk.trunkLength, radius, 0.0f);
					}
					else if (mesh.type == MeshComponent::Type::Sphere) {
						dimensions = glm::vec4(mesh.radius);
					}
					else if (mesh.IsShape()) {
						dimensions = glm::vec4(glm::max(Fox::Scene::ShapeHalfExtents(mesh), glm::vec3(0.01f)), 0.0f);
					}
					else {
						shape = mesh.file.empty() ? nullptr : ModelShapeOf(mesh.file);
						if (!shape) {
							return;
						}
					}
					const glm::mat4 world = graph.GetWorldMatrix(entity);
					const glm::vec3 scale(glm::length(glm::vec3(world[0])), glm::length(glm::vec3(world[1])), glm::length(glm::vec3(world[2])));
					if (shape == nullptr && mesh.type != MeshComponent::Type::Sphere) {
						// The trunk (the crown is above it), or a shape's box, grown by half a cell so a thin one is not missed
						const glm::vec3 grow = halfCell / glm::max(scale, glm::vec3(1e-4f));
						dimensions += glm::vec4(grow, 0.0f);
						dimensions.w = isTree ? -grow.y : 0.0f;
					}

					// As it was: its footprint too. Else it is made again, once a path comes near
					NavFootprint& footprint = footprints[entity];
					if (footprint.world != world || footprint.dimensions != dimensions || footprint.shape != shape) {
						footprint.moves++;
						footprint.movedAt = navClock;
						footprint.made = false;
						footprint.rough = false;
						footprint.world = world;
						footprint.dimensions = dimensions;
						footprint.shape = shape;
						if (mesh.type == MeshComponent::Type::Sphere) {
							const float radius = mesh.radius * std::max({ scale.x, scale.y, scale.z });
							footprint.low = glm::vec3(world[3]) - radius;
							footprint.high = glm::vec3(world[3]) + radius;
						}
						else {
							const glm::vec3 low = shape ? shape->low : glm::vec3(-dimensions.x, isTree ? dimensions.w : -dimensions.y, -dimensions.z);
							const glm::vec3 high = shape ? shape->high : glm::vec3(dimensions);
							footprint.low = glm::vec3(1e30f);
							footprint.high = glm::vec3(-1e30f);
							for (int i = 0; i < 8; i++) {
								const glm::vec3 p = glm::vec3(world * glm::vec4((i & 1) ? high.x : low.x, (i & 2) ? high.y : low.y, (i & 4) ? high.z : low.z, 1.0f));
								footprint.low = glm::min(footprint.low, p);
								footprint.high = glm::max(footprint.high, p);
							}
						}
						// Something small that keeps moving (a potion turning in the air): its box will do, not all its
						// triangles again for every path
						footprint.rough = shape && footprint.moves > 1 && footprint.high.x - footprint.low.x <= 1.2f && footprint.high.z - footprint.low.z <= 1.2f;
					}
					else if (footprint.rough && navClock - footprint.movedAt > 0.5) {
						footprint.rough = false; // It has come to rest: exactly
						footprint.made = false;
					}

					const glm::ivec2 low(glm::floor((glm::vec2(footprint.low.x, footprint.low.z) - navOrigin) / cell));
					const glm::ivec2 high(glm::floor((glm::vec2(footprint.high.x, footprint.high.z) - navOrigin) / cell));
					const glm::ivec2 near0 = glm::max(low, first), near1 = glm::min(high, end);
					if (near0.x > near1.x || near0.y > near1.y || !graph.IsActiveInGame(entity) || entity == agent || graph.IsAncestorOf(agent, entity)
						|| IsNavAgentPart(entity) || WalksThroughFoliage(entity)) {
						return;
					}
					bool whole = true;
					if (!footprint.made) {
						// Quickly out when it is under or over the heights it walks through there
						float lowest = 1e30f, highest = -1e30f;
						for (int r = near0.y; r <= near1.y; r++) {
							for (int c = near0.x; c <= near1.x; c++) {
								const float ground = grid.Height(c - first.x, r - first.y);
								lowest = std::min(lowest, ground);
								highest = std::max(highest, ground);
							}
						}
						if (footprint.low.y > highest + height || footprint.high.y < lowest + step) {
							return;
						}
						// (Something enormous: only its cells here, and not kept)
						const glm::i64vec2 size = glm::i64vec2(high - low) + int64_t(1);
						whole = size.x * size.y <= (1 << 20);
						MakeNavSpans(mesh, footprint, cell, whole ? low : near0, whole ? high : near1);
					}
					bool blocks = false;
					for (const NavFootprint::Span& span : footprint.spans) {
						const int c = span.column - first.x, r = span.row - first.y;
						if (c < 0 || r < 0 || c >= columns || r >= rows) {
							continue;
						}
						const float ground = grid.Height(c, r);
						if (span.high > ground + step && span.low < ground + height) {
							grid.Block(c, r);
							blocks = true;
						}
					}
					footprint.made = whole;
					obstacles += blocks ? 1 : 0;
				});

				// Water deeper than it wades through
				registry.Each<Fox::Scene::WaterComponent>([&](Entity entity, Fox::Scene::WaterComponent& water) {
					if (!water.enabled || !graph.IsActiveInGame(entity)) {
						return;
					}
					const glm::vec3 centre(graph.GetWorldMatrix(entity)[3]);
					const glm::vec2 half = 0.5f * water.size;
					int c0, r0, c1, r1;
					grid.CellAt(centre.x - half.x, centre.z - half.y, c0, r0);
					grid.CellAt(centre.x + half.x, centre.z + half.y, c1, r1);
					c0 = std::max(c0, 0);
					r0 = std::max(r0, 0);
					c1 = std::min(c1, columns - 1);
					r1 = std::min(r1, rows - 1);
					for (int r = r0; r <= r1; r++) {
						for (int c = c0; c <= c1; c++) {
							const glm::vec2 p = grid.CellCentre(c, r);
							float level = centre.y;
							glm::vec3 normal;
							glm::vec2 flow;
							if (water.placed && water.simulation) {
								float surface;
								if (water.simulation->SampleSurface(p.x, p.y, surface, normal, flow)) {
									level = surface;
								}
							}
							if (level - grid.Height(c, r) > settings.maxWaterDepth) {
								grid.Block(c, r);
							}
						}
					}
				});
				return gridPointer;
			}

			Fox::Scene::NavigationGrid::Result MainRayTracingScene::FindPath(Entity agent, const glm::vec3& from, const glm::vec3& to, std::string& status,
				std::shared_ptr<const Fox::Scene::NavigationGrid>* keep, std::shared_ptr<Fox::Scene::NavigationSearch>* background) {
				using Search = Fox::Scene::NavigationSearch;
				const auto started = std::chrono::steady_clock::now();
				auto& registry = graph.GetRegistry();
				NavAgentComponent defaults;
				NavAgentComponent* settings = registry.TryGet<NavAgentComponent>(agent);
				if (!settings) {
					settings = &defaults;
				}

				// The grid: over the terrain, or over the ground plane around the way there
				const bool onTerrain = environment.terrain && terrainPlaced && terrain.IsCreated();
				if (!onTerrain && !environment.ground) {
					status = "No ground to walk on (Environment: ground plane or terrain)";
					return {};
				}
				const glm::vec2 a(from.x, from.z), b(to.x, to.z);
				const float size = onTerrain ? terrain.settings.size : 0.0f;
				const glm::vec2 terrainLow = onTerrain ? glm::vec2(terrain.settings.position.x, terrain.settings.position.z) - 0.5f * size : glm::vec2(0.0f);
				const glm::vec2 terrainHigh = terrainLow + size;
				if (onTerrain && (glm::any(glm::lessThan(glm::min(a, b), terrainLow)) || glm::any(glm::greaterThan(glm::max(a, b), terrainHigh)))) {
					status = "Off the terrain: agents walk on it";
					return {};
				}
				// On whole cells, the same ones for every path: what is open ground for one is for the next too, and
				// obstacles keep their footprints
				if (navOrigin != terrainLow) {
					navOrigin = terrainLow;
					navFootprints.clear();
					navHeights.clear();
				}

				Search nearSearch;
				float cell = 0.0f;
				size_t obstacles = 0;
				auto prepare = [&](Search& search, const glm::vec2& corner, const glm::vec2& farCorner) {
					cell = glm::clamp(settings->cellSize, 0.1f, 5.0f);
					cell = std::max(cell, std::max(farCorner.x - corner.x, farCorner.y - corner.y) / MAX_CELLS);
					const glm::ivec2 first(glm::floor((corner - navOrigin) / cell));
					const glm::vec2 extent = farCorner - (navOrigin + glm::vec2(first) * cell);
					const int columns = std::max(1, static_cast<int>(std::ceil(extent.x / cell)));
					const int rows = std::max(1, static_cast<int>(std::ceil(extent.y / cell)));
					obstacles = 0;
					search.from = from;
					search.to = to;
					search.radius = std::max(settings->radius, 0.0f);
					search.steep = onTerrain;
					search.rules.maxSlope = std::tan(glm::radians(glm::clamp(settings->maxSlope, 1.0f, 89.0f)));
					search.rules.maxStep = std::max(settings->maxStep, 0.0f);
					search.grid = BuildNavigationGrid(agent, *settings, onTerrain, first, columns, rows, cell, obstacles);
				};
				// Around the way (room to go round what is in it), within the terrain
				const float margin = std::max(onTerrain ? 30.0f : 20.0f, 0.5f * glm::distance(a, b));
				glm::vec2 corner = glm::min(a, b) - margin, farCorner = glm::max(a, b) + margin;
				bool canWiden = false; // There is more terrain than the part searched
				if (onTerrain) {
					corner = glm::max(corner, terrainLow);
					farCorner = glm::min(farCorner, terrainHigh);
					canWiden = farCorner.x - corner.x < size || farCorner.y - corner.y < size;
				}
				prepare(nearSearch, corner, farCorner);
				nearSearch.Run();
				Search* used = &nearSearch;

				// No way near by: perhaps a longer one, round a cliff or a lake. If not, as near as it can get from here
				auto sameTrip = [&](const glm::vec3& otherFrom, const glm::vec3& otherTo) {
					return glm::distance(from, otherFrom) < 3.0f && glm::distance(to, otherTo) < 3.0f;
				};
				const bool justFailed = settings->wideSearchWait > 0.0f && sameTrip(settings->wideSearchFrom, settings->wideSearchTo);
				std::shared_ptr<Search> wide;
				if (canWiden && !nearSearch.result.reachesGoal && !justFailed) {
					const bool looking = background && *background && sameTrip((*background)->from, (*background)->to);
					if (!background || (!looking && navSearches.size() >= 4)) { // (Many at once: this one now)
						if (background) {
							background->reset();
						}
						const size_t nearObstacles = obstacles;
						wide = std::make_shared<Search>();
						prepare(*wide, terrainLow, terrainHigh);
						wide->Run();
						if (wide->result.reachesGoal) {
							used = wide.get();
						}
						else {
							obstacles = nearObstacles;
							settings->wideSearchWait = 3.0f;
							settings->wideSearchFrom = from;
							settings->wideSearchTo = to;
						}
					}
					else if (!looking) {
						wide = std::make_shared<Search>();
						prepare(*wide, terrainLow, terrainHigh);
						*background = wide;
						navSearches.push_back(std::async(std::launch::async, [wide] { wide->Run(); }));
					}
				}
				else if (background) {
					background->reset(); // (One still running finishes for nobody)
				}
				if (keep) {
					*keep = used->grid;
				}

				const Fox::Scene::NavigationGrid::Result& result = used->result;
				const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
				char text[256];
				if (!result.found) {
					std::snprintf(text, sizeof(text), "No way: nowhere open to walk near it (%.1f ms)", ms);
				}
				else {
					float length = 0.0f;
					for (size_t i = 1; i < result.points.size(); i++) {
						length += glm::distance(result.points[i - 1], result.points[i]);
					}
					std::snprintf(text, sizeof(text), "%s%.1f m, %zu turns (%dx%d cells of %.2f m, %zu obstacles, %zu searched, %.1f ms)",
						result.reachesGoal ? "" : "Cannot reach the target, going as near as it can: ", length,
						result.points.size() > 2 ? result.points.size() - 2 : 0, used->grid->Columns(), used->grid->Rows(), used->grid->CellSize(), obstacles, result.expanded, ms);
				}
				status = text;
				return result;
			}

			void MainRayTracingScene::SetNavTarget(Entity agent, const glm::vec3& target) {
				if (!graph.IsValid(agent)) {
					return;
				}
				auto& registry = graph.GetRegistry();
				NavAgentComponent* nav = registry.TryGet<NavAgentComponent>(agent);
				if (!nav) {
					nav = &registry.Add<NavAgentComponent>(agent);
				}
				nav->target = target;
				nav->hasTarget = true;
				nav->Invalidate();
				nav->replanTimer = 0.0f;
			}

			void MainRayTracingScene::InvalidatePaths() {
				navHeights.clear(); // (The ground may be another)
				graph.GetRegistry().Each<NavAgentComponent>([](Entity, NavAgentComponent& nav) {
					nav.wideSearch.reset();
					nav.Invalidate();
					nav.replanTimer = 0.0f;
				});
			}

			// --- Audio ---

			namespace {
				Fox::Audio::AudioEngine::Vec3 ToAudio(const glm::vec3& v) { return { v.x, v.y, v.z }; }
			}

			bool MainRayTracingScene::PlayEntitySound(Entity entity) {
				Fox::Audio::AudioEngine* engine = GetAudio();
				auto* sound = graph.IsValid(entity) ? graph.GetRegistry().TryGet<Fox::Scene::SoundComponent>(entity) : nullptr;
				if (!engine || !sound || !sound->enabled || sound->file.empty()) {
					return false;
				}
				if (sound->voice != 0) {
					engine->Stop(sound->voice);
				}
				if (sound->music) {
					sound->voice = engine->PlayMusic(sound->file, sound->loop, sound->volume, 0.5f);
				}
				else {
					Fox::Audio::AudioEngine::PlayOptions options;
					options.volume = sound->volume;
					options.pitch = sound->pitch;
					options.loop = sound->loop;
					options.spatial = sound->spatial;
					options.position = ToAudio(glm::vec3(graph.GetWorldMatrix(entity)[3]));
					options.minDistance = sound->minDistance;
					options.maxDistance = sound->maxDistance;
					sound->voice = engine->Play(sound->file, options);
				}
				return sound->voice != 0;
			}

			void MainRayTracingScene::StopEntitySound(Entity entity, float fadeSeconds) {
				auto* sound = graph.IsValid(entity) ? graph.GetRegistry().TryGet<Fox::Scene::SoundComponent>(entity) : nullptr;
				if (!sound || sound->voice == 0) {
					return;
				}
				if (Fox::Audio::AudioEngine* engine = GetAudio()) {
					if (sound->music && engine->GetMusic() == sound->voice) {
						engine->StopMusic(fadeSeconds);
					}
					else {
						engine->Stop(sound->voice, fadeSeconds);
					}
				}
				sound->voice = 0;
			}

			bool MainRayTracingScene::IsEntitySoundPlaying(Entity entity) const {
				const auto* sound = graph.IsValid(entity) ? graph.GetRegistry().TryGet<Fox::Scene::SoundComponent>(entity) : nullptr;
				return sound && sound->voice != 0 && audio && audio->IsPlaying(sound->voice);
			}

			void MainRayTracingScene::SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up) {
				if (Fox::Audio::AudioEngine* engine = GetAudio()) {
					engine->SetListener(ToAudio(position), ToAudio(forward), ToAudio(up));
				}
			}

			void MainRayTracingScene::UpdateAudio() {
				Fox::Audio::AudioEngine* engine = GetAudio();
				if (!engine) {
					return;
				}
				// Sounds in the world follow their entities; finished ones are forgotten; the game's pause pauses them
				graph.GetRegistry().Each<Fox::Scene::SoundComponent>([&](Entity entity, Fox::Scene::SoundComponent& sound) {
					if (sound.voice == 0) {
						return;
					}
					if (!engine->IsPlaying(sound.voice) || !sound.enabled || !graph.IsActiveInHierarchy(entity)) {
						if (engine->IsPlaying(sound.voice)) {
							engine->Stop(sound.voice);
						}
						sound.voice = 0;
						return;
					}
					if (sound.spatial && !sound.music) {
						engine->SetPosition(sound.voice, ToAudio(glm::vec3(graph.GetWorldMatrix(entity)[3])));
					}
				});
				engine->SetPaused(physicsPlaying && clock.paused);
				engine->Update();
			}

			std::vector<std::string> MainRayTracingScene::ListSounds() const {
				std::vector<std::string> files;
				for (const std::string& file : Fox::Core::Project::ListFiles("Sounds", true)) { // The project's and the engine's
					std::string extension = std::filesystem::path(file).extension().string();
					std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					if (extension == ".mp3" || extension == ".wav" || extension == ".flac") {
						files.push_back(file);
					}
				}
				std::sort(files.begin(), files.end());
				return files;
			}

			// --- Game camera ---

			MainRayTracingScene::Entity MainRayTracingScene::FindGameCamera() const {
				Entity best;
				int bestPriority = INT32_MIN;
				graph.GetRegistry().Each<Fox::Scene::CameraComponent>([&](Entity entity, const Fox::Scene::CameraComponent& camera) {
					if (camera.enabled && graph.IsActiveInGame(entity) && camera.priority > bestPriority) {
						best = entity;
						bestPriority = camera.priority;
					}
				});
				return best;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddGameCamera(const glm::vec3& position, const glm::vec3& forward, float fovDegrees) {
				size_t count = 0;
				graph.GetRegistry().Each<Fox::Scene::CameraComponent>([&](Entity, Fox::Scene::CameraComponent&) { count++; });
				const Entity entity = graph.CreateEntity(count == 0 ? "Game camera" : "Game camera " + std::to_string(count + 1));
				Fox::Scene::Transform transform;
				transform.position = position;
				transform.rotation = RotationTowards(-forward); // Its -Z along forward
				graph.SetWorldTransform(entity, transform);
				graph.GetRegistry().Add<Fox::Scene::CameraComponent>(entity).fov = fovDegrees;
				return entity;
			}

			// --- Volumetrics (here for want of a better file: short) ---

			size_t MainRayTracingScene::FillVolumeConstants(Fox::Graphics::Vulkan::CameraUBO& constants) const {
				const Fog& fog = environment.fog;
				constants.fog = glm::vec4(std::max(fog.density, 0.0f), std::max(fog.falloff, 0.0f), fog.baseHeight, glm::clamp(fog.anisotropy, -0.95f, 0.95f));
				constants.fogColor = glm::vec4(glm::clamp(fog.color, glm::vec3(0.0f), glm::vec3(1.0f)), fog.enabled ? 1.0f : 0.0f);
				const Clouds& clouds = environment.clouds;
				constants.cloudLayer = glm::vec4(clouds.bottom, std::max(clouds.top, clouds.bottom + 1.0f), glm::clamp(clouds.coverage, 0.0f, 1.0f), std::max(clouds.density, 0.0f));
				constants.cloudShape = glm::vec4(std::max(clouds.size, 1.0f), 0.0f, glm::clamp(clouds.anisotropy, -0.95f, 0.95f), clouds.enabled ? 1.0f : 0.0f);
				constants.cloudWind = glm::vec4(clouds.wind, glm::clamp(clouds.albedo, 0.0f, 1.0f));
				constants.cloudShadows = clouds.shadows ? 1u : 0u;

				size_t found = 0;
				uint32_t count = 0;
				graph.GetRegistry().Each<Fox::Scene::VolumeComponent>([&](Entity entity, const Fox::Scene::VolumeComponent& volume) {
					if (!volume.enabled || !graph.IsActiveInHierarchy(entity) || volume.density <= 0.0f) {
						return;
					}
					found++;
					if (count >= Fox::Graphics::Vulkan::MAX_VOLUMES) {
						return;
					}
					const glm::mat4 box = graph.GetWorldMatrix(entity) * glm::scale(glm::mat4(1.0f), glm::max(volume.size, glm::vec3(0.01f)));
					const glm::mat4 toLocal = glm::inverse(box);
					Fox::Graphics::Vulkan::VolumeGPU& gpu = constants.volumes[count++];
					for (int row = 0; row < 3; row++) {
						gpu.rows[row] = glm::vec4(toLocal[0][row], toLocal[1][row], toLocal[2][row], toLocal[3][row]);
					}
					gpu.colorDensity = glm::vec4(glm::clamp(volume.color, glm::vec3(0.0f), glm::vec3(1.0f)), volume.density);
					gpu.emission = glm::vec4(volume.glow * std::max(volume.glowStrength, 0.0f), glm::clamp(volume.anisotropy, -0.95f, 0.95f));
					gpu.motion = glm::vec4(volume.velocity, std::max(volume.noiseSize, 0.01f));
					gpu.shape = glm::vec4(glm::clamp(volume.noiseStrength, 0.0f, 1.0f), glm::clamp(volume.softness, 0.0f, 1.0f), volume.round ? 1.0f : 0.0f, 0.0f);
				});
				count = FillFlameVolumes(constants, count, found); // Fire's volumetric flames
				constants.volumeCount = count;
				return found;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddSmoke(const glm::vec3& position, bool glowing) {
				const Entity entity = graph.CreateEntity(glowing ? "Glowing smoke" : "Smoke");
				Fox::Scene::Transform transform;
				transform.position = position;
				graph.SetWorldTransform(entity, transform);
				auto& volume = graph.GetRegistry().Add<Fox::Scene::VolumeComponent>(entity);
				if (glowing) {
					volume.color = glm::vec3(0.25f, 0.22f, 0.2f);
					volume.glowStrength = 3.0f;
					volume.density = 0.8f;
					volume.velocity = glm::vec3(0.0f, 1.2f, 0.0f);
				}
				return entity;
			}

			MainRayTracingScene::Entity MainRayTracingScene::AddNavAgent(const glm::vec3& position) {
				size_t count = 0;
				graph.GetRegistry().Each<NavAgentComponent>([&](Entity, NavAgentComponent&) { count++; });
				const float radius = 0.4f;
				const Entity entity = AddSphereObject(position + glm::vec3(0.0f, radius, 0.0f), radius,
					SurfaceMaterial{ glm::vec3(0.12f, 0.35f, 0.8f), 0.4f });
				graph.SetName(entity, "Agent " + std::to_string(count + 1));
				// A nose, to see where it faces (+z)
				const Entity nose = AddSphereObject(position + glm::vec3(0.0f, radius + 0.08f, radius * 0.9f), 0.12f,
					SurfaceMaterial{ glm::vec3(0.9f, 0.75f, 0.1f), 0.4f }, entity);
				graph.SetName(nose, "Nose");
				NavAgentComponent& nav = graph.GetRegistry().Add<NavAgentComponent>(entity);
				nav.radius = radius;
				return entity;
			}

			void MainRayTracingScene::StartNavigation() {
				graph.GetRegistry().Each<NavAgentComponent>([&](Entity entity, NavAgentComponent& nav) {
					Fox::Scene::Transform world = graph.GetWorldTransform(entity);
					nav.groundOffset = world.position.y - GetGroundHeightAt(world.position.x, world.position.z);
					nav.startRotation = world.rotation;
					nav.scale = world.scale;
					const glm::vec3 front = world.rotation * nav.ForwardAxis();
					nav.startYaw = (front.x * front.x + front.z * front.z) > 1e-8f ? std::atan2(front.z, front.x) : 0.0f;
					nav.yaw = nav.startYaw;
					nav.wideSearch.reset();
					nav.Invalidate();
				});
			}

			void MainRayTracingScene::UpdateNavigation(float dt) {
				auto& registry = graph.GetRegistry();
				if (meshesMoved) {
					obstacleGeneration++;
				}
				// Edit mode: once moved meshes have stood still a moment, the agents plan around where they are now
				if (!physicsPlaying) {
					if (meshesMoved) {
						pathsStale = true;
						meshesQuietFor = 0.0f;
					}
					else {
						meshesQuietFor += dt;
					}
					if (pathsStale && meshesQuietFor > 0.3f) {
						pathsStale = false;
						InvalidatePaths();
					}
				}
				meshesMoved = false;
				navClock += dt;
				navSearches.erase(std::remove_if(navSearches.begin(), navSearches.end(), [](const std::future<void>& search) {
					return search.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
				}), navSearches.end());

				registry.Each<NavAgentComponent>([&](Entity entity, NavAgentComponent& nav) {
					if (!nav.enabled || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					if (!nav.hasTarget) {
						nav.path.clear();
						nav.status = "No target: select it and Shift + click the ground";
						return;
					}
					const glm::vec3 position(graph.GetWorldMatrix(entity)[3]);
					nav.replanTimer -= dt;
					nav.wideSearchWait = std::max(nav.wideSearchWait - dt, 0.0f);

					auto plan = [&] {
						std::shared_ptr<const Fox::Scene::NavigationGrid> grid;
						auto result = FindPath(entity, position, nav.target, nav.status, &grid, physicsPlaying ? &nav.wideSearch : nullptr);
						nav.planned = true;
						nav.plannedFrom = position;
						// The whole terrain is being searched for a way to nearly where its path leads: on along that one
						// (following someone far round a cliff, not back and forth between that way and the cliff)
						const bool keepsPath = nav.wideSearch && nav.reachable && nav.next < nav.path.size() && glm::distance(nav.plannedTo, nav.target) < 3.0f;
						if (!keepsPath) {
							nav.grid = std::move(grid);
							nav.path = std::move(result.points);
							nav.next = 1;
							nav.reachable = result.reachesGoal;
							nav.plannedTo = nav.target;
						}
						nav.arrived = nav.path.size() < 2 && !nav.wideSearch;
						nav.replanTimer = physicsPlaying ? 1.0f : 0.3f;
						nav.plannedGeneration = obstacleGeneration;
					};

					if (!physicsPlaying) {
						// Its way from where it stands, again when it was moved (not more often than a few times a second)
						const glm::vec2 moved(position.x - nav.plannedFrom.x, position.z - nav.plannedFrom.z);
						if ((!nav.planned || glm::dot(moved, moved) > 0.25f * 0.25f) && nav.replanTimer <= 0.0f) {
							plan();
						}
						return;
					}

					// Playing: again when something it might bump into moved (bodies falling, rolling, pushed)
					if (!nav.planned || (nav.plannedGeneration != obstacleGeneration && nav.replanTimer <= 0.0f && !nav.arrived)) {
						plan();
					}
					// The search of the whole terrain is ready: its way, if there is one, from where it has got to
					if (nav.wideSearch && nav.wideSearch->done.load(std::memory_order_acquire)) {
						const std::shared_ptr<Fox::Scene::NavigationSearch> search = std::move(nav.wideSearch);
						nav.wideSearch.reset();
						if (glm::distance(search->to, nav.target) < 3.0f) {
							if (search->result.reachesGoal && search->result.points.size() > 1) {
								nav.path = search->result.points;
								nav.path.front() = position;
								nav.next = 1;
								nav.reachable = true;
								nav.arrived = false;
								nav.plannedTo = search->to;
								nav.grid = search->grid;
								char text[160];
								std::snprintf(text, sizeof(text), "The long way round: %zu turns (%dx%d cells, %zu searched, %.1f ms on another thread)",
									nav.path.size() - 2, search->grid->Columns(), search->grid->Rows(), search->result.expanded, search->milliseconds);
								nav.status = text;
							}
							else {
								nav.wideSearchWait = 3.0f;
								nav.wideSearchFrom = search->from;
								nav.wideSearchTo = search->to;
							}
						}
						else {
							nav.planned = false; // (For where it was sent before)
						}
					}
					if (nav.arrived || nav.next >= nav.path.size()) {
						nav.arrived = !nav.wideSearch; // (Not yet: there may be a longer way)
						return;
					}

					// Turn towards the next waypoint; walk on as it faces it (slower while turning, not at all facing away)
					glm::vec3 p = position;
					const glm::vec3& waypoint = nav.path[nav.next];
					const glm::vec2 towards(waypoint.x - p.x, waypoint.z - p.z);
					if (glm::dot(towards, towards) > 1e-8f) {
						const float wanted = std::atan2(towards.y, towards.x);
						const float turn = WrapAngle(wanted - nav.yaw);
						const float most = glm::radians(std::max(nav.turnRate, 1.0f)) * dt;
						nav.yaw = WrapAngle(nav.yaw + glm::clamp(turn, -most, most));
					}
					float facing = 1.0f;
					if (glm::dot(towards, towards) > 1e-8f) {
						facing = std::cos(WrapAngle(std::atan2(towards.y, towards.x) - nav.yaw));
					}
					float left = std::max(nav.speed, 0.0f) * glm::clamp(facing, 0.0f, 1.0f) * dt;
					while (left > 0.0f && nav.next < nav.path.size()) {
						const glm::vec3& to = nav.path[nav.next];
						const glm::vec2 d(to.x - p.x, to.z - p.z);
						const float distance = glm::length(d);
						if (distance <= left) {
							p.x = to.x;
							p.z = to.z;
							left -= distance;
							nav.next++;
						}
						else {
							p.x += d.x / distance * left;
							p.z += d.y / distance * left;
							left = 0.0f;
						}
					}
					if (nav.next >= nav.path.size() && !nav.wideSearch) {
						nav.arrived = true;
						nav.status = nav.reachable ? "Arrived" : "As near as it can get";
					}

					// On the ground, as high above it as it started; turned to its heading (and tilted to the slope)
					p.y = GetGroundHeightAt(p.x, p.z) + nav.groundOffset;
					glm::quat rotation = glm::angleAxis(-(nav.yaw - nav.startYaw), UP) * nav.startRotation;
					if (nav.alignToGround) {
						const float e = 0.4f;
						const glm::vec3 normal = glm::normalize(glm::vec3(
							GetGroundHeightAt(p.x - e, p.z) - GetGroundHeightAt(p.x + e, p.z), 2.0f * e,
							GetGroundHeightAt(p.x, p.z - e) - GetGroundHeightAt(p.x, p.z + e)));
						const glm::vec3 axis = glm::cross(UP, normal);
						const float sine = glm::length(axis);
						if (sine > 1e-5f) {
							rotation = glm::angleAxis(std::atan2(sine, glm::dot(UP, normal)), axis / sine) * rotation;
						}
					}
					Fox::Scene::Transform world;
					world.position = p;
					world.rotation = glm::normalize(rotation);
					world.scale = nav.scale;
					graph.SetWorldTransform(entity, world);
				});
			}
		}
	}
}
