#include "FoxRenderer.h"

#include <filesystem>

namespace Fox {

	namespace Scene {

		float GrayImage::At(int x, int y) const {
			x = ((x % width) + width) % width;
			y = ((y % height) + height) % height;
			return values[static_cast<size_t>(y) * width + x];
		}

		float GrayImage::Sample(float u, float v) const {
			if (width == 0 || height == 0) {
				return 0.0f;
			}
			const float x = u * static_cast<float>(width) - 0.5f;
			const float y = v * static_cast<float>(height) - 0.5f;
			const int x0 = static_cast<int>(std::floor(x));
			const int y0 = static_cast<int>(std::floor(y));
			const float fx = x - static_cast<float>(x0);
			const float fy = y - static_cast<float>(y0);
			const float top = glm::mix(At(x0, y0), At(x0 + 1, y0), fx);
			const float bottom = glm::mix(At(x0, y0 + 1), At(x0 + 1, y0 + 1), fx);
			return glm::mix(top, bottom, fy);
		}

		GrayImage GrayImage::Downsampled(int factor) const {
			factor = std::max(factor, 1);
			GrayImage result;
			result.width = std::max(width / factor, 1);
			result.height = std::max(height / factor, 1);
			result.values.assign(static_cast<size_t>(result.width) * result.height, 0.0f);
			std::vector<int> counts(result.values.size(), 0);
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < width; x++) {
					const size_t target = static_cast<size_t>(std::min(y / factor, result.height - 1)) * result.width + std::min(x / factor, result.width - 1);
					result.values[target] += values[static_cast<size_t>(y) * width + x];
					counts[target]++;
				}
			}
			for (size_t i = 0; i < result.values.size(); i++) {
				result.values[i] /= static_cast<float>(std::max(counts[i], 1));
			}
			return result;
		}

		GrayImage LoadGray(const std::string& path) {
			int width = 0, height = 0, channels = 0;
			stbi_us* data = stbi_load_16(Fox::Core::Project::Resolve(path).c_str(), &width, &height, &channels, 1);
			if (!data) {
				throw std::runtime_error("Failed to load " + path);
			}

			GrayImage image;
			image.width = width;
			image.height = height;
			image.values.resize(static_cast<size_t>(width) * height);
			for (size_t i = 0; i < image.values.size(); i++) {
				image.values[i] = static_cast<float>(data[i]) / 65535.0f;
			}
			stbi_image_free(data);
			return image;
		}

		int TextureLibrary::Texture(const std::string& file, bool srgb, bool screen) {
			if (file.empty()) {
				return -1;
			}
			const std::string key = file + (screen ? "|screen" : "") + (srgb ? "|srgb" : "|linear");
			if (auto it = textures.find(key); it != textures.end()) {
				return it->second;
			}

			std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> texture;
			if (auto it = decoded.find(file); it != decoded.end()) {
				const RgbaImage& image = it->second;
				texture = Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool, queue, image.pixels.data(),
					static_cast<uint32_t>(image.width), static_cast<uint32_t>(image.height), srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4);
			}
			else {
				texture = Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromFile(device, physicalDevice, commandPool, queue, file, srgb);
			}
			const int index = static_cast<int>(Fox::Graphics::Managers::Vulkan::TextureManager::Get().AddBindlessTexture(std::move(texture), true, !screen));
			textures[key] = index;
			version++;
			return index;
		}

		void TextureLibrary::Prefetch(const std::vector<std::string>& colour, const std::vector<std::string>& grey) {
			// What is still to be read: each file once
			std::vector<std::string> colourFiles, greyFiles;
			for (const std::string& file : colour) {
				const bool loaded = textures.count(file + "|srgb") || textures.count(file + "|linear");
				if (!file.empty() && !loaded && !decoded.count(file) && !stbi_is_hdr(Fox::Core::Project::Resolve(file).c_str())
					&& std::find(colourFiles.begin(), colourFiles.end(), file) == colourFiles.end()) {
					colourFiles.push_back(file);
				}
			}
			for (const std::string& file : grey) {
				if (!file.empty() && !grays.count(file) && std::find(greyFiles.begin(), greyFiles.end(), file) == greyFiles.end()) {
					greyFiles.push_back(file);
				}
			}

			std::vector<RgbaImage> colourImages(colourFiles.size());
			std::vector<GrayImage> greyImages(greyFiles.size());
			std::vector<char> read(colourFiles.size() + greyFiles.size(), 0);
			Fox::Core::ParallelFor(read.size(), [&](size_t i) {
				if (i < colourFiles.size()) {
					RgbaImage& image = colourImages[i];
					int channels = 0;
					stbi_uc* data = stbi_load(Fox::Core::Project::Resolve(colourFiles[i]).c_str(), &image.width, &image.height, &channels, 4);
					if (data) {
						image.pixels.assign(data, data + static_cast<size_t>(image.width) * image.height * 4);
						stbi_image_free(data);
						read[i] = 1;
					}
				}
				else {
					const size_t g = i - colourFiles.size();
					try {
						greyImages[g] = LoadGray(greyFiles[g]);
						read[i] = 1;
					}
					catch (const std::exception&) {
					}
				}
			});
			for (size_t i = 0; i < colourFiles.size(); i++) {
				if (read[i]) {
					decoded[colourFiles[i]] = std::move(colourImages[i]);
				}
			}
			for (size_t g = 0; g < greyFiles.size(); g++) {
				if (read[colourFiles.size() + g]) {
					grays[greyFiles[g]] = std::move(greyImages[g]);
				}
			}
		}

		int TextureLibrary::CreateTexture(const std::vector<uint8_t>& rgba, int width, int height, bool srgb) {
			auto texture = Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool, queue,
				rgba.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4);
			const int index = static_cast<int>(Fox::Graphics::Managers::Vulkan::TextureManager::Get().AddBindlessTexture(std::move(texture)));
			version++;
			return index;
		}

		const RgbaImage& TextureLibrary::MaskedPixels(const std::string& fill, const std::string& mask) {
			const std::string key = fill + "|" + mask;
			if (auto it = maskedPixels.find(key); it != maskedPixels.end()) {
				return it->second;
			}
			RgbaImage image;
			if (mask.empty()) {
				int channels = 0;
				stbi_uc* data = fill.empty() ? nullptr : stbi_load(Fox::Core::Project::Resolve(fill).c_str(), &image.width, &image.height, &channels, 4);
				if (!data) {
					throw std::runtime_error("Cannot read " + fill);
				}
				image.pixels.assign(data, data + static_cast<size_t>(image.width) * image.height * 4);
				stbi_image_free(data);
			}
			else {
				ComposeMasked(fill, mask, image);
			}
			return maskedPixels.emplace(key, std::move(image)).first->second;
		}

		int TextureLibrary::MaskedTexture(const std::string& fill, const std::string& mask, bool srgb) {
			if (mask.empty()) {
				return Texture(fill, srgb, !srgb); // (Not for the path tracer: for the screen)
			}
			const std::string key = fill + "|" + mask + (srgb ? "|srgb" : "|linear");
			if (auto it = masked.find(key); it != masked.end()) {
				return it->second;
			}
			RgbaImage composed;
			ComposeMasked(fill, mask, composed);
			const int index = CreateTexture(composed.pixels, composed.width, composed.height, srgb);
			masked[key] = index;
			return index;
		}

		void TextureLibrary::ComposeMasked(const std::string& fill, const std::string& mask, RgbaImage& image) {
			int fillWidth = 1, fillHeight = 1, maskWidth = 0, maskHeight = 0, channels = 0;
			std::vector<uint8_t> pixels(4, 255);
			if (!fill.empty()) {
				stbi_uc* data = stbi_load(Fox::Core::Project::Resolve(fill).c_str(), &fillWidth, &fillHeight, &channels, 4);
				if (!data) {
					throw std::runtime_error("Cannot read " + fill);
				}
				pixels.assign(data, data + static_cast<size_t>(fillWidth) * fillHeight * 4);
				stbi_image_free(data);
			}
			int maskChannels = 0;
			stbi_uc* alpha = stbi_load(Fox::Core::Project::Resolve(mask).c_str(), &maskWidth, &maskHeight, &maskChannels, 4);
			if (!alpha) {
				throw std::runtime_error("Cannot read " + mask);
			}
			// At the larger of the two resolutions, the fill resampled (nearest) to it
			const int width = std::max(fillWidth, maskWidth), height = std::max(fillHeight, maskHeight);
			std::vector<uint8_t> out(static_cast<size_t>(width) * height * 4);
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < width; x++) {
					const int fx = x * fillWidth / width, fy = y * fillHeight / height;
					const int mx = x * maskWidth / width, my = y * maskHeight / height;
					const uint8_t* f = &pixels[(static_cast<size_t>(fy) * fillWidth + fx) * 4];
					const uint8_t* m = &alpha[(static_cast<size_t>(my) * maskWidth + mx) * 4];
					uint8_t* o = &out[(static_cast<size_t>(y) * width + x) * 4];
					o[0] = f[0]; o[1] = f[1]; o[2] = f[2];
					// The mask's alpha, or its brightness when it has none (a grey image)
					const int cut = (maskChannels == 2 || maskChannels == 4) ? m[3] : (m[0] * 54 + m[1] * 183 + m[2] * 19) / 256;
					o[3] = static_cast<uint8_t>(f[3] * cut / 255);
				}
			}
			stbi_image_free(alpha);
			image.width = width;
			image.height = height;
			image.pixels = std::move(out);
		}

		const GrayImage& TextureLibrary::Gray(const std::string& file) {
			if (auto it = grays.find(file); it != grays.end()) {
				return it->second;
			}
			return grays.emplace(file, LoadGray(file)).first->second;
		}

		int TextureLibrary::PackedOcclusionRoughnessMetallic(const std::string& occlusion, const std::string& roughness, const std::string& metallic) {
			const std::string key = occlusion + "|" + roughness + "|" + metallic;
			if (auto it = packed.find(key); it != packed.end()) {
				return it->second;
			}
			const int index = static_cast<int>(Fox::Graphics::Managers::Vulkan::TextureManager::Get().AddBindlessTexture(Pack(occlusion, roughness, metallic), true));
			packed[key] = index;
			version++;
			return index;
		}

		std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> TextureLibrary::Pack(const std::string& occlusion, const std::string& roughness, const std::string& metallic) {
			const GrayImage* channels[3] = {
				occlusion.empty() ? nullptr : &Gray(occlusion),
				roughness.empty() ? nullptr : &Gray(roughness),
				metallic.empty() ? nullptr : &Gray(metallic),
			};
			const float defaults[3] = { 1.0f, 1.0f, 0.0f };

			// The size of the first file given; the others are sampled to it
			int width = 1, height = 1;
			for (const GrayImage* channel : channels) {
				if (channel) {
					width = channel->width;
					height = channel->height;
					break;
				}
			}

			std::vector<uint8_t> pixels(static_cast<size_t>(width) * height * 4, 255);
			for (int y = 0; y < height; y++) {
				for (int x = 0; x < width; x++) {
					const size_t i = (static_cast<size_t>(y) * width + x) * 4;
					for (int c = 0; c < 3; c++) {
						float value = defaults[c];
						if (const GrayImage* channel = channels[c]) {
							value = channel->width == width && channel->height == height
								? channel->values[static_cast<size_t>(y) * width + x]
								: channel->Sample((x + 0.5f) / width, (y + 0.5f) / height);
						}
						pixels[i + c] = static_cast<uint8_t>(std::lround(glm::clamp(value, 0.0f, 1.0f) * 255.0f));
					}
				}
			}

			return Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool, queue,
				pixels.data(), static_cast<uint32_t>(width), static_cast<uint32_t>(height), VK_FORMAT_R8G8B8A8_UNORM, 4);
		}

		void TextureLibrary::ReplaceTexture(int index, const std::vector<uint8_t>& rgba, int width, int height, bool srgb) {
			Fox::Graphics::Managers::Vulkan::TextureManager::Get().Replace(static_cast<uint32_t>(index),
				Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool, queue, rgba.data(),
					static_cast<uint32_t>(width), static_cast<uint32_t>(height), srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4));
			version++;
		}

		int TextureLibrary::ReloadShortTextures() {
			auto& manager = Fox::Graphics::Managers::Vulkan::TextureManager::Get();
			int count = 0;
			auto put = [&](int index, std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> texture) {
				manager.Replace(static_cast<uint32_t>(index), std::move(texture));
				count++;
			};

			// Files, decoded on all cores: some at a time, a large one takes 256 MB
			struct File {
				std::string file;
				bool srgb;
				int index;
			};
			std::vector<File> files;
			for (const auto& [key, index] : textures) {
				if (index >= 0 && manager.IsShort(static_cast<uint32_t>(index))) {
					const size_t bar = key.rfind('|');
					files.push_back({ key.substr(0, bar), key.substr(bar) == "|srgb", index });
				}
			}
			constexpr size_t AT_ONCE = 8;
			for (size_t first = 0; first < files.size(); first += AT_ONCE) {
				RgbaImage images[AT_ONCE];
				const size_t n = std::min(AT_ONCE, files.size() - first);
				Fox::Core::ParallelFor(n, [&](size_t i) {
					int channels = 0;
					if (stbi_uc* data = stbi_load(Fox::Core::Project::Resolve(files[first + i].file).c_str(), &images[i].width, &images[i].height, &channels, 4)) {
						images[i].pixels.assign(data, data + static_cast<size_t>(images[i].width) * images[i].height * 4);
						stbi_image_free(data);
					}
				});
				for (size_t i = 0; i < n; i++) {
					const File& file = files[first + i];
					if (!images[i].pixels.empty()) { // (Gone since: it stays as it is)
						put(file.index, Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool, queue, images[i].pixels.data(),
							static_cast<uint32_t>(images[i].width), static_cast<uint32_t>(images[i].height), file.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, 4));
					}
				}
			}

			for (const auto& [key, index] : packed) {
				if (index >= 0 && manager.IsShort(static_cast<uint32_t>(index))) {
					const size_t a = key.find('|'), b = key.find('|', a + 1);
					try {
						put(index, Pack(key.substr(0, a), key.substr(a + 1, b - a - 1), key.substr(b + 1)));
					}
					catch (const std::exception&) { // A file gone since: it stays as it is
					}
				}
			}
			if (count > 0) {
				version++;
			}
			return count;
		}

		const Fox::Graphics::Vulkan::RayTracing::AlphaMask* TextureLibrary::Alpha(const std::string& file) {
			if (file.empty()) {
				return nullptr;
			}
			if (auto it = alphas.find(file); it != alphas.end()) {
				return it->second.get();
			}

			auto mask = std::make_unique<Fox::Graphics::Vulkan::RayTracing::AlphaMask>();
			if (auto it = decoded.find(file); it != decoded.end()) {
				const RgbaImage& image = it->second;
				mask->width = static_cast<uint32_t>(image.width);
				mask->height = static_cast<uint32_t>(image.height);
				mask->alpha.resize(static_cast<size_t>(image.width) * image.height);
				for (size_t i = 0; i < mask->alpha.size(); i++) {
					mask->alpha[i] = image.pixels[i * 4 + 3];
				}
				return (alphas[file] = std::move(mask)).get();
			}

			int width = 0, height = 0, channels = 0;
			stbi_uc* rgba = stbi_load(Fox::Core::Project::Resolve(file).c_str(), &width, &height, &channels, 4);
			if (!rgba) {
				throw std::runtime_error("Failed to load " + file);
			}
			mask->width = static_cast<uint32_t>(width);
			mask->height = static_cast<uint32_t>(height);
			mask->alpha.resize(static_cast<size_t>(width) * height);
			for (size_t i = 0; i < mask->alpha.size(); i++) {
				mask->alpha[i] = rgba[i * 4 + 3];
			}
			stbi_image_free(rgba);
			return (alphas[file] = std::move(mask)).get();
		}

		std::shared_ptr<const GrayImage> TextureLibrary::Height(const std::string& file, int factor, bool invert, const std::string& mask, float midlevel) {
			if (file.empty()) {
				return nullptr;
			}
			const std::string key = file + "|" + std::to_string(factor) + "|" + (invert ? "1" : "0") + "|" + mask + "|" + std::to_string(midlevel);
			if (auto it = heights.find(key); it != heights.end()) {
				return it->second;
			}

			GrayImage image = Gray(file);
			const Fox::Graphics::Vulkan::RayTracing::AlphaMask* alpha = Alpha(mask);
			for (int y = 0; y < image.height; y++) {
				for (int x = 0; x < image.width; x++) {
					float& value = image.values[static_cast<size_t>(y) * image.width + x];
					if (invert) {
						value = 1.0f - value;
					}
					if (alpha && alpha->Sample((x + 0.5f) / image.width, (y + 0.5f) / image.height) < 0.5f) {
						value = midlevel;
					}
				}
			}

			auto result = std::make_shared<const GrayImage>(image.Downsampled(factor));
			heights[key] = result;
			return result;
		}

		std::vector<std::string> TextureLibrary::ListImages(const std::string& folder) {
			std::vector<std::string> files;
			for (const std::string& file : Fox::Core::Project::ListFiles(folder, true)) { // The project's and the engine's
				std::string extension = std::filesystem::path(file).extension().string();
				std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				if (extension == ".png" || extension == ".jpg" || extension == ".jpeg" || extension == ".tga" || extension == ".bmp") {
					files.push_back(file);
				}
			}
			std::sort(files.begin(), files.end());
			return files;
		}
	}
}
