#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Core/Loaders/GLTFLoader.h"

#include <vector>
#include <string>
#include <iostream>
#include <cstdint>
#include <algorithm>
#include <vulkan/vulkan.h>

#include <glm/glm.hpp>
#include <glm/gtc/type_ptr.hpp>
#include <glm/gtx/matrix_decompose.hpp>
#include <glm/gtx/quaternion.hpp>
#include <vector>
#include <string>
#include <sstream>
#include <iostream>

#define TINYGLTF_IMPLEMENTATION
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "FoxVulkanPathTracer/Core/TinyGLTF/tinygltf.h"

namespace Fox {

	namespace Core {

		namespace Loaders {

            namespace GLTF {

                namespace {
                    // A VEC3 accessor as floats (float, or normalized signed bytes or shorts: KHR_mesh_quantization),
                    // sparse ones included (Blender writes morph targets sparse). No buffer view: zeros.
                    std::vector<glm::vec3> ReadVec3(const tinygltf::Model& model, int index) {
                        std::vector<glm::vec3> out;
                        if (index < 0 || index >= static_cast<int>(model.accessors.size())) {
                            return out;
                        }
                        const tinygltf::Accessor& accessor = model.accessors[index];
                        out.assign(accessor.count, glm::vec3(0.0f));
                        if (accessor.type != TINYGLTF_TYPE_VEC3) {
                            return out;
                        }
                        const int type = accessor.componentType;
                        const size_t size = type == TINYGLTF_COMPONENT_TYPE_FLOAT ? 4
                            : (type == TINYGLTF_COMPONENT_TYPE_SHORT || type == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) ? 2 : 1;
                        auto component = [&](const unsigned char* p) -> float {
                            switch (type) {
                            case TINYGLTF_COMPONENT_TYPE_FLOAT: { float f; std::memcpy(&f, p, 4); return f; }
                            case TINYGLTF_COMPONENT_TYPE_SHORT: { int16_t v; std::memcpy(&v, p, 2); return std::max(v / 32767.0f, -1.0f); }
                            case TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT: { uint16_t v; std::memcpy(&v, p, 2); return v / 65535.0f; }
                            case TINYGLTF_COMPONENT_TYPE_BYTE: return std::max(static_cast<int8_t>(*p) / 127.0f, -1.0f);
                            default: return *p / 255.0f;
                            }
                        };
                        if (accessor.bufferView >= 0 && accessor.bufferView < static_cast<int>(model.bufferViews.size())) {
                            const tinygltf::BufferView& view = model.bufferViews[accessor.bufferView];
                            const size_t stride = view.byteStride ? view.byteStride : 3 * size;
                            const auto& buffer = model.buffers[view.buffer].data;
                            const size_t start = view.byteOffset + accessor.byteOffset;
                            for (size_t i = 0; i < accessor.count && start + i * stride + 3 * size <= buffer.size(); i++) {
                                for (int c = 0; c < 3; c++) {
                                    out[i][c] = component(&buffer[start + i * stride + c * size]);
                                }
                            }
                        }
                        if (accessor.sparse.isSparse && accessor.sparse.indices.bufferView >= 0 && accessor.sparse.values.bufferView >= 0) {
                            const tinygltf::BufferView& indexView = model.bufferViews[accessor.sparse.indices.bufferView];
                            const tinygltf::BufferView& valueView = model.bufferViews[accessor.sparse.values.bufferView];
                            const unsigned char* indices = &model.buffers[indexView.buffer].data[indexView.byteOffset + accessor.sparse.indices.byteOffset];
                            const unsigned char* values = &model.buffers[valueView.buffer].data[valueView.byteOffset + accessor.sparse.values.byteOffset];
                            const int indexType = accessor.sparse.indices.componentType;
                            for (int k = 0; k < accessor.sparse.count; k++) {
                                uint32_t i = 0;
                                if (indexType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) std::memcpy(&i, indices + k * 4, 4);
                                else if (indexType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) { uint16_t v; std::memcpy(&v, indices + k * 2, 2); i = v; }
                                else i = indices[k];
                                if (i >= out.size()) continue;
                                for (int c = 0; c < 3; c++) {
                                    out[i][c] = component(values + (k * 3 + c) * size);
                                }
                            }
                        }
                        return out;
                    }

                    // A primitive's morph targets into the file's (by name), for its vertices [first, first + count)
                    void ReadMorphTargets(const tinygltf::Model& model, const tinygltf::Mesh& mesh, const tinygltf::Primitive& primitive,
                        size_t first, size_t count, size_t vertexTotal, SkinData& skin) {
                        std::vector<std::string> names;
                        if (mesh.extras.IsObject() && mesh.extras.Has("targetNames")) {
                            const tinygltf::Value& list = mesh.extras.Get("targetNames");
                            for (size_t i = 0; i < list.ArrayLen(); i++) {
                                names.push_back(list.Get(static_cast<int>(i)).IsString() ? list.Get(static_cast<int>(i)).Get<std::string>() : std::string());
                            }
                        }
                        for (size_t t = 0; t < primitive.targets.size(); t++) {
                            const std::string name = t < names.size() && !names[t].empty() ? names[t] : "Morph " + std::to_string(t);
                            auto found = std::find_if(skin.morphs.begin(), skin.morphs.end(), [&](const SkinData::MorphTarget& m) { return m.name == name; });
                            if (found == skin.morphs.end()) {
                                SkinData::MorphTarget target;
                                target.name = name;
                                target.weight = t < mesh.weights.size() ? static_cast<float>(mesh.weights[t]) : 0.0f;
                                skin.morphs.push_back(std::move(target));
                                found = skin.morphs.end() - 1;
                            }
                            found->positions.resize(vertexTotal, glm::vec3(0.0f));
                            found->normals.resize(vertexTotal, glm::vec3(0.0f));
                            const auto& attributes = primitive.targets[t];
                            if (auto it = attributes.find("POSITION"); it != attributes.end()) {
                                const std::vector<glm::vec3> offsets = ReadVec3(model, it->second);
                                for (size_t i = 0; i < count && i < offsets.size(); i++) found->positions[first + i] = offsets[i];
                            }
                            if (auto it = attributes.find("NORMAL"); it != attributes.end()) {
                                const std::vector<glm::vec3> offsets = ReadVec3(model, it->second);
                                for (size_t i = 0; i < count && i < offsets.size(); i++) found->normals[first + i] = offsets[i];
                            }
                        }
                    }
                }

