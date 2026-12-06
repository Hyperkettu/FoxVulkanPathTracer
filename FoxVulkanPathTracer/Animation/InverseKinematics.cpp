#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Animation/InverseKinematics.h"

#include <algorithm>
#include <cmath>

namespace Fox {

	namespace Animation {

		namespace {
			glm::quat RotationOf(const glm::mat4& m) {
				glm::mat3 r(m);
				for (int c = 0; c < 3; c++) {
					const float length = glm::length(r[c]);
					if (length > 1e-8f) r[c] /= length;
				}
				return glm::normalize(glm::quat_cast(r));
			}

			glm::vec3 SafeNormalize(const glm::vec3& v, const glm::vec3& fallback) {
				const float length = glm::length(v);
				return length > 1e-7f ? v / length : fallback;
			}
		}

		glm::quat Arc(const glm::vec3& a, const glm::vec3& b) {
			const float la = glm::length(a), lb = glm::length(b);
			if (la < 1e-8f || lb < 1e-8f) {
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			}
			const glm::vec3 u = a / la, v = b / lb;
			const float d = glm::clamp(glm::dot(u, v), -1.0f, 1.0f);
			if (d > 0.999999f) {
				return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			}
			if (d < -0.999999f) {
				// Opposite: half a turn about any axis across them
				glm::vec3 axis = glm::cross(glm::vec3(1.0f, 0.0f, 0.0f), u);
				if (glm::dot(axis, axis) < 1e-6f) axis = glm::cross(glm::vec3(0.0f, 1.0f, 0.0f), u);
				return glm::angleAxis(glm::pi<float>(), glm::normalize(axis));
			}
			const glm::vec3 axis = glm::cross(u, v);
			return glm::normalize(glm::quat(1.0f + d, axis.x, axis.y, axis.z));
		}

		glm::quat ClampAngle(const glm::quat& q, float maxAngle) {
			glm::quat r = q.w < 0.0f ? -q : q;
			const float angle = 2.0f * std::acos(glm::clamp(r.w, -1.0f, 1.0f));
			if (angle <= maxAngle || angle < 1e-6f) {
				return r;
			}
			return Partial(r, maxAngle / angle);
		}

		glm::quat Partial(const glm::quat& q, float t) {
			if (t >= 1.0f) return q;
			if (t <= 0.0f) return glm::quat(1.0f, 0.0f, 0.0f, 0.0f);
			glm::quat r = q.w < 0.0f ? -q : q;
			return glm::normalize(glm::slerp(glm::quat(1.0f, 0.0f, 0.0f, 0.0f), r, t));
		}

		// ------------------------------------------------------------------------------------------------------
		// PoseEditor
		// ------------------------------------------------------------------------------------------------------

		PoseEditor::PoseEditor(const Skeleton& skeleton, Pose& pose) : skeleton(skeleton), pose(pose) {
			if (pose.size() != skeleton.Count()) {
				pose = skeleton.rest;
			}
			skeleton.ModelMatrices(skeleton.rest, restModel);
		}

		void PoseEditor::Update() {
			if (dirty) {
				skeleton.ModelMatrices(pose, model);
				dirty = false;
			}
		}

		const glm::mat4& PoseEditor::Model(int joint) {
			Update();
			return model[joint];
		}

		glm::vec3 PoseEditor::Position(int joint) {
			return glm::vec3(Model(joint)[3]);
		}

		glm::quat PoseEditor::Rotation(int joint) {
			return RotationOf(Model(joint));
		}

		glm::quat PoseEditor::RestRotation(int joint) const {
			return RotationOf(restModel[joint]);
		}

		glm::vec3 PoseEditor::RestPosition(int joint) const {
			return glm::vec3(restModel[joint][3]);
		}

		glm::vec3 PoseEditor::Carry(int joint, const glm::vec3& restDirection) {
			return Rotation(joint) * (glm::inverse(RestRotation(joint)) * restDirection);
		}

		glm::quat PoseEditor::ParentRotation(int joint) {
			const int parent = skeleton.parents[joint];
			const glm::mat4 frame = (parent >= 0 ? Model(parent) : glm::mat4(1.0f)) * skeleton.preTransforms[joint];
			return RotationOf(frame);
		}

		void PoseEditor::SetRotation(int joint, const glm::quat& rotation) {
			pose[joint].rotation = glm::normalize(glm::inverse(ParentRotation(joint)) * rotation);
			dirty = true;
		}

