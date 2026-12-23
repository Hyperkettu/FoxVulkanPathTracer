#include "FoxRenderer.h"

#include <chrono>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace {
				struct Constants {
					uint32_t width, height, level, firstBlock, srgb;
				};

				uint32_t LevelSize(uint32_t size, uint32_t level) { return std::max(size >> level, 1u); }
				uint32_t Blocks(uint32_t texels) { return (texels + 3) / 4; }
				constexpr uint32_t GROUP = 8; // Blocks along a workgroup's side

				// Peak signal to noise ratio of a squared error summed over the image's four channels
				double Psnr(uint64_t error, const VkExtent3D& extent) {
					const double mean = static_cast<double>(error) / (static_cast<double>(extent.width) * extent.height * 4.0);
					return mean > 0.0 ? 10.0 * std::log10(255.0 * 255.0 / mean) : 99.0;
				}

				bool Checking() {
					static const bool checking = SDL_getenv("FOX_TEXTURE_CHECK") != nullptr;
					return checking;
				}
			}

			bool TextureCompressor::IsSupported(VkPhysicalDevice physicalDevice) {
				VkPhysicalDeviceFeatures features{};
				vkGetPhysicalDeviceFeatures(physicalDevice, &features);
				if (!features.textureCompressionBC) {
					return false;
				}
				for (VkFormat format : { VK_FORMAT_BC7_UNORM_BLOCK, VK_FORMAT_BC7_SRGB_BLOCK }) {
					VkFormatProperties properties{};
					vkGetPhysicalDeviceFormatProperties(physicalDevice, format, &properties);
					const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
						| VK_FORMAT_FEATURE_TRANSFER_SRC_BIT | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
					if ((properties.optimalTilingFeatures & needed) != needed) {
						return false;
					}
				}
				return true;
			}

			bool TextureCompressor::Wants(const Texture& texture) {
				const VkExtent3D extent = texture.GetExtent();
				return (texture.GetFormat() == VK_FORMAT_R8G8B8A8_UNORM || texture.GetFormat() == VK_FORMAT_R8G8B8A8_SRGB)
					&& std::max(extent.width, extent.height) >= SMALLEST;
			}

			TextureCompressor::TextureCompressor(VkDevice device, VkPhysicalDevice physicalDevice)
				: device(device), physicalDevice(physicalDevice)
			{
				descriptors = std::make_unique<DescriptorSetBuilder>(device);
				descriptors->AddBinding(0, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_SHADER_STAGE_COMPUTE_BIT)
					.AddBinding(1, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT)
					.AddBinding(2, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_SHADER_STAGE_COMPUTE_BIT)
					.AddBinding(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_SHADER_STAGE_COMPUTE_BIT)
					.SetMaxSets(1).Build();
				set = std::make_unique<DescriptorSet>(descriptors->AllocateSet());
				layout = std::make_unique<PipelineLayout>(device, std::vector<VkDescriptorSetLayout>{ descriptors->GetLayout().Get() },
					std::vector<VkPushConstantRange>{ { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(Constants) } });

				const char* const shaders[PASSES] = { "Shaders/bc7_compress_blocks.spv", "Shaders/bc7_compress_check.spv" };
				for (uint32_t pass = 0; pass < (Checking() ? PASSES : 1u); pass++) {
					const std::vector<char> code = Fox::Core::FileSystem::ReadBinaryFile(shaders[pass]);
					VkShaderModuleCreateInfo moduleInfo{ VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO };
					moduleInfo.codeSize = code.size();
					moduleInfo.pCode = reinterpret_cast<const uint32_t*>(code.data());
					VkShaderModule module = VK_NULL_HANDLE;
					VkResult result = vkCreateShaderModule(device, &moduleInfo, nullptr, &module);
					if (result == VK_SUCCESS) {
						VkComputePipelineCreateInfo pipelineInfo{ VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO };
						pipelineInfo.stage = { VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO };
						pipelineInfo.stage.stage = VK_SHADER_STAGE_COMPUTE_BIT;
						pipelineInfo.stage.module = module;
						pipelineInfo.stage.pName = "main";
						pipelineInfo.layout = layout->Get();
						result = vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, nullptr, &pipelines[pass]);
						vkDestroyShaderModule(device, module, nullptr);
					}
					if (result != VK_SUCCESS) {
						for (VkPipeline pipeline : pipelines) {
							if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
						}
						throw std::runtime_error(std::string("Failed to create the pipeline of ") + shaders[pass]);
					}
				}
			}

			TextureCompressor::~TextureCompressor() {
				for (VkPipeline pipeline : pipelines) {
					if (pipeline) vkDestroyPipeline(device, pipeline, nullptr);
				}
			}

			void TextureCompressor::Bind(const Texture& source, const Texture& compressed, VkBuffer blocks, VkBuffer check) {
				const VkDescriptorImageInfo images[2] = {
					{ VK_NULL_HANDLE, source.GetView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
					{ VK_NULL_HANDLE, compressed.GetView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
				};
				const VkDescriptorBufferInfo buffers[2] = { { blocks, 0, VK_WHOLE_SIZE }, { check, 0, VK_WHOLE_SIZE } };
				VkWriteDescriptorSet writes[4];
				for (uint32_t b = 0; b < 4; b++) {
					writes[b] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
					writes[b].dstSet = set->Get();
					writes[b].dstBinding = b;
					writes[b].descriptorCount = 1;
					writes[b].descriptorType = b % 2 == 0 ? VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
					if (b % 2 == 0) writes[b].pImageInfo = &images[b / 2];
					else writes[b].pBufferInfo = &buffers[b / 2];
				}
				vkUpdateDescriptorSets(device, 4, writes, 0, nullptr);
			}

			std::unique_ptr<ShaderResourceTexture> TextureCompressor::Compress(const Texture& source, VkCommandPool commandPool, VkQueue queue) {
				const auto started = std::chrono::steady_clock::now();
				const VkExtent3D extent = source.GetExtent();
				const uint32_t levels = source.GetMipLevels();
				const bool srgb = source.GetFormat() == VK_FORMAT_R8G8B8A8_SRGB;

				auto texture = std::make_unique<ShaderResourceTexture>(device, physicalDevice, extent,
					srgb ? VK_FORMAT_BC7_SRGB_BLOCK : VK_FORMAT_BC7_UNORM_BLOCK,
					VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT, levels);
				texture->width = extent.width;
				texture->height = extent.height;

				uint32_t total = 0;
				std::vector<uint32_t> first(levels);
				for (uint32_t level = 0; level < levels; level++) {
					first[level] = total;
					total += Blocks(LevelSize(extent.width, level)) * Blocks(LevelSize(extent.height, level));
				}
				Buffer blocks(device, physicalDevice, static_cast<VkDeviceSize>(total) * 16,
					VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
				// The error of the largest level, a sum per workgroup
				const uint32_t groups = ((Blocks(extent.width) + GROUP - 1) / GROUP) * ((Blocks(extent.height) + GROUP - 1) / GROUP);
				Buffer errors(device, physicalDevice, static_cast<VkDeviceSize>(groups) * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
				std::memset(errors.Map(), 0, static_cast<size_t>(groups) * 16);
				errors.Unmap();
				Bind(source, source, blocks.Get(), errors.Get());

				CommandList commandList(device, commandPool);
				commandList.Begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
				VkCommandBuffer cmd = commandList.Get();
				// The source was uploaded for the shaders that draw: it is read here first
				VkMemoryBarrier uploaded{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT };
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &uploaded, 0, nullptr, 0, nullptr);
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[0]);
				const VkDescriptorSet descriptorSet = set->Get();
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout->Get(), 0, 1, &descriptorSet, 0, nullptr);
				std::vector<VkBufferImageCopy> copies(levels);
				for (uint32_t level = 0; level < levels; level++) {
					const uint32_t width = LevelSize(extent.width, level), height = LevelSize(extent.height, level);
					const Constants constants{ width, height, level, first[level], srgb ? 1u : 0u };
					vkCmdPushConstants(cmd, layout->Get(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
					vkCmdDispatch(cmd, (Blocks(width) + GROUP - 1) / GROUP, (Blocks(height) + GROUP - 1) / GROUP, 1);
					copies[level] = {};
					copies[level].bufferOffset = static_cast<VkDeviceSize>(first[level]) * 16;
					copies[level].imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
					copies[level].imageExtent = { width, height, 1 };
				}

				VkMemoryBarrier written{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT | VK_ACCESS_HOST_READ_BIT };
				VkImageMemoryBarrier image{ VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
				image.srcQueueFamilyIndex = image.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
				image.image = texture->GetImage();
				image.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 };
				image.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				image.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
				image.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT | VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &written, 0, nullptr, 1, &image);
				vkCmdCopyBufferToImage(cmd, blocks.Get(), texture->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, levels, copies.data());
				image.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
				image.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				image.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
				image.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &image);
				commandList.End().SubmitAndWait(queue);

				if (Checking()) {
					std::cout << "Texture check: compressed in " << std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() << " ms";
					Check(source, *texture, commandPool, queue);
				}
				uint64_t error = 0;
				const uint32_t* values = static_cast<const uint32_t*>(errors.Map());
				for (uint32_t g = 0; g < groups; g++) {
					error += values[g * 4];
				}
				errors.Unmap();
				if (Psnr(error, extent) < LOWEST_PSNR) {
					return nullptr;
				}
				return texture;
			}

			void TextureCompressor::Check(const Texture& source, const Texture& compressed, VkCommandPool commandPool, VkQueue queue) {
				const VkExtent3D extent = source.GetExtent();
				const uint32_t groupsX = (Blocks(extent.width) + GROUP - 1) / GROUP, groupsY = (Blocks(extent.height) + GROUP - 1) / GROUP;
				const size_t groups = static_cast<size_t>(groupsX) * groupsY;
				Buffer results(device, physicalDevice, groups * 16, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
					VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
				std::memset(results.Map(), 0, groups * 16);
				results.Unmap();
				Bind(source, compressed, results.Get(), results.Get());

				const Constants constants{ extent.width, extent.height, 0, 0, source.GetFormat() == VK_FORMAT_R8G8B8A8_SRGB ? 1u : 0u };
				CommandList commandList(device, commandPool);
				commandList.Begin(VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT);
				VkCommandBuffer cmd = commandList.Get();
				vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, pipelines[1]);
				const VkDescriptorSet descriptorSet = set->Get();
				vkCmdBindDescriptorSets(cmd, VK_PIPELINE_BIND_POINT_COMPUTE, layout->Get(), 0, 1, &descriptorSet, 0, nullptr);
				vkCmdPushConstants(cmd, layout->Get(), VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(constants), &constants);
				vkCmdDispatch(cmd, groupsX, groupsY, 1);
				VkMemoryBarrier toHost{ VK_STRUCTURE_TYPE_MEMORY_BARRIER, nullptr, VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_HOST_READ_BIT };
				vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
				commandList.End().SubmitAndWait(queue);

				uint64_t error = 0, wrong = 0, mode6 = 0, mode1 = 0;
				const uint32_t* values = static_cast<const uint32_t*>(results.Map());
				for (size_t g = 0; g < groups; g++) {
					error += values[g * 4];
					wrong += values[g * 4 + 1];
					mode6 += values[g * 4 + 2];
					mode1 += values[g * 4 + 3];
				}
				results.Unmap();
				const double blocks = static_cast<double>(Blocks(extent.width)) * Blocks(extent.height);
				std::cout << ", " << extent.width << " x " << extent.height << (constants.srgb ? " colour" : " data") << ", PSNR "
					<< Psnr(error, extent) << " dB, modes 6 / 1 / 5: " << std::lround(100.0 * mode6 / blocks) << " / "
					<< std::lround(100.0 * mode1 / blocks) << " / " << std::lround(100.0 * (blocks - mode6 - mode1) / blocks) << " %, "
					<< wrong << " blocks decode wrong" << std::endl;
			}
		}
	}
}
