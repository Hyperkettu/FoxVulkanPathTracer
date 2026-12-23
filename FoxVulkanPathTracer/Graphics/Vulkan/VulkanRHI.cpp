#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Editor/EditorTheme.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"
#include "FoxVulkanPathTracer/Core/Version.h"

#include <fstream>
#include <thread>
#pragma comment(lib, "winmm.lib")

// The system timer's resolution (winmm), declared here: windows.h would bring its macros (min, max, MemoryBarrier)
extern "C" __declspec(dllimport) unsigned int __stdcall timeBeginPeriod(unsigned int period);

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace Managers = Fox::Graphics::Managers::Vulkan;

			namespace {

				// Everything the renderer cannot run without. Devices missing any of these are skipped.
				const std::vector<const char*> REQUIRED_DEVICE_EXTENSIONS = {
					VK_KHR_SWAPCHAIN_EXTENSION_NAME,
					VK_EXT_MESH_SHADER_EXTENSION_NAME,

					// Ray tracing
					VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
					VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
					VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
					VK_KHR_RAY_QUERY_EXTENSION_NAME, // Inline shadow rays in raygen.slang
				};

				// Van der Corput radical inverse, the building block of the Halton sequence
				float RadicalInverse(uint32_t index, uint32_t base) {
					float result = 0.0f;
					float fraction = 1.0f / static_cast<float>(base);
					while (index > 0) {
						result += static_cast<float>(index % base) * fraction;
						index /= base;
						fraction /= static_cast<float>(base);
					}
					return result;
				}

				// Adds the optional extensions that exist (and are not listed yet) to enabled.
				// The strings in optional must outlive the use of enabled.
				void AppendSupportedExtensions(std::vector<const char*>& enabled, const std::vector<std::string>& optional, const std::vector<VkExtensionProperties>& available) {
					for (const std::string& name : optional) {
						const bool isAvailable = std::any_of(available.begin(), available.end(),
							[&name](const VkExtensionProperties& extension) { return name == extension.extensionName; });

						const bool isEnabled = std::any_of(enabled.begin(), enabled.end(),
							[&name](const char* extension) { return name == extension; });

						if (isAvailable && !isEnabled) {
							enabled.push_back(name.c_str());
						}
					}
				}

				bool SupportsExtensions(VkPhysicalDevice physicalDevice, const std::vector<const char*>& required) {
					uint32_t count = 0;
					vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, nullptr);
					std::vector<VkExtensionProperties> available(count);
					vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &count, available.data());

					for (const char* name : required) {
						const bool found = std::any_of(available.begin(), available.end(),
							[name](const VkExtensionProperties& ext) { return strcmp(ext.extensionName, name) == 0; });

						if (!found) {
							return false;
						}
					}

					return true;
				}

				VKAPI_ATTR VkBool32 VKAPI_CALL DebugCallback(
					VkDebugUtilsMessageSeverityFlagBitsEXT severity,
					VkDebugUtilsMessageTypeFlagsEXT type,
					const VkDebugUtilsMessengerCallbackDataEXT* callbackData,
					void* userData) {

					// NVIDIA NGX (DLSS) uses some of its own internal images before giving them a layout, right
					// after a feature is created. The images are named by NGX; nothing the renderer can change.
					if (strstr(callbackData->pMessage, "[nv.ngx.") != nullptr) {
						return VK_FALSE;
					}

					const char* severityName = (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) ? "ERROR" : "WARNING";

					// type is a bitmask, several bits may be set at once
					const char* typeName = "General";
					if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT) typeName = "Validation";
					else if (type & VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT) typeName = "Performance";

					std::cerr << "[Vulkan " << severityName << " / " << typeName << "] " << callbackData->pMessage << "\n";

					return VK_FALSE;
				}
			}

			VulkanRHI::~VulkanRHI() {
				Destroy();
			}

			// ------------------------------------------------------------------------------------
			// Initialization
			// ------------------------------------------------------------------------------------

			bool VulkanRHI::Initialize(const Fox::Graphics::RendererConfig& config) {
				this->config = config;

				if (!CreateInstance()) {
					return false;
				}

#ifdef _DEBUG
				CreateDebugCallback();
#endif

				if (!SDL_Vulkan_CreateSurface(static_cast<SDL_Window*>(config.windowHandle), instance, &surface)) {
					std::cerr << "SDL_Vulkan_CreateSurface failed: " << SDL_GetError() << "\n";
					return false;
				}

				if (!PickPhysicalDevice()) {
					std::cerr << "No GPU with hardware ray tracing and mesh shader support was found.\n";
					return false;
				}

				if (!FindGraphicsQueueFamily()) {
					std::cerr << "Failed to find a queue family that supports graphics and presentation.\n";
					return false;
				}

				if (!CreateLogicalDevice()) {
					std::cerr << "Failed to create the logical device.\n";
					return false;
				}

				LoadExtensionAPIFunctions();

				profiler = std::make_unique<GpuProfiler>(device, physicalDevice, graphicsQueueFamily, config.MAX_FRAMES_IN_FLIGHT);

				// One family serves both roles (see FindGraphicsQueueFamily)
				vkGetDeviceQueue(device, graphicsQueueFamily, 0, &graphicsQueue);
				presentQueue = graphicsQueue;

				if (!ChooseSurfaceFormat() || !ChooseDepthFormat()) {
					std::cerr << "Failed to find suitable surface / depth formats.\n";
					return false;
				}

				vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities);

				Managers::RenderPassManager::Get().Initialize(device, capabilities, surfaceFormat, depthFormat);

				frameResources.resize(config.MAX_FRAMES_IN_FLIGHT);
				for (uint32_t i = 0; i < config.MAX_FRAMES_IN_FLIGHT; i++) {
					frameResources[i] = std::make_unique<FrameResource>();
					frameResources[i]->frameIndex = i;
					frameResources[i]->CreateSynchronizationObjects(device, true);
					frameResources[i]->CreateGraphicsCommandResources(device, graphicsQueueFamily);
					frameResources[i]->CreateConstantBuffers(device, physicalDevice);
				}

				VkCommandPool setupCommandPool = frameResources[0]->commandPool->Get();

				if (!presetLoaded) {
					LoadRenderSettings(); // Before the scene: whether its textures are compressed
				}
				Managers::TextureManager::Get().Initialize(device, physicalDevice, capabilities.currentExtent, depthFormat, graphicsQueue, setupCommandPool);

				CreateSwapchain();

				Fox::Platform::Splash::SetStatus("Loading the scene");
				Managers::MeshManager::Get().Initialize(device);
				Managers::SceneManager::Get().Initialize(device, physicalDevice, setupCommandPool, graphicsQueue, capabilities);

				RayTracing::RayTracingPipeline::RegisterExtensionFunctions(device);
				Fox::Scene::RayTracing::RayTracingScene::RegisterExtensionFunctions(device);
				if (opacityMicromaps) {
					RayTracing::OpacityMicromapBuilder::RegisterExtensionFunctions(device);
				}

				raytracingScene = std::make_unique<Fox::Scene::RayTracing::MainRayTracingScene>(device, physicalDevice, graphicsQueue, graphicsQueueFamily);
				// To see how a game does on a smaller card (its textures, resolution, settings menu): FOX_VIDEO_MEMORY=4096 (MiB)
				if (const char* limit = SDL_getenv("FOX_VIDEO_MEMORY")) {
					videoMemoryLimit = static_cast<int64_t>(std::max(std::atoi(limit), 0)) << 20;
					if (videoMemoryLimit > 0 && gpuMemory > static_cast<uint64_t>(videoMemoryLimit)) {
						gpuMemory = static_cast<uint64_t>(videoMemoryLimit);
						std::cout << "Video memory: as if the GPU had " << (gpuMemory >> 20) << " MiB (FOX_VIDEO_MEMORY)\n";
					}
				}
				raytracingScene->videoMemoryFree = [this]() -> int64_t {
					const int64_t left = GetVideoMemoryLeft();
					return left == UNKNOWN_MEMORY ? -1 : std::max<int64_t>(left, 0);
				};
				raytracingScene->graphicsControl = [this](int action, float value) { return GraphicsControl(action, value); };
				raytracingScene->sceneMemory = [this](const std::string& scene, int quality, int resolution, int part) { return GetSceneMemory(scene, quality, resolution, part); };
				raytracingScene->gpuTime = [this](const std::string& section) {
					if (section.rfind("cpu:", 0) == 0) return CpuTime(section.substr(4)); // Profiler.CpuMilliseconds
					if (!profiler) return 0.0f;
					if (section.empty()) return profiler->GetFrameMilliseconds();
					for (const auto& [name, milliseconds] : profiler->GetSections()) {
						if (name == section) return milliseconds;
					}
					return 0.0f;
				};

				deviceContext.instance = instance;
				deviceContext.physicalDevice = physicalDevice;
				deviceContext.device = device;
				deviceContext.graphicsQueue = graphicsQueue;
				deviceContext.graphicsQueueFamily = graphicsQueueFamily;
				deviceContext.setupCommandPool = setupCommandPool;

				Fox::Platform::Splash::SetStatus("Preparing the denoiser");
				CreateGBuffer();
				denoisers = RayTracing::CreateDenoisers(deviceContext);

				// Object picking result, one entry (uint2) per frame in flight, read back by the CPU
				pickBuffer = std::make_unique<Buffer>(device, physicalDevice, sizeof(uint32_t) * 2 * config.MAX_FRAMES_IN_FLIGHT,
					VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
				pickPending.assign(config.MAX_FRAMES_IN_FLIGHT, false);
				pickPurposes.assign(config.MAX_FRAMES_IN_FLIGHT, PickPurpose::Select);

				Managers::DescriptorManager::Get().Initialize(device, config);
				CreateFrameDescriptors();

				Fox::Platform::Splash::SetStatus("Creating the ray tracing pipelines");
				Managers::PipelineManager::Get().Initialize(device, physicalDevice, capabilities, shaderExecutionReordering);

				postProcessor = std::make_unique<PostProcessor>(deviceContext);
				overlay = std::make_unique<OverlayRenderer>(device, physicalDevice,
					Managers::RenderPassManager::Get().GetPass(Managers::RenderPass::DEFAULT)->Get(), config.MAX_FRAMES_IN_FLIGHT);
				outlines = std::make_unique<OutlineRenderer>(deviceContext, Managers::RenderPassManager::Get().GetPass(Managers::RenderPass::DEFAULT)->Get());
				BindGBuffer();

				InitializeUserInterface();
				textureVersion = raytracingScene->GetTextureLibrary().GetVersion();

				std::cout << "Vulkan renderer initialized (" << capabilities.currentExtent.width << "x" << capabilities.currentExtent.height << ").\n";
				return true;
			}

			void VulkanRHI::Destroy() {
				if (device != VK_NULL_HANDLE) {
					vkDeviceWaitIdle(device);

					mouseInputBind.Disconnect();
					keyInputBind.Disconnect();
					mouseButtonPressBind.Disconnect();
					mouseButtonReleaseBind.Disconnect();

					mcp.Stop(); // Its calls fail now, while their replies can still go out
					screenshotBuffer = nullptr;

					if (userInterface) {
						Fox::UI::Shutdown(); // The world canvases' draw lists, while ImGui is still there
						ImGui_ImplVulkan_Shutdown();
						ImGui_ImplSDL2_Shutdown();
						ImGui::DestroyContext();
						userInterface = false;
					}

					for (auto& frameResource : frameResources) {
						frameResource->Destroy(device);
					}
					frameResources.clear();

					postProcessor = nullptr;
					overlay = nullptr;
					outlines = nullptr;
					pickBuffer = nullptr;
					profiler = nullptr;
					renderFinishedSemaphores.clear();
					denoisers.clear();
					denoiserUnavailable.clear();
					hybrid = nullptr; // Its images, buffers and pipelines, while the device is still there
					gbuffer = nullptr;
					swapchain = nullptr;
					raytracingScene = nullptr;

					Managers::RenderPassManager::Get().Destroy();
					Managers::PipelineManager::Get().Destroy();
					Managers::TextureManager::Get().Destroy();
					Managers::DescriptorManager::Get().Destroy();
					Managers::MeshManager::Get().Destroy();
					Managers::SceneManager::Get().Destroy();

					vkDestroyDevice(device, nullptr);
					device = VK_NULL_HANDLE;
				}

				if (instance != VK_NULL_HANDLE) {
					if (surface != VK_NULL_HANDLE) {
						vkDestroySurfaceKHR(instance, surface, nullptr);
						surface = VK_NULL_HANDLE;
					}

					DestroyDebugCallback();

					vkDestroyInstance(instance, nullptr);
					instance = VK_NULL_HANDLE;
				}
			}

			bool VulkanRHI::CreateInstance() {
				VkApplicationInfo appInfo{};
				appInfo.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
				appInfo.pApplicationName = "Fox Vulkan Path Tracing Renderer";
				appInfo.applicationVersion = VK_MAKE_VERSION(1, 0, 0);
				appInfo.pEngineName = "No Engine";
				appInfo.engineVersion = VK_MAKE_VERSION(FOX_ENGINE_VERSION_MAJOR, FOX_ENGINE_VERSION_MINOR, FOX_ENGINE_VERSION_PATCH);
				appInfo.apiVersion = VK_API_VERSION_1_4;

				VkInstanceCreateInfo instanceCreateInfo{};
				instanceCreateInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
				instanceCreateInfo.pApplicationInfo = &appInfo;
				// Extensions the window system needs, plus whatever the denoisers can make use of
				std::vector<const char*> extensions = config.instanceExtensions;

				uint32_t availableCount = 0;
				vkEnumerateInstanceExtensionProperties(nullptr, &availableCount, nullptr);
				std::vector<VkExtensionProperties> available(availableCount);
				vkEnumerateInstanceExtensionProperties(nullptr, &availableCount, available.data());

				optionalInstanceExtensions = RayTracing::GetDenoiserInstanceExtensions();
				AppendSupportedExtensions(extensions, optionalInstanceExtensions, available);

				instanceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
				instanceCreateInfo.ppEnabledExtensionNames = extensions.data();
				instanceCreateInfo.enabledLayerCount = static_cast<uint32_t>(config.layers.size());
				instanceCreateInfo.ppEnabledLayerNames = config.layers.data();

				VkResult result = vkCreateInstance(&instanceCreateInfo, nullptr, &instance);
				if (result != VK_SUCCESS) {
					std::cerr << "vkCreateInstance failed: " << result << "\n";
					return false;
				}

				return true;
			}

			bool VulkanRHI::PickPhysicalDevice() {
				uint32_t gpuCount = 0;
				vkEnumeratePhysicalDevices(instance, &gpuCount, nullptr);
				std::vector<VkPhysicalDevice> physicalDevices(gpuCount);
				vkEnumeratePhysicalDevices(instance, &gpuCount, physicalDevices.data());

				// Take the first device that can run the renderer, but prefer a discrete GPU:
				// on laptops the integrated GPU is frequently enumerated first.
				for (VkPhysicalDevice candidate : physicalDevices) {
					if (!SupportsExtensions(candidate, REQUIRED_DEVICE_EXTENSIONS)) {
						continue;
					}

					VkPhysicalDeviceProperties properties{};
					vkGetPhysicalDeviceProperties(candidate, &properties);

					const bool isDiscrete = properties.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
					if (physicalDevice == VK_NULL_HANDLE || isDiscrete) {
						physicalDevice = candidate;
						std::cout << "Using GPU: " << properties.deviceName << "\n";

						// For the Auto render preset: a laptop GPU, an integrated one, or one with little memory of its own
						gpuName = properties.deviceName;
						VkPhysicalDeviceMemoryProperties memory{};
						vkGetPhysicalDeviceMemoryProperties(candidate, &memory);
						gpuMemory = 0;
						for (uint32_t i = 0; i < memory.memoryHeapCount; i++) {
							if (memory.memoryHeaps[i].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) {
								gpuMemory = std::max<uint64_t>(gpuMemory, memory.memoryHeaps[i].size);
							}
						}
						modestGpu = !isDiscrete || gpuName.find("Laptop") != std::string::npos
							|| gpuMemory < 10ull * 1024 * 1024 * 1024;
					}

					if (isDiscrete) {
						break;
					}
				}

				if (physicalDevice != VK_NULL_HANDLE) {
					VkPhysicalDeviceProperties properties{};
					vkGetPhysicalDeviceProperties(physicalDevice, &properties);
					Fox::Editor::Plugins::SetUp(gpuName, gpuMemory, properties.vendorID == 0x10DE);
				}
				return physicalDevice != VK_NULL_HANDLE;
			}

			bool VulkanRHI::FindGraphicsQueueFamily() {
				uint32_t queueFamilyCount = 0;
				vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, nullptr);
				std::vector<VkQueueFamilyProperties> queueFamilies(queueFamilyCount);
				vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &queueFamilyCount, queueFamilies.data());

				for (uint32_t i = 0; i < queueFamilyCount; ++i) {
					VkBool32 presentSupport = VK_FALSE;
					vkGetPhysicalDeviceSurfaceSupportKHR(physicalDevice, i, surface, &presentSupport);

					if ((queueFamilies[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) && presentSupport) {
						graphicsQueueFamily = i;
						return true;
					}
				}

				return false;
			}

			bool VulkanRHI::CreateLogicalDevice() {
				float queuePriority = 1.0f;
				VkDeviceQueueCreateInfo queueCreateInfo{};
				queueCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
				queueCreateInfo.queueFamilyIndex = graphicsQueueFamily;
				queueCreateInfo.queueCount = 1;
				queueCreateInfo.pQueuePriorities = &queuePriority;

				// Feature chain. Everything here is used by the shaders or the acceleration structure code.
				// Features that were promoted to core are enabled through the Vulkan 1.x feature structs,
				// which is why the matching extensions are not listed in REQUIRED_DEVICE_EXTENSIONS.
				VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures{};
				rayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
				rayQueryFeatures.rayQuery = VK_TRUE; // Inline shadow rays

				VkPhysicalDeviceRayTracingPipelineFeaturesKHR raytracingFeatures{};
				raytracingFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
				raytracingFeatures.pNext = &rayQueryFeatures;
				raytracingFeatures.rayTracingPipeline = VK_TRUE;

				VkPhysicalDeviceAccelerationStructureFeaturesKHR accelFeatures{};
				accelFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
				accelFeatures.pNext = &raytracingFeatures;
				accelFeatures.accelerationStructure = VK_TRUE;

				VkPhysicalDeviceMeshShaderFeaturesEXT meshShaderFeatures{};
				meshShaderFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MESH_SHADER_FEATURES_EXT;
				meshShaderFeatures.pNext = &accelFeatures;
				meshShaderFeatures.meshShader = VK_TRUE; // Full-screen quad of the tone mapping pass

				VkPhysicalDeviceVulkan13Features vulkan13Features{};
				vulkan13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
				vulkan13Features.pNext = &meshShaderFeatures;
				vulkan13Features.maintenance4 = VK_TRUE;
				vulkan13Features.synchronization2 = VK_TRUE; // Micromap build barriers

				VkPhysicalDeviceVulkan12Features vulkan12Features{};
				vulkan12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
				vulkan12Features.pNext = &vulkan13Features;
				vulkan12Features.bufferDeviceAddress = VK_TRUE;
				vulkan12Features.shaderFloat16 = VK_TRUE; // The ray payload stores half precision colours
				// Bindless texture array
				vulkan12Features.descriptorIndexing = VK_TRUE;
				vulkan12Features.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
				vulkan12Features.runtimeDescriptorArray = VK_TRUE;
				vulkan12Features.descriptorBindingVariableDescriptorCount = VK_TRUE;
				vulkan12Features.descriptorBindingPartiallyBound = VK_TRUE;

				// The hybrid path tracer's raster: indirect draws with their count on the GPU, dynamic rendering, the
				// draw's first instance in the vertex shader
				vulkan12Features.drawIndirectCount = VK_TRUE;
				vulkan13Features.dynamicRendering = VK_TRUE;
				VkPhysicalDeviceVulkan11Features vulkan11Features{};
				vulkan11Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
				vulkan11Features.pNext = &vulkan12Features;
				vulkan11Features.shaderDrawParameters = VK_TRUE;
				VkPhysicalDeviceFeatures2 coreFeatures{};
				coreFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
				coreFeatures.pNext = &vulkan11Features;
				coreFeatures.features.multiDrawIndirect = VK_TRUE;
				// Textures are filtered anisotropically (ShaderResourceTexture)
				coreFeatures.features.samplerAnisotropy = VK_TRUE;
				// Textures are compressed (BC7, TextureCompressor) where the GPU takes them
				coreFeatures.features.textureCompressionBC = Fox::Graphics::Vulkan::TextureCompressor::IsSupported(physicalDevice) ? VK_TRUE : VK_FALSE;
				// The software rasterizer: 64-bit atomic max on a buffer (depth and payload)
				coreFeatures.features.shaderInt64 = VK_TRUE;
				vulkan12Features.shaderBufferInt64Atomics = VK_TRUE;

				VkDeviceCreateInfo deviceCreateInfo{};
				deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
				deviceCreateInfo.pNext = &coreFeatures;
				deviceCreateInfo.queueCreateInfoCount = 1;
				deviceCreateInfo.pQueueCreateInfos = &queueCreateInfo;
				// Required extensions, plus whatever the denoisers can make use of
				std::vector<const char*> extensions = REQUIRED_DEVICE_EXTENSIONS;

				uint32_t availableCount = 0;
				vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableCount, nullptr);
				std::vector<VkExtensionProperties> available(availableCount);
				vkEnumerateDeviceExtensionProperties(physicalDevice, nullptr, &availableCount, available.data());

				// Optional: how much video memory is in use and available (the GPU Profiler window)
				if (std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
					return std::strcmp(e.extensionName, VK_EXT_MEMORY_BUDGET_EXTENSION_NAME) == 0; })) {
					extensions.push_back(VK_EXT_MEMORY_BUDGET_EXTENSION_NAME);
					memoryBudget = true;
				}

				// Optional: shader execution reordering (NVIDIA RTX 40 series and newer). The path tracer then
				// regroups threads by what their bounce rays hit (raygen_ser variant of raygen.slang).
				VkPhysicalDeviceRayTracingInvocationReorderFeaturesNV reorderFeatures{};
				reorderFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_INVOCATION_REORDER_FEATURES_NV;
				{
					const bool hasExtension = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
						return std::strcmp(e.extensionName, VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME) == 0;
					});

					if (hasExtension) {
						VkPhysicalDeviceFeatures2 features2{};
						features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
						features2.pNext = &reorderFeatures;
						vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
					}

					shaderExecutionReordering = hasExtension && reorderFeatures.rayTracingInvocationReorder == VK_TRUE;
					if (shaderExecutionReordering) {
						extensions.push_back(VK_NV_RAY_TRACING_INVOCATION_REORDER_EXTENSION_NAME);
						reorderFeatures.pNext = vulkan12Features.pNext;
						vulkan12Features.pNext = &reorderFeatures;
					}
					std::cout << "Shader execution reordering: " << (shaderExecutionReordering ? "on" : "not supported") << "\n";
				}

				// Optional: opacity micromaps, so alpha tested geometry (leaves) is mostly resolved in hardware.
				// Without them the any-hit shader alpha tests every candidate hit, which is correct but slower.
				VkPhysicalDeviceOpacityMicromapFeaturesEXT micromapFeatures{};
				micromapFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_OPACITY_MICROMAP_FEATURES_EXT;
				{
					const bool hasExtension = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
						return std::strcmp(e.extensionName, VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME) == 0;
					});

					if (hasExtension) {
						VkPhysicalDeviceFeatures2 features2{};
						features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
						features2.pNext = &micromapFeatures;
						vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
					}

					opacityMicromaps = hasExtension && micromapFeatures.micromap == VK_TRUE;
					// For comparisons: FOX_NO_OPACITY_MICROMAPS=1 leaves all alpha testing to the any-hit shader
					if (SDL_getenv("FOX_NO_OPACITY_MICROMAPS")) opacityMicromaps = false;
					if (opacityMicromaps) {
						extensions.push_back(VK_EXT_OPACITY_MICROMAP_EXTENSION_NAME);
						micromapFeatures.micromapCaptureReplay = VK_FALSE;
						micromapFeatures.micromapHostCommands = VK_FALSE;
						micromapFeatures.pNext = vulkan12Features.pNext;
						vulkan12Features.pNext = &micromapFeatures;
					}
					Fox::Scene::RayTracing::RayTracingScene::EnableOpacityMicromaps(opacityMicromaps);
					std::cout << "Opacity micromaps: " << (opacityMicromaps ? "on" : "not supported") << "\n";
				}

				// Optional: cluster acceleration structures (NVIDIA RTX Mega Geometry), for the trees' continuous level of
				// detail (Graphics/Geometry/ClusterLod.h). Without them trees use one acceleration structure at full detail.
				VkPhysicalDeviceClusterAccelerationStructureFeaturesNV clusterFeatures{};
				clusterFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CLUSTER_ACCELERATION_STRUCTURE_FEATURES_NV;
				{
					const bool hasExtension = std::any_of(available.begin(), available.end(), [](const VkExtensionProperties& e) {
						return std::strcmp(e.extensionName, VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME) == 0;
					});
					if (hasExtension) {
						VkPhysicalDeviceFeatures2 features2{};
						features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
						features2.pNext = &clusterFeatures;
						vkGetPhysicalDeviceFeatures2(physicalDevice, &features2);
					}
					clusterLod = hasExtension && clusterFeatures.clusterAccelerationStructure == VK_TRUE;
					// For comparisons: FOX_NO_CLUSTER_LOD=1 traces trees at full detail, as before
					if (SDL_getenv("FOX_NO_CLUSTER_LOD")) clusterLod = false;
					if (clusterLod) {
						extensions.push_back(VK_NV_CLUSTER_ACCELERATION_STRUCTURE_EXTENSION_NAME);
						clusterFeatures.pNext = vulkan12Features.pNext;
						vulkan12Features.pNext = &clusterFeatures;
					}
					Fox::Scene::RayTracing::RayTracingScene::EnableClusterLod(clusterLod);
					std::cout << "Cluster level of detail: " << (clusterLod ? "on" : "not supported") << "\n";
				}

				optionalDeviceExtensions = RayTracing::GetDenoiserDeviceExtensions(instance, physicalDevice);
				AppendSupportedExtensions(extensions, optionalDeviceExtensions, available);

				deviceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(extensions.size());
				deviceCreateInfo.ppEnabledExtensionNames = extensions.data();

				return vkCreateDevice(physicalDevice, &deviceCreateInfo, nullptr, &device) == VK_SUCCESS;
			}

			bool VulkanRHI::ChooseSurfaceFormat() {
				uint32_t formatCount = 0;
				vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, nullptr);
				if (formatCount == 0) {
					return false;
				}

				std::vector<VkSurfaceFormatKHR> formats(formatCount);
				vkGetPhysicalDeviceSurfaceFormatsKHR(physicalDevice, surface, &formatCount, formats.data());

				// The tone mapping shader applies the sRGB transfer curve itself, so pick a UNORM
				// format: an _SRGB one would encode the output a second time.
				surfaceFormat = formats[0];
				for (const VkSurfaceFormatKHR& candidate : formats) {
					const bool isUnorm = candidate.format == VK_FORMAT_B8G8R8A8_UNORM || candidate.format == VK_FORMAT_R8G8B8A8_UNORM;

					if (isUnorm && candidate.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR) {
						surfaceFormat = candidate;
						return true;
					}
				}

				std::cerr << "No 8-bit UNORM surface format available, colours may look washed out.\n";
				return true;
			}

			bool VulkanRHI::ChooseDepthFormat() {
				for (VkFormat candidate : { VK_FORMAT_D32_SFLOAT, VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D32_SFLOAT_S8_UINT }) {
					VkFormatProperties properties{};
					vkGetPhysicalDeviceFormatProperties(physicalDevice, candidate, &properties);

					if (properties.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT) {
						depthFormat = candidate;
						return true;
					}
				}

				return false;
			}

			void VulkanRHI::LoadExtensionAPIFunctions() {
				CommandList::RegisterRenderMeshShaderFunction(
					reinterpret_cast<PFN_vkCmdDrawMeshTasksEXT>(vkGetDeviceProcAddr(device, "vkCmdDrawMeshTasksEXT")),
					reinterpret_cast<PFN_vkCmdTraceRaysKHR>(vkGetDeviceProcAddr(device, "vkCmdTraceRaysKHR")));

#ifdef _DEBUG
				// Only available when VK_EXT_debug_utils is enabled on the instance
				CommandList::RegisterObjectNameFunction(
					reinterpret_cast<PFN_vkSetDebugUtilsObjectNameEXT>(vkGetDeviceProcAddr(device, "vkSetDebugUtilsObjectNameEXT")));
#endif
			}

			void VulkanRHI::CreateDebugCallback() {
				VkDebugUtilsMessengerCreateInfoEXT messengerCreateInfo{};
				messengerCreateInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
				messengerCreateInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
													  VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
				messengerCreateInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
												  VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
												  VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT;
				messengerCreateInfo.pfnUserCallback = &DebugCallback;

				auto createMessenger = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkCreateDebugUtilsMessengerEXT"));

				if (!createMessenger || createMessenger(instance, &messengerCreateInfo, nullptr, &debugMessenger) != VK_SUCCESS) {
					std::cerr << "Could not create the Vulkan debug messenger, validation output is disabled.\n";
					debugMessenger = VK_NULL_HANDLE;
				}
			}

			void VulkanRHI::DestroyDebugCallback() {
				if (debugMessenger == VK_NULL_HANDLE) {
					return;
				}

				auto destroyMessenger = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(vkGetInstanceProcAddr(instance, "vkDestroyDebugUtilsMessengerEXT"));
				if (destroyMessenger) {
					destroyMessenger(instance, debugMessenger, nullptr);
				}

				debugMessenger = VK_NULL_HANDLE;
			}

			// ------------------------------------------------------------------------------------
			// Resources
			// ------------------------------------------------------------------------------------

			void VulkanRHI::CreateSwapchain() {
				// Vsync: FIFO, always available. Without it the frame rate is uncapped, which shows the real
				// cost of a frame (with vsync the GPU lowers its clocks to just fit the refresh interval).
				VkPresentModeKHR presentMode = VK_PRESENT_MODE_FIFO_KHR;
				if (!vsync) {
					uint32_t count = 0;
					vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &count, nullptr);
					std::vector<VkPresentModeKHR> modes(count);
					vkGetPhysicalDeviceSurfacePresentModesKHR(physicalDevice, surface, &count, modes.data());

					for (VkPresentModeKHR preferred : { VK_PRESENT_MODE_IMMEDIATE_KHR, VK_PRESENT_MODE_MAILBOX_KHR }) {
						if (std::find(modes.begin(), modes.end(), preferred) != modes.end()) {
							presentMode = preferred;
							break;
						}
					}
				}

				swapchain = std::make_unique<Swapchain>(
					device,
					Managers::RenderPassManager::Get().GetPass(Managers::RenderPass::DEFAULT)->Get(),
					Managers::TextureManager::Get().GetDepthTexture(Managers::DepthTexture::DEFAULT_DEPTH_STENCIL)->GetView(),
					surface,
					surfaceFormat,
					capabilities,
					presentMode);

				screenshotSupported = (capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) != 0
					&& (surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM || surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB
						|| surfaceFormat.format == VK_FORMAT_R8G8B8A8_UNORM || surfaceFormat.format == VK_FORMAT_R8G8B8A8_SRGB);

				renderFinishedSemaphores.clear();
				for (uint32_t i = 0; i < swapchain->GetImageCount(); i++) {
					renderFinishedSemaphores.push_back(std::make_unique<Semaphore>(device));
				}
			}

			void VulkanRHI::CreateGBuffer() {
				// Until the user picks a mode (U), the render preset's
				if (!presetLoaded) {
					LoadRenderSettings();
				}
				if (!upscalingModeChosenByUser) {
					upscalingMode = CurrentSettings().upscaling;
				}
				// Short of video memory at this display size (CreateRenderTargets): no finer than what fitted
				const VkExtent2D display = ImageExtent();
				if (display.width != memoryFloorExtent.width || display.height != memoryFloorExtent.height) {
					memoryFloor = RayTracing::UpscalingMode::Native;
				}
				if (static_cast<int>(upscalingMode) < static_cast<int>(memoryFloor)) {
					upscalingMode = memoryFloor;
				}

				gbuffer = nullptr; // Its memory first, for the new one
				gbuffer = std::make_unique<RayTracing::GBuffer>(deviceContext, RayTracing::RenderExtentFor(display, upscalingMode));
				ResetHistory();
			}

			// ------------------------------------------------------------------------------------------------------
			// Render presets
			// ------------------------------------------------------------------------------------------------------

			const char* VulkanRHI::PresetName(RenderPreset preset) {
				switch (preset) {
				case RenderPreset::Quality: return "Quality";
				case RenderPreset::Balanced: return "Balanced";
				case RenderPreset::Performance: return "Performance";
				case RenderPreset::Laptop30: return "Laptop 30 fps";
				case RenderPreset::Laptop25: return "Laptop 25 fps";
				default: return "Auto";
				}
			}

			VulkanRHI::RenderPreset VulkanRHI::EffectivePreset() const {
				return preset != RenderPreset::Auto ? preset : modestGpu ? RenderPreset::Balanced : RenderPreset::Quality;
			}

			VulkanRHI::PresetSettings VulkanRHI::SettingsOf(RenderPreset which) const {
				using Mode = RayTracing::UpscalingMode;
				switch (which) {
				case RenderPreset::Performance:
					// A quarter of the pixels, two bounces, 40 fps at most: the GPU rests between frames, so a laptop
					// stays cool enough to keep its clock (at full load it heats up and slows down several times over)
					return { Mode::Performance, 2, 40.0f, true };
				case RenderPreset::Balanced:
					return { Mode::Balanced, 3, 60.0f, true };
				case RenderPreset::Laptop30: {
					// Two bounces at 30 fps, at most about 600 rendered lines: DLSS Performance in a window, Ultra Performance
					// on a large display (a 2560x1600 laptop screen at Performance renders 1280x800, ~43 ms on an RTX 3070 Laptop)
					const bool large = capabilities.currentExtent.height / 2 > 600;
					return { large ? Mode::UltraPerformance : Mode::Performance, 2, 30.0f, true };
				}
				case RenderPreset::Laptop25:
					// A ninth of the pixels (DLSS Ultra Performance) and one bounce, at 25 fps: the least work per second
					return { Mode::UltraPerformance, 1, 25.0f, true };
				default: {
					// Full paths; resolution from the display size. At 4K, Quality (1440p) keeps a 60 fps frame well
					// within budget (~4.5 ms on an RTX 5090; Native takes ~8.6 ms).
					const bool large = capabilities.currentExtent.height >= 2000;
					return { large ? Mode::Quality : Mode::Native, 4, 0.0f, false };
				}
				}
			}

			VulkanRHI::PresetSettings VulkanRHI::BaseSettings() const {
				if (gameQualityActive) {
					return { gameQuality.resolution, gameQuality.bounces, gameQuality.frameLimit, gameQuality.bounces < 4 };
				}
				return SettingsOf(EffectivePreset());
			}

			void VulkanRHI::UpdateGameQuality() {
				const bool playing = raytracingScene && raytracingScene->IsPlaying();
				if (!playing) {
					gameQualityHeld = false;
				}
				const bool wanted = playing && gameQuality.chosen && !gameQualityHeld;
				if (wanted == gameQualityActive && !(wanted && gameQualityChanged)) {
					return;
				}
				gameQualityChanged = false;
				const RayTracing::UpscalingMode before = upscalingMode;
				if (wanted && !gameQualityActive) {
					editorUpscaling = upscalingMode;
					editorUpscalingChosen = upscalingModeChosenByUser;
				}
				gameQualityActive = wanted;
				hotLevel = 0; // From the top
				hotTime = coolTime = stallTime = gpuLoad = 0.0f;
				hotPause = HOT_PAUSE;
				coolWait = 30.0f;
				wentBack = false;
				if (wanted) {
					upscalingModeChosenByUser = false;
				}
				else if (!gameQualityHeld) { // The editor's again
					upscalingModeChosenByUser = editorUpscalingChosen;
					upscalingMode = editorUpscaling;
				}
				const PresetSettings settings = CurrentSettings();
				ApplyPresetSettings(settings);
				const RayTracing::UpscalingMode resolution = upscalingModeChosenByUser ? upscalingMode : settings.upscaling;
				if (resolution != before) {
					// What had to give way to a finer resolution may fit now
					textureShare = std::max(textureShare, DEFAULT_TEXTURE_SHARE);
					memoryFloor = RayTracing::UpscalingMode::Native;
					vkDeviceWaitIdle(device); // The G-buffer and the denoiser's images are about to be replaced
					CreateRenderTargets();
				}
				std::cout << (wanted ? "The game's quality: " : "The editor's quality again: ") << RayTracing::UpscalingModeName(upscalingMode) << " ("
					<< gbuffer->extent.width << "x" << gbuffer->extent.height << ", " << (RenderImageBytes() >> 20) << " MiB of images), " << settings.bounces << " bounces";
				if (settings.frameCap > 0.0f) std::cout << ", " << settings.frameCap << " fps at most";
				std::cout << "\n";
			}

			float VulkanRHI::GraphicsControl(int action, float value) {
				using Mode = RayTracing::UpscalingMode;
				const int whole = static_cast<int>(value);
				// Setting one of them makes all of them the game's: the others as they are now
				const auto choose = [this]() -> GameQuality& {
					if (!gameQuality.chosen) {
						const PresetSettings now = BaseSettings();
						gameQuality = { true, now.upscaling, now.bounces, now.frameCap, highQualityWater, 0 };
					}
					gameQualityChanged = true;
					return gameQuality;
				};
				const auto set = [this, &choose](auto GameQuality::* member, auto to) {
					if (!gameQuality.chosen || gameQuality.*member != to) {
						choose().*member = to;
						SaveRenderSettings();
					}
				};
				const PresetSettings base = gameQuality.chosen ? PresetSettings{ gameQuality.resolution, gameQuality.bounces, gameQuality.frameLimit, false } : BaseSettings();
				constexpr int FINEST = static_cast<int>(Mode::Count) - 1; // (Scripts count resolutions from the coarsest)
				switch (action) {
				case 0: return static_cast<float>(textureQuality);
				case 1: SetTextureQuality(static_cast<Managers::TextureQuality>(std::clamp(whole, 0, static_cast<int>(Managers::TextureQuality::Count) - 1))); return static_cast<float>(textureQuality);
				case 2: return static_cast<float>(Managers::TextureManager::Get().GetBindlessTextureBytes() >> 20);
				case 3: return static_cast<float>(gpuMemory >> 20);
				case 4: return static_cast<float>(std::max<int64_t>(GetVideoMemoryUsed(), 0) >> 20);
				case 5: return static_cast<float>(FINEST - static_cast<int>(base.upscaling));
				case 6: set(&GameQuality::resolution, static_cast<Mode>(FINEST - std::clamp(whole, 0, FINEST))); return value;
				case 7: return static_cast<float>(base.bounces);
				case 8: set(&GameQuality::bounces, static_cast<uint32_t>(std::clamp(whole, 1, 8))); return value;
				case 9: return base.frameCap;
				case 10: set(&GameQuality::frameLimit, value > 0.0f ? std::clamp(value, 15.0f, 1000.0f) : 0.0f); return value;
				case 11: return (gameQuality.chosen ? gameQuality.detailedWater : highQualityWater) ? 1.0f : 0.0f;
				case 12: set(&GameQuality::detailedWater, value != 0.0f); return value;
				case 13: return gameQuality.chosen ? 1.0f : 0.0f;
				case 14: { // What the system lets the game use (what other programs hold is not in it), less what is kept free
					const int64_t free = GetVideoMemoryLeft(), used = GetVideoMemoryUsed();
					return static_cast<float>(free == UNKNOWN_MEMORY || used < 0 ? (static_cast<int64_t>(gpuMemory) - MEMORY_MARGIN) >> 20 : (std::min<int64_t>(free + used, gpuMemory) - MEMORY_MARGIN) >> 20);
				}
				case 15: return static_cast<float>(FINEST - static_cast<int>(upscalingMode));
				case 16: return batteryMode ? 1.0f : hotLevel > 0 ? 2.0f : 0.0f;
				case 17: return static_cast<float>(gameQuality.lowered);
				case 18: if (gameQuality.lowered != 0) { gameQuality.lowered = 0; SaveRenderSettings(); } return 0.0f;
				case 19: return modestGpu ? 1.0f : 0.0f;
				case 20: return denoisersSized && denoisers[activeDenoiser]->GetJitterMode() == RayTracing::JitterMode::Halton ? 1.0f : 0.0f; // DLSS
				default: return 0.0f;
				}
			}

			int64_t VulkanRHI::RenderImageBytesAt(RayTracing::UpscalingMode mode) const {
				const VkExtent2D render = RayTracing::RenderExtentFor(ImageExtent(), mode);
				return static_cast<int64_t>(render.width) * render.height * GBUFFER_BYTES_PER_PIXEL + static_cast<int64_t>(denoisers[activeDenoiser]->MemoryAt(render, ImageExtent()));
			}

			int64_t VulkanRHI::RenderImageBytes() const {
				const int64_t held = static_cast<int64_t>(denoisers[activeDenoiser]->MemoryHeld());
				return held == 0 ? RenderImageBytesAt(upscalingMode) : static_cast<int64_t>(gbuffer->extent.width) * gbuffer->extent.height * GBUFFER_BYTES_PER_PIXEL + held;
			}

			VulkanRHI::PresetSettings VulkanRHI::CurrentSettings() const {
				PresetSettings settings = BaseSettings();
				if (batteryMode) {
					using Mode = RayTracing::UpscalingMode;
					if (settings.upscaling != Mode::UltraPerformance) {
						settings.upscaling = Mode::Performance;
					}
					settings.bounces = std::min(settings.bounces, 2u);
					settings.frameCap = settings.frameCap > 0.0f ? std::min(settings.frameCap, 60.0f) : 60.0f;
					settings.windLevelOfDetail = true;
				}
				if (hotLevel >= 1) {
					settings.bounces = std::max(settings.bounces, 2u) - 1;
				}
				if (hotLevel >= 2) {
					settings.frameCap *= 5.0f / 6.0f;
				}
				if (hotLevel >= 3) {
					using Mode = RayTracing::UpscalingMode;
					settings.upscaling = static_cast<Mode>(std::min(static_cast<int>(settings.upscaling) + 1, static_cast<int>(Mode::UltraPerformance)));
				}
				return settings;
			}

			bool VulkanRHI::WantsBatteryMode() const {
				// (Laptop and mid-range GPUs: a desktop's uninterruptible power supply is a battery too)
				return lighterOnBattery && modestGpu && SDL_GetPowerInfo(nullptr, nullptr) == SDL_POWERSTATE_ON_BATTERY;
			}

			VkExtent2D VulkanRHI::ImageExtent() const {
				VkExtent2D extent = capabilities.currentExtent;
				if (batteryMode && extent.height > BATTERY_LINES) {
					extent.width = std::max(static_cast<uint32_t>(static_cast<uint64_t>(extent.width) * BATTERY_LINES / extent.height), 1u);
					extent.height = BATTERY_LINES;
				}
				return extent;
			}

			void VulkanRHI::UpdateBatteryMode(bool force) {
				const auto now = std::chrono::steady_clock::now();
				if (!force && now - batteryChecked < std::chrono::seconds(2)) {
					return;
				}
				batteryChecked = now;
				const bool wanted = WantsBatteryMode();
				if (wanted == batteryMode) {
					return;
				}
				batteryMode = wanted;
				const PresetSettings settings = CurrentSettings();
				ApplyPresetSettings(settings);
				vkDeviceWaitIdle(device); // The G-buffer and the denoisers' images are about to be replaced
				CreateRenderTargets();
				std::cout << (batteryMode ? "On battery: lighter rendering" : "Battery mode off: the preset's rendering again") << " ("
					<< gbuffer->extent.width << "x" << gbuffer->extent.height << " -> " << ImageExtent().width << "x" << ImageExtent().height << ")\n";
			}

			void VulkanRHI::SetHotLevel(int level) {
				hotTime = coolTime = stallTime = 0.0f;
				if (level == hotLevel) {
					return;
				}
				const PresetSettings before = CurrentSettings();
				hotLevel = level;
				const PresetSettings settings = CurrentSettings();
				ApplyPresetSettings(settings);
				if (settings.upscaling != before.upscaling && !upscalingModeChosenByUser) {
					vkDeviceWaitIdle(device); // The G-buffer and the denoisers' images are about to be replaced
					CreateRenderTargets();
				}
				std::cout << "Lighter when hot: step " << hotLevel << " of " << HOT_LEVELS << " (" << settings.bounces << " bounces, "
					<< gbuffer->extent.width << "x" << gbuffer->extent.height << ", " << settings.frameCap << " fps at most)\n";
			}

			void VulkanRHI::UpdateHotMode(float deltaTime) {
				const float cap = BaseSettings().frameCap;
				if (!lighterWhenHot || !modestGpu || cap <= 0.0f) {
					SetHotLevel(0);
					return;
				}
				const float gpu = raytracingScene && raytracingScene->gpuTime ? raytracingScene->gpuTime("") : 0.0f;
				if (gpu <= 0.0f) {
					return;
				}
				const float step = std::min(deltaTime, 0.25f);
				// Another quality or scene: the times are still the old one's, and of making the new images
				if (hotPause > 0.0f) {
					hotPause -= step;
					return;
				}
				// Suddenly over the preset's whole frame: the driver has slowed the GPU down hard. All the way at once, and for
				// minutes, as it happens again as soon as the GPU is back at its limit
				const bool sudden = gpu * cap > 1000.0f && gpu * frameCap / 1000.0f > gpuLoad * 1.4f;
				stallTime = sudden ? stallTime + step : 0.0f;
				const bool stalled = (stallTime > 0.4f && gpuLoad > 0.4f) || gpuLoad > 1.1f;
				// A single slow frame counts for little
				gpuLoad += (std::min(gpu * frameCap / 1000.0f, 1.5f) - gpuLoad) * std::min(step, 1.0f);
				hotTime = gpuLoad > 0.75f ? hotTime + step : 0.0f;
				coolTime = gpuLoad < 0.5f ? coolTime + step : 0.0f;
				if ((hotTime > 4.0f || stalled) && hotLevel < HOT_LEVELS) {
					if (wentBack) {
						coolWait = std::min(coolWait * 2.0f, 480.0f);
					}
					if (stalled) {
						coolWait = std::max(coolWait, 240.0f);
					}
					wentBack = false;
					SetHotLevel(stalled ? HOT_LEVELS : hotLevel + 1);
				}
				else if (coolTime > coolWait && hotLevel > 0) { // Slowly: a change shows, and it may heat up again
					wentBack = true;
					SetHotLevel(hotLevel - 1);
				}
			}

			void VulkanRHI::LoadRenderSettings() {
				presetLoaded = true;
				try {
					std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve("Settings/Render.json")));
					if (in) {
						const nlohmann::json j = nlohmann::json::parse(in, nullptr, true, true);
						const std::string name = j.value("preset", std::string("Auto"));
						for (RenderPreset p : { RenderPreset::Auto, RenderPreset::Quality, RenderPreset::Balanced, RenderPreset::Performance, RenderPreset::Laptop30, RenderPreset::Laptop25 }) {
							if (name == PresetName(p)) preset = p;
						}
						const std::string pipeline = j.value("pipeline", std::string(PipelineName(RenderPipeline::RealTime)));
						for (RenderPipeline p : { RenderPipeline::RealTime, RenderPipeline::Hybrid }) {
							if (pipeline == PipelineName(p)) renderPipeline = p;
						}
						screenTraces = j.value("screenTraces", true);
						lighterOnBattery = j.value("lighterOnBattery", true);
						lighterWhenHot = j.value("lighterWhenHot", true);
						highQualityWater = j.value("highQualityWater", false);
						compressTextures = j.value("compressTextures", true);
						const std::string quality = j.value("textureQuality", std::string(Managers::TextureQualityName(textureQuality)));
						for (int q = 0; q < static_cast<int>(Managers::TextureQuality::Count); q++) {
							if (quality == Managers::TextureQualityName(static_cast<Managers::TextureQuality>(q))) textureQuality = static_cast<Managers::TextureQuality>(q);
						}
						occlusionCulling = j.value("occlusionCulling", true);
						rasterLod = j.value("rasterLod", true);
						softwareRaster = j.value("softwareRaster", true);
						if (const auto game = j.find("game"); game != j.end() && game->is_object()) {
							gameQuality.chosen = true;
							const std::string resolution = game->value("resolution", std::string());
							for (int m = 0; m < static_cast<int>(RayTracing::UpscalingMode::Count); m++) {
								if (resolution == RayTracing::UpscalingModeName(static_cast<RayTracing::UpscalingMode>(m))) gameQuality.resolution = static_cast<RayTracing::UpscalingMode>(m);
							}
							gameQuality.bounces = static_cast<uint32_t>(std::clamp(game->value("lightBounces", 2), 1, 8));
							gameQuality.frameLimit = std::max(game->value("frameLimit", 60.0f), 0.0f);
							gameQuality.detailedWater = game->value("detailedWater", false);
							gameQuality.lowered = game->value("lowered", 0);
						}
					}
				}
				catch (const std::exception& e) {
					std::cout << "Settings/Render.json: " << e.what() << "\n";
				}
				Managers::TextureManager::Get().SetCompressing(compressTextures);
				Managers::TextureManager::Get().SetSizeLimit(Managers::TextureQualityLimit(textureQuality));
				texturesShort = textureQuality < Managers::TextureQuality::High; // Baked materials, once there are some
				std::cout << "Texture quality: " << Managers::TextureQualityName(textureQuality) << "\n";
				batteryMode = WantsBatteryMode();
				batteryChecked = std::chrono::steady_clock::now();
				const PresetSettings settings = CurrentSettings();
				ApplyPresetSettings(settings);
				std::cout << "Render pipeline: " << PipelineName(renderPipeline)
					<< (renderPipeline == RenderPipeline::Hybrid ? (screenTraces ? " (screen traces on)" : " (screen traces off)") : "") << "\n";
				std::cout << "Render preset: " << PresetName(preset);
				if (preset == RenderPreset::Auto) {
					std::cout << " (" << PresetName(EffectivePreset()) << ": " << gpuName << ", " << (gpuMemory >> 20) << " MiB"
						<< (modestGpu ? ", a laptop or mid-range GPU" : "") << ")";
				}
				std::cout << " - " << settings.bounces << " bounces";
				if (settings.frameCap > 0.0f) std::cout << ", " << settings.frameCap << " fps at most";
				std::cout << (settings.windLevelOfDetail ? ", wind level of detail" : "") << "\n";
			}

			void VulkanRHI::ApplyPresetSettings(const PresetSettings& settings) {
				maxBounces = settings.bounces;
				frameCap = settings.frameCap;
				if (raytracingScene) {
					raytracingScene->SetWindLevelOfDetail(settings.windLevelOfDetail);
				}
			}

			void VulkanRHI::SaveRenderSettings() const {
				try {
					std::filesystem::create_directories("Settings");
					std::ofstream out("Settings/Render.json");
					nlohmann::json j{ { "preset", PresetName(preset) }, { "pipeline", PipelineName(renderPipeline) },
						{ "screenTraces", screenTraces }, { "lighterOnBattery", lighterOnBattery }, { "lighterWhenHot", lighterWhenHot }, { "highQualityWater", highQualityWater }, { "compressTextures", compressTextures }, { "textureQuality", Managers::TextureQualityName(textureQuality) }, { "occlusionCulling", occlusionCulling }, { "rasterLod", rasterLod },
 							{ "softwareRaster", softwareRaster } };
					if (gameQuality.chosen) {
						j["game"] = { { "resolution", RayTracing::UpscalingModeName(gameQuality.resolution) }, { "lightBounces", gameQuality.bounces },
							{ "frameLimit", gameQuality.frameLimit }, { "detailedWater", gameQuality.detailedWater }, { "lowered", gameQuality.lowered } };
					}
					out << j.dump(2) << "\n";
				}
				catch (const std::exception& e) {
					std::cout << "Settings/Render.json: " << e.what() << "\n";
				}
			}

			int64_t VulkanRHI::GetVideoMemoryLeft() const {
				// Below 0: more is in use than the system gives, and it pages to system memory
				if (!memoryBudget) return UNKNOWN_MEMORY;
				VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
				VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
				properties.pNext = &budget;
				vkGetPhysicalDeviceMemoryProperties2(physicalDevice, &properties);
				int64_t free = UNKNOWN_MEMORY;
				for (uint32_t h = 0; h < properties.memoryProperties.memoryHeapCount; h++) {
					const auto& heap = properties.memoryProperties.memoryHeaps[h];
					if (!(heap.flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) || heap.size < (256ull << 20)) continue; // Not the small BAR window
					free = std::max(free, static_cast<int64_t>(budget.heapBudget[h]) - static_cast<int64_t>(budget.heapUsage[h]));
				}
				if (videoMemoryLimit > 0) { // (The system keeps about a tenth for itself)
					free = std::min(free, videoMemoryLimit / 10 * 9 - GetVideoMemoryUsed());
				}
				return free;
			}

			int64_t VulkanRHI::GetVideoMemoryUsed() const {
				if (!memoryBudget) return -1;
				VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
				VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
				properties.pNext = &budget;
				vkGetPhysicalDeviceMemoryProperties2(physicalDevice, &properties);
				int64_t used = 0;
				for (uint32_t h = 0; h < properties.memoryProperties.memoryHeapCount; h++) {
					if (properties.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT) used += static_cast<int64_t>(budget.heapUsage[h]);
				}
				return used;
			}

			float VulkanRHI::GetSceneMemory(const std::string& scene, int quality, int resolution, int part) {
				if (!sceneMemoryRead) {
					sceneMemoryRead = true;
					try {
						std::ifstream in(std::filesystem::path(Fox::Core::Project::Resolve("Settings/VideoMemory.json")));
						if (in) {
							const nlohmann::json j = nlohmann::json::parse(in);
							for (const auto& [name, value] : j.items()) {
								if (!value.contains("world")) continue; // Of an older version: measured again
								SceneMemory& memory = sceneMemory[name];
								memory.rest = value.value("world", 0.0f);
								for (int q = 0; q < static_cast<int>(Managers::TextureQuality::Count); q++) {
									memory.textures[q] = value.at("textures").value(Managers::TextureQualityName(static_cast<Managers::TextureQuality>(q)), 0.0f);
								}
							}
						}
					}
					catch (const std::exception& e) {
						std::cout << "Settings/VideoMemory.json: " << e.what() << "\n";
					}
				}
				const auto it = sceneMemory.find(scene);
				if (it == sceneMemory.end() || quality < 0 || quality >= static_cast<int>(Managers::TextureQuality::Count)) {
					return -1.0f;
				}
				// (Past their share of the memory textures are halved: FitTexturesToMemory)
				const float share = static_cast<float>(static_cast<double>(gpuMemory >> 20) * textureShare);
				const float textures = std::min(it->second.textures[quality], share);
				if (part == 1) {
					return textures;
				}
				const RayTracing::UpscalingMode mode = resolution < 0 ? upscalingMode
					: static_cast<RayTracing::UpscalingMode>(std::max(static_cast<int>(RayTracing::UpscalingMode::Count) - 1 - resolution, 0));
				const float all = textures + it->second.rest + static_cast<float>(RenderImageBytesAt(mode) >> 20);
				if (part == 2) { // Does it fit, nothing made smaller for it?
					return all <= GraphicsControl(14, 0.0f) && it->second.textures[quality] <= static_cast<float>(static_cast<double>(gpuMemory >> 20) * DEFAULT_TEXTURE_SHARE) ? 1.0f : 0.0f;
				}
				return all;
			}

			void VulkanRHI::MeasureSceneMemory() {
				if (!raytracingScene->HasTexturedWorld() || raytracingScene->IsSwitchingScene()) {
					measuredScene.clear();
					return;
				}
				// Once it has been there for a while: its pictures are loaded as they are first shown
				const auto now = std::chrono::steady_clock::now();
				const std::string& scene = raytracingScene->GetScenePath();
				if (scene != measuredScene || raytracingScene->IsPlaying() != measuredPlaying || texturesShort || textureLimitChanged) {
					measuredScene = scene;
					measuredPlaying = raytracingScene->IsPlaying();
					sceneMeasured = false;
					measureAt = now + std::chrono::seconds(8);
				}
				if (sceneMeasured || now < measureAt || scene.empty()) {
					return;
				}
				sceneMeasured = true;
				// With another world's textures still loaded it would count them too (the editor's starter scene has next to none)
				if (worldSeen != scene) {
					worldSeen = worldBytes < (128ull << 20) ? scene : std::string("*");
				}
				worldBytes = Managers::TextureManager::Get().GetBindlessTextureBytes();
				if (worldSeen != scene || !measuredPlaying || !sceneMemoryRead) { // (Not read: nobody has asked)
					return;
				}
				const int64_t used = GetVideoMemoryUsed();
				if (used < 0) {
					return;
				}
				const auto& textures = Managers::TextureManager::Get();
				SceneMemory memory;
				memory.rest = std::round(static_cast<float>((used - static_cast<int64_t>(textures.GetBindlessTextureBytes()) - RenderImageBytes()) / 1048576.0));
				for (int q = 0; q < static_cast<int>(Managers::TextureQuality::Count); q++) {
					memory.textures[q] = std::round(static_cast<float>(textures.BytesAtQuality(static_cast<Managers::TextureQuality>(q)) / 1048576.0));
				}
				const auto known = sceneMemory.find(scene);
				if (known != sceneMemory.end()) {
					float change = std::abs(known->second.rest - memory.rest);
					for (int q = 0; q < static_cast<int>(Managers::TextureQuality::Count); q++) change = std::max(change, std::abs(known->second.textures[q] - memory.textures[q]));
					if (change < 64.0f) {
						return; // As it was, nearly
					}
				}
				sceneMemory[scene] = memory;
				try {
					nlohmann::json j = nlohmann::json::object();
					for (const auto& [name, m] : sceneMemory) {
						for (int q = 0; q < static_cast<int>(Managers::TextureQuality::Count); q++) {
							j[name]["textures"][Managers::TextureQualityName(static_cast<Managers::TextureQuality>(q))] = m.textures[q];
						}
						j[name]["world"] = m.rest;
					}
					std::filesystem::create_directories("Settings");
					std::ofstream("Settings/VideoMemory.json") << j.dump(2) << "\n";
				}
				catch (const std::exception& e) {
					std::cout << "Settings/VideoMemory.json: " << e.what() << "\n";
				}
			}

			void VulkanRHI::SetTextureQuality(Managers::TextureQuality quality) {
				if (quality == textureQuality) {
					return;
				}
				textureQuality = quality;
				Managers::TextureManager::Get().SetSizeLimit(Managers::TextureQualityLimit(quality));
				textureLimitChanged = true;
				texturesShort = true;
				SaveRenderSettings();
				std::cout << "Texture quality: " << Managers::TextureQualityName(quality) << "\n";
			}

			const char* VulkanRHI::PipelineName(RenderPipeline pipeline) {
				return pipeline == RenderPipeline::Hybrid ? "Hybrid Path Tracer" : "Real-time path-tracing";
			}

			void VulkanRHI::SetRenderPipeline(RenderPipeline pipeline) {
				renderPipeline = pipeline;
				SaveRenderSettings();
				ResetHistory();
				std::cout << "Render pipeline: " << PipelineName(renderPipeline) << "\n";
				UpdateWindowTitle(0.0f);
			}

			void VulkanRHI::EnsureHybrid() {
if (!gbuffer) {
					return;
				}
				if (!hybrid) {
					hybrid = std::make_unique<RayTracing::HybridRasterPass>(device, physicalDevice, deviceContext.setupCommandPool, graphicsQueue,
						Managers::DescriptorManager::Get().GetDescriptorSet(Managers::Descriptor::BINDLESS_TEXTURES)->GetLayout().Get(),
						config.MAX_FRAMES_IN_FLIGHT);
					hybridVersion = 0;
				}
				hybrid->Resize(gbuffer->extent);
			}

			void VulkanRHI::WriteHybridDescriptors(VkDescriptorSet set) {
				EnsureHybrid();
				// Not before the denoisers have their images (start-up): SelectDenoiser writes it then
				if (!hybrid || denoisers.empty() || !denoisersSized) {
					return;
				}
				VkDescriptorImageInfo visibility{ VK_NULL_HANDLE, hybrid->GetVisibilityView(), VK_IMAGE_LAYOUT_GENERAL };
				VkDescriptorBufferInfo draws{ hybrid->GetDrawInfos(), 0, VK_WHOLE_SIZE };
				VkDescriptorBufferInfo instances{ hybrid->GetInstances(), 0, VK_WHOLE_SIZE };
				VkDescriptorImageInfo previous{ hybrid->GetLinearSampler(), denoisers[activeDenoiser]->GetOutputView(), VK_IMAGE_LAYOUT_GENERAL };
				VkDescriptorImageInfo pyramid{ hybrid->GetPointSampler(), hybrid->GetDepthPyramidView(), VK_IMAGE_LAYOUT_GENERAL };
				VkWriteDescriptorSet writes[5];
				const uint32_t bindings[5] = { 16, 17, 18, 19, 20 };
				const VkDescriptorType types[5] = { VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
					VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER };
				for (int i = 0; i < 5; i++) {
					writes[i] = { VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET };
					writes[i].dstSet = set;
					writes[i].dstBinding = bindings[i];
					writes[i].descriptorCount = 1;
					writes[i].descriptorType = types[i];
				}
				writes[0].pImageInfo = &visibility;
				writes[1].pBufferInfo = &draws;
				writes[2].pBufferInfo = &instances;
				writes[3].pImageInfo = &previous;
				writes[4].pImageInfo = &pyramid;
				vkUpdateDescriptorSets(device, 5, writes, 0, nullptr);
			}

			void VulkanRHI::SetRenderPreset(RenderPreset newPreset) {
				preset = newPreset;
				HoldGameQuality();
				hotLevel = 0; // From the top
				hotTime = coolTime = gpuLoad = 0.0f;
				hotPause = HOT_PAUSE;
				coolWait = 30.0f;
				wentBack = false;
				SaveRenderSettings();
				const PresetSettings settings = CurrentSettings();
				ApplyPresetSettings(settings);
				std::cout << "Render preset: " << PresetName(preset) << (preset == RenderPreset::Auto ? std::string(" (") + PresetName(EffectivePreset()) + ")" : "")
					<< " - " << settings.bounces << " bounces";
				if (settings.frameCap > 0.0f) std::cout << ", " << settings.frameCap << " fps at most";
				std::cout << (settings.windLevelOfDetail ? ", wind level of detail" : "") << "\n";
				// Its resolution, instead of one picked by hand
				SetUpscalingMode(settings.upscaling);
				upscalingModeChosenByUser = false;
				UpdateWindowTitle(0.0f);
			}

			void VulkanRHI::HoldGameQuality() {
				if (gameQualityActive) { // Picked by hand while the game plays: seen until it stops
					gameQualityActive = false;
					gameQualityHeld = true;
					ApplyPresetSettings(CurrentSettings());
				}
			}

			void VulkanRHI::WaitForFrameCap() {
				const auto now = std::chrono::steady_clock::now();
				if (frameCap > 0.0f && lastFrameStart.time_since_epoch().count() != 0) {
					const auto target = lastFrameStart + std::chrono::duration_cast<std::chrono::steady_clock::duration>(std::chrono::duration<double>(1.0 / frameCap));
					// Sleep most of the way (the timer is coarse), then spin the last bit
					static const bool fineTimer = timeBeginPeriod(1) == 0; // 1 ms sleeps
					(void)fineTimer;
					if (target - now > std::chrono::milliseconds(2)) {
						std::this_thread::sleep_for(target - now - std::chrono::milliseconds(2));
					}
					while (std::chrono::steady_clock::now() < target) {
						std::this_thread::yield();
					}
					lastFrameStart = std::max(target, now);
					return;
				}
				lastFrameStart = now;
			}

			void VulkanRHI::SetUpscalingMode(RayTracing::UpscalingMode mode) {
				// The G-buffer and the denoisers' images are about to be replaced
				vkDeviceWaitIdle(device);

				HoldGameQuality();
				upscalingMode = mode;
				upscalingModeChosenByUser = true;

				CreateRenderTargets();

				std::cout << "Upscaling: " << RayTracing::UpscalingModeName(upscalingMode) << " (" << gbuffer->extent.width << "x" << gbuffer->extent.height
					<< " -> " << capabilities.currentExtent.width << "x" << capabilities.currentExtent.height << ")\n";
			}

			void VulkanRHI::WriteSceneDescriptors(FrameResource& frameResource) {
				auto& textureManager = Managers::TextureManager::Get();
				VkAccelerationStructureKHR tlas = raytracingScene->GetTLAS();

				auto& set = frameResource.perFrameDescriptorSet;
				set->ClearWrites();
				set->Reserve(17);
				set->SetAccelerationStructure(0, tlas);
				set->SetStorageImage(1, gbuffer->radiance->GetView());
				set->SetStorageImage(8, gbuffer->albedo->GetView());
				set->SetStorageImage(9, gbuffer->normalDepth->GetView());
				set->SetStorageImage(10, gbuffer->motion->GetView());
				set->SetStorageImage(11, gbuffer->specular->GetView());
				set->SetStorageBuffer(12, textureManager.environmentSamplingTable->GetBufferUnique());
				set->SetConstantBuffer(2, frameResource.camUBO);
				set->SetStorageBuffer(3, raytracingScene->vertexSSBO->GetBufferUnique());
				set->SetStorageBuffer(4, raytracingScene->indexSSBO->GetBufferUnique());
				set->SetStorageBuffer(5, raytracingScene->submeshSSBO->GetBufferUnique());
				set->SetStorageBuffer(6, raytracingScene->materialsSSBO->GetBufferUnique());
				set->SetStorageBuffer(7, raytracingScene->lightsSSBO->GetBufferUnique());
				set->SetStorageBuffer(13, raytracingScene->instanceMotionSSBO->GetBufferUnique());
				set->SetStorageBuffer(14, pickBuffer);
				set->SetStorageBuffer(15, raytracingScene->previousPositionsSSBO->GetBufferUnique());
				set->SetStorageBuffer(21, raytracingScene->decalsSSBO->GetBufferUnique());
				set->Update();
				WriteHybridDescriptors(set->Get());
			}

			void VulkanRHI::CreateFrameDescriptors() {
				auto& descriptorManager = Managers::DescriptorManager::Get();
				auto& textureManager = Managers::TextureManager::Get();

				// Set 0: scene data, one copy per frame in flight because the camera buffer changes every frame.
				VkAccelerationStructureKHR tlas = raytracingScene->GetTLAS();

				for (auto& frameResource : frameResources) {
					frameResource->perFrameDescriptorSet = std::make_unique<DescriptorSet>(
						descriptorManager.GetDescriptorSet(Managers::Descriptor::RAY_TRACING)->AllocateSet());

					WriteSceneDescriptors(*frameResource);
				}

				// Set 1: environment settings + every texture referenced by the scene's materials.
				textureManager.bindlessTextureDescriptorSet = std::make_unique<DescriptorSet>(
					descriptorManager.GetDescriptorSet(Managers::Descriptor::BINDLESS_TEXTURES)->AllocateSet({ Managers::TextureManager::MAX_BINDLESS_TEXTURES }));

				auto& bindlessSet = textureManager.bindlessTextureDescriptorSet;

				uint32_t textureIndex = 0;
				for (const auto& texture : textureManager.GetBindlessTextureArray()) {
					bindlessSet->SetBindlessTexture(1, textureIndex++, texture.get());
				}

				bindlessSet->SetConstantBuffer(0, textureManager.environmentUBO);
				bindlessSet->Update();

				textureManager.UpdateEnvironment();
			}

			void VulkanRHI::BindGBuffer() {
				for (auto& frameResource : frameResources) {
					auto& set = frameResource->perFrameDescriptorSet;
					set->ClearWrites();
					set->Reserve(5);
					set->SetStorageImage(1, gbuffer->radiance->GetView());
					set->SetStorageImage(8, gbuffer->albedo->GetView());
					set->SetStorageImage(9, gbuffer->normalDepth->GetView());
					set->SetStorageImage(10, gbuffer->motion->GetView());
					set->SetStorageImage(11, gbuffer->specular->GetView());
					set->Update();
				}

				// A denoiser that cannot work at this size (DLSS: its feature is made here, and the driver can refuse it,
				// an old driver always, a short-of-memory one now and then) stays in the list but stands aside: another
				// one shows the image, and it is tried again at the next resize or when picked again
				const size_t active = MakeDenoiserFrom(chosenDenoiser);
				denoisersSized = true;
				if (active != chosenDenoiser) {
					std::cout << denoisers[active]->GetName() << " stands in for " << denoisers[chosenDenoiser]->GetName()
						<< " (it is tried again when the resolution or upscaling changes, or when it is picked)\n";
				}
				ActivateDenoiser(active);
			}

			bool VulkanRHI::TryResizeDenoiser(size_t index) {
				try {
					denoisers[index]->Resize(*gbuffer, RayTracing::OutputSettings{ ImageExtent(), upscalingMode });
					denoiserUnavailable[index] = false;
					return true;
				}
				catch (const std::exception& e) {
					std::cout << denoisers[index]->GetName() << " is not available at " << gbuffer->extent.width << "x" << gbuffer->extent.height
						<< " -> " << ImageExtent().width << "x" << ImageExtent().height << ": " << e.what() << "\n";
					denoiserUnavailable[index] = true;
					return false;
				}
			}

			size_t VulkanRHI::MakeDenoiserFrom(size_t index) {
				// Only the one in use has images: together they took several times as much
				denoisersSized = false;
				for (size_t i = 0; i < denoisers.size(); i++) {
					if (i != index % denoisers.size()) denoisers[i]->Release();
				}
				denoiserUnavailable.assign(denoisers.size(), false);
				for (size_t step = 0; step < denoisers.size(); step++) {
					const size_t i = (index + step) % denoisers.size();
					if (TryResizeDenoiser(i)) {
						return i;
					}
					denoisers[i]->Release();
				}
				throw std::runtime_error("No denoiser can work at this resolution");
			}

			void VulkanRHI::SelectDenoiser(size_t index) {
				chosenDenoiser = index % denoisers.size();
				if (!denoisersSized) {
					return; // Start-up: BindGBuffer activates it once it has its images
				}
				vkDeviceWaitIdle(device); // The images of the one in use are given back
				const size_t active = MakeDenoiserFrom(chosenDenoiser);
				denoisersSized = true;
				ActivateDenoiser(active);
			}

			void VulkanRHI::ActivateDenoiser(size_t index) {
				// The tone mapping descriptor set is about to change, no frame may still be using it
				vkDeviceWaitIdle(device);

				activeDenoiser = index % denoisers.size();
				RayTracing::Denoiser& denoiser = *denoisers[activeDenoiser];

				postProcessor->SetInput(denoiser.GetOutputView(), VK_IMAGE_LAYOUT_GENERAL);
				if (gbuffer) {
					postProcessor->SetNormalInput(gbuffer->normalDepth->GetView(), gbuffer->albedo->GetView());
					outlines->SetDepthInput(gbuffer->normalDepth->GetView());
				}
				ResetHistory();
				// The hybrid path tracer's screen traces read the denoised image of the previous frame (and the raster's
				// images are new after a resize)
				for (auto& frameResource : frameResources) {
					if (frameResource->perFrameDescriptorSet) { // Not before the scene's descriptors are made
						WriteHybridDescriptors(frameResource->perFrameDescriptorSet->Get());
					}
				}

				std::cout << "Denoiser: " << denoiser.GetName() << "\n";
				UpdateWindowTitle(0.0f);
			}

			void VulkanRHI::UpdateWindowTitle(float deltaTime) {
				// Average the frame rate over half a second so the number is readable
				titleTimer += deltaTime;
				titleFrames++;

				if (deltaTime > 0.0f && titleTimer < 0.5f) {
					return;
				}
				// A published game: its name only
				if (const Fox::Platform::GameConfig& game = Fox::Platform::GetGameConfig(); game.enabled) {
					SDL_SetWindowTitle(static_cast<SDL_Window*>(config.windowHandle), game.name.c_str());
					titleTimer = 0.0f;
					titleFrames = 0;
					return;
				}

				std::ostringstream title;
				title << FOX_ENGINE_NAME " " FOX_ENGINE_VERSION_STRING " - " << (renderPipeline == RenderPipeline::Hybrid ? "Hybrid - " : "") << denoisers[activeDenoiser]->GetName()
					<< " - " << RayTracing::UpscalingModeName(upscalingMode)
					<< " " << gbuffer->extent.width << "x" << gbuffer->extent.height << " - " << samplesPerPixel << " spp";
				auto& cameraManager = raytracingScene->GetCameraManager();
				if (cameraManager.IsPlaying() && cameraManager.ActivePath()) {
					title << std::fixed << std::setprecision(1) << " - PATH " << cameraManager.ActivePath()->name << " "
						<< cameraManager.GetTime() << " / " << cameraManager.ActivePath()->Duration() << " s";
					title.unsetf(std::ios::fixed);
				}
				if (editMode) {
					const auto selected = gizmo.GetSelected();
					const auto& graph = raytracingScene->GetSceneGraph();
					title << " - EDIT " << Fox::Editor::TransformGizmo::ModeName(gizmo.GetMode()) << ": "
						<< (graph.IsValid(selected) ? graph.GetName(selected) : std::string("click an object"));
				}
				if (titleTimer > 0.0f) {
					title << " - " << static_cast<int>(std::round(titleFrames / titleTimer)) << " fps" << (vsync ? "" : " (vsync off)");
				}
				if (raytracingScene->HasClusterMeshes()) {
					// Trees' level of detail: distinct clusters built this frame, and clusters traced over all instances
					const auto lod = raytracingScene->GetClusterLodStats();
					title << " - trees " << lod.instances << ": " << lod.clustersBuilt << " clusters built, " << lod.clustersSelected << " traced";
				}

				// The frame rate is capped by vsync; the GPU time shows the actual cost and headroom
				if (profiler && profiler->GetFrameMilliseconds() > 0.0f) {
					title << std::fixed << std::setprecision(1) << " - GPU " << profiler->GetFrameMilliseconds() << " ms (" << profiler->GetSectionSummary() << ")";

					// Also on the console every few seconds, for logs and benchmarks
					consoleTimer += titleTimer;
					if (consoleTimer >= 2.0f) {
						consoleTimer = 0.0f;
						std::cout << "[GPU] " << profiler->GetFrameMilliseconds() << " ms: " << profiler->GetSectionSummary()
							<< " (" << gbuffer->extent.width << "x" << gbuffer->extent.height << " -> "
							<< capabilities.currentExtent.width << "x" << capabilities.currentExtent.height << ", "
							<< denoisers[activeDenoiser]->GetName() << ", " << samplesPerPixel << " spp)\n";
							if (renderPipeline == RenderPipeline::Hybrid && hybrid) {
								const auto& raster = hybrid->GetStats();
								std::cout << "[Hybrid] " << raster.triangles << " triangles rasterized, clusters: " << raster.drawsPhase1 << " + "
									<< raster.drawsPhase2 << " drawn of " << raster.clustersTested << " tested (" << raster.clustersOutside << " outside the view, "
									<< raster.clustersOccluded << " hidden last frame), " << raster.instancesVisible << " instances in view"
									<< (raster.overflow ? ", " + std::to_string(raster.overflow) + " did not fit" : std::string())
									<< "; opaque " << raster.listDraws[0] << " clusters " << raster.listTriangles[0] << " triangles, alpha tested " << raster.listDraws[1]
									<< " clusters " << raster.listTriangles[1] << " triangles; " << raster.softwareTriangles << " triangles in software\n";
							}
							std::cout.unsetf(std::ios::floatfield);
					}
				}

				SDL_SetWindowTitle(static_cast<SDL_Window*>(config.windowHandle), title.str().c_str());

				titleTimer = 0.0f;
				titleFrames = 0;
			}

			glm::vec2 VulkanRHI::NextJitter() const {
				switch (denoisers[activeDenoiser]->GetJitterMode()) {
				case RayTracing::JitterMode::Random:
					// Scrambled Halton: effectively random, but covers the pixel evenly over time
					return glm::vec2(RadicalInverse(frameCounter + 1, 2), RadicalInverse(frameCounter + 1, 3)) - 0.5f;
				case RayTracing::JitterMode::Halton: {
					// Short repeating sequence, as temporal upscalers expect: 8 positions for each pixel of the image a
					// rendered one covers (72 at DLSS Ultra Performance). Too few leave some of the image's pixels
					// without samples, which shows as a woven pattern.
					uint32_t phases = 32;
					if (gbuffer && gbuffer->extent.height > 0) {
						const float scale = static_cast<float>(ImageExtent().height) / static_cast<float>(gbuffer->extent.height);
						phases = std::max(phases, static_cast<uint32_t>(std::ceil(8.0f * scale * scale)));
					}
					const uint32_t phase = static_cast<uint32_t>(frameCounter % phases) + 1;
					return glm::vec2(RadicalInverse(phase, 2), RadicalInverse(phase, 3)) - 0.5f;
				}
				default:
					return glm::vec2(0.0f);
				}
			}

			// ------------------------------------------------------------------------------------
			// Frame
			// ------------------------------------------------------------------------------------

			namespace {
				// Where each frame's CPU time goes (CpuTime); with FOX_CPU_PROFILE=1 also on the console every 2 seconds
				struct CpuProfile {
					std::vector<std::pair<const char*, float>> averages; // Milliseconds, over the last 20 frames or so
					bool enabled = SDL_getenv("FOX_CPU_PROFILE") != nullptr;
					std::chrono::steady_clock::time_point last{};
					std::vector<std::pair<const char*, double>> sections;
					size_t next = 0;
					uint32_t frames = 0;
					double elapsed = 0.0;
					double frameStart = 0.0, worst = 0.0; // The longest frame of the 2 seconds (a hitch)
					void Begin() {
						// From the last frame's end: "cap" also holds the event loop between frames
						if (last.time_since_epoch().count() == 0) last = std::chrono::steady_clock::now();
						next = 0;
					}
					void Mark(const char* name) {
						const auto now = std::chrono::steady_clock::now();
						const double ms = std::chrono::duration<double, std::milli>(now - last).count();
						last = now;
						if (next == sections.size()) {
							sections.push_back({ name, 0.0 });
							averages.push_back({ name, static_cast<float>(ms) });
						}
						averages[next].second += (static_cast<float>(ms) - averages[next].second) * 0.05f;
						sections[next++].second += ms;
						elapsed += ms;
					}
					void End() {
						if (!enabled) {
							return;
						}
						frames++;
						worst = std::max(worst, elapsed - frameStart);
						frameStart = elapsed;
						if (elapsed < 2000.0) return;
						std::cout << "[CPU] " << frames * 1000.0 / elapsed << " fps, longest frame " << worst << " ms:";
						for (auto& section : sections) {
							std::cout << " " << section.first << " " << section.second / frames;
							section.second = 0.0;
						}
						std::cout << " ms\n";
						frames = 0;
						elapsed = 0.0;
						frameStart = 0.0;
						worst = 0.0;
					}
				};
				CpuProfile cpuProfile;
			}

			float VulkanRHI::CpuTime(const std::string& section) const {
				float sum = 0.0f;
				for (const auto& [name, milliseconds] : cpuProfile.averages) {
					// Waiting, not working: the frame cap, the GPU, and the swapchain's image (with vsync)
					const bool waits = std::strcmp(name, "cap") == 0 || std::strcmp(name, "gpu wait") == 0 || std::strcmp(name, "present") == 0;
					if (section == "frame" || (section.empty() ? !waits : section == name)) {
						sum += milliseconds;
					}
				}
				return sum;
			}

			void VulkanRHI::Render(float deltaTime) {
				// Nothing to draw into while the window is minimized: it is looked at again until it is restored (nothing
				// else says when), resting in between rather than keeping a core busy
				if (capabilities.currentExtent.width == 0 || capabilities.currentExtent.height == 0) {
					Resize(0, 0);
					if (capabilities.currentExtent.width == 0 || capabilities.currentExtent.height == 0) {
						std::this_thread::sleep_for(std::chrono::milliseconds(20));
						return;
					}
				}

				// A published game plays from its first frame
				if (Fox::Platform::GetGameConfig().enabled && !gameStarted) {
					gameStarted = true;
					TogglePlay();
				}

				// The preset's frame cap: less heat on a laptop, so it keeps its clocks up
				cpuProfile.Begin();
				WaitForFrameCap();
				cpuProfile.Mark("cap");

				// Menu commands of the previous frame that replace rendering resources (as their keys do)
				RunDeferredCommands();
				UpdateGameQuality(); // Play started or stopped, or its settings menu
				UpdateBatteryMode(); // The charger plugged in, or out
				UpdateHotMode(deltaTime);

				HandleCameraInput(deltaTime);
				UpdateWindowTitle(deltaTime);
				cpuHistory[cpuHistoryNext] = deltaTime * 1000.0f;
				cpuHistoryNext = (cpuHistoryNext + 1) % cpuHistory.size();

				FrameResource& frameResource = *frameResources[currentFrame];

				// Block until the GPU has finished the work that last used this frame slot
				cpuProfile.Mark("start");
				frameResource.renderFence->Wait();
				cpuProfile.Mark("gpu wait");
				profiler->ReadResults(currentFrame);
				raytracingScene->ReadClusterLodStats(currentFrame);
				if (hybrid) {
					hybrid->ReadStats(currentFrame);
				}
				ReadPickResult(currentFrame);

				// An AI agent's tool calls (Window > AI Agent (MCP)), before the windows: what they change is rebuilt below
				UpdateMcp(deltaTime);

				// Editor windows, and what they changed in the scene
				BuildUserInterface();
				cpuProfile.Mark("ui");
				// A game UI with buttons frees the pointer to click them; without, the mouse looks around again
				// (or a script keeps it free: click to move)
				uiPointer = !editMode && (Fox::UI::ButtonsShown() || (raytracingScene && raytracingScene->GetScriptInput().pointerFree));
				if (inputManager && !editMode) {
					inputManager->SetRelativeMode(!uiPointer);
				}
				UpdateMouseCursor();
				ApplySceneChanges();
				cpuProfile.Mark("scene changes");

				// Terrain brush strokes, and what they changed on its way to the GPU
				const bool ctrl = inputManager && (inputManager->IsKeyDown(SDL_SCANCODE_LCTRL) || inputManager->IsKeyDown(SDL_SCANCODE_RCTRL));
				terrainEditor.Update(*raytracingScene, GizmoView(), MouseInDisplayPixels(), deltaTime, ctrl);
				// Paths: points dragged, routes and the ground made anew once the mouse is let go
				if (editMode) {
					pathEditor.Update(*raytracingScene, gizmo, GizmoView(), MouseInDisplayPixels(),
						(inputManager && inputManager->IsMouseDown(SDL_BUTTON_LEFT)) || (userInterface && ImGui::GetIO().MouseDown[0]));
				}
				// Mesh paint: Ctrl erases
				meshPainter.Update(*raytracingScene, GizmoView(), MouseInDisplayPixels(), ctrl);

				// Animation (wind in the trees); recorded into this frame by RecordFrameUpdate
				UpdateScriptInput();
				cpuProfile.Mark("tools");
				raytracingScene->Update(deltaTime);
				cpuProfile.Mark("scene update");
				FollowGameCamera();
				{
					auto& listener = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					raytracingScene->SetListener(listener->GetPosition(), listener->GetForward(), listener->GetUp());
				}
				// Entities moved, shown or hidden from the editor windows (the gizmos say so while dragging)
				sceneChanged = raytracingScene->TakeObjectsChanged() || sceneChanged;

				// The hybrid path tracer's clusters, made again when the scene's instances or structures changed
				if (renderPipeline == RenderPipeline::Hybrid && hybrid && hybridVersion != raytracingScene->GetRasterVersion()) {
					vkDeviceWaitIdle(device);
					const auto started = std::chrono::steady_clock::now();
					hybrid->Upload(raytracingScene->MakeRasterContent());
					hybridVersion = raytracingScene->GetRasterVersion();
					std::cout << "Hybrid path tracer: " << hybrid->GetStats().chunks << " clusters in "
						<< std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - started).count() << " ms\n";
				}

				frameResource.renderFence->Reset();
				frameResource.commandPool->Reset();

				// The frame is two submits. Path tracing and denoising, nearly all of the work, need no
				// swapchain image and start right away. Only tone mapping waits for the image: with vsync an
				// image is released at a display refresh, and waiting for it before tracing would leave the
				// trace a single refresh interval to finish in (any slower frame then misses a refresh).
				UpdateCameraUniforms(frameResource, deltaTime);
				cpuProfile.Mark("other");
				RecordTrace(frameResource);
				frameResource.commandList->Submit(graphicsQueue);
				cpuProfile.Mark("record");

				uint32_t imageIndex = 0;
				VkResult acquireResult = swapchain->AcquireNextImage(frameResource.imageAvailableSemaphore->Get(), imageIndex);
				if (acquireResult == VK_ERROR_OUT_OF_DATE_KHR) {
					// The fence was reset: signal it with an empty submit so the next Wait() returns
					frameResource.presentCommandList->Begin().End();
					frameResource.presentCommandList->Submit(graphicsQueue, VK_NULL_HANDLE, VK_NULL_HANDLE, frameResource.renderFence->Get());
					Resize(0, 0);
					return;
				}

				RecordToneMapping(frameResource, imageIndex);

				const VkSemaphore renderFinished = renderFinishedSemaphores[imageIndex]->Get();

				frameResource.presentCommandList->Submit(
					graphicsQueue,
					frameResource.imageAvailableSemaphore->Get(),
					renderFinished,
					frameResource.renderFence->Get());

				VkResult presentResult = Present(imageIndex, renderFinished);
				FinishScreenshots();
				cpuProfile.Mark("present");
				cpuProfile.End();

				currentFrame = (currentFrame + 1) % config.MAX_FRAMES_IN_FLIGHT;
				frameCounter++;

				if (presentResult == VK_ERROR_OUT_OF_DATE_KHR || presentResult == VK_SUBOPTIMAL_KHR) {
					Resize(0, 0);
				}
			}

			void VulkanRHI::HandleCameraInput(float deltaTime) {
				if (!inputManager) {
					return;
				}

				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				// Not while typing in a text field: W A S D R F are letters there
				const bool typing = userInterface && ImGui::GetIO().WantTextInput;
				auto key = [this, typing](SDL_Scancode code) { return !typing && inputManager->IsKeyDown(code) ? 1.0f : 0.0f; };
				const glm::vec3 move(
					key(SDL_SCANCODE_D) - key(SDL_SCANCODE_A),
					key(SDL_SCANCODE_R) - key(SDL_SCANCODE_F),
					key(SDL_SCANCODE_W) - key(SDL_SCANCODE_S));

				if (LooksThroughGameCamera()) {
					return; // The game's camera places it (FollowGameCamera)
				}

				// Flying to an entity (FocusOn): eased, and given up as soon as the camera is steered
				if (focus.active) {
					if (glm::dot(move, move) > 0.0f) {
						focus.active = false;
					}
					else {
						focus.time += deltaTime;
						const float t = glm::clamp(focus.time / 0.45f, 0.0f, 1.0f);
						const float eased = t * t * (3.0f - 2.0f * t);
						camera->SetPosition(glm::mix(focus.fromPosition, focus.toPosition, eased));
						camera->SetCameraTarget(glm::mix(focus.fromTarget, focus.toTarget, eased));
						focus.active = t < 1.0f;
						return;
					}
				}

				// Free flight, or along the camera path while it plays
				auto& cameraManager = raytracingScene->GetCameraManager();
				const bool wasPlaying = cameraManager.IsPlaying();
				cameraManager.Update(deltaTime, move, *camera);
				if (wasPlaying && !cameraManager.IsPlaying()) {
					std::cout << "Camera path: finished\n";
					UpdateWindowTitle(0.0f);
				}
			}

			void VulkanRHI::UpdateCameraUniforms(FrameResource& frameResource, float deltaTime) {
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();

				CameraState current{};
				current.position = camera->GetPosition();
				current.forward = camera->GetForward();
				current.right = camera->GetRight();
				current.up = camera->GetUp();

				// Without usable history the previous camera is the current one: zero motion
				const CameraState previous = resetHistory ? current : previousCamera;

				// The path tracer renders at the G-buffer's resolution, which may be below the display's
				const VkExtent2D extent = gbuffer->extent;
				const glm::vec2 jitter = NextJitter();

				CameraUBO cam{};
				cam.camPos = current.position;
				cam.camForward = current.forward;
				cam.camRight = current.right;
				cam.camUp = current.up;
				cam.prevCamPos = previous.position;
				cam.prevCamForward = previous.forward;
				cam.prevCamRight = previous.right;
				cam.prevCamUp = previous.up;
				cam.resolution = glm::vec2(extent.width, extent.height);
				cam.jitter = jitter;
				cam.frameIndex = frameCounter;
				cam.lightCount = raytracingScene->GetLightCount();
				cam.tanHalfFov = std::tan(camera->GetFov() * 0.5f);
				cam.samplesPerPixel = samplesPerPixel;
				// Temporal upscalers need every path of a pixel at the reported sub-pixel position
				cam.jitterAllSamples = denoisers[activeDenoiser]->GetJitterMode() == RayTracing::JitterMode::Halton ? 1u : 0u;
				cam.gbufferFollowsReflections = denoisers[activeDenoiser]->WantsReflectedSurfaces() ? 1u : 0u;

				// Object picking: the pixel under the mouse, in render resolution
				cam.pickPixel = glm::ivec2(-1, -1);
				cam.pickSlot = currentFrame;
				shaderTime += deltaTime;
				cam.time = raytracingScene->GetAnimationTime();
				cam.maxBounces = maxBounces;
				cam.wetness = raytracingScene->GetWetness();
				cam.hybrid = renderPipeline == RenderPipeline::Hybrid && hybrid ? 1u : 0u;
				cam.screenTraces = cam.hybrid && screenTraces ? 1u : 0u;
				cam.nearPlane = camera->GetNearPlane();
				cam.historyValid = resetHistory ? 0u : 1u;
				raytracingScene->FillVolumeConstants(cam);
				cam.cloudShape.y = (gameQualityActive ? gameQuality.detailedWater : highQualityWater) ? 1.0f : 0.0f;
				if (pickRequested) {
					const glm::vec2 display(capabilities.currentExtent.width, capabilities.currentExtent.height);
					cam.pickPixel = glm::ivec2(pickMouse / display * glm::vec2(extent.width, extent.height));
					pickPending[currentFrame] = true;
					pickPurposes[currentFrame] = pickPurpose;
					pickRequested = false;
					pickPurpose = PickPurpose::Select;
				}

				frameResource.camUBO->Update(cam);

				// What the denoiser needs to know about this frame
				denoiserFrame = RayTracing::DenoiserFrameInfo{};
				denoiserFrame.frameIndex = frameCounter;
				denoiserFrame.resetHistory = resetHistory;
				// Moved objects also invalidate what accumulated (the other denoisers follow them with motion vectors)
				denoiserFrame.cameraMoved = current.position != previous.position || current.forward != previous.forward || sceneChanged;
				sceneChanged = false;
				denoiserFrame.jitter = jitter;
				denoiserFrame.verticalFov = camera->GetFov();
				denoiserFrame.nearPlane = camera->GetNearPlane();
				denoiserFrame.farPlane = camera->GetFarPlane();
				denoiserFrame.view = glm::lookAt(current.position, current.position + current.forward, current.up);
				denoiserFrame.projection = glm::perspective(camera->GetFov(), static_cast<float>(extent.width) / static_cast<float>(extent.height), camera->GetNearPlane(), camera->GetFarPlane());
				denoiserFrame.aspectRatio = static_cast<float>(extent.width) / static_cast<float>(extent.height);
				denoiserFrame.deltaTime = deltaTime;

				previousCamera = current;
				resetHistory = false;
			}

			void VulkanRHI::RecordTrace(FrameResource& frameResource) {
				auto& pipelineManager = Managers::PipelineManager::Get();
				auto& raytracingPipeline = pipelineManager.GetRayTracingPipeline(Managers::RayTracingPipelineCategory::MAIN_RAYTRACING_PIPELINE);
				VkPipelineLayout raytracingPipelineLayout = pipelineManager.GetRayTracingPipelineLayout(Managers::RayTracingPipelineCategory::MAIN_RAYTRACING_PIPELINE)->Get();

				const VkExtent2D renderExtent = gbuffer->extent;
				const VkPipelineBindPoint rayTracing = VK_PIPELINE_BIND_POINT_RAY_TRACING_KHR;
				const VkAccessFlags readWrite = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;

				// The G-buffer and all denoiser images stay in VK_IMAGE_LAYOUT_GENERAL, so the stages
				// of the frame only need to be ordered with memory barriers.
				CommandList& commandList = *frameResource.commandList;

				commandList.Begin();

				// Trees' level of detail is chosen for this view: errors in pixels of the rendered image (before
				// upscaling; Nanite's measure too). Detail finer than a rendered pixel is mostly lost to the upscaler,
				// and costs: in Performance mode, pixels of the displayed image picked about 4 times the clusters.
				{
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					const uint32_t renderHeight = gbuffer ? gbuffer->extent.height : capabilities.currentExtent.height;
					const float pixelScale = static_cast<float>(std::max(renderHeight, 1u)) / (2.0f * std::tan(camera->GetFov() * 0.5f));
					raytracingScene->SetClusterLodView(camera->GetPosition(), pixelScale);
					raytracingScene->SetRasterLodScale(0.0f); // The hybrid raster's pixels are the same rendered pixels: the same cut
					// Billboards and the screen's 3D text, for this frame's camera (no lag behind it)
					raytracingScene->SetViewCamera(camera->GetPosition(), camera->GetForward(), camera->GetUp(), camera->GetFov(),
						static_cast<float>(capabilities.currentExtent.width) / std::max(static_cast<float>(capabilities.currentExtent.height), 1.0f));
					raytracingScene->UpdateViewObjects();
					// The preset's (the scene may be newer than the settings)
					raytracingScene->SetWindLevelOfDetail(CurrentSettings().windLevelOfDetail);
				}

				// Objects moved since the last frame: acceleration structure, lights, motion (timed as "scene": skinning,
				// the trees' cluster structures and the top level build)
				profiler->BeginFrame(commandList, currentFrame);
				raytracingScene->RecordFrameUpdate(commandList.Get(), currentFrame, [&](const char* name) {
					profiler->Mark(commandList, name, std::strcmp(name, Fox::Scene::RayTracing::RayTracingScene::PREVIOUS_FRAME_MARK) == 0);
				});
				profiler->Mark(commandList, "scene");

				// The hybrid path tracer: the first hits rasterized (cluster culling, visibility buffer, depth pyramid)
				if (renderPipeline == RenderPipeline::Hybrid && hybrid) {
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					RayTracing::HybridRasterPass::FrameInput input;
					input.tlasInstances = raytracingScene->GetFrameInstances(input.tlasInstancesWritten);
					input.instanceCount = raytracingScene->GetInstanceCount();
					input.instanceMotion = raytracingScene->instanceMotionSSBO->GetBuffer().Get();
					input.submeshes = raytracingScene->submeshSSBO->GetBuffer().Get();
					input.vertices = raytracingScene->vertexSSBO->GetBuffer().Get();
					input.indices = raytracingScene->indexSSBO->GetBuffer().Get();
					input.materials = raytracingScene->materialsSSBO->GetBuffer().Get();
					raytracingScene->GetClusterSelection(currentFrame, input.clusterInstances, input.clusterCounts, input.clusterSelected, input.clusterInstanceCount,
						input.lodClusters);
					// Nanite style: the trees' clusters picked for the raster's own pixels (the rays' cut is for the display's)
					input.lodPixelScale = rasterLod ? static_cast<float>(renderExtent.height) / (2.0f * input.view.tanHalfFov) : 0.0f;
					input.softwareLimit = softwareRaster ? 32.0f : 0.0f;
					input.view.position = previousCamera.position;
					input.view.forward = previousCamera.forward;
					input.view.right = previousCamera.right;
					input.view.up = previousCamera.up;
					input.view.tanHalfFov = std::tan(camera->GetFov() * 0.5f);
					input.view.aspect = static_cast<float>(renderExtent.width) / static_cast<float>(std::max(renderExtent.height, 1u));
					input.view.nearPlane = camera->GetNearPlane();
					input.view.jitter = denoiserFrame.jitter;
					input.resetHistory = denoiserFrame.resetHistory;
					input.occlusionCulling = occlusionCulling;
					if (input.tlasInstances) {
						hybrid->Record(commandList.Get(), currentFrame, input, Managers::TextureManager::Get().bindlessTextureDescriptorSet->Get(),
							[&](const char* name) { profiler->Mark(commandList, name); });
					}
				}

				commandList
					// 1. Path trace into the G-buffer. The previous frame may still be reading these images.
					.MemoryBarrier(
						VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT, VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR,
						readWrite, VK_ACCESS_SHADER_WRITE_BIT)
					.BindPipeline(raytracingPipeline->GetPipeline(), rayTracing)
					.BindDescriptorSets(raytracingPipelineLayout, 0,
						{ frameResource.perFrameDescriptorSet->Get(), Managers::TextureManager::Get().bindlessTextureDescriptorSet->Get() },
						rayTracing);

				commandList.Raytrace(
					raytracingPipeline->GetRaygenRegion(),
					raytracingPipeline->GetMissRegion(),
					raytracingPipeline->GetHitRegion(),
					raytracingPipeline->GetCallableRegion(),
					renderExtent.width, renderExtent.height);

				profiler->Mark(commandList, "trace");

				// 2. Denoise
				commandList.MemoryBarrier(
					VK_PIPELINE_STAGE_RAY_TRACING_SHADER_BIT_KHR, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
					VK_ACCESS_SHADER_WRITE_BIT, readWrite);

				denoisers[activeDenoiser]->Denoise(commandList, denoiserFrame);

				profiler->Mark(commandList, "denoise");

				commandList.End();
			}

			void VulkanRHI::RecordToneMapping(FrameResource& frameResource, uint32_t imageIndex) {
				const VkExtent2D displayExtent = capabilities.currentExtent;
				CommandList& commandList = *frameResource.presentCommandList;

				// The time between the two submits: waiting for the display to release the image
				commandList.Begin();
				profiler->Mark(commandList, "wait", true);

				// 3. Tone map the denoised HDR image into the swapchain image
				commandList.MemoryBarrier(
					VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,
					VK_ACCESS_SHADER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT);

				// Also upscales the denoisers that output at render resolution (bilinear filtering)
				// Gizmos of the selected object, at display resolution on top of the image
				overlayVertices.clear();
				if (editMode && !screenshotHidesEditor && !Fox::UI::Editing::IsElement(*raytracingScene, gizmo.GetSelected())) {
					static_assert(sizeof(OverlayRenderer::Vertex) == sizeof(Fox::Editor::TransformGizmo::OverlayVertex), "Overlay vertex layouts differ");
					std::vector<Fox::Editor::TransformGizmo::OverlayVertex> gizmoVertices;
					gizmo.BuildOverlay(GizmoView(), raytracingScene->GetSceneGraph(), gizmoVertices);
					for (const auto& vertex : gizmoVertices) {
						overlayVertices.push_back({ vertex.position, vertex.color });
					}
				}

				{
					// The time of day: the sky's brightness and colour, and the image a little brighter at night
					const auto& daylight = raytracingScene->GetDaylight();
					auto grade = raytracingScene->GetEnvironment().image;
					grade.exposure += daylight.exposureOffset;
					// A script's zoom blur (Screen.ZoomBlur) in place of the scene's while the game plays (edit mode too: the
					// editor open while playing shows what the scripts do; play stopping undoes them)
					const auto& scriptInput = raytracingScene->GetScriptInput();
					if (scriptInput.zoomBlur >= 0.0f) {
						grade.zoomBlur = scriptInput.zoomBlur;
					}
					if (scriptInput.zoomBlurCenterSet) {
						grade.zoomBlurCenterX = scriptInput.zoomBlurCenter.x;
						grade.zoomBlurCenterY = scriptInput.zoomBlurCenter.y;
					}
					// And its tone mapping (Screen.ToneMapper): a game's own setting, say
					if (scriptInput.toneMapper >= 0) {
						grade.toneMapper = static_cast<PostProcessor::ToneMapper>(scriptInput.toneMapper);
					}
					postProcessor->SetGrade(grade);

					// Render > View, or a script's (Screen.View) while the game plays: the image or the surfaces' normals
					int view = normalView;
					if (scriptInput.view >= 0) {
						view = scriptInput.view;
					}
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					const glm::vec3 forward = glm::normalize(camera->GetForward());
					const glm::vec3 right = glm::normalize(glm::cross(forward, camera->GetUp()));
					postProcessor->SetView(static_cast<PostProcessor::View>(std::clamp(view, 0, 2)), right, glm::cross(right, forward), forward);
					if (daylight.skyScale != Fox::Graphics::Managers::Vulkan::TextureManager::SKY_SCALE || daylight.skyTint != Fox::Graphics::Managers::Vulkan::TextureManager::SKY_TINT) {
						// A jump (the hour set, not passing): what the image accumulated is of another light
						const float ratio = std::max(daylight.skyScale, Fox::Graphics::Managers::Vulkan::TextureManager::SKY_SCALE) / std::max(std::min(daylight.skyScale, Fox::Graphics::Managers::Vulkan::TextureManager::SKY_SCALE), 1e-4f);
						if (ratio > 1.25f) {
							ResetHistory();
						}
						Fox::Graphics::Managers::Vulkan::TextureManager::SKY_SCALE = daylight.skyScale;
						Fox::Graphics::Managers::Vulkan::TextureManager::SKY_TINT = daylight.skyTint;
						Fox::Graphics::Managers::Vulkan::TextureManager::Get().UpdateEnvironment();
					}
				}
				{
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					outlines->RecordMask(commandList, raytracingScene->GetOutlinedObjects(),
						{ camera->GetPosition(), camera->GetRight(), camera->GetUp(), camera->GetForward(), std::tan(camera->GetFov() * 0.5f) },
						displayExtent, raytracingScene->GetBuildVertexBuffer(), raytracingScene->GetBuildIndexBuffer());
				}
				postProcessor->Record(commandList, swapchain->GetFramebuffer(imageIndex), displayExtent,
					[this, displayExtent](CommandList& pass) {
						outlines->Record(pass);
						overlay->Record(pass, overlayVertices, currentFrame, displayExtent);
						if (userInterface) {
							ImGui_ImplVulkan_RenderDrawData(ImGui::GetDrawData(), pass.Get());
						}
					});

				if (screenshotThisFrame && screenshotSupported) {
					RecordScreenshotCopy(commandList.Get(), imageIndex);
				}

				profiler->Mark(commandList, "tonemap");

				commandList.End();
			}

			VkResult VulkanRHI::Present(uint32_t imageIndex, VkSemaphore waitSemaphore) {
				VkSwapchainKHR swapchainHandle = swapchain->Get();

				VkPresentInfoKHR presentInfo{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
				presentInfo.waitSemaphoreCount = 1;
				presentInfo.pWaitSemaphores = &waitSemaphore;
				presentInfo.swapchainCount = 1;
				presentInfo.pSwapchains = &swapchainHandle;
				presentInfo.pImageIndices = &imageIndex;

				return vkQueuePresentKHR(presentQueue, &presentInfo);
			}

			void VulkanRHI::Resize(uint32_t /*width*/, uint32_t /*height*/) {
				// The surface is the source of truth for the size, the arguments are only a hint
				vkDeviceWaitIdle(device);
				vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, surface, &capabilities);

				const VkExtent2D extent = capabilities.currentExtent;
				if (extent.width == 0 || extent.height == 0) {
					return; // Minimized - Render() skips frames until the window is restored
				}

				// Destroy the old swapchain first: its framebuffers reference the depth texture
				renderFinishedSemaphores.clear();
				swapchain = nullptr;
				Managers::TextureManager::Get().Resize(extent);
				CreateSwapchain();

				CreateRenderTargets();

				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				camera->SetAspectRatio(static_cast<float>(extent.width) / static_cast<float>(extent.height));
			}

			// ------------------------------------------------------------------------------------
			// Input
			// ------------------------------------------------------------------------------------

			void VulkanRHI::InitializeUserInterface() {
				IMGUI_CHECKVERSION();
				ImGui::CreateContext();
				ImGuiIO& io = ImGui::GetIO();
				io.IniFilename = nullptr; // No imgui.ini next to the executable
				// No keyboard navigation: the keyboard stays with the camera and shortcuts (WASD, E, Z/X/C) unless
				// a text field is being typed in

				Fox::Editor::LoadFoxFont();
				ImGui_ImplSDL2_InitForVulkan(static_cast<SDL_Window*>(config.windowHandle));

				ImGui_ImplVulkan_InitInfo info{};
				info.ApiVersion = VK_API_VERSION_1_4;
				info.Instance = instance;
				info.PhysicalDevice = physicalDevice;
				info.Device = device;
				info.QueueFamily = graphicsQueueFamily;
				info.Queue = graphicsQueue;
				info.DescriptorPoolSize = 512; // The backend makes its own pool (the font texture, the game UI's images)
				info.MinImageCount = 2;
				info.ImageCount = std::max(swapchain->GetImageCount(), 2u);
				info.PipelineInfoMain.RenderPass = Managers::RenderPassManager::Get().GetPass(Managers::RenderPass::DEFAULT)->Get();
				info.PipelineInfoMain.Subpass = 0;
				info.PipelineInfoMain.MSAASamples = VK_SAMPLE_COUNT_1_BIT;
				if (!ImGui_ImplVulkan_Init(&info)) {
					throw std::runtime_error("Failed to initialize the user interface");
				}
				userInterface = true;
			}

			void VulkanRHI::BuildUserInterface() {
				if (!userInterface) {
					return;
				}

				// The display's scaling (its DPI: 1.5 at 150%), bigger still on bigger windows (1 at 1080 lines); follows
				// the window to another display
				float dpi = 0.0f;
				SDL_Window* sdlWindow = static_cast<SDL_Window*>(config.windowHandle);
				const int display = sdlWindow ? SDL_GetWindowDisplayIndex(sdlWindow) : -1;
				const float dpiScale = display >= 0 && SDL_GetDisplayDPI(display, nullptr, &dpi, nullptr) == 0 && dpi > 0.0f ? dpi / 96.0f : 1.0f;
				const float scale = std::round(std::clamp(std::max(dpiScale, static_cast<float>(capabilities.currentExtent.height) / 1080.0f), 1.0f, 4.0f) * 20.0f) / 20.0f;
				if (scale != uiScale) {
					uiScale = scale;
					ImGuiStyle style;
					ImGui::StyleColorsDark(&style);
					Fox::Editor::ApplyFoxTheme(style); // The splash screen's colours and font
					style.ScaleAllSizes(scale);
					style.FontScaleDpi = scale;
					ImGui::GetStyle() = style;
				}

				ImGui_ImplVulkan_NewFrame();
				ImGui_ImplSDL2_NewFrame();
				ImGui::NewFrame();

				// Ctrl+Space: the content browser; F1: find a command. Both bring up edit mode first.
				const bool contentKey = ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Space);
				const bool findKey = ImGui::IsKeyPressed(ImGuiKey_F1, false);
				if ((contentKey || findKey) && !editMode) {
					SetEditMode(true);
				}
				if (contentKey) {
					shell.Toggle(Fox::Editor::EditorShell::Window::ContentBrowser);
				}
				if (findKey) {
					shell.FocusFind();
				}

				// The game's UI (texts and sprites on the screen), under the editor's windows
				if (raytracingScene) {
					glm::vec3 rayOrigin, rayDirection;
					Fox::Editor::TransformGizmo::MouseRay(GizmoView(), MouseInDisplayPixels(), rayOrigin, rayDirection);
					if (clothCutting) {
						raytracingScene->CutCloth(rayOrigin, rayDirection);
					}
					else if (raytracingScene->IsHoldingCloth()) {
						raytracingScene->DragCloth(rayOrigin, rayDirection);
					}
					// A cutscene may hide the game's UI; its own bars, fades and subtitles go over everything of the game
					if (!raytracingScene->GetCutsceneOverlay().hideUI) {
						Fox::UI::DrawGameUI(*raytracingScene, ImGui::GetBackgroundDrawList(), ImGui::GetIO().DisplaySize, ImGui::GetIO().DeltaTime,
							[this](int index) { return ImGuiTexture(index); }, rayOrigin, rayDirection);
					}
					if (editMode) {
						// Selecting and moving its elements with the mouse
						const ImGuiIO& io = ImGui::GetIO();
						const glm::vec2 mouse(io.MousePos.x, io.MousePos.y);
						if (const auto clicked = Fox::UI::Editing::Update(*raytracingScene, mouse, io.MouseDown[0])) {
							gizmo.Select(clicked);
						}
						if (!screenshotHidesEditor) {
							Fox::UI::Editing::Draw(*raytracingScene, ImGui::GetBackgroundDrawList(), gizmo.GetSelected(), mouse,
								!io.WantCaptureMouse && !meshPainter.IsActive() && !terrainEditor.IsBrushActive(), uiScale);
						}
					}
					Fox::UI::DrawCutsceneOverlay(*raytracingScene, ImGui::GetBackgroundDrawList(), ImGui::GetIO().DisplaySize,
						[this](int index) { return ImGuiTexture(index); });
				}

				// Flying the free camera while playing: said on the screen, edit mode or not
				if (raytracingScene && raytracingScene->IsPlaying() && cameraEjected && !screenshotHidesEditor) {
					// The mouse looks around by itself only while it is captured (else with its right button held)
					const char* label = inputManager && inputManager->IsRelativeMode() && !editMode
						? "Free camera   W A S D R F fly, mouse looks   |   F8: back to the game"
						: "Free camera   W A S D R F fly, right mouse looks   |   F8: back to the game";
					const ImVec2 size = ImGui::CalcTextSize(label);
					const ImVec2 display = ImGui::GetIO().DisplaySize;
					const ImVec2 at((display.x - size.x) * 0.5f, display.y - size.y - (editMode ? 64.0f : 24.0f) * uiScale);
					ImDrawList* draw = ImGui::GetForegroundDrawList();
					draw->AddRectFilled(ImVec2(at.x - 10.0f, at.y - 5.0f), ImVec2(at.x + size.x + 10.0f, at.y + size.y + 5.0f), IM_COL32(20, 24, 32, 200), 5.0f);
					draw->AddText(at, IM_COL32(255, 210, 120, 255), label);
				}

				// The frame's times over the view, edit mode or not
				if (raytracingScene && !screenshotHidesEditor) {
					DrawFrameTimes();
				}

				// (Not on the frame a screenshot without the editor is taken of)
				if (editMode && !screenshotHidesEditor) {
					BuildEditor();
				}

				ImGui::Render();
			}

			ImTextureID VulkanRHI::ImGuiTexture(int index) {
				if (auto it = imguiTextures.find(index); it != imguiTextures.end()) {
					return reinterpret_cast<ImTextureID>(it->second);
				}
				const auto& textures = Managers::TextureManager::Get().GetBindlessTextureArray();
				if (index < 0 || index >= static_cast<int>(textures.size()) || !textures[index]) {
					return ImTextureID{};
				}
				const VkDescriptorSet set = ImGui_ImplVulkan_AddTexture(textures[index]->GetSampler(), textures[index]->GetView(),
					VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
				imguiTextures[index] = set;
				return reinterpret_cast<ImTextureID>(set);
			}

			void VulkanRHI::ApplySceneChanges() {
				// While a slider is dragged the change waits for its release, unless live update is on
				const bool dragging = userInterface && ImGui::IsAnyItemActive();

				// Another texture quality: textures there are too many texels in are lowered now, before a scene loads
				if (textureLimitChanged) {
					textureLimitChanged = false;
					vkDeviceWaitIdle(device);
					if (Managers::TextureManager::Get().LowerToLimit() > 0) {
						RefreshTextureDescriptors();
						ResetHistory();
					}
				}

				// The game goes to another scene (Scene.Load in a script)
				bool switched = false;
				bool rebuilt = false;
				if (raytracingScene->IsSceneSwitchDue()) {
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					Fox::Scene::RayTracing::MainRayTracingScene::CameraPose view;
					view.position = camera->GetPosition();
					view.target = view.position + camera->GetForward();
					std::string error;
					switched = raytracingScene->SwitchScene(view, error);
					if (!switched) {
						std::cout << "Error: Scene.Load: " << error << "\n";
					}
				}

				// Objects added or removed, a scene file loaded, the environment changed: everything is rebuilt,
				// and every scene resource the descriptors point at is new
				if (raytracingScene->HasStructureChanged() && (!dragging || switched)) {
					vkDeviceWaitIdle(device);
					const auto start = std::chrono::steady_clock::now();
					std::string error;
					const bool succeeded = raytracingScene->RebuildScene(error);
					rebuilt = true;
					const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();

					for (auto& frameResource : frameResources) {
						WriteSceneDescriptors(*frameResource);
					}
					RefreshTextureDescriptors(); // Models bring their own textures
					textureVersion = raytracingScene->GetTextureLibrary().GetVersion();

					sceneEditor.Rebuilt(succeeded, error, seconds); // The selection is an entity: it stays
					std::cout << "Scene: rebuilt in " << seconds << " s" << (succeeded ? "" : " (" + error + ")") << "\n";
					ResetHistory();
				}

				// Those that have too few are read again. In a menu, with no world behind it, that waits for the scene the game
				// goes to: it takes as long as loading them did
				if (texturesShort && (rebuilt || raytracingScene->HasTexturedWorld())) {
					texturesShort = false;
					vkDeviceWaitIdle(device);
					const auto start = std::chrono::steady_clock::now();
					const int count = raytracingScene->ApplyTextureLimit();
					RefreshTextureDescriptors();
					textureVersion = raytracingScene->GetTextureLibrary().GetVersion();
					ResetHistory();
					std::cout << "Textures: " << count << " read again for the texture quality " << Managers::TextureQualityName(textureQuality) << " in "
						<< std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count() << " s, now "
						<< (Managers::TextureManager::Get().GetBindlessTextureBytes() >> 20) << " MiB\n";
				}

				// The scene the game went to may leave too little for the images made before it. And DLSS holds on to the memory of
				// the finest resolution tried in a settings menu: a moment to take it back, while the loading screen is up
				if (switched) {
					hotPause = HOT_PAUSE;
					const int64_t free = raytracingScene->videoMemoryFree();
					if ((free >= 0 && free < MEMORY_MARGIN) || RenderImageBytes() - RenderImageBytesAt(upscalingMode) > (64ll << 20)) {
						vkDeviceWaitIdle(device);
						CreateRenderTargets(true);
					}
				}

				MeasureSceneMemory();

				// A loaded scene file's view
				Fox::Scene::RayTracing::MainRayTracingScene::CameraPose pose;
				if (raytracingScene->TakePendingCamera(pose)) {
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					camera->SetPosition(pose.position);
					camera->SetCameraTarget(pose.target);
					ResetHistory();
				}

				if (raytracingScene->HaveTreesChanged() && (treeEditor.LiveUpdate() || !dragging)) {
					vkDeviceWaitIdle(device);
					const auto start = std::chrono::steady_clock::now();
					std::string error;
					const bool succeeded = raytracingScene->ApplyTreeChanges(error);
					const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();
					treeEditor.Applied(*raytracingScene, gizmo, succeeded, error, seconds);
					if (!succeeded) {
						std::cout << "Trees: " << error << "\n";
					}
					else {
						std::cout << "Trees: " << raytracingScene->GetTreeEntities().size() << " rebuilt in " << seconds * 1000.0f << " ms\n";
					}
					sceneChanged = true;
				}

				if (switched) {
					raytracingScene->FinishSceneSwitch(); // It plays on there
				}
				if (!Fox::Platform::GetGameConfig().enabled) {
					sceneEditor.TrackSaved(*raytracingScene);
				}

				// Textures loaded for new materials join the bindless array
				if (raytracingScene->GetTextureLibrary().GetVersion() != textureVersion) {
					vkDeviceWaitIdle(device);
					RefreshTextureDescriptors();
					textureVersion = raytracingScene->GetTextureLibrary().GetVersion();
				}

				// The scene's sky: another environment map (a scene loaded, or picked in the editor), or its brightness
				auto& textureManager = Managers::TextureManager::Get();
				const auto& environment = raytracingScene->GetEnvironment();
				if (environment.environmentMap != textureManager.GetEnvironmentMapPath() && environment.environmentMap != failedEnvironmentMap) {
					vkDeviceWaitIdle(device);
					std::string error;
					if (textureManager.SetEnvironmentMap(environment.environmentMap, error)) {
						failedEnvironmentMap.clear();
						RefreshTextureDescriptors();
						// The sampling table is a new buffer
						for (auto& frameResource : frameResources) {
							auto& set = frameResource->perFrameDescriptorSet;
							set->ClearWrites();
							set->Reserve(1);
							set->SetStorageBuffer(12, textureManager.environmentSamplingTable->GetBufferUnique());
							set->Update();
						}
						ResetHistory();
						std::cout << "Environment map: " << environment.environmentMap << "\n";
					}
					else {
						failedEnvironmentMap = environment.environmentMap; // Not tried again every frame
						std::cout << "Environment map not loaded: " << error << "\n";
					}
				}
				if (environment.environmentIntensity != Managers::TextureManager::ENVIRONMENT_MAP_INTENSITY) {
					Managers::TextureManager::ENVIRONMENT_MAP_INTENSITY = std::max(0.0f, environment.environmentIntensity);
					textureManager.UpdateEnvironment();
					if (!dragging) {
						ResetHistory();
					}
				}
			}

			bool VulkanRHI::FitTexturesToMemory() {
				// Textures loaded from files and models get a share of the GPU's own memory; past it the largest are halved
				// (each loses its sharpest mip level), so the render images, DLSS and the scene's structures still fit.
				// Textures fill memory fast (a 4096 x 4096 one is 21 MiB, uncompressed 85), and once it is full the driver
				// pages to system memory (every frame many times slower) or refuses what the renderer needs
				if (gpuMemory == 0) {
					return false;
				}
				auto& textureManager = Managers::TextureManager::Get();
				const uint64_t before = textureManager.GetBindlessTextureBytes();
				const uint64_t budget = static_cast<uint64_t>(static_cast<double>(gpuMemory) * textureShare);
				if (before <= budget) {
					return false;
				}
				const std::vector<uint32_t> halved = textureManager.ShrinkTexturesTo(budget);
				for (uint32_t index : halved) {
					// The editor's thumbnail of it shows the old image
					if (auto it = imguiTextures.find(static_cast<int>(index)); it != imguiTextures.end()) {
						ImGui_ImplVulkan_RemoveTexture(it->second);
						imguiTextures.erase(it);
					}
				}
				if (!halved.empty()) {
					std::cout << "Textures: " << (before >> 20) << " MiB, more than their share of video memory (" << (budget >> 20) << " of "
						<< (gpuMemory >> 20) << " MiB): " << halved.size() << " of the largest halved, now " << (textureManager.GetBindlessTextureBytes() >> 20) << " MiB\n";
				}
				return !halved.empty();
			}

			void VulkanRHI::LoweredForMemory(int what) {
				// The game's settings asked for more than there was: they become what fitted, and its menu can say so
				if (!gameQualityActive) {
					return;
				}
				if (what == 2) {
					if (static_cast<int>(gameQuality.resolution) >= static_cast<int>(memoryFloor)) return;
					gameQuality.resolution = memoryFloor;
				}
				gameQuality.lowered |= what;
				SaveRenderSettings();
			}

			void VulkanRHI::CreateRenderTargets(bool fromNothing) {
				// The render images at this resolution, and the denoisers' and the hybrid pass's. Short of video memory,
				// textures give some back first (their share shrinks, down to a quarter), then the resolution steps down:
				// the renderer carries on instead of stopping
				// fromNothing: the denoiser gives all back first, also what it would keep for its next images. It takes DLSS 2 seconds
				for (;; fromNothing = true) {
					std::string failure;
					try {
						if (fromNothing) {
							for (auto& denoiser : denoisers) {
								denoiser->Release();
							}
						}
						CreateGBuffer();
						BindGBuffer();
					}
					catch (const std::exception& e) {
						failure = e.what();
					}
					// The chosen denoiser refused (DLSS, often for lack of memory): worth giving it room too
					const bool chosenMissing = failure.empty() && chosenDenoiser < denoiserUnavailable.size() && denoiserUnavailable[chosenDenoiser];
					// Everything made, but past what the driver gives this program: it pages to system memory (Windows
					// lets that happen), and every frame takes many times as long
					const int64_t free = raytracingScene && raytracingScene->videoMemoryFree ? raytracingScene->videoMemoryFree() : -1;
					const bool overcommitted = failure.empty() && free >= 0 && free < MEMORY_MARGIN;
					if (overcommitted) {
						failure = "only " + std::to_string(free >> 20) + " MiB of video memory left";
					}
					if (failure.empty() && !chosenMissing) {
						return;
					}

					vkDeviceWaitIdle(device);
					if (textureShare > MIN_TEXTURE_SHARE) {
						textureShare = std::max(textureShare * 0.75, MIN_TEXTURE_SHARE);
						if (FitTexturesToMemory()) {
							std::cout << (failure.empty() ? std::string(denoisers[chosenDenoiser]->GetName()) + " could not start" : failure)
								<< ": textures made smaller to make room\n";
							LoweredForMemory(1);
							RefreshTextureDescriptors();
							continue;
						}
					}
					if (failure.empty()) {
						return; // Another denoiser stands in; the chosen one is tried again later
					}
					if (overcommitted && upscalingMode == RayTracing::UpscalingMode::UltraPerformance) {
						std::cout << "Video memory is overcommitted (" << failure << "): rendering may be slow\n";
						return;
					}
					if (upscalingMode != RayTracing::UpscalingMode::UltraPerformance) {
						memoryFloor = static_cast<RayTracing::UpscalingMode>(static_cast<int>(upscalingMode) + 1);
						memoryFloorExtent = ImageExtent();
						std::cout << "Not enough video memory to render at " << RayTracing::UpscalingModeName(upscalingMode) << " (" << failure
							<< "): rendering at " << RayTracing::UpscalingModeName(memoryFloor) << " instead\n";
						LoweredForMemory(2);
						continue;
					}
					throw std::runtime_error(failure);
				}
			}

			void VulkanRHI::RefreshTextureDescriptors() {
				FitTexturesToMemory();
				auto& textureManager = Managers::TextureManager::Get();
				for (uint32_t index : textureManager.TakeReplaced()) {
					// The editor's thumbnail of it, or the UI's picture, shows the old image
					if (auto it = imguiTextures.find(static_cast<int>(index)); it != imguiTextures.end()) {
						ImGui_ImplVulkan_RemoveTexture(it->second);
						imguiTextures.erase(it);
					}
				}
				auto& set = textureManager.bindlessTextureDescriptorSet;
				const auto& textures = textureManager.GetBindlessTextureArray();

				set->ClearWrites();
				set->Reserve(static_cast<uint32_t>(textures.size()) + 1);
				uint32_t index = 0;
				for (const auto& texture : textures) {
					set->SetBindlessTexture(1, index++, texture.get());
				}
				set->SetConstantBuffer(0, textureManager.environmentUBO);
				set->Update();
			}

			bool VulkanRHI::ConfirmQuit() {
				if (quitConfirmed || !userInterface || !raytracingScene || Fox::Platform::GetGameConfig().enabled) {
					return true;
				}
				bool asked = true;
				sceneEditor.AskUnsaved(*raytracingScene, "Quitting", [this, &asked] { asked = false; }, [this] {
					quitConfirmed = true;
					SDL_Event quit{};
					quit.type = SDL_QUIT;
					SDL_PushEvent(&quit);
				});
				if (asked && !editMode) {
					SetEditMode(true); // Where the question shows
				}
				return !asked;
			}

			bool VulkanRHI::EscapeQuits() const {
				// (Asked about shortly before it was pressed, or since: a screen it has shut no longer asks when it is let go)
				return !Fox::Platform::GetGameConfig().enabled || !raytracingScene
					|| raytracingScene->escapeAsked < escapePressed - std::chrono::milliseconds(500);
			}

			bool VulkanRHI::HandleEvent(const SDL_Event& event) {
				if (event.type == SDL_KEYDOWN && !event.key.repeat && event.key.keysym.scancode == SDL_SCANCODE_ESCAPE) {
					escapePressed = std::chrono::steady_clock::now();
				}
				if (event.type == SDL_DROPFILE) {
					// SDL's copy of the path: ours to free
					if (event.drop.file) {
						const std::string file = event.drop.file;
						SDL_free(event.drop.file);
						DropFile(file);
					}
					return true;
				}
				if (!userInterface) {
					return false;
				}
				ImGui_ImplSDL2_ProcessEvent(&event);
				if (!editMode) {
					return false;
				}

				// Clicks, wheel and typing over the editor windows are theirs. Releases always go through, so
				// nothing stays pressed.
				const ImGuiIO& io = ImGui::GetIO();
				switch (event.type) {
				case SDL_MOUSEBUTTONDOWN:
				case SDL_MOUSEWHEEL:
					return io.WantCaptureMouse;
				case SDL_KEYDOWN:
				case SDL_TEXTINPUT:
					return io.WantCaptureKeyboard;
				default:
					return false;
				}
			}

			void VulkanRHI::DropFile(const std::string& file) {
				if (Fox::Platform::GetGameConfig().enabled) {
					return; // A published game takes no files
				}
				if (!Fox::Text::IsFontFile(file)) {
					std::cout << "Dropped " << file << ": only fonts (.ttf, .otf) are added by dropping them on the window\n";
					return;
				}
				std::string error;
				const std::string font = Fox::Text::AddFont(file, error);
				if (font.empty()) {
					std::cout << "Font not added (" << file << "): " << error << "\n";
					return;
				}
				std::cout << "Font added: " << font << " (pick it in a Text's Font list)\n";
				// The selected text takes it
				if (raytracingScene) {
					auto& graph = raytracingScene->GetSceneGraph();
					const auto selected = gizmo.GetSelected();
					if (graph.IsValid(selected)) {
						if (auto* text = graph.GetRegistry().TryGet<Fox::Scene::TextComponent>(selected)) {
							text->font = font;
							std::cout << graph.GetName(selected) << " now uses " << font << "\n";
						}
					}
				}
			}

			void VulkanRHI::SetEditMode(bool enabled) {
				if (Fox::Platform::GetGameConfig().enabled) {
					return; // A published game has no editor
				}
				editMode = enabled;
				gizmo.MouseUp();
				terrainEditor.MouseUp();
				pathEditor.MouseUp();

				// Edit mode frees the mouse pointer for clicking; otherwise the mouse looks around
				if (inputManager) {
					inputManager->SetRelativeMode(!editMode);
				}

				std::cout << "Edit mode: " << (editMode ? "on (click an object, Z move, X rotate, C scale, Ctrl snaps, right mouse looks around)" : "off") << "\n";
				UpdateWindowTitle(0.0f);
			}

			void VulkanRHI::UpdateMouseCursor() {
				if (!raytracingScene) {
					return;
				}
				const auto& environment = raytracingScene->GetEnvironment();
				const auto& input = raytracingScene->GetScriptInput();
				const auto& cursor = environment.cursor;
				// In edit mode only as the preview, and only over the scene (the editor's windows keep their own pointers)
				const bool active = !editMode || (Fox::Platform::MouseCursor::preview && !ImGui::GetIO().WantCaptureMouse);
				Fox::Platform::MouseCursor::Request request;
				if (!editMode && input.cursorSet) {
					request.image = input.cursorImage;
					request.hotspotX = input.cursorHotspotX;
					request.hotspotY = input.cursorHotspotY;
				}
				else {
					request.image = cursor.image;
					request.hotspotX = cursor.hotspotX;
					request.hotspotY = cursor.hotspotY;
				}
				// Its size on the screen: scaled with the UI (by the window's size against the UI canvas's), or as it is
				float size = cursor.size;
				if (cursor.scaleWithUI) {
					int width = 0, height = 0;
					SDL_Vulkan_GetDrawableSize(static_cast<SDL_Window*>(config.windowHandle), &width, &height);
					size *= environment.ui.ScaleFor(static_cast<float>(width), static_cast<float>(height));
				}
				request.size = std::clamp(static_cast<int>(std::lround(size)), 4, 256);
				request.visible = editMode || !input.cursorHidden;
				mouseCursor.Update(active, request);
			}

			glm::vec2 VulkanRHI::MouseInDisplayPixels() const {
				// SDL reports window coordinates, which can differ from the drawable's pixels (display scaling)
				int windowWidth = 0, windowHeight = 0;
				SDL_GetWindowSize(static_cast<SDL_Window*>(config.windowHandle), &windowWidth, &windowHeight);

				const glm::vec2 window(std::max(windowWidth, 1), std::max(windowHeight, 1));
				const glm::vec2 display(capabilities.currentExtent.width, capabilities.currentExtent.height);
				const glm::vec2 mouse(inputManager ? inputManager->GetMouseX() : 0, inputManager ? inputManager->GetMouseY() : 0);
				return (mouse + 0.5f) * display / window;
			}

			Fox::Editor::TransformGizmo::View VulkanRHI::GizmoView() const {
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();

				Fox::Editor::TransformGizmo::View view;
				view.position = camera->GetPosition();
				view.forward = camera->GetForward();
				view.right = camera->GetRight();
				view.up = camera->GetUp();
				view.tanHalfFov = std::tan(camera->GetFov() * 0.5f);
				view.size = glm::vec2(capabilities.currentExtent.width, capabilities.currentExtent.height);
				view.uiScale = uiScale;
				return view;
			}

			void VulkanRHI::ReadPickResult(uint32_t frameSlot) {
				if (frameSlot >= pickPending.size() || !pickPending[frameSlot]) {
					return;
				}
				pickPending[frameSlot] = false;

				// The frame that asked has finished (its fence was waited on)
				uint32_t result[2] = {};
				std::memcpy(result, static_cast<const uint8_t*>(pickBuffer->Map()) + sizeof(result) * frameSlot, sizeof(result));
				pickBuffer->Unmap();

				// Instance index + 1, 0 for the sky. What is not an entity (the ground, the terrain) deselects.
				const int object = result[0] > 0 ? raytracingScene->GetObjectOfInstance(result[0] - 1) : -1;
				const auto entity = raytracingScene->GetEntityOfObject(object);

				// A material dragged from the Content Browser: over what, or dropped onto it
				if (pickPurposes[frameSlot] == PickPurpose::MaterialHover) {
					materialHover = raytracingScene->FindMaterialTarget(entity);
					return;
				}
				if (pickPurposes[frameSlot] == PickPurpose::MaterialDrop) {
					auto& graph = raytracingScene->GetSceneGraph();
					const auto target = raytracingScene->FindMaterialTarget(entity);
					std::string error;
					if (!graph.IsValid(target)) {
						std::cout << "Material: nothing under the mouse takes materials (only models and spheres do)\n";
					}
					else if (raytracingScene->AssignMaterialFile(target, dropMaterial, -1, error)) {
						gizmo.Select(target);
						std::cout << "Material: " << dropMaterial << " on " << graph.GetName(target) << "\n";
					}
					else {
						std::cout << "Material: " << error << "\n";
					}
					dropMaterial.clear();
					materialHover = {};
					return;
				}

				gizmo.Select(entity);

				if (entity) {
					std::cout << "Selected: " << raytracingScene->GetSceneGraph().GetName(entity) << "\n";
				}
				UpdateWindowTitle(0.0f);
			}

			void VulkanRHI::FocusOn(Fox::ECS::Entity entity) {
				glm::vec3 lo, hi;
				if (!raytracingScene || !raytracingScene->GetEntityBounds(entity, lo, hi)) {
					return;
				}
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				const glm::vec3 centre = (lo + hi) * 0.5f;
				const float radius = std::max(glm::length(hi - lo) * 0.5f, 0.25f);
				// Far enough that the sphere around it fits the view, from where the camera looks now
				const float halfFov = std::clamp(camera->GetFov() * 0.5f, glm::radians(10.0f), glm::radians(80.0f));
				const float distance = radius / std::sin(halfFov) * 1.4f; // Room around it: the editor windows cover the edges
				glm::vec3 forward = camera->GetForward();
				if (glm::dot(forward, forward) < 1e-6f) {
					forward = glm::vec3(0.0f, -0.4f, -1.0f);
				}
				forward = glm::normalize(forward);

				focus.active = true;
				focus.time = 0.0f;
				focus.fromPosition = camera->GetPosition();
				focus.fromTarget = focus.fromPosition + forward * distance;
				focus.toTarget = centre;
				focus.toPosition = centre - forward * distance;
				std::cout << "Camera: focus on " << raytracingScene->GetSceneGraph().GetName(entity) << "\n";
			}

			// ------------------------------------------------------------------------------------------------------
			// Play mode
			// ------------------------------------------------------------------------------------------------------

			void VulkanRHI::TogglePlay() {
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				if (raytracingScene->IsPlaying()) {
					raytracingScene->StopPlay();
					// Back where the editor was looking from
					camera->SetPosition(editorView.position);
					camera->SetCameraTarget(editorView.position + editorView.forward);
					camera->SetFov(editorView.fov);
				}
				else {
					editorView.position = camera->GetPosition();
					editorView.forward = camera->GetForward();
					editorView.fov = camera->GetFov();
					std::string error;
					if (!raytracingScene->StartPlay(error)) {
						std::cout << "Play: " << error << "\n";
					}
				}
				cameraEjected = false;
				ResetHistory();
				UpdateWindowTitle(0.0f);
			}

			bool VulkanRHI::LooksThroughGameCamera() const {
				// A camera path playing (a script's cutscene) is looked through instead, until it ends or stops. A
				// cutscene with camera keys is looked through before either.
				if (raytracingScene && raytracingScene->IsPlaying() && !cameraEjected && raytracingScene->IsCutscenePlaying()) {
					Fox::Scene::Cutscene::View view;
					if (raytracingScene->GetCutsceneView(view)) return true;
				}
				return raytracingScene && raytracingScene->IsPlaying() && !cameraEjected && raytracingScene->FindGameCamera()
					&& !raytracingScene->GetCameraManager().IsPlaying();
			}

			void VulkanRHI::FollowGameCamera() {
				if (!LooksThroughGameCamera()) {
					return;
				}
				if (Fox::Scene::Cutscene::View view; raytracingScene->IsCutscenePlaying() && raytracingScene->GetCutsceneView(view)) {
					auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
					// A hard cut: what the image accumulated is of another view
					if (glm::distance(camera->GetPosition(), view.position) > 1.5f || glm::dot(camera->GetForward(), view.forward) < 0.85f) {
						ResetHistory();
					}
					camera->SetPosition(view.position);
					camera->SetCameraTarget(view.position + view.forward);
					camera->SetFov(glm::radians(glm::clamp(view.fov, 5.0f, 170.0f)));
					return;
				}
				const auto entity = raytracingScene->FindGameCamera();
				const auto& graph = raytracingScene->GetSceneGraph();
				const glm::mat4 world = graph.GetWorldMatrix(entity);
				const glm::vec3 position(world[3]);
				glm::vec3 forward = -glm::vec3(world[2]);
				forward = glm::dot(forward, forward) > 1e-12f ? glm::normalize(forward) : glm::vec3(0.0f, 0.0f, -1.0f);
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				camera->SetPosition(position);
				camera->SetCameraTarget(position + forward);
				const auto* component = graph.GetRegistry().TryGet<Fox::Scene::CameraComponent>(entity);
				camera->SetFov(glm::radians(glm::clamp(component ? component->fov : 60.0f, 5.0f, 170.0f)));
			}

			void VulkanRHI::RegisterInput(Fox::Input::InputManager& input) {
				inputManager = &input;

				input.SetRelativeMode(true);

				mouseInputBind = input.OnMouseMoved.Connect([this](int dx, int dy) {
					// Looking around: always outside edit mode, with the right mouse button held inside it
					// Not while the camera flies its path
					scriptMouseDelta += glm::vec2(static_cast<float>(dx), static_cast<float>(dy));
					const bool look = (inputManager->IsRelativeMode() || ((editMode || uiPointer) && inputManager->IsMouseDown(SDL_BUTTON_RIGHT)))
						&& !raytracingScene->GetCameraManager().IsPlaying() && !LooksThroughGameCamera();
					if (look) {
						Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera()->Rotate(
							static_cast<float>(dx) * mouseSensitivity, -static_cast<float>(dy) * mouseSensitivity);
					}

					if (editMode) {
						const bool snap = inputManager->IsKeyDown(SDL_SCANCODE_LCTRL) || inputManager->IsKeyDown(SDL_SCANCODE_RCTRL);
						gizmo.MouseMove(MouseInDisplayPixels(), GizmoView(), raytracingScene->GetSceneGraph(), snap);
						sceneChanged = sceneChanged || gizmo.IsDragging();
					}
				});

				mouseButtonPressBind = input.OnMouseButtonPressed.Connect([this](Uint8 button) {
					// Alt + drag pulls cloth, Alt + Shift + drag cuts it (edit mode and play mode)
					const bool alt = inputManager && (inputManager->IsKeyDown(SDL_SCANCODE_LALT) || inputManager->IsKeyDown(SDL_SCANCODE_RALT));
					if (button == SDL_BUTTON_LEFT && alt && raytracingScene && !(userInterface && editMode && ImGui::GetIO().WantCaptureMouse)) {
						glm::vec3 origin, direction;
						Fox::Editor::TransformGizmo::MouseRay(GizmoView(), MouseInDisplayPixels(), origin, direction);
						const bool shift = inputManager->IsKeyDown(SDL_SCANCODE_LSHIFT) || inputManager->IsKeyDown(SDL_SCANCODE_RSHIFT);
						raytracingScene->EndClothCut();
						if (shift) {
							// A knife stroke, wherever it starts (a slash usually starts beside the cloth)
							raytracingScene->CutCloth(origin, direction);
							clothCutting = true;
							return;
						}
						if (raytracingScene->GrabCloth(origin, direction)) {
							return;
						}
					}
					if (!editMode || button != SDL_BUTTON_LEFT) {
						return;
					}
					// A sprite or text of the game's UI: selected, and moved if the mouse drags it
					const auto pressUI = [this] {
						const ImVec2 size = ImGui::GetIO().DisplaySize; // What the UI is drawn in
						const glm::vec2 display(capabilities.currentExtent.width, capabilities.currentExtent.height);
						const auto pressed = Fox::UI::Editing::Press(*raytracingScene, MouseInDisplayPixels() * glm::vec2(size.x, size.y) / display, gizmo.GetSelected());
						if (!pressed) {
							return false;
						}
						gizmo.Select(pressed);
						return true;
					};
					if (Fox::UI::PointerOverButton()) {
						pressUI();
						return; // A UI button's click
					}

					// Grab a handle of the gizmo, or select what is under the mouse (answered a frame or two later)
					const glm::vec2 mouse = MouseInDisplayPixels();
					if (meshPainter.MouseDown(*raytracingScene, GizmoView(), mouse)) {
						return; // Painting meshes
					}
					if (terrainEditor.MouseDown(*raytracingScene, GizmoView(), mouse)) {
						return; // Sculpting or painting
					}
					{
						const bool shiftDown = inputManager->IsKeyDown(SDL_SCANCODE_LSHIFT) || inputManager->IsKeyDown(SDL_SCANCODE_RSHIFT);
						const bool ctrlDown = inputManager->IsKeyDown(SDL_SCANCODE_LCTRL) || inputManager->IsKeyDown(SDL_SCANCODE_RCTRL);
						if (pathEditor.MouseDown(*raytracingScene, gizmo, GizmoView(), mouse, shiftDown, ctrlDown)) {
							return; // Editing a path's points
						}
					}
					if (pressUI()) {
						return;
					}
					// Shift + click on the ground sends the selected agent there
					const bool shift = inputManager->IsKeyDown(SDL_SCANCODE_LSHIFT) || inputManager->IsKeyDown(SDL_SCANCODE_RSHIFT);
					const auto selected = gizmo.GetSelected();
					auto& graph = raytracingScene->GetSceneGraph();
					if (shift && graph.IsValid(selected) && graph.GetRegistry().Has<Fox::Scene::NavAgentComponent>(selected)) {
						glm::vec3 origin, direction, hit;
						Fox::Editor::TransformGizmo::MouseRay(GizmoView(), mouse, origin, direction);
						if (raytracingScene->RaycastGround(origin, direction, hit)) {
							raytracingScene->SetNavTarget(selected, hit);
							std::cout << "Navigation: " << graph.GetName(selected) << " to " << hit.x << ", " << hit.y << ", " << hit.z << "\n";
							return;
						}
					}
					// (A UI element has no place in the world: no handles)
					if (Fox::UI::Editing::IsElement(*raytracingScene, selected) || !gizmo.MouseDown(mouse, GizmoView(), raytracingScene->GetSceneGraph())) {
						// Not a gizmo handle: a click on water (with splashing on) splashes it; anywhere else selects
						glm::vec3 origin, direction;
						Fox::Editor::TransformGizmo::MouseRay(GizmoView(), mouse, origin, direction);
						if (raytracingScene->SplashWater(origin, direction)) {
							return;
						}
						pickRequested = true;
						pickPurpose = PickPurpose::Select;
						pickMouse = mouse;
					}
				});

				mouseButtonReleaseBind = input.OnMouseButtonReleased.Connect([this](Uint8 button) {
					if (button == SDL_BUTTON_LEFT) {
						if (raytracingScene) {
							raytracingScene->ReleaseCloth();
							raytracingScene->EndClothCut();
						}
						clothCutting = false;
						gizmo.MouseUp();
						terrainEditor.MouseUp();
						pathEditor.MouseUp();
						meshPainter.MouseUp(*raytracingScene);
					}
				});

				keyInputBind = input.OnKeyReleased.Connect([this](SDL_Scancode key) {
					// Typing in a text field (a name, Find, Save As) is not a shortcut
					if (userInterface && ImGui::GetIO().WantTextInput) {
						return;
					}
					if (key == SDL_SCANCODE_Z && undoKeyUsed) {
						undoKeyUsed = false; // Ctrl+Z, not Z
						return;
					}
					RunKeyCommand(key);
				});
			}

			void VulkanRHI::UpdateScriptInput() {
				// What scripts see this frame (Fox.Input): the keyboard unless a text field has it, the mouse buttons
				// unless the editor's windows have the pointer
				auto& input = raytracingScene->GetScriptInput();
				std::memcpy(input.previousKeys, input.keys, sizeof(input.keys));
				std::memcpy(input.previousButtons, input.buttons, sizeof(input.buttons));
				// Flying the free camera (F8) the keyboard and mouse are the camera's: the game gets none of them, so the
				// player stays put and a follow camera does not turn (keys an AI agent holds still go through)
				const bool flying = raytracingScene->IsPlaying() && cameraEjected;
				const bool typing = flying || (userInterface && editMode && ImGui::GetIO().WantTextInput);
				const bool overUi = flying || (userInterface && editMode && ImGui::GetIO().WantCaptureMouse);
				for (int code = 0; code < 512; code++) {
					input.keys[code] = !typing && inputManager && inputManager->IsKeyDownOrTapped(static_cast<SDL_Scancode>(code)) ? 1 : 0;
				}
				for (const auto& [code, seconds] : mcpKeys) {
					if (code >= 0 && code < 512) input.keys[code] = 1; // Held for an AI agent (press_keys)
				}
				const Uint8 buttons[3] = { SDL_BUTTON_LEFT, SDL_BUTTON_MIDDLE, SDL_BUTTON_RIGHT };
				for (int i = 0; i < 3; i++) {
					input.buttons[i] = !overUi && inputManager && inputManager->IsMouseDownOrTapped(buttons[i]) ? 1 : 0;
				}
				if (inputManager) inputManager->ClearTaps();
				input.mouseDelta = flying ? glm::vec2(0.0f) : scriptMouseDelta;
				input.mousePosition = MouseInDisplayPixels();
				input.displaySize = glm::vec2(static_cast<float>(capabilities.currentExtent.width), static_cast<float>(capabilities.currentExtent.height));
				scriptMouseDelta = glm::vec2(0.0f);
			}

			void VulkanRHI::RunKeyCommand(SDL_Scancode key) {
				using Managers::TextureManager;
				using Mode = Fox::Editor::TransformGizmo::Mode;

				// A key pressed for a binding (Input Actions window) is not a command; in a published game, none is (its
				// keys are its scripts'; Escape quits and T switches fullscreen, Platform/Vulkan/Application)
				if (CapturingInput() || Fox::Platform::GetGameConfig().enabled) {
					return;
				}

				// While the game plays the keyboard is the game's: only E (edit mode), Escape and the F keys stay the
				// editor's
				if (raytracingScene->IsPlaying() && key != SDL_SCANCODE_E && key != SDL_SCANCODE_ESCAPE
					&& !(key >= SDL_SCANCODE_F1 && key <= SDL_SCANCODE_F12)) {
					return;
				}

				switch (key) {
				case SDL_SCANCODE_E:
					SetEditMode(!editMode);
					break;

				// Delete the selected entity (and everything under it)
				case SDL_SCANCODE_DELETE:
					if (editMode && gizmo.GetSelected()) {
						raytracingScene->DestroyEntity(gizmo.GetSelected());
						gizmo.Select({});
					}
					break;

				// Play mode: play or stop (everything goes back as it was), pause, step a frame, the game's camera
				case SDL_SCANCODE_F5:
					TogglePlay();
					break;
				case SDL_SCANCODE_F6:
					if (raytracingScene->IsPlaying()) {
						raytracingScene->SetPaused(!raytracingScene->GetClock().paused);
						std::cout << (raytracingScene->GetClock().paused ? "Play: paused\n" : "Play: resumed\n");
					}
					break;
				case SDL_SCANCODE_F7:
					if (raytracingScene->IsPlaying()) {
						raytracingScene->StepFrame();
					}
					break;
				case SDL_SCANCODE_F8:
					if (raytracingScene->IsPlaying()) {
						cameraEjected = !cameraEjected;
						std::cout << (cameraEjected ? "Play: free camera (F8 looks through the game's camera again)\n" : "Play: the game's camera\n");
						ResetHistory();
					}
					break;

				case SDL_SCANCODE_P: {
					auto& cameraManager = raytracingScene->GetCameraManager();
					const bool playing = cameraManager.TogglePlay();
					if (playing) {
						std::cout << "Camera path: playing " << cameraManager.ActivePath()->name << "\n";
					}
					else if (!cameraManager.ActivePath() || !cameraManager.ActivePath()->IsFlyable()) {
						std::cout << "Camera path: none to play (edit mode: K adds keys from the view)\n";
					}
					else {
						std::cout << "Camera path: stopped\n";
					}
					UpdateWindowTitle(0.0f);
					break;
				}

				// Terrain brush on / off, and its size
				case SDL_SCANCODE_B:
					if (editMode) {
						terrainEditor.ToggleBrush();
						if (terrainEditor.IsBrushActive()) {
							shell.SetOpen(Fox::Editor::EditorShell::Window::Terrain, true); // The brush works with its window
						}
					}
					break;

				// Mesh paint brush on / off
				case SDL_SCANCODE_M:
					if (editMode) {
						meshPainter.Toggle();
						if (meshPainter.IsActive()) {
							shell.SetOpen(Fox::Editor::EditorShell::Window::MeshPaint, true);
						}
					}
					break;
				case SDL_SCANCODE_LEFTBRACKET:
				case SDL_SCANCODE_RIGHTBRACKET:
					if (editMode) {
						// The brush that is on
						if (meshPainter.IsActive()) {
							meshPainter.ScaleBrush(key == SDL_SCANCODE_RIGHTBRACKET ? 1.25f : 0.8f);
						}
						else {
							terrainEditor.ScaleBrush(key == SDL_SCANCODE_RIGHTBRACKET ? 1.25f : 0.8f);
						}
					}
					break;

				// A camera path key where the camera is
				case SDL_SCANCODE_K:
					if (editMode) {
						auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
						cameraEditor.AddKeyFromView(raytracingScene->GetCameraManager(), *camera);
					}
					break;

				// Gizmo modes
				case SDL_SCANCODE_Z:
				case SDL_SCANCODE_X:
				case SDL_SCANCODE_C:
					if (editMode) {
						gizmo.SetMode(key == SDL_SCANCODE_Z ? Mode::Translate : key == SDL_SCANCODE_X ? Mode::Rotate : Mode::Scale);
						UpdateWindowTitle(0.0f);
					}
					break;

				case SDL_SCANCODE_N:
					SelectDenoiser(activeDenoiser + 1);
					break;

				case SDL_SCANCODE_V:
					vsync = !vsync;
					std::cout << "Vsync: " << (vsync ? "on" : "off") << "\n";
					Resize(0, 0);
					UpdateWindowTitle(0.0f);
					break;

				// Render resolution relative to the display: quality against frame rate
				case SDL_SCANCODE_U:
					SetUpscalingMode(static_cast<RayTracing::UpscalingMode>(
						(static_cast<int>(upscalingMode) + 1) % static_cast<int>(RayTracing::UpscalingMode::Count)));
					break;

				// Exposure, in thirds of a stop like a camera dial
				case SDL_SCANCODE_1:
				case SDL_SCANCODE_2:
				{
					float& exposure = raytracingScene->GetEnvironment().image.exposure;
					exposure += (key == SDL_SCANCODE_2 ? 1.0f : -1.0f) / 3.0f;
					std::cout << "Exposure: " << exposure << " EV\n";
				}
					break;

				// Paths per pixel: quality against frame rate
				case SDL_SCANCODE_3:
				case SDL_SCANCODE_4:
					samplesPerPixel = static_cast<uint32_t>(std::clamp(static_cast<int>(samplesPerPixel) + (key == SDL_SCANCODE_4 ? 1 : -1), 1, 16));
					std::cout << "Samples per pixel: " << samplesPerPixel << "\n";
					break;

				case SDL_SCANCODE_9:
				case SDL_SCANCODE_0:
				{
					// The scene's own setting (saved with it); ApplySceneChanges passes it on
					float& intensity = raytracingScene->GetEnvironment().environmentIntensity;
					intensity = std::max(0.0f, intensity + (key == SDL_SCANCODE_0 ? 0.1f : -0.1f));
					std::cout << "Environment map intensity: " << intensity << "\n";
					break;
				}

				default:
					break;
				}
			}

		}
	}
}
