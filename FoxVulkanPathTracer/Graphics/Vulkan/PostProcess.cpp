#include "FoxRenderer.h"

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace Managers = Fox::Graphics::Managers::Vulkan;

			namespace {
				// Must match ToneMappingConstants in Shaders/tonemapping_frag.slang
				struct ToneMappingConstants {
					float exposure; // Linear scale
					float brightness;
					float contrast;
					float saturation;
					float bloom;      // 0: no bloom (its image is not read)
					float bloomScale; // 1 / the levels added up in the bloom's first level
					float zoomBlur;   // 0: none
					float zoomCenterX;
					float zoomCenterY;
					float view;       // View
					float right[3];
					float up[3];
					float forward[3];
					float toneMapper; // ToneMapper
					float wireframe[3]; // Grade::wireframeColor
				};

				static_assert(sizeof(ToneMappingConstants) == PostProcessor::PUSH_CONSTANT_SIZE, "Push constant size mismatch");
			}

			PostProcessor::PostProcessor(const DeviceContext& context)
				: context(context), device(context.device)
				, bloomPrefilter(context.device, "Shaders/bloom_prefilter.spv", 1, 1, 0, 1)
				, bloomDown(context.device, "Shaders/bloom_down.spv", 1, BLOOM_LEVELS - 1, 0, 1)
				, bloomUp(context.device, "Shaders/bloom_up.spv", 1, BLOOM_LEVELS - 1, 0, 1)
			{
				// Bilinear: denoisers without their own upscaler output at render resolution, which can be below the
				// swapchain resolution. At equal resolution it samples texel centers, so the result is exact.
				VkSamplerCreateInfo samplerInfo{};
				samplerInfo.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
				samplerInfo.magFilter = VK_FILTER_LINEAR;
				samplerInfo.minFilter = VK_FILTER_LINEAR;
				samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
				samplerInfo.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.maxAnisotropy = 1.0f;

				if (vkCreateSampler(device, &samplerInfo, nullptr, &sampler) != VK_SUCCESS) {
					throw std::runtime_error("Failed to create the tone mapping sampler!");
				}

				descriptorSet = std::make_unique<DescriptorSet>(
					Managers::DescriptorManager::Get().GetDescriptorSet(Managers::Descriptor::TONE_MAPPING)->AllocateSet());
			}

			PostProcessor::~PostProcessor() {
				// The descriptor set is freed together with its pool (owned by the DescriptorManager).
				if (sampler) {
					vkDestroySampler(device, sampler, nullptr);
				}
			}

			void PostProcessor::SetInput(VkImageView hdrImageView, VkImageLayout layout) {
				inputView = hdrImageView;
				inputLayout = layout;
				descriptorSet->ClearWrites();
				descriptorSet->SetCombinedImageSampler(0, hdrImageView, sampler, layout);
				descriptorSet->Update();
				if (!bloomLevels.empty()) {
					bloomPrefilter.BindImages(0, { bloomLevels[0]->GetView() }, { inputView }, sampler, inputLayout);
				}
			}

			void PostProcessor::SetNormalInput(VkImageView normalDepthView, VkImageView albedoView) {
				// Read with Load (texel by texel): no filtering of the 32 bit float image is needed
				descriptorSet->ClearWrites();
				descriptorSet->SetCombinedImageSampler(2, normalDepthView, sampler, VK_IMAGE_LAYOUT_GENERAL);
				descriptorSet->SetCombinedImageSampler(3, albedoView, sampler, VK_IMAGE_LAYOUT_GENERAL);
				descriptorSet->Update();
			}

			void PostProcessor::ResizeBloom(VkExtent2D extent) {
				if (!bloomLevels.empty()) {
					vkDeviceWaitIdle(device); // Frames in flight may still read the old images
				}
				bloomLevels.clear();
				bloomExtents.clear();
				VkExtent2D size = extent;
				for (uint32_t level = 0; level < BLOOM_LEVELS; level++) {
					size = { std::max(1u, (size.width + 1) / 2), std::max(1u, (size.height + 1) / 2) };
					bloomExtents.push_back(size);
					bloomLevels.push_back(RayTracing::CreateStorageImage(context, size, VK_FORMAT_R16G16B16A16_SFLOAT));
				}
				if (inputView) {
					bloomPrefilter.BindImages(0, { bloomLevels[0]->GetView() }, { inputView }, sampler, inputLayout);
				}
				for (uint32_t level = 1; level < BLOOM_LEVELS; level++) {
					bloomDown.BindImages(level - 1, { bloomLevels[level]->GetView() }, { bloomLevels[level - 1]->GetView() }, sampler);
				}
				for (uint32_t level = 0; level + 1 < BLOOM_LEVELS; level++) {
					bloomUp.BindImages(level, { bloomLevels[level]->GetView() }, { bloomLevels[level + 1]->GetView() }, sampler);
				}
				descriptorSet->ClearWrites();
				descriptorSet->SetCombinedImageSampler(1, bloomLevels[0]->GetView(), sampler, VK_IMAGE_LAYOUT_GENERAL);
				descriptorSet->Update();
				bloomDisplay = extent;
			}

			void PostProcessor::RecordBloom(CommandList& commandList) {
				const auto computeToCompute = [&commandList]() {
					commandList.MemoryBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
						VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
				};
				// The image is written before (and the last frame's tone mapping read the first level)
				commandList.MemoryBarrier(VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					VK_ACCESS_MEMORY_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT);
				bloomPrefilter.Dispatch(commandList, bloomExtents[0], 0);
				for (uint32_t level = 1; level < BLOOM_LEVELS; level++) {
					computeToCompute();
					bloomDown.Dispatch(commandList, bloomExtents[level], level - 1);
				}
				for (uint32_t level = BLOOM_LEVELS - 1; level-- > 0;) {
					computeToCompute();
					bloomUp.Dispatch(commandList, bloomExtents[level], level);
				}
				commandList.MemoryBarrier(VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
					VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);
			}

			void PostProcessor::Record(CommandList& commandList, VkFramebuffer framebuffer, VkExtent2D extent,
				const std::function<void(CommandList&)>& overlay) {
				std::array<VkClearValue, 2> clearValues{};
				clearValues[0].color = { { 0.0f, 0.0f, 0.0f, 1.0f } };
				clearValues[1].depthStencil = { 1.0f, 0 };

				auto& pipelineManager = Managers::PipelineManager::Get();
				VkPipeline pipeline = pipelineManager.GetPipeline(Managers::PipelineCategory::POST_PROCESSOR)->Get();
				VkPipelineLayout pipelineLayout = pipelineManager.GetPipelineLayout(Managers::PipelineCategory::POST_PROCESSOR)->Get();
				VkRenderPass renderPass = Managers::RenderPassManager::Get().GetPass(Managers::RenderPass::DEFAULT)->Get();

				// The tone mapping reads the bloom's first level: its images exist even while the bloom is off
				if (bloomLevels.empty() || extent.width != bloomDisplay.width || extent.height != bloomDisplay.height) {
					ResizeBloom(extent);
				}
				const float bloom = std::clamp(grade.bloom, 0.0f, 1.0f);
				if (bloom > 0.0f && inputView) {
					RecordBloom(commandList);
				}

				const ToneMappingConstants constants{ std::pow(2.0f, grade.exposure), grade.brightness, std::max(grade.contrast, 0.0f),
					std::max(grade.saturation, 0.0f), inputView ? bloom : 0.0f, 1.0f / static_cast<float>(BLOOM_LEVELS),
					std::clamp(grade.zoomBlur, 0.0f, 1.0f), grade.zoomBlurCenterX, grade.zoomBlurCenterY, static_cast<float>(view),
					{ viewRight.x, viewRight.y, viewRight.z }, { viewUp.x, viewUp.y, viewUp.z }, { viewForward.x, viewForward.y, viewForward.z },
					static_cast<float>(std::clamp(static_cast<int>(grade.toneMapper), 0, static_cast<int>(ToneMapper::Count) - 1)),
					{ grade.wireframeColor.r, grade.wireframeColor.g, grade.wireframeColor.b } };

				commandList
					.BeginRenderPass(renderPass, framebuffer, extent, clearValues.data(), static_cast<uint32_t>(clearValues.size()))
					.SetViewport(0, 0, extent.width, extent.height)
					.SetScissor(0, 0, extent.width, extent.height)
					.BindPipeline(pipeline)
					.BindDescriptorSets(pipelineLayout, 0, { descriptorSet->Get() })
					.PushConstants(pipelineLayout, VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(constants), &constants)
					.RenderMeshShader(1, 1, 1);

				if (overlay) {
					overlay(commandList);
				}

				commandList.EndRenderPass();
			}

		}
	}
}
