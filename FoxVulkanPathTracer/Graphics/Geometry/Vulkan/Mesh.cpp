#include "FoxRenderer.h"

#include <map>
#include <chrono>

namespace Fox {
    namespace Graphics {
        namespace Geometry {
            namespace Vulkan {

                void Mesh::LoadFromGLTF(const std::string& filePath, const Fox::Graphics::Geometry::DisplacementSettings& displacement,
                    const Fox::Graphics::Geometry::SurfaceDetail& detail) {
                    LoadFromParsed(ParseGLTF(filePath, displacement, detail));
                }

                Mesh::ParsedGLTF Mesh::ParseGLTF(const std::string& filePath, const Fox::Graphics::Geometry::DisplacementSettings& displacement,
                    const Fox::Graphics::Geometry::SurfaceDetail& detail) {
                    ParsedGLTF parsed;
                    auto& vertices = parsed.vertices;
                    auto& indices = parsed.indices;
                    auto& materials = parsed.materials;
                    auto& textures = parsed.textures;
                    auto& instances = parsed.instances;
                    auto& submeshes = parsed.submeshes;

                    Fox::Platform::Splash::SetStatus("Loading " + filePath);
                    auto skinData = std::make_shared<Fox::Core::Loaders::GLTF::SkinData>();
                    if (!Fox::Core::Loaders::GLTF::GLTFLoader::LoadGLTFBinaryFile(filePath, vertices, indices, materials, textures, parsed.lights, parsed.cameras, instances, submeshes, skinData.get(),
                        detail.Active() ? &detail : nullptr)) {
                        throw std::runtime_error("Failed to load model: " + filePath);
                    }
                    // Rigged: its vertices follow the skin (displacement would make new vertices without joints)
                    parsed.skin = skinData->joints.empty() ? nullptr : skinData;

                    if (displacement.enabled && !parsed.skin) {
                        Fox::Platform::Splash::SetStatus("Adding surface detail to " + filePath);
                        const auto start = std::chrono::steady_clock::now();
                        const Fox::Graphics::Geometry::DisplacementStats stats =
                            Fox::Graphics::Geometry::ApplyDisplacement(displacement, vertices, indices, submeshes, instances, materials, textures);
                        const float seconds = std::chrono::duration<float>(std::chrono::steady_clock::now() - start).count();

                        std::cout << "Displacement (" << filePath << "): " << stats.displacedMaterials << " materials, "
                            << stats.trianglesBefore << " -> " << stats.trianglesAfter << " triangles, edge length "
                            << stats.edgeLength << ", " << seconds << " s\n";
                    }
                    return parsed;
                }

                std::unique_ptr<Fox::Graphics::Vulkan::ShaderResourceTexture> Mesh::Upload(const Fox::Core::Loaders::GLTF::TextureData& tex) {
                    return Fox::Graphics::Vulkan::ShaderResourceTexture::LoadFromPixelData(device, physicalDevice, commandPool->Get(), graphicsQueue,
                        tex.pixelData.data(), static_cast<uint32_t>(tex.width), static_cast<uint32_t>(tex.height),
                        tex.srgb ? VK_FORMAT_R8G8B8A8_SRGB : VK_FORMAT_R8G8B8A8_UNORM, static_cast<uint32_t>(tex.componentCount));
                }

                void Mesh::ReloadShortTextures(const ParsedGLTF& parsed) {
                    auto& manager = Fox::Graphics::Managers::Vulkan::TextureManager::Get();
                    if (parsed.textures.size() != textureIndices.size()) {
                        return; // Another file by now
                    }
                    for (size_t i = 0; i < textureIndices.size(); i++) {
                        if (manager.IsShort(textureIndices[i])) {
                            manager.Replace(textureIndices[i], Upload(parsed.textures[i]));
                        }
                    }
                }

