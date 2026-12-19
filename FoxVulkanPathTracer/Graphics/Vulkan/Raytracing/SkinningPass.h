#pragma once

#include <memory>

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace RayTracing {

				// Compute pass that deforms skinned meshes (Shaders/skinning.slang). Owns the pipeline and one
				// descriptor set pointing at the scene's buffers; Dispatch records one skinned mesh.
				class SkinningPass {
				public:
					// Must match SkinningConstants in Shaders/skinning.slang
					struct Constants {
						uint32_t firstVertex;
						uint32_t vertexCount;
						uint32_t firstSkinVertex;
						uint32_t firstJoint;
						float leafFront;  // Growing leaves (RayTracingScene::SetSkinGrowth)
						float leafSpan;
						float buildInput; // 1: also write the acceleration structure input (refitted, not cluster traced)
						uint32_t morphTargets;     // Morph targets of the mesh (0: none)
						uint32_t firstMorphDelta;  // In the morph deltas: target t's of slot s at + t * morphVertexCount + s
						uint32_t firstMorphWeight; // In the morph weights
						uint32_t firstMorphSlot;   // In the morph slots: vertex v's at + v (0xFFFFFFFF: no target moves it)
						uint32_t morphVertexCount; // Vertices some target moves
					};

					SkinningPass(VkDevice device,
						std::unique_ptr<Buffer>& bindPose,
						std::unique_ptr<Buffer>& joints,
						std::unique_ptr<Buffer>& vertices,
						std::unique_ptr<VertexBuffer>& buildVertices,
						std::unique_ptr<Buffer>& previousPositions,
						std::unique_ptr<Buffer>& morphDeltas,
						std::unique_ptr<Buffer>& morphWeights,
						std::unique_ptr<Buffer>& morphSlots);
					~SkinningPass();

					SkinningPass(const SkinningPass&) = delete;
					SkinningPass& operator=(const SkinningPass&) = delete;

					void Dispatch(VkCommandBuffer cmd, const Constants& constants) const;

				private:
					VkDevice device = VK_NULL_HANDLE;
					VkPipeline pipeline = VK_NULL_HANDLE;
					std::unique_ptr<DescriptorSetBuilder> descriptors;
					std::unique_ptr<PipelineLayout> layout;
					std::unique_ptr<DescriptorSet> set;
				};
			}
		}
	}
}
