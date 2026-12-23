#pragma once

// Compiles a material graph (MaterialGraph.h) into the path tracer's material (Graphics/Vulkan/Material.h).
//
// Every channel of the surface (base colour, opacity, metallic, roughness, specular, normal, emission, transmission,
// IOR, absorption, occlusion) is followed back through the graph:
//   - a channel that does not vary over the surface (constants, parameters and maths on them) becomes the
//     material's factor;
//   - a channel that does (textures, noise, maths on them) is evaluated at every texel of a texture on the CPU
//     (in parallel) and baked: base colour and opacity into one sRGB texture, occlusion / roughness / metallic into
//     one packed the glTF way, the normal, and the emission (scaled by its brightest texel). A channel fed straight
//     by a texture file (no maths) uses the file itself.
// Textures tiled the same way (or whole multiples of it) are baked over one tile and repeated by the material's UV
// scale, so tiling costs no resolution. Transmission, IOR and absorption are one value per material in the path
// tracer: when they vary, the value at the middle of the texture is taken (and a message says so).

#include "FoxVulkanPathTracer/Scene/Materials/MaterialGraph.h"
#include "FoxVulkanPathTracer/Graphics/Vulkan/Material.h"

#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace Fox {

	namespace Scene {

		namespace Materials {

			// 8 bit RGBA texels made by the compiler
			struct BakedImage {
				int width = 0;
				int height = 0;
				int fullSize = 0; // Texels across it would have without Compile's maxBakedSize
				std::vector<uint8_t> rgba;
			};

			// What one of the material's textures is: an image file as it is, or one baked from the graph
			struct TextureSource {
				std::string file;                   // Used as it is (empty: baked, or no texture)
				std::shared_ptr<BakedImage> baked;  // Baked (null: a file, or no texture)
				bool srgb = false;
				bool Used() const { return !file.empty() || baked; }
			};

			struct CompiledMaterial {
				bool ok = false;
				// Texture indices are -1 here: MaterialLibrary turns the sources below into textures
				Fox::Graphics::Vulkan::Material material;
				TextureSource baseColor;     // RGB colour, A opacity
				TextureSource packed;        // R occlusion, G roughness, B metallic (also the occlusion texture)
				TextureSource normal;
				TextureSource emissive;
				std::vector<std::string> messages; // Problems and notes, for the editor
				std::vector<std::string> baked;    // Which channels were baked (for the editor's summary)
				double milliseconds = 0.0;
			};

			// parameters: values of Scalar / Color Parameter nodes by name (others take their defaults)
			CompiledMaterial Compile(const MaterialGraph& graph, const std::map<std::string, glm::vec4>& parameters = {}, int maxBakedSize = 2048);

			// Images read by the compiler stay loaded (by file); call when files changed on disk
			void ClearImageCache();
		}
	}
}
