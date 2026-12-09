#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Platform/MouseCursor.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace Fox {

	namespace Platform {

		namespace {
			// Scaled to width x height (RGBA): each pixel the average of the source pixels under it (weighed by their
			// alpha, so no dark fringes where the image fades out) when smaller, bilinear when larger
			std::vector<uint8_t> Resize(const uint8_t* source, int sourceWidth, int sourceHeight, int width, int height) {
				std::vector<uint8_t> out(static_cast<size_t>(width) * height * 4, 0);
				const float scaleX = static_cast<float>(sourceWidth) / width, scaleY = static_cast<float>(sourceHeight) / height;
				auto texel = [&](int x, int y) {
					x = std::clamp(x, 0, sourceWidth - 1);
					y = std::clamp(y, 0, sourceHeight - 1);
					return source + (static_cast<size_t>(y) * sourceWidth + x) * 4;
				};
				for (int y = 0; y < height; y++) {
					for (int x = 0; x < width; x++) {
						float sum[4] = {};
						if (scaleX >= 1.0f || scaleY >= 1.0f) {
							// Smaller: a box filter over the footprint
							const int x0 = static_cast<int>(x * scaleX), x1 = std::max(x0 + 1, static_cast<int>((x + 1) * scaleX));
							const int y0 = static_cast<int>(y * scaleY), y1 = std::max(y0 + 1, static_cast<int>((y + 1) * scaleY));
							for (int sy = y0; sy < y1; sy++) {
								for (int sx = x0; sx < x1; sx++) {
									const uint8_t* p = texel(sx, sy);
									const float a = p[3] / 255.0f;
									sum[0] += p[0] * a; sum[1] += p[1] * a; sum[2] += p[2] * a; sum[3] += a;
								}
							}
							const float count = static_cast<float>((x1 - x0) * (y1 - y0));
							sum[0] /= count; sum[1] /= count; sum[2] /= count; sum[3] /= count;
						}
						else {
							// Larger: bilinear
							const float fx = (x + 0.5f) * scaleX - 0.5f, fy = (y + 0.5f) * scaleY - 0.5f;
							const int ix = static_cast<int>(std::floor(fx)), iy = static_cast<int>(std::floor(fy));
							const float tx = fx - ix, ty = fy - iy;
							const float weights[4] = { (1 - tx) * (1 - ty), tx * (1 - ty), (1 - tx) * ty, tx * ty };
							const uint8_t* corners[4] = { texel(ix, iy), texel(ix + 1, iy), texel(ix, iy + 1), texel(ix + 1, iy + 1) };
							for (int c = 0; c < 4; c++) {
								const float a = corners[c][3] / 255.0f * weights[c];
								sum[0] += corners[c][0] * a; sum[1] += corners[c][1] * a; sum[2] += corners[c][2] * a; sum[3] += a;
							}
						}
						uint8_t* d = &out[(static_cast<size_t>(y) * width + x) * 4];
						if (sum[3] > 0.0f) {
							for (int c = 0; c < 3; c++) d[c] = static_cast<uint8_t>(std::clamp(sum[c] / sum[3] + 0.5f, 0.0f, 255.0f));
						}
						d[3] = static_cast<uint8_t>(std::clamp(sum[3] * 255.0f + 0.5f, 0.0f, 255.0f));
					}
				}
				return out;
			}
		}

		MouseCursor::~MouseCursor() {
			Release();
		}

		void MouseCursor::Release() {
			if (cursor) {
				if (SDL_GetCursor() == cursor) SDL_SetCursor(SDL_GetDefaultCursor());
				SDL_FreeCursor(cursor);
				cursor = nullptr;
			}
		}

		bool MouseCursor::Make(const Request& request) {
			int width = 0, height = 0, channels = 0;
			stbi_uc* pixels = stbi_load(Fox::Core::Project::Resolve(request.image).c_str(), &width, &height, &channels, 4);
			if (!pixels) {
				error = "Cannot load " + request.image + (stbi_failure_reason() ? std::string(": ") + stbi_failure_reason() : std::string());
				return false;
			}
			const float scale = static_cast<float>(std::clamp(request.size, 4, 256)) / std::max(width, height);
			const int targetWidth = std::max(1, static_cast<int>(std::lround(width * scale)));
			const int targetHeight = std::max(1, static_cast<int>(std::lround(height * scale)));
			std::vector<uint8_t> image = Resize(pixels, width, height, targetWidth, targetHeight);
			stbi_image_free(pixels);

			SDL_Surface* surface = SDL_CreateRGBSurfaceWithFormatFrom(image.data(), targetWidth, targetHeight, 32, targetWidth * 4,
				SDL_PIXELFORMAT_RGBA32);
			if (!surface) {
				error = std::string("Cannot make the cursor: ") + SDL_GetError();
				return false;
			}
			const int hotX = std::clamp(static_cast<int>(std::lround(request.hotspotX * scale)), 0, targetWidth - 1);
			const int hotY = std::clamp(static_cast<int>(std::lround(request.hotspotY * scale)), 0, targetHeight - 1);
			cursor = SDL_CreateColorCursor(surface, hotX, hotY);
			SDL_FreeSurface(surface);
			if (!cursor) {
				error = std::string("Cannot make the cursor: ") + SDL_GetError();
				return false;
			}
			error.clear();
			return true;
		}

		void MouseCursor::Update(bool activeNow, const Request& request) {
			ImGuiIO& io = ImGui::GetIO();
			if (!activeNow) {
				if (active) {
					// The editor's again: the system's arrow, and ImGui sets its own shapes from now on
					active = false;
					io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
					SDL_SetCursor(SDL_GetDefaultCursor());
					if (shown != 1) SDL_ShowCursor(SDL_ENABLE);
					shown = -1;
				}
				return;
			}
			active = true;
			io.ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;

			const std::string key = request.image.empty() ? std::string() :
				request.image + "|" + std::to_string(request.hotspotX) + "|" + std::to_string(request.hotspotY) + "|" + std::to_string(request.size);
			if (key != made) {
				// Made again only when it changes (an image that cannot be loaded is not tried again every frame)
				made = key;
				Release();
				error.clear();
				if (!key.empty() && !Make(request)) {
					std::cout << "Mouse cursor: " << error << "\n";
				}
				SDL_SetCursor(cursor ? cursor : SDL_GetDefaultCursor());
			}
			else if (SDL_GetCursor() != (cursor ? cursor : SDL_GetDefaultCursor())) {
				SDL_SetCursor(cursor ? cursor : SDL_GetDefaultCursor());
			}
			const int show = request.visible ? 1 : 0;
			if (show != shown) {
				SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE);
				shown = show;
			}
		}
	}
}
