#include "FoxRenderer.h"

// Behaviour trees (BehaviorTreeComponent, BehaviorNode): NPCs that act. Ticked every frame while the game plays.
//
// Semantics: a Selector looks at its children from the first every tick, so a higher-priority branch (an earlier
// child: "I see the intruder") interrupts a lower one that is running ("patrol"), which is aborted. A Sequence carries
// on from the child it was at. Movement goes through the entity's NavAgentComponent when it has one (planned paths);
// otherwise it walks straight over the ground, turning at turnRate. An action that does not move it in a frame lets it
// stop.

#include "FoxVulkanPathTracer/Scripting/ScriptHost.h"

#include <random>
#include <unordered_map>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				using BT = Fox::Scene::BehaviorTreeComponent;
				using Node = Fox::Scene::BehaviorNode;
				using Type = Node::Type;
				using Status = Node::Status;
				constexpr int32_t EVENT_BEHAVIOR = 5; // Host.cs: OnBehaviorEvent

				float Random01(uint32_t& state) {
					state ^= state << 13; state ^= state >> 17; state ^= state << 5;
					return (state & 0xFFFFFF) / static_cast<float>(0x1000000);
				}

				float Yaw(const glm::vec3& direction) { return std::atan2(direction.z, direction.x); }

				float WrapAngle(float a) {
					while (a > glm::pi<float>()) a -= glm::two_pi<float>();
					while (a < -glm::pi<float>()) a += glm::two_pi<float>();
					return a;
				}
			}

			const char* MainRayTracingScene::BehaviorTypeName(int type) {
				static const char* names[] = {
					"Sequence", "Selector", "Parallel", "Random selector",
					"Inverter", "Succeeder", "Repeat", "Repeat until fail", "Cooldown", "Time limit",
					"Is near", "Can see", "Compare", "Chance",
					"Wait", "Move to", "Patrol", "Wander", "Chase", "Flee", "Face", "Animate", "Animator parameter", "Set value",
					"Event", "Log", "Stop",
				};
				static_assert(sizeof(names) / sizeof(names[0]) == static_cast<size_t>(Type::Count), "a name per type");
				return type >= 0 && type < static_cast<int>(Type::Count) ? names[type] : "?";
			}

			void MainRayTracingScene::ResetBehavior(Fox::Scene::BehaviorNode& node) {
				for (Node& child : node.children) ResetBehavior(child);
				node.running = false;
				node.status = Status::Idle;
				node.current = 0;
				node.count = 0;
				node.direction = 1;
				node.timer = 0.0f;
				node.duration = 0.0f;
				node.order.clear();
			}

			void MainRayTracingScene::UpdateBehaviorTrees(float dt) {
				auto& registry = graph.GetRegistry();
				bool any = false;
				registry.Each<BT>([&](Entity, BT& tree) { any |= tree.enabled; });
				if (!any || dt <= 0.0f) return;

				// Entities by name, once a frame (the trees name what they look at)
				std::unordered_map<std::string, Entity> named;
				for (Entity e : graph.DepthFirst()) named.emplace(graph.GetName(e), e);

				struct Ticker {
					MainRayTracingScene& scene;
					const std::unordered_map<std::string, Entity>& named;
					Entity self;
					BT& tree;
					float dt;
					Fox::Scene::NavAgentComponent* nav;

					bool Find(const std::string& name, Entity& out) const {
						if (name.empty()) return false;
						const auto found = named.find(name);
						if (found == named.end() || !scene.graph.IsValid(found->second) || !scene.graph.IsActiveInHierarchy(found->second)) return false;
						out = found->second;
						return true;
					}
					glm::vec3 PositionOf(Entity e) const { return glm::vec3(scene.graph.GetWorldMatrix(e)[3]); }
					glm::vec3 Here() const { return PositionOf(self); }
					glm::vec3 Front() const {
						const glm::mat4 world = scene.graph.GetWorldMatrix(self);
						glm::vec3 axis = nav ? nav->ForwardAxis() : glm::vec3(0.0f, 0.0f, 1.0f);
						glm::vec3 f = glm::mat3(world) * axis;
						f.y = 0.0f;
						return glm::dot(f, f) > 1e-8f ? glm::normalize(f) : glm::vec3(0.0f, 0.0f, 1.0f);
					}
					float& Value(const std::string& key) { return tree.values[key]; }

					// One frame's walk towards goal; true once within reach (metres, on the ground plane)
					bool MoveTowards(const glm::vec3& goal, float reach, float speed) {
						const glm::vec3 here = Here();
						glm::vec3 flat = goal - here;
						flat.y = 0.0f;
						const float distance = glm::length(flat);
						if (distance <= std::max(reach, 0.05f)) return true;
						tree.moving = true;
						if (nav && nav->enabled) {
							if (speed > 0.0f) {
								if (tree.agentSpeed < 0.0f) tree.agentSpeed = nav->speed;
								nav->speed = speed;
							}
							else if (tree.agentSpeed >= 0.0f) {
								nav->speed = tree.agentSpeed;
								tree.agentSpeed = -1.0f;
							}
							// A new target only when it moved enough (planning is not free)
							if (!nav->hasTarget || glm::distance(nav->target, goal) > std::max(0.5f, reach * 0.5f)) {
								scene.SetNavTarget(self, goal);
							}
							// Arrived where the plan ended but not within reach: no way there
							if (nav->planned && nav->arrived && !nav->reachable) return false;
							return false;
						}
						// Straight over the ground, turning towards where it goes
						const float step = std::min((speed > 0.0f ? speed : tree.speed) * dt, distance);
						Fox::Scene::Transform transform = scene.graph.GetWorldTransform(self);
						const glm::vec3 direction = flat / distance;
						const float current = Yaw(Front());
						const float wanted = Yaw(direction);
						const float turn = WrapAngle(wanted - current);
						const float maxTurn = glm::radians(tree.turnRate) * dt;
						const float applied = std::clamp(turn, -maxTurn, maxTurn);
						// Walks once roughly facing the way (turns on the spot first when it must turn far)
						const float walk = std::abs(turn) < glm::radians(75.0f) ? step : step * 0.2f;
						glm::vec3 position = transform.position + direction * walk;
						position.y = scene.GetGroundHeightAt(position.x, position.z) + tree.groundOffset;
						transform.position = position;
						transform.rotation = glm::angleAxis(-applied, glm::vec3(0.0f, 1.0f, 0.0f)) * transform.rotation;
						scene.graph.SetWorldTransform(self, transform);
						return false;
					}

					// Turns towards target; true when facing it (within 5 degrees)
					bool TurnTowards(const glm::vec3& target, float degreesPerSecond) {
						glm::vec3 flat = target - Here();
						flat.y = 0.0f;
						if (glm::dot(flat, flat) < 1e-6f) return true;
						const float turn = WrapAngle(Yaw(glm::normalize(flat)) - Yaw(Front()));
						if (std::abs(turn) < glm::radians(5.0f)) return true;
						const float maxTurn = glm::radians(degreesPerSecond > 0.0f ? degreesPerSecond : tree.turnRate) * dt;
						const float applied = std::clamp(turn, -maxTurn, maxTurn);
						Fox::Scene::Transform transform = scene.graph.GetWorldTransform(self);
						transform.rotation = glm::angleAxis(-applied, glm::vec3(0.0f, 1.0f, 0.0f)) * transform.rotation;
						scene.graph.SetWorldTransform(self, transform);
						if (nav) nav->yaw = WrapAngle(nav->yaw + applied);
						return false;
					}

					// Nothing solid between its eyes and the other entity (only checked while physics runs)
					bool LineOfSight(Entity other) {
						if (!scene.physics || !scene.physicsPlaying) return true;
						const glm::vec3 eye = Here() + glm::vec3(0.0f, tree.eyeHeight, 0.0f);
						const glm::vec3 target = PositionOf(other) + glm::vec3(0.0f, tree.eyeHeight * 0.6f, 0.0f);
						const glm::vec3 d = target - eye;
						const float distance = glm::length(d);
						if (distance < 1e-3f) return true;
						uint32_t mine = Fox::Scene::PhysicsWorld::INVALID_BODY, theirs = Fox::Scene::PhysicsWorld::INVALID_BODY;
						for (const auto& playing : scene.playingBodies) {
							if (playing.entity == self) mine = playing.body;
							if (playing.entity == other) theirs = playing.body;
						}
						Fox::Scene::PhysicsWorld::RayHit hit;
						if (!scene.physics->CastRay(eye, d / distance, distance, mine, hit)) return true;
						return hit.body == theirs || hit.distance > distance - 0.3f;
					}

					// Cuts a running subtree short (a higher priority branch took over)
					void Abort(Node& node) {
						if (!node.running) return;
						for (Node& child : node.children) Abort(child);
						if (node.type == Type::Animate) ResumeStateMachine();
						node.running = false;
						node.status = Status::Idle;
						if (node.type != Type::Patrol) node.current = 0;
						node.count = 0;
						node.timer = 0.0f;
					}

					void ResumeStateMachine() {
						auto* animator = scene.graph.GetRegistry().TryGet<Fox::Scene::AnimatorComponent>(self);
						if (!animator || !animator->stateMachine.enabled || !animator->stateMachine.runtime.suspended) return;
						const auto& machine = animator->stateMachine;
						std::string state = machine.entry;
						if (machine.runtime.state >= 0 && machine.runtime.state < static_cast<int>(machine.states.size())) state = machine.states[machine.runtime.state].name;
						if (state.empty() && !machine.states.empty()) state = machine.states.front().name;
						scene.PlayAnimatorState(self, state, 0.25f);
					}

					Status Finish(Node& node, Status status) {
						node.running = status == Status::Running;
						node.status = status;
						return status;
					}

					Status Tick(Node& node) {
						if (!node.enabled) return Status::Success;
						const bool starting = !node.running;
						if (starting) {
							node.timer = 0.0f;
							node.count = 0;
							if (node.type != Type::Patrol) node.current = 0;
						}
						switch (node.type) {
						case Type::Sequence: {
							for (size_t i = node.current; i < node.children.size(); i++) {
								const Status s = Tick(node.children[i]);
								if (s == Status::Running) { node.current = i; return Finish(node, s); }
								if (s == Status::Failure) { node.current = 0; return Finish(node, s); }
							}
							node.current = 0;
							return Finish(node, Status::Success);
						}
						case Type::Selector: {
							// From the first child every tick: an earlier one that can run now interrupts a later one
							for (size_t i = 0; i < node.children.size(); i++) {
								const Status s = Tick(node.children[i]);
								if (s == Status::Failure) continue;
								for (size_t k = 0; k < node.children.size(); k++) if (k != i) Abort(node.children[k]);
								node.current = i;
								return Finish(node, s);
							}
							return Finish(node, Status::Failure);
						}
						case Type::RandomSelector: {
							if (starting || node.order.size() != node.children.size()) {
								node.order.resize(node.children.size());
								for (size_t i = 0; i < node.order.size(); i++) node.order[i] = i;
								for (size_t i = node.order.size(); i > 1; i--) std::swap(node.order[i - 1], node.order[static_cast<size_t>(Random01(tree.rng) * i) % i]);
							}
							for (size_t i = node.current; i < node.order.size(); i++) {
								const Status s = Tick(node.children[node.order[i]]);
								if (s == Status::Running) { node.current = i; return Finish(node, s); }
								if (s == Status::Success) { node.current = 0; return Finish(node, s); }
							}
							node.current = 0;
							return Finish(node, Status::Failure);
						}
						case Type::Parallel: {
							if (starting) for (Node& child : node.children) { Abort(child); child.status = Status::Idle; }
							int succeeded = 0;
							bool failed = false;
							for (Node& child : node.children) {
								Status s = child.status;
								if (s == Status::Idle || s == Status::Running) s = Tick(child);
								if (s == Status::Success) succeeded++;
								if (s == Status::Failure) failed = true;
							}
							const bool any = node.a >= 0.5f;
							Status result = Status::Running;
							if (failed) result = Status::Failure;
							else if (node.children.empty() || (any && succeeded > 0) || succeeded == static_cast<int>(node.children.size())) result = Status::Success;
							if (result != Status::Running) for (Node& child : node.children) Abort(child);
							return Finish(node, result);
						}
						case Type::Inverter:
						case Type::Succeeder: {
							if (node.children.empty()) return Finish(node, Status::Success);
							const Status s = Tick(node.children.front());
							if (s == Status::Running) return Finish(node, s);
							if (node.type == Type::Succeeder) return Finish(node, Status::Success);
							return Finish(node, s == Status::Success ? Status::Failure : Status::Success);
						}
						case Type::Repeat:
						case Type::RepeatUntilFail: {
							if (node.children.empty()) return Finish(node, Status::Success);
							// A few rounds a frame at most (a child that is done at once would otherwise spin)
							for (int round = 0; round < 8; round++) {
								const Status s = Tick(node.children.front());
								if (s == Status::Running) return Finish(node, s);
								if (s == Status::Failure) return Finish(node, node.type == Type::RepeatUntilFail ? Status::Success : Status::Failure);
								node.count++;
								if (node.type == Type::Repeat && node.a >= 1.0f && node.count >= static_cast<int>(node.a)) return Finish(node, Status::Success);
							}
							return Finish(node, Status::Running);
						}
						case Type::Cooldown: {
							// timer counts down after the child finished; while it does the node fails
							if (node.children.empty()) return Finish(node, Status::Success);
							if (!node.running && node.duration > 0.0f) {
								node.duration -= dt;
								if (node.duration > 0.0f) return Finish(node, Status::Failure);
							}
							const Status s = Tick(node.children.front());
							if (s != Status::Running) node.duration = std::max(node.a, 0.0f);
							return Finish(node, s);
						}
						case Type::TimeLimit: {
							if (node.children.empty()) return Finish(node, Status::Success);
							node.timer += dt;
							if (node.timer > node.a && node.a > 0.0f) {
								Abort(node.children.front());
								return Finish(node, Status::Failure);
							}
							return Finish(node, Tick(node.children.front()));
						}
						case Type::IsNear:
						case Type::CanSee: {
							Entity other;
							if (!Find(node.entity, other) || other == self) return Finish(node, Status::Failure);
							const glm::vec3 there = PositionOf(other);
							glm::vec3 to = there - Here();
							const float distance = glm::length(to);
							bool ok = distance <= node.a;
							if (ok && node.type == Type::CanSee) {
								glm::vec3 flat(to.x, 0.0f, to.z);
								if (glm::dot(flat, flat) > 1e-6f) {
									const float angle = glm::degrees(std::acos(std::clamp(glm::dot(glm::normalize(flat), Front()), -1.0f, 1.0f)));
									ok = angle <= std::max(node.b, 1.0f) * 0.5f;
								}
								ok = ok && LineOfSight(other);
							}
							if (ok && !node.key.empty()) tree.positions[node.key] = there;
							return Finish(node, ok ? Status::Success : Status::Failure);
						}
						case Type::Compare: {
							const float v = Value(node.key);
							bool ok = false;
							switch (node.op) {
							case Node::Op::Greater: ok = v > node.a; break;
							case Node::Op::Less: ok = v < node.a; break;
							case Node::Op::Equal: ok = std::abs(v - node.a) < 1e-4f; break;
							default: ok = std::abs(v - node.a) >= 1e-4f; break;
							}
							return Finish(node, ok ? Status::Success : Status::Failure);
						}
						case Type::Chance:
							return Finish(node, Random01(tree.rng) < node.a ? Status::Success : Status::Failure);
						case Type::Wait: {
							if (starting) node.duration = std::max(node.a, 0.0f) + Random01(tree.rng) * std::max(node.b, 0.0f);
							node.timer += dt;
							tree.active = node.name.empty() ? "Wait" : node.name;
							return Finish(node, node.timer >= node.duration ? Status::Success : Status::Running);
						}
						case Type::MoveTo: {
							glm::vec3 goal = node.point;
							Entity other;
							if (!node.entity.empty()) {
								if (!Find(node.entity, other)) return Finish(node, Status::Failure);
								goal = PositionOf(other);
							}
							else if (!node.key.empty()) {
								const auto found = tree.positions.find(node.key);
								if (found == tree.positions.end()) return Finish(node, Status::Failure);
								goal = found->second;
							}
							tree.active = node.name.empty() ? "Move to" : node.name;
							if (MoveTowards(goal, std::max(node.a, 0.3f), node.b)) return Finish(node, Status::Success);
							if (nav && nav->planned && nav->arrived && !nav->reachable) return Finish(node, Status::Failure);
							return Finish(node, Status::Running);
						}
						case Type::Patrol: {
							if (node.points.empty()) return Finish(node, Status::Failure);
							node.current = std::min(node.current, node.points.size() - 1);
							tree.active = node.name.empty() ? "Patrol" : node.name;
							if (!MoveTowards(node.points[node.current], std::max(node.a, 0.4f), node.b)) {
								if (nav && nav->planned && nav->arrived && !nav->reachable) {
									node.current = (node.current + 1) % node.points.size(); // Unreachable: the next one
									return Finish(node, Status::Failure);
								}
								return Finish(node, Status::Running);
							}
							// There: the next point for next time
							const size_t n = node.points.size();
							if (n > 1) {
								if (node.flag) {
									if (static_cast<int>(node.current) + node.direction < 0 || node.current + node.direction >= n) node.direction = -node.direction;
									node.current = static_cast<size_t>(static_cast<int>(node.current) + node.direction);
								}
								else node.current = (node.current + 1) % n;
							}
							return Finish(node, Status::Success);
						}
						case Type::Wander: {
							if (starting) {
								const float angle = Random01(tree.rng) * glm::two_pi<float>();
								const float r = std::sqrt(Random01(tree.rng)) * std::max(node.a, 0.5f);
								node.goal = tree.home + glm::vec3(std::cos(angle) * r, 0.0f, std::sin(angle) * r);
								node.goal.y = scene.GetGroundHeightAt(node.goal.x, node.goal.z);
							}
							tree.active = node.name.empty() ? "Wander" : node.name;
							node.timer += dt;
							if (MoveTowards(node.goal, 0.5f, node.b)) return Finish(node, Status::Success);
							// Stuck or unreachable: done with this one
							if (node.timer > 20.0f || (nav && nav->planned && nav->arrived && !nav->reachable)) return Finish(node, Status::Failure);
							return Finish(node, Status::Running);
						}
						case Type::Chase: {
							Entity other;
							if (!Find(node.entity, other)) return Finish(node, Status::Failure);
							const glm::vec3 there = PositionOf(other);
							const float distance = glm::distance(glm::vec2(there.x, there.z), glm::vec2(Here().x, Here().z));
							if (node.b > 0.0f && distance > node.b) return Finish(node, Status::Failure);
							tree.active = node.name.empty() ? "Chase" : node.name;
							if (!node.key.empty()) tree.positions[node.key] = there;
							return Finish(node, MoveTowards(there, std::max(node.a, 0.3f), 0.0f) ? Status::Success : Status::Running);
						}
						case Type::Flee: {
							Entity other;
							if (!Find(node.entity, other)) return Finish(node, Status::Failure);
							const glm::vec3 here = Here(), there = PositionOf(other);
							glm::vec3 away = here - there;
							away.y = 0.0f;
							const float distance = glm::length(away);
							if (distance >= node.a) return Finish(node, Status::Success);
							away = distance > 1e-3f ? away / distance : Front();
							tree.active = node.name.empty() ? "Flee" : node.name;
							// A point a few metres away from it (re-aimed every frame)
							glm::vec3 goal = here + away * 4.0f;
							goal.y = scene.GetGroundHeightAt(goal.x, goal.z);
							MoveTowards(goal, 0.2f, node.b);
							return Finish(node, Status::Running);
						}
						case Type::Face: {
							glm::vec3 target;
							Entity other;
							if (Find(node.entity, other)) target = PositionOf(other);
							else {
								const auto found = tree.positions.find(node.key);
								if (found == tree.positions.end()) return Finish(node, Status::Failure);
								target = found->second;
							}
							tree.active = node.name.empty() ? "Face" : node.name;
							return Finish(node, TurnTowards(target, node.a) ? Status::Success : Status::Running);
						}
						case Type::Animate: {
							if (starting) {
								if (!scene.PlayAnimation(self, node.text, node.a > 0.0f ? node.a : -1.0f, node.flag ? 1 : 0)) return Finish(node, Status::Failure);
								if (node.flag) return Finish(node, Status::Success); // Looping: plays on, the tree goes on
							}
							tree.active = node.name.empty() ? node.text : node.name;
							MainRayTracingScene::AnimatorState state;
							scene.GetAnimatorState(self, state);
							node.timer += dt;
							const bool done = !state.playing || state.clip != node.text || (state.duration > 0.0f && state.time >= state.duration - 1e-3f) || node.timer > 60.0f;
							if (done) {
								node.running = true; // So the resume below sees it as its own
								ResumeStateMachine();
								return Finish(node, Status::Success);
							}
							return Finish(node, Status::Running);
						}
						case Type::AnimatorParam:
							return Finish(node, scene.SetAnimatorParameter(self, node.key, node.a) ? Status::Success : Status::Failure);
						case Type::SetValue:
							if (node.op == Node::Op::Add) Value(node.key) += node.a;
							else Value(node.key) = node.a;
							return Finish(node, Status::Success);
						case Type::Event:
							if (Fox::Scripting::ScriptHost* host = scene.GetScripts()) host->Event(scene.ScriptId(self), EVENT_BEHAVIOR, node.text.c_str(), node.detail.c_str());
							return Finish(node, Status::Success);
						case Type::Log:
							std::printf("[Behavior] %s: %s\n", scene.graph.GetName(self).c_str(), node.text.c_str());
							return Finish(node, Status::Success);
						case Type::Stop:
							return Finish(node, Status::Success); // Nothing moves it this frame: it stops
						default:
							return Finish(node, Status::Failure);
						}
					}
				};

				registry.Each<BT>([&](Entity entity, BT& tree) {
					if (!tree.enabled || !graph.IsActiveInHierarchy(entity)) return;
					Fox::Scene::NavAgentComponent* nav = registry.TryGet<Fox::Scene::NavAgentComponent>(entity);
					if (!tree.started) {
						tree.started = true;
						tree.problem.clear();
						if (!tree.file.empty() && tree.loadedFile != tree.file) {
							if (LoadBehaviorTree(tree.file, tree.root, tree.problem)) tree.loadedFile = tree.file;
						}
						ResetBehavior(tree.root);
						tree.values.clear();
						for (const auto& v : tree.blackboard) tree.values[v.name] = v.value;
						tree.positions.clear();
						tree.home = glm::vec3(graph.GetWorldMatrix(entity)[3]);
						tree.groundOffset = tree.home.y - GetGroundHeightAt(tree.home.x, tree.home.z);
						tree.rng = static_cast<uint32_t>(std::hash<std::string>()(graph.GetName(entity))) | 1u;
						tree.wasMoving = false;
						tree.agentSpeed = -1.0f;
					}
					tree.moving = false;
					tree.active.clear();
					Ticker ticker{ *this, named, entity, tree, dt, nav };
					const Status status = ticker.Tick(tree.root);
					if (status != Status::Running) {
						ticker.Abort(tree.root);
						if (!tree.restartOnEnd) tree.enabled = false;
					}
					// Nothing walked it this frame: it stands
					if (!tree.moving && tree.wasMoving && nav && nav->hasTarget) {
						nav->hasTarget = false;
						nav->path.clear();
						nav->arrived = true;
					}
					if (!tree.moving && tree.agentSpeed >= 0.0f && nav) {
						nav->speed = tree.agentSpeed;
						tree.agentSpeed = -1.0f;
					}
					tree.wasMoving = tree.moving;
				});
			}

			float MainRayTracingScene::BehaviorControl(Entity entity, int action, const std::string& name, float value) {
				BT* tree = graph.IsValid(entity) ? graph.GetRegistry().TryGet<BT>(entity) : nullptr;
				if (!tree) return 0.0f;
				switch (action) {
				case 0: tree->values[name] = value; return value;                                   // Set a value
				case 1: { const auto f = tree->values.find(name); return f != tree->values.end() ? f->second : 0.0f; } // Get
				case 2: tree->enabled = value != 0.0f; return value;                                // Enable / disable
				case 3: return tree->enabled ? 1.0f : 0.0f;                                         // Enabled?
				case 4: ResetBehavior(tree->root); tree->started = false; tree->enabled = true; return 1.0f; // Restart
				case 5: return tree->active == name ? 1.0f : 0.0f;                                  // Is this action running?
				default: return 0.0f;
				}
			}
		}
	}
}
