#pragma once

#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		// Paths laid into the terrain (TerrainPathComponent): sampling their splines, generating routes over the ground,
		// and shaping and painting the ground along them (Terrain::ApplyPath)
		namespace TerrainPaths {

			// Points along the spline through the control points (Catmull-Rom, world space), at most step metres apart;
			// the control points' heights in between
			std::vector<glm::vec3> Sample(const std::vector<glm::vec3>& points, bool closed, float step);
			// Metres along it, horizontally
			float Length(const std::vector<glm::vec3>& points, bool closed);

			// A route over the terrain through the waypoints (the path's points when it has none: they become its
			// waypoints): from each to the next the cheapest way over a grid of the ground, where steepness (climbing
			// and sidehills) costs against distance and the meander adds wandering. Its control points are made from it,
			// pointSpacing apart, every waypoint among them. False (and why) when a waypoint is off the terrain.
			bool Generate(const Terrain& terrain, TerrainPathComponent& path, std::string& error);

			// The shape it gives the ground: its centre line close-sampled at the ground's height there, averaged along it
			// over the path's smoothing distance, in terrain space
			TerrainPathShape ShapeOf(const Terrain& terrain, const TerrainPathComponent& path);

			// Into the ground as one stroke of the terrain (Terrain::Undo takes it back). False when it has too few
			// points or none on the terrain. displacement: its height map when path.displace is on (the scene finds it:
			// MainRayTracingScene::GetTerrainPathDisplacement); nullptr: no relief.
			bool Apply(Terrain& terrain, const TerrainPathComponent& path, const GrayImage* displacement = nullptr);
		}
	}
}