            namespace {
                // An image of a file as stored in it (PNG, JPEG), before decoding
                struct EncodedImage {
                    std::vector<unsigned char> bytes;
                    int requiredWidth = 0;
                    int requiredHeight = 0;
                };

                // tinygltf's image callback: keeps the encoded bytes, by image index
                bool KeepEncoded(tinygltf::Image*, const int index, std::string*, std::string*, int requiredWidth, int requiredHeight,
                    const unsigned char* bytes, int size, void* userData) {
                    auto& encoded = *static_cast<std::vector<EncodedImage>*>(userData);
                    if (index < 0) {
                        return false;
                    }
                    if (static_cast<size_t>(index) >= encoded.size()) {
                        encoded.resize(static_cast<size_t>(index) + 1);
                    }
                    encoded[index].bytes.assign(bytes, bytes + std::max(size, 0));
                    encoded[index].requiredWidth = requiredWidth;
                    encoded[index].requiredHeight = requiredHeight;
                    return true;
                }

                // Decodes the kept images in parallel, with tinygltf's own decoder. False with err set when one cannot
                // be decoded (the load fails, as it did when tinygltf decoded them).
                bool DecodeImages(tinygltf::Model& model, std::vector<EncodedImage>& encoded, std::string& err, std::string& warn) {
                    const size_t count = std::min(encoded.size(), model.images.size());
                    std::vector<std::string> errors(count), warnings(count);
                    std::vector<char> decoded(count, 1);
                    Fox::Core::ParallelFor(count, [&](size_t i) {
                        EncodedImage& image = encoded[i];
                        if (image.bytes.empty()) {
                            return;
                        }
                        decoded[i] = tinygltf::LoadImageData(&model.images[i], static_cast<int>(i), &errors[i], &warnings[i],
                            image.requiredWidth, image.requiredHeight, image.bytes.data(), static_cast<int>(image.bytes.size()), nullptr) ? 1 : 0;
                        std::vector<unsigned char>().swap(image.bytes);
                    });
                    bool ok = true;
                    for (size_t i = 0; i < count; i++) {
                        warn += warnings[i];
                        err += errors[i];
                        ok = ok && decoded[i];
                    }
                    return ok;
                }
            }

