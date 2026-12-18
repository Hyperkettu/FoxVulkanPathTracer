#pragma once

#include <algorithm>
#include <cmath>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// GPU material record. Plain 4-byte members only, so the layout is identical in C++ and
			// in the Material struct of Shaders/common.slang - keep the two in sync.
			struct Material {
				float baseColor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };

				float emissive[3] = { 0.0f, 0.0f, 0.0f }; // Emitted radiance (factor * strength)
				float normalScale = 1.0f;

				float roughness = 1.0f;
				float metallic = 0.0f;
				float transmission = 0.0f;   // 1 = thin clear glass
				float specularWeight = 1.0f; // Strength of the dielectric specular reflection

				// Indices into the bindless texture array, -1 if unused
				int baseColorTexture = -1;
				int metallicRoughnessTexture = -1;
				int normalTexture = -1;
				int emissiveTexture = -1;

				float uvScale[2] = { 1.0f, 1.0f };
				float uvRotation = 0.0f;
				int lightIndex = -1; // Index into the scene's light buffer if the surface is also sampled as a light

				// Transmissive materials (transmission > 0) are thin walled by default: light passes straight
				// through, like a window pane. With an index of refraction they are solid instead: the surface
				// encloses glass, light refracts where it enters and leaves, and the glass absorbs on the way.
				// Solids must be closed meshes with outward facing normals.
				float ior = 0.0f; // 0 = thin walled. Glass: 1.5, water: 1.33, diamond: 2.42
				float absorption[3] = { 0.0f, 0.0f, 0.0f }; // Per meter inside a solid, see SetAttenuation

				// KHR_materials_volume: light keeps `color` of its intensity after travelling `distance`
				// meters inside the material. distance <= 0 means no absorption.
				void SetAttenuation(const float color[3], float distance) {
					for (int c = 0; c < 3; c++) {
						absorption[c] = distance > 0.0f ? -std::log(std::max(color[c], 1e-4f)) / distance : 0.0f;
					}
				}

				// Ambient occlusion (red channel), as in glTF: darkens light arriving from the surroundings (sky,
				// other surfaces) in crevices finer than the geometry. Direct light from the sun is not affected.
				int occlusionTexture = -1;
				float occlusionStrength = 1.0f; // 0 = ignore the texture

				// Alpha testing (leaves): where base colour alpha is below this the surface is a hole. 0 = opaque.
				// Alpha tested geometry gets opacity micromaps (see RayTracingScene::SetAlphaMask).
				float alphaCutoff = 0.0f;
				// Terrain: the index of the first of its layer materials in the scene's material buffer, blended by the
				// weights of the blend maps in its four texture slots (see Shaders/terrain.slang). -1 = not terrain.
				int layerMaterial = -1;

				// Scrolling textures (flowing water, lava, conveyor belts): every texture slides by uvScroll (texture
				// repeats per second, after uvScale and uvRotation). The scene sets uvOffset from it every frame.
				float uvOffset[2] = { 0.0f, 0.0f };
				float uvScroll[2] = { 0.0f, 0.0f };
				bool IsScrolling() const { return uvScroll[0] != 0.0f || uvScroll[1] != 0.0f; }

				// Flowing textures (uvFlowPeriod > 0, with uvScroll): a stream that never jumps. Two copies of the colour
				// and emission, half a period apart, each slides by uvScroll for uvFlowPeriod seconds and fades out before
				// it starts over. In the middle of its slide a copy is exactly in place, alone. With polar UVs (u round,
				// v by log radius) this streams into the depth of a vortex. The scene sets the copies every frame:
				// uvOffset is the first's slide, uvFlowOffset the second's, uvFlowBlend the second's weight.
				float uvFlowOffset[2] = { 0.0f, 0.0f };
				float uvFlowBlend = 0.0f;
				float uvFlowPeriod = 0.0f;
				bool IsFlowing() const { return uvFlowPeriod > 0.0f && IsScrolling(); }

				// Negative: soft (smoke, flames), each point there with the probability of its alpha (Shaders/common.slang)
				bool IsAlphaTested() const { return alphaCutoff != 0.0f; }
				bool IsAlphaSoft() const { return alphaCutoff < 0.0f; }
				bool IsSolidGlass() const { return transmission > 0.5f && ior > 0.0f; }
				bool IsThinGlass() const { return transmission > 0.5f && ior <= 0.0f; }
			};

			static_assert(sizeof(Material) == 144, "Material layout must match common.slang");
		}
	}
}
