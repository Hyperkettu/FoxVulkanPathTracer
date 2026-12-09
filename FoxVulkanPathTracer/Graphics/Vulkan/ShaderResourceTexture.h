#pragma once

namespace Fox {

    namespace Graphics {

        namespace Vulkan {

            class ShaderResourceTexture : public Fox::Graphics::Vulkan::Texture {
            public:
                ShaderResourceTexture() = default;

                ShaderResourceTexture(
                    VkDevice device,
					VkPhysicalDevice physicalDevice,
                    VkExtent3D extent,
                    VkFormat format,
                    VkImageUsageFlags usage,
                    VkImageAspectFlags aspectFlags,
                    uint32_t mipLevels = 1)
                    : Texture(device, physicalDevice, extent, format, usage, aspectFlags, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, mipLevels)
                {
                    // --- Create sampler ---
                    VkSamplerCreateInfo samplerInfo{};
                    samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
                    samplerInfo.magFilter = VK_FILTER_LINEAR;
                    samplerInfo.minFilter = VK_FILTER_LINEAR;
                    samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_LINEAR;
                    samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_REPEAT;
                    samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_REPEAT;
                    samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_REPEAT;
                    samplerInfo.maxAnisotropy = 1.0f;
                    // Every mip level, and anisotropic filtering where a texture has them: surfaces seen at a slant
                    // (the ground ahead) stay sharp along the view without shimmering across it. The shaders give
                    // the gradients (ray cones, Shaders/common.slang)
                    samplerInfo.minLod = 0.0f;
                    samplerInfo.maxLod = VK_LOD_CLAMP_NONE;
                    if (this->mipLevels > 1) {
                        VkPhysicalDeviceProperties properties{};
                        vkGetPhysicalDeviceProperties(physicalDevice, &properties);
                        samplerInfo.anisotropyEnable = VK_TRUE;
                        samplerInfo.maxAnisotropy = std::min(16.0f, properties.limits.maxSamplerAnisotropy);
                    }

                    if (vkCreateSampler(device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS) {
                        throw std::runtime_error("Failed to create Vulkan sampler!");
                    }
                }

                ShaderResourceTexture(ShaderResourceTexture&& other) noexcept
                    : Texture(std::move(other)), sampler(other.sampler)
                {
                    other.sampler = VK_NULL_HANDLE;
                }

                ShaderResourceTexture& operator=(ShaderResourceTexture&& other) noexcept {
                    if (this != &other) {
                        Texture::operator=(std::move(other));
                        sampler = other.sampler;
                        other.sampler = VK_NULL_HANDLE;
                    }
                    return *this;
                }

                ~ShaderResourceTexture() override {
                    if (sampler) vkDestroySampler(device, sampler, nullptr);
                }

                VkSampler GetSampler() const { return sampler; }


                // Uploads tightly packed pixels. bytesPerPixel must match the texel size of the format.
                static std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> LoadFromPixelData(
                    VkDevice device, 
                    VkPhysicalDevice physicalDevice, 
                    VkCommandPool commandPool,
                    VkQueue graphicsQueue, 
                    const void* pixels, uint32_t width, uint32_t height,
                    VkFormat format = VK_FORMAT_R8G8B8A8_SRGB, uint32_t bytesPerPixel = 4, bool mipmaps = true);

                // Colour textures with cut-outs: the colour under their clear texels made the visible texels' average
                static void FillUnderTransparency(uint8_t* rgba, uint32_t width, uint32_t height);

                // The levels a full mip chain of a width x height image has (down to 1 x 1)
                static uint32_t MipLevelsFor(uint32_t width, uint32_t height);

                // Fills levels 1.. of an image from level 0 by halving it (linear blits). Expects every level in
                // TRANSFER_DST_OPTIMAL; leaves every level in SHADER_READ_ONLY_OPTIMAL, visible to dstStages.
                static void RecordMipChain(VkCommandBuffer cmd, VkImage image, uint32_t width, uint32_t height, uint32_t levels,
                    VkPipelineStageFlags dstStages);

                // Loads an image from disk. Radiance .hdr files keep their full range (RGBA16F);
                // everything else is loaded as 8-bit RGBA, interpreted as sRGB unless srgb is false.
                static std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> LoadFromFile(
                    VkDevice device, 
                    VkPhysicalDevice physicalDevice,
                    VkCommandPool commandPool,
                    VkQueue graphicsQueue,
                    const std::string& filename,
                    bool srgb = true,
                    bool mipmaps = true);

                uint32_t width = 0;
                uint32_t height = 0;

            private:
                VkSampler sampler = VK_NULL_HANDLE;
				
            };
        }
    }
}