            bool GLTFLoader::LoadGLTFBinaryFile(const std::string& filename,
                std::vector<VertexData>& outVertices, std::vector<uint32_t>& outIndices,
                std::vector<MaterialData>& outMaterials, std::vector<TextureData>& outTextures,
                std::vector<LightData>& outLights, std::vector<CameraData>& outCameras,
                std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& outInstances,
                std::vector<SubmeshData>& outSubmeshes,
                SkinData* outSkin
            )
            {
                tinygltf::Model model;
                tinygltf::TinyGLTF loader;
                std::string err, warn;

                // The images are kept encoded while the file is parsed (tinygltf would decode them one by one),
                // then decoded on all cores at once: decoding is most of the time a file takes
                std::vector<EncodedImage> encoded;
                loader.SetImageLoader(KeepEncoded, &encoded);

                const bool isBinary = filename.size() >= 4 && filename.compare(filename.size() - 4, 4, ".glb") == 0;
                    const std::string file = Fox::Core::Project::Resolve(filename); // The project's, else the engine's
                    bool loaded = isBinary
                        ? loader.LoadBinaryFromFile(&model, &err, &warn, file)
                        : loader.LoadASCIIFromFile(&model, &err, &warn, file);
                    if (loaded) {
                        loaded = DecodeImages(model, encoded, err, warn);
                    }

                    if (!warn.empty()) std::cerr << "glTF warning (" << filename << "): " << warn << "\n";
                    if (!loaded) {
                        std::cerr << "Failed to load glTF file " << filename << ": " << err << "\n";
                        return false;
                    }

                std::vector<int> gltfImageMap(model.images.size(), -1);
                double identityMatrix[16] = { 1,0,0,0,  0,1,0,0,  0,0,1,0,  0,0,0,1 };

                // The skin: the first one a mesh of the file uses
                int skin = -1;
                std::vector<int> nodeParent(model.nodes.size(), -1);
                for (size_t n = 0; n < model.nodes.size(); n++) {
                    for (int child : model.nodes[n].children) {
                        if (child >= 0 && child < static_cast<int>(nodeParent.size())) nodeParent[child] = static_cast<int>(n);
                    }
                }
                if (outSkin) {
                    *outSkin = SkinData{};
                    for (const tinygltf::Node& node : model.nodes) {
                        if (node.mesh >= 0 && node.skin >= 0 && node.skin < static_cast<int>(model.skins.size())) {
                            skin = node.skin;
                            break;
                        }
                    }
                }

                int sceneIdx = model.defaultScene >= 0 ? model.defaultScene : 0;
                if (model.scenes.size() > 0) {
                    const tinygltf::Scene& scene = model.scenes[sceneIdx];
                    for (int rootNodeIdx : scene.nodes) {
                        TraverseNodes(model, rootNodeIdx, identityMatrix,
                            outVertices, outIndices, outMaterials, outTextures,
                            outLights, outCameras, outInstances, outSubmeshes, gltfImageMap, outSkin, skin);
                    }
                }

                if (outSkin && skin >= 0) {
                    const tinygltf::Skin& gltfSkin = model.skins[skin];
                    std::vector<int> jointOfNode(model.nodes.size(), -1);
                    for (size_t j = 0; j < gltfSkin.joints.size(); j++) {
                        if (gltfSkin.joints[j] >= 0 && gltfSkin.joints[j] < static_cast<int>(model.nodes.size())) jointOfNode[gltfSkin.joints[j]] = static_cast<int>(j);
                    }
                    auto nodeMatrix = [&](int n) {
                        double m[16];
                        GetNodeMatrix(model.nodes[n], m);
                        return ArrayToGlmMat4(m);
                    };

                    // Inverse bind matrices: a MAT4 float accessor, one per joint (identity when there is none)
                    std::vector<glm::mat4> inverseBinds(gltfSkin.joints.size(), glm::mat4(1.0f));
                    if (gltfSkin.inverseBindMatrices >= 0) {
                        const auto& accessor = model.accessors[gltfSkin.inverseBindMatrices];
                        const auto& view = model.bufferViews[accessor.bufferView];
                        const unsigned char* data = &model.buffers[view.buffer].data[view.byteOffset + accessor.byteOffset];
                        const size_t stride = view.byteStride ? view.byteStride : 16 * sizeof(float);
                        for (size_t j = 0; j < inverseBinds.size() && j < accessor.count; j++) {
                            std::memcpy(&inverseBinds[j][0][0], data + j * stride, 16 * sizeof(float));
                        }
                    }

                    for (size_t j = 0; j < gltfSkin.joints.size(); j++) {
                        const int n = gltfSkin.joints[j];
                        const tinygltf::Node& node = model.nodes[n];
                        SkinJoint joint;
                        joint.name = node.name.empty() ? "Joint " + std::to_string(j) : node.name;
                        joint.inverseBind = inverseBinds[j];
                        if (node.matrix.size() == 16) {
                            glm::vec3 skew;
                            glm::vec4 perspective;
                            glm::decompose(nodeMatrix(n), joint.scale, joint.rotation, joint.translation, skew, perspective);
                        }
                        else {
                            if (node.translation.size() == 3) joint.translation = glm::vec3(node.translation[0], node.translation[1], node.translation[2]);
                            if (node.rotation.size() == 4) joint.rotation = glm::quat(static_cast<float>(node.rotation[3]), static_cast<float>(node.rotation[0]),
                                static_cast<float>(node.rotation[1]), static_cast<float>(node.rotation[2]));
                            if (node.scale.size() == 3) joint.scale = glm::vec3(node.scale[0], node.scale[1], node.scale[2]);
                        }
                        // Up to its parent joint, through any nodes that are not joints (the armature's own node)
                        glm::mat4 pre(1.0f);
                        for (int a = nodeParent[n]; a >= 0; a = nodeParent[a]) {
                            if (jointOfNode[a] >= 0) {
                                joint.parent = jointOfNode[a];
                                break;
                            }
                            pre = nodeMatrix(a) * pre;
                        }
                        joint.preTransform = pre;
                        outSkin->joints.push_back(joint);
                    }

                    // What each submesh follows: the skin, the bone it hangs from, or nothing
                    for (size_t i = 0; i < outSkin->submeshNode.size(); i++) {
                        const int n = outSkin->submeshNode[i];
                        int follows = SkinData::STATIC;
                        if (model.nodes[n].skin == skin) {
                            follows = SkinData::SKINNED;
                        }
                        else {
                            for (int a = n; a >= 0; a = nodeParent[a]) {
                                if (jointOfNode[a] >= 0) {
                                    follows = jointOfNode[a];
                                    break;
                                }
                            }
                        }
                        outSkin->submeshFollows.push_back(follows);
                    }
                }
                if (outSkin) {
                    outSkin->vertices.resize(outVertices.size());
                    outSkin->submeshNode.clear();
                    for (SkinData::MorphTarget& target : outSkin->morphs) {
                        target.positions.resize(outVertices.size(), glm::vec3(0.0f));
                        target.normals.resize(outVertices.size(), glm::vec3(0.0f));
                    }
                    if (outSkin->joints.empty() && !outSkin->morphs.empty()) {
                        // Morphs without a skin: one joint that never moves (every part follows nothing: STATIC)
                        SkinJoint root;
                        root.name = "Root";
                        outSkin->joints.push_back(root);
                        outSkin->submeshFollows.clear();
                    }
                    if (outSkin->joints.empty()) {
                        *outSkin = SkinData{};
                    }
                }
                return true;
            }

            glm::mat4 GLTFLoader::ArrayToGlmMat4(const double m[16]) {
                return glm::mat4(
                    static_cast<float>(m[0]), static_cast<float>(m[1]), static_cast<float>(m[2]), static_cast<float>(m[3]),
                    static_cast<float>(m[4]), static_cast<float>(m[5]), static_cast<float>(m[6]), static_cast<float>(m[7]),
                    static_cast<float>(m[8]), static_cast<float>(m[9]), static_cast<float>(m[10]), static_cast<float>(m[11]),
                    static_cast<float>(m[12]), static_cast<float>(m[13]), static_cast<float>(m[14]), static_cast<float>(m[15])
                );
            }

