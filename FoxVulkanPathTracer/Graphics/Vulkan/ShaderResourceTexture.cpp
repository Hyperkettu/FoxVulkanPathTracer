#include "FoxRenderer.h"

#include <glm/gtc/packing.hpp>

// stb_image is declared through FoxRenderer.h; its implementation is compiled in GLTFLoader.cpp.

namespace Fox {

    namespace Graphics {

        namespace Vulkan {

            std::unique_ptr<ShaderResourceTexture> ShaderResourceTexture::LoadFromFile(
                VkDevice device,
                VkPhysicalDevice physicalDevice,
                VkCommandPool commandPool,
                VkQueue graphicsQueue,
                const std::string& filename,
                bool srgb,
                bool mipmaps)
            {
                int width = 0, height = 0, channels = 0;
                const std::string file = Fox::Core::Project::Resolve(filename); // The project's, else the engine's

                if (stbi_is_hdr(file.c_str())) {
                    float* pixels = stbi_loadf(file.c_str(), &width, &height, &channels, STBI_rgb_alpha);
                    if (!pixels)
                        throw std::runtime_error("Failed to load HDR image: " + filename);

                    // Half floats keep the dynamic range at half the memory, and unlike RGBA32F
                    // the format is guaranteed to support linear filtering.
                    const size_t componentCount = static_cast<size_t>(width) * static_cast<size_t>(height) * 4;
                    std::vector<uint16_t> halfPixels(componentCount);
                    for (size_t i = 0; i < componentCount; i++) {
                        halfPixels[i] = glm::packHalf1x16(std::min(pixels[i], 65504.0f));
                    }
                    stbi_image_free(pixels);

                    return LoadFromPixelData(device, physicalDevice, commandPool, graphicsQueue,
                        halfPixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                        VK_FORMAT_R16G16B16A16_SFLOAT, 4 * sizeof(uint16_t), mipmaps);
                }

                stbi_uc* pixels = stbi_load(file.c_str(), &width, &height, &channels, STBI_rgb_alpha);
                if (!pixels)
                    throw std::runtime_error("Failed to load texture image: " + filename);

                auto texture = LoadFromPixelData(device, physicalDevice, commandPool, graphicsQueue,
                    pixels, static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                    srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4, mipmaps);

                stbi_image_free(pixels);

                return texture;
            }

            std::unique_ptr<ShaderResourceTexture> ShaderResourceTexture::LoadFromPixelData(
                VkDevice device,
                VkPhysicalDevice physicalDevice,
                VkCommandPool commandPool,
                VkQueue graphicsQueue,
                const void* pixels, uint32_t width, uint32_t height,
                VkFormat format, uint32_t bytesPerPixel, bool mipmaps)
            {
                // A mip chain, made on the GPU by linear blits: where the format can be blitted and filtered
                if (mipmaps) {
                    VkFormatProperties properties{};
                    vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &properties);
                    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_BLIT_SRC_BIT | VK_FORMAT_FEATURE_BLIT_DST_BIT
                        | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
                    mipmaps = (properties.optimalTilingFeatures & needed) == needed;
                }
                const uint32_t levels = mipmaps ? MipLevelsFor(width, height) : 1u;

                auto texture = std::make_unique<ShaderResourceTexture>(
                    device,
                    physicalDevice,
                    VkExtent3D{ width, height, 1 },
                    format,
                    VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (levels > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u),
                    VK_IMAGE_ASPECT_COLOR_BIT,
                    levels);

                texture->width = width;
                texture->height = height;

                const VkDeviceSize imageSize = static_cast<VkDeviceSize>(width) * height * bytesPerPixel;

                Buffer stagingBuffer(device, physicalDevice, imageSize,
                    VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                    VK_MEMORY_PROPERTY_HOST_COHERENT_BIT | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT);

                // Filled on a copy in ordinary memory: the mapped staging memory is write-combined, and reading it
                // back (as the fill does) takes seconds for a large texture
                std::vector<uint8_t> filled;
                if (levels > 1 && format == VK_FORMAT_R8G8B8A8_SRGB) {
                    const uint8_t* source = static_cast<const uint8_t*>(pixels);
                    filled.assign(source, source + static_cast<size_t>(imageSize));
                    FillUnderTransparency(filled.data(), width, height);
                    pixels = filled.data();
                }
                void* stagingBufferData = stagingBuffer.Map();
                memcpy(stagingBufferData, pixels, static_cast<size_t>(imageSize));
                stagingBuffer.Unmap();

