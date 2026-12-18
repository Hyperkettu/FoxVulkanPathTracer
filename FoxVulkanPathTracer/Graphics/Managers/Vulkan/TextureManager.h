#pragma once

#include <unordered_map>

namespace Fox {

	namespace Graphics {

		namespace Managers {

			namespace Vulkan {

				enum class DepthTexture : int32_t {
					DEFAULT_DEPTH_STENCIL = 0,
				};

				// Owns the textures shared across the renderer: the depth buffer of the presentation pass
				// and the bindless array sampled by the ray tracing shaders (material textures + environment map).
				class TextureManager : public Fox::Core::Singleton<TextureManager> {
					friend class Singleton<Fox::Graphics::Managers::Vulkan::TextureManager>;

				public:
					// Size of the bindless texture array declared in the descriptor set layout.
					static constexpr uint32_t MAX_BINDLESS_TEXTURES = 1024;

					TextureManager() = default;
					~TextureManager() = default;

					bool Initialize(
						VkDevice device,
						VkPhysicalDevice physicalDevice,
						VkExtent2D extent,
						VkFormat depthFormat,
						VkQueue graphicsQueue,
						VkCommandPool commandPool);

					// Recreates the resolution dependent textures. The device must be idle.
					void Resize(VkExtent2D extent);

					void Destroy() {
						bindlessTextureDescriptorSet = nullptr;
						depthTextures.clear();
						bindlessTextureArray.clear();
						shrinkableTextures.clear();
						environmentUBO = nullptr;
						environmentSamplingTable = nullptr;
					}

					// Takes ownership and returns the index the shaders use to address the texture. shrinkable: an image
					// read from a file or a model, never written afterwards, so it may be halved to fit video memory
					// (ShrinkTexturesTo); textures written while running (terrain blend maps, canvases) keep their size.
					uint32_t AddBindlessTexture(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture, bool shrinkable = false) {
						if (bindlessTextureArray.size() >= MAX_BINDLESS_TEXTURES) {
							throw std::runtime_error("Bindless texture array is full - raise TextureManager::MAX_BINDLESS_TEXTURES.");
						}

						bindlessTextureArray.push_back(std::move(texture));
						shrinkableTextures.push_back(shrinkable);
						return static_cast<uint32_t>(bindlessTextureArray.size() - 1);
					}

					// Video memory the bindless textures take, every mip level counted
					uint64_t GetBindlessTextureBytes() const;

					// Halves the largest shrinkable textures (each loses its top mip level, copied on the GPU) until all of
					// them take at most budget bytes, none below SHRINK_MIN texels across. The device must be idle; the
					// textures' descriptors must be written again afterwards. Returns the indices of the halved ones.
					std::vector<uint32_t> ShrinkTexturesTo(uint64_t budget);
					static constexpr uint32_t SHRINK_MIN = 1024;

					// Uploads the current environment settings (map index + intensity) to the GPU.
					void UpdateEnvironment();

					// Loads another environment map (an HDR image) in place of the one shown, with its sampling table.
					// The device must be idle; afterwards the bindless textures and the sampling table binding must be
					// written again. False (the map shown stays): the file is missing or unreadable, error says why.
					bool SetEnvironmentMap(const std::string& path, std::string& error);
					const std::string& GetEnvironmentMapPath() const { return environmentMapPath; }

					inline const std::vector<std::unique_ptr<Fox::Graphics::Vulkan::Texture>>& GetBindlessTextureArray() const {
						return bindlessTextureArray;
					}

					inline std::unique_ptr<Fox::Graphics::Vulkan::DepthTexture>& GetDepthTexture(Fox::Graphics::Managers::Vulkan::DepthTexture depthTexture) {
						return depthTextures[depthTexture];
					}

					std::unique_ptr<Fox::Graphics::Vulkan::DescriptorSet > bindlessTextureDescriptorSet;
					std::unique_ptr<Fox::Graphics::Vulkan::ConstantBuffer<Fox::Graphics::Vulkan::Environment>> environmentUBO;

					// Lets the path tracer pick directions towards the bright parts of the environment map (sun, sky)
					std::unique_ptr<Fox::Graphics::Vulkan::ShaderStorageBuffer<Fox::Graphics::Vulkan::EnvironmentCell>> environmentSamplingTable;

					static uint32_t ENVIRONMENT_MAP_TEXTURE_INDEX;
					static float ENVIRONMENT_MAP_INTENSITY;
					// The time of day's sky (MainRayTracingScene::GetDaylight): times the intensity, and its colour
					static float SKY_SCALE;
					static glm::vec3 SKY_TINT;

				private:
					// Builds environmentSamplingTable from the HDR image at path
					void BuildEnvironmentSamplingTable(const std::string& path, VkQueue queue, VkCommandPool commandPool);

					std::string environmentMapPath;
					VkQueue uploadQueue = VK_NULL_HANDLE;
					VkCommandPool uploadPool = VK_NULL_HANDLE;

					uint32_t environmentTableWidth = 0;
					uint32_t environmentTableHeight = 0;

					VkDevice device = VK_NULL_HANDLE; 
					VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
					VkFormat depthFormat = VK_FORMAT_UNDEFINED;

					std::unordered_map<Fox::Graphics::Managers::Vulkan::DepthTexture, std::unique_ptr<Fox::Graphics::Vulkan::DepthTexture>> depthTextures;

					std::vector<std::unique_ptr<Fox::Graphics::Vulkan::Texture>> bindlessTextureArray;
					std::vector<bool> shrinkableTextures; // Per bindless texture: see AddBindlessTexture

				};
			}
		}
	}
}
