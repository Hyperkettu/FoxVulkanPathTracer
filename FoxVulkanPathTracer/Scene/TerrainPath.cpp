#include "FoxRenderer.h"

#include <queue>

namespace Fox {

	namespace Scene {

		namespace TerrainPaths {

			namespace {
				glm::vec2 Xz(const glm::vec3& p) { return glm::vec2(p.x, p.z); }

				float Noise(glm::vec2 p, uint32_t seed) {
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

				// The cheapest way from a to b over a grid of the ground (world points, a first, b last); empty if none
				std::vector<glm::vec3> Route(const Terrain& terrain, const glm::vec3& a, const glm::vec3& b, const TerrainPathComponent& path) {
					const float half = terrain.settings.size * 0.5f;
					const glm::vec2 center = Xz(terrain.settings.position);
					const glm::vec2 terrainLo = center - half, terrainHi = center + half;
					// A rectangle round both ends with room to go round hills, inside the terrain
					const float distance = glm::length(Xz(b) - Xz(a));
					const float margin = std::max(30.0f, distance * 0.6f);
					const glm::vec2 lo = glm::max(glm::min(Xz(a), Xz(b)) - margin, terrainLo);
					const glm::vec2 hi = glm::min(glm::max(Xz(a), Xz(b)) + margin, terrainHi);
					// Cells about the grid's spacing, at most about 1.5 million of them
					float cell = std::max(terrain.Spacing(), 0.25f);
					const float area = (hi.x - lo.x) * (hi.y - lo.y);
					cell = std::max(cell, std::sqrt(area / 1.5e6f));
					const int nx = std::max(static_cast<int>(std::ceil((hi.x - lo.x) / cell)) + 1, 2);
					const int nz = std::max(static_cast<int>(std::ceil((hi.y - lo.y) / cell)) + 1, 2);
					const size_t count = static_cast<size_t>(nx) * nz;
					auto world = [&](int i, int j) { return lo + glm::vec2(i, j) * cell; };
					std::vector<float> height(count);
					for (int j = 0; j < nz; j++) {
						for (int i = 0; i < nx; i++) {
							const glm::vec2 p = glm::min(world(i, j), terrainHi);
							float y = terrain.settings.position.y;
							terrain.HeightAt(p.x, p.y, y);
							height[static_cast<size_t>(j) * nx + i] = y;
						}
					}
					auto h = [&](int i, int j) { return height[static_cast<size_t>(std::clamp(j, 0, nz - 1)) * nx + std::clamp(i, 0, nx - 1)]; };
					// How steep the ground is at each cell, whichever way (sidehills cost too)
					std::vector<float> steepness(count);
					for (int j = 0; j < nz; j++) {
						for (int i = 0; i < nx; i++) {
							const glm::vec2 gradient((h(i + 1, j) - h(i - 1, j)) / (2.0f * cell), (h(i, j + 1) - h(i, j - 1)) / (2.0f * cell));
							steepness[static_cast<size_t>(j) * nx + i] = glm::length(gradient);
						}
					}
					const float limit = std::tan(glm::radians(glm::clamp(path.maxSlope, 1.0f, 89.0f)));
					const float slopeCost = std::max(path.slopeCost, 0.0f);
					const float meander = glm::clamp(path.meander, 0.0f, 1.0f);
					auto cellOf = [&](const glm::vec3& p) {
						return glm::ivec2(std::clamp(static_cast<int>(std::round((p.x - lo.x) / cell)), 0, nx - 1),
							std::clamp(static_cast<int>(std::round((p.z - lo.y) / cell)), 0, nz - 1));
					};
					const glm::ivec2 start = cellOf(a), goal = cellOf(b);
					// Eight neighbours and the knight's moves between them: turns of 22.5 degrees, not only 45
					static const int STEPS[16][2] = { { 1, 0 }, { -1, 0 }, { 0, 1 }, { 0, -1 }, { 1, 1 }, { 1, -1 }, { -1, 1 }, { -1, -1 },
						{ 2, 1 }, { 2, -1 }, { -2, 1 }, { -2, -1 }, { 1, 2 }, { 1, -2 }, { -1, 2 }, { -1, -2 } };
					std::vector<float> cost(count, std::numeric_limits<float>::infinity());
					std::vector<int32_t> from(count, -1);
					std::vector<uint8_t> done(count, 0);
					using Entry = std::pair<float, int32_t>;
					std::priority_queue<Entry, std::vector<Entry>, std::greater<Entry>> open;
					auto index = [&](glm::ivec2 c) { return static_cast<int32_t>(c.y * nx + c.x); };
					auto estimate = [&](glm::ivec2 c) { return glm::length(glm::vec2(c - goal)) * cell; };
					cost[index(start)] = 0.0f;
					open.emplace(estimate(start), index(start));
					const int32_t target = index(goal);
					while (!open.empty()) {
						const int32_t current = open.top().second;
						open.pop();
						if (done[current]) continue;
						done[current] = 1;
						if (current == target) break;
						const glm::ivec2 c(current % nx, current / nx);
						for (const auto& step : STEPS) {
							const glm::ivec2 n(c.x + step[0], c.y + step[1]);
							if (n.x < 0 || n.y < 0 || n.x >= nx || n.y >= nz) continue;
							const int32_t next = index(n);
							if (done[next]) continue;
							const float run = glm::length(glm::vec2(step[0], step[1])) * cell;
							const float grade = std::abs(h(n.x, n.y) - h(c.x, c.y)) / run;
							const float side = 0.5f * (steepness[current] + steepness[next]);
							float factor = 1.0f + slopeCost * ((grade / limit) * (grade / limit) + 0.35f * (side / limit) * (side / limit));
							if (grade > limit || side > limit * 1.5f) factor *= 25.0f; // Only if nothing else goes
							if (meander > 0.0f) {
								const glm::vec2 mid = 0.5f * (world(c.x, c.y) + world(n.x, n.y));
								factor *= 1.0f + 3.0f * meander * Noise(mid / 22.0f, path.seed);
							}
							const float total = cost[current] + run * factor;
							if (total < cost[next]) {
								cost[next] = total;
								from[next] = current;
								open.emplace(total + estimate(n), next);
							}
						}
					}
					if (from[target] < 0 && target != index(start)) {
						return {};
					}
					std::vector<glm::vec3> route;
					for (int32_t at = target; at >= 0; at = from[at]) {
						const glm::vec2 p = world(at % nx, at / nx);
						route.emplace_back(p.x, height[at], p.y);
						if (at == index(start)) break;
					}
					std::reverse(route.begin(), route.end());
					// Exactly from a to b
					if (route.empty()) route.push_back(a);
					route.front() = a;
					if (route.size() < 2) route.push_back(b);
					else route.back() = b;
					return route;
				}

				// A moving average over about window metres; the ends stay
				std::vector<glm::vec3> Smooth(const std::vector<glm::vec3>& line, float window) {
					if (line.size() < 3) return line;
					std::vector<float> along(line.size(), 0.0f);
					for (size_t i = 1; i < line.size(); i++) along[i] = along[i - 1] + glm::length(Xz(line[i]) - Xz(line[i - 1]));
					std::vector<glm::vec3> result(line);
					const float halfWindow = window * 0.5f;
					size_t first = 0, last = 0;
					for (size_t i = 1; i + 1 < line.size(); i++) {
						// Narrower near the ends, so they stay where they are
						const float reach = std::min({ halfWindow, along[i], along.back() - along[i] });
						while (along[first] < along[i] - reach) first++;
						while (last + 1 < line.size() && along[last + 1] <= along[i] + reach) last++;
						glm::vec3 sum(0.0f);
						for (size_t k = first; k <= last; k++) sum += line[k];
						result[i] = sum / static_cast<float>(last - first + 1);
						if (first > i) first = i;
					}
					return result;
				}

				// Points spacing metres apart along a line (its ends among them)
				std::vector<glm::vec3> Resample(const std::vector<glm::vec3>& line, float spacing) {
					if (line.size() < 2) return line;
					std::vector<float> along(line.size(), 0.0f);
					for (size_t i = 1; i < line.size(); i++) along[i] = along[i - 1] + glm::length(Xz(line[i]) - Xz(line[i - 1]));
					const int pieces = std::max(static_cast<int>(std::round(along.back() / std::max(spacing, 0.5f))), 1);
					std::vector<glm::vec3> result;
					size_t k = 0;
					for (int p = 0; p <= pieces; p++) {
						const float s = along.back() * static_cast<float>(p) / static_cast<float>(pieces);
						while (k + 2 < line.size() && along[k + 1] < s) k++;
						const float span = along[k + 1] - along[k];
						const float t = span > 1e-6f ? glm::clamp((s - along[k]) / span, 0.0f, 1.0f) : 0.0f;
						result.push_back(glm::mix(line[k], line[k + 1], t));
					}
					result.front() = line.front();
					result.back() = line.back();
					return result;
				}
			}

