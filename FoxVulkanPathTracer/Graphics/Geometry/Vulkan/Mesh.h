#pragma once

#include "FoxVulkanPathTracer/Core/Loaders/GLTFLoader.h"
#include "FoxVulkanPathTracer/Graphics/Geometry/Displacement.h"

namespace Fox { namespace Graphics { namespace Vulkan { class ShaderResourceTexture; } } }

namespace Fox {

	namespace Graphics {

		namespace Geometry {
			
			namespace Vulkan {

				class Mesh
				{
				public:
					using IndexType = uint32_t;

					Mesh() = default;

					Mesh(
						VkDevice device, 
						VkPhysicalDevice physicalDevice, 
						VkQueue graphicsQueue,
						uint32_t queueFamilyIndex
					) : device(device), 
						physicalDevice(physicalDevice), 
					    graphicsQueue(graphicsQueue) 
					{
						commandPool = std::make_unique<Fox::Graphics::Vulkan::CommandPool>(device, queueFamilyIndex);
					} 

					Mesh(std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<IndexType>& indices)
						: vertices(vertices), indices(indices) {
					} 

					// Loads a .glb / .gltf file. With displacement enabled, surfaces that have a height source are
					// tessellated and displaced while loading (see Displacement.h).
					void LoadFromGLTF(const std::string& filePath, const Fox::Graphics::Geometry::DisplacementSettings& displacement = {},
						const Fox::Graphics::Geometry::SurfaceDetail& detail = {});
					// LoadFromGLTF in two parts. ParseGLTF reads the file, decodes its images and displaces it: no GPU
					// work, so files can be parsed on several threads at once. LoadFromParsed then uploads the textures
					// (on the thread that owns the queue). ParseGLTF throws if the file cannot be loaded.
					struct ParsedGLTF {
						std::vector<Fox::Core::Loaders::GLTF::VertexData> vertices;
						std::vector<uint32_t> indices;
						std::vector<Fox::Core::Loaders::GLTF::MaterialData> materials;
						std::vector<Fox::Core::Loaders::GLTF::TextureData> textures;
						std::vector<Fox::Core::Loaders::GLTF::LightData> lights;
						std::vector<Fox::Core::Loaders::GLTF::CameraData> cameras;
						std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance> instances;
						std::vector<Fox::Core::Loaders::GLTF::SubmeshData> submeshes;
						std::shared_ptr<Fox::Core::Loaders::GLTF::SkinData> skin;
					};
					// detail: the file's meshes subdivided and displaced as they are read (Displacement.h)
					static ParsedGLTF ParseGLTF(const std::string& filePath, const Fox::Graphics::Geometry::DisplacementSettings& displacement = {},
						const Fox::Graphics::Geometry::SurfaceDetail& detail = {});
					void LoadFromParsed(ParsedGLTF&& parsed);
					// The bindless textures of the file's images, in its order (parsed.textures)
					const std::vector<uint32_t>& GetTextureIndices() const { return textureIndices; }
					// Those that are short of what the texture quality allows, again from the file parsed once more
					void ReloadShortTextures(const ParsedGLTF& parsed);


					void AddTriangle(const Fox::Graphics::Vulkan::Vertex& v0, const Fox::Graphics::Vulkan::Vertex& v1, const Fox::Graphics::Vulkan::Vertex& v2)
					{
						// Try to find current submesh
						if (submeshes.empty() || submeshes.back().IsFull())
						{
							StartNewSubmesh();
						}

						Fox::Graphics::Geometry::Submesh& submesh = submeshes.back();

						// Map unique vertices to indices (avoid duplicates if desired)
						uint32_t i0 = AddVertex(v0);
						uint32_t i1 = AddVertex(v1);
						uint32_t i2 = AddVertex(v2);

						indices.push_back(i0);
						indices.push_back(i1);
						indices.push_back(i2);

						submesh.AddTriangle(i0, i1, i2);
					}

