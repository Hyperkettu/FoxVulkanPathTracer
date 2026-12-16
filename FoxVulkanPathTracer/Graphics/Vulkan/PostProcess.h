#pragma once

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// Tone maps the path tracer's linear HDR output into the swapchain image with a full-screen pass, with bloom
			// (a glow around bright light) mixed in first.
			class PostProcessor {
			public:
				explicit PostProcessor(const DeviceContext& context);
				~PostProcessor();

				PostProcessor(const PostProcessor&) = delete;
				PostProcessor& operator=(const PostProcessor&) = delete;

				// Points the pass at the HDR image it should read. Call again whenever that image is recreated.
				void SetInput(VkImageView hdrImageView, VkImageLayout layout);

				// Records the bloom (compute, when on) and the tone mapping render pass. The caller owns Begin/End/Submit of the
				// command list.
				// overlay, if given, records more drawing into the same pass on top of the image (e.g. gizmos).
				void Record(Fox::Graphics::Vulkan::CommandList& commandList, VkFramebuffer framebuffer, VkExtent2D extent,
					const std::function<void(Fox::Graphics::Vulkan::CommandList&)>& overlay = {});

				// The tone curve from the scene's light to the screen's (saved by name in scene files: ToneMapperNames)
				enum class ToneMapper {
					AgX = 0,         // Troy Sobotka's AgX, with a punchier look: steady hues, bright colours roll off to white (default)
					Aces = 1,        // ACES filmic (Stephen Hill's fit of the RRT and sRGB ODT): contrasty, saturated, film-like
					Hable = 2,       // John Hable's Uncharted 2 filmic curve: soft shoulder, gentle on highlights
					Reinhard = 3,    // Extended Reinhard on luminance (white at 6): simple, keeps hues, flatter
					PbrNeutral = 4,  // Khronos PBR Neutral: base colours stay as authored up to bright light (product shots)
					GranTurismo = 5, // Hajime Uchimura's Gran Turismo curve: a long linear middle, a smooth toe and shoulder
					Count
				};
				// Display names, in ToneMapper order
				static constexpr const char* ToneMapperNames[] = { "AgX", "ACES filmic", "Uncharted 2 (Hable)", "Reinhard",
					"Khronos PBR Neutral", "Gran Turismo (Uchimura)" };

				// The grade applied with the tone mapping (saved with the scene: MainRayTracingScene::Environment)
				struct Grade {
					ToneMapper toneMapper = ToneMapper::AgX;
					float exposure = 0.0f;   // Stops (EV): each +1 doubles the light, before the tone curve
					float brightness = 0.0f; // -1..1, added to the displayed image
					float contrast = 1.0f;   // About mid grey: 1 unchanged
					float saturation = 1.0f; // 0 grey, 1 unchanged
					float bloom = 0.0f;      // How much of the image is the glow of bright light: 0 none, 0.05 subtle, 0.3 dreamy
					// Zoom blur: the image smeared towards a centre, more the further from it (a dash, a warp, a hit).
					// How far towards the centre: 0 none, 0.1 a dash, 0.3 a warp, 1 all the way
					float zoomBlur = 0.0f;
					float zoomBlurCenterX = 0.5f; // Its centre: 0..1 of the screen from the top left
					float zoomBlurCenterY = 0.5f;
					// The edges of meshes and terrain set to wireframe (MeshComponent::wireframe, TerrainSettings::wireframe)
					glm::vec3 wireframeColor{ 1.0f, 0.55f, 0.1f };
				};
				void SetGrade(const Grade& newGrade) { grade = newGrade; }
				const Grade& GetGrade() const { return grade; }

				// What the pass shows: the image, or the normals of the surfaces seen (the G-buffer's) as colours, in world
				// space or in the camera's (right, up and forward: its axes in world space). A debugging view.
				enum class View { Image = 0, WorldNormals = 1, ViewNormals = 2 };
				void SetView(View newView, const glm::vec3& right, const glm::vec3& up, const glm::vec3& forward) {
					view = newView; viewRight = right; viewUp = up; viewForward = forward;
				}
				// The G-buffer's normals and depth (RayTracing::GBuffer::normalDepth) and its albedo (alpha: wireframe lines).
				// Call again whenever it is recreated.
				void SetNormalInput(VkImageView normalDepthView, VkImageView albedoView);

				// Exposure in stops (EV): each +1 doubles the brightness of the image.
				void SetExposure(float stops) { grade.exposure = stops; }
				float GetExposure() const { return grade.exposure; }

				// Size of the fragment shader's push constant block (see tonemapping_frag.slang)
				static constexpr uint32_t PUSH_CONSTANT_SIZE = 23 * sizeof(float);

				// Levels of the bloom: each half the size of the one before, the first half the display's
				static constexpr uint32_t BLOOM_LEVELS = 7;

			private:
				// The bloom's images for a display of this size (made again when it changes)
				void ResizeBloom(VkExtent2D extent);
				void RecordBloom(Fox::Graphics::Vulkan::CommandList& commandList);

				DeviceContext context;
				VkDevice device = VK_NULL_HANDLE;
				VkSampler sampler = VK_NULL_HANDLE;
				Grade grade;
				View view = View::Image;
				glm::vec3 viewRight{ 1.0f, 0.0f, 0.0f }, viewUp{ 0.0f, 1.0f, 0.0f }, viewForward{ 0.0f, 0.0f, -1.0f };

				std::unique_ptr<Fox::Graphics::Vulkan::DescriptorSet> descriptorSet;

				VkImageView inputView = VK_NULL_HANDLE;
				VkImageLayout inputLayout = VK_IMAGE_LAYOUT_GENERAL;

				ComputePass bloomPrefilter; // The image -> level 0
				ComputePass bloomDown;      // Level i - 1 -> level i (a set per level)
				ComputePass bloomUp;        // Level i + 1 added into level i (a set per level)
				std::vector<std::unique_ptr<StorageTexture>> bloomLevels;
				std::vector<VkExtent2D> bloomExtents;
				VkExtent2D bloomDisplay{};
			};

		}
	}
}
