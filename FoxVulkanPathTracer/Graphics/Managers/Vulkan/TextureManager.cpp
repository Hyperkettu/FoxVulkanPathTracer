#include "FoxRenderer.h"

#include <filesystem>

// Static member definitions
std::unique_ptr<Fox::Graphics::Managers::Vulkan::TextureManager> Fox::Core::Singleton<Fox::Graphics::Managers::Vulkan::TextureManager>::instance = nullptr;
std::once_flag Fox::Core::Singleton<Fox::Graphics::Managers::Vulkan::TextureManager>::initFlag;

uint32_t Fox::Graphics::Managers::Vulkan::TextureManager::ENVIRONMENT_MAP_TEXTURE_INDEX = ~0u;
float Fox::Graphics::Managers::Vulkan::TextureManager::ENVIRONMENT_MAP_INTENSITY = 1.0f;
float Fox::Graphics::Managers::Vulkan::TextureManager::SKY_SCALE = 1.0f;
glm::vec3 Fox::Graphics::Managers::Vulkan::TextureManager::SKY_TINT{ 1.0f };

namespace Fox {

	namespace Graphics {

		namespace Managers {

			namespace Vulkan {

				bool TextureManager::Initialize(
					VkDevice device,
					VkPhysicalDevice physicalDevice,
					VkExtent2D extent,
					VkFormat depthFormat,
					VkQueue graphicsQueue,
					VkCommandPool commandPool
				) {
					this->device = device;
					this->physicalDevice = physicalDevice;
					this->depthFormat = depthFormat;

					environmentUBO = std::make_unique<Fox::Graphics::Vulkan::ConstantBuffer<Fox::Graphics::Vulkan::Environment>>(device, physicalDevice, "Environment UBO");

					Resize(extent);

					uploadQueue = graphicsQueue;
					uploadPool = commandPool;
					environmentMapPath = "Textures/environment_map.hdr";

					ENVIRONMENT_MAP_TEXTURE_INDEX = AddBindlessTexture(
						Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromFile(device, physicalDevice, commandPool, graphicsQueue, environmentMapPath, true, false));

					BuildEnvironmentSamplingTable(environmentMapPath, graphicsQueue, commandPool);

					return true;
				}

				void TextureManager::BuildEnvironmentSamplingTable(const std::string& path, VkQueue queue, VkCommandPool commandPool) {
					int width = 0, height = 0, channels = 0;
					float* pixels = stbi_loadf(Fox::Core::Project::Resolve(path).c_str(), &width, &height, &channels, STBI_rgb);
					if (!pixels) {
						throw std::runtime_error("Failed to load environment map: " + path);
					}

					// The table works on blocks of texels: full resolution is not needed to find the bright regions
					const int blockSize = std::max(1, width / 1024);
					environmentTableWidth = static_cast<uint32_t>(width / blockSize);
					environmentTableHeight = static_cast<uint32_t>(height / blockSize);
					const size_t cellCount = static_cast<size_t>(environmentTableWidth) * environmentTableHeight;

					// Importance of a cell = its luminance times the solid angle it covers. Rows near the poles
					// of the equirectangular map are stretched, hence the sin(theta) factor.
					std::vector<double> importance(cellCount, 0.0);
					double total = 0.0;

					for (uint32_t cellY = 0; cellY < environmentTableHeight; cellY++) {
						const double theta = (cellY + 0.5) / environmentTableHeight * 3.14159265358979;
						const double sinTheta = std::sin(theta);

						for (uint32_t cellX = 0; cellX < environmentTableWidth; cellX++) {
							double luminance = 0.0;

							for (int y = 0; y < blockSize; y++) {
								const float* row = pixels + (static_cast<size_t>(cellY * blockSize + y) * width + cellX * blockSize) * 3;
								for (int x = 0; x < blockSize; x++) {
									// Same clamp as the texture upload (half float range)
									const float r = std::min(row[x * 3 + 0], 65504.0f);
									const float g = std::min(row[x * 3 + 1], 65504.0f);
									const float b = std::min(row[x * 3 + 2], 65504.0f);
									luminance += 0.2126 * r + 0.7152 * g + 0.0722 * b;
								}
							}

							const double value = luminance * sinTheta;
							importance[static_cast<size_t>(cellY) * environmentTableWidth + cellX] = value;
							total += value;
						}
					}

					stbi_image_free(pixels);

					if (total <= 0.0) {
						// A black map: fall back to uniform sampling
						std::fill(importance.begin(), importance.end(), 1.0);
						total = static_cast<double>(cellCount);
					}

					// Alias table (Vose's method): sampling a cell becomes one uniform pick plus one comparison.
					std::vector<Fox::Graphics::Vulkan::EnvironmentCell> cells(cellCount);
					std::vector<double> scaled(cellCount);
					std::vector<uint32_t> small, large;
					small.reserve(cellCount);
					large.reserve(cellCount);

					for (size_t i = 0; i < cellCount; i++) {
						const double probability = importance[i] / total;
						cells[i].probability = static_cast<float>(probability);
						cells[i].alias = static_cast<uint32_t>(i);
						cells[i].threshold = 1.0f;
						cells[i].pad = 0.0f;

						scaled[i] = probability * static_cast<double>(cellCount);
						(scaled[i] < 1.0 ? small : large).push_back(static_cast<uint32_t>(i));
					}

					while (!small.empty() && !large.empty()) {
						const uint32_t less = small.back();
						const uint32_t more = large.back();
						small.pop_back();

						// The under-full cell keeps its share and hands the rest of its slot to the over-full one
						cells[less].threshold = static_cast<float>(scaled[less]);
						cells[less].alias = more;

						scaled[more] -= 1.0 - scaled[less];
						if (scaled[more] < 1.0) {
							large.pop_back();
							small.push_back(more);
						}
					}

					// Read by every light sample of every bounce: keep it in video memory
					environmentSamplingTable = Fox::Graphics::Vulkan::ShaderStorageBuffer<Fox::Graphics::Vulkan::EnvironmentCell>::CreateDeviceLocal(
						device, physicalDevice, commandPool, queue, "Environment Sampling Table", cells);
				}