					void AddTriangle(IndexType i0, IndexType i1, IndexType i2, bool startNewSubmesh)
					{
						// Try to find current submesh
						if (submeshes.empty() || submeshes.back().IsFull()) 
						{
							StartNewSubmesh();
						}

						Fox::Graphics::Geometry::Submesh& submesh = submeshes.back();

						indices.push_back(i0);
						indices.push_back(i1);
						indices.push_back(i2);

						submesh.AddTriangle(i0, i1, i2);

						if (startNewSubmesh) {
							StartNewSubmesh();
						}
					}

					uint32_t AddVertex(const Fox::Graphics::Vulkan::Vertex& v)
					{
						if (submeshes.empty() || submeshes.back().IsFull())
						{
							StartNewSubmesh();
						}

						uint32_t index = static_cast<uint32_t>(vertices.size());
						vertices.push_back(v);
						submeshes.back().vertexCount++;
						uint32_t numVertices = GetVertexCountInSubmeshesBeforeLatest();
						return (index - numVertices);
					}


					uint32_t GetVertexCountInSubmeshesBeforeLatest() const {
						uint32_t vertexCount = 0;
						for (auto i = 0; i < submeshes.size() - 1; i++) {
							vertexCount += submeshes[i].vertexCount;
						}
						return vertexCount;
					}

					std::vector<Fox::Graphics::Vulkan::MeshInfo> GetMeshInfos() const {
						std::vector<Fox::Graphics::Vulkan::MeshInfo> infos;

						for (auto& submesh : submeshes) {
							Fox::Graphics::Vulkan::MeshInfo info;
							info.vertexOffset = submesh.vertexOffset;
							info.modelIndex = 0;
							info.indexOffset = submesh.indexOffset;
							info.indexCount = submesh.indexCount;
							infos.push_back(info);
						}

						return infos;
					}

					const std::vector<Fox::Graphics::Vulkan::Vertex>& GetVertices() const { return vertices; }
					const std::vector<IndexType>& GetIndices() const { return indices; }
					const std::vector<Fox::Graphics::Geometry::Submesh>& GetSubmeshes() const { return submeshes; }
					const std::vector<Fox::Graphics::Vulkan::Submesh>& GetSubmeshesForGPU() const { return gpuSubmeshes; }
					const std::vector<Fox::Graphics::Vulkan::Material>& GetMaterials() const { return materials;  }
					const std::vector<Fox::Graphics::Vulkan::Light>& GetLights() const { return lights; }
					// A rigged model's skin (null when the file has none): joints, and per vertex its joints and weights
					const std::shared_ptr<Fox::Core::Loaders::GLTF::SkinData>& GetSkin() const { return skin; }


					const std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& GetInstanceData() const {
						return instances;
					}

				private:
					std::shared_ptr<Fox::Core::Loaders::GLTF::SkinData> skin;
					std::vector<uint32_t> textureIndices;
					std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> Upload(const Fox::Core::Loaders::GLTF::TextureData& texture);
					VkDevice device;  
					VkPhysicalDevice physicalDevice;
					VkQueue graphicsQueue;

					std::unique_ptr<Fox::Graphics::Vulkan::CommandPool> commandPool; 


					std::vector<Fox::Graphics::Vulkan::Vertex> vertices;
					std::vector<IndexType> indices;
					std::vector<Fox::Graphics::Geometry::Submesh> submeshes;
					std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance> instances;
					std::vector<Fox::Graphics::Vulkan::Submesh> gpuSubmeshes;
					std::vector<Fox::Graphics::Vulkan::Material> materials;
					std::vector<Fox::Graphics::Vulkan::Light> lights;

					std::unordered_map<size_t, uint32_t> vertexLookup;

					void StartNewSubmesh()
					{
						Fox::Graphics::Geometry::Submesh sub{};
						sub.vertexOffset = static_cast<uint32_t>(vertices.size());
						sub.indexOffset = static_cast<uint32_t>(indices.size());
						submeshes.push_back(sub);
					}
				};
			}
		}
	}
}