			std::vector<glm::vec3> Sample(const std::vector<glm::vec3>& points, bool closed, float step) {
				const int n = static_cast<int>(points.size());
				if (n < 2) return points;
				closed = closed && n > 2;
				auto at = [&](int i) {
					if (closed) return points[((i % n) + n) % n];
					if (i < 0) return points[0] * 2.0f - points[1];
					if (i >= n) return points[n - 1] * 2.0f - points[n - 2];
					return points[i];
				};
				step = std::max(step, 0.05f);
				std::vector<glm::vec3> result;
				const int segments = closed ? n : n - 1;
				for (int s = 0; s < segments; s++) {
					const float chord = glm::length(Xz(at(s + 1)) - Xz(at(s)));
					const int pieces = std::clamp(static_cast<int>(std::ceil(chord / step)), 1, 100000);
					for (int k = (s == 0 ? 0 : 1); k <= pieces; k++) {
						if (closed && s == segments - 1 && k == pieces) break; // The first point again
						result.push_back(Fox::Graphics::Geometry::CatmullRom(at(s - 1), at(s), at(s + 1), at(s + 2), static_cast<float>(k) / pieces));
					}
				}
				return result;
			}

			float Length(const std::vector<glm::vec3>& points, bool closed) {
				const std::vector<glm::vec3> samples = Sample(points, closed, 0.5f);
				float length = 0.0f;
				for (size_t i = 1; i < samples.size(); i++) length += glm::length(Xz(samples[i]) - Xz(samples[i - 1]));
				if (closed && samples.size() > 2) length += glm::length(Xz(samples.front()) - Xz(samples.back()));
				return length;
			}