            Fox::Core::Loaders::GLTF::LightData GLTFLoader::CreateQuadAreaLightFromGLTF( 
                const std::vector<VertexData>& primitiveVertices,
                const MaterialData& material,
                const double worldMatrixArray[16])
            {
                Fox::Core::Loaders::GLTF::LightData outLight{};

                // 1. Transform quad corners into World Space
                glm::mat4 worldMat = ArrayToGlmMat4(worldMatrixArray);

                // Assuming a standard quad has 4 sequential vertices forming a loop (or extracted via indices)
                glm::vec3 p0 = glm::vec3(worldMat * glm::vec4(primitiveVertices[0].position[0], primitiveVertices[0].position[1], primitiveVertices[0].position[2], 1.0f));
                glm::vec3 p1 = glm::vec3(worldMat * glm::vec4(primitiveVertices[1].position[0], primitiveVertices[1].position[1], primitiveVertices[1].position[2], 1.0f));
                glm::vec3 p2 = glm::vec3(worldMat * glm::vec4(primitiveVertices[2].position[0], primitiveVertices[2].position[1], primitiveVertices[2].position[2], 1.0f));
                glm::vec3 p3 = glm::vec3(worldMat * glm::vec4(primitiveVertices[3].position[0], primitiveVertices[3].position[1], primitiveVertices[3].position[2], 1.0f));

                // 2. Position (Geometric Center of the Quad)
                glm::vec3 position = (p0 + p1 + p2 + p3) * 0.25f;
                outLight.position = position;

                // 3. Tangent Axes
                // Calculate full vectors spanning across the quad surface edges
                glm::vec3 edgeY = p1 - p0;
                glm::vec3 edgeX = p3 - p0;

                // Your struct states tangentX/Y spans *half* the width/height
                outLight.tangentX = edgeX * 0.5f;
                outLight.tangentY = edgeY * 0.5f;

                // 4. Normal Vector
                // Surface normal derived from cross-product of the edge vectors
                outLight.normal = glm::normalize(glm::cross(edgeX, edgeY));

                // 5. Area Calculation (Magnitude of cross product yields full area of the parallelogram)
                outLight.area = glm::length(glm::cross(edgeX, edgeY));

                // 6. Color Assignment (Emissive Factor scaled by Emissive Strength)
                outLight.color.x = material.emissiveFactor[0];
                outLight.color.y = material.emissiveFactor[1];
                outLight.color.z = material.emissiveFactor[2];
                outLight.intensity = material.emissiveStrength;

                // 7. Light Type Identifier
                outLight.type = LightType::QuadAreaLight; // Quad Area Light

                return outLight;
            }

            VkTransformMatrixKHR GLTFLoader::ConvertMatrixToVulkanRT(const double m[16]) {
                VkTransformMatrixKHR outMatrix;
                outMatrix.matrix[0][0] = static_cast<float>(m[0]);
                outMatrix.matrix[0][1] = static_cast<float>(m[4]);
                outMatrix.matrix[0][2] = static_cast<float>(m[8]);
                outMatrix.matrix[0][3] = static_cast<float>(m[12]);

                outMatrix.matrix[1][0] = static_cast<float>(m[1]);
                outMatrix.matrix[1][1] = static_cast<float>(m[5]);
                outMatrix.matrix[1][2] = static_cast<float>(m[9]);
                outMatrix.matrix[1][3] = static_cast<float>(m[13]);

                outMatrix.matrix[2][0] = static_cast<float>(m[2]);
                outMatrix.matrix[2][1] = static_cast<float>(m[6]);
                outMatrix.matrix[2][2] = static_cast<float>(m[10]);
                outMatrix.matrix[2][3] = static_cast<float>(m[14]);
                return outMatrix;
            }

            void GLTFLoader::MultiplyMatrixVector(const double m[16], const float in[4], float out[4]) {
                out[0] = static_cast<float>(m[0] * in[0] + m[4] * in[1] + m[8] * in[2] + m[12] * in[3]);
                out[1] = static_cast<float>(m[1] * in[0] + m[5] * in[1] + m[9] * in[2] + m[13] * in[3]);
                out[2] = static_cast<float>(m[2] * in[0] + m[6] * in[1] + m[10] * in[2] + m[14] * in[3]);
                out[3] = static_cast<float>(m[3] * in[0] + m[7] * in[1] + m[11] * in[2] + m[15] * in[3]);
            }

            void GLTFLoader::GetNodeMatrix(const tinygltf::Node& node, double matrix[16]) {
                if (node.matrix.size() == 16) {
                    std::copy(node.matrix.begin(), node.matrix.end(), matrix);
                    return;
                }

                glm::vec3 translation(0.0f);
                glm::quat rotation(1.0f, 0.0f, 0.0f, 0.0f);
                glm::vec3 scale(1.0f);

                if (node.translation.size() == 3) {
                    translation = glm::vec3(node.translation[0], node.translation[1], node.translation[2]);
                }
                if (node.rotation.size() == 4) {
                    rotation = glm::quat(
                        static_cast<float>(node.rotation[3]), // W
                        static_cast<float>(node.rotation[0]), // X
                        static_cast<float>(node.rotation[1]), // Y
                        static_cast<float>(node.rotation[2])  // Z
                    );
                }
                if (node.scale.size() == 3) {
                    scale = glm::vec3(node.scale[0], node.scale[1], node.scale[2]);
                }

                glm::mat4 T = glm::translate(glm::mat4(1.0f), translation);
                glm::mat4 R = glm::toMat4(rotation);
                glm::mat4 S = glm::scale(glm::mat4(1.0f), scale);

                glm::mat4 nodeTransform = T * R * S;

                const float* pSource = glm::value_ptr(nodeTransform);
                for (int i = 0; i < 16; ++i) {
                    matrix[i] = static_cast<double>(pSource[i]);
                }
            }