                VkImageSubresourceRange subresource{};
                subresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                subresource.baseMipLevel = 0;
                subresource.levelCount = levels;
                subresource.baseArrayLayer = 0;
                subresource.layerCount = 1;

                VkBufferImageCopy region{};
                region.bufferOffset = 0;
                region.bufferRowLength = 0;
                region.bufferImageHeight = 0;
                region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
                region.imageSubresource.mipLevel = 0;
                region.imageSubresource.baseArrayLayer = 0;
                region.imageSubresource.layerCount = 1;
                region.imageOffset = { 0, 0, 0 };
                region.imageExtent = { width, height, 1 };

                // The textures are sampled from ray tracing shaders, not fragment shaders.
                const VkPipelineStageFlags samplingStages =
                    VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR;

                CommandList cmdList(device, commandPool);
                cmdList.Begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT)
                    .TransitionImageLayout(texture->image,
                        VK_IMAGE_LAYOUT_UNDEFINED,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        subresource)
                    .CopyBufferToImage(
                        stagingBuffer.Get(),
                        texture->image,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        region);
                if (levels > 1) {
                    RecordMipChain(cmdList.Get(), texture->image, width, height, levels, samplingStages);
                }
                else {
                    cmdList.TransitionImageLayout(texture->image,
                        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                        VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                        subresource,
                        VK_PIPELINE_STAGE_TRANSFER_BIT,
                        samplingStages);
                }
                cmdList.End().SubmitAndWait(graphicsQueue);

                return texture;
            }

            void ShaderResourceTexture::FillUnderTransparency(uint8_t* rgba, uint32_t width, uint32_t height) {
                // The smaller levels average texels, the clear ones too: whatever colour a cut-out texture (leaves)
                // holds under its clear texels would tint them (often black or a leftover colour). Filled with the
                // average of the visible texels, they blend in instead.
                const size_t count = static_cast<size_t>(width) * height;
                uint64_t sum[3] = {}, visible = 0, clear = 0;
                for (size_t i = 0; i < count; i++) {
                    const uint8_t* p = rgba + i * 4;
                    if (p[3] >= 128) {
                        sum[0] += p[0]; sum[1] += p[1]; sum[2] += p[2];
                        visible++;
                    }
                    else if (p[3] < 8) {
                        clear++;
                    }
                }
                if (visible == 0 || clear == 0) {
                    return;
                }
                const uint8_t fill[3] = { static_cast<uint8_t>(sum[0] / visible), static_cast<uint8_t>(sum[1] / visible),
                    static_cast<uint8_t>(sum[2] / visible) };
                for (size_t i = 0; i < count; i++) {
                    uint8_t* p = rgba + i * 4;
                    if (p[3] < 8) {
                        p[0] = fill[0]; p[1] = fill[1]; p[2] = fill[2];
                    }
                }
            }

            uint32_t ShaderResourceTexture::MipLevelsFor(uint32_t width, uint32_t height) {
                uint32_t levels = 1;
                for (uint32_t size = std::max(width, height); size > 1; size >>= 1) {
                    levels++;
                }
                return levels;
            }

            void ShaderResourceTexture::RecordMipChain(VkCommandBuffer cmd, VkImage image, uint32_t width, uint32_t height, uint32_t levels,
                VkPipelineStageFlags dstStages)
            {
                VkImageMemoryBarrier barrier{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
                barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                barrier.image = image;
                barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

                int32_t w = static_cast<int32_t>(width), h = static_cast<int32_t>(height);
                for (uint32_t level = 1; level < levels; level++) {
                    // The level above, just written: now the source
                    barrier.subresourceRange.baseMipLevel = level - 1;
                    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

                    const int32_t halfW = std::max(w / 2, 1), halfH = std::max(h / 2, 1);
                    VkImageBlit blit{};
                    blit.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1 };
                    blit.srcOffsets[1] = { w, h, 1 };
                    blit.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
                    blit.dstOffsets[1] = { halfW, halfH, 1 };
                    vkCmdBlitImage(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &blit, VK_FILTER_LINEAR);

                    // Done as a source: ready for the shaders
                    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                    barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                    barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, dstStages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
                    w = halfW;
                    h = halfH;
                }
                // The last level was only written
                barrier.subresourceRange.baseMipLevel = levels - 1;
                barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                barrier.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
                barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
                vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, dstStages, 0, 0, nullptr, 0, nullptr, 1, &barrier);
            }

        } // namespace Vulkan
    }     // namespace Graphics
} // namespace Fox