		void PoseEditor::Rotate(int joint, const glm::quat& delta) {
			SetRotation(joint, glm::normalize(delta * Rotation(joint)));
		}

		void PoseEditor::Translate(int joint, const glm::vec3& delta) {
			const int parent = skeleton.parents[joint];
			const glm::mat4 frame = (parent >= 0 ? Model(parent) : glm::mat4(1.0f)) * skeleton.preTransforms[joint];
			const glm::mat3 linear(frame);
			if (std::abs(glm::determinant(linear)) < 1e-12f) {
				return;
			}
			pose[joint].translation += glm::inverse(linear) * delta;
			dirty = true;
		}

		// ------------------------------------------------------------------------------------------------------
		// Solvers
		// ------------------------------------------------------------------------------------------------------

		float SolveTwoBone(PoseEditor& editor, int upper, int middle, int end, const glm::vec3& target, const glm::vec3& pole,
			float weight, bool keepEnd) {
			weight = glm::clamp(weight, 0.0f, 1.0f);
			const glm::vec3 a = editor.Position(upper);
			const glm::vec3 b = editor.Position(middle);
			const glm::vec3 c = editor.Position(end);
			if (weight <= 0.0f) {
				return glm::distance(c, target);
			}
			const glm::quat endRotation = editor.Rotation(end);
			const float lab = glm::distance(a, b), lbc = glm::distance(b, c);
			if (lab < 1e-6f || lbc < 1e-6f) {
				return glm::distance(c, target);
			}

			const glm::vec3 toTarget = target - a;
			const glm::vec3 direction = SafeNormalize(toTarget, SafeNormalize(c - a, glm::vec3(0.0f, -1.0f, 0.0f)));
			const float reach = glm::clamp(glm::length(toTarget), std::abs(lab - lbc) + 1e-4f, lab + lbc - 1e-4f);

			// The plane it bends in: towards the pole, or where the middle joint is now
			glm::vec3 bend = glm::dot(pole, pole) > 1e-10f ? pole : (b - (a + c) * 0.5f);
			bend -= direction * glm::dot(bend, direction);
			if (glm::dot(bend, bend) < 1e-10f) {
				// A straight limb with no pole: across it, away from where it points
				bend = glm::cross(direction, glm::vec3(1.0f, 0.0f, 0.0f));
				if (glm::dot(bend, bend) < 1e-6f) bend = glm::cross(direction, glm::vec3(0.0f, 0.0f, 1.0f));
			}
			bend = glm::normalize(bend);

			const float cosA = glm::clamp((lab * lab + reach * reach - lbc * lbc) / (2.0f * lab * reach), -1.0f, 1.0f);
			const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
			const glm::vec3 middleGoal = a + direction * (lab * cosA) + bend * (lab * sinA);
			const glm::vec3 endGoal = a + direction * reach;

			editor.Rotate(upper, Partial(Arc(b - a, middleGoal - a), weight));
			const glm::vec3 b2 = editor.Position(middle);
			const glm::vec3 c2 = editor.Position(end);
			const glm::vec3 endBlend = glm::mix(c, endGoal, weight);
			editor.Rotate(middle, Arc(c2 - b2, endBlend - b2));
			if (keepEnd) {
				editor.SetRotation(end, endRotation);
			}
			return glm::distance(editor.Position(end), target);
		}

		void SolveLookAt(PoseEditor& editor, const std::vector<int>& chain, const std::vector<float>& shares, const glm::vec3& restForward,
			const glm::vec3& target, float maxAngle, float weight) {
			weight = glm::clamp(weight, 0.0f, 1.0f);
			if (chain.empty() || weight <= 0.0f) {
				return;
			}
			const int last = chain.back();
			const glm::vec3 eye = editor.Position(last);
			const glm::vec3 forward = editor.Carry(last, restForward);
			// The whole turn, limited and weighted, as the direction it should end looking along
			const glm::quat turn = Partial(ClampAngle(Arc(forward, target - eye), maxAngle), weight);
			const glm::vec3 goal = turn * forward;

			float remaining = 0.0f;
			for (size_t i = 0; i < chain.size(); i++) {
				remaining += i < shares.size() ? std::max(shares[i], 0.0f) : 1.0f;
			}
			for (size_t i = 0; i < chain.size(); i++) {
				const float share = i < shares.size() ? std::max(shares[i], 0.0f) : 1.0f;
				const float t = i + 1 == chain.size() ? 1.0f : (remaining > 1e-6f ? share / remaining : 0.0f);
				remaining -= share;
				const glm::vec3 now = editor.Carry(last, restForward);
				editor.Rotate(chain[i], Partial(Arc(now, goal), t));
			}
		}

