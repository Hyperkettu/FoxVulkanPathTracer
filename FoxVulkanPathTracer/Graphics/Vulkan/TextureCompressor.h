#pragma once

#include <memory>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// Compresses RGBA8 textures to BC7 on the GPU (Shaders/bc7_compress.slang): a quarter of the video memory, with a
			// loss hardly seen, and decoded by the texture units as they are sampled. Every mip level is compressed.
			class TextureCompressor {
			public:
				TextureCompressor(VkDevice device, VkPhysicalDevice physicalDevice);
				~TextureCompressor();

				TextureCompressor(const TextureCompressor&) = delete;
				TextureCompressor& operator=(const TextureCompressor&) = delete;

				// Whether the GPU samples BC7 (every desktop GPU does)
				static bool IsSupported(VkPhysicalDevice physicalDevice);
				// Whether the texture is worth compressing: RGBA8 and not small (a small one, often a picture of the UI, saves
				// next to nothing and shows its blocks the most)
				static bool Wants(const Texture& texture);

				// The texture in BC7, ready to be sampled; null when it would lose too much (noise in every channel, as in
				// the finest normal maps, does not fit the format). Waits for the GPU. Throws when there is no memory for it: the
				// original is left as it was.
				std::unique_ptr<ShaderResourceTexture> Compress(const Texture& source, VkCommandPool commandPool, VkQueue queue);

			private:
				static constexpr uint32_t SMALLEST = 512; // Texels along the longer side
				static constexpr double LOWEST_PSNR = 35.0; // Decibels: below, the texture stays as it was
				static constexpr uint32_t PASSES = 2;     // Compress; check (FOX_TEXTURE_CHECK=1)

				void Check(const Texture& source, const Texture& compressed, VkCommandPool commandPool, VkQueue queue);
				void Bind(const Texture& source, const Texture& compressed, VkBuffer blocks, VkBuffer check);

				VkDevice device = VK_NULL_HANDLE;
				VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
				std::unique_ptr<DescriptorSetBuilder> descriptors;
				std::unique_ptr<DescriptorSet> set;
				std::unique_ptr<PipelineLayout> layout;
				VkPipeline pipelines[PASSES] = {};
			};
		}
	}
}