			bool Generate(const Terrain& terrain, TerrainPathComponent& path, std::string& error) {
				if (!terrain.IsCreated()) {
					error = "There is no terrain";
					return false;
				}
				if (path.waypoints.size() < 2) {
					path.waypoints = path.points;
				}
				if (path.waypoints.size() < 2) {
					error = "A route needs at least two waypoints";
					return false;
				}
				for (glm::vec3& waypoint : path.waypoints) {
					if (!terrain.HeightAt(waypoint.x, waypoint.z, waypoint.y)) {
						error = "A waypoint is off the terrain";
						return false;
					}
				}
				const size_t n = path.waypoints.size();
				const size_t legs = path.closed && n > 2 ? n : n - 1;
				const float window = std::max(path.width * 1.5f, 3.0f);
				std::vector<glm::vec3> points;
				for (size_t leg = 0; leg < legs; leg++) {
					const glm::vec3& a = path.waypoints[leg];
					const glm::vec3& b = path.waypoints[(leg + 1) % n];
					std::vector<glm::vec3> route = Route(terrain, a, b, path);
					if (route.size() < 2) route = { a, b };
					route = Resample(Smooth(route, window), path.pointSpacing);
					// Each leg starts where the last ended
					points.insert(points.end(), route.begin() + (points.empty() ? 0 : 1), route.end());
				}
				if (path.closed && points.size() > 2) {
					points.pop_back(); // Back at the first waypoint
				}
				for (glm::vec3& point : points) {
					terrain.HeightAt(point.x, point.z, point.y);
				}
				path.points = std::move(points);
				return true;
			}

			TerrainPathShape ShapeOf(const Terrain& terrain, const TerrainPathComponent& path) {
				TerrainPathShape shape;
				shape.closed = path.closed && path.points.size() > 2;
				shape.halfWidth = std::max(path.width, 0.1f) * 0.5f;
				shape.shoulder = path.shoulder;
				shape.flatten = path.flatten;
				shape.depth = path.depth;
				shape.layer = path.layer;
				shape.paint = path.paint;
				shape.edgeSoftness = path.edgeSoftness;
				shape.edgeNoise = path.edgeNoise;
				shape.seed = path.seed;
				shape.displacementStrength = path.displacementStrength;
				shape.displacementTiling = path.displacementTiling;
				shape.displacementAlongPath = path.displacementAlongPath;
				// Close enough for the grid (half its spacing, at most half a metre)
				const float step = glm::clamp(terrain.Spacing() * 0.5f, 0.1f, 0.5f);
				const glm::vec3 origin = terrain.settings.position;
				std::vector<glm::vec3> samples;
				for (const glm::vec3& p : Sample(path.points, path.closed, step)) {
					float y;
					if (terrain.HeightAt(p.x, p.z, y)) samples.emplace_back(p.x - origin.x, y - origin.y, p.z - origin.z);
				}
				if (samples.size() < 2) return shape;
				// Its level: the ground's, averaged over the smoothing distance along it (wrapping round a closed one)
				const size_t n = samples.size();
				const int reach = static_cast<int>(std::round(std::max(path.smoothing, 0.0f) * 0.5f / step));
				std::vector<float> level(n);
				for (size_t i = 0; i < n; i++) {
					float sum = 0.0f;
					int count = 0;
					for (int k = -reach; k <= reach; k++) {
						long long j = static_cast<long long>(i) + k;
						if (shape.closed) j = ((j % static_cast<long long>(n)) + static_cast<long long>(n)) % static_cast<long long>(n);
						else if (j < 0 || j >= static_cast<long long>(n)) continue;
						sum += samples[static_cast<size_t>(j)].y;
						count++;
					}
					level[i] = sum / static_cast<float>(std::max(count, 1));
				}
				for (size_t i = 0; i < n; i++) samples[i].y = level[i];
				shape.centre = std::move(samples);
				return shape;
			}

			bool Apply(Terrain& terrain, const TerrainPathComponent& path, const GrayImage* displacement) {
				if (!terrain.IsCreated() || path.points.size() < 2) {
					return false;
				}
				TerrainPathShape shape = ShapeOf(terrain, path);
				shape.displacement = path.displace ? displacement : nullptr;
				if (shape.centre.size() < 2) {
					return false;
				}
				const glm::vec3 start = shape.centre.front() + terrain.settings.position;
				terrain.BeginStroke(start);
				terrain.ApplyPath(shape);
				terrain.EndStroke();
				return true;
			}
		}
	}
}
