#pragma once

#include <vector>

#include <glm/glm.hpp>
#include <glm/gtc/quaternion.hpp>

#include "FoxVulkanPathTracer/Animation/SkeletalAnimation.h"

namespace Fox {

	namespace Animation {

		// Inverse kinematics on a pose: solvers that turn joints so a hand, a foot, a head or a chain reaches or points
		// at a target. They work in the skeleton's model space (where Skeleton::ModelMatrices puts the joints) and
		// write the joints' local rotations (and the root's translation) back into the pose, so whatever is skinned
		// from it follows. Rotations are about each joint's own pivot; bone lengths never change.

		// A pose being edited: the model space matrices of its joints, kept up to date as joints turn
		class PoseEditor {
		public:
			PoseEditor(const Skeleton& skeleton, Pose& pose);

			const Skeleton& GetSkeleton() const { return skeleton; }
			const glm::mat4& Model(int joint);
			glm::vec3 Position(int joint);
			// Model space rotation (scale taken out)
			glm::quat Rotation(int joint);
			// The joint's rotation and position at rest (the bind pose)
			glm::quat RestRotation(int joint) const;
			glm::vec3 RestPosition(int joint) const;
			// A direction given in the model's rest pose, carried along with the joint as it is posed now
			glm::vec3 Carry(int joint, const glm::vec3& restDirection);

			// Turns a joint by a model space rotation (about its pivot); its children follow
			void Rotate(int joint, const glm::quat& delta);
			// Sets a joint's model space rotation
			void SetRotation(int joint, const glm::quat& rotation);
			// Moves a joint by a model space offset (its children follow): for the hips
			void Translate(int joint, const glm::vec3& delta);

		private:
			void Update();
			glm::quat ParentRotation(int joint);

			const Skeleton& skeleton;
			Pose& pose;
			std::vector<glm::mat4> model, restModel;
			bool dirty = true;
		};

		// The shortest rotation taking direction a to direction b (both need not be unit)
		glm::quat Arc(const glm::vec3& a, const glm::vec3& b);
		// A rotation limited to at most maxAngle radians (same axis)
		glm::quat ClampAngle(const glm::quat& q, float maxAngle);
		// From the identity towards q by t
		glm::quat Partial(const glm::quat& q, float t);

		// Upper, middle and end joints (thigh, shin, foot; upper arm, forearm, hand): the end reaches target (as near
		// as the limb can), the middle joint bending towards pole (a model space direction from the limb's root; the
		// side the middle joint is on now when pole is zero). keepEnd: the end keeps its model space rotation.
		// weight 0..1 blends from the pose as it was. Returns how far the end is from the target afterwards.
		float SolveTwoBone(PoseEditor& editor, int upper, int middle, int end, const glm::vec3& target, const glm::vec3& pole,
			float weight, bool keepEnd = true);

		// A chain of joints (root first) turned so a direction carried by its last joint (restForward: as it is in the
		// rest pose, model space) points at target. Each joint takes a share of the turn (shares: per joint, any
		// scale; the last joint always finishes it), all of it limited to maxAngle radians from the pose as it was.
		void SolveLookAt(PoseEditor& editor, const std::vector<int>& chain, const std::vector<float>& shares, const glm::vec3& restForward,
			const glm::vec3& target, float maxAngle, float weight);

		// A chain (root first) turned so a ray carried by effector points at target: the ray starts at localOrigin and
		// runs along localAxis, both in the effector's own frame (its rotation, model units), and turns with it. Cyclic coordinate descent: each joint (by its share 0..1) turns the ray's point at the
		// target's distance towards the target, iterations times. Limited to maxAngle radians at each joint.
		void SolveAim(PoseEditor& editor, const std::vector<int>& chain, const std::vector<float>& shares, int effector,
			const glm::vec3& localOrigin, const glm::vec3& localAxis, const glm::vec3& target, int iterations, float maxAngle, float weight);

		// Any chain (root first, ending at the effector joint): the effector's position reaches target, by cyclic
		// coordinate descent over the chain (each joint turned at most maxAngle radians per pass). Returns the distance
		// left.
		float SolveChain(PoseEditor& editor, const std::vector<int>& chain, const glm::vec3& target, int iterations, float maxAngle,
			float weight, float tolerance = 0.002f);
	}
}
