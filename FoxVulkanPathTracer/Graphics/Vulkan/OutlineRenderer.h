#pragma once

#include <memory>
#include <vector>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// A glowing border around chosen objects over the final image, e.g. what the player can interact with
			// (MeshComponent::outline; scripts: Entity.SetOutline). Two steps: RecordMask draws the objects' silhouettes
			// into an image of the display's size, Record (inside the tone mapping render pass) the border around them.
			// Costs nothing while no object has one.
			class OutlineRenderer {
			public:
				using Object = OutlinedObject;
				struct View {
					glm::vec3 position{ 0.0f }, right{ 1, 0, 0 }, up{ 0, 1, 0 }, forward{ 0, 0, 1 };
					float tanHalfFov = 1.0f;
				};
				static constexpr size_t MAX_OUTLINES = 64; // Looks at once; the rest get none

				OutlineRenderer(const DeviceContext& context, VkRenderPass displayPass);
				~OutlineRenderer();

				OutlineRenderer(const OutlineRenderer&) = delete;
				OutlineRenderer& operator=(const OutlineRenderer&) = delete;

				// The G-buffer's normals and depth. Call again whenever it is recreated (while the GPU is idle).
				void SetDepthInput(VkImageView normalDepthView);

				// Draws the silhouettes. Outside any render pass, before Record.
				void RecordMask(CommandList& commandList, const std::vector<Object>& objects, const View& view, VkExtent2D extent,
					VkBuffer vertices, VkBuffer indices);
				// Draws the outlines of the last RecordMask
				void Record(CommandList& commandList);

			private:
				static constexpr VkFormat MASK_FORMAT = VK_FORMAT_R16G16B16A16_SFLOAT;
				struct Outline {
					glm::vec4 color;
					float width;
					VkRect2D area;
				};

				void Resize(VkExtent2D newExtent);
				void UpdateDescriptors();
				// The pixels an object's outline can touch (an empty rectangle: it is out of view)
				static VkRect2D AreaOf(const Object& object, const glm::mat4& toClip, VkExtent2D extent, float margin);

				DeviceContext context;
				VkDevice device = VK_NULL_HANDLE;
				VkExtent2D extent{};
				std::unique_ptr<StorageTexture> mask;
				VkRenderPass maskPass = VK_NULL_HANDLE;
				VkFramebuffer maskFramebuffer = VK_NULL_HANDLE;
				VkSampler sampler = VK_NULL_HANDLE;
				VkDescriptorSetLayout setLayout = VK_NULL_HANDLE;
				VkDescriptorPool pool = VK_NULL_HANDLE;
				VkDescriptorSet set = VK_NULL_HANDLE;
				VkImageView depthView = VK_NULL_HANDLE;
				std::unique_ptr<PipelineLayout> maskLayout, outlineLayout;
				std::unique_ptr<Pipeline> maskPipeline, outlinePipeline;
				std::vector<Outline> outlines; // This frame's
			};
		}
	}
}