                void Mesh::LoadFromParsed(ParsedGLTF&& parsed) {
                    const auto& vertices = parsed.vertices;
                    const auto& indices = parsed.indices;
                    const auto& materials = parsed.materials;
                    const auto& textures = parsed.textures;
                    const auto& lights = parsed.lights;
                    const auto& instances = parsed.instances;
                    const auto& submeshes = parsed.submeshes;
                    skin = parsed.skin;

                    this->vertices.clear();
                    this->vertices.reserve(vertices.size());
                    for (const auto& v : vertices) {
                        Fox::Graphics::Vulkan::Vertex vertex{};
                        vertex.position[0] = v.position[0];
                        vertex.position[1] = v.position[1];
                        vertex.position[2] = v.position[2];
                        vertex.uv[0] = v.texCoord[0];
                        vertex.uv[1] = v.texCoord[1];
                        vertex.normal[0] = v.normal[0];
                        vertex.normal[1] = v.normal[1];
                        vertex.normal[2] = v.normal[2];
                        std::memcpy(vertex.tangent, v.tangent, sizeof(vertex.tangent));
                        this->vertices.push_back(vertex);
                    }

                    this->indices = indices;
                    this->instances = instances;

                    this->submeshes.clear();
                    this->submeshes.reserve(submeshes.size());
                    for (size_t i = 0; i < submeshes.size(); i++) {
                        Fox::Graphics::Vulkan::Submesh submesh{};
                        submesh.indexOffset = submeshes[i].indexOffset;
                        submesh.indexCount = submeshes[i].indexCount;
                        submesh.vertexOffset = submeshes[i].vertexOffset;
                        submesh.vertexCount = submeshes[i].vertexCount;
                        submesh.materialIndex = submeshes[i].materialIndex;
                        this->gpuSubmeshes.push_back(submesh);
                    }

                    std::map<int, int> textureMap;
                    textureMap[-1] = -1;

                    int textureSlot = 0;
                    textureIndices.clear();
                    for (const auto& tex : textures) {
                        textureIndices.push_back(Fox::Graphics::Managers::Vulkan::TextureManager::Get().AddBindlessTexture(Upload(tex), true));
                        textureMap[textureSlot++] = static_cast<int>(textureIndices.back());
                    }

                    // Lights first: materials refer to them by index, and unsupported lights are dropped.
                    std::map<int, int> lightMap;
                    lightMap[-1] = -1;

                    for (size_t i = 0; i < lights.size(); i++) {
                        const auto& light = lights[i];
                        lightMap[static_cast<int>(i)] = -1;

                        Fox::Graphics::Vulkan::Light l{};
                        l.type = static_cast<int>(light.type);
                        l.color = light.color * light.intensity;

                        if (light.type == Fox::Core::Loaders::GLTF::LightType::QuadAreaLight) {
                            l.area = light.area;
                            l.position = light.position;
                            l.normal = light.normal;
                            l.tangentX = light.tangentX;
                            l.tangentY = light.tangentY;
                        }
                        else if (light.type == Fox::Core::Loaders::GLTF::LightType::Directional) {
                            // The shader expects the direction *towards* the light in the normal field.
                            l.normal = -glm::normalize(glm::vec3(light.direction[0], light.direction[1], light.direction[2]));
                        }
                        else {
                            // Point and spot lights are parsed but not shaded yet (see lights.slang).
                            continue;
                        }

                        lightMap[static_cast<int>(i)] = static_cast<int>(this->lights.size());
                        this->lights.push_back(l);
                    }

                    for (const auto& source : materials) {
                        Fox::Graphics::Vulkan::Material mat;

                        std::memcpy(mat.baseColor, source.baseColorFactor, sizeof(mat.baseColor));

                        for (int c = 0; c < 3; c++) {
                            mat.emissive[c] = source.emissiveFactor[c] * source.emissiveStrength;
                        }

                        mat.roughness = source.roughnessFactor;
                        mat.metallic = source.metallicFactor;
                        mat.transmission = source.transmissionFactor;
                        mat.specularWeight = source.specularFactor;

                        // A volume turns a transmissive surface into a refracting solid (see Material::ior)
                        if (source.thicknessFactor > 0.0f && source.transmissionFactor > 0.0f) {
                            mat.ior = std::max(source.ior, 1.0f);
                            mat.SetAttenuation(source.attenuationColor, source.attenuationDistance);
                        }
                        mat.normalScale = source.normalScale;

                        mat.baseColorTexture = textureMap[source.baseColorTextureIndex];
                        mat.metallicRoughnessTexture = textureMap[source.metallicRoughnessTextureIndex];
                        mat.normalTexture = textureMap[source.normalTextureIndex];
                        mat.emissiveTexture = textureMap[source.emissiveTextureIndex];
                        mat.occlusionTexture = textureMap[source.occlusionTextureIndex];
                        mat.occlusionStrength = source.occlusionStrength;

                        mat.uvScale[0] = source.uvScale[0];
                        mat.uvScale[1] = source.uvScale[1];
                        mat.uvRotation = source.uvRotation;
                        // Scrolled in tiled UV, like the offset it gives
                        mat.uvScroll[0] = source.uvScroll[0] * source.uvScale[0];
                        mat.uvScroll[1] = source.uvScroll[1] * source.uvScale[1];
                        mat.uvFlowPeriod = source.uvFlowPeriod;
                        mat.alphaCutoff = source.alphaCutoff;

                        mat.lightIndex = lightMap[source.lightIndex];

                        this->materials.push_back(mat);
                    }
                }

            }
        }
    }
}