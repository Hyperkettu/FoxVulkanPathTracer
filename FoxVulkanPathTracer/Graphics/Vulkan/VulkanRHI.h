#pragma once

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			// Vulkan backend. Each frame it path traces the scene into a G-buffer, runs the active
			// denoiser over it and tone maps the result into the swapchain.
			class VulkanRHI : public Fox::Graphics::RHI {
			public:
				VulkanRHI() = default;
				virtual ~VulkanRHI();

				bool Initialize(const Fox::Graphics::RendererConfig& config) override;
				void Destroy() override;
				void Render(float deltaTime) override;
				void Resize(uint32_t width, uint32_t height) override;

				void RegisterInput(Fox::Input::InputManager& input) override;
				bool HandleEvent(const SDL_Event& event) override;
				bool ConfirmQuit() override;
				bool EscapeQuits() const override;

			private:
				// --- Device setup ---
				bool CreateInstance();
				bool PickPhysicalDevice();
				bool FindGraphicsQueueFamily();
				bool CreateLogicalDevice();
				bool ChooseSurfaceFormat();
				bool ChooseDepthFormat();
				void LoadExtensionAPIFunctions();

				void CreateDebugCallback();
				void DestroyDebugCallback();

				// --- Resources ---
				void CreateSwapchain();
				void CreateGBuffer();
				void CreateFrameDescriptors();
				void BindGBuffer();
				void CreateRenderTargets(bool fromNothing = false); // CreateGBuffer + BindGBuffer, making room when video memory is short
				bool FitTexturesToMemory(); // Halves the largest textures past their share of video memory
				// Textures' share of the GPU's memory (FitTexturesToMemory); smaller when the render images do not fit
				static constexpr double DEFAULT_TEXTURE_SHARE = 0.45;
				double textureShare = DEFAULT_TEXTURE_SHARE;
				static constexpr int64_t GBUFFER_BYTES_PER_PIXEL = 48;
				static constexpr double MIN_TEXTURE_SHARE = 0.12;
				static constexpr int64_t MEMORY_MARGIN = 192ll << 20; // Video memory kept free (the driver's budget less in use)
				// The finest resolution that fitted in video memory at memoryFloorExtent (CreateRenderTargets)
				RayTracing::UpscalingMode memoryFloor = RayTracing::UpscalingMode::Native;
				VkExtent2D memoryFloorExtent{};
				void SelectDenoiser(size_t index);     // The user's pick: tries an unavailable one again
				void ActivateDenoiser(size_t index);   // Makes it the one whose output is shown
				size_t MakeDenoiserFrom(size_t index); // Its images: the first that can work, from this one on. The others hold none
				bool TryResizeDenoiser(size_t index);
				void SetUpscalingMode(RayTracing::UpscalingMode mode);
				void UpdateWindowTitle(float deltaTime);

				// --- Per frame ---
				void HandleCameraInput(float deltaTime);
				void UpdateCameraUniforms(FrameResource& frameResource, float deltaTime);
				glm::vec2 NextJitter() const;
				void RecordTrace(FrameResource& frameResource);                           // Path tracing + denoising
				void RecordToneMapping(FrameResource& frameResource, uint32_t imageIndex); // Into the swapchain image
				VkResult Present(uint32_t imageIndex, VkSemaphore waitSemaphore);

				// Tells the denoiser that the previous frame must not be reused (resize, lighting change...).
				void ResetHistory() { resetHistory = true; }

				// --- Editing (E key): select objects with the mouse, move / rotate / scale them with gizmos ---
				void SetEditMode(bool enabled);
				// A file dropped on the window: a font goes to Fonts/ (and to the selected text)
				void DropFile(const std::string& file);
				glm::vec2 MouseInDisplayPixels() const;
				Fox::Editor::TransformGizmo::View GizmoView() const;
				void ReadPickResult(uint32_t frameSlot);
				// Flies the editor camera to frame an entity (and everything under it), keeping its view direction
				void FocusOn(Fox::ECS::Entity entity);
				// A material dragged out of the Content Browser over the view: names what is under the mouse, and on
				// release puts the material on it
				void HandleViewportMaterialDrop();

				// --- User interface (Dear ImGui) ---
				void InitializeUserInterface();
				void BuildUserInterface();  // This frame's windows (the tree editor in edit mode)
				void ApplySceneChanges();   // Rebuilds what the editor changed (waits for the GPU)
				void RefreshTextureDescriptors();
				void WriteSceneDescriptors(FrameResource& frameResource); // Set 0: the scene's resources

			private:
				Fox::Graphics::RendererConfig config;

				VkInstance instance = VK_NULL_HANDLE;
				VkDebugUtilsMessengerEXT debugMessenger = VK_NULL_HANDLE;
				VkSurfaceKHR surface = VK_NULL_HANDLE;
				VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
				VkDevice device = VK_NULL_HANDLE;

				uint32_t graphicsQueueFamily = 0;
				VkQueue graphicsQueue = VK_NULL_HANDLE;
				VkQueue presentQueue = VK_NULL_HANDLE;

				VkSurfaceFormatKHR surfaceFormat{};
				VkSurfaceCapabilitiesKHR capabilities{};
				VkFormat depthFormat = VK_FORMAT_UNDEFINED;

				std::unique_ptr<Fox::Graphics::Vulkan::Swapchain> swapchain;

				// "Rendering finished" semaphores that gate present, one per swapchain image. They cannot live in
				// FrameResource: a semaphore handed to present is only free again once that image is re-acquired.
				std::vector<std::unique_ptr<Fox::Graphics::Vulkan::Semaphore>> renderFinishedSemaphores;

				std::vector<std::unique_ptr<Fox::Graphics::Vulkan::FrameResource>> frameResources;

				// Path tracer outputs of the current frame and the denoisers that can turn them into the final image.
				DeviceContext deviceContext;
				std::unique_ptr<RayTracing::GBuffer> gbuffer;
				std::vector<std::unique_ptr<RayTracing::Denoiser>> denoisers;
				size_t activeDenoiser = 0;
				// The one the user picked. While it cannot work (DLSS: the driver refused its feature at this size, often
				// short of video memory) another stands in, and it is tried again at the next resize or when picked again
				size_t chosenDenoiser = 0;
				std::vector<bool> denoiserUnavailable;

				// Render presets: how hard the path tracer works. Auto picks Balanced on laptop and mid-range GPUs,
				// Quality on the rest. Saved to Settings/Render.json.
				// Laptop30 and Laptop25: cheaper than Performance, capped lower, for a laptop GPU that should stay cool
				enum class RenderPreset { Auto, Quality, Balanced, Performance, Laptop30, Laptop25 };
				struct PresetSettings {
					RayTracing::UpscalingMode upscaling;
					uint32_t bounces;
					float frameCap; // Frames per second at most (0: as vsync allows)
					bool windLevelOfDetail; // Distant trees get their wind less often (see MainRayTracingScene)
				};
				void ApplyPresetSettings(const PresetSettings& settings);
				static const char* PresetName(RenderPreset preset);

				// What the game has chosen for itself (Graphics in scripts: its settings menu), in place of the preset while it
				// plays. Kept in Settings/Render.json ("game"); a game that never chose plays with the preset
				struct GameQuality {
					bool chosen = false;
					RayTracing::UpscalingMode resolution = RayTracing::UpscalingMode::Balanced;
					uint32_t bounces = 2;
					float frameLimit = 60.0f; // 0: none
					bool detailedWater = false;
					int lowered = 0; // Video memory was short: 1 textures were made smaller, 2 the resolution was lowered
				};
				GameQuality gameQuality;
				bool gameQualityActive = false;  // It plays with it now
				bool gameQualityChanged = false; // To be applied on the next frame
				bool gameQualityHeld = false;    // Something else was picked in the editor since it plays
				RayTracing::UpscalingMode editorUpscaling = RayTracing::UpscalingMode::Native; // Before it played
				bool editorUpscalingChosen = false;
				void UpdateGameQuality();
				void HoldGameQuality();          // Its place taken by what was just picked in the editor, until play stops
				void LoweredForMemory(int what); // GameQuality::lowered
				float GraphicsControl(int action, float value);
				PresetSettings BaseSettings() const; // The game's or the preset's, not made lighter
				// Bytes the render images and the denoiser take now, and what they would, made anew, at a resolution
				int64_t RenderImageBytes() const;
				int64_t RenderImageBytesAt(RayTracing::UpscalingMode mode) const;
				RenderPreset preset = RenderPreset::Auto;
				bool presetLoaded = false;
				std::string gpuName;
				uint64_t gpuMemory = 0;      // Bytes of its own memory
				int64_t videoMemoryLimit = 0; // FOX_VIDEO_MEMORY: as if it had only so much
				bool modestGpu = false;      // A laptop or mid-range GPU (Auto: Balanced)
				RenderPreset EffectivePreset() const;
				PresetSettings SettingsOf(RenderPreset preset) const;
				PresetSettings CurrentSettings() const; // The preset's, lighter while on battery

				// Render > High Quality Water: two paths for a pixel of water (its reflection and what is seen through it)
				// instead of one of them, and its ripples in every ray. Cleaner, and noticeably slower where water fills the view
				bool highQualityWater = false;
				Fox::Graphics::Managers::Vulkan::TextureQuality textureQuality = Fox::Graphics::Managers::Vulkan::TextureQuality::UltraHigh; // Render > Texture Quality, Graphics.TextureQuality
				bool textureLimitChanged = false; // To be lowered to it, on the next frame
				bool texturesShort = false;       // To be read again (when there is a world to see, or as one loads)
				// What scenes take of the video memory, measured while they play: a settings menu shows it for a scene that is not
				// loaded (Graphics.SceneMegabytes). Kept in Settings/VideoMemory.json, once a script has asked for one
				struct SceneMemory {
					float textures[static_cast<int>(Fox::Graphics::Managers::Vulkan::TextureQuality::Count)]{}; // MiB at each texture quality
					float rest = 0.0f; // MiB: geometry, acceleration structures and all else but the render images
				};
				std::map<std::string, SceneMemory> sceneMemory;
				bool sceneMemoryRead = false;
				std::string measuredScene;       // There now
				bool measuredPlaying = false;
				std::string worldSeen;           // The scene with a world this run has loaded ("*": several, whose textures stay)
				uint64_t worldBytes = 0;         // Textures loaded with it
				bool sceneMeasured = false;
				std::chrono::steady_clock::time_point measureAt{};
				void MeasureSceneMemory();
				float GetSceneMemory(const std::string& scene, int quality, int resolution, int part);
				std::chrono::steady_clock::time_point escapePressed{};
				static constexpr int64_t UNKNOWN_MEMORY = INT64_MIN;
				int64_t GetVideoMemoryLeft() const; // Of what the system gives this program; below 0: past it
				int64_t GetVideoMemoryUsed() const; // Bytes this program uses; -1: unknown
				void SetTextureQuality(Fox::Graphics::Managers::Vulkan::TextureQuality quality);
				bool compressTextures = true; // Textures of files and models in BC7: a quarter of the memory

				// Render > View: what the screen shows, the image or the surfaces' normals (PostProcessor::View). Not saved:
				// a debugging view. Scripts set their own while the game plays (Screen.View).
				int normalView = 0;

				// Lighter on battery (Render > Lighter on Battery): a laptop's GPU, unplugged, has a fraction of its power and
				// memory speed, so the preset is turned down for as long as it is
				static constexpr uint32_t BATTERY_LINES = 720; // The image's height at most; the window shows it stretched
				bool lighterOnBattery = true;
				bool batteryMode = false;
				std::chrono::steady_clock::time_point batteryChecked{};
				bool WantsBatteryMode() const;
				void UpdateBatteryMode(bool force = false);
				// Lighter when hot (Render > Lighter When Hot): a laptop GPU near full load heats up and slows down, and at its
				// temperature limit the driver drops its memory clock for seconds at a time (an RTX 3070 Laptop: frames of
				// 200 ms). Under a frame cap, the preset is turned down a step at a time while a frame takes the GPU most of
				// the time it has, and back up when there is plenty to spare: the GPU keeps resting between frames
				static constexpr int HOT_LEVELS = 3; // One bounce less; a lower frame cap; a lower resolution
				bool lighterWhenHot = true;
				int hotLevel = 0;
				float gpuLoad = 0.0f;        // Smoothed: the GPU's time for a frame, of what the frame cap gives it
				float hotTime = 0.0f;        // Seconds it has been too high...
				float stallTime = 0.0f;      // Seconds of frames suddenly over the whole frame's time
				float coolTime = 0.0f;       // ...or low enough
				float coolWait = 30.0f;      // How long it has to be, longer each time going back up did not last
				bool wentBack = false;       // The last step was back up
				static constexpr float HOT_PAUSE = 4.0f;
				float hotPause = 0.0f;       // Seconds not looked at, after another quality or scene
				void UpdateHotMode(float deltaTime);
				void SetHotLevel(int level);
				VkExtent2D ImageExtent() const; // The upscaled image's size: the window's, or smaller on battery
				void LoadRenderSettings();
				void SaveRenderSettings() const;
				// Picks a preset: its resolution (unless the user picked one since: U), bounces and frame cap
				void SetRenderPreset(RenderPreset newPreset);
				uint32_t maxBounces = 4;
				float frameCap = 0.0f;
				std::chrono::steady_clock::time_point lastFrameStart{};
				void WaitForFrameCap();

				// The path tracing pipeline (Settings/Render.json "pipeline"). Real-time path tracing traces every ray,
				// the camera's too. The hybrid path tracer rasterizes the first hits, Nanite style (cluster culling, a
				// visibility buffer: HybridRasterPass), and traces the rest: lights, shadows, bounces; its bounces look in
				// the previous frame's image first (screen traces, Lumen style) and trace only where that finds nothing.
				enum class RenderPipeline { RealTime, Hybrid };
				static const char* PipelineName(RenderPipeline pipeline);
				RenderPipeline renderPipeline = RenderPipeline::RealTime;
				bool screenTraces = true;
				bool occlusionCulling = true;
				bool rasterLod = true; // Trees: the raster's own (coarser) cut through their clusters, for its pixels
				bool softwareRaster = true; // Clusters small on screen: rasterized in a compute shader (Nanite style)
				void SetRenderPipeline(RenderPipeline pipeline);
				std::unique_ptr<RayTracing::HybridRasterPass> hybrid;
				uint32_t hybridVersion = 0; // The scene's raster version its clusters were made for
				void EnsureHybrid();
				void WriteHybridDescriptors(VkDescriptorSet set);
				bool denoisersSized = false; // The denoisers have their images (their output can be bound)

				// Render resolution relative to the display (the G-buffer has the render resolution)
				RayTracing::UpscalingMode upscalingMode = RayTracing::UpscalingMode::Native;
				bool upscalingModeChosenByUser = false; // Until then it follows the display size
				RayTracing::DenoiserFrameInfo denoiserFrame;

				// Extensions requested by the denoisers; kept alive because Vulkan is handed pointers into them
				std::vector<std::string> optionalInstanceExtensions;
				std::vector<std::string> optionalDeviceExtensions;
				bool shaderExecutionReordering = false; // VK_NV_ray_tracing_invocation_reorder enabled
				bool opacityMicromaps = false;          // VK_EXT_opacity_micromap enabled
				bool clusterLod = false;                // VK_NV_cluster_acceleration_structure enabled
				float shaderTime = 0.0f;                // Seconds, for animated surfaces (water)
				bool vsync = true; // V key
				std::unique_ptr<Fox::Graphics::Vulkan::PostProcessor> postProcessor;

				std::unique_ptr<Fox::Scene::RayTracing::MainRayTracingScene> raytracingScene;

				// --- Frame state ---
				uint32_t currentFrame = 0;      // Index into frameResources
				uint32_t frameCounter = 0;      // Monotonic, seeds the per-frame RNG
				bool resetHistory = true;       // The next frame must not reuse temporal history

				struct CameraState {
					glm::vec3 position{ 0.0f };
					glm::vec3 forward{ 0.0f };
					glm::vec3 right{ 0.0f };
					glm::vec3 up{ 0.0f };
				};
				CameraState previousCamera; // For motion vectors

				uint32_t samplesPerPixel = 1; // Paths traced per pixel and frame (DLSS Ray Reconstruction is designed for 1)

				// Frame rate shown in the window title
				float titleTimer = 0.0f;
				uint32_t titleFrames = 0;
				float consoleTimer = 0.0f;

				// GPU time per pass, shown in the window title
				std::unique_ptr<GpuProfiler> profiler;

				// --- Input ---
				float mouseSensitivity = 0.13f;
				Fox::Input::InputManager* inputManager = nullptr;
				Fox::Core::Connection mouseInputBind;
				Fox::Core::Connection keyInputBind;
				Fox::Core::Connection mouseButtonPressBind;
				Fox::Core::Connection mouseButtonReleaseBind;

				// --- Editing ---
				bool userInterface = false;      // ImGui is initialized
				// Bindless textures as ImGui draws them (the game's UI), registered once each
				std::map<int, VkDescriptorSet> imguiTextures;
				ImTextureID ImGuiTexture(int index);
				float uiScale = 0.0f;            // Sizes scale with the window height
				Fox::Editor::TreeEditor treeEditor;
				Fox::Editor::SceneEditor sceneEditor;
				Fox::Editor::SceneGraphEditor sceneGraphEditor;
				Fox::Editor::EditorShell shell;          // Menu bar, Find, window layout, status bar
				Fox::Editor::ContentBrowser contentBrowser;
				Fox::Editor::MeshPainter meshPainter;
				bool painterWasActive = false, terrainBrushWasActive = false; // Only one brush at a time
				Fox::ECS::Entity lastSelection;          // Selecting something new opens the Inspector
				bool showAgentPaths = true;               // Physics > Show Agent Paths: agents' ways in the view
				void DrawAgentPaths();
				void DrawFollowerPaths();     // The selected path follower's spline
				void DrawBehaviorOverlay();   // NPCs' current actions, the selected one's patrol routes
				void DrawVolumeBounds();
				// The CPU's milliseconds in a section of the frame, averaged ("": its work, without the waits; "frame": all of it)
				float CpuTime(const std::string& section) const;
				void DrawFrameTimes(); // Environment > Culling grid > Show frame times: GPU, CPU and culling over the view
				void DrawCullingGrid(); // Environment > Culling grid > Show cells: the cells over the ground, those in use filled
				std::vector<std::function<void()>> deferredCommands; // Menu commands run between frames

				// The editor (VulkanRHIEditor.cpp)
				void BuildEditor();
				void BuildMenus(const Fox::Scene::RayTracing::MainRayTracingScene::CameraPose& pose, const glm::vec3& spawn);
				void DrawControls();
				void Defer(std::function<void()> command);
				void RunDeferredCommands();
				// What a key does when released (the same as its menu command)
				void RunKeyCommand(SDL_Scancode key);

				// Play mode (F5): the editor's camera while the game plays, and whether it looks through the
				// game's camera (F8 lets go of it: a free camera)
				void TogglePlay();
				void FollowGameCamera();
				bool LooksThroughGameCamera() const;
				void DrawPlayToolbar();
				void DrawCameraFrustum();
				struct EditorView { glm::vec3 position{ 0.0f }, forward{ 0.0f, 0.0f, -1.0f }; float fov = 1.0f; };
				EditorView editorView;
				bool cameraEjected = false;
				glm::vec2 scriptMouseDelta{ 0.0f }; // Mouse movement since the last frame, for scripts
				void UpdateScriptInput();
				// The Input Actions window, and the binding it is listening for a key for
				void DrawInputActions();
				// The GPU Profiler window: frame times, passes, what the acceleration structures hold, memory
				void DrawProfiler();
				std::vector<float> cpuHistory = std::vector<float>(240, 0.0f);
				size_t cpuHistoryNext = 0;
				bool memoryBudget = false; // VK_EXT_memory_budget enabled: video memory use and budget
				std::vector<std::string> prefabFiles; // Create > Prefab, listed again every few seconds
				float prefabListAge = 1e9f;
				struct InputCapture { int action = -1; int axis = -1; bool negative = false; };
				InputCapture inputCapture;
				bool CapturingInput() const { return inputCapture.action >= 0 || inputCapture.axis >= 0; }
				Fox::Editor::CameraEditor cameraEditor;
				Fox::Editor::CutsceneEditor cutsceneEditor;
				Fox::Editor::MaterialEditor materialEditor;
				Fox::Editor::ParticleEditor particleEditor;
				Fox::Editor::TerrainEditor terrainEditor;
				Fox::Editor::PathEditor pathEditor;
				bool pathToolWasActive = false;

				// The MCP server for AI agents (Editor/McpServer.h; its tools and window in VulkanRHIMcp.cpp)
				Fox::Editor::McpServer mcp;
				Fox::Editor::McpServer::Settings mcpSettings;
				std::string mcpError;
				bool mcpInitialized = false;
				size_t mcpActivitySeen = 0;
				// A tool's reply waiting for frames, seconds, or the scene to be rebuilt (done gets the rebuild's error)
				struct McpWait {
					int frames = 0;
					double seconds = 0.0;
					bool untilBuilt = false;
					std::function<bool()> until; // Also until this says so (e.g. a game published)
					std::function<void(const std::string&)> done;
				};
				std::vector<McpWait> mcpWaits;
				// Menu commands to run (or list) once this frame's menus are built
				struct McpCommand {
					std::string path;
					bool list = false;
					std::string filter;
					Fox::Editor::McpServer::Reply reply;
				};
				std::vector<McpCommand> mcpCommands;
				// Keys held for the game's scripts: scancode -> seconds left
				std::map<int, float> mcpKeys;
				// Screenshots: the swapchain image copied into screenshotBuffer as the frame is drawn
				struct McpShot {
					Fox::Editor::McpServer::Reply reply;
					int maxWidth = 1280;
					bool editorWindows = false;
					int framesLeft = 0;
				};
				std::vector<McpShot> mcpShots;
				bool screenshotSupported = false;   // The swapchain's images can be copied from
				bool screenshotThisFrame = false;
				bool screenshotHidesEditor = false; // This frame is drawn without the editor's windows and gizmos
				bool screenshotRecorded = false;
				VkExtent2D screenshotExtent{};
				std::unique_ptr<Buffer> screenshotBuffer;
				VkDeviceSize screenshotBufferSize = 0;
				void RegisterMcpTools();
				void UpdateMcp(float deltaTime);  // Every frame, before the UI: runs tool calls, holds keys, ends waits
				void RunMcpCommands();            // In BuildEditor, after the menus are built
				void RecordScreenshotCopy(VkCommandBuffer cmd, uint32_t imageIndex);
				void FinishScreenshots();         // After the frame is submitted
				void DrawMcpWindow(bool* open);
				uint32_t textureVersion = 0;     // Of the scene's texture library, when the descriptors were written
				std::string failedEnvironmentMap; // The environment map that would not load (not tried again until another is set)
				bool editMode = false;
				bool quitConfirmed = false; // Quitting without asking about unsaved changes (again)
				bool gameStarted = false;   // A published game: play started (on its first frame)
				bool publishOpen = false;   // File > Publish Game
				Fox::Editor::GamePublisher publisher;
				Fox::Editor::ProjectWindow projectWindow; // File > New / Open Project
				// The TRELLIS.2 plugin (Window > Plugins turns it on)
				Fox::Editor::TrellisGenerator trellis;
				Fox::Editor::TrellisWindow trellisWindow;
				// The Qwen3-TTS plugin
				Fox::Editor::SpeechGenerator speech;
				Fox::Editor::SpeechWindow speechWindow;
				void AddGeneratedModel(const std::string& file, const glm::vec3& spawn); // On the ground at spawn
				// What the publisher needs of the editor: the scene, the view, the render presets and pipeline
				Fox::Editor::GamePublisher::Context PublishContext();
				bool uiPointer = false; // Outside edit mode with UI buttons on the screen: a free pointer (right mouse looks)
				// The game's own mouse cursor (environment.cursor, or a script's): outside edit mode, or previewed over the
				// scene in edit mode (MouseCursor::preview)
				Fox::Platform::MouseCursor mouseCursor;
				void UpdateMouseCursor();
				Fox::Editor::TransformGizmo gizmo;
				std::unique_ptr<OverlayRenderer> overlay;
				std::unique_ptr<OutlineRenderer> outlines; // Glowing borders around objects (MeshComponent::outlineStrength)
				std::vector<OverlayRenderer::Vertex> overlayVertices;

				// Object picking: the path tracer reports the object seen at a pixel into pickBuffer (one entry per
				// frame in flight), read back once that frame has finished
				std::unique_ptr<Buffer> pickBuffer;
				bool pickRequested = false;
				bool undoKeyUsed = false;                // Ctrl+Z went down: letting Z go is not the Move tool's key
				bool clothCutting = false;               // Alt + Shift + drag: cutting cloth under the mouse
				glm::vec2 pickMouse{ 0.0f };            // Display pixels
				std::vector<bool> pickPending;          // Per frame in flight
				// What a pick is for: selecting, naming what a dragged material is over, or dropping it there
				enum class PickPurpose { Select, MaterialHover, MaterialDrop };
				PickPurpose pickPurpose = PickPurpose::Select;   // Of the pick requested
				std::vector<PickPurpose> pickPurposes;           // Per frame in flight
				std::string dropMaterial;                        // The file of the dragged (or dropped) material
				Fox::ECS::Entity materialHover;                  // What it would go on
				// The camera flying to an entity (FocusOn)
				struct Focus {
					bool active = false;
					float time = 0.0f;
					glm::vec3 fromPosition{ 0.0f }, toPosition{ 0.0f };
					glm::vec3 fromTarget{ 0.0f }, toTarget{ 0.0f };
				} focus;
				bool sceneChanged = false;              // An object moved this frame (restarts accumulation)
			};

		}
	}
}
