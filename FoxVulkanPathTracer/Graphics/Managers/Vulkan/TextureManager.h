#pragma once

#include <unordered_map>

namespace Fox {

	namespace Graphics {

		namespace Managers {

			namespace Vulkan {

				enum class DepthTexture : int32_t {
					DEFAULT_DEPTH_STENCIL = 0,
				};

				// How large textures of files and models may be (Render > Texture Quality, a game's settings menu): a larger one
				// loses its sharpest mip levels as it loads
				enum class TextureQuality : int32_t { Low, Medium, High, VeryHigh, UltraHigh, Count };
				inline const char* TextureQualityName(TextureQuality quality) {
					static const char* names[] = { "Low", "Medium", "High", "Very High", "Ultra High" };
					return names[static_cast<int>(quality)];
				}
				// Texels across at most
				inline uint32_t TextureQualityLimit(TextureQuality quality) {
					static const uint32_t limits[] = { 512, 1024, 2048, 4096, UINT32_MAX };
					return limits[static_cast<int>(quality)];
				}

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
						limitedTextures.clear();
						fullSizes.clear();
						bakedTextures.clear();
						replaced.clear();
						environmentUBO = nullptr;
						compressor = nullptr;
						environmentSamplingTable = nullptr;
					}

					// Takes ownership and returns the index the shaders use to address the texture. shrinkable: an image
					// read from a file or a model, never written afterwards, so it may be halved to fit video memory
					// (ShrinkTexturesTo), and is compressed to BC7 unless SetCompressing is off; textures written while running
					// (terrain blend maps, canvases) keep their size and format. limited: at most SetSizeLimit across (not
					// pictures of the screen's UI: their text has to stay readable).
					uint32_t AddBindlessTexture(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture, bool shrinkable = false, bool limited = true) {
						if (bindlessTextureArray.size() >= MAX_BINDLESS_TEXTURES) {
							throw std::runtime_error("Bindless texture array is full - raise TextureManager::MAX_BINDLESS_TEXTURES.");
						}

						limited = limited && shrinkable;
						fullSizes.push_back(texture ? std::max(texture->GetExtent().width, texture->GetExtent().height) : 0);
						if (limited) texture = Limited(std::move(texture));
						bindlessTextureArray.push_back(shrinkable ? Compressed(std::move(texture)) : std::move(texture));
						shrinkableTextures.push_back(shrinkable);
						limitedTextures.push_back(limited);
						return static_cast<uint32_t>(bindlessTextureArray.size() - 1);
					}

					// Texels across that limited textures may have, from now on. LowerToLimit: those there already too (at once,
					// on the GPU; returns how many). Raised, the ones that IsShort have to be read from their files again and
					// Replaced. For LowerToLimit and Replace the device must be idle; the textures' descriptors must be written again
					// afterwards.
					void SetSizeLimit(uint32_t texels) { sizeLimit = std::max(texels, 4u); }
					uint32_t GetSizeLimit() const { return sizeLimit; }
					uint32_t LowerToLimit();
					bool IsShort(uint32_t index) const;
					void Replace(uint32_t index, std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture);
					// The textures these two made anew since the last call: views of the old ones are gone
					std::vector<uint32_t> TakeReplaced() { return std::exchange(replaced, {}); }

					// Whether images read from files and models are compressed (BC7: a quarter of the memory) as they are added
					void SetCompressing(bool on) { compressing = on; }
					// How many are, and how much memory that saves
					struct Compression {
						uint32_t textures = 0;
						uint64_t savedBytes = 0;
					};
					Compression GetCompression() const;

					// Video memory the bindless textures take, every mip level counted
					uint64_t GetBindlessTextureBytes() const;
					// What they would take at a texture quality
					// A texture its owner makes at another size at another quality, for BytesAtQuality: texels across at the best
					void SetBaked(uint32_t index, uint32_t fullSize) { bakedTextures[index] = fullSize; }
					bool IsBaked(uint32_t index) const { return bakedTextures.count(index) != 0; }
					uint64_t BytesAtQuality(TextureQuality quality) const;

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
					// The texture in BC7 when it is wanted and can be made, else as it is
					std::unique_ptr<Fox::Graphics::Vulkan::Texture> Compressed(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture);
					// The texture without its sharpest mip levels: a copy, made on the GPU (null: no memory for it)
					std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> WithoutLevels(const Fox::Graphics::Vulkan::Texture& texture, uint32_t count);
					// The texture within sizeLimit
					std::unique_ptr<Fox::Graphics::Vulkan::Texture> Limited(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture);
					uint32_t sizeLimit = UINT32_MAX;
					bool compressing = true;
					bool compressionFailed = false; // Said once
					std::unique_ptr<Fox::Graphics::Vulkan::TextureCompressor> compressor; // Made for the first texture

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
					std::vector<bool> limitedTextures;    // The same
					std::unordered_map<uint32_t, uint32_t> bakedTextures; // SetBaked
					std::vector<uint32_t> fullSizes;      // Texels across in its file
					std::vector<uint32_t> replaced;

				};
			}
		}
	}
}
