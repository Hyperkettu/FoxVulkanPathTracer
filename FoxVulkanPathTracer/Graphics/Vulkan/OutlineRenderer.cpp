#include "FoxRenderer.h"

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace {
				// Must match Shaders/outline_mask_vert.slang
				struct MaskConstants {
					glm::mat4 toClip; // Transposed: its rows
					float index;
				};
				// Must match Shaders/outline_frag.slang
				struct OutlineConstants {
					glm::vec4 color;
					glm::vec2 texel;
					float glow;
					float line;
					float index;
				};

				void Check(VkResult result, const char* what) {
					if (result != VK_SUCCESS) {
						throw std::runtime_error(std::string("Outlines: failed to create ") + what);
					}
				}
			}

			OutlineRenderer::OutlineRenderer(const DeviceContext& context, VkRenderPass displayPass)
				: context(context), device(context.device)
			{
				// The mask's pass: cleared, then read by the outline's fragment shader
				VkAttachmentDescription attachment{};
				attachment.format = MASK_FORMAT;
				attachment.samples = VK_SAMPLE_COUNT_1_BIT;
				attachment.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
				attachment.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
				attachment.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
				attachment.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
				attachment.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
				attachment.finalLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
				const VkAttachmentReference reference{ 0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL };
				VkSubpassDescription subpass{};
				subpass.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
				subpass.colorAttachmentCount = 1;
				subpass.pColorAttachments = &reference;
				const VkSubpassDependency dependencies[2] = {
					// Skinning and edits write the vertices, the last frame read the mask
					{ VK_SUBPASS_EXTERNAL, 0, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
						VK_PIPELINE_STAGE_VERTEX_INPUT_BIT | VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_MEMORY_WRITE_BIT,
						VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, 0 },
					{ 0, VK_SUBPASS_EXTERNAL, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
						VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT, 0 },
				};
				VkRenderPassCreateInfo passInfo{ VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO };
				passInfo.attachmentCount = 1;
				passInfo.pAttachments = &attachment;
				passInfo.subpassCount = 1;
				passInfo.pSubpasses = &subpass;
				passInfo.dependencyCount = 2;
				passInfo.pDependencies = dependencies;
				Check(vkCreateRenderPass(device, &passInfo, nullptr, &maskPass), "the mask's render pass");

				VkSamplerCreateInfo samplerInfo{ VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO };
				samplerInfo.magFilter = samplerInfo.minFilter = VK_FILTER_LINEAR;
				samplerInfo.mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST;
								samplerInfo.addressModeU = samplerInfo.addressModeV = samplerInfo.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
				samplerInfo.maxAnisotropy = 1.0f;
				Check(vkCreateSampler(device, &samplerInfo, nullptr, &sampler), "the sampler");

				VkDescriptorSetLayoutBinding bindings[2]{};
				for (uint32_t i = 0; i < 2; i++) {
					bindings[i] = { i, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr };
				}
				VkDescriptorSetLayoutCreateInfo layoutInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO };
				layoutInfo.bindingCount = 2;
				layoutInfo.pBindings = bindings;
				Check(vkCreateDescriptorSetLayout(device, &layoutInfo, nullptr, &setLayout), "the descriptor set layout");
				const VkDescriptorPoolSize size{ VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, 2 };
				VkDescriptorPoolCreateInfo poolInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO };
				poolInfo.maxSets = 1;
				poolInfo.poolSizeCount = 1;
				poolInfo.pPoolSizes = &size;
				Check(vkCreateDescriptorPool(device, &poolInfo, nullptr, &pool), "the descriptor pool");
				VkDescriptorSetAllocateInfo allocateInfo{ VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO };
				allocateInfo.descriptorPool = pool;
				allocateInfo.descriptorSetCount = 1;
				allocateInfo.pSetLayouts = &setLayout;
				Check(vkAllocateDescriptorSets(device, &allocateInfo, &set), "the descriptor set");

				maskLayout = std::make_unique<PipelineLayout>(device, std::vector<VkDescriptorSetLayout>{},
					std::vector<VkPushConstantRange>{ { VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(MaskConstants) } });
				outlineLayout = std::make_unique<PipelineLayout>(device, std::vector<VkDescriptorSetLayout>{ setLayout },
					std::vector<VkPushConstantRange>{ { VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(OutlineConstants) } });

				const VkVertexInputBindingDescription binding{ 0, sizeof(Vertex), VK_VERTEX_INPUT_RATE_VERTEX };
				const VkVertexInputAttributeDescription position{ 0, 0, VK_FORMAT_R32G32B32_SFLOAT, offsetof(Vertex, position) };
				VkPipelineVertexInputStateCreateInfo vertexInput{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
				vertexInput.vertexBindingDescriptionCount = 1;
				vertexInput.pVertexBindingDescriptions = &binding;
				vertexInput.vertexAttributeDescriptionCount = 1;
				vertexInput.pVertexAttributeDescriptions = &position;

				const VkColorComponentFlags rgba = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
				VkPipelineColorBlendAttachmentState nearest{};
				nearest.blendEnable = VK_TRUE;
				nearest.colorBlendOp = nearest.alphaBlendOp = VK_BLEND_OP_MAX;
				nearest.srcColorBlendFactor = nearest.dstColorBlendFactor = VK_BLEND_FACTOR_ONE;
				nearest.srcAlphaBlendFactor = nearest.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
				nearest.colorWriteMask = rgba;
				VkPipelineColorBlendStateCreateInfo blending{ VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO };
				blending.attachmentCount = 1;
				blending.pAttachments = &nearest;

				maskPipeline = std::make_unique<Pipeline>(PipelineBuilder(device)
					.WithShader(Fox::Graphics::Enums::PipelineShaderStage::VERTEX_SHADER, "Shaders/outline_mask_vert.spv")
					.WithShader(Fox::Graphics::Enums::PipelineShaderStage::FRAGMENT_SHADER, "Shaders/outline_mask_frag.spv")
					.SetVertexInput(vertexInput)
					.WithRasterization(VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, 1.0f, VK_CULL_MODE_NONE)
					.WithDepthStencil(VK_FALSE, VK_FALSE)
					.WithColorBlending(rgba, VK_TRUE)
					.SetColorBlending(blending)
					.WithViewport(0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f) // Dynamic, like the scissor
					.WithScissor(0, 0, 1, 1)
					.SetLayout(maskLayout->Get())
					.SetRenderPass(maskPass)
					.Build());

				VkPipelineVertexInputStateCreateInfo noInput{ VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO };
				outlinePipeline = std::make_unique<Pipeline>(PipelineBuilder(device)
					.WithShader(Fox::Graphics::Enums::PipelineShaderStage::VERTEX_SHADER, "Shaders/outline_vert.spv")
					.WithShader(Fox::Graphics::Enums::PipelineShaderStage::FRAGMENT_SHADER, "Shaders/outline_frag.spv")
					.SetVertexInput(noInput)
					.WithRasterization(VK_FALSE, VK_FALSE, VK_POLYGON_MODE_FILL, 1.0f, VK_CULL_MODE_NONE)
					.WithDepthStencil(VK_FALSE, VK_FALSE)
					.WithColorBlending(rgba, VK_TRUE)
					.WithViewport(0.0f, 0.0f, 1.0f, 1.0f, 0.0f, 1.0f)
					.WithScissor(0, 0, 1, 1)
					.SetLayout(outlineLayout->Get())
					.SetRenderPass(displayPass)
					.Build());
			}

			OutlineRenderer::~OutlineRenderer() {
				if (maskFramebuffer) vkDestroyFramebuffer(device, maskFramebuffer, nullptr);
				if (maskPass) vkDestroyRenderPass(device, maskPass, nullptr);
				if (pool) vkDestroyDescriptorPool(device, pool, nullptr);
				if (setLayout) vkDestroyDescriptorSetLayout(device, setLayout, nullptr);
				if (sampler) vkDestroySampler(device, sampler, nullptr);
			}

			void OutlineRenderer::SetDepthInput(VkImageView normalDepthView) {
				depthView = normalDepthView;
				UpdateDescriptors();
			}

			void OutlineRenderer::Resize(VkExtent2D newExtent) {
				vkDeviceWaitIdle(device); // Frames in flight may still read the old mask
				if (maskFramebuffer) {
					vkDestroyFramebuffer(device, maskFramebuffer, nullptr);
					maskFramebuffer = VK_NULL_HANDLE;
				}
				extent = newExtent;
				mask = std::make_unique<StorageTexture>(device, context.physicalDevice, VkExtent3D{ extent.width, extent.height, 1 }, MASK_FORMAT,
					VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT, VK_IMAGE_ASPECT_COLOR_BIT);
				const VkImageView view = mask->GetView();
				VkFramebufferCreateInfo info{ VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO };
				info.renderPass = maskPass;
				info.attachmentCount = 1;
				info.pAttachments = &view;
				info.width = extent.width;
				info.height = extent.height;
				info.layers = 1;
				Check(vkCreateFramebuffer(device, &info, nullptr, &maskFramebuffer), "the mask's framebuffer");
				UpdateDescriptors();
			}

			void OutlineRenderer::UpdateDescriptors() {
				if (!mask || !depthView) {
					return;
				}
				const VkDescriptorImageInfo images[2] = {
					{ sampler, mask->GetView(), VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL },
					{ sampler, depthView, VK_IMAGE_LAYOUT_GENERAL },
				};
				VkWriteDescriptorSet write{ VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
				write.dstSet = set;
				write.dstBinding = 0;
				write.descriptorCount = 1;
				write.descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
				VkWriteDescriptorSet writes[2] = { write, write };
				writes[0].pImageInfo = &images[0];
				writes[1].dstBinding = 1;
				writes[1].pImageInfo = &images[1];
				vkUpdateDescriptorSets(device, 2, writes, 0, nullptr);
			}

			VkRect2D OutlineRenderer::AreaOf(const Object& object, const glm::mat4& toClip, VkExtent2D extent, float margin) {
				const VkRect2D whole{ { 0, 0 }, extent };
				if (!object.hasBounds) {
					return whole;
				}
				const glm::vec2 size(extent.width, extent.height);
				glm::vec2 low(1e30f), high(-1e30f);
				int behind = 0;
				for (int corner = 0; corner < 8; corner++) {
					const glm::vec3 p(corner & 1 ? object.boundsMax.x : object.boundsMin.x, corner & 2 ? object.boundsMax.y : object.boundsMin.y,
						corner & 4 ? object.boundsMax.z : object.boundsMin.z);
					const glm::vec4 clip = toClip * glm::vec4(p, 1.0f);
					if (clip.w < 0.01f) {
						behind++;
						continue;
					}
					const glm::vec2 pixel = (glm::vec2(clip) / clip.w * 0.5f + 0.5f) * size;
					low = glm::min(low, pixel);
					high = glm::max(high, pixel);
				}
				if (behind > 0) {
					return behind == 8 ? VkRect2D{} : whole; // Around the camera: anywhere
				}
				low = glm::clamp(low - margin, glm::vec2(0.0f), size);
				high = glm::clamp(high + margin + 1.0f, glm::vec2(0.0f), size);
				if (high.x <= low.x || high.y <= low.y) {
					return VkRect2D{};
				}
				const VkOffset2D offset{ static_cast<int32_t>(low.x), static_cast<int32_t>(low.y) };
				return { offset, { static_cast<uint32_t>(std::ceil(high.x)) - offset.x, static_cast<uint32_t>(std::ceil(high.y)) - offset.y } };
			}

			void OutlineRenderer::RecordMask(CommandList& commandList, const std::vector<Object>& objects, const View& view, VkExtent2D displayExtent,
				VkBuffer vertices, VkBuffer indices) {
				outlines.clear();
				if (objects.empty() || !vertices || !indices || !depthView || displayExtent.width == 0 || displayExtent.height == 0) {
					return;
				}

				// World -> clip space as raygen.slang sees it, unjittered; no near or far plane (z is always inside)
				const float aspect = static_cast<float>(displayExtent.width) / static_cast<float>(displayExtent.height);
				const glm::vec3 x = view.right / (view.tanHalfFov * aspect), y = -view.up / view.tanHalfFov;
				const auto row = [&view](const glm::vec3& axis) { return glm::vec4(axis, -glm::dot(axis, view.position)); };
				const glm::vec4 depth = row(view.forward);
				const glm::mat4 viewClip = glm::transpose(glm::mat4(row(x), row(y), depth * 0.5f, depth));

				struct Draw {
					const Object* object;
					glm::mat4 toClip;
					size_t outline;
				};
				std::vector<Draw> draws;
				for (const Object& object : objects) {
					const glm::mat4 toClip = viewClip * object.matrix;
					const float width = object.width * static_cast<float>(displayExtent.height) / 1080.0f;
					const VkRect2D area = AreaOf(object, toClip, displayExtent, width + 2.0f);
					if (area.extent.width == 0 || area.extent.height == 0) {
						continue;
					}
					size_t index = 0;
					while (index < outlines.size() && (outlines[index].color != object.color || outlines[index].width != width)) index++;
					if (index == outlines.size()) {
						if (index == MAX_OUTLINES) {
							continue;
						}
						outlines.push_back({ object.color, width, area });
					}
					else {
						VkRect2D& all = outlines[index].area;
						const int32_t left = std::min(all.offset.x, area.offset.x), top = std::min(all.offset.y, area.offset.y);
						const int32_t right = std::max(all.offset.x + static_cast<int32_t>(all.extent.width), area.offset.x + static_cast<int32_t>(area.extent.width));
						const int32_t bottom = std::max(all.offset.y + static_cast<int32_t>(all.extent.height), area.offset.y + static_cast<int32_t>(area.extent.height));
						all = { { left, top }, { static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top) } };
					}
					draws.push_back({ &object, toClip, index });
				}
				if (draws.empty()) {
					return;
				}
				if (!mask || extent.width != displayExtent.width || extent.height != displayExtent.height) {
					Resize(displayExtent);
				}

				const VkClearValue nothing{};
				commandList
					.BeginRenderPass(maskPass, maskFramebuffer, extent, &nothing, 1)
					.SetViewport(0, 0, extent.width, extent.height)
					.SetScissor(0, 0, extent.width, extent.height)
					.BindPipeline(maskPipeline->Get());
				const VkCommandBuffer cmd = commandList.Get();
				const VkDeviceSize offset = 0;
				vkCmdBindVertexBuffers(cmd, 0, 1, &vertices, &offset);
				vkCmdBindIndexBuffer(cmd, indices, 0, VK_INDEX_TYPE_UINT32);
				for (const Draw& draw : draws) {
					const MaskConstants constants{ glm::transpose(draw.toClip), static_cast<float>(draw.outline + 1) };
					commandList.PushConstants(maskLayout->Get(), VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(constants), &constants);
					for (const auto& [first, count] : draw.object->ranges) {
						vkCmdDrawIndexed(cmd, count, 1, first, 0, 0); // The indices are scene-wide
					}
				}
				commandList.EndRenderPass();
			}

			void OutlineRenderer::Record(CommandList& commandList) {
				if (outlines.empty()) {
					return;
				}
				commandList
					.SetViewport(0, 0, extent.width, extent.height)
					.BindPipeline(outlinePipeline->Get())
					.BindDescriptorSets(outlineLayout->Get(), 0, { set });
				for (size_t i = 0; i < outlines.size(); i++) {
					const Outline& outline = outlines[i];
					const OutlineConstants constants{ outline.color, 1.0f / glm::vec2(extent.width, extent.height), outline.width,
						std::max(outline.width * 0.22f, 1.5f), static_cast<float>(i + 1) };
					commandList.PushConstants(outlineLayout->Get(), VK_SHADER_STAGE_FRAGMENT_BIT, sizeof(constants), &constants);
					vkCmdSetScissor(commandList.Get(), 0, 1, &outline.area);
					vkCmdDraw(commandList.Get(), 3, 1, 0, 0);
				}
				commandList.SetScissor(0, 0, extent.width, extent.height);
			}
		}
	}
}