				bool TextureManager::SetEnvironmentMap(const std::string& path, std::string& error) {
					if (path == environmentMapPath) {
						return true;
					}
					std::error_code missing;
					if (path.empty() || !std::filesystem::is_regular_file(std::filesystem::path(Fox::Core::Project::Resolve(path)), missing)) {
						error = "No such environment map: " + path;
						return false;
					}
					try {
						auto texture = Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromFile(device, physicalDevice, uploadPool, uploadQueue, path, true, false);
						// The table first: when it throws, the map shown stays as it was
						BuildEnvironmentSamplingTable(path, uploadQueue, uploadPool);
						bindlessTextureArray[ENVIRONMENT_MAP_TEXTURE_INDEX] = std::move(texture);
					}
					catch (const std::exception& e) {
						error = e.what();
						return false;
					}
					environmentMapPath = path;
					UpdateEnvironment();
					return true;
				}

				void TextureManager::Resize(VkExtent2D extent) {
					depthTextures[Fox::Graphics::Managers::Vulkan::DepthTexture::DEFAULT_DEPTH_STENCIL] =
						std::make_unique<Fox::Graphics::Vulkan::DepthTexture>(device, physicalDevice, VkExtent3D{ extent.width, extent.height, 1 }, depthFormat);
				}

				void TextureManager::UpdateEnvironment() {
					Fox::Graphics::Vulkan::Environment env{};
					env.environmentMapIntensity = ENVIRONMENT_MAP_INTENSITY * SKY_SCALE;
					env.tint[0] = SKY_TINT.r;
					env.tint[1] = SKY_TINT.g;
					env.tint[2] = SKY_TINT.b;
					env.environmentMapTextureIndex = ENVIRONMENT_MAP_TEXTURE_INDEX;
					env.tableWidth = environmentTableWidth;
					env.tableHeight = environmentTableHeight;

					environmentUBO->Update(env);
				}


				namespace {
					bool IsCompressed(VkFormat format) {
						return format == VK_FORMAT_BC7_UNORM_BLOCK || format == VK_FORMAT_BC7_SRGB_BLOCK;
					}

					uint64_t BytesPerTexel(VkFormat format) {
						switch (format) {
						case VK_FORMAT_R32G32B32A32_SFLOAT: return 16;
						case VK_FORMAT_R16G16B16A16_SFLOAT: return 8;
						case VK_FORMAT_R8_UNORM: return 1;
						case VK_FORMAT_R8G8_UNORM: return 2;
						default: return 4;
						}
					}

