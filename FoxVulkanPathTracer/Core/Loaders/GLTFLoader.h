#pragma once

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "FoxVulkanPathTracer/Graphics/Vulkan/Raytracing/RaytracingInstance.h"

namespace tinygltf {
    class Model;
    class Node;
}

namespace Fox {
    namespace Graphics {
        namespace Geometry {
            struct SurfaceDetail;
            struct SurfaceDetailStats;
        }
    }
}

namespace Fox {

	namespace Core {
	
		namespace Loaders {

            namespace GLTF {

                struct VertexData {
                    float position[3];
                    float normal[3];
                    float texCoord[2];
                    float tangent[4] = { 0.0f, 0.0f, 0.0f, 0.0f }; // xyz + handedness; all zero if the file has none
                };

                struct SubmeshData {
                    uint32_t vertexOffset;
                    uint32_t indexOffset;
                    uint32_t vertexCount;
                    uint32_t indexCount;
                    uint32_t materialIndex;
                };

                struct TextureData {
                    std::vector<unsigned char> pixelData;
                    int width = 0;
                    int height = 0;
                    int componentCount = 0;
                    bool srgb = true; // Colour data (base colour, emissive) is sRGB; data textures are linear
                };

                struct MaterialData {
                    std::string name;
                    float baseColorFactor[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
                    int baseColorTextureIndex = -1;
                    float emissiveFactor[3] = { 0.0f, 0.0f, 0.0f };
                    int emissiveTextureIndex = -1;
                    float emissiveStrength = 1.0f;
                    float roughnessFactor = 1.0f;
                    float metallicFactor = 1.0f;
                    int metallicRoughnessTextureIndex = -1;

                    int normalTextureIndex = -1;
                    float normalScale = 1.0f;

                    // Ambient occlusion (red channel); often the same image as the metallic-roughness one (ORM)
                    int occlusionTextureIndex = -1;
                    float occlusionStrength = 1.0f;

                    float transmissionFactor = 0.0f; // KHR_materials_transmission
                    float specularFactor = 1.0f;     // KHR_materials_specular
                    float ior = 1.5f;                // KHR_materials_ior
                    float thicknessFactor = 0.0f;    // KHR_materials_volume: > 0 turns a transmissive surface into a solid
                    float attenuationColor[3] = { 1.0f, 1.0f, 1.0f };
                    float attenuationDistance = 0.0f; // 0 = infinite: no absorption

                    // KHR_texture_transform of the base colour texture, applied to all textures of the material
                    float uvScale[2] = { 1.0f, 1.0f };
                    float uvRotation = 0.0f;
                    // The material's extras: "uvScroll": [u, v], UV per second (scrolling textures)
                    float uvScroll[2] = { 0.0f, 0.0f };
                    // "uvFlow": seconds: with uvScroll, the textures stream in two crossfading copies (Material::uvFlowPeriod)
                    float uvFlowPeriod = 0.0f;
                    // alphaMode: MASK holes where base colour alpha < alphaCutoff; BLEND soft (negative: stochastic,
                    // see Material::alphaCutoff); OPAQUE 0
                    float alphaCutoff = 0.0f;

                    int lightIndex = -1; // Index into the light list if this surface is also sampled as a light
                };

                // The skin of a rigged model (its first skin): the joints (bones) and how each vertex follows them
                struct SkinJoint {
                    std::string name;
                    int parent = -1;                 // Joint index (in any order: a parent may come after its children)
                    // Its rest pose, local to its parent joint (the glTF node's TRS)
                    glm::vec3 translation{ 0.0f };
                    glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f };
                    glm::vec3 scale{ 1.0f };
                    glm::mat4 preTransform{ 1.0f };  // Nodes between its parent joint (or the scene) and it that are not joints
                    glm::mat4 inverseBind{ 1.0f };   // Model space to the joint's space in the bind pose
                };

                struct SkinData {
                    std::vector<SkinJoint> joints;
                    // Per vertex (parallel to the loader's vertices): up to four joints and weights adding up to 1
                    struct VertexSkin {
                        uint16_t joints[4] = { 0, 0, 0, 0 };
                        float weights[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
                    };
                    std::vector<VertexSkin> vertices;
                    // Per submesh: what it follows. Skinned (vertices in model space, as the skin's bind pose), a joint
                    // rigidly (a mesh that is the child of a bone) or nothing (static). Its node's model space matrix.
                    static constexpr int SKINNED = -2, STATIC = -1;
                    std::vector<int> submeshFollows;
                    std::vector<glm::mat4> submeshNodeMatrix;
                    std::vector<int> submeshNode; // The glTF node of each submesh (while loading)

                    // Morph targets (blend shapes), by name over the whole file (meshes sharing a name move together;
                    // glTF names them in the mesh's extras.targetNames). A file with morph targets but no skin gets a
                    // single still joint ("Root"), so it is placed as a rigged model and deformed like one.
                    struct MorphTarget {
                        std::string name;
                        float weight = 0.0f;               // The file's default (the mesh's weights)
                        // Parallel to morphVertices: offsets in the vertex's own space, as its position and normal are
                        std::vector<glm::vec3> positions;
                        std::vector<glm::vec3> normals;
                        // While loading: the vertices it moves, with their offsets
                        std::vector<uint32_t> loadingVertices;
                        std::vector<glm::vec3> loadingPositions, loadingNormals;
                    };
                    std::vector<MorphTarget> morphs;
                    std::vector<uint32_t> morphVertices;   // Ascending: the loader's vertices any target moves
                };