		void SolveAim(PoseEditor& editor, const std::vector<int>& chain, const std::vector<float>& shares, int effector,
			const glm::vec3& localOrigin, const glm::vec3& localAxis, const glm::vec3& target, int iterations, float maxAngle, float weight) {
			weight = glm::clamp(weight, 0.0f, 1.0f);
			if (chain.empty() || weight <= 0.0f || glm::dot(localAxis, localAxis) < 1e-10f) {
				return;
			}
			// The pose before: each joint's turn is limited from it, and blended by weight at the end
			std::vector<glm::quat> before;
			for (int joint : chain) before.push_back(editor.Rotation(joint));

			const glm::vec3 axis = glm::normalize(localAxis);
			for (int iteration = 0; iteration < std::max(iterations, 1); iteration++) {
				for (size_t i = 0; i < chain.size(); i++) {
					const glm::quat effectorRotation = editor.Rotation(effector);
					const glm::vec3 origin = editor.Position(effector) + effectorRotation * localOrigin;
					const glm::vec3 ray = effectorRotation * axis;
					const float distance = glm::distance(origin, target);
					if (distance < 1e-4f) {
						return;
					}
					const glm::vec3 pivot = editor.Position(chain[i]);
					const glm::vec3 reached = origin + ray * distance;
					const float share = i < shares.size() ? glm::clamp(shares[i], 0.0f, 1.0f) : 1.0f;
					editor.Rotate(chain[i], Partial(Arc(reached - pivot, target - pivot), share));
					// No joint turns further than maxAngle from where the animation had it
					const glm::quat from = before[i];
					const glm::quat now = editor.Rotation(chain[i]);
					editor.SetRotation(chain[i], ClampAngle(now * glm::inverse(from), maxAngle) * from);
				}
			}
			if (weight < 1.0f) {
				// Model space rotations, root first: each joint's blend is absolute, whatever its parent did
				std::vector<glm::quat> after;
				for (int joint : chain) after.push_back(editor.Rotation(joint));
				for (size_t i = 0; i < chain.size(); i++) {
					const glm::quat now = glm::dot(before[i], after[i]) < 0.0f ? -after[i] : after[i];
					editor.SetRotation(chain[i], glm::normalize(glm::slerp(before[i], now, weight)));
				}
			}
		}

		float SolveChain(PoseEditor& editor, const std::vector<int>& chain, const glm::vec3& target, int iterations, float maxAngle,
			float weight, float tolerance) {
			weight = glm::clamp(weight, 0.0f, 1.0f);
			if (chain.size() < 2 || weight <= 0.0f) {
				return chain.empty() ? 0.0f : glm::distance(editor.Position(chain.back()), target);
			}
			const int effector = chain.back();
			std::vector<glm::quat> before;
			for (int joint : chain) before.push_back(editor.Rotation(joint));
			const glm::quat effectorRotation = editor.Rotation(effector);
			for (int iteration = 0; iteration < std::max(iterations, 1); iteration++) {
				if (glm::distance(editor.Position(effector), target) < tolerance) break;
				for (size_t i = chain.size() - 1; i-- > 0;) {
					const glm::vec3 pivot = editor.Position(chain[i]);
					const glm::vec3 tip = editor.Position(effector);
					editor.Rotate(chain[i], ClampAngle(Arc(tip - pivot, target - pivot), maxAngle));
				}
			}
			if (weight < 1.0f) {
				std::vector<glm::quat> after;
				for (int joint : chain) after.push_back(editor.Rotation(joint));
				for (size_t i = 0; i + 1 < chain.size(); i++) {
					const glm::quat now = glm::dot(before[i], after[i]) < 0.0f ? -after[i] : after[i];
					editor.SetRotation(chain[i], glm::normalize(glm::slerp(before[i], now, weight)));
				}
			}
			editor.SetRotation(effector, effectorRotation);
			return glm::distance(editor.Position(effector), target);
		}
	}
}