					uint64_t TextureBytes(const Fox::Graphics::Vulkan::Texture& texture) {
						const VkExtent3D extent = texture.GetExtent();
						const bool blocks = IsCompressed(texture.GetFormat());
						uint64_t bytes = 0;
						for (uint32_t level = 0; level < texture.GetMipLevels(); level++) {
							if (blocks) { // 16 bytes for 4 x 4 texels
								bytes += static_cast<uint64_t>((std::max(extent.width >> level, 1u) + 3) / 4) * ((std::max(extent.height >> level, 1u) + 3) / 4) * 16;
								continue;
							}
							bytes += static_cast<uint64_t>(std::max(extent.width >> level, 1u)) * std::max(extent.height >> level, 1u);
						}
						return blocks ? bytes : bytes * BytesPerTexel(texture.GetFormat());
					}
				}

				std::unique_ptr<Fox::Graphics::Vulkan::Texture> TextureManager::Compressed(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture) {
					using Fox::Graphics::Vulkan::TextureCompressor;
					if (!compressing || compressionFailed || !texture || !TextureCompressor::Wants(*texture)) {
						return texture;
					}
					try {
						if (!compressor) {
							if (!TextureCompressor::IsSupported(physicalDevice)) {
								throw std::runtime_error("this GPU does not take BC7");
							}
							compressor = std::make_unique<TextureCompressor>(device, physicalDevice);
						}
						if (auto compressed = compressor->Compress(*texture, uploadPool, uploadQueue)) {
							return compressed;
						}
						return texture; // It would lose too much
					}
					catch (const std::exception& e) {
						// Without a compressor none can be; short of memory, the next (smaller) one still may
						compressionFailed = compressor == nullptr;
						std::cout << "Textures: not compressed (" << e.what() << ")\n";
						return texture;
					}
				}

				TextureManager::Compression TextureManager::GetCompression() const {
					Compression result;
					for (const auto& texture : bindlessTextureArray) {
						if (texture && IsCompressed(texture->GetFormat())) {
							result.textures++;
							result.savedBytes += TextureBytes(*texture) * 3; // One byte a texel instead of four
						}
					}
					return result;
				}

				uint64_t TextureManager::GetBindlessTextureBytes() const {
					uint64_t total = 0;
					for (const auto& texture : bindlessTextureArray) {
						if (texture) total += TextureBytes(*texture);
					}
					return total;
				}

				std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> TextureManager::WithoutLevels(const Fox::Graphics::Vulkan::Texture& texture, uint32_t count) {
					using Fox::Graphics::Vulkan::ShaderResourceTexture;
					const VkExtent3D extent = texture.GetExtent();
					const uint32_t levels = texture.GetMipLevels() - count;
					const VkExtent3D size{ std::max(extent.width >> count, 1u), std::max(extent.height >> count, 1u), 1 };
					std::unique_ptr<ShaderResourceTexture> smaller;
					try {
						smaller = std::make_unique<ShaderResourceTexture>(device, physicalDevice, size, texture.GetFormat(),
							VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | (levels > 1 ? VK_IMAGE_USAGE_TRANSFER_SRC_BIT : 0u),
							VK_IMAGE_ASPECT_COLOR_BIT, levels);
					}
					catch (const std::exception&) {
						return nullptr;
					}
					smaller->width = size.width;
					smaller->height = size.height;

					// Its levels count.. become the new one's 0..
					Fox::Graphics::Vulkan::CommandList commandList(device, uploadPool);
					commandList.Begin();
					VkCommandBuffer cmd = commandList.Get();
					VkImageMemoryBarrier toCopy[2]{};
					toCopy[0] = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
					toCopy[0].srcAccessMask = VK_ACCESS_SHADER_READ_BIT;
					toCopy[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
					toCopy[0].oldLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					toCopy[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
					toCopy[0].image = texture.GetImage();
					toCopy[0].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, count, levels, 0, 1 };
					toCopy[1] = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER };
					toCopy[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					toCopy[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
					toCopy[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					toCopy[1].image = smaller->GetImage();
					toCopy[1].subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, levels, 0, 1 };
					for (auto& barrier : toCopy) barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, toCopy);
					for (uint32_t level = 0; level < levels; level++) {
						VkImageCopy region{};
						region.srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level + count, 0, 1 };
						region.dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1 };
						region.extent = { std::max(extent.width >> (level + count), 1u), std::max(extent.height >> (level + count), 1u), 1 };
						vkCmdCopyImage(cmd, texture.GetImage(), VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, smaller->GetImage(), VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
					}
					VkImageMemoryBarrier toRead = toCopy[1];
					toRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
					toRead.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
					toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
					toRead.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
					vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
					commandList.End().SubmitAndWait(uploadQueue);
					return smaller;
				}

