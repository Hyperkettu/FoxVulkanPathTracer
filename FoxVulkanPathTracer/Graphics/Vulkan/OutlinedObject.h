#pragma once

#include <vector>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// An object to outline (OutlineRenderer). Objects with the same look share one outline around them all.
			struct OutlinedObject {
				glm::mat4 matrix{ 1.0f };  // Object -> world space
				std::vector<std::pair<uint32_t, uint32_t>> ranges; // First index and count in the scene's index buffer
				glm::vec3 boundsMin{ 0.0f }, boundsMax{ 0.0f };    // Object space
				bool hasBounds = false;    // None: the whole screen is looked at
				glm::vec4 color{ 1.0f };   // As displayed; a: strength, 0..1
				float width = 12.0f;       // How far the glow reaches: pixels on a 1080 pixels high display
			};
		}
	}
}