            void GLTFLoader::MultiplyMatrices(const double a[16], const double b[16], double out[16]) {
                for (int i = 0; i < 4; ++i) {
                    for (int j = 0; j < 4; ++j) {
                        out[i * 4 + j] = 0.0;
                        for (int k = 0; k < 4; ++k) {
                            out[i * 4 + j] += a[i * 4 + k] * b[k * 4 + j];
                        }
                    }
                }
            }

            void GLTFLoader::TraverseNodes(const tinygltf::Model& model, int nodeIdx, const double parentMatrix[16],
                std::vector<VertexData>& outVertices, std::vector<uint32_t>& outIndices,
                std::vector<MaterialData>& outMaterials, std::vector<TextureData>& outTextures,
                std::vector<LightData>& outLights, std::vector<CameraData>& outCameras,
                std::vector<Fox::Graphics::Vulkan::RayTracing::RayTracingInstance>& outInstances,
                std::vector<SubmeshData>& outSubmeshes, std::vector<int>& gltfImageMap, SkinData* outSkin, int skin)
            {
                const tinygltf::Node& node = model.nodes[nodeIdx];

                double localMatrix[16];
                GetNodeMatrix(node, localMatrix);

                double worldMatrix[16];
                MultiplyMatrices(parentMatrix, localMatrix, worldMatrix);

                float origin[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
                float forward[4] = { 0.0f, 0.0f, -1.0f, 0.0f };
                float up[4] = { 0.0f, 1.0f, 0.0f, 0.0f };
                float transformed[4];

                // 1. Cameras
                if (node.camera >= 0 && node.camera < model.cameras.size()) {
                    const tinygltf::Camera& gltfCam = model.cameras[node.camera];
                    CameraData cam;
                    cam.name = gltfCam.name;

                    if (gltfCam.type == "perspective") {
                        cam.type = CameraType::Perspective;
                        cam.yfov = static_cast<float>(gltfCam.perspective.yfov);
                        cam.aspectRatio = static_cast<float>(gltfCam.perspective.aspectRatio);
                        cam.znear = static_cast<float>(gltfCam.perspective.znear);
                        cam.zfar = static_cast<float>(gltfCam.perspective.zfar);
                    } else {
                        cam.type = CameraType::Orthographic;
                        cam.xmag = static_cast<float>(gltfCam.orthographic.xmag);
                        cam.ymag = static_cast<float>(gltfCam.orthographic.ymag);
                        cam.znear = static_cast<float>(gltfCam.orthographic.znear);
                        cam.zfar = static_cast<float>(gltfCam.orthographic.zfar);
                    }

                    MultiplyMatrixVector(worldMatrix, origin, transformed);
                    cam.position[0] = transformed[0]; cam.position[1] = transformed[1]; cam.position[2] = transformed[2];

                    MultiplyMatrixVector(worldMatrix, forward, transformed);
                    cam.targetDirection[0] = transformed[0]; cam.targetDirection[1] = transformed[1]; cam.targetDirection[2] = transformed[2];

                    MultiplyMatrixVector(worldMatrix, up, transformed);
                    cam.upDirection[0] = transformed[0]; cam.upDirection[1] = transformed[1]; cam.upDirection[2] = transformed[2];

                    outCameras.push_back(cam);
                }

                // 2. Lights (KHR_lights_punctual)
                if (node.extensions.find("KHR_lights_punctual") != node.extensions.end()) {
                    const auto& ext = node.extensions.at("KHR_lights_punctual");
                    if (ext.IsObject() && ext.Has("light")) {
                        int lightIndex = static_cast<int>(ext.Get("light").GetNumberAsInt());
                        if (lightIndex >= 0 && lightIndex < model.lights.size()) {
                            const tinygltf::Light& gltfLight = model.lights[lightIndex];
                            LightData light;
                            light.name = gltfLight.name;
                            light.intensity = static_cast<float>(gltfLight.intensity);
                            light.range = static_cast<float>(gltfLight.range);

                            light.color[0] = gltfLight.color.size() > 0 ? static_cast<float>(gltfLight.color[0]) : 1.0f;
                            light.color[1] = gltfLight.color.size() > 1 ? static_cast<float>(gltfLight.color[1]) : 1.0f;
                            light.color[2] = gltfLight.color.size() > 2 ? static_cast<float>(gltfLight.color[2]) : 1.0f;

                            if (gltfLight.type == "directional") light.type = LightType::Directional;
                            else if (gltfLight.type == "spot") {
                                light.type = LightType::Spot;
                                light.innerConeAngle = static_cast<float>(gltfLight.spot.innerConeAngle);
                                light.outerConeAngle = static_cast<float>(gltfLight.spot.outerConeAngle);
                            } else light.type = LightType::Point;

                            MultiplyMatrixVector(worldMatrix, origin, transformed);
                            light.position[0] = transformed[0]; light.position[1] = transformed[1]; light.position[2] = transformed[2];

                            MultiplyMatrixVector(worldMatrix, forward, transformed);
                            light.direction[0] = transformed[0]; light.direction[1] = transformed[1]; light.direction[2] = transformed[2];

                            outLights.push_back(light);
                        }
                    }
                }

                // 3. Mesh Geometry
                if (node.mesh >= 0 && node.mesh < model.meshes.size()) {
                    const auto& mesh = model.meshes[node.mesh];
                    for (const auto& primitive : mesh.primitives) {

                        if (primitive.attributes.find("POSITION") == primitive.attributes.end()) continue;

                        uint32_t vertexOffset = static_cast<uint32_t>(outVertices.size());
                        uint32_t indexOffset = static_cast<uint32_t>(outIndices.size());

                        // --- Material Extraction ---
                        MaterialData currentMaterial;

                        // Registers the image behind a glTF texture (once) and returns its index in outTextures.
                        // srgb tells how the pixels must be interpreted: colours are sRGB, data (normals, roughness) is linear.
                        auto resolveTexture = [&](int textureIndex, bool srgb) -> int {
                            if (textureIndex < 0 || textureIndex >= static_cast<int>(model.textures.size())) return -1;

                            int srcImg = model.textures[textureIndex].source;
                            if (srcImg < 0 || srcImg >= static_cast<int>(model.images.size())) return -1;

                            if (gltfImageMap[srcImg] == -1) {
                                const auto& img = model.images[srcImg];
                                TextureData tex{ img.image, img.width, img.height, img.component };
                                tex.srgb = srgb;
                                outTextures.push_back(tex);
                                gltfImageMap[srcImg] = static_cast<int>(outTextures.size() - 1);
                            }

                            return gltfImageMap[srcImg];
                        };

                        // Reads a numeric member of a material extension, or returns fallback.
                        auto extensionNumber = [](const tinygltf::ExtensionMap& extensions, const char* extension, const char* member, float fallback) -> float {
                            auto it = extensions.find(extension);
                            if (it == extensions.end() || !it->second.IsObject() || !it->second.Has(member)) return fallback;
                            return static_cast<float>(it->second.Get(member).GetNumberAsDouble());
                        };

                        if (primitive.material >= 0 && primitive.material < model.materials.size()) {
                            const auto& mat = model.materials[primitive.material];
                            const auto& pbr = mat.pbrMetallicRoughness;

                            currentMaterial.name = mat.name;

                            for (int c = 0; c < 4; c++) {
                                currentMaterial.baseColorFactor[c] = static_cast<float>(pbr.baseColorFactor[c]);
                            }
                            currentMaterial.metallicFactor = static_cast<float>(pbr.metallicFactor);
                            currentMaterial.roughnessFactor = static_cast<float>(pbr.roughnessFactor);

                            currentMaterial.baseColorTextureIndex = resolveTexture(pbr.baseColorTexture.index, true);
                            // Packed texture: G = roughness, B = metallic
                            currentMaterial.metallicRoughnessTextureIndex = resolveTexture(pbr.metallicRoughnessTexture.index, false);
                            currentMaterial.emissiveTextureIndex = resolveTexture(mat.emissiveTexture.index, true);
                            currentMaterial.normalTextureIndex = resolveTexture(mat.normalTexture.index, false);
                            currentMaterial.normalScale = static_cast<float>(mat.normalTexture.scale);
                            currentMaterial.occlusionTextureIndex = resolveTexture(mat.occlusionTexture.index, false);
                            currentMaterial.occlusionStrength = static_cast<float>(mat.occlusionTexture.strength);

                            if (mat.emissiveFactor.size() >= 3) {
                                for (int c = 0; c < 3; c++) {
                                    currentMaterial.emissiveFactor[c] = static_cast<float>(mat.emissiveFactor[c]);
                                }
                            }

                            currentMaterial.emissiveStrength = extensionNumber(mat.extensions, "KHR_materials_emissive_strength", "emissiveStrength", 1.0f);
                            currentMaterial.transmissionFactor = extensionNumber(mat.extensions, "KHR_materials_transmission", "transmissionFactor", 0.0f);
                            currentMaterial.specularFactor = extensionNumber(mat.extensions, "KHR_materials_specular", "specularFactor", 1.0f);
                            currentMaterial.ior = extensionNumber(mat.extensions, "KHR_materials_ior", "ior", 1.5f);
                            currentMaterial.thicknessFactor = extensionNumber(mat.extensions, "KHR_materials_volume", "thicknessFactor", 0.0f);
                            currentMaterial.attenuationDistance = extensionNumber(mat.extensions, "KHR_materials_volume", "attenuationDistance", 0.0f);
                            if (auto volume = mat.extensions.find("KHR_materials_volume"); volume != mat.extensions.end()
                                && volume->second.IsObject() && volume->second.Has("attenuationColor")) {
                                const auto& color = volume->second.Get("attenuationColor");
                                for (int c = 0; c < 3 && c < static_cast<int>(color.ArrayLen()); c++) {
                                    currentMaterial.attenuationColor[c] = static_cast<float>(color.Get(c).GetNumberAsDouble());
                                }
                            }

                            // KHR_texture_transform (tiling). Exporters write the same transform on every texture of a material.
                            auto transformIt = pbr.baseColorTexture.extensions.find("KHR_texture_transform");
                            if (transformIt != pbr.baseColorTexture.extensions.end() && transformIt->second.IsObject()) {
                                const auto& transform = transformIt->second;
                                if (transform.Has("scale") && transform.Get("scale").ArrayLen() == 2) {
                                    currentMaterial.uvScale[0] = static_cast<float>(transform.Get("scale").Get(0).GetNumberAsDouble());
                                    currentMaterial.uvScale[1] = static_cast<float>(transform.Get("scale").Get(1).GetNumberAsDouble());
                                }
                                if (transform.Has("rotation")) {
                                    currentMaterial.uvRotation = static_cast<float>(transform.Get("rotation").GetNumberAsDouble());
                                }
                            }

                            // Scrolling textures: "uvScroll": [u, v] in the material's extras (Blender: a custom property)
                            if (mat.extras.IsObject() && mat.extras.Has("uvScroll") && mat.extras.Get("uvScroll").IsArray()
                                && mat.extras.Get("uvScroll").ArrayLen() == 2) {
                                const auto& scroll = mat.extras.Get("uvScroll");
                                currentMaterial.uvScroll[0] = static_cast<float>(scroll.Get(0).GetNumberAsDouble());
                                currentMaterial.uvScroll[1] = static_cast<float>(scroll.Get(1).GetNumberAsDouble());
                            }
                        }

                        outMaterials.push_back(currentMaterial); 
                        uint32_t materialIdx = static_cast<uint32_t>(outMaterials.size() - 1); 

                        // --- Robust Byte-Stride Attribute Windows Extraction ---
                        const auto& posAccessor = model.accessors[primitive.attributes.at("POSITION")];
                        const auto& posView = model.bufferViews[posAccessor.bufferView];
                        const unsigned char* posBufferBytes = &model.buffers[posView.buffer].data[posView.byteOffset];
                        size_t posByteStride = posView.byteStride ? posView.byteStride : 3 * sizeof(float);

                        const unsigned char* normBufferBytes = nullptr;
                        size_t normByteStride = 3 * sizeof(float);
                        size_t normAccessorByteOffset = 0;
                        if (primitive.attributes.find("NORMAL") != primitive.attributes.end()) {
                            const auto& normAccessor = model.accessors[primitive.attributes.at("NORMAL")];
                            const auto& normView = model.bufferViews[normAccessor.bufferView];
                            normBufferBytes = &model.buffers[normView.buffer].data[normView.byteOffset];
                            normByteStride = normView.byteStride ? normView.byteStride : 3 * sizeof(float);
                            normAccessorByteOffset = normAccessor.byteOffset;
                        }

                        const unsigned char* tangentBufferBytes = nullptr;
                        size_t tangentByteStride = 4 * sizeof(float);
                        size_t tangentAccessorByteOffset = 0;

                        if (primitive.attributes.find("TANGENT") != primitive.attributes.end()) {
                            const auto& tangentAccessor = model.accessors[primitive.attributes.at("TANGENT")];
                            const auto& tangentView = model.bufferViews[tangentAccessor.bufferView];
                            tangentBufferBytes = &model.buffers[tangentView.buffer].data[tangentView.byteOffset];
                            tangentByteStride = tangentView.byteStride ? tangentView.byteStride : 4 * sizeof(float);
                            tangentAccessorByteOffset = tangentAccessor.byteOffset;
                        }

                        const unsigned char* texBufferBytes = nullptr;
                        size_t texByteStride = 2 * sizeof(float);
                        size_t texAccessorByteOffset = 0;
                        if (primitive.attributes.find("TEXCOORD_0") != primitive.attributes.end()) {
                            const auto& texAccessor = model.accessors[primitive.attributes.at("TEXCOORD_0")];
                            const auto& texView = model.bufferViews[texAccessor.bufferView];
                            texBufferBytes = &model.buffers[texView.buffer].data[texView.byteOffset];
                            texByteStride = texView.byteStride ? texView.byteStride : 2 * sizeof(float);
                            texAccessorByteOffset = texAccessor.byteOffset;
                        }

                        // Loop and resolve individual element addresses safely
                        for (size_t i = 0; i < posAccessor.count; ++i) {
                            VertexData v{};

                            const float* pPos = reinterpret_cast<const float*>(posBufferBytes + posAccessor.byteOffset + (i * posByteStride));
                            v.position[0] = pPos[0];
                            v.position[1] = pPos[1];
                            v.position[2] = pPos[2];

                            if (normBufferBytes) {
                                const float* pNorm = reinterpret_cast<const float*>(normBufferBytes + normAccessorByteOffset + (i * normByteStride));
                                v.normal[0] = pNorm[0];
                                v.normal[1] = pNorm[1];
                                v.normal[2] = pNorm[2];
                            }
                            if (texBufferBytes) {
                                const float* pTex = reinterpret_cast<const float*>(texBufferBytes + texAccessorByteOffset + (i * texByteStride));
                                v.texCoord[0] = pTex[0];
                                v.texCoord[1] = pTex[1];
                            }
                            if (tangentBufferBytes) {
                                const float* pTangent = reinterpret_cast<const float*>(tangentBufferBytes + tangentAccessorByteOffset + (i * tangentByteStride));
                                v.tangent[0] = pTangent[0];
                                v.tangent[1] = pTangent[1];
                                v.tangent[2] = pTangent[2];
                                v.tangent[3] = pTangent[3];
                            }

                            outVertices.push_back(v);
                        }

                        // --- Index Extraction ---
                        uint32_t indexCountForPrimitive = 0;
                        if (primitive.indices >= 0) {
                            const auto& idxAccessor = model.accessors[primitive.indices];
                            const auto& view = model.bufferViews[idxAccessor.bufferView];
                            const unsigned char* dataPtr = &(model.buffers[view.buffer].data[view.byteOffset + idxAccessor.byteOffset]);
                            indexCountForPrimitive = static_cast<uint32_t>(idxAccessor.count);

                            for (size_t i = 0; i < idxAccessor.count; ++i) {
                                uint32_t idx = 0;
                                if (idxAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_INT) idx = reinterpret_cast<const uint32_t*>(dataPtr)[i];
                                else if (idxAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) idx = reinterpret_cast<const uint16_t*>(dataPtr)[i];
                                else if (idxAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE) idx = reinterpret_cast<const uint8_t*>(dataPtr)[i];

                                // Bake vertex offset directly into the flat global array
                                outIndices.push_back(idx + vertexOffset);
                            }
                        } else {
                            // Generate unindexed sequential stream mapping if indices missing
                            indexCountForPrimitive = static_cast<uint32_t>(posAccessor.count);
                            for (uint32_t i = 0; i < indexCountForPrimitive; ++i) {
                                outIndices.push_back(i + vertexOffset);
                            }
                        }

                        bool isEmissive = (currentMaterial.emissiveFactor[0] > 0.0f ||
                            currentMaterial.emissiveFactor[1] > 0.0f ||
                            currentMaterial.emissiveFactor[2] > 0.0f);

                        // Check if it's an emissive quad mesh (4 vertices parsed for this primitive, or index count is 6)
                        if (isEmissive && posAccessor.count == 4)
                        {
                            // Wait until the vertex addresses parsing loop finishes loading local vertices, then:
                            std::vector<VertexData> quadVertices(outVertices.end() - 4, outVertices.end());

                            Fox::Core::Loaders::GLTF::LightData quadLight = CreateQuadAreaLightFromGLTF(quadVertices, currentMaterial, worldMatrix);
                            outLights.push_back(quadLight);

                            // Lets the path tracer recognise the surface as this light when a ray hits it directly
                            outMaterials[materialIdx].lightIndex = static_cast<int>(outLights.size() - 1);
                        }

                        // --- Record Ray Tracing Instance Info & Submesh Configuration ---
                        Fox::Graphics::Vulkan::RayTracing::RayTracingInstance instanceMetadata;
                        instanceMetadata.firstIndex = indexOffset;
                        instanceMetadata.indexCount = indexCountForPrimitive;
                        instanceMetadata.materialIndex = materialIdx;
                        instanceMetadata.transform = ArrayToGlmMat4(worldMatrix);

                        Fox::Core::Loaders::GLTF::SubmeshData submesh;
                        submesh.indexOffset = indexOffset;
                        submesh.vertexOffset = vertexOffset;
                        submesh.indexCount = indexCountForPrimitive;
                        submesh.vertexCount = static_cast<uint32_t>(posAccessor.count);
                        submesh.materialIndex = materialIdx;

                        outSubmeshes.push_back(submesh);
                        outInstances.push_back(instanceMetadata);

                        // Skinned: each vertex's joints and weights (JOINTS_0: unsigned bytes or shorts; WEIGHTS_0: floats
                        // or normalized unsigned bytes or shorts)
                        if (outSkin) {
                            outSkin->submeshNode.push_back(nodeIdx);
                            outSkin->submeshNodeMatrix.push_back(instanceMetadata.transform);
                            outSkin->vertices.resize(outVertices.size());
                            ReadMorphTargets(model, mesh, primitive, vertexOffset, posAccessor.count, outVertices.size(), *outSkin);
                        }
                        if (outSkin && skin >= 0) {
                            const auto jointsIt = primitive.attributes.find("JOINTS_0");
                            const auto weightsIt = primitive.attributes.find("WEIGHTS_0");
                            if (node.skin == skin && jointsIt != primitive.attributes.end() && weightsIt != primitive.attributes.end()) {
                                const auto& jointAccessor = model.accessors[jointsIt->second];
                                const auto& jointView = model.bufferViews[jointAccessor.bufferView];
                                const unsigned char* jointData = &model.buffers[jointView.buffer].data[jointView.byteOffset + jointAccessor.byteOffset];
                                const size_t jointSize = jointAccessor.componentType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_BYTE ? 1 : 2;
                                const size_t jointStride = jointView.byteStride ? jointView.byteStride : 4 * jointSize;

                                const auto& weightAccessor = model.accessors[weightsIt->second];
                                const auto& weightView = model.bufferViews[weightAccessor.bufferView];
                                const unsigned char* weightData = &model.buffers[weightView.buffer].data[weightView.byteOffset + weightAccessor.byteOffset];
                                const int weightType = weightAccessor.componentType;
                                const size_t weightSize = weightType == TINYGLTF_COMPONENT_TYPE_FLOAT ? 4 : weightType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT ? 2 : 1;
                                const size_t weightStride = weightView.byteStride ? weightView.byteStride : 4 * weightSize;

                                for (size_t i = 0; i < posAccessor.count && i < jointAccessor.count && i < weightAccessor.count; i++) {
                                    SkinData::VertexSkin& vertexSkin = outSkin->vertices[vertexOffset + i];
                                    float sum = 0.0f;
                                    for (int k = 0; k < 4; k++) {
                                        const unsigned char* j = jointData + i * jointStride + k * jointSize;
                                        vertexSkin.joints[k] = jointSize == 1 ? *j : *reinterpret_cast<const uint16_t*>(j);
                                        const unsigned char* w = weightData + i * weightStride + k * weightSize;
                                        float weight = 0.0f;
                                        if (weightType == TINYGLTF_COMPONENT_TYPE_FLOAT) weight = *reinterpret_cast<const float*>(w);
                                        else if (weightType == TINYGLTF_COMPONENT_TYPE_UNSIGNED_SHORT) weight = *reinterpret_cast<const uint16_t*>(w) / 65535.0f;
                                        else weight = *w / 255.0f;
                                        vertexSkin.weights[k] = std::max(weight, 0.0f);
                                        sum += vertexSkin.weights[k];
                                    }
                                    for (int k = 0; k < 4; k++) {
                                        vertexSkin.weights[k] = sum > 0.0f ? vertexSkin.weights[k] / sum : (k == 0 ? 1.0f : 0.0f);
                                    }
                                }
                            }
                        }
                    }
                }

                // Recurse children hierarchies
                for (int childId : node.children) {
                    TraverseNodes(model, childId, worldMatrix, outVertices, outIndices, outMaterials, outTextures, outLights, outCameras, outInstances, outSubmeshes, gltfImageMap, outSkin, skin);
                }
               }
            }
		}
	}
}