				std::unique_ptr<Fox::Graphics::Vulkan::Texture> TextureManager::Limited(std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture) {
					if (!texture) {
						return texture;
					}
					const uint32_t across = std::max(texture->GetExtent().width, texture->GetExtent().height);
					uint32_t count = 0;
					while (count + 1 < texture->GetMipLevels() && (across >> count) > sizeLimit) count++;
					if (count == 0) {
						return texture;
					}
					auto smaller = WithoutLevels(*texture, count);
					return smaller ? std::move(smaller) : std::move(texture);
				}

				uint32_t TextureManager::LowerToLimit() {
					uint32_t count = 0;
					for (size_t i = 0; i < bindlessTextureArray.size(); i++) {
						if (!limitedTextures[i] || !bindlessTextureArray[i]) continue;
						const Fox::Graphics::Vulkan::Texture* before = bindlessTextureArray[i].get();
						bindlessTextureArray[i] = Limited(std::move(bindlessTextureArray[i]));
						if (bindlessTextureArray[i].get() != before) {
							replaced.push_back(static_cast<uint32_t>(i));
							count++;
						}
					}
					return count;
				}

				bool TextureManager::IsShort(uint32_t index) const {
					if (index >= bindlessTextureArray.size() || !limitedTextures[index] || !bindlessTextureArray[index]) {
						return false;
					}
					// As large as it would load now (halved until it is within the limit)
					uint32_t wanted = fullSizes[index];
					while (wanted > sizeLimit) wanted >>= 1;
					const VkExtent3D extent = bindlessTextureArray[index]->GetExtent();
					return std::max(extent.width, extent.height) < wanted;
				}

				void TextureManager::Replace(uint32_t index, std::unique_ptr<Fox::Graphics::Vulkan::Texture> texture) {
					if (index >= bindlessTextureArray.size() || !texture) {
						return;
					}
					fullSizes[index] = std::max(texture->GetExtent().width, texture->GetExtent().height);
					if (limitedTextures[index]) texture = Limited(std::move(texture));
					bindlessTextureArray[index] = shrinkableTextures[index] ? Compressed(std::move(texture)) : std::move(texture);
					replaced.push_back(index);
				}

				uint64_t TextureManager::BytesAtQuality(TextureQuality quality) const {
					const uint32_t limit = TextureQualityLimit(quality);
					double total = 0.0;
					for (size_t i = 0; i < bindlessTextureArray.size(); i++) {
						if (!bindlessTextureArray[i]) continue;
						double bytes = static_cast<double>(TextureBytes(*bindlessTextureArray[i]));
						const auto baked = bakedTextures.find(static_cast<uint32_t>(i));
						if (limitedTextures[i] || baked != bakedTextures.end()) {
							const VkExtent3D extent = bindlessTextureArray[i]->GetExtent();
							uint32_t wanted = limitedTextures[i] ? fullSizes[i] : std::min(baked->second, limit);
							while (wanted > limit) wanted >>= 1;
							const double scale = static_cast<double>(wanted) / std::max(std::max(extent.width, extent.height), 1u);
							bytes *= scale * scale;
						}
						total += bytes;
					}
					return static_cast<uint64_t>(total);
				}

				std::vector<uint32_t> TextureManager::ShrinkTexturesTo(uint64_t budget) {
					using Fox::Graphics::Vulkan::ShaderResourceTexture;
					std::vector<uint32_t> halved;
					uint64_t total = GetBindlessTextureBytes();
					while (total > budget) {
						// The largest that can still lose a level
						size_t pick = bindlessTextureArray.size();
						uint64_t pickBytes = 0;
						for (size_t i = 0; i < bindlessTextureArray.size(); i++) {
							const auto& texture = bindlessTextureArray[i];
							if (!texture || i >= shrinkableTextures.size() || !shrinkableTextures[i] || texture->GetMipLevels() < 2) continue;
							const VkExtent3D extent = texture->GetExtent();
							if (std::max(extent.width, extent.height) < 2 * SHRINK_MIN) continue;
							const uint64_t bytes = TextureBytes(*texture);
							if (bytes > pickBytes) { pick = i; pickBytes = bytes; }
						}
						if (pick == bindlessTextureArray.size()) break; // Nothing left to halve

						std::unique_ptr<ShaderResourceTexture> smaller = WithoutLevels(*bindlessTextureArray[pick], 1);
						if (!smaller) {
							break; // Not even room for the smaller copy
						}

						total = total - pickBytes + TextureBytes(*smaller);
						bindlessTextureArray[pick] = std::move(smaller);
						halved.push_back(static_cast<uint32_t>(pick));
					}
					return halved;
				}
			}
		}
	}
}