                enum class LightType { Directional, Point, Spot, QuadAreaLight, EmissiveTriangle };

                struct LightData {
                    std::string name;
                    LightType type = LightType::Point;
                    glm::vec3 color = { 1.0f, 1.0f, 1.0f };
                    float intensity = 1.0f;
                    float range = 0.0f;
                    float innerConeAngle = 0.0f;
                    float outerConeAngle = 0.785398f;
                    glm::vec3 position = { 0.0f, 0.0f, 0.0f };
                    float direction[3] = { 0.0f, 0.0f, -1.0f };
                    glm::vec3 normal;
                    glm::vec3 tangentX;
                    glm::vec3 tangentY;
                    float area;
                };

                enum class CameraType { Perspective, Orthographic };

                struct CameraData {
                    std::string name;
                    CameraType type = CameraType::Perspective;
                    float yfov = 0.785398f;
                    float aspectRatio = 1.6f;
                    float xmag = 1.0f;
                    float ymag = 1.0f;
                    float znear = 0.1f;
                    float zfar = 100.0f;
                    float position[3] = { 0.0f, 0.0f, 0.0f };
                    float targetDirection[3] = { 0.0f, 0.0f, -1.0f };
                    float upDirection[3] = { 0.0f, 1.0f, 0.0f };
                };

                class GLTFLoader {
                public:
                    static bool LoadGLTFBinaryFile(const std::string& filename,
                        std::vector<VertexData>& outVertices, std::vector<uint32_t>& outIndices,
                        std::vector<MaterialData>& outMaterials, std::vector<TextureData>& outTextures,
                        std::vector<LightData>& outLights, std::vector<CameraData>& outCameras,
                        std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& outInstances,
                        std::vector<SubmeshData>& outSubmeshes,
                        SkinData* outSkin = nullptr, // Filled when the file has a skin (joints empty when it has none)
                        // Subdivided and displaced while loading (not the skinned or morphing parts)
                        const Fox::Graphics::Geometry::SurfaceDetail* detail = nullptr,
                        Fox::Graphics::Geometry::SurfaceDetailStats* detailStats = nullptr
                    );

                    // A copy of a model file with its surface detail done, as a new .glb: its meshes subdivided and
                    // displaced, everything else (materials, textures, nodes, animations) as it was. The images go
                    // into the file. Skinned and morphing parts stay as they are. False with error set if it fails.
                    static bool BakeSurfaceDetail(const std::string& source, const std::string& destination,
                        const Fox::Graphics::Geometry::SurfaceDetail& detail, std::string& error,
                        Fox::Graphics::Geometry::SurfaceDetailStats* stats = nullptr);

                    // A new .glb of one mesh (its own space) with one material; emissiveImage: an image file for its
                    // emissive texture (in the file), or empty
                    static bool WriteMeshFile(const std::string& destination, const std::vector<VertexData>& vertices,
                        const std::vector<uint32_t>& indices, const MaterialData& material, const std::string& emissiveImage,
                        std::string& error);

                    static VkTransformMatrixKHR glmToVkTransformMatrix(const glm::mat4& matrix)
                    {
                        // Transpose the matrix first to convert it from column-major to row-major
                        glm::mat4 rowMajor = glm::transpose(matrix);

                        VkTransformMatrixKHR outMatrix;

                        // Copy the top 3 rows (which now contain the original translation and rotation columns)
                        std::memcpy(&outMatrix.matrix, &rowMajor, sizeof(VkTransformMatrixKHR));

                        return outMatrix;
                    }

                private:
                    static VkTransformMatrixKHR ConvertMatrixToVulkanRT(const double m[16]);
                    static glm::mat4 ArrayToGlmMat4(const double m[16]);
                    static Fox::Core::Loaders::GLTF::LightData CreateQuadAreaLightFromGLTF(const std::vector<VertexData>& primitiveVertices,
                        const MaterialData& material,
                        const double worldMatrixArray[16]);

                    static void MultiplyMatrixVector(const double m[16], const float in[4], float out[4]);
                    static void GetNodeMatrix(const tinygltf::Node& node, double matrix[16]);
                    static void MultiplyMatrices(const double a[16], const double b[16], double out[16]);
                    static void TraverseNodes(const tinygltf::Model& model, int nodeIdx, const double parentMatrix[16],
                        std::vector<VertexData>& outVertices, std::vector<uint32_t>& outIndices,
                        std::vector<MaterialData>& outMaterials, std::vector<TextureData>& outTextures,
                        std::vector<LightData>& outLights, std::vector<CameraData>& outCameras,
                        std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& outInstances,
                        std::vector<SubmeshData>& outSubmeshes, std::vector<int>& gltfImageMap, SkinData* outSkin, int skin);

                };
            }
		}
	}
}