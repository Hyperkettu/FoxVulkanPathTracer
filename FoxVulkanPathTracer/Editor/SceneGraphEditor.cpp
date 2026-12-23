#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Scene/Cloth.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"
#include "FoxVulkanPathTracer/Core/Project.h"

#include <cstring>
#include <fstream>

namespace Fox {

	namespace Editor {

		namespace {
			using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
			using Entity = Fox::ECS::Entity;
			using Fox::Scene::MeshComponent;
			using Fox::Scene::TransformComponent;
			using Fox::Scene::LightComponent;
			using Fox::Scene::WaterComponent;
			using Fox::Scene::PhysicsComponent;
			using Fox::Scene::NavAgentComponent;
			using Fox::Scene::VolumeComponent;
			using Fox::Scene::CameraComponent;
			using Fox::Scene::ScriptComponent;
			using Fox::Scene::PrefabComponent;
			using Fox::Scene::SoundComponent;
			using Fox::Scene::ClutterComponent;
			using Fox::Scene::ParticleComponent;
			using Fox::Scene::ClothComponent;
			using Fox::Scene::TextComponent;
			using Fox::Scene::SpriteComponent;

			// An image file, or none
			bool ImageCombo(const char* label, std::string& file) {
				static std::vector<std::string> images;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 3.0) {
					images = Fox::Scene::TextureLibrary::ListImages("Textures");
					listed = ImGui::GetTime();
				}
				bool changed = false;
				if (ImGui::BeginCombo(label, file.empty() ? "(none)" : file.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("(none)", file.empty())) { file.clear(); changed = true; }
					for (const std::string& image : images) {
						if (ImGui::Selectable(image.c_str(), image == file)) { file = image; changed = true; }
					}
					ImGui::EndCombo();
				}
				return changed;
			}

			// Where a UI element is in its parent's rectangle (the screen's, or its UI parent's): anchors, offset, size,
			// pivot, rotation, scale, layer. sized: false for text (its size is its text's).
			void LayoutEditor(Fox::Scene::UILayout& layout, bool sized) {
				// Anchor presets: a point at a corner, edge or the middle (pivot there too), or stretched
				struct Preset { const char* name; glm::vec2 min, max; };
				static const Preset presets[] = {
					{ "Top left", { 0, 0 }, { 0, 0 } }, { "Top", { 0.5f, 0 }, { 0.5f, 0 } }, { "Top right", { 1, 0 }, { 1, 0 } },
					{ "Left", { 0, 0.5f }, { 0, 0.5f } }, { "Centre", { 0.5f, 0.5f }, { 0.5f, 0.5f } }, { "Right", { 1, 0.5f }, { 1, 0.5f } },
					{ "Bottom left", { 0, 1 }, { 0, 1 } }, { "Bottom", { 0.5f, 1 }, { 0.5f, 1 } }, { "Bottom right", { 1, 1 }, { 1, 1 } },
					{ "Stretch across, top", { 0, 0 }, { 1, 0 } }, { "Stretch across, middle", { 0, 0.5f }, { 1, 0.5f } },
					{ "Stretch across, bottom", { 0, 1 }, { 1, 1 } }, { "Stretch down, left", { 0, 0 }, { 0, 1 } },
					{ "Stretch down, right", { 1, 0 }, { 1, 1 } }, { "Fill", { 0, 0 }, { 1, 1 } },
				};
				const char* current = "Custom";
				for (const Preset& preset : presets) {
					if (layout.anchorMin == preset.min && layout.anchorMax == preset.max) current = preset.name;
				}
				if (ImGui::BeginCombo("Anchor", current)) {
					for (const Preset& preset : presets) {
						if (!sized && preset.min != preset.max) continue; // Text does not stretch
						if (ImGui::Selectable(preset.name, current == preset.name)) {
							layout.anchorMin = preset.min;
							layout.anchorMax = preset.max;
							// The pivot at the anchor (the middle where stretched); in place: no offset; stretched: no extra size
							layout.pivot = glm::vec2(preset.min.x == preset.max.x ? preset.min.x : 0.5f, preset.min.y == preset.max.y ? preset.min.y : 0.5f);
							layout.offset = glm::vec2(0.0f);
							if (preset.min.x != preset.max.x) layout.size.x = 0.0f;
							if (preset.min.y != preset.max.y) layout.size.y = 0.0f;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Where in its parent (the screen, or the UI element above it in the hierarchy) it holds on to:\n"
					"a point keeps its place from that corner or edge as the window changes; stretched, it spans the parent");
				ImGui::SliderFloat2("Anchor min", &layout.anchorMin.x, 0.0f, 1.0f, "%.2f");
				ImGui::SliderFloat2("Anchor max", &layout.anchorMax.x, 0.0f, 1.0f, "%.2f");
				ImGui::DragFloat2("Offset (px)", &layout.offset.x, 0.5f, -10000.0f, 10000.0f, "%.1f");
				if (sized) {
					const bool stretched = layout.anchorMin != layout.anchorMax;
					ImGui::DragFloat2(stretched ? "Size (px, added to the stretch)" : "Size (px)", &layout.size.x, 0.5f, -10000.0f, 10000.0f, "%.1f");
				}
				ImGui::SliderFloat2("Pivot", &layout.pivot.x, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("Its own point placed at the anchor (plus offset), and turned and scaled about: (0, 0) its top left");
				ImGui::SliderFloat("Rotation", &layout.rotation, -180.0f, 180.0f, "%.1f deg");
				ImGui::DragFloat2("Scale", &layout.scale.x, 0.01f, -10.0f, 10.0f, "%.2f");
				ImGui::InputInt("Layer", &layout.layer);
				ImGui::SetItemTooltip("Among its siblings: higher in front (children are always in front of their parent)");
				ImGui::TextDisabled("Pixels of the reference resolution (Environment > UI canvas)");
			}

			void DrawUICanvasInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				auto& canvas = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::UICanvasComponent>(entity);
				ImGui::Checkbox("On", &canvas.enabled);
				ImGui::DragFloat2("Resolution (px)", &canvas.resolution.x, 1.0f, 16.0f, 4096.0f, "%.0f");
				ImGui::SetItemTooltip("Its UI's pixels: the rectangle the UI elements under it are laid out in");
				ImGui::DragFloat("Width (m)", &canvas.width, 0.01f, 0.01f, 100.0f, "%.2f");
				ImGui::Checkbox("Billboard (faces the camera)", &canvas.billboard);
				ImGui::SliderFloat("Glow", &canvas.glow, 0.0f, 20.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Light it gives off (a screen); 0: lit by the scene only (paint)");
				ImGui::DragFloat("Interact distance (m)", &canvas.interactDistance, 0.1f, 0.0f, 1000.0f, "%.1f");
				ImGui::SetItemTooltip("Within this of the camera its buttons free the pointer to click them (outside edit mode)");
				ImGui::TextDisabled("The UI elements under it (Create > UI with it selected) are drawn on it");
			}

			void DrawUIButtonInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				auto& button = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::UIButtonComponent>(entity);
				ImGui::Checkbox("On", &button.enabled);
				char buffer[512];
				std::snprintf(buffer, sizeof(buffer), "%s", button.playOnClick.c_str());
				if (ImGui::InputText("Play on click", buffer, sizeof(buffer))) button.playOnClick = buffer;
				ImGui::SetItemTooltip("Names of entities whose UI animations play from the start on a click (comma separated)");
				ImGui::Checkbox("And their children's", &button.withChildren);
				std::snprintf(buffer, sizeof(buffer), "%s", button.activateOnClick.c_str());
				if (ImGui::InputText("Switch on click", buffer, sizeof(buffer))) button.activateOnClick = buffer;
				ImGui::SetItemTooltip("Names of entities made active on a click (comma separated), e.g. an inactive Rain emitter");
				ImGui::DragFloat("For (s)", &button.activeSeconds, 0.1f, 0.0f, 3600.0f, "%.1f");
				std::snprintf(buffer, sizeof(buffer), "%s", button.stateOnClick.c_str());
				if (ImGui::InputText("Go to state on click", buffer, sizeof(buffer))) button.stateOnClick = buffer;
				ImGui::SetItemTooltip("A UI layout state: \"State\" (the state machine above the button) or \"Machine: State\"");
				ImGui::SetItemTooltip("Then inactive again (a click meanwhile starts the time over). 0: they stay on");
				ImGui::ColorEdit3("Hover tint", &button.hoverTint.x);
				ImGui::SliderFloat("Hover scale", &button.hoverScale, 0.5f, 2.0f, "%.2f");
				ImGui::SliderFloat("Pressed scale", &button.pressedScale, 0.5f, 2.0f, "%.2f");
				ImGui::TextDisabled("Clicked %u times (works in edit mode too)", button.clicks);
				if (!scene.GetSceneGraph().GetRegistry().Has<SpriteComponent>(entity) && !scene.GetSceneGraph().GetRegistry().Has<TextComponent>(entity)) {
					ImGui::TextDisabled("Needs the entity's sprite or screen text to click");
				}
			}

			void DrawUIDraggableInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				auto& drag = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::UIDraggableComponent>(entity);
				ImGui::Checkbox("Enabled", &drag.enabled);
				ImGui::SetItemTooltip("The player can drag it with the mouse while the game plays");
				int axis = static_cast<int>(drag.axis);
				if (ImGui::Combo("Axis", &axis, "Both\0Horizontal\0Vertical\0")) drag.axis = static_cast<Fox::Scene::UIDraggableComponent::Axis>(axis);
				ImGui::Checkbox("Stay inside", &drag.stayInside);
				ImGui::SetItemTooltip("Its parent's rectangle (the screen)");
				ImGui::Checkbox("To front", &drag.toFront);
				ImGui::SetItemTooltip("In front of its siblings while dragged");
				ImGui::DragFloat("Snap (px)", &drag.snap, 1.0f, 0.0f, 1000.0f, "%.0f");
				ImGui::SetItemTooltip("A grid it moves on (0: none)");
				char buffer[256];
				std::snprintf(buffer, sizeof(buffer), "%s", drag.dropOn.c_str());
				if (ImGui::InputText("Drop on", buffer, sizeof(buffer))) drag.dropOn = buffer;
				ImGui::SetItemTooltip("Names of the UI elements it may be dropped on (comma separated, \"Slot*\": every name\nstarting with Slot). Empty: any element");
				ImGui::Checkbox("Centre on it", &drag.snapToTarget);
				ImGui::Checkbox("Back if dropped elsewhere", &drag.returnBack);
				if (!Fox::UI::Editing::IsElement(scene, entity)) ImGui::TextDisabled("Needs the entity's sprite or screen text to drag");
			}

			// The UI elements a state machine lays out: the topmost under its entity (their children follow them)
			std::vector<Entity> MachineElements(Scene& scene, Entity machineEntity) {
				Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
				auto& registry = graph.GetRegistry();
				auto isElement = [&](Entity e) {
					if (registry.Has<SpriteComponent>(e)) return true;
					const TextComponent* text = registry.TryGet<TextComponent>(e);
					return text && text->space == TextComponent::Space::Screen && text->style == TextComponent::Style::Flat;
				};
				std::vector<Entity> elements;
				for (Entity e : graph.Subtree(machineEntity)) {
					if (e == machineEntity || !isElement(e)) continue;
					bool topmost = true;
					for (Entity up = graph.GetParent(e); graph.IsValid(up) && up != machineEntity; up = graph.GetParent(up)) {
						if (isElement(up)) { topmost = false; break; }
					}
					if (topmost) elements.push_back(e);
				}
				return elements;
			}

			Fox::Scene::UILayout* ElementLayout(Scene& scene, Entity e) {
				auto& registry = scene.GetSceneGraph().GetRegistry();
				if (SpriteComponent* sprite = registry.TryGet<SpriteComponent>(e)) return &sprite->layout;
				if (TextComponent* text = registry.TryGet<TextComponent>(e)) return &text->layout;
				return nullptr;
			}

			void DrawTransitionEditor(Fox::Scene::UIStateMachineComponent& machine, Fox::Scene::UIStateMachineComponent::Transition& t, bool endpoints) {
				using Machine = Fox::Scene::UIStateMachineComponent;
				auto stateCombo = [&](const char* label, std::string& value, bool any) {
					if (ImGui::BeginCombo(label, value.empty() ? "(none)" : value.c_str())) {
						if (any && ImGui::Selectable("* (any state)", value == "*")) value = "*";
						for (const Machine::State& state : machine.states) {
							if (ImGui::Selectable(state.name.c_str(), value == state.name)) value = state.name;
						}
						ImGui::EndCombo();
					}
				};
				if (endpoints) {
					stateCombo("From", t.from, true);
					stateCombo("To", t.to, false);
				}
				ImGui::DragFloat("Duration (s)", &t.duration, 0.01f, 0.0f, 10.0f, "%.2f");
				ImGui::SetItemTooltip("Each element's way from where it is to where the state has it");
				if (ImGui::BeginCombo("Easing", Fox::UI::EasingName(t.easing))) {
					for (int e = 0; e <= static_cast<int>(Machine::Easing::BounceInOut); e++) {
						const auto easing = static_cast<Machine::Easing>(e);
						if (ImGui::Selectable(Fox::UI::EasingName(easing), easing == t.easing)) t.easing = easing;
					}
					ImGui::EndCombo();
				}
				ImGui::DragFloat("Stagger (s)", &t.stagger, 0.005f, 0.0f, 2.0f, "%.3f");
				ImGui::SetItemTooltip("Between one element's start and the next's: a cascade");
				int order = static_cast<int>(t.order);
				const char* orders[] = { "In order", "Reverse", "From the centre", "Random" };
				if (ImGui::Combo("Order", &order, orders, IM_ARRAYSIZE(orders))) t.order = static_cast<Machine::Order>(order);
				ImGui::DragFloat("Arc (px)", &t.arc, 1.0f, -2000.0f, 2000.0f, "%.0f");
				ImGui::SetItemTooltip("Swoops this far to the side of its path half way (negative: the other side)");
				ImGui::SliderInt("Spins", &t.spins, -4, 4);
				ImGui::SetItemTooltip("Whole turns on the way");
				ImGui::SliderFloat("Pop", &t.pop, -0.9f, 2.0f, "%.2f");
				ImGui::SetItemTooltip("Scale bump half way (0.3: a third larger)");
				ImGui::SliderFloat("Fade dip", &t.fade, 0.0f, 1.0f, "%.2f");
				// Combos
				if (ImGui::BeginCombo("##style", "Style...", ImGuiComboFlags_NoArrowButton)) {
					using E = Machine::Easing;
					using O = Machine::Order;
					auto style = [&](float duration, E easing, float stagger, O o, float arc, int spins, float pop, float fade) {
						t.duration = duration; t.easing = easing; t.stagger = stagger; t.order = o; t.arc = arc; t.spins = spins; t.pop = pop; t.fade = fade;
					};
					if (ImGui::Selectable("Cascade pop (back out, in order)")) style(0.55f, E::BackOut, 0.07f, O::InOrder, 0.0f, 0, 0.25f, 0.0f);
					if (ImGui::Selectable("Swoop (arc, reverse)")) style(0.8f, E::CubicInOut, 0.05f, O::Reverse, 180.0f, 0, 0.0f, 0.2f);
					if (ImGui::Selectable("Spin storm (random, a turn)")) style(0.9f, E::ExpoOut, 0.04f, O::Random, 60.0f, 1, 0.35f, 0.0f);
					if (ImGui::Selectable("Elastic snap (from the centre)")) style(1.1f, E::ElasticOut, 0.05f, O::FromCenter, 0.0f, 0, 0.0f, 0.0f);
					if (ImGui::Selectable("Bounce drop")) style(0.9f, E::BounceOut, 0.08f, O::InOrder, 0.0f, 0, 0.0f, 0.0f);
					if (ImGui::Selectable("Soft fade")) style(0.5f, E::SineInOut, 0.02f, O::InOrder, 0.0f, 0, 0.0f, 0.5f);
					ImGui::EndCombo();
				}
			}

			void DrawUIStateMachineInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				using Machine = Fox::Scene::UIStateMachineComponent;
				Machine& machine = scene.GetSceneGraph().GetRegistry().Get<Machine>(entity);
				ImGui::Checkbox("On", &machine.enabled);
				if (ImGui::BeginCombo("Initial state", machine.initial.empty() ? "(the first)" : machine.initial.c_str())) {
					if (ImGui::Selectable("(the first)", machine.initial.empty())) machine.initial.clear();
					for (const Machine::State& state : machine.states) {
						if (ImGui::Selectable(state.name.c_str(), machine.initial == state.name)) machine.initial = state.name;
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("The state the game starts in");
				if (machine.current.empty()) {
					ImGui::TextDisabled("Not driving the layouts: the elements show their own (Go previews a state)");
				}
				else {
					ImGui::Text("%s %s", machine.transitioning ? "Going to" : "In", machine.current.c_str());
					ImGui::SameLine();
					if (ImGui::SmallButton("Stop")) { machine.current.clear(); machine.transitioning = false; machine.shownPoses.clear(); }
					ImGui::SetItemTooltip("The elements show their own layouts again (to edit them)");
				}

				const std::vector<Entity> elements = MachineElements(scene, entity);
				auto capture = [&](Machine::State& state) {
					std::vector<Machine::Pose> poses;
					for (Entity e : elements) {
						Machine::Pose pose;
						pose.element = scene.GetSceneGraph().GetName(e);
						if (Fox::Scene::UILayout* layout = ElementLayout(scene, e)) pose.layout = *layout;
						// Kept: how hidden it was in this state
						for (const Machine::Pose& old : state.poses) if (old.element == pose.element) pose.alpha = old.alpha;
						poses.push_back(pose);
					}
					state.poses = std::move(poses);
				};

				ImGui::SeparatorText("States");
				int remove = -1;
				for (int i = 0; i < static_cast<int>(machine.states.size()); i++) {
					Machine::State& state = machine.states[i];
					ImGui::PushID(i);
					const bool open = ImGui::TreeNodeEx("##state", ImGuiTreeNodeFlags_DefaultOpen * (i == 0), "%s%s", state.name.c_str(),
						machine.current == state.name ? "  (current)" : "");
					ImGui::SameLine();
					if (ImGui::SmallButton("Go")) machine.requested = state.name;
					ImGui::SetItemTooltip("Goes there with its transition (also in edit mode)");
					if (open) {
						char buffer[128];
						std::snprintf(buffer, sizeof(buffer), "%s", state.name.c_str());
						if (ImGui::InputText("Name", buffer, sizeof(buffer))) {
							const std::string old = state.name;
							state.name = buffer;
							// The transitions and sequences that named it follow it
							for (Machine::Transition& t : machine.transitions) { if (t.from == old) t.from = state.name; if (t.to == old) t.to = state.name; }
							for (Machine::State& other : machine.states) if (other.next == old) other.next = state.name;
							if (machine.initial == old) machine.initial = state.name;
						}
						if (ImGui::Button("Capture")) capture(state);
						ImGui::SetItemTooltip("The elements' layouts as they are now become this state");
						ImGui::SameLine();
						if (ImGui::Button("Apply to the elements")) {
							for (const Machine::Pose& pose : state.poses) {
								for (Entity e : elements) {
									if (scene.GetSceneGraph().GetName(e) != pose.element) continue;
									if (Fox::Scene::UILayout* layout = ElementLayout(scene, e)) *layout = pose.layout;
								}
							}
							machine.current.clear();
							machine.transitioning = false;
							machine.shownPoses.clear();
						}
						ImGui::SetItemTooltip("Lays the elements out as this state has them, to edit it (then Capture)");
						if (ImGui::BeginCombo("Then", state.next.empty() ? "(stays)" : state.next.c_str())) {
							if (ImGui::Selectable("(stays)", state.next.empty())) state.next.clear();
							for (const Machine::State& other : machine.states) {
								if (&other != &state && ImGui::Selectable(other.name.c_str(), state.next == other.name)) state.next = other.name;
							}
							ImGui::EndCombo();
						}
						ImGui::SetItemTooltip("Goes on to this state by itself (a sequence: an intro, an attract loop)");
						if (!state.next.empty()) ImGui::DragFloat("After (s)", &state.hold, 0.01f, 0.0f, 60.0f, "%.2f");
						for (int p = 0; p < static_cast<int>(state.poses.size()); p++) {
							ImGui::PushID(p);
							ImGui::SliderFloat(state.poses[p].element.c_str(), &state.poses[p].alpha, 0.0f, 1.0f, "alpha %.2f");
							ImGui::PopID();
						}
						if (state.poses.empty()) ImGui::TextDisabled("No poses: Capture lays them out");
						if (ImGui::SmallButton("Remove state")) remove = i;
						ImGui::TreePop();
					}
					ImGui::PopID();
				}
				if (remove >= 0) machine.states.erase(machine.states.begin() + remove);
				if (ImGui::Button("Add a state (captured now)")) {
					Machine::State state;
					state.name = "State " + std::to_string(machine.states.size() + 1);
					capture(state);
					machine.states.push_back(state);
				}
				ImGui::TextDisabled("%zu elements under it are laid out (the topmost; children follow)", elements.size());

				ImGui::SeparatorText("Transitions");
				int removeTransition = -1;
				for (int i = 0; i < static_cast<int>(machine.transitions.size()); i++) {
					Machine::Transition& t = machine.transitions[i];
					ImGui::PushID(1000 + i);
					if (ImGui::TreeNodeEx("##transition", 0, "%s -> %s", t.from.c_str(), t.to.empty() ? "?" : t.to.c_str())) {
						DrawTransitionEditor(machine, t, true);
						if (ImGui::SmallButton("Remove transition")) removeTransition = i;
						ImGui::TreePop();
					}
					ImGui::PopID();
				}
				if (removeTransition >= 0) machine.transitions.erase(machine.transitions.begin() + removeTransition);
				if (ImGui::Button("Add a transition")) {
					Machine::Transition t = machine.defaultTransition;
					t.from = "*";
					t.to = machine.states.empty() ? std::string() : machine.states.front().name;
					machine.transitions.push_back(t);
				}
				ImGui::PushID("default");
				if (ImGui::TreeNodeEx("##default", 0, "Any other (the default)")) {
					DrawTransitionEditor(machine, machine.defaultTransition, false);
					ImGui::TreePop();
				}
				ImGui::PopID();
				ImGui::TextDisabled("Buttons: Go to state on click. Scripts: UI.SetState(entity, \"State\")");
			}

			void DrawUIAnimationInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				using Animation = Fox::Scene::UIAnimationComponent;
				Animation& animation = scene.GetSceneGraph().GetRegistry().Get<Animation>(entity);
				ImGui::Checkbox("On", &animation.enabled);
				int repeat = static_cast<int>(animation.repeat);
				const char* repeats[] = { "Once", "Loop", "Ping-pong" };
				if (ImGui::Combo("Repeat", &repeat, repeats, IM_ARRAYSIZE(repeats))) animation.repeat = static_cast<Animation::Repeat>(repeat);
				ImGui::SliderFloat("Speed", &animation.speed, 0.05f, 5.0f, "%.2fx", ImGuiSliderFlags_Logarithmic);
				ImGui::Checkbox("Play when the game starts", &animation.playOnStart);
				ImGui::SetItemTooltip("Or from a script: UI.Play(entity)");
				ImGui::Checkbox("Preview in edit mode", &animation.previewInEditor);
				ImGui::SameLine();
				if (ImGui::SmallButton("Play")) { animation.time = 0.0f; animation.playing = true; animation.triggered = true; }

				const char* properties[] = { "Position", "Scale", "Rotation", "Alpha", "Tint" };
				int remove = -1, moveUp = -1;
				for (int i = 0; i < static_cast<int>(animation.steps.size()); i++) {
					Animation::Step& step = animation.steps[i];
					ImGui::PushID(i);
					ImGui::SeparatorText(("Step " + std::to_string(i + 1) + (step.withPrevious && i > 0 ? " (with the previous)" : "")).c_str());
					int property = static_cast<int>(step.property);
					if (ImGui::Combo("Property", &property, properties, IM_ARRAYSIZE(properties)) && property != static_cast<int>(step.property)) {
						step.property = static_cast<Animation::Property>(property);
						// A sensible target for the new property
						step.to = step.property == Animation::Property::Scale || step.property == Animation::Property::Alpha
							|| step.property == Animation::Property::Tint ? glm::vec4(1.0f) : glm::vec4(0.0f);
						step.from = step.to;
					}
					auto value = [&](const char* label, glm::vec4& v) {
						switch (step.property) {
						case Animation::Property::Position: ImGui::DragFloat2(label, &v.x, 1.0f, -10000.0f, 10000.0f, "%.0f px"); break;
						case Animation::Property::Scale: ImGui::DragFloat2(label, &v.x, 0.01f, -10.0f, 10.0f, "%.2f"); break;
						case Animation::Property::Rotation: ImGui::DragFloat(label, &v.x, 1.0f, -3600.0f, 3600.0f, "%.0f deg"); break;
						case Animation::Property::Alpha: ImGui::SliderFloat(label, &v.x, 0.0f, 1.0f, "%.2f"); break;
						case Animation::Property::Tint: ImGui::ColorEdit3(label, &v.x); break;
						}
					};
					value("To", step.to);
					ImGui::Checkbox("From", &step.useFrom);
					ImGui::SetItemTooltip("Start from this value (else from where the steps before left it: neutral at first)");
					if (step.useFrom) { ImGui::SameLine(); value("##from", step.from); }
					ImGui::DragFloat("Duration (s)", &step.duration, 0.01f, 0.0f, 60.0f, "%.2f");
					ImGui::DragFloat("Delay (s)", &step.delay, 0.01f, 0.0f, 60.0f, "%.2f");
					if (ImGui::BeginCombo("Easing", Fox::UI::EasingName(step.easing))) {
						for (int e = 0; e <= static_cast<int>(Animation::Easing::BounceInOut); e++) {
							const auto easing = static_cast<Animation::Easing>(e);
							if (ImGui::Selectable(Fox::UI::EasingName(easing), easing == step.easing)) step.easing = easing;
						}
						ImGui::EndCombo();
					}
					if (i > 0) ImGui::Checkbox("With the previous step", &step.withPrevious);
					ImGui::SetItemTooltip("Starts at the same time as the step before (both play at once) instead of after it");
					if (i > 0) { if (ImGui::SmallButton("Up")) moveUp = i; ImGui::SameLine(); }
					if (ImGui::SmallButton("Remove")) remove = i;
					ImGui::PopID();
				}
				if (moveUp > 0) std::swap(animation.steps[moveUp], animation.steps[moveUp - 1]);
				if (remove >= 0) animation.steps.erase(animation.steps.begin() + remove);
				if (ImGui::Button("Add step")) {
					Animation::Step step;
					step.property = Animation::Property::Position;
					step.to = glm::vec4(0.0f, -40.0f, 0.0f, 0.0f);
					animation.steps.push_back(step);
				}
				ImGui::SameLine();
				if (ImGui::BeginCombo("##examples", "Add an example...", ImGuiComboFlags_NoArrowButton)) {
					auto step = [](Animation::Property p, glm::vec4 to, float duration, Animation::Easing e, bool with = false, bool useFrom = false, glm::vec4 from = {}) {
						Animation::Step s; s.property = p; s.to = to; s.duration = duration; s.easing = e; s.withPrevious = with; s.useFrom = useFrom; s.from = from; return s;
					};
					using P = Animation::Property;
					using E = Animation::Easing;
					if (ImGui::Selectable("Pop in (scale and fade)")) {
						animation.steps = { step(P::Scale, glm::vec4(1.0f), 0.6f, E::BackOut, false, true, glm::vec4(0.2f)),
							step(P::Alpha, glm::vec4(1.0f), 0.4f, E::QuadOut, true, true, glm::vec4(0.0f)) };
						animation.repeat = Animation::Repeat::Once;
					}
					if (ImGui::Selectable("Slide in from the left")) {
						animation.steps = { step(P::Position, glm::vec4(0.0f), 0.8f, E::CubicOut, false, true, glm::vec4(-600.0f, 0.0f, 0.0f, 0.0f)),
							step(P::Alpha, glm::vec4(1.0f), 0.5f, E::Linear, true, true, glm::vec4(0.0f)) };
						animation.repeat = Animation::Repeat::Once;
					}
					if (ImGui::Selectable("Bounce down")) {
						animation.steps = { step(P::Position, glm::vec4(0.0f), 1.0f, E::BounceOut, false, true, glm::vec4(0.0f, -300.0f, 0.0f, 0.0f)) };
						animation.repeat = Animation::Repeat::Once;
					}
					if (ImGui::Selectable("Pulse (scale and tint)")) {
						animation.steps = { step(P::Scale, glm::vec4(1.15f), 0.5f, E::SineInOut), step(P::Tint, glm::vec4(1.0f, 0.8f, 0.4f, 1.0f), 0.5f, E::SineInOut, true) };
						animation.repeat = Animation::Repeat::PingPong;
					}
					if (ImGui::Selectable("Spin")) {
						animation.steps = { step(P::Rotation, glm::vec4(360.0f), 2.0f, E::Linear) };
						animation.repeat = Animation::Repeat::Loop;
					}
					if (ImGui::Selectable("Wobble (elastic)")) {
						animation.steps = { step(P::Rotation, glm::vec4(0.0f), 1.2f, E::ElasticOut, false, true, glm::vec4(25.0f)) };
						animation.repeat = Animation::Repeat::Once;
					}
					ImGui::EndCombo();
				}
				if (!scene.GetSceneGraph().GetRegistry().Has<SpriteComponent>(entity) && !scene.GetSceneGraph().GetRegistry().Has<TextComponent>(entity)) {
					ImGui::TextDisabled("Animates the entity's sprite or screen text (add one)");
				}
			}

			void DrawTextInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				TextComponent& text = scene.GetSceneGraph().GetRegistry().Get<TextComponent>(entity);
				ImGui::Checkbox("On", &text.enabled);
				char buffer[4096];
				std::snprintf(buffer, sizeof(buffer), "%s", text.text.c_str());
				if (ImGui::InputTextMultiline("Text", buffer, sizeof(buffer), ImVec2(0.0f, ImGui::GetTextLineHeight() * 3.5f))) {
					text.text = buffer;
				}
				// The fonts are the files in Fonts/: read again every few seconds, and at once when one is dropped in
				static std::vector<std::string> fonts;
				static double listed = -10.0;
				static int fontsRevision = -1;
				if (ImGui::GetTime() - listed > 3.0 || fontsRevision != Fox::Text::FontsRevision()) {
					fonts = Fox::Text::ListFonts();
					listed = ImGui::GetTime();
					fontsRevision = Fox::Text::FontsRevision();
				}
				// Shown without the folder ("Fonts/Name.ttf" as "Name.ttf"; subfolders kept)
				auto fontLabel = [](const std::string& font) { return font.rfind("Fonts/", 0) == 0 ? font.substr(6) : font; };
				const std::string defaultFont = Fox::Text::DefaultFont();
				const bool missing = !text.font.empty() && std::find(fonts.begin(), fonts.end(), text.font) == fonts.end();
				const std::string shownFont = text.font.empty()
					? "Default (" + (defaultFont.empty() ? std::string("none") : fontLabel(defaultFont)) + ")"
					: fontLabel(text.font) + (missing ? " (missing)" : "");
				if (missing) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.5f, 0.4f, 1.0f));
				const bool open = ImGui::BeginCombo("Font", shownFont.c_str());
				if (missing) ImGui::PopStyleColor();
				if (open) {
					if (ImGui::Selectable("Default: the first font in Fonts/", text.font.empty())) text.font.clear();
					ImGui::Separator();
					for (const std::string& font : fonts) {
						if (ImGui::Selectable(fontLabel(font).c_str(), font == text.font)) text.font = font;
						if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", font.c_str());
					}
					if (fonts.empty()) ImGui::TextDisabled("No .ttf or .otf files in Fonts/");
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Fonts are the .ttf and .otf files in the Fonts folder (subfolders too). To add one, put it there,\n"
					"or drop it on the window: it is copied to Fonts/ and the selected text takes it.");
				ImGui::SameLine();
				if (ImGui::SmallButton("Folder")) {
					std::error_code error;
					std::filesystem::create_directories("Fonts", error);
					const std::string folder = std::filesystem::absolute("Fonts", error).generic_string();
					SDL_OpenURL(("file:///" + folder).c_str());
				}
				ImGui::SetItemTooltip("Opens the Fonts folder: fonts put there are in the list within a few seconds");

				int space = static_cast<int>(text.space);
				const char* spaces[] = { "World", "Screen (UI)" };
				if (ImGui::Combo("Where", &space, spaces, IM_ARRAYSIZE(spaces))) {
					text.space = static_cast<TextComponent::Space>(space);
					text.size = text.space == TextComponent::Space::Screen ? 64.0f : 1.0f;
				}
				int style = static_cast<int>(text.style);
				const char* styles[] = { "Flat", "3D (extruded)" };
				ImGui::Combo("Style", &style, styles, IM_ARRAYSIZE(styles));
				text.style = static_cast<TextComponent::Style>(style);
				const bool screen = text.space == TextComponent::Space::Screen;
				const bool geometry = !screen || text.style == TextComponent::Style::Extruded;
				if (!screen) {
					ImGui::Checkbox("Billboard (faces the camera)", &text.billboard);
				}

				ImGui::SeparatorText("Look");
				ImGui::DragFloat(screen ? "Size (px at 1080 lines)" : "Size (m)", &text.size, screen ? 0.5f : 0.01f, 0.01f, 4000.0f, "%.2f");
				int align = std::clamp(text.align, 0, 2);
				const char* aligns[] = { "Left", "Centre", "Right" };
				if (ImGui::Combo("Align", &align, aligns, IM_ARRAYSIZE(aligns))) text.align = align;
				ImGui::SliderFloat("Line spacing", &text.lineSpacing, 0.5f, 3.0f, "%.2f");
				ImGui::SliderFloat("Letter spacing (em)", &text.letterSpacing, -0.3f, 1.0f, "%.3f");
				ImGui::ColorEdit4("Colour", &text.color.x);
				ImageCombo("Fill image", text.fill);
				ImGui::SetItemTooltip("Textures the text over its bounds (multiplied by the colour)");
				ImageCombo("Mask", text.mask);
				ImGui::SetItemTooltip("Cuts the text out where the image is transparent (or dark, if it has no alpha): decorated text");
				if (geometry) {
					ImGui::SliderFloat("Roughness", &text.roughness, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Metallic", &text.metallic, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Glow", &text.emission, 0.0f, 50.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
					ImGui::SetItemTooltip("Emitted light of its colour: neon. In the world it lights what is around");
				}
				if (text.style == TextComponent::Style::Extruded) {
					ImGui::SeparatorText("3D");
					ImGui::SliderFloat("Depth (em)", &text.depth, 0.0f, 2.0f, "%.3f");
					ImGui::SliderInt("Subdivisions", &text.subdivisions, 0, 5);
					ImGui::SetItemTooltip("Each triangle split in four this many times: detail for the displacement");
					ImageCombo("Displacement", text.displacement);
					ImGui::SetItemTooltip("A height map over the text's bounds: grey 0.5 stays, white rises, black sinks (along the surface)");
					if (!text.displacement.empty()) {
						ImGui::SliderFloat("Displacement (em)", &text.displacementScale, -0.5f, 0.5f, "%.3f");
					}
				}
				if (screen) {
					ImGui::SeparatorText("Layout");
					if (text.style == TextComponent::Style::Flat) {
						LayoutEditor(text.layout, false);
					}
					else {
						// 3D text in the UI: placed on the screen by its anchor and offset (not in a UI parent)
						ImGui::SliderFloat2("Anchor", &text.layout.anchorMin.x, 0.0f, 1.0f, "%.2f");
						text.layout.anchorMax = text.layout.anchorMin;
						ImGui::DragFloat2("Offset (px)", &text.layout.offset.x, 0.5f, -10000.0f, 10000.0f, "%.1f");
						ImGui::SliderFloat2("Pivot", &text.layout.pivot.x, 0.0f, 1.0f, "%.2f");
					}
				}
				else {
					ImGui::SliderFloat2("Pivot", &text.layout.pivot.x, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("The point of the text at the entity: (0.5, 0.5) its middle, (0.5, 0) its bottom");
				}
				if (geometry && text.triangles > 0) {
					ImGui::TextDisabled("%llu triangles", static_cast<unsigned long long>(text.triangles));
				}
				if (geometry) {
					ImGui::TextDisabled("Geometry: made again when a change is let go");
				}
				if (!text.problem.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", text.problem.c_str());
				}
			}

			void DrawSpriteInspector(Scene& scene, Entity entity, SceneGraphEditor::InspectorState&) {
				SpriteComponent& sprite = scene.GetSceneGraph().GetRegistry().Get<SpriteComponent>(entity);
				ImGui::Checkbox("On", &sprite.enabled);
				ImageCombo("Image", sprite.image);
				ImageCombo("Mask", sprite.mask);
				ImGui::SetItemTooltip("Cuts the image out where this is transparent (or dark, if it has no alpha)");
				ImGui::ColorEdit4("Colour", &sprite.color.x);
				ImGui::Checkbox("Keep the image's proportions", &sprite.keepAspect);
				ImGui::SetItemTooltip("Its width from its height and the image (when not stretched)");
				ImGui::SeparatorText("Layout");
				LayoutEditor(sprite.layout, true);
				if (!sprite.problem.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", sprite.problem.c_str());
				}
			}

			// Prefab instances in the Hierarchy: the instance blue, what is under it a paler blue
			const ImVec4 PREFAB_COLOR(0.45f, 0.72f, 1.0f, 1.0f);
			const ImVec4 PREFAB_PART_COLOR(0.62f, 0.78f, 0.95f, 1.0f);
			std::string prefabMessage;
			using State = SceneGraphEditor::InspectorState;

			const char* ENTITY_PAYLOAD = "FOX_ENTITY";

			// An eye (crossed out: hidden) in the middle of a box
			void DrawEye(ImDrawList* draw, const ImVec2& low, const ImVec2& high, bool shut, ImU32 color) {
				const ImVec2 c((low.x + high.x) * 0.5f, (low.y + high.y) * 0.5f);
				const float w = std::min(high.x - low.x, high.y - low.y) * 0.42f, h = w * 0.95f;
				const float line = std::max(1.0f, w * 0.16f);
				draw->AddBezierQuadratic(ImVec2(c.x - w, c.y), ImVec2(c.x, c.y - h * 1.25f), ImVec2(c.x + w, c.y), color, line);
				draw->AddBezierQuadratic(ImVec2(c.x - w, c.y), ImVec2(c.x, c.y + h * 1.25f), ImVec2(c.x + w, c.y), color, line);
				draw->AddCircleFilled(c, w * 0.3f, color);
				if (shut) {
					draw->AddLine(ImVec2(c.x - w * 0.85f, c.y + h * 0.85f), ImVec2(c.x + w * 0.85f, c.y - h * 0.85f), color, line * 1.4f);
				}
			}

			float EyeWidth() { return std::floor(ImGui::GetTextLineHeight() * 1.3f); }

			// The screen's UI: its topmost elements (each with the elements under it). Not the UI on canvases in the world
			std::vector<Fox::ECS::Entity> ScreenUI(const Fox::Scene::SceneGraph& graph) {
				const auto& registry = graph.GetRegistry();
				auto isElement = [&](Fox::ECS::Entity e) {
					const TextComponent* text = registry.TryGet<TextComponent>(e);
					return registry.Has<SpriteComponent>(e)
						|| (text && text->space == TextComponent::Space::Screen && text->style == TextComponent::Style::Flat);
				};
				std::vector<Fox::ECS::Entity> found;
				auto consider = [&](Fox::ECS::Entity e) {
					for (Fox::ECS::Entity up = graph.GetParent(e); graph.IsValid(up); up = graph.GetParent(up)) {
						if (isElement(up) || registry.Has<Fox::Scene::UICanvasComponent>(up)) return;
					}
					found.push_back(e);
				};
				registry.Each<SpriteComponent>([&](Fox::ECS::Entity e, const SpriteComponent&) { consider(e); });
				registry.Each<TextComponent>([&](Fox::ECS::Entity e, const TextComponent&) {
					if (isElement(e) && !registry.Has<SpriteComponent>(e)) consider(e);
				});
				return found;
			}

			bool SameRotation(const glm::quat& a, const glm::quat& b) {
				return std::abs(glm::dot(a, b)) > 1.0f - 1e-6f;
			}

			// --- Component editors ---

			// An inspector section per component type. A new component type gets an entry here.
			struct ComponentEditor {
				const char* name;
				bool closeButton; // Removed with the section's close button (otherwise from its right-click menu)
				bool (*has)(Scene& scene, Entity entity);
				// Menu items adding it (shown while the entity does not have it)
				void (*addMenu)(Scene& scene, Entity entity);
				void (*remove)(Scene& scene, Entity entity);
				void (*draw)(Scene& scene, Entity entity, State& state);
			};

			void DrawTransform(Scene& scene, Entity entity, State& state) {
				Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
				Fox::Scene::Transform transform = graph.GetLocalTransform(entity);

				if (state.eulerEntity != entity || !SameRotation(state.eulerRotation, transform.rotation)) {
					state.eulerEntity = entity;
					state.eulerRotation = transform.rotation;
					state.euler = glm::degrees(glm::eulerAngles(transform.rotation));
				}

				bool changed = ImGui::DragFloat3("Position", &transform.position.x, 0.05f, 0.0f, 0.0f, "%.3f");
				if (ImGui::DragFloat3("Rotation", &state.euler.x, 0.5f, 0.0f, 0.0f, "%.1f")) {
					transform.rotation = glm::normalize(glm::quat(glm::radians(state.euler)));
					state.eulerRotation = transform.rotation;
					changed = true;
				}
				if (ImGui::DragFloat3("Scale", &transform.scale.x, 0.01f, 0.0f, 0.0f, "%.3f")) {
					for (int axis = 0; axis < 3; axis++) {
						if (std::abs(transform.scale[axis]) < 0.001f) {
							transform.scale[axis] = 0.001f; // A zero scale would lose the rotation for good
						}
					}
					changed = true;
				}
				if (changed) {
					graph.SetLocalTransform(entity, transform);
				}

				if (graph.GetParent(entity)) {
					const glm::vec3 world = glm::vec3(graph.GetWorldMatrix(entity)[3]);
					ImGui::TextDisabled("World position %.2f, %.2f, %.2f (relative to the parent above)", world.x, world.y, world.z);
				}
			}

			void DrawModelChoice(Scene& scene, MeshComponent& mesh, State& state) {
				if (!state.modelsListed) {
					state.modelFiles = SceneEditor::ListModels("Models");
					state.modelsListed = true;
				}
				if (ImGui::BeginCombo("File", mesh.file.empty() ? "(none)" : mesh.file.c_str())) {
					for (const std::string& file : state.modelFiles) {
						if (ImGui::Selectable(file.c_str(), file == mesh.file) && file != mesh.file) {
							mesh.file = file;
							scene.MeshChanged(&mesh, nullptr);
						}
					}
					if (state.modelFiles.empty()) {
						ImGui::TextDisabled("No .glb / .gltf files in Models/");
					}
					ImGui::EndCombo();
				}
				ImGui::SameLine();
				if (ImGui::SmallButton("Rescan")) {
					state.modelsListed = false;
				}
				if (ImGui::Checkbox("Displacement from normal maps", &mesh.displacement)) {
					scene.MeshChanged(&mesh, nullptr);
				}
				ImGui::SetItemTooltip("Real relief reconstructed from the model's normal maps: much more geometry, slower to load");
			}

			// A shape's size, texture coordinates and material (sphere, cube, plane, cylinder, cone)
			void DrawShape(Scene& scene, MeshComponent& mesh) {
				bool changed = false;
				switch (mesh.type) {
				case MeshComponent::Type::Cube:
					changed |= ImGui::DragFloat3("Size (m)", &mesh.size.x, 0.01f, 0.01f, 1000.0f, "%.2f");
					ImGui::SetItemTooltip("Width (x), height (y) and depth (z): a cuboid when they differ");
					break;
				case MeshComponent::Type::Plane: {
					float size[2] = { mesh.size.x, mesh.size.z };
					if (ImGui::DragFloat2("Size (m)", size, 0.01f, 0.01f, 10000.0f, "%.2f")) {
						mesh.size.x = size[0];
						mesh.size.z = size[1];
						changed = true;
					}
					ImGui::SetItemTooltip("Width (x) and depth (z); it faces up (+y)");
					break;
				}
				case MeshComponent::Type::Cylinder:
				case MeshComponent::Type::Cone:
					changed |= ImGui::DragFloat("Radius (m)", &mesh.radius, 0.01f, 0.01f, 100.0f, "%.2f");
					changed |= ImGui::DragFloat("Height (m)", &mesh.height, 0.01f, 0.01f, 1000.0f, "%.2f");
					break;
				default:
					changed |= ImGui::DragFloat("Radius (m)", &mesh.radius, 0.01f, 0.01f, 100.0f, "%.2f");
					break;
				}
				if (mesh.type != MeshComponent::Type::Sphere) {
					changed |= ImGui::Checkbox("Tiled textures", &mesh.tiled);
					ImGui::SetItemTooltip("Off: the textures (a Material component's, the emissive map) stretch over each face.\n"
						"On: they repeat every Tile size meters, so a larger shape gets more of them instead of bigger ones.");
					if (mesh.tiled) {
						changed |= ImGui::DragFloat("Tile size (m)", &mesh.tileSize, 0.01f, 0.01f, 100.0f, "%.2f");
					}
				}
				if (ImGui::BeginCombo("Preset", "Choose...")) {
					for (int i = 0; i < SceneEditor::SPHERE_PRESET_COUNT; i++) {
						if (ImGui::Selectable(SceneEditor::SPHERE_PRESETS[i])) {
							mesh.material = SceneEditor::SpherePreset(i);
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				auto& material = mesh.material;
				changed |= ImGui::ColorEdit3("Colour", &material.color.x);
				changed |= ImGui::SliderFloat("Roughness", &material.roughness, 0.0f, 1.0f, "%.2f");
				changed |= ImGui::SliderFloat("Metallic", &material.metallic, 0.0f, 1.0f, "%.2f");
				changed |= ImGui::SliderFloat("Transmission", &material.transmission, 0.0f, 1.0f, "%.2f");
				if (material.transmission > 0.0f) {
					changed |= ImGui::SliderFloat("Index of refraction", &material.ior, 1.0f, 2.5f, "%.2f");
					changed |= ImGui::ColorEdit3("Absorption colour", &material.attenuationColor.x);
					changed |= ImGui::DragFloat("Absorption distance (m)", &material.attenuationDistance, 0.05f, 0.0f, 100.0f, "%.2f");
				}

				// Emission: the sphere lights its surroundings (each triangle is sampled as a light)
				changed |= ImGui::ColorEdit3("Emission", &material.emission.x);
				changed |= ImGui::DragFloat("Emission strength", &material.emissionStrength, 0.1f, 0.0f, 10000.0f, "%.1f",
					ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("0: no glow. 1: as bright as a white surface under a sky of 1; lamps: 10 to 100");
				static std::vector<std::string> images;
				static bool imagesListed = false;
				if (!imagesListed) {
					images = Fox::Scene::TextureLibrary::ListImages("Textures");
					imagesListed = true;
				}
				if (ImGui::BeginCombo("Emissive map", material.emissionMap.empty() ? "(none)" : material.emissionMap.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("(none)", material.emissionMap.empty())) {
						material.emissionMap.clear();
						changed = true;
					}
					for (const std::string& image : images) {
						if (ImGui::Selectable(image.c_str(), image == material.emissionMap)) {
							material.emissionMap = image;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Multiplies the emission colour (sRGB image); laid on the shape by its texture coordinates");
				if (changed) {
					mesh.radius = std::max(mesh.radius, 0.01f);
					mesh.height = std::max(mesh.height, 0.01f);
					mesh.size = glm::max(mesh.size, glm::vec3(0.01f));
					mesh.tileSize = std::max(mesh.tileSize, 0.01f);
					scene.MeshChanged(&mesh, nullptr); // Rebuilt once the control is let go
				}
			}

			// Subdivision, smoothing and displacement of a model or shape, and baking them into a model file
			void DrawSurfaceDetail(Scene& scene, Entity entity, MeshComponent& mesh) {
				using Fox::Graphics::Geometry::SurfaceDetail;
				if (!ImGui::CollapsingHeader("Surface detail")) {
					return;
				}
				SurfaceDetail& detail = mesh.detail;
				const bool model = mesh.type == MeshComponent::Type::Model;
				bool changed = false;
				changed |= ImGui::SliderInt("Subdivisions", &detail.iterations, 0, SurfaceDetail::MAX_ITERATIONS);
				ImGui::SetItemTooltip("Each one splits every triangle in four (4x the triangles), up to %d million triangles in all",
					static_cast<int>(SurfaceDetail::MAX_TRIANGLES / 1'000'000));
				changed |= ImGui::SliderFloat("Smoothing", &detail.smoothing, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("0: the new vertices stay on the flat triangles.\n1: they round out between the old ones, as the normals curve (hard edges round too)");

				static std::vector<std::string> images;
				static bool listed = false;
				if (!listed) {
					// Height and displacement maps first
					images = Fox::Scene::TextureLibrary::ListImages("Textures");
					std::stable_partition(images.begin(), images.end(), [](const std::string& image) {
						std::string lower = image;
						std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
						return lower.find("displacement") != std::string::npos || lower.find("height") != std::string::npos || lower.find("bump") != std::string::npos;
					});
					listed = true;
				}
				const char* fromModel = model ? "(the model's normal maps)" : "(none: no displacement)";
				if (ImGui::BeginCombo("Height map", detail.heightMap.empty() ? fromModel : detail.heightMap.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable(fromModel, detail.heightMap.empty())) {
						detail.heightMap.clear();
						changed = true;
					}
					for (const std::string& image : images) {
						if (ImGui::Selectable(image.c_str(), image == detail.heightMap)) {
							detail.heightMap = image;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip(model ? "White is high. None: heights reconstructed from the model's own normal maps"
					: "White is high. Laid on by the shape's texture coordinates (tiled ones too)");
				changed |= ImGui::DragFloat("Strength (m)", &detail.strength, 0.001f, -5.0f, 5.0f, "%.3f");
				ImGui::SetItemTooltip("Lowest to highest point of the relief, along the normals (model units: metres for shapes and most models).\n"
					"Negative: inverted. 0: no displacement");
				if (!detail.heightMap.empty()) {
					changed |= ImGui::SliderFloat("Midlevel", &detail.midlevel, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("The map value that stays on the surface: 0 only pushes out, 0.5 out and in, 1 only in");
					changed |= ImGui::DragFloat("Tiling", &detail.tiling, 0.01f, 0.01f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("Repeats of the height map over the texture coordinates");
				}
				if (changed) {
					detail.iterations = std::clamp(detail.iterations, 0, SurfaceDetail::MAX_ITERATIONS);
					detail.tiling = std::max(detail.tiling, 0.01f);
					scene.MeshChanged(&mesh, nullptr); // Rebuilt once the control is let go
				}
				if (detail.Active() && detail.Displaces() && detail.iterations == 0) {
					ImGui::TextDisabled("Only the existing vertices move: subdivide for finer relief");
				}
				if (model) {
					ImGui::TextDisabled("Skinned and morphing parts are left as they are");
				}

				static std::string status;
				ImGui::BeginDisabled(!detail.Active());
				if (ImGui::Button("Bake into a model file")) {
					std::string file, error;
					status = scene.BakeSurfaceDetail(entity, file, error) ? "Baked into " + file : "Could not bake: " + error;
				}
				ImGui::EndDisabled();
				ImGui::SetItemTooltip("Writes the result as a new model (Models/Baked) and uses it in place of this one: the relief becomes part\n"
					"of the model, loads at once and can get detail of its own again (bake again for more)");
				if (!status.empty()) {
					ImGui::TextWrapped("%s", status.c_str());
				}
			}

			void DrawMesh(Scene& scene, Entity entity, State& state) {
				MeshComponent& mesh = scene.GetSceneGraph().GetRegistry().Get<MeshComponent>(entity);

				ImGui::Checkbox("Rendered", &mesh.enabled);
				ImGui::SetItemTooltip("Unchecked: the mesh stays in the scene, hidden");
				ImGui::SameLine();
				ImGui::Checkbox("Wireframe", &mesh.wireframe);
				ImGui::SetItemTooltip("Its triangles' edges drawn over it, about a pixel wide (colour: Environment > Image)");
				ImGui::SliderFloat("Outline", &mesh.outlineStrength, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("A glowing border around it, as for something the player can use (scripts: Entity.SetOutline)");
				if (mesh.outlineStrength > 0.0f) {
					ImGui::ColorEdit3("Outline colour", &mesh.outlineColor.x);
					ImGui::DragFloat("Outline width", &mesh.outlineWidth, 0.1f, 2.0f, 60.0f, "%.1f px");
					ImGui::SetItemTooltip("How far the glow reaches, in pixels on a 1080 pixels high display");
				}

				int type = static_cast<int>(mesh.type);
				const char* types[] = { "Model (glTF)", "Sphere", "Tree", "Cube", "Plane", "Cylinder", "Cone" };
				if (ImGui::Combo("Mesh", &type, types, IM_ARRAYSIZE(types)) && type != static_cast<int>(mesh.type)) {
					const MeshComponent::Type previous = mesh.type;
					mesh.type = static_cast<MeshComponent::Type>(type);
					if (mesh.type == MeshComponent::Type::Tree && !mesh.tree) {
						mesh.tree = std::make_shared<Fox::Scene::Tree>();
					}
					if (mesh.IsShape() && !MeshComponent::IsShape(previous)) {
						Scene::SetShapeDefaults(mesh); // Its size; a model's or tree's entity gets a plain material
					}
					else if (mesh.IsShape()) {
						const Fox::Scene::SurfaceMaterial kept = mesh.material;
						Scene::SetShapeDefaults(mesh);
						mesh.material = kept; // Another shape, the same material
					}
					scene.MeshChanged(&mesh, &previous);
				}

				switch (mesh.type) {
				case MeshComponent::Type::Model:
					DrawModelChoice(scene, mesh, state);
					break;
				case MeshComponent::Type::Sphere:
				case MeshComponent::Type::Cube:
				case MeshComponent::Type::Plane:
				case MeshComponent::Type::Cylinder:
				case MeshComponent::Type::Cone:
					DrawShape(scene, mesh);
					break;
				case MeshComponent::Type::Tree:
					if (mesh.tree && mesh.tree->mesh) {
						ImGui::TextDisabled("%zu triangles, %zu bones", mesh.tree->mesh->indices.size() / 3, mesh.tree->mesh->bones.size());
					}
					ImGui::TextWrapped("Shape, materials and wind: in the Trees window, which edits the selected tree.");
					break;
				}

				if (mesh.type == MeshComponent::Type::Model || mesh.IsShape()) {
					DrawSurfaceDetail(scene, entity, mesh);
				}

				if (mesh.placed) {
					ImGui::TextDisabled("Scene object %zu%s", mesh.object, mesh.shown ? "" : " (hidden)");
				}
				else {
					ImGui::TextDisabled("Not in the scene yet: it rebuilds once no control is held");
				}
			}

			void DrawLight(Scene& scene, Entity entity, State&) {
				Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
				LightComponent& light = graph.GetRegistry().Get<LightComponent>(entity);

				ImGui::Checkbox("On", &light.enabled);

				int type = static_cast<int>(light.type);
				const char* types[] = { "Directional (sun)", "Point", "Spot", "Area" };
				if (ImGui::Combo("Type", &type, types, IM_ARRAYSIZE(types))) {
					const bool area = light.type == LightComponent::Type::Area;
					light.type = static_cast<LightComponent::Type>(type); // Same room in the light buffer: no rebuild
					if (area != (light.type == LightComponent::Type::Area)) {
						scene.MarkStructureChanged(); // An area light is a panel in the scene, the others an entry in the light buffer
					}
				}

				ImGui::ColorEdit3("Colour", &light.color.x);
				if (light.type == LightComponent::Type::Directional) {
					ImGui::DragFloat("Strength", &light.intensity, 0.1f, 0.0f, 1000.0f, "%.1f");
					ImGui::SetItemTooltip("Irradiance on a surface facing it (times the colour)");
					ImGui::SliderFloat("Size", &light.angularRadius, 0.05f, 10.0f, "%.2f deg");
					ImGui::SetItemTooltip("Apparent radius of its disc in the sky (the real sun: 0.27). Larger = softer shadows");

					// Where it shines from: the entity's rotation, as direction and elevation in the sky
					glm::vec3 direction = glm::vec3(graph.GetWorldMatrix(entity)[2]);
					direction = glm::dot(direction, direction) > 1e-12f ? glm::normalize(direction) : glm::vec3(0.0f, 1.0f, 0.0f);
					float azimuth = glm::degrees(std::atan2(direction.z, direction.x));
					float elevation = glm::degrees(std::asin(glm::clamp(direction.y, -1.0f, 1.0f)));
					bool turned = ImGui::SliderFloat("Direction", &azimuth, -180.0f, 180.0f, "%.0f deg");
					turned |= ImGui::SliderFloat("Elevation", &elevation, -10.0f, 90.0f, "%.1f deg");
					if (turned && graph.HasTransform(entity)) {
						const float a = glm::radians(azimuth), e = glm::radians(elevation);
						Fox::Scene::Transform transform = graph.GetWorldTransform(entity);
						transform.rotation = Scene::RotationTowards(glm::vec3(std::cos(e) * std::cos(a), std::sin(e), std::cos(e) * std::sin(a)));
						graph.SetWorldTransform(entity, transform);
					}
				}
				else if (light.type == LightComponent::Type::Area) {
					ImGui::DragFloat("Intensity", &light.intensity, 0.1f, 0.0f, 10000.0f, "%.2f");
					ImGui::SetItemTooltip("Radiance of its surface (times the colour): how bright it looks. What it lights grows with its size");
					ImGui::DragFloat2("Size (m)", &light.size.x, 0.01f, 0.01f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("Width and height, along the entity's X and Y axes. Larger = softer shadows");
					ImGui::Checkbox("Two-sided", &light.twoSided);
					ImGui::SetItemTooltip("Glows on both sides; else only on its front, towards the entity's -Z axis");
					ImGui::TextDisabled("A glowing panel: seen, reflected and sampled as a light");
				}
				else {
					ImGui::DragFloat("Intensity", &light.intensity, 0.5f, 0.0f, 100000.0f, "%.1f");
					ImGui::SetItemTooltip("Irradiance 1 m away (times the colour); it falls off with the square of the distance");
					ImGui::DragFloat("Bulb radius (m)", &light.radius, 0.005f, 0.0f, 5.0f, "%.3f");
					ImGui::SetItemTooltip("0: hard shadows. The bulb itself is not seen");
					if (light.type == LightComponent::Type::Spot) {
						ImGui::SliderFloat("Inner angle", &light.innerConeAngle, 0.0f, 89.0f, "%.1f deg");
						ImGui::SliderFloat("Outer angle", &light.outerConeAngle, 0.5f, 90.0f, "%.1f deg");
						light.innerConeAngle = std::min(light.innerConeAngle, light.outerConeAngle);
						ImGui::TextDisabled("It shines along the entity's -Z axis");
					}
				}

				if (light.placed && light.type == LightComponent::Type::Area) {
					ImGui::TextDisabled("Panel: object %zu", light.object);
				}
				else if (light.placed) {
					ImGui::TextDisabled("Light %zu", light.index);
				}
				else {
					ImGui::TextDisabled("Not in the scene yet: it rebuilds once no control is held");
				}
			}

			void DrawWater(Scene& scene, Entity entity, State&) {
				WaterComponent& water = scene.GetSceneGraph().GetRegistry().Get<WaterComponent>(entity);

				// Its extent: placed anew when let go
				bool shape = ImGui::Checkbox("On", &water.enabled);
				shape |= ImGui::DragFloat2("Size (m)", &water.size.x, 0.1f, 1.0f, 500.0f, "%.1f");
				shape |= ImGui::SliderFloat("Cell size (m)", &water.cellSize, 0.05f, 1.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				const uint32_t width = std::clamp(static_cast<uint32_t>(std::round(water.size.x / std::max(water.cellSize, 0.02f))), 4u, 512u);
				const uint32_t depth = std::clamp(static_cast<uint32_t>(std::round(water.size.y / std::max(water.cellSize, 0.02f))), 4u, 512u);
				ImGui::TextDisabled("%u x %u cells. The water fills up to the entity's height; move it to change the level.", width, depth);
				if (shape) {
					scene.MarkStructureChanged();
				}

				ImGui::SeparatorText("Look");
				bool look = ImGui::ColorEdit3("Colour in depth", &water.color.x);
				ImGui::SetItemTooltip("What white light turns into after Clarity metres of water (absorption)");
				look |= ImGui::DragFloat("Clarity (m)", &water.clarity, 0.05f, 0.1f, 100.0f, "%.2f");
				look |= ImGui::SliderFloat("Roughness", &water.roughness, 0.0f, 0.3f, "%.3f");
				look |= ImGui::SliderFloat("Ripples", &water.ripples, 0.0f, 2.0f, "%.2f");
				ImGui::SetItemTooltip("The wind's ripples finer than the simulation's cells (capillary and short gravity waves)");

				ImGui::SeparatorText("Motion");
				look |= ImGui::SliderFloat("Wind (m/s)", &water.windSpeed, 0.0f, 25.0f, "%.1f");
				look |= ImGui::SliderFloat("Wind towards", &water.windDirection, -180.0f, 180.0f, "%.0f deg");
				if (look) {
					scene.WaterLookChanged(entity);
				}
				ImGui::SliderFloat("Waves", &water.waves, 0.0f, 2.5f, "%.2f");
				ImGui::SetItemTooltip("Strength of the waves a metre long and longer: longer and steeper with more wind");
				ImGui::SliderFloat("Gusts", &water.gust, 0.0f, 1.0f, "%.2f");
				ImGui::SliderFloat("Rain", &water.rain, 0.0f, 5.0f, "%.2f drops/m2/s", ImGuiSliderFlags_Logarithmic);
				ImGui::SliderFloat("Drop size (m)", &water.dropSize, 0.05f, 2.0f, "%.2f");
				ImGui::SliderFloat("Drop strength (m)", &water.dropStrength, 0.001f, 0.2f, "%.3f", ImGuiSliderFlags_Logarithmic);
				ImGui::SliderFloat("Viscosity", &water.viscosity, 0.0f, 0.5f, "%.3f m2/s");
				ImGui::SetItemTooltip("Eddy viscosity: how quickly the motion smooths out (the turbulence finer than a cell)");
				ImGui::SliderFloat("Bed friction", &water.friction, 0.0f, 0.05f, "%.4f");
				ImGui::Checkbox("Splash where clicked", &water.splashOnClick);
				ImGui::SetItemTooltip("In edit mode, a click on the water splashes it (instead of selecting)");

				ImGui::SeparatorText("Current");
				ImGui::Checkbox("Flows (river)", &water.current);
				ImGui::SetItemTooltip("Water is held above the level where it flows in and below it where it flows out, so it runs from one end to the other along its bed");
				if (water.current) {
					ImGui::DragFloat2("Inflow (x, z)", &water.inflow.x, 0.1f, 0.0f, 0.0f, "%.1f m");
					ImGui::SetItemTooltip("Where the water comes in: metres from the water's centre. Put it in the riverbed");
					ImGui::DragFloat2("Outflow (x, z)", &water.outflow.x, 0.1f, 0.0f, 0.0f, "%.1f m");
					ImGui::SliderFloat("Rise at inflow (m)", &water.inflowRise, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Drop at outflow (m)", &water.outflowDrop, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("The fall from end to end drives the current: more is faster");
					ImGui::SliderFloat("End radius (m)", &water.flowRadius, 0.25f, 10.0f, "%.2f");
				}

				ImGui::SeparatorText("Foam and spray");
				ImGui::SliderFloat("Foam", &water.foam, 0.0f, 3.0f, "%.2f");
				ImGui::SetItemTooltip("How much foam breaking and churning water makes: steep wave faces, converging flow, the shore, fast water, splashes");
				ImGui::SliderFloat("Foam lifetime (s)", &water.foamLifetime, 0.5f, 30.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Time for foam to fade to a third (the bubbles burst)");
				ImGui::SliderFloat("Spray", &water.spray, 0.0f, 3.0f, "%.2f");
				ImGui::SetItemTooltip("How many droplets breaking water throws up (and the wind tears off crests above 9 m/s)");
				ImGui::SliderFloat("Droplet size (m)", &water.dropletSize, 0.002f, 0.05f, "%.3f", ImGuiSliderFlags_Logarithmic);
				int droplets = static_cast<int>(water.sprayDroplets);
				if (ImGui::SliderInt("Droplets in flight", &droplets, 0, 65536, "%d", ImGuiSliderFlags_Logarithmic)) {
					water.sprayDroplets = static_cast<uint32_t>(std::max(droplets, 0));
				}
				ImGui::SetItemTooltip("Room for droplets at once (0: no spray). Changing it places the water anew");
				if (ImGui::IsItemDeactivatedAfterEdit()) {
					scene.MarkStructureChanged();
				}

				ImGui::SeparatorText("Performance");
				ImGui::Checkbox("Always update", &water.alwaysUpdate);
				ImGui::SetItemTooltip("Off: out of the camera's sight it moves in every fourth frame, and stands still over 60 m away.\nWater something floats in always moves");
				ImGui::TextDisabled("Now: %s", water.pace == WaterComponent::Pace::Full ? "every frame" : water.pace == WaterComponent::Pace::Slow
					? "out of sight, every fourth frame" : "out of sight and far away, paused");

				if (water.placed && water.simulation) {
					ImGui::TextDisabled("Simulated in %u steps a frame", water.simulation->LastSubsteps());
				}
				else {
					ImGui::TextDisabled("Not in the scene yet: it rebuilds once no control is held");
				}
			}

			void DrawPhysics(Scene& scene, Entity entity, State&) {
				PhysicsComponent& body = scene.GetSceneGraph().GetRegistry().Get<PhysicsComponent>(entity);
				const MeshComponent* mesh = scene.GetSceneGraph().GetRegistry().TryGet<MeshComponent>(entity);

				ImGui::Checkbox("On", &body.enabled);
				int motion = static_cast<int>(body.motion);
				const char* motions[] = { "Static", "Dynamic", "Kinematic" };
				if (ImGui::Combo("Motion", &motion, motions, 3)) {
					body.motion = static_cast<PhysicsComponent::Motion>(motion);
				}
				ImGui::SetItemTooltip("Static: stays. Dynamic: falls, collides, floats; its transform follows. Kinematic: follows its transform and pushes");

				// Its layer, by name
				const auto& layers = scene.GetEnvironment().layers;
				if (ImGui::BeginCombo("Layer", layers.Name(body.layer).c_str())) {
					for (int i = 0; i < Fox::Scene::PhysicsWorld::LAYER_COUNT; i++) {
						if (layers.names[i].empty() && i != body.layer) {
							continue; // Unnamed layers are not in use (name them in the Environment window)
						}
						if (ImGui::Selectable(layers.Name(i).c_str(), i == body.layer)) {
							body.layer = i;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("Which layers it collides with: Environment window > Collision layers");
				ImGui::Checkbox("Trigger", &body.trigger);
				ImGui::SetItemTooltip("Collides with nothing; its scripts (and those of what enters) get OnTriggerEnter / OnTriggerExit");

				int shape = static_cast<int>(body.shape);
				const char* shapes[] = { "Auto", "Box", "Sphere", "Capsule", "Convex hull", "Triangle mesh" };
				if (ImGui::Combo("Shape", &shape, shapes, 6)) {
					body.shape = static_cast<PhysicsComponent::Shape>(shape);
				}
				if (body.shape == PhysicsComponent::Shape::Auto) {
					const char* automatic = !mesh ? "a box"
						: mesh->type == MeshComponent::Type::Sphere ? "its sphere"
						: mesh->type == MeshComponent::Type::Cube ? "its box"
						: mesh->type == MeshComponent::Type::Plane ? "a thin box under it"
						: mesh->IsShape() ? "its convex hull"
						: mesh->type == MeshComponent::Type::Tree ? "its trunk (a capsule)"
						: body.motion == PhysicsComponent::Motion::Static ? "its model's triangles" : "its model's convex hull";
					ImGui::TextDisabled("Auto: %s", automatic);
				}
				const bool box = body.shape == PhysicsComponent::Shape::Box || (body.shape == PhysicsComponent::Shape::Auto && !mesh);
				if (box) {
					ImGui::DragFloat3("Half size (m)", &body.halfExtents.x, 0.01f, 0.01f, 100.0f, "%.2f");
				}
				if (body.shape == PhysicsComponent::Shape::Sphere || body.shape == PhysicsComponent::Shape::Capsule) {
					ImGui::DragFloat("Radius (m)", &body.radius, 0.01f, 0.01f, 100.0f, "%.2f");
				}
				if (body.shape == PhysicsComponent::Shape::Capsule) {
					ImGui::DragFloat("Half height (m)", &body.halfHeight, 0.01f, 0.01f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("Half the straight part, along the entity's y");
				}
				if (box || body.shape == PhysicsComponent::Shape::Sphere || body.shape == PhysicsComponent::Shape::Capsule) {
					ImGui::DragFloat3("Centre (m)", &body.center.x, 0.01f, -100.0f, 100.0f, "%.2f");
				}
				if (body.shape == PhysicsComponent::Shape::Mesh && body.motion == PhysicsComponent::Motion::Dynamic) {
					ImGui::TextDisabled("A triangle mesh has no inside: it moves as kinematic");
				}

				if (body.motion == PhysicsComponent::Motion::Dynamic) {
					ImGui::SeparatorText("Mass");
					ImGui::DragFloat("Mass (kg)", &body.mass, 0.5f, 0.0f, 100000.0f, body.mass > 0.0f ? "%.1f" : "from density");
					if (body.mass <= 0.0f) {
						ImGui::DragFloat("Density (kg/m3)", &body.density, 5.0f, 10.0f, 20000.0f, "%.0f");
						ImGui::SetItemTooltip("Water is 1000: lighter floats, heavier sinks. Wood 400-700, ice 917, stone 2600, steel 7850");
					}
				}
				ImGui::SeparatorText("Surface");
				ImGui::SliderFloat("Friction", &body.friction, 0.0f, 1.5f, "%.2f");
				ImGui::SliderFloat("Bounciness", &body.restitution, 0.0f, 1.0f, "%.2f");
				if (body.motion == PhysicsComponent::Motion::Dynamic) {
					ImGui::SliderFloat("Linear damping", &body.linearDamping, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Angular damping", &body.angularDamping, 0.0f, 1.0f, "%.2f");
					ImGui::Checkbox("Continuous collision", &body.continuous);
					ImGui::SetItemTooltip("Swept: fast, small bodies do not pass through others (slower)");
					ImGui::SeparatorText("Water");
					ImGui::Checkbox("Floats", &body.floats);
					ImGui::SetItemTooltip("In water: lifted by what it displaces, slowed and carried by the flow, and it splashes");
					if (body.floats) {
						ImGui::SliderFloat("Water drag", &body.waterDrag, 0.0f, 3.0f, "%.2f");
					}
				}

				if (scene.IsPhysicsPlaying()) {
					ImGui::TextDisabled(body.body != 0xffffffffu ? "Playing: changes apply when physics plays again" : "Playing: not a body (it was off)");
				}
				else {
					ImGui::TextDisabled("Play (F5) simulates it");
				}
			}

			// The prefab an instance comes from, and what it changes from it
			void DrawPrefab(Scene& scene, Entity entity, State&) {
				PrefabComponent& link = scene.GetSceneGraph().GetRegistry().Get<PrefabComponent>(entity);
				const std::string file = link.file; // Rebuilding may move the component
				const std::string name = std::filesystem::path(file).filename().string();
				ImGui::TextColored(PREFAB_COLOR, "%s", name.c_str());
				const size_t instances = scene.CountPrefabInstances(file);
				ImGui::SameLine();
				ImGui::TextDisabled("(%zu instance%s in the scene)", instances, instances == 1 ? "" : "s");

				const auto overrides = scene.GetPrefabOverrides(entity);
				std::string error;
				if (ImGui::Button("Apply to prefab")) {
					if (scene.ApplyPrefab(entity, error)) {
						prefabMessage = "Applied: every instance of " + name + " now shows this (keeping their own changes)";
					}
				}
				ImGui::SetItemTooltip("This instance as it is becomes the prefab");
				ImGui::SameLine();
				ImGui::BeginDisabled(overrides.empty());
				if (ImGui::Button("Revert all")) {
					scene.RevertPrefab(entity, "", error);
					prefabMessage = "Reverted to the prefab";
				}
				ImGui::EndDisabled();
				ImGui::SameLine();
				if (ImGui::Button("Unpack")) {
					scene.UnpackPrefab(entity);
					prefabMessage = "Unpacked: no longer linked to " + name;
					ImGui::TextDisabled("%s", prefabMessage.c_str());
					return;
				}
				ImGui::SetItemTooltip("Keep what is under it as ordinary entities, no longer following the prefab");
				if (!error.empty()) {
					prefabMessage = error;
				}

				ImGui::SeparatorText(overrides.empty() ? "No overrides: just as the prefab" : "Overrides (this instance only)");
				std::string revert;
				for (const auto& [key, value] : overrides) {
					// "path|component|field" shown as "path: component.field = value"
					std::string shown = key;
					const size_t bar = shown.find('|');
					const std::string path = shown.substr(0, bar);
					std::string rest = shown.substr(bar + 1);
					std::replace(rest.begin(), rest.end(), '|', '.');
					// Numbers short (floats come back as 0.600000023)
					const nlohmann::json parsed = nlohmann::json::parse(value, nullptr, false);
					std::string shownValue = value;
					auto number = [](double x) { char b[32]; std::snprintf(b, sizeof(b), "%.4g", x); return std::string(b); };
					if (parsed.is_number_float()) {
						shownValue = number(parsed.get<double>());
					}
					else if (parsed.is_array() && !parsed.empty() && std::all_of(parsed.begin(), parsed.end(), [](const nlohmann::json& v) { return v.is_number(); })) {
						shownValue = "[";
						for (size_t i = 0; i < parsed.size(); i++) shownValue += (i ? ", " : "") + number(parsed[i].get<double>());
						shownValue += "]";
					}
					std::string text = (path.empty() ? std::string("(itself)") : path) + ": " + rest + " = " + shownValue;
					if (text.size() > 90) {
						text = text.substr(0, 87) + "...";
					}
					ImGui::PushID(key.c_str());
					if (ImGui::SmallButton("revert")) {
						revert = key;
					}
					ImGui::PopID();
					ImGui::SameLine();
					ImGui::TextUnformatted(text.c_str());
				}
				if (!revert.empty()) {
					scene.RevertPrefab(entity, revert, error);
				}
				if (!prefabMessage.empty()) {
					ImGui::TextDisabled("%s", prefabMessage.c_str());
				}
				ImGui::TextDisabled("Its transform and name are its own; what is under it and its components follow the prefab");
			}

			// What the scripts offer: classes and their fields, and compile errors (the host's JSON, read again after
			// every reload)
			struct ScriptCatalog {
				struct Field { std::string name, type, value; };
				struct Class { std::string name; std::vector<Field> fields; };
				std::vector<Class> classes;
				std::vector<std::string> errors;
				uint64_t generation = UINT64_MAX;

				const Class* Find(const std::string& name) const {
					for (const Class& c : classes) {
						if (c.name == name) return &c;
					}
					return nullptr;
				}
			};

			const ScriptCatalog& Catalog(Scene& scene) {
				static ScriptCatalog catalog;
				auto* host = scene.GetScripts();
				if (!host || host->GetInfoGeneration() == catalog.generation) {
					return catalog;
				}
				catalog = ScriptCatalog{};
				catalog.generation = host->GetInfoGeneration();
				try {
					const nlohmann::json info = nlohmann::json::parse(host->GetInfo());
					for (const auto& error : info.value("errors", nlohmann::json::array())) {
						catalog.errors.push_back(error.get<std::string>());
					}
					for (const auto& entry : info.value("classes", nlohmann::json::array())) {
						ScriptCatalog::Class c;
						c.name = entry.value("name", std::string());
						for (const auto& field : entry.value("fields", nlohmann::json::array())) {
							c.fields.push_back({ field.value("name", std::string()), field.value("type", std::string()), field.value("value", std::string()) });
						}
						catalog.classes.push_back(std::move(c));
					}
				}
				catch (const std::exception&) {
				}
				return catalog;
			}

			// A new script file from a template; false if it exists or cannot be written
			bool CreateScriptFile(Scene& scene, const std::string& name, std::string& message) {
				auto* host = scene.GetScripts();
				if (!host) {
					message = "Scripts are off";
					return false;
				}
				const bool valid = !name.empty() && (std::isalpha(static_cast<unsigned char>(name[0])) || name[0] == '_')
					&& std::all_of(name.begin(), name.end(), [](char c) { return std::isalnum(static_cast<unsigned char>(c)) || c == '_'; });
				if (!valid) {
					message = "A class name: letters, digits and _";
					return false;
				}
				const std::filesystem::path file = host->GetScriptsDirectory() / (name + ".cs");
				if (std::filesystem::exists(file)) {
					message = file.filename().string() + " exists already";
					return false;
				}
				std::ofstream out(file);
				out << "using System.Numerics;\nusing Fox;\n\n"
					<< "public class " << name << " : Script\n{\n"
					<< "    public float speed = 1.0f; // Public fields show in the Inspector\n\n"
					<< "    public override void OnStart()\n    {\n        Debug.Log($\"{Entity.Name} starts\");\n    }\n\n"
					<< "    public override void OnUpdate(float deltaTime)\n    {\n    }\n}\n";
				if (!out) {
					message = "Cannot write " + file.string();
					return false;
				}
				out.close();
				host->Reload();
				message = "Created " + file.string();
				return true;
			}

			void DrawScript(Scene& scene, Entity entity, State&) {
				ScriptComponent& component = scene.GetSceneGraph().GetRegistry().Get<ScriptComponent>(entity);
				auto* host = scene.GetScripts();
				if (!host) {
					ImGui::TextWrapped("Scripts are off: %s", scene.GetScriptsError().c_str());
					return;
				}
				const ScriptCatalog& catalog = Catalog(scene);

				ImGui::Checkbox("On", &component.enabled);
				int remove = -1;
				for (size_t i = 0; i < component.scripts.size(); i++) {
					auto& entry = component.scripts[i];
					ImGui::PushID(static_cast<int>(i));
					ImGui::SeparatorText(entry.className.empty() ? "(no class)" : entry.className.c_str());
					if (ImGui::BeginCombo("Class", entry.className.c_str())) {
						for (const auto& c : catalog.classes) {
							if (ImGui::Selectable(c.name.c_str(), c.name == entry.className)) {
								entry.className = c.name;
							}
						}
						ImGui::EndCombo();
					}
					ImGui::SameLine();
					if (ImGui::SmallButton("Remove")) {
						remove = static_cast<int>(i);
					}
					const ScriptCatalog::Class* c = catalog.Find(entry.className);
					if (!c) {
						ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.3f, 1.0f), "No such script class%s", catalog.errors.empty() ? "" : " (the scripts do not compile)");
					}
					else {
						for (const auto& field : c->fields) {
							auto found = entry.fields.find(field.name);
							const bool overridden = found != entry.fields.end();
							std::string value = overridden ? found->second : field.value;
							bool changed = false;
							char text[32];
							if (field.type == "float") {
								float f = std::strtof(value.c_str(), nullptr);
								if (ImGui::DragFloat(field.name.c_str(), &f, 0.01f)) {
									std::snprintf(text, sizeof(text), "%g", f);
									value = text;
									changed = true;
								}
							}
							else if (field.type == "int") {
								int n = std::atoi(value.c_str());
								if (ImGui::DragInt(field.name.c_str(), &n)) {
									value = std::to_string(n);
									changed = true;
								}
							}
							else if (field.type == "bool") {
								bool b = value == "true";
								if (ImGui::Checkbox(field.name.c_str(), &b)) {
									value = b ? "true" : "false";
									changed = true;
								}
							}
							else if (field.type == "vector3") {
								float v[3] = { 0.0f, 0.0f, 0.0f };
								sscanf_s(value.c_str(), "%f,%f,%f", &v[0], &v[1], &v[2]);
								if (ImGui::DragFloat3(field.name.c_str(), v, 0.01f)) {
									char vector[96];
									std::snprintf(vector, sizeof(vector), "%g,%g,%g", v[0], v[1], v[2]);
									value = vector;
									changed = true;
								}
							}
							else {
								char buffer[256];
								std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
								if (ImGui::InputText(field.name.c_str(), buffer, sizeof(buffer))) {
									value = buffer;
									changed = true;
								}
							}
							if (changed) {
								entry.fields[field.name] = value;
							}
							if (overridden) {
								ImGui::SameLine();
								ImGui::PushID(field.name.c_str());
								if (ImGui::SmallButton("x")) {
									entry.fields.erase(field.name);
								}
								ImGui::SetItemTooltip("Back to the class's value (%s)", field.value.c_str());
								ImGui::PopID();
							}
						}
						if (scene.IsPlaying()) {
							ImGui::TextDisabled(entry.instance > 0 ? "Running (field edits apply when play starts again)" : "Not running");
						}
					}
					ImGui::PopID();
				}
				if (remove >= 0) {
					component.scripts.erase(component.scripts.begin() + remove);
				}

				ImGui::Spacing();
				if (ImGui::BeginCombo("##add", "Add script...")) {
					for (const auto& c : catalog.classes) {
						if (ImGui::Selectable(c.name.c_str())) {
							ScriptComponent::Entry entry;
							entry.className = c.name;
							component.scripts.push_back(std::move(entry));
						}
					}
					if (catalog.classes.empty()) {
						ImGui::TextDisabled("No script classes in %s", host->GetScriptsDirectory().string().c_str());
					}
					ImGui::EndCombo();
				}

				static char newName[64] = "NewScript";
				static std::string message;
				ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
				ImGui::InputText("##newscript", newName, sizeof(newName));
				ImGui::SameLine();
				if (ImGui::Button("New script file")) {
					if (CreateScriptFile(scene, newName, message)) {
						ScriptComponent::Entry entry;
						entry.className = newName;
						component.scripts.push_back(std::move(entry));
					}
				}
				ImGui::SetItemTooltip("Writes Scripts/<name>.cs from a template and adds it here; saving the file reloads it");
				if (!message.empty()) {
					ImGui::TextDisabled("%s", message.c_str());
				}

				if (!catalog.errors.empty()) {
					ImGui::SeparatorText("Compile errors");
					for (const auto& error : catalog.errors) {
						ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", error.c_str());
					}
				}
			}

			void DrawParticles(Scene& scene, Entity entity, State&) {
				ParticleComponent& particles = scene.GetSceneGraph().GetRegistry().Get<ParticleComponent>(entity);
				using Effect = ParticleComponent::Effect;
				ImGui::Checkbox("On", &particles.enabled);
				int effect = static_cast<int>(particles.effect);
				const char* effects[] = { "Fire", "Magic", "Leaves in the wind", "Orbs (enchanted)", "Sparks (bursts)", "Rain", "Custom (modules)" };
				if (ImGui::Combo("Effect", &effect, effects, IM_ARRAYSIZE(effects)) && effect != static_cast<int>(particles.effect)) {
					// Its defaults (the rebuild follows)
					particles = static_cast<Effect>(effect) == Effect::Custom ? Fox::Scene::Particles::CustomDefaults()
						: ParticleComponent::Preset(static_cast<Effect>(effect));
				}
				if (particles.effect == Effect::Custom) {
					// A modular emitter: its modules are many, edited in the Particle Editor
					ImGui::TextDisabled("Every module (shape, forces, colour and size over life,\nrendering, collision): Window > Particle Editor");
					int room = static_cast<int>(particles.maxParticles);
					if (ImGui::SliderInt("Max particles", &room, 1, 16384)) particles.maxParticles = static_cast<uint32_t>(room);
					ImGui::DragFloat(particles.burst > 0 ? "Bursts per s" : "Rate (per s)", &particles.rate, 0.5f, 0.0f, 20000.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
					ImGui::DragInt("Burst", &particles.burst, 1.0f, 0, 5000);
					ImGui::DragFloat("Lifetime (s)", &particles.lifetime, 0.01f, 0.02f, 600.0f, "%.2f");
					ImGui::DragFloat("Size (m)", &particles.size, 0.002f, 0.0005f, 50.0f, "%.3f");
					ImGui::DragFloat("Speed (m/s)", &particles.speed, 0.02f, 0.0f, 200.0f, "%.2f");
					ImGui::DragFloat("Gravity (m/s2)", &particles.gravity, 0.02f, -50.0f, 50.0f, "%.2f");
					if (particles.look == ParticleComponent::Look::Glow || particles.look == ParticleComponent::Look::Heat) {
						ImGui::DragFloat("Brightness", &particles.brightness, 0.1f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
					}
					ImGui::SliderFloat("Speed of time", &particles.playSpeed, 0.0f, 3.0f, "%.2fx");
					if (ImGui::Button("Restart")) particles.restart = true;
					ImGui::SameLine();
					if (ImGui::Button("Burst 50")) particles.burstNow += 50;
					return;
				}
				if (particles.effect == Effect::Fire) {
					ImGui::Checkbox("Volumetric flame", &particles.volumetric);
					ImGui::SetItemTooltip("A path traced flame of glowing gas (coloured by its temperature) inside the sprites");
					if (particles.volumetric) {
						ImGui::SliderFloat("Flame height (m)", &particles.flameHeight, 0.0f, 10.0f, "%.2f");
						ImGui::SetItemTooltip("0: from its radius and rise");
						ImGui::SliderFloat("Turbulence", &particles.turbulence, 0.0f, 1.5f, "%.2f");
					}
				}
				int most = static_cast<int>(particles.maxParticles);
				if (ImGui::SliderInt("Max particles", &most, 1, 4096)) {
					particles.maxParticles = static_cast<uint32_t>(most); // Room for them: with the rebuild once let go
				}
				ImGui::SliderFloat("Rate (per s)", &particles.rate, 0.0f, 500.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
				ImGui::SliderFloat("Lifetime (s)", &particles.lifetime, 0.1f, 60.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				ImGui::SliderFloat("Size (m)", &particles.size, 0.01f, 3.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				ImGui::SliderFloat(particles.effect == Effect::Magic ? "Swirl speed (m/s)" : particles.effect == Effect::Fire ? "Rise (m/s)"
					: particles.effect == Effect::Orbs ? "Wander (m/s)" : "Thrown (m/s)", &particles.speed, 0.0f, 10.0f, "%.2f");
				const bool area = particles.effect == Effect::Leaves || particles.effect == Effect::Orbs;
				ImGui::SliderFloat(area ? "Area half size (m)" : "Radius (m)", &particles.spread, 0.0f, 50.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				if (particles.effect == Effect::Orbs) {
					ImGui::SliderFloat("Hover height (m)", &particles.height, 0.1f, 10.0f, "%.2f");
					ImGui::SetItemTooltip("Above the ground (each orb half to one and a half times this)");
					ImGui::ColorEdit3("Second colour", &particles.color2.x);
					ImGui::SetItemTooltip("Each orb is a shade between the colour and this");
				}
				if (particles.effect == Effect::Leaves) {
					ImGui::SliderFloat("Start height (m)", &particles.height, 0.0f, 50.0f, "%.1f");
					static std::vector<std::string> images;
					static bool listed = false;
					if (!listed) {
						images = Fox::Scene::TextureLibrary::ListImages("Textures");
						listed = true;
					}
					const std::string shown = particles.texture.empty() ? "Textures/vahtera/vahtera_leaf.png" : particles.texture;
					if (ImGui::BeginCombo("Leaf texture", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
						for (const std::string& image : images) {
							if (ImGui::Selectable(image.c_str(), image == shown)) {
								particles.texture = image;
							}
						}
						ImGui::EndCombo();
					}
					ImGui::SetItemTooltip("Its albedo with alpha. Normal, roughness, metallic and ambient occlusion maps beside it are used\n"
						"when their names say so (e.g. leaf_normal.png, leaf_roughness.png)");
					ImGui::ColorEdit3("Tint", &particles.color.x);
				}
				else {
					ImGui::ColorEdit3(particles.effect == Effect::Fire ? "Light colour" : "Colour", &particles.color.x);
					ImGui::SliderFloat("Brightness", &particles.brightness, 0.0f, 200.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
					ImGui::Checkbox("Light", &particles.light);
					ImGui::SetItemTooltip(particles.effect == Effect::Orbs ? "A point light in each of the first dozen orbs: they light what is under them"
						: "A point light at it, flickering with it: it lights what is around");
					if (particles.light) {
						ImGui::SliderFloat("Light intensity", &particles.lightIntensity, 0.0f, 100.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
					}
				}
				ImGui::SliderFloat("Ramp (s)", &particles.ramp, 0.0f, 10.0f, "%.1f");
				ImGui::SetItemTooltip("Seconds it takes to start when switched on (its entity made active) and to stop when off");
				ImGui::Checkbox("Around the camera", &particles.followCamera);
				ImGui::SetItemTooltip("Born around the camera instead of the entity (rain over wherever you are)");
				if (particles.effect == Effect::Rain) {
					ImGui::TextDisabled("Rain wets the scene and ripples water while it falls");
				}
				if (particles.effect == Effect::Sparks || particles.burst > 0) {
					ImGui::SliderInt("Burst", &particles.burst, 0, 400);
					ImGui::SetItemTooltip("Particles born at once; the rate is then bursts per second (at random times). 0: steady");
				}
				if (particles.effect != Effect::Orbs) {
					bool lights = particles.particleLights;
					if (ImGui::Checkbox("Light emitting particles", &lights)) particles.particleLights = lights;
					ImGui::SetItemTooltip("The brightest particles are point lights of their own colour: they light what is around them");
					if (particles.particleLights) {
						ImGui::SliderInt("Lit particles", &particles.litParticles, 1, 64);
						ImGui::SetItemTooltip("How many of the brightest particles give light each frame (each one a light: more is noisier)");
						ImGui::SliderFloat("Particle light", &particles.particleLightIntensity, 0.0f, 50.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
					}
				}
				ImGui::SliderFloat("Wind (m/s)", &particles.windSpeed, 0.0f, 30.0f, "%.1f");
				ImGui::SetItemTooltip("How hard the scene's wind blows on them (its direction: Environment > Wind towards)");
				uint32_t alive = 0;
				for (const auto& p : particles.particles) alive += p.alive ? 1 : 0;
				ImGui::TextDisabled("%u alive of %u", alive, static_cast<uint32_t>(particles.particles.size()));
				if (!particles.problem.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", particles.problem.c_str());
				}
				// Brightness and colour of fire and magic are in the material: picked up with the rebuild
				if (ImGui::IsItemDeactivatedAfterEdit()) {
					particles.placed = false;
				}
			}

			void DrawCloth(Scene& scene, Entity entity, State&) {
				ClothComponent& cloth = scene.GetSceneGraph().GetRegistry().Get<ClothComponent>(entity);
				ImGui::Checkbox("On", &cloth.enabled);
				int kind = -1;
				const char* kinds[] = { "Curtain", "Flag", "Sheet", "Net (tearable)" };
				if (ImGui::Combo("Preset", &kind, kinds, IM_ARRAYSIZE(kinds)) && kind >= 0) {
					cloth = ClothComponent::Preset(static_cast<ClothComponent::Kind>(kind)); // Its defaults (the rebuild follows)
				}
				if (ImGui::Button("Reset")) {
					cloth.reset = true;
				}
				ImGui::SetItemTooltip("Back to its rest shape, whole again");
				ImGui::SameLine();
				ImGui::TextDisabled("Alt + drag pulls it, Alt + Shift + drag cuts it");

				// Its shape: made anew with the rebuild, once let go of
				static glm::vec2 size;
				static int resolution;
				static Entity editing{};
				if (editing != entity || !ImGui::IsAnyItemActive()) {
					size = cloth.size;
					resolution = cloth.resolution;
					editing = entity;
				}
				ImGui::SeparatorText("Shape");
				ImGui::DragFloat2("Size (m)", &size.x, 0.01f, 0.1f, 20.0f, "%.2f");
				if (ImGui::IsItemDeactivatedAfterEdit()) cloth.size = glm::max(size, glm::vec2(0.1f));
				ImGui::SetItemTooltip("Width and height (down when hanging, along z when flat)");
				ImGui::SliderInt("Resolution", &resolution, 4, 128);
				if (ImGui::IsItemDeactivatedAfterEdit()) cloth.resolution = resolution;
				ImGui::SetItemTooltip("Segments across its width: more makes finer folds and tears, and costs more");
				bool flat = cloth.flat;
				if (ImGui::Checkbox("Lying flat", &flat)) cloth.flat = flat;
				ImGui::SetItemTooltip("In the entity's x-z plane, centred (else hanging down from it in its x-y plane)");
				int pins = static_cast<int>(cloth.pins);
				const char* pinNames[] = { "None (falls)", "Top edge", "Top corners", "Left edge (flag)", "Four corners" };
				if (ImGui::Combo("Pinned", &pins, pinNames, IM_ARRAYSIZE(pinNames))) cloth.pins = static_cast<ClothComponent::Pins>(pins);
				ImGui::SetItemTooltip("Held where the entity puts them: move the entity and they follow");

				ImGui::SeparatorText("Fabric");
				ImGui::SliderFloat("Weight (kg/m2)", &cloth.density, 0.02f, 2.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Silk 0.05, cotton 0.15, canvas 0.4");
				ImGui::SliderFloat("Stretch", &cloth.stretch, 0.0f, 0.01f, "%.5f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Compliance: 0 as stiff as it gets, higher stretches like knit");
				ImGui::SliderFloat("Softness", &cloth.bend, 0.001f, 20.0f, "%.3f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Bending compliance: low is stiff canvas, high is silk");
				ImGui::SliderFloat("Damping", &cloth.damping, 0.0f, 5.0f, "%.2f");
				ImGui::SliderFloat("Friction", &cloth.friction, 0.0f, 1.0f, "%.2f");
				ImGui::SliderFloat("Thickness (m)", &cloth.thickness, 0.001f, 0.1f, "%.3f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Kept from the ground and the shapes it lies on");
				ImGui::Checkbox("Self collision", &cloth.selfCollision);
				ImGui::SetItemTooltip("Folds keep apart instead of passing through each other");
				ImGui::SliderInt("Substeps", &cloth.substeps, 1, 64);
				ImGui::SetItemTooltip("Steps a frame: more is stiffer and steadier, and slower");
				ImGui::SliderFloat("Wind (m/s)", &cloth.windSpeed, 0.0f, 30.0f, "%.1f");
				ImGui::SetItemTooltip("How hard the scene's wind blows on it (its direction: Environment > Wind towards)");
				ImGui::SliderFloat("Air drag", &cloth.drag, 0.0f, 4.0f, "%.2f");
				ImGui::Checkbox("Tearable", &cloth.tearable);
				ImGui::SetItemTooltip("Tears where it is stretched too far: by a pull, a weight, a hard hit");
				if (cloth.tearable) {
					ImGui::SliderFloat("Tears at", &cloth.tearStrain, 1.05f, 4.0f, "%.2f x");
					ImGui::SetItemTooltip("An edge stretched to this many times its length breaks: lower tears sooner");
				}

				ImGui::SeparatorText("Look");
				ImageCombo("Texture", cloth.texture);
				ImGui::SetItemTooltip("The albedo; normal, roughness, metallic and occlusion maps beside it, named alike, are used too.\n(none): plain, its colour");
				ImGui::ColorEdit3(cloth.texture.empty() ? "Colour" : "Tint", &cloth.color.x);
				ImGui::SliderFloat("Roughness", &cloth.roughness, 0.0f, 1.0f, "%.2f");
				if (!cloth.texture.empty()) {
					ImGui::DragFloat2("Tiling", &cloth.tiling.x, 0.05f, 0.05f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("The image repeated across and down");
					ImGui::SliderFloat("Alpha cutoff", &cloth.alphaCutoff, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("> 0: the image's transparent parts are holes (lace, mesh)");
				}
				if (cloth.simulation) {
					const auto& stats = cloth.simulation->GetStats();
					ImGui::TextDisabled("Simulation %.2f ms a frame", stats.milliseconds);
					ImGui::TextDisabled("%u particles, %u triangles, %u constraints", stats.particles, stats.triangles, stats.constraints);
					if (stats.torn > 0 || stats.cut > 0) {
						ImGui::TextDisabled("Torn %u times, %u triangles cut", stats.torn, stats.cut);
					}
				}
				if (!cloth.problem.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", cloth.problem.c_str());
				}
			}

			void DrawPathFollower(Scene& scene, Entity entity, State&) {
				using Fox::Scene::PathFollowerComponent;
				PathFollowerComponent& path = scene.GetSceneGraph().GetRegistry().Get<PathFollowerComponent>(entity);
				ImGui::Checkbox("On", &path.enabled);
				ImGui::SetItemTooltip("While the game plays the entity moves along the path (a spline through the points, world space).\n"
					"When play stops it is back where it was. Make it a flock's leader and the flock follows the path");
				const glm::vec3 here(scene.GetSceneGraph().GetWorldMatrix(entity)[3]);
				ImGui::SeparatorText("Points");
				int remove = -1;
				for (int i = 0; i < static_cast<int>(path.points.size()); i++) {
					ImGui::PushID(i);
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 60.0f);
					ImGui::DragFloat3("##p", &path.points[i].x, 0.1f, 0.0f, 0.0f, "%.1f");
					ImGui::SameLine();
					if (ImGui::SmallButton("Here")) path.points[i] = here;
					ImGui::SetItemTooltip("This point to where the entity is now");
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) remove = i;
					ImGui::PopID();
				}
				if (remove >= 0) path.points.erase(path.points.begin() + remove);
				if (ImGui::Button("Add point here")) path.points.push_back(here);
				ImGui::SetItemTooltip("A point where the entity is now (move it with the gizmo, add, move, add...)");
				ImGui::SameLine();
				static float loopRadius = 12.0f;
				static int loopPoints = 6;
				if (ImGui::Button("Make a loop")) {
					path.points.clear();
					for (int i = 0; i < loopPoints; i++) {
						const float angle = glm::two_pi<float>() * i / loopPoints;
						path.points.push_back(here + glm::vec3(std::cos(angle) * loopRadius, 0.0f, std::sin(angle) * loopRadius));
					}
					path.closed = true;
				}
				ImGui::SetItemTooltip("Points evenly round a circle about the entity (closed path)");
				ImGui::SetNextItemWidth(120.0f);
				ImGui::DragFloat("Loop radius (m)", &loopRadius, 0.25f, 1.0f, 500.0f, "%.1f");
				ImGui::SetNextItemWidth(120.0f);
				ImGui::SliderInt("Loop points", &loopPoints, 3, 24);
				ImGui::Checkbox("Closed", &path.closed);
				ImGui::SetItemTooltip("From the last point back to the first: a loop");
				if (!path.closed) {
					int end = static_cast<int>(path.end);
					if (ImGui::Combo("At the end", &end, "Loop (jump to the start)\0Turn back (ping-pong)\0Stop\0")) path.end = static_cast<PathFollowerComponent::End>(end);
				}
				ImGui::SeparatorText("Motion");
				ImGui::DragFloat("Speed (m/s)", &path.speed, 0.1f, 0.0f, 200.0f, "%.1f");
				ImGui::DragFloat("Start offset (m)", &path.startOffset, 0.1f, 0.0f, 100000.0f, "%.1f");
				ImGui::Checkbox("Face the way it goes", &path.faceDirection);
				if (path.faceDirection) {
					int forward = static_cast<int>(path.forward);
					if (ImGui::Combo("Its front", &forward, "+Z\0-Z\0+X\0-X\0")) path.forward = static_cast<PathFollowerComponent::Forward>(forward);
					ImGui::SliderFloat("Bank into turns", &path.bank, 0.0f, 1.0f, "%.2f");
				}
				ImGui::Checkbox("Follow the ground", &path.followGround);
				ImGui::SetItemTooltip("Kept a height above the ground (the points' heights are ignored): walkers, vehicles");
				if (path.followGround) ImGui::DragFloat("Height (m)", &path.height, 0.05f, -10.0f, 100.0f, "%.2f");
				if (path.lengths.size() > 1) ImGui::TextDisabled("%.1f m long, %.1f s around", path.lengths.back(), path.speed > 0.0f ? path.lengths.back() / path.speed : 0.0f);
			}

			void DrawTerrainPath(Scene& scene, Entity entity, State&) {
				Fox::Scene::TerrainPathComponent& path = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::TerrainPathComponent>(entity);
				ImGui::TextDisabled("%zu points, %.0f m: draw, generate and apply it in Window > Paths", path.points.size(),
					Fox::Scene::TerrainPaths::Length(path.points, path.closed));
				Fox::Editor::PathEditor::DrawSettings(scene, path);
			}

			void DrawFlock(Scene& scene, Entity entity, State&) {
				using Fox::Scene::FlockComponent;
				FlockComponent& flock = scene.GetSceneGraph().GetRegistry().Get<FlockComponent>(entity);
				bool rebuild = ImGui::Checkbox("On", &flock.enabled);
				static std::vector<std::string> models;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 2.0) {
					models = Fox::Editor::SceneEditor::ListModels("Models");
					listed = ImGui::GetTime();
				}
				if (ImGui::BeginCombo("Member", flock.model.empty() ? "Bird (generated)" : flock.model.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("Bird (generated)", flock.model.empty())) { flock.model.clear(); rebuild = true; }
					for (const std::string& file : models) {
						if (ImGui::Selectable(file.c_str(), file == flock.model)) { flock.model = file; rebuild = true; }
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("What each member is: a generated bird or any model (its front +Z, up +Y)");
				if (flock.model.empty()) {
					rebuild |= ImGui::ColorEdit3("Bird colour", &flock.birdColor.x);
					ImGui::SliderFloat("Wingbeats", &flock.flap, 0.0f, 2.0f, "%.2f");
				}
				rebuild |= ImGui::SliderInt("Members", &flock.count, 0, 2000);
				int seed = static_cast<int>(flock.seed);
				if (ImGui::InputInt("Seed", &seed)) { flock.seed = static_cast<uint32_t>(std::max(seed, 0)); rebuild = true; }
				int mode = static_cast<int>(flock.mode);
				if (ImGui::Combo("Moves", &mode, "In the air (birds, fish)\0On the ground (a herd)\0")) { flock.mode = static_cast<FlockComponent::Mode>(mode); rebuild = true; }
				rebuild |= ImGui::DragFloatRange2("Scale", &flock.minScale, &flock.maxScale, 0.01f, 0.01f, 50.0f, "%.2f");

				ImGui::SeparatorText("Leader");
				char leader[128];
				std::snprintf(leader, sizeof(leader), "%s", flock.leader.c_str());
				if (ImGui::InputTextWithHint("Leader entity", "this entity", leader, sizeof(leader))) flock.leader = leader;
				ImGui::SetItemTooltip("The entity the flock follows, by name; empty: this one. Move it any way: a path follower,\n"
					"a script, physics, an agent, the gizmo");
				rebuild |= ImGui::Checkbox("Draw the leader as one of the flock", &flock.drawLeader);
				if (flock.drawLeader) ImGui::SliderFloat("Leader size", &flock.leaderScale, 0.2f, 5.0f, "%.2f");
				ImGui::DragFloat("Follow", &flock.follow, 0.01f, 0.0f, 10.0f, "%.2f");
				ImGui::SetItemTooltip("How strongly they keep after the leader (at its speed, towards the place behind it)");
				ImGui::DragFloat("Distance behind (m)", &flock.followDistance, 0.1f, 0.0f, 200.0f, "%.1f");
				ImGui::DragFloat("Spread (m)", &flock.spread, 0.1f, 0.5f, 500.0f, "%.1f");
				ImGui::SetItemTooltip("How far round the gathering place they roam before being pulled back hard");

				ImGui::SeparatorText("Flocking");
				ImGui::DragFloat("Separation", &flock.separation, 0.01f, 0.0f, 10.0f, "%.2f");
				ImGui::DragFloat("Alignment", &flock.alignment, 0.01f, 0.0f, 10.0f, "%.2f");
				ImGui::DragFloat("Cohesion", &flock.cohesion, 0.01f, 0.0f, 10.0f, "%.2f");
				ImGui::DragFloat("Sees (m)", &flock.neighbourRadius, 0.05f, 0.1f, 100.0f, "%.2f");
				ImGui::SetItemTooltip("Neighbour radius: the members each one steers by");
				ImGui::DragFloat("Personal space (m)", &flock.separationRadius, 0.05f, 0.01f, 50.0f, "%.2f");
				ImGui::DragFloatRange2("Speed (m/s)", &flock.minSpeed, &flock.maxSpeed, 0.1f, 0.0f, 200.0f, "%.1f");
				ImGui::DragFloat("Agility (m/s2)", &flock.maxAcceleration, 0.1f, 0.1f, 500.0f, "%.1f");
				if (flock.mode == FlockComponent::Mode::Air) {
					ImGui::DragFloat("Above the ground (m)", &flock.minHeight, 0.05f, 0.0f, 500.0f, "%.2f");
					ImGui::SliderFloat("Bank into turns", &flock.bank, 0.0f, 2.0f, "%.2f");
				}
				ImGui::Checkbox("Move in the editor", &flock.previewInEditor);
				ImGui::SetItemTooltip("Simulated in edit mode too (round a still leader); off: only while the game plays");
				if (ImGui::Button("Gather again")) rebuild = true;
				ImGui::SetItemTooltip("Back round the leader, as when the scene loads");
				ImGui::TextDisabled("%u members", flock.copies);
				if (!flock.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", flock.problem.c_str());
				if (rebuild) {
					flock.placed = false;
					scene.MarkStructureChanged();
				}
			}

			void DrawClutter(Scene& scene, Entity entity, State&) {
				ClutterComponent& clutter = scene.GetSceneGraph().GetRegistry().Get<ClutterComponent>(entity);
				bool changed = ImGui::Checkbox("On", &clutter.enabled);

				static std::vector<std::string> models;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 2.0) {
					models = Fox::Editor::SceneEditor::ListModels("Models");
					listed = ImGui::GetTime();
				}
				if (ImGui::BeginCombo("Mesh", clutter.model.empty() ? "Grass (generated)" : clutter.model.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("Grass (generated)", clutter.model.empty())) {
						clutter.model.clear();
						changed = true;
					}
					for (const std::string& file : models) {
						if (ImGui::Selectable(file.c_str(), file == clutter.model)) {
							clutter.model = file;
							changed = true;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("What is scattered: a generated tuft of grass or any model (flowers, stones, bushes, cards)");
				if (clutter.model.empty()) {
					changed |= ImGui::ColorEdit3("Grass colour", &clutter.grassColor.x);
					changed |= ImGui::SliderFloat("Grass height (m)", &clutter.grassHeight, 0.05f, 2.0f, "%.2f");
					changed |= ImGui::SliderInt("Blades per tuft", &clutter.blades, 1, 64);
				}

				ImGui::SeparatorText("Scatter");
				changed |= ImGui::DragFloat2("Area (m)", &clutter.size.x, 0.25f, 0.1f, 2000.0f, "%.1f");
				changed |= ImGui::SliderFloat("Density (per m2)", &clutter.density, 0.01f, 200.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				int seed = static_cast<int>(clutter.seed);
				if (ImGui::InputInt("Seed", &seed)) {
					clutter.seed = static_cast<uint32_t>(std::max(seed, 0));
					changed = true;
				}
				changed |= ImGui::DragFloatRange2("Scale", &clutter.minScale, &clutter.maxScale, 0.01f, 0.01f, 20.0f, "%.2f");
				changed |= ImGui::Checkbox("Random turn", &clutter.randomTurn);
				changed |= ImGui::SliderFloat("Align to ground", &clutter.alignToGround, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("0: every copy upright; 1: tilted with the ground's slope");
				changed |= ImGui::SliderFloat("Max slope", &clutter.maxSlope, 0.0f, 90.0f, "%.0f deg");
				changed |= ImGui::SliderFloat("Sink (m)", &clutter.sink, 0.0f, 0.5f, "%.2f");
				changed |= ImGui::SliderFloat("Edge fade", &clutter.edgeFade, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("How far in from the area's edges the copies thin out: 0 a hard border, 1 thinning from the middle");
				{
					const auto& layers = scene.GetTerrain().settings.layers;
					auto layerName = [&layers](int index) {
						return index < 0 ? std::string("Anywhere") : index < static_cast<int>(layers.size()) && !layers[index].name.empty()
							? layers[index].name : "Layer " + std::to_string(index + 1);
					};
					if (ImGui::BeginCombo("On terrain layer", layerName(clutter.terrainLayer).c_str())) {
						for (int index = -1; index < static_cast<int>(layers.size()); index++) {
							if (ImGui::Selectable(layerName(index).c_str(), index == clutter.terrainLayer)) {
								clutter.terrainLayer = index;
								changed = true;
							}
						}
						ImGui::EndCombo();
					}
					ImGui::SetItemTooltip("Only where this layer is painted on the terrain (Terrain window), thinning out where it fades");
				}

				ImGui::SeparatorText("Motion");
				ImGui::Checkbox("Face the camera", &clutter.faceCamera);
				ImGui::SetItemTooltip("Billboards: every copy turns about its up axis so its +Z faces the camera, every frame. For flat cards;\n"
					"in a path tracer shadows and reflections see them turned towards the camera too");
				ImGui::SliderFloat("Sway", &clutter.sway, 0.0f, 3.0f, "%.2f");
				ImGui::SetItemTooltip("In the wind (Environment window > Wind towards). Copies within 80 m sway");

				if (clutter.copies > 0) {
					ImGui::TextDisabled("%u copies, %llu triangles each (%.1f M in all)", clutter.copies,
						static_cast<unsigned long long>(clutter.triangles), clutter.copies * static_cast<double>(clutter.triangles) / 1e6);
				}
				if (!clutter.problem.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", clutter.problem.c_str());
				}
				if (ImGui::Button("Scatter again")) {
					changed = true;
				}
				ImGui::SetItemTooltip("After sculpting the terrain: the copies onto the ground as it is now");
				if (changed) {
					clutter.placed = false; // Scattered with the rebuild (once a slider is let go)
					scene.MarkStructureChanged();
				}
			}

			void DrawSound(Scene& scene, Entity entity, State&) {
				SoundComponent& sound = scene.GetSceneGraph().GetRegistry().Get<SoundComponent>(entity);
				if (!scene.GetAudio()) {
					ImGui::TextDisabled("No audio device: sound is off");
				}
				ImGui::Checkbox("On", &sound.enabled);
				static std::vector<std::string> files;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 2.0) {
					files = scene.ListSounds();
					listed = ImGui::GetTime();
				}
				if (ImGui::BeginCombo("File", sound.file.empty() ? "(choose a sound)" : sound.file.c_str())) {
					for (const std::string& file : files) {
						if (ImGui::Selectable(file.c_str(), file == sound.file)) {
							scene.StopEntitySound(entity);
							sound.file = file;
						}
					}
					if (files.empty()) {
						ImGui::TextDisabled("No .mp3, .wav or .flac files in Sounds/");
					}
					ImGui::EndCombo();
				}
				const bool playing = scene.IsEntitySoundPlaying(entity);
				if (ImGui::Button(playing ? "Stop" : "Preview")) {
					if (playing) scene.StopEntitySound(entity);
					else scene.PlayEntitySound(entity);
				}
				ImGui::SetItemTooltip("Plays it now, also in edit mode (as the game will)");

				ImGui::Checkbox("Background music", &sound.music);
				ImGui::SetItemTooltip("One track at a time, the same everywhere; a new one crossfades");
				ImGui::SameLine();
				ImGui::Checkbox("Loop", &sound.loop);
				ImGui::Checkbox("Play when the game starts", &sound.playOnStart);
				ImGui::SetItemTooltip("Off: a script plays it (Entity.Sound.Play())");
				if (ImGui::SliderFloat("Volume", &sound.volume, 0.0f, 2.0f, "%.2f") && sound.voice) {
					scene.GetAudio()->SetVolume(sound.voice, sound.volume);
				}
				if (!sound.music) {
					if (ImGui::SliderFloat("Pitch", &sound.pitch, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic) && sound.voice) {
						scene.GetAudio()->SetPitch(sound.voice, sound.pitch);
					}
					ImGui::Checkbox("In the world (3D)", &sound.spatial);
					ImGui::SetItemTooltip("Heard from where the entity is, quieter with distance from the camera");
					if (sound.spatial) {
						ImGui::DragFloat("Full volume within (m)", &sound.minDistance, 0.1f, 0.1f, 1000.0f, "%.1f");
						ImGui::DragFloat("Fades out to (m)", &sound.maxDistance, 0.5f, sound.minDistance, 10000.0f, "%.0f");
					}
				}
			}

			void DrawCamera(Scene& scene, Entity entity, State&) {
				CameraComponent& camera = scene.GetSceneGraph().GetRegistry().Get<CameraComponent>(entity);
				ImGui::Checkbox("On", &camera.enabled);
				ImGui::SliderFloat("Field of view", &camera.fov, 10.0f, 120.0f, "%.0f deg");
				ImGui::DragInt("Priority", &camera.priority, 0.1f, -100, 100);
				ImGui::SetItemTooltip("Of several cameras, the game looks through the enabled one with the highest priority");
				const bool used = scene.FindGameCamera() == entity;
				ImGui::TextDisabled(used ? "Play (F5) looks through it (F8: free camera)" : "Another camera has a higher priority");
			}

			// .foxanim files under Animations/ and Models/ (looked for again every few seconds)
			const std::vector<std::string>& AnimationFiles() {
				static std::vector<std::string> files;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 3.0) {
					listed = ImGui::GetTime();
					files.clear();
					for (const char* folder : { "Animations", "Models" }) {
						for (const std::string& file : Fox::Core::Project::ListFiles(folder, true)) { // The project's and the engine's
							if (std::filesystem::path(file).extension() == ".foxanim") {
								files.push_back(file);
							}
						}
					}
					std::sort(files.begin(), files.end());
				}
				return files;
			}

			// The Animator's state machine: states (a clip, or clips blended by a parameter), transitions, parameters
			void DrawAnimatorStateMachine(Scene& scene, Entity entity, Fox::Scene::AnimatorComponent& a, const Scene::AnimatorState& state) {
				using Op = Fox::Scene::AnimatorCondition::Op;
				auto& m = a.stateMachine;
				auto text = [](const char* label, std::string& value) {
					char buffer[128];
					std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
					if (ImGui::InputText(label, buffer, sizeof(buffer))) { value = buffer; return true; }
					return false;
				};
				auto clipCombo = [&](const char* label, std::string& value) {
					if (ImGui::BeginCombo(label, value.empty() ? "(none)" : value.c_str(), ImGuiComboFlags_HeightLarge)) {
						for (const auto& clip : a.loaded) {
							if (clip && ImGui::Selectable(clip->name.c_str(), clip->name == value)) value = clip->name;
						}
						ImGui::EndCombo();
					}
				};
				auto stateCombo = [&](const char* label, std::string& value, bool any) {
					const char* shown = value.empty() || value == "*" ? (any ? "(any state)" : "(none)") : value.c_str();
					if (ImGui::BeginCombo(label, shown)) {
						if (any && ImGui::Selectable("(any state)", value.empty() || value == "*")) value.clear();
						for (const auto& s : m.states) {
							if (ImGui::Selectable(s.name.c_str(), s.name == value)) value = s.name;
						}
						ImGui::EndCombo();
					}
				};
				auto parameterCombo = [&](const char* label, std::string& value) {
					if (ImGui::BeginCombo(label, value.empty() ? "(none)" : value.c_str())) {
						if (!m.speedParameter.empty() && ImGui::Selectable(m.speedParameter.c_str(), value == m.speedParameter)) value = m.speedParameter;
						for (const auto& p : m.parameters) {
							if (p.name != m.speedParameter && ImGui::Selectable(p.name.c_str(), p.name == value)) value = p.name;
						}
						ImGui::EndCombo();
					}
				};

				ImGui::SeparatorText("State machine");
				if (ImGui::Checkbox("Use the state machine", &m.enabled)) a.started = false;
				ImGui::SetItemTooltip("Its states choose what plays (instead of the start clip): a clip, or clips blended by a parameter,\n"
					"and its transitions cross fade between them when parameters say so. Scripts: Animator.SetFloat / SetBool /\n"
					"SetTrigger / PlayState / State.");
				if (!m.enabled) {
					return;
				}
				if (!state.state.empty()) {
					ImGui::TextColored(ImVec4(0.5f, 0.9f, 0.6f, 1.0f), "Now: %s", state.state.c_str());
					for (const auto& p : m.parameters) {
						ImGui::SameLine();
						ImGui::TextDisabled("  %s %.2f", p.name.c_str(), scene.GetAnimatorParameter(entity, p.name));
					}
					if (!m.speedParameter.empty()) {
						ImGui::SameLine();
						ImGui::TextDisabled("  %s %.2f", m.speedParameter.c_str(), scene.GetAnimatorParameter(entity, m.speedParameter));
					}
				}
				stateCombo("Entry state", m.entry, false);
				text("Speed parameter", m.speedParameter);
				ImGui::SetItemTooltip("Set every frame (while playing) to how fast the entity moves over the ground, m/s: blend idle, walk\n"
					"and run by it. Empty: none.");
				ImGui::DragFloat("Speed smoothing (s)", &m.speedSmoothing, 0.01f, 0.0f, 2.0f, "%.2f");

				if (ImGui::TreeNodeEx("Parameters", ImGuiTreeNodeFlags_DefaultOpen)) {
					int remove = -1;
					for (size_t i = 0; i < m.parameters.size(); i++) {
						ImGui::PushID(static_cast<int>(i));
						ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.45f);
						text("##name", m.parameters[i].name);
						ImGui::SameLine();
						ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
						ImGui::DragFloat("##value", &m.parameters[i].value, 0.01f);
						ImGui::SetItemTooltip("Its value at the start (booleans and triggers: 0 or 1)");
						ImGui::SameLine();
						if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
						ImGui::PopID();
					}
					if (remove >= 0) m.parameters.erase(m.parameters.begin() + remove);
					if (ImGui::SmallButton("+ Parameter")) m.parameters.push_back({ "Parameter" + std::to_string(m.parameters.size() + 1), 0.0f });
					ImGui::TreePop();
				}

				if (ImGui::TreeNodeEx("States", ImGuiTreeNodeFlags_DefaultOpen)) {
					int remove = -1;
					for (size_t i = 0; i < m.states.size(); i++) {
						auto& s = m.states[i];
						ImGui::PushID(static_cast<int>(i));
						const bool now = s.name == state.state;
						const bool open = ImGui::TreeNodeEx("##state", ImGuiTreeNodeFlags_AllowOverlap, "%s%s", s.name.c_str(), now ? "  (now)" : "");
						ImGui::SameLine();
						if (ImGui::SmallButton("Play")) scene.PlayAnimatorState(entity, s.name);
						ImGui::SameLine();
						if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
						if (open) {
							text("Name", s.name);
							int clipRemove = -1;
							for (size_t c = 0; c < s.clips.size(); c++) {
								ImGui::PushID(static_cast<int>(c));
								ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
								clipCombo("##clip", s.clips[c].clip);
								if (s.clips.size() > 1) {
									ImGui::SameLine();
									ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
									ImGui::DragFloat("##threshold", &s.clips[c].threshold, 0.05f, -100.0f, 100.0f, "at %.2f");
									ImGui::SetItemTooltip("The parameter's value where this clip plays alone");
								}
								ImGui::SameLine();
								if (ImGui::SmallButton("x")) clipRemove = static_cast<int>(c);
								ImGui::PopID();
							}
							if (clipRemove >= 0) s.clips.erase(s.clips.begin() + clipRemove);
							if (ImGui::SmallButton("+ Clip")) s.clips.push_back({ a.loaded.empty() || !a.loaded[0] ? std::string() : a.loaded[0]->name,
								s.clips.empty() ? 0.0f : s.clips.back().threshold + 1.0f });
							ImGui::SetItemTooltip("Several clips blend by the parameter, in step");
							if (s.clips.size() > 1) {
								parameterCombo("Blend by", s.parameter);
								ImGui::Checkbox("Faster past the last clip", &s.matchSpeed);
								ImGui::SetItemTooltip("Above the last clip's threshold the clips play faster in proportion (a run keeps up with the speed)");
							}
							ImGui::DragFloat("Speed##state", &s.speed, 0.01f, 0.0f, 4.0f, "%.2fx");
							ImGui::SameLine();
							ImGui::Checkbox("Loop", &s.loop);
							ImGui::TreePop();
						}
						ImGui::PopID();
					}
					if (remove >= 0) m.states.erase(m.states.begin() + remove);
					if (ImGui::SmallButton("+ State")) {
						Fox::Scene::AnimatorState s;
						s.name = "State" + std::to_string(m.states.size() + 1);
						if (!a.loaded.empty() && a.loaded[0]) s.clips.push_back({ a.loaded[0]->name, 0.0f });
						m.states.push_back(std::move(s));
					}
					ImGui::TreePop();
				}

				if (ImGui::TreeNodeEx("Transitions", ImGuiTreeNodeFlags_DefaultOpen)) {
					int remove = -1;
					for (size_t i = 0; i < m.transitions.size(); i++) {
						auto& t = m.transitions[i];
						ImGui::PushID(static_cast<int>(i));
						const std::string from = t.from.empty() || t.from == "*" ? "Any" : t.from;
						const bool open = ImGui::TreeNodeEx("##transition", ImGuiTreeNodeFlags_AllowOverlap, "%s -> %s", from.c_str(), t.to.c_str());
						ImGui::SameLine();
						if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
						if (open) {
							stateCombo("From", t.from, true);
							stateCombo("To", t.to, false);
							int conditionRemove = -1;
							for (size_t c = 0; c < t.conditions.size(); c++) {
								auto& condition = t.conditions[c];
								ImGui::PushID(static_cast<int>(c));
								ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.4f);
								parameterCombo("##parameter", condition.parameter);
								ImGui::SameLine();
								int op = static_cast<int>(condition.op);
								const char* ops[] = { ">", "<", "is true", "is false", "trigger" };
								ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
								if (ImGui::Combo("##op", &op, ops, IM_ARRAYSIZE(ops))) condition.op = static_cast<Op>(op);
								if (condition.op == Op::Greater || condition.op == Op::Less) {
									ImGui::SameLine();
									ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
									ImGui::DragFloat("##value", &condition.value, 0.01f);
								}
								ImGui::SameLine();
								if (ImGui::SmallButton("x")) conditionRemove = static_cast<int>(c);
								ImGui::PopID();
							}
							if (conditionRemove >= 0) t.conditions.erase(t.conditions.begin() + conditionRemove);
							if (ImGui::SmallButton("+ Condition")) {
								Fox::Scene::AnimatorCondition condition;
								condition.parameter = m.parameters.empty() ? m.speedParameter : m.parameters[0].name;
								t.conditions.push_back(condition);
							}
							ImGui::DragFloat("Fade (s)##transition", &t.fade, 0.01f, 0.0f, 3.0f, "%.2f");
							bool exit = t.exitTime >= 0.0f;
							if (ImGui::Checkbox("Exit time", &exit)) t.exitTime = exit ? 1.0f : -1.0f;
							ImGui::SetItemTooltip("Only once the state has played this many of its cycles (1: through once): a jump that ends by itself");
							if (exit) {
								ImGui::SameLine();
								ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
								ImGui::DragFloat("##exit", &t.exitTime, 0.01f, 0.0f, 10.0f, "%.2f cycles");
							}
							ImGui::TreePop();
						}
						ImGui::PopID();
					}
					if (remove >= 0) m.transitions.erase(m.transitions.begin() + remove);
					if (ImGui::SmallButton("+ Transition")) {
						Fox::Scene::AnimatorTransition t;
						if (m.states.size() > 1) { t.from = m.states[0].name; t.to = m.states[1].name; }
						m.transitions.push_back(std::move(t));
					}
					ImGui::TreePop();
				}
			}

			void DrawAnimator(Scene& scene, Entity entity, State&) {
				Fox::Scene::AnimatorComponent& a = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::AnimatorComponent>(entity);
				Scene::AnimatorState state;
				scene.GetAnimatorState(entity, state);
				ImGui::Checkbox("On", &a.enabled);
				ImGui::SameLine();
				if (state.rigged) ImGui::TextDisabled("Rig: %zu joints", state.joints);
				else ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Not rigged: give it a Mesh with a skinned .glb");

				// The clips: each playable here, or taken off
				ImGui::SeparatorText("Clips");
				int remove = -1;
				for (size_t i = 0; i < a.clips.size(); i++) {
					ImGui::PushID(static_cast<int>(i));
					const bool loaded = i < a.loaded.size() && a.loaded[i];
					const bool current = loaded && a.loaded[i]->name == state.clip;
					if (ImGui::SmallButton(current && state.playing && !state.paused ? "||" : ">")) {
						if (current && state.playing) scene.PauseAnimation(entity, !state.paused);
						else if (loaded) scene.PlayAnimation(entity, a.loaded[i]->name);
					}
					ImGui::SetItemTooltip("Play it (with the Animator's fade); playing: pause");
					ImGui::SameLine();
					if (loaded) {
						ImGui::Text("%s%s", a.loaded[i]->name.c_str(), current ? "  (playing)" : "");
						ImGui::SameLine();
						ImGui::TextDisabled("%.2f s, %zu tracks%s", a.loaded[i]->duration, a.loaded[i]->tracks.size(), a.loaded[i]->loop ? ", loops" : "");
					}
					else {
						ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s (did not load)", a.clips[i].c_str());
					}
					ImGui::SetItemTooltip("%s", a.clips[i].c_str());
					ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() + ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x);
					if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
					ImGui::PopID();
				}
				if (remove >= 0) {
					a.clips.erase(a.clips.begin() + remove);
				}
				if (ImGui::BeginCombo("##addClip", "Add clip...", ImGuiComboFlags_HeightLarge)) {
					const auto& files = AnimationFiles();
					if (files.empty()) ImGui::TextDisabled("No .foxanim files in Animations/ or Models/");
					for (const std::string& file : files) {
						const bool has = std::find(a.clips.begin(), a.clips.end(), file) != a.clips.end();
						if (ImGui::Selectable(file.c_str(), has, has ? ImGuiSelectableFlags_Disabled : 0)) a.clips.push_back(file);
					}
					ImGui::EndCombo();
				}

				// What plays by itself
				ImGui::SeparatorText("Playback");
				const char* start = a.startClip.empty() ? "(the first clip)" : a.startClip.c_str();
				if (ImGui::BeginCombo("Start clip", start)) {
					if (ImGui::Selectable("(the first clip)", a.startClip.empty())) { a.startClip.clear(); a.started = false; }
					for (const auto& clip : a.loaded) {
						if (clip && ImGui::Selectable(clip->name.c_str(), clip->name == a.startClip)) { a.startClip = clip->name; a.started = false; }
					}
					ImGui::EndCombo();
				}
				if (ImGui::Checkbox("Play on start", &a.playOnStart)) a.started = false;
				ImGui::SetItemTooltip("The start clip plays when the game starts; off: the rest pose until a script plays a clip");
				ImGui::SameLine();
				if (ImGui::Checkbox("Preview in editor", &a.previewInEditor)) a.started = false;
				ImGui::DragFloat("Speed", &a.speed, 0.01f, -4.0f, 4.0f, "%.2fx");
				ImGui::DragFloat("Fade (s)", &a.fade, 0.01f, 0.0f, 3.0f, "%.2f");
				ImGui::SetItemTooltip("Cross fade when a clip changes (scripts may give their own)");
				DrawAnimatorStateMachine(scene, entity, a, state);

				// Now: the clip playing, scrubbed by hand
				if (!state.clip.empty()) {
					float time = state.time;
					ImGui::SetNextItemWidth(-ImGui::GetFrameHeight() * 3.0f);
					if (ImGui::SliderFloat("##time", &time, 0.0f, std::max(state.duration, 0.001f), "%.2f s")) {
						scene.PauseAnimation(entity, true);
						scene.SeekAnimation(entity, time);
					}
					ImGui::SameLine();
					if (ImGui::Button(state.paused ? "Resume" : "Pause")) scene.PauseAnimation(entity, !state.paused);
					ImGui::SameLine();
					if (ImGui::Button("Rest")) scene.StopAnimation(entity, a.fade);
					ImGui::SetItemTooltip("Back to the rest pose");
				}
				if (!a.problem.empty()) {
					ImGui::PushTextWrapPos(0.0f);
					ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", a.problem.c_str());
					ImGui::PopTextWrapPos();
				}
				if (state.rigged && ImGui::TreeNode("Joints")) {
					for (const std::string& joint : scene.GetJointNames(entity)) ImGui::BulletText("%s", joint.c_str());
					ImGui::TreePop();
				}
			}


			// --- IK ---

			bool EditString(const char* label, std::string& value) {
				char buffer[256];
				std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
				if (ImGui::InputText(label, buffer, sizeof(buffer))) {
					value = buffer;
					return true;
				}
				return false;
			}

			// A joint picked from the rig (or typed, when it is not rigged)
			bool JointCombo(const char* label, std::string& value, const std::vector<std::string>& joints) {
				if (joints.empty()) {
					return EditString(label, value);
				}
				bool changed = false;
				const bool known = value.empty() || std::find(joints.begin(), joints.end(), value) != joints.end();
				if (!known) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
				const bool open = ImGui::BeginCombo(label, value.empty() ? "(none)" : value.c_str(), ImGuiComboFlags_HeightLarge);
				if (!known) ImGui::PopStyleColor();
				if (open) {
					if (ImGui::Selectable("(none)", value.empty())) { value.clear(); changed = true; }
					for (const std::string& joint : joints) {
						if (ImGui::Selectable(joint.c_str(), joint == value)) { value = joint; changed = true; }
					}
					ImGui::EndCombo();
				}
				if (!known) ImGui::SetItemTooltip("The rig has no joint \"%s\"", value.c_str());
				return changed;
			}

			void LimbEditor(const char* label, Fox::Scene::IKLimb& limb, const std::vector<std::string>& joints) {
				ImGui::PushID(label);
				ImGui::TextDisabled("%s", label);
				JointCombo("Upper", limb.upper, joints);
				JointCombo("Middle", limb.middle, joints);
				JointCombo("End", limb.end, joints);
				ImGui::PopID();
			}

			// A chain: joints root first, each with a share of the turn when shares is given
			void ChainEditor(std::vector<std::string>& chain, std::vector<float>* shares, const std::vector<std::string>& joints) {
				int remove = -1;
				for (size_t i = 0; i < chain.size(); i++) {
					ImGui::PushID(static_cast<int>(i));
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * (shares ? 0.55f : 0.85f));
					JointCombo("##joint", chain[i], joints);
					if (shares) {
						if (shares->size() < chain.size()) shares->resize(chain.size(), 0.5f);
						ImGui::SameLine();
						ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() - ImGui::GetStyle().ItemSpacing.x);
						ImGui::DragFloat("##share", &(*shares)[i], 0.01f, 0.0f, 1.0f, "%.2f");
						ImGui::SetItemTooltip("Its share of the turn (the last joint finishes it)");
					}
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) remove = static_cast<int>(i);
					ImGui::PopID();
				}
				if (remove >= 0) {
					chain.erase(chain.begin() + remove);
					if (shares && static_cast<size_t>(remove) < shares->size()) shares->erase(shares->begin() + remove);
				}
				if (ImGui::SmallButton("+ joint")) {
					chain.push_back(std::string());
					if (shares) shares->resize(chain.size(), 0.5f);
				}
			}

			void TargetEditor(Scene& scene, Fox::Scene::IKTarget& target) {
				ImGui::PushID(&target);
				if (target.boundSet) {
					ImGui::TextDisabled("Set by a script");
					ImGui::SameLine();
					if (ImGui::SmallButton("Forget")) target.boundSet = false;
				}
				if (EditString("Target entity", target.entity)) target.found = Entity{};
				ImGui::SetItemTooltip("An entity's name; empty: the point below is in the world");
				std::vector<std::string> targetJoints;
				Entity other;
				for (Entity e : scene.GetSceneGraph().DepthFirst()) {
					if (!target.entity.empty() && scene.GetSceneGraph().GetName(e) == target.entity) { other = e; break; }
				}
				if (other) targetJoints = scene.GetJointNames(other);
				JointCombo("Target joint", target.joint, targetJoints);
				ImGui::SetItemTooltip("A joint of the target entity (of this one, with no entity)");
				ImGui::DragFloat3(target.entity.empty() && target.joint.empty() ? "Point (world)" : "Offset", &target.point.x, 0.01f);
				if (!target.entity.empty() && !other) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "No entity \"%s\"", target.entity.c_str());
				ImGui::PopID();
			}

			// Joint names by the usual conventions (Blender's .L/.R, Mixamo, Unreal's _l/_r)
			std::string FindJointLike(const std::vector<std::string>& joints, std::initializer_list<const char*> words, int side) {
				auto lower = [](std::string text) {
					std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					return text;
				};
				for (const char* word : words) {
					for (const std::string& joint : joints) {
						const std::string name = lower(joint);
						if (name.find(word) == std::string::npos) continue;
						if (side == 0) {
							if (name.find("left") == std::string::npos && name.find("right") == std::string::npos
								&& name.find(".l") == std::string::npos && name.find(".r") == std::string::npos) return joint;
							continue;
						}
						const bool left = name.find("left") != std::string::npos || name.ends_with(".l") || name.ends_with("_l") || name.starts_with("l_");
						const bool right = name.find("right") != std::string::npos || name.ends_with(".r") || name.ends_with("_r") || name.starts_with("r_");
						if ((side < 0 && left) || (side > 0 && right)) return joint;
					}
				}
				return std::string();
			}

			void DetectIKJoints(Fox::Scene::IKComponent& ik, const std::vector<std::string>& joints) {
				auto set = [](std::string& value, const std::string& found) { if (!found.empty()) value = found; };
				set(ik.feet.hips, FindJointLike(joints, { "hips", "pelvis", "hip" }, 0));
				for (int s = 0; s < 2; s++) {
					Fox::Scene::IKLimb& leg = s == 0 ? ik.feet.left : ik.feet.right;
					const int side = s == 0 ? -1 : 1;
					set(leg.upper, FindJointLike(joints, { "upperleg", "upleg", "thigh" }, side));
					set(leg.middle, FindJointLike(joints, { "lowerleg", "calf", "shin", "leg" }, side));
					set(leg.end, FindJointLike(joints, { "foot", "ankle" }, side));
				}
				const std::string neck = FindJointLike(joints, { "neck" }, 0), head = FindJointLike(joints, { "head" }, 0);
				if (!neck.empty() && !head.empty()) { ik.lookAt.joints = { neck, head }; ik.lookAt.shares = { 0.4f, 0.6f }; }
				const std::string spine = FindJointLike(joints, { "spine" }, 0), chest = FindJointLike(joints, { "chest", "spine2", "spine1" }, 0);
				const std::string upperR = FindJointLike(joints, { "upperarm", "arm" }, 1), handR = FindJointLike(joints, { "hand" }, 1);
				if (!upperR.empty() && !handR.empty()) {
					ik.aim.joints.clear();
					ik.aim.shares.clear();
					if (!spine.empty()) { ik.aim.joints.push_back(spine); ik.aim.shares.push_back(0.25f); }
					if (!chest.empty() && chest != spine) { ik.aim.joints.push_back(chest); ik.aim.shares.push_back(0.35f); }
					ik.aim.joints.push_back(upperR); ik.aim.shares.push_back(0.7f);
					ik.aim.joints.push_back(handR); ik.aim.shares.push_back(0.5f);
					ik.aim.hand = handR;
				}
				set(ik.aim.support.upper, FindJointLike(joints, { "upperarm", "arm" }, -1));
				set(ik.aim.support.middle, FindJointLike(joints, { "lowerarm", "forearm" }, -1));
				set(ik.aim.support.end, FindJointLike(joints, { "hand" }, -1));
			}

			void DrawMorph(Scene& scene, Entity entity, State&) {
				Fox::Scene::MorphComponent& morph = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::MorphComponent>(entity);
				const std::vector<std::string> targets = scene.GetMorphTargetNames(entity);
				ImGui::Checkbox("On", &morph.enabled);
				ImGui::SameLine();
				ImGui::Checkbox("Waves in editor", &morph.inEditor);
				ImGui::SetItemTooltip("Waves also play in edit mode (not just while the game plays)");
				ImGui::SliderFloat("Smoothing", &morph.smoothing, 0.0f, 1.0f, "%.2f s");
				ImGui::SetItemTooltip("How long a weight takes to settle at a new value");
				if (targets.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "The model has no morph targets (shape keys)");
				}

				// Every target: its weight (set: kept in the scene; not set: the file's default)
				if (ImGui::CollapsingHeader("Targets", ImGuiTreeNodeFlags_DefaultOpen)) {
					for (const std::string& target : targets) {
						ImGui::PushID(target.c_str());
						auto set = std::find_if(morph.weights.begin(), morph.weights.end(), [&](const auto& w) { return w.target == target; });
						float value = set != morph.weights.end() ? set->weight : scene.GetMorphWeight(entity, target);
						if (set == morph.weights.end()) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
						ImGui::SetNextItemWidth(-60.0f);
						const bool edited = ImGui::SliderFloat(target.c_str(), &value, 0.0f, 1.0f, "%.2f");
						if (set == morph.weights.end()) ImGui::PopStyleColor();
						if (edited) {
							if (set == morph.weights.end()) morph.weights.push_back({ target, value });
							else set->weight = value;
						}
						if (set != morph.weights.end()) {
							ImGui::SameLine();
							if (ImGui::SmallButton("x")) morph.weights.erase(set);
							ImGui::SetItemTooltip("Back to the file's default");
						}
						ImGui::PopID();
					}
				}

				if (ImGui::CollapsingHeader("Waves (animate without clips)", ImGuiTreeNodeFlags_DefaultOpen)) {
					for (size_t i = 0; i < morph.waves.size(); i++) {
						auto& wave = morph.waves[i];
						ImGui::PushID(static_cast<int>(i));
						ImGui::Checkbox("##on", &wave.enabled);
						ImGui::SameLine();
						ImGui::SetNextItemWidth(160.0f);
						JointCombo("Target", wave.target, targets);
						ImGui::SameLine();
						const bool remove = ImGui::SmallButton("Remove");
						int shape = static_cast<int>(wave.shape);
						if (ImGui::Combo("Shape", &shape, "Sine\0Pulse (blink)\0")) wave.shape = static_cast<Fox::Scene::MorphComponent::Wave::Shape>(shape);
						ImGui::DragFloat("Period", &wave.period, 0.01f, 0.05f, 60.0f, "%.2f s");
						ImGui::DragFloatRange2("Range", &wave.low, &wave.high, 0.01f, -1.0f, 2.0f, "%.2f");
						if (wave.shape == Fox::Scene::MorphComponent::Wave::Shape::Pulse) {
							ImGui::DragFloat("Pulse length", &wave.pulse, 0.01f, 0.02f, 10.0f, "%.2f s");
							ImGui::SliderFloat("Jitter", &wave.jitter, 0.0f, 3.0f, "%.2f");
							ImGui::SetItemTooltip("Each cycle longer by up to this fraction, at random (natural blinking)");
						}
						ImGui::SliderFloat("Phase", &wave.phase, 0.0f, 1.0f, "%.2f");
						ImGui::Separator();
						ImGui::PopID();
						if (remove) {
							morph.waves.erase(morph.waves.begin() + i);
							break;
						}
					}
					if (ImGui::Button("Add wave")) {
						Fox::Scene::MorphComponent::Wave wave;
						if (!targets.empty()) wave.target = targets.front();
						morph.waves.push_back(wave);
					}
				}
			}

			// Poses of a face (expressions, visemes): each a name and target weights
			void DrawFacePoses(const char* what, std::vector<Fox::Scene::FaceComponent::Pose>& poses, const std::vector<std::string>& targets) {
				for (size_t i = 0; i < poses.size(); i++) {
					auto& pose = poses[i];
					ImGui::PushID(static_cast<int>(i));
					const bool open = ImGui::TreeNode("##pose", "%s (%d)", pose.name.c_str(), static_cast<int>(pose.weights.size()));
					ImGui::SameLine();
					const bool remove = ImGui::SmallButton("x");
					if (open) {
						char name[64];
						std::snprintf(name, sizeof(name), "%s", pose.name.c_str());
						if (ImGui::InputText("Name", name, sizeof(name))) pose.name = name;
						for (size_t w = 0; w < pose.weights.size(); w++) {
							ImGui::PushID(static_cast<int>(w));
							ImGui::SetNextItemWidth(150.0f);
							JointCombo("##target", pose.weights[w].target, targets);
							ImGui::SameLine();
							ImGui::SetNextItemWidth(-30.0f);
							ImGui::SliderFloat("##weight", &pose.weights[w].weight, -1.0f, 1.5f, "%.2f");
							ImGui::SameLine();
							const bool drop = ImGui::SmallButton("x");
							ImGui::PopID();
							if (drop) {
								pose.weights.erase(pose.weights.begin() + w);
								break;
							}
						}
						if (ImGui::SmallButton("Add target")) pose.weights.push_back({ targets.empty() ? std::string() : targets.front(), 1.0f });
						ImGui::TreePop();
					}
					ImGui::PopID();
					if (remove) {
						poses.erase(poses.begin() + i);
						break;
					}
				}
				char label[64];
				std::snprintf(label, sizeof(label), "Add %s", what);
				if (ImGui::Button(label)) poses.push_back({ "New", {} });
			}

			void DrawFace(Scene& scene, Entity entity, State&) {
				Fox::Scene::FaceComponent& face = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::FaceComponent>(entity);
				const std::vector<std::string> targets = scene.GetMorphTargetNames(entity);
				ImGui::Checkbox("On", &face.enabled);
				ImGui::SameLine();
				ImGui::Checkbox("In editor", &face.inEditor);
				ImGui::SetItemTooltip("Expressions, test lines and blinking also in edit mode");
				if (targets.empty()) {
					ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "The model has no morph targets (shape keys) for a face");
					return;
				}
				if (!face.defaultsMade && ImGui::Button("Make expressions for its targets")) Fox::Scene::Faces::MakeDefaults(face, targets);

				// What it shows
				if (ImGui::BeginCombo("Expression", face.expression.c_str())) {
					for (const auto& pose : face.expressions) {
						if (ImGui::Selectable(pose.name.c_str(), pose.name == face.expression)) {
							face.expression = pose.name;
							face.state.blend = -1.0f;
						}
					}
					ImGui::EndCombo();
				}
				ImGui::SliderFloat("Weight", &face.expressionWeight, 0.0f, 1.5f, "%.2f");
				ImGui::DragFloat("Blend time", &face.blendTime, 0.01f, 0.0f, 5.0f, "%.2f s");
				ImGui::SetItemTooltip("Seconds from one expression to the next");

				// A line to try
				ImGui::SeparatorText("Talking");
				static char line[256] = "Hello there! I am the fox who talks. Do you hear me?";
				ImGui::InputText("Line", line, sizeof(line));
				if (ImGui::Button("Say")) scene.FaceSay(entity, line);
				ImGui::SameLine();
				if (ImGui::Button("Stop")) scene.FaceStopTalking(entity);
				ImGui::SameLine();
				if (face.state.talking) ImGui::Text("Talking %.1f / %.1f s", face.state.speechTime, face.state.speechLength);
				else ImGui::TextDisabled(face.inEditor || scene.IsPlaying() ? "Quiet" : "Quiet (turn on In editor to try it here)");
				ImGui::DragFloat("Speech rate", &face.speechRate, 0.1f, 2.0f, 40.0f, "%.1f letters/s");
				ImGui::SliderFloat("Mouth", &face.mouthIntensity, 0.0f, 2.0f, "%.2f");
				ImGui::SetItemTooltip("How far the mouth moves talking");
				ImGui::SliderFloat("Mouth smoothing", &face.mouthSmoothing, 0.0f, 0.3f, "%.3f s");

				ImGui::SeparatorText("Blinking");
				ImGui::Checkbox("Blinks by itself", &face.autoBlink);
				if (face.autoBlink) {
					ImGui::DragFloat("Interval", &face.blinkInterval, 0.05f, 0.3f, 30.0f, "%.2f s");
					ImGui::DragFloat("Blink length", &face.blinkDuration, 0.005f, 0.04f, 1.0f, "%.2f s");
					ImGui::SliderFloat("Jitter", &face.blinkJitter, 0.0f, 0.95f, "%.2f");
				}
				std::string blinkers;
				for (const auto& t : face.blinkTargets) blinkers += (blinkers.empty() ? "" : ", ") + t;
				ImGui::TextDisabled("Blink targets: %s", blinkers.empty() ? "(none)" : blinkers.c_str());

				ImGui::SeparatorText("Eyes");
				ImGui::Checkbox("Eyes move", &face.eyesMove);
				if (face.eyeLeft.empty() && face.eyeRight.empty() && face.eyeUp.empty() && face.eyeDown.empty()) {
					ImGui::TextDisabled("No eye targets (EyesLeft, eyeLookOutLeft ...): Defaults for its targets finds them");
				}
				else if (face.eyesMove) {
					char look[128];
					std::snprintf(look, sizeof(look), "%s", face.lookAt.c_str());
					if (ImGui::InputText("Look at", look, sizeof(look))) {
						face.lookAt = look;
						face.state.lookFoundName.clear();
					}
					ImGui::SetItemTooltip("An entity's name (its face's eyes if it has one), Camera: the view; empty: the gaze below");
					ImGui::SameLine();
					if (ImGui::SmallButton("Camera")) face.lookAt = "Camera";
					float gaze[2] = { face.gazeYaw, face.gazePitch };
					if (ImGui::SliderFloat2("Gaze", gaze, -30.0f, 30.0f, "%.1f deg")) {
						face.gazeYaw = gaze[0];
						face.gazePitch = gaze[1];
					}
					ImGui::SetItemTooltip("Yaw (+: to its left), pitch (+: up), from straight ahead");
					ImGui::DragFloat("Eye speed", &face.eyeSpeed, 0.005f, 0.0f, 1.0f, "%.3f s");
					ImGui::Checkbox("Darts", &face.eyeDarts);
					ImGui::SetItemTooltip("Small quick glances around where they look, now and then");
					if (face.eyeDarts) {
						ImGui::SameLine();
						ImGui::SetNextItemWidth(90.0f);
						ImGui::DragFloat("##dartAmount", &face.dartAmount, 0.05f, 0.0f, 15.0f, "%.1f deg");
						ImGui::SameLine();
						ImGui::SetNextItemWidth(90.0f);
						ImGui::DragFloat("##dartInterval", &face.dartInterval, 0.01f, 0.1f, 10.0f, "every %.2f s");
					}
					if (ImGui::TreeNode("Eye ranges")) {
						ImGui::DragFloat("Sideways", &face.eyeYawRange, 0.1f, 1.0f, 60.0f, "%.1f deg");
						ImGui::DragFloat("Up", &face.eyeUpRange, 0.1f, 1.0f, 60.0f, "%.1f deg");
						ImGui::DragFloat("Down", &face.eyeDownRange, 0.1f, 1.0f, 60.0f, "%.1f deg");
						ImGui::TextDisabled("How far the eye targets turn the eyes at 1");
						ImGui::TreePop();
					}
				}

				if (ImGui::CollapsingHeader("Expressions")) DrawFacePoses("expression", face.expressions, targets);
				if (ImGui::CollapsingHeader("Visemes (mouth shapes)")) {
					ImGui::TextDisabled("A ah, E ee, O oh, U oo, M m b p (closed), F f v, L l t d n s");
					DrawFacePoses("viseme", face.visemes, targets);
				}
				if (ImGui::Button("Defaults for its targets")) Fox::Scene::Faces::MakeDefaults(face, targets, true);
				ImGui::SetItemTooltip("Expressions, visemes and blink targets made again from the model's targets by name");
			}

			// Plants in the scene that can give way: clutter and trees (rigged plants are added one by one)
			bool IsFoliage(Scene& scene, Entity entity) {
				auto& registry = scene.GetSceneGraph().GetRegistry();
				if (registry.Has<ClutterComponent>(entity)) return true;
				const MeshComponent* mesh = registry.TryGet<MeshComponent>(entity);
				return mesh && mesh->type == MeshComponent::Type::Tree;
			}

			void DrawFoliage(Scene& scene, Entity entity, State&) {
				auto& registry = scene.GetSceneGraph().GetRegistry();
				Fox::Scene::FoliageComponent& foliage = registry.Get<Fox::Scene::FoliageComponent>(entity);
				ImGui::Checkbox("On", &foliage.enabled);
				ImGui::SameLine();
				ImGui::Checkbox("Walk through", &foliage.walkThrough);
				ImGui::SetItemTooltip("Navigation paths go through it (it bends aside) instead of around it");
				ImGui::TextDisabled("Bent by moving physics colliders (dynamic or kinematic)");
				ImGui::SliderFloat("Strength", &foliage.strength, 0.0f, 2.0f, "%.2f");
				ImGui::SetItemTooltip("1: gives way out of the collider's path; less: pressed against it");
				ImGui::SliderFloat("Max angle", &foliage.maxAngle, 5.0f, 89.0f, "%.0f deg");
				ImGui::SliderFloat("Springiness", &foliage.frequency, 0.2f, 6.0f, "%.2f Hz");
				ImGui::SliderFloat("Damping", &foliage.damping, 0.0f, 1.0f, "%.2f");
				ImGui::DragFloat("Margin", &foliage.margin, 0.005f, 0.0f, 1.0f, "%.3f m");
				ImGui::SetItemTooltip("Added to the colliders' radius");
				ImGui::DragFloat("Height", &foliage.height, 0.01f, 0.05f, 20.0f, "%.2f m");
				ImGui::SetItemTooltip("Clutter copies and tree instances: how tall a plant is where it is pushed (at least the model's size for trees)");
				ImGui::SliderInt("Branch joints", &foliage.maxChain, 1, 12);
				ImGui::SetItemTooltip("Rigged plants: how many joints from each branch tip bend");
				if (ImGui::Button("Use on all foliage in the scene")) {
					const Fox::Scene::FoliageComponent settings = foliage;
					std::vector<Entity> plants;
					registry.Each<MeshComponent>([&](Entity other, MeshComponent&) { if (IsFoliage(scene, other)) plants.push_back(other); });
					registry.Each<ClutterComponent>([&](Entity other, ClutterComponent&) { plants.push_back(other); });
					for (Entity other : plants) {
						if (other == entity) continue;
						Fox::Scene::FoliageComponent copy;
						copy.enabled = settings.enabled; copy.walkThrough = settings.walkThrough; copy.strength = settings.strength;
						copy.maxAngle = settings.maxAngle; copy.frequency = settings.frequency; copy.damping = settings.damping;
						copy.margin = settings.margin; copy.height = settings.height; copy.maxChain = settings.maxChain;
						if (registry.Has<Fox::Scene::FoliageComponent>(other)) registry.Get<Fox::Scene::FoliageComponent>(other) = std::move(copy);
						else registry.Add<Fox::Scene::FoliageComponent>(other, std::move(copy));
					}
				}
				ImGui::SetItemTooltip("Gives every clutter and tree entity this foliage push, with these settings");
			}

			void DrawIK(Scene& scene, Entity entity, State&) {
				Fox::Scene::IKComponent& ik = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::IKComponent>(entity);
				const std::vector<std::string> joints = scene.GetJointNames(entity);
				ImGui::Checkbox("On", &ik.enabled);
				ImGui::SameLine();
				ImGui::Checkbox("In editor", &ik.inEditor);
				ImGui::SetItemTooltip("Also in edit mode (not just while the game plays)");
				ImGui::SameLine();
				if (joints.empty()) ImGui::TextColored(ImVec4(1.0f, 0.75f, 0.3f, 1.0f), "Not rigged");
				else if (ImGui::SmallButton("Detect joints")) DetectIKJoints(ik, joints);
				ImGui::SliderFloat("Weight", &ik.weight, 0.0f, 1.0f, "%.2f");

				if (ImGui::CollapsingHeader("Feet on the ground", ImGuiTreeNodeFlags_DefaultOpen)) {
					ImGui::PushID("feet");
					auto& f = ik.feet;
					ImGui::Checkbox("On", &f.enabled);
					ImGui::SameLine();
					ImGui::SetNextItemWidth(-FLT_MIN);
					ImGui::SliderFloat("##weight", &f.weight, 0.0f, 1.0f, "weight %.2f");
					if (ImGui::TreeNode("Joints")) {
						JointCombo("Hips", f.hips, joints);
						LimbEditor("Left leg", f.left, joints);
						LimbEditor("Right leg", f.right, joints);
						ImGui::DragFloat3("Knee forward", &f.kneeForward.x, 0.01f, -1.0f, 1.0f);
						ImGui::SetItemTooltip("Model space, rest pose: where a straight leg's knee bends");
						ImGui::TreePop();
					}
					ImGui::DragFloat("Ray above (m)", &f.rayAbove, 0.01f, 0.0f, 3.0f);
					ImGui::DragFloat("Ray below (m)", &f.rayBelow, 0.01f, 0.0f, 3.0f);
					ImGui::DragFloat("Max hips drop (m)", &f.maxHipsDrop, 0.01f, 0.0f, 2.0f);
					ImGui::DragFloat("Max foot raise (m)", &f.maxFootRaise, 0.01f, 0.0f, 2.0f);
					ImGui::Checkbox("Tilt with slope", &f.alignToSlope);
					ImGui::SameLine();
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
					ImGui::DragFloat("Max (deg)", &f.maxSlope, 0.5f, 0.0f, 80.0f);
					ImGui::DragFloat("Lifted above (m)", &f.plantHeight, 0.005f, 0.005f, 0.5f);
					ImGui::SetItemTooltip("An ankle this far above its rest height no longer tilts with the ground");
					ImGui::DragFloat("Smoothing (1/s)", &f.smoothing, 0.1f, 0.0f, 60.0f);
					ImGui::PopID();
				}

				if (ImGui::CollapsingHeader("Look at")) {
					ImGui::PushID("look");
					auto& l = ik.lookAt;
					ImGui::Checkbox("On", &l.enabled);
					ImGui::SameLine();
					ImGui::SetNextItemWidth(-FLT_MIN);
					ImGui::SliderFloat("##weight", &l.weight, 0.0f, 1.0f, "weight %.2f");
					TargetEditor(scene, l.target);
					if (ImGui::TreeNode("Joints (root first; the last one looks)")) {
						ChainEditor(l.joints, &l.shares, joints);
						ImGui::DragFloat3("Forward", &l.forward.x, 0.01f, -1.0f, 1.0f);
						ImGui::SetItemTooltip("Where the last joint looks in the rest pose (model space; glTF characters face +Z)");
						ImGui::TreePop();
					}
					ImGui::DragFloat("Max angle (deg)", &l.maxAngle, 0.5f, 0.0f, 180.0f);
					ImGui::DragFloat("Follow speed", &l.speed, 0.1f, 0.0f, 60.0f);
					ImGui::DragFloat("Blend time (s)", &l.blendTime, 0.01f, 0.0f, 3.0f);
					ImGui::PopID();
				}

				if (ImGui::CollapsingHeader("Aim and weapon")) {
					ImGui::PushID("aim");
					auto& a = ik.aim;
					ImGui::Checkbox("On", &a.enabled);
					ImGui::SameLine();
					ImGui::Checkbox("Aiming", &a.aiming);
					ImGui::SetItemTooltip("Off: the weapon is held (and the support hand on it), not aimed");
					ImGui::SameLine();
					ImGui::SetNextItemWidth(-FLT_MIN);
					ImGui::SliderFloat("##weight", &a.weight, 0.0f, 1.0f, "weight %.2f");
					TargetEditor(scene, a.target);
					EditString("Weapon entity", a.weapon);
					ImGui::SetItemTooltip("An entity held in the hand: moved there every frame. Empty: the hand itself aims");
					JointCombo("Hand", a.hand, joints);
					ImGui::DragFloat3("Grip position", &a.gripPosition.x, 0.005f);
					ImGui::SetItemTooltip("The weapon's place in the hand joint's frame (Blender bones run along +Y)");
					ImGui::DragFloat3("Grip rotation", &a.gripRotation.x, 0.5f, -180.0f, 180.0f, "%.1f deg");
					ImGui::DragFloat3("Aim axis", &a.axis.x, 0.01f, -1.0f, 1.0f);
					ImGui::SetItemTooltip("The weapon's own direction it shoots along (no weapon: the hand's)");
					ImGui::DragFloat3("Muzzle", &a.muzzle.x, 0.005f);
					if (ImGui::TreeNode("Turned to aim (root first)")) {
						ChainEditor(a.joints, &a.shares, joints);
						ImGui::DragInt("Iterations", &a.iterations, 0.1f, 1, 32);
						ImGui::TreePop();
					}
					ImGui::Checkbox("Support hand on the weapon", &a.supportHand);
					if (a.supportHand) {
						LimbEditor("Support arm", a.support, joints);
						ImGui::DragFloat3("Support grip", &a.supportGrip.x, 0.005f);
						ImGui::SetItemTooltip("Where the other hand holds it, in the weapon's frame");
						ImGui::DragFloat3("Elbow out", &a.elbowOut.x, 0.01f, -1.0f, 1.0f);
					}
					ImGui::DragFloat("Max angle (deg)", &a.maxAngle, 0.5f, 0.0f, 180.0f);
					ImGui::SetItemTooltip("Per joint, from the animation's pose");
					ImGui::DragFloat("Follow speed", &a.speed, 0.1f, 0.0f, 60.0f);
					ImGui::DragFloat("Blend time (s)", &a.blendTime, 0.01f, 0.0f, 3.0f);
					ImGui::PopID();
				}

				if (ImGui::CollapsingHeader("Goals")) {
					int remove = -1;
					for (size_t g = 0; g < ik.goals.size(); g++) {
						auto& goal = ik.goals[g];
						ImGui::PushID(static_cast<int>(g));
						const bool open = ImGui::TreeNodeEx("##goal", ImGuiTreeNodeFlags_DefaultOpen, "%s", goal.name.c_str());
						ImGui::SameLine(ImGui::GetContentRegionAvail().x - ImGui::GetFrameHeight() + ImGui::GetCursorPosX() - ImGui::GetStyle().ItemSpacing.x);
						if (ImGui::SmallButton("x")) remove = static_cast<int>(g);
						if (open) {
							EditString("Name", goal.name);
							ImGui::SetItemTooltip("Scripts address it by this: Entity.IK.SetGoal(\"%s\", ...)", goal.name.c_str());
							ImGui::Checkbox("On", &goal.enabled);
							ImGui::SameLine();
							ImGui::SetNextItemWidth(-FLT_MIN);
							ImGui::SliderFloat("##weight", &goal.weight, 0.0f, 1.0f, "weight %.2f");
							int type = static_cast<int>(goal.type);
							if (ImGui::Combo("Type", &type, "Two bone (limb)\0Chain (CCD)\0Look at\0")) {
								goal.type = static_cast<Fox::Scene::IKComponent::Goal::Type>(type);
								if (goal.type == Fox::Scene::IKComponent::Goal::Type::TwoBone) goal.joints.resize(3);
							}
							if (goal.type == Fox::Scene::IKComponent::Goal::Type::TwoBone) {
								goal.joints.resize(3);
								JointCombo("Upper", goal.joints[0], joints);
								JointCombo("Middle", goal.joints[1], joints);
								JointCombo("End", goal.joints[2], joints);
								ImGui::DragFloat3("Pole", &goal.pole.x, 0.01f, -1.0f, 1.0f);
								ImGui::SetItemTooltip("Model space: where the middle joint bends; zero: as animated");
								ImGui::Checkbox("End takes the target's rotation", &goal.matchRotation);
							}
							else {
								ImGui::TextDisabled(goal.type == Fox::Scene::IKComponent::Goal::Type::Chain ? "Joints, root first, ending at the effector" : "Joints, root first; the last one looks");
								ChainEditor(goal.joints, nullptr, joints);
								if (goal.type == Fox::Scene::IKComponent::Goal::Type::LookAt) ImGui::DragFloat3("Forward", &goal.forward.x, 0.01f, -1.0f, 1.0f);
								else ImGui::DragInt("Iterations", &goal.iterations, 0.1f, 1, 64);
								ImGui::DragFloat("Max angle (deg)", &goal.maxAngle, 0.5f, 0.0f, 180.0f);
							}
							TargetEditor(scene, goal.target);
							ImGui::DragFloat("Blend time (s)", &goal.blendTime, 0.01f, 0.0f, 3.0f);
							ImGui::TreePop();
						}
						ImGui::PopID();
					}
					if (remove >= 0) ik.goals.erase(ik.goals.begin() + remove);
					if (ImGui::Button("Add goal")) {
						Fox::Scene::IKComponent::Goal goal;
						goal.name = "Goal " + std::to_string(ik.goals.size() + 1);
						goal.joints.resize(3);
						ik.goals.push_back(goal);
					}
				}
				if (!ik.problem.empty()) {
					ImGui::PushTextWrapPos(0.0f);
					ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.4f, 1.0f), "%s", ik.problem.c_str());
					ImGui::PopTextWrapPos();
				}
			}

			void DrawDestructible(Scene& scene, Entity entity, State&) {
				Fox::Scene::DestructibleComponent& d = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::DestructibleComponent>(entity);
				ImGui::Checkbox("On", &d.enabled);

				// Playing: how it stands, and breaking or mending it by hand
				Scene::DestructibleState state;
				scene.GetDestructibleState(entity, state);
				if (scene.IsPhysicsPlaying()) {
					ImGui::Text("%d pieces, %d broken off, %d bodies", state.pieces, state.broken, state.clusters);
					if (ImGui::Button("Break all")) scene.BreakDestructible(entity);
					ImGui::SameLine();
					if (ImGui::Button("Repair")) scene.RepairDestructible(entity);
					ImGui::SameLine();
					if (ImGui::Button("Blast its middle")) {
						const glm::vec3 center(scene.GetSceneGraph().GetWorldMatrix(entity)[3]);
						scene.Explode(center, std::max({ d.size.x, d.size.y, d.size.z }) * 0.4f, d.strength * 3.0f, 6.0f);
					}
				}
				else {
					ImGui::TextDisabled("%d pieces. Play (F5): hits, explosions and scripts break it", state.pieces);
				}

				// What the rebuild makes: edited on a copy, taken once let go of (not a rebuild every frame of a drag)
				static Fox::Scene::DestructibleComponent draft;
				static Entity editing{};
				if (editing != entity || !ImGui::IsAnyItemActive()) {
					draft = d;
					editing = entity;
				}
				bool commit = false;
				auto took = [&] { commit |= ImGui::IsItemDeactivatedAfterEdit(); };
				ImGui::SeparatorText("Shape");
				ImGui::DragFloat3("Size (m)", &draft.size.x, 0.01f, 0.02f, 50.0f, "%.2f"); took();
				ImGui::SetItemTooltip("The box, centred on the entity (its scale applies too)");
				ImGui::SliderInt("Pieces", &draft.pieces, 1, 256); took();
				ImGui::SetItemTooltip("Voronoi cells it is broken into in advance");
				ImGui::SliderInt("Chunks", &draft.chunks, 0, 64); took();
				ImGui::SetItemTooltip("Coarser groups: pieces of a chunk breaking off at once fly as one (0: each alone)");
				ImGui::InputInt("Seed", &draft.seed); took();
				ImGui::DragFloat3("Detail centre", &draft.detailCenter.x, 0.01f, -50.0f, 50.0f, "%.2f"); took();
				ImGui::SetItemTooltip("Where pieces are smaller (in the box's space, metres from its centre)");
				ImGui::SliderFloat("Detail", &draft.detailBias, 0.0f, 1.0f, "%.2f"); took();
				ImGui::SetItemTooltip("How many of the pieces crowd round the detail centre (0: spread evenly)");

				ImGui::SeparatorText("Looks");
				auto material = [&](const char* id, Fox::Scene::SurfaceMaterial& m, std::string& texture) {
					ImGui::PushID(id);
					ImGui::ColorEdit3("Colour", &m.color.x); took();
					ImGui::SliderFloat("Roughness", &m.roughness, 0.0f, 1.0f, "%.2f"); took();
					ImGui::SliderFloat("Metallic", &m.metallic, 0.0f, 1.0f, "%.2f"); took();
					ImGui::SliderFloat("Transmission", &m.transmission, 0.0f, 1.0f, "%.2f"); took();
					ImGui::SetItemTooltip("1: glass (thin: each piece's faces are panes)");
					commit |= ImageCombo("Texture", texture);
					ImGui::SetItemTooltip("Albedo image; normal and roughness maps beside it (by name) come with it");
					ImGui::PopID();
				};
				ImGui::TextDisabled("Outside");
				material("outside", draft.outside, draft.outsideTexture);
				ImGui::TextDisabled("Inside (broken faces)");
				material("inside", draft.inside, draft.insideTexture);
				ImGui::SliderFloat("Tiling (/m)", &draft.tiling, 0.05f, 8.0f, "%.2f", ImGuiSliderFlags_Logarithmic); took();
				if (commit) {
					d.size = glm::max(draft.size, glm::vec3(0.02f));
					d.pieces = std::clamp(draft.pieces, 1, 512);
					d.chunks = std::max(draft.chunks, 0);
					d.seed = draft.seed;
					d.detailCenter = draft.detailCenter;
					d.detailBias = draft.detailBias;
					d.outside = draft.outside;
					d.outsideTexture = draft.outsideTexture;
					d.inside = draft.inside;
					d.insideTexture = draft.insideTexture;
					d.tiling = draft.tiling;
				}

				// Breaking: taken at once
				ImGui::SeparatorText("Breaking");
				ImGui::DragFloat("Strength", &d.strength, 1.0f, 0.1f, 100000.0f, "%.0f", ImGuiSliderFlags_Logarithmic);
				ImGui::SetItemTooltip("Damage a piece takes before it breaks off (a hit does its momentum, kg m/s, as damage)");
				ImGui::DragFloat("Impact damage", &d.impactDamage, 0.01f, 0.0f, 100.0f, "%.2f");
				ImGui::SetItemTooltip("How much of a hit's momentum strains it (0: hits do not break it, only scripts and explosions)");
				ImGui::DragFloat("Softest hit (m/s)", &d.minImpactSpeed, 0.05f, 0.0f, 50.0f, "%.2f");
				ImGui::DragFloat("Damage spread (m)", &d.damageRadius, 0.01f, 0.05f, 20.0f, "%.2f");
				ImGui::SetItemTooltip("How far a hit's strain reaches, falling off");
				ImGui::Checkbox("Anchored", &d.anchored);
				ImGui::SetItemTooltip("Pieces on its bottom hold (a wall, a pillar): what still connects to them stays put. Off: the whole box is dynamic (a crate).");
				ImGui::DragFloat("Break speed (m/s)", &d.breakSpeed, 0.05f, 0.0f, 30.0f, "%.2f");
				ImGui::SetItemTooltip("How fast freed pieces fly from the damage");

				ImGui::SeparatorText("Pieces");
				ImGui::DragFloat("Density (kg/m3)", &d.density, 10.0f, 10.0f, 20000.0f, "%.0f");
				ImGui::SliderFloat("Friction", &d.friction, 0.0f, 1.0f, "%.2f");
				ImGui::SliderFloat("Bounciness", &d.restitution, 0.0f, 1.0f, "%.2f");
				ImGui::SliderInt("Layer", &d.layer, 0, Fox::Scene::PhysicsWorld::LAYER_COUNT - 1);
				ImGui::DragFloat("Debris lifetime (s)", &d.debrisLifetime, 0.1f, 0.0f, 600.0f, "%.1f");
				ImGui::SetItemTooltip("Loose pieces shrink away after this long (0: they stay)");
				if (!d.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", d.problem.c_str());
				if (scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::PhysicsComponent>(entity)) {
					ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Its Physics component is left out: the pieces are its bodies");
				}
			}

			// Node materials (Window > Material Editor) over a model's or sphere's own
			bool NodeMaterialCombo(const char* label, std::string& file, const char* none) {
				static std::vector<std::string> files;
				static double listedAt = -100.0;
				bool changed = false;
				if (ImGui::BeginCombo(label, file.empty() ? none : file.c_str(), ImGuiComboFlags_HeightLarge)) {
					if (ImGui::GetTime() - listedAt > 2.0) {
						files = Fox::Scene::Materials::MaterialLibrary::List();
						listedAt = ImGui::GetTime();
					}
					if (ImGui::Selectable(none, file.empty())) { file.clear(); changed = true; }
					for (const std::string& option : files) {
						if (ImGui::Selectable(option.c_str(), option == file)) { file = option; changed = true; }
					}
					ImGui::EndCombo();
				}
				return changed;
			}

			void DrawNodeMaterial(Scene& scene, Entity entity, State&) {
				Fox::Scene::MaterialComponent& c = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::MaterialComponent>(entity);
				auto& library = scene.GetMaterialLibrary();
				ImGui::Checkbox("On", &c.enabled);
				NodeMaterialCombo("Material", c.material, "(the model's own)");
				ImGui::SetItemTooltip("For every material slot without one of its own. Make materials in Window > Material Editor.");
				const size_t slots = scene.GetMaterialSlotCount(entity);
				if (slots > 1 && ImGui::TreeNode("Per slot", "Per slot (%zu)", slots)) {
					for (size_t i = 0; i < slots; i++) {
						std::string file = i < c.slots.size() ? c.slots[i] : std::string();
						const std::string label = "Slot " + std::to_string(i);
						if (NodeMaterialCombo(label.c_str(), file, "(as above)")) {
							if (c.slots.size() <= i) c.slots.resize(i + 1);
							c.slots[i] = file;
							while (!c.slots.empty() && c.slots.back().empty()) c.slots.pop_back();
						}
					}
					ImGui::TreePop();
				}

				// The parameters of the materials it uses (Scalar / Color Parameter nodes), for this entity alone
				std::vector<std::string> used;
				for (size_t i = 0; i < std::max<size_t>(slots, 1); i++) {
					const std::string& file = c.For(i);
					if (!file.empty() && std::find(used.begin(), used.end(), file) == used.end()) used.push_back(file);
				}
				std::map<std::string, std::pair<bool, glm::vec4>> parameters; // name -> colour?, default
				for (const std::string& file : used) {
					if (const auto* graph = library.Graph(file)) {
						for (const auto& node : graph->nodes) {
							if (node.type == "scalar_parameter" || node.type == "color_parameter") {
								parameters.emplace(node.Text("Name"), std::make_pair(node.type == "color_parameter", node.Number("Default")));
							}
						}
					}
				}
				if (!parameters.empty()) {
					ImGui::SeparatorText("Parameters");
					for (const auto& [name, info] : parameters) {
						ImGui::PushID(name.c_str());
						const auto own = c.parameters.find(name);
						glm::vec4 value = own != c.parameters.end() ? own->second : info.second;
						if (own != c.parameters.end()) {
							if (ImGui::SmallButton("x")) {
								c.parameters.erase(own);
								ImGui::PopID();
								continue;
							}
							ImGui::SetItemTooltip("Back to the material's value");
						}
						else {
							ImGui::BeginDisabled();
							ImGui::SmallButton("-");
							ImGui::EndDisabled();
						}
						ImGui::SameLine();
						const bool changed = info.first
							? ImGui::ColorEdit3(name.c_str(), &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)
							: ImGui::DragFloat(name.c_str(), &value.x, 0.01f);
						if (changed) c.parameters[name] = value;
						ImGui::PopID();
					}
					ImGui::TextDisabled("Values of its own give the entity its own copies of the materials");
				}
				if (!c.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", c.problem.c_str());
				if (slots == 0) ImGui::TextColored(ImVec4(1.0f, 0.8f, 0.35f, 1.0f), "Only models and spheres take node materials");
			}

			void DrawDecal(Scene& scene, Entity entity, State&) {
				Fox::Scene::DecalComponent& decal = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::DecalComponent>(entity);
				ImGui::Checkbox("On", &decal.enabled);
				ImageCombo("Image", decal.image);
				ImGui::SetItemTooltip("Its colour and alpha: what it paints, cut out by the alpha");
				ImageCombo("Normal map", decal.normalMap);
				ImGui::SetItemTooltip("Optional: bumps (green up) along the decal's own X and Y");
				ImGui::ColorEdit3("Tint", &decal.color.x);
				ImGui::SliderFloat("Opacity", &decal.opacity, 0.0f, 1.0f, "%.2f");
				ImGui::DragFloat3("Box (m)", &decal.size.x, 0.01f, 0.01f, 100.0f, "%.2f");
				ImGui::SetItemTooltip("Width (X) and height (Y) of the image, and the depth (Z) it reaches: it is projected along the entity's -Z");
				ImGui::Checkbox("Paint roughness", &decal.paintRoughness);
				if (decal.paintRoughness) { ImGui::SameLine(); ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f); ImGui::SliderFloat("##roughness", &decal.roughness, 0.0f, 1.0f, "%.2f"); }
				ImGui::Checkbox("Paint metallic", &decal.paintMetallic);
				if (decal.paintMetallic) { ImGui::SameLine(); ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f); ImGui::SliderFloat("##metallic", &decal.metallic, 0.0f, 1.0f, "%.2f"); }
				if (!decal.normalMap.empty()) ImGui::SliderFloat("Bump strength", &decal.normalStrength, 0.0f, 4.0f, "%.2f");
				ImGui::SliderFloat("Max angle", &decal.maxAngle, 0.0f, 89.0f, "%.0f deg");
				ImGui::SetItemTooltip("Surfaces turned further than this from the projection fade out (no smearing down the sides)");
				ImGui::SliderFloat("Depth fade", &decal.depthFade, 0.0f, 0.5f, "%.2f");
				ImGui::SetItemTooltip("Of its box's depth: it fades in from the front and out towards the back");
				ImGui::InputInt("Layer", &decal.layer);
				ImGui::SetItemTooltip("Higher layers are painted over lower ones");
				if (!decal.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.45f, 0.35f, 1.0f), "%s", decal.problem.c_str());
				else if (decal.image.empty() && decal.normalMap.empty()) ImGui::TextDisabled("Pick an image (or a normal map) to paint");
				else ImGui::TextDisabled("Projected along the entity's -Z onto what is in its box (the outline shows it)");
			}

			void DrawVolume(Scene& scene, Entity entity, State&) {
				VolumeComponent& volume = scene.GetSceneGraph().GetRegistry().Get<VolumeComponent>(entity);
				ImGui::Checkbox("On", &volume.enabled);
				ImGui::SameLine();
				ImGui::Checkbox("Round", &volume.round);
				ImGui::SetItemTooltip("A puff filling the ellipsoid in its box; off: it fills the box");
				ImGui::DragFloat3("Size (m)", &volume.size.x, 0.05f, 0.01f, 1000.0f, "%.2f");
				ImGui::SliderFloat("Soft edge", &volume.softness, 0.0f, 1.0f, "%.2f");
				ImGui::DragFloat("Density (/m)", &volume.density, 0.01f, 0.0f, 50.0f, "%.2f");
				ImGui::SetItemTooltip("Extinction per metre where densest: light gets about 1 / density metres into it");
				ImGui::ColorEdit3("Colour", &volume.color.x);
				ImGui::SetItemTooltip("What it scatters (the rest it absorbs): white steam, grey smoke, black soot");
				ImGui::SliderFloat("Forward scattering", &volume.anisotropy, -0.9f, 0.95f, "%.2f");
				ImGui::SeparatorText("Glow");
				ImGui::ColorEdit3("Glow colour", &volume.glow.x);
				ImGui::DragFloat("Glow strength", &volume.glowStrength, 0.05f, 0.0f, 1000.0f, "%.2f");
				ImGui::SetItemTooltip("Radiance it gives off where it is (fire, embers); 0: none");
				ImGui::SeparatorText("Detail");
				ImGui::SliderFloat("Noise", &volume.noiseStrength, 0.0f, 1.0f, "%.2f");
				ImGui::SetItemTooltip("0: even density; 1: wisps and gaps");
				ImGui::DragFloat("Noise size (m)", &volume.noiseSize, 0.01f, 0.01f, 100.0f, "%.2f");
				ImGui::DragFloat3("Drift (m/s)", &volume.velocity.x, 0.01f, -50.0f, 50.0f, "%.2f");
				ImGui::SetItemTooltip("How its wisps move through it: rising smoke drifts up");
				ImGui::TextDisabled("At most 8 volumes render at a time");
			}

			void DrawNavAgent(Scene& scene, Entity entity, State&) {
				NavAgentComponent& nav = scene.GetSceneGraph().GetRegistry().Get<NavAgentComponent>(entity);
				bool replan = false;

				ImGui::Checkbox("On", &nav.enabled);
				ImGui::SeparatorText("Target");
				if (nav.hasTarget) {
					replan |= ImGui::DragFloat3("Target", &nav.target.x, 0.05f, -100000.0f, 100000.0f, "%.2f");
					if (ImGui::Button("Clear target")) {
						nav.hasTarget = false;
						nav.path.clear();
					}
					ImGui::SameLine();
					if (ImGui::Button("Plan again")) {
						replan = true;
					}
				}
				ImGui::TextDisabled("Shift + click the ground sends it there");
				if (!nav.status.empty()) {
					ImGui::TextWrapped("%s", nav.status.c_str());
				}

				ImGui::SeparatorText("Walking");
				ImGui::DragFloat("Speed (m/s)", &nav.speed, 0.05f, 0.0f, 50.0f, "%.2f");
				ImGui::DragFloat("Turn rate (deg/s)", &nav.turnRate, 5.0f, 1.0f, 3600.0f, "%.0f");
				int forward = static_cast<int>(nav.forward);
				const char* forwards[] = { "+Z", "-Z", "+X", "-X" };
				if (ImGui::Combo("Front", &forward, forwards, 4)) {
					nav.forward = static_cast<NavAgentComponent::Forward>(forward);
				}
				ImGui::SetItemTooltip("Which of its own axes points where it walks");
				ImGui::Checkbox("Tilt with the ground", &nav.alignToGround);

				ImGui::SeparatorText("Where it can go");
				replan |= ImGui::DragFloat("Radius (m)", &nav.radius, 0.01f, 0.0f, 20.0f, "%.2f");
				ImGui::SetItemTooltip("It keeps this far from obstacles");
				replan |= ImGui::DragFloat("Height (m)", &nav.height, 0.01f, 0.1f, 50.0f, "%.2f");
				ImGui::SetItemTooltip("Meshes higher above the ground than this do not block it (it walks under them)");
				replan |= ImGui::SliderFloat("Steepest slope", &nav.maxSlope, 1.0f, 89.0f, "%.0f deg");
				ImGui::SetItemTooltip("Terrain steeper than this is in its way, also along the slope or slantwise");
				replan |= ImGui::DragFloat("Step (m)", &nav.maxStep, 0.01f, 0.0f, 5.0f, "%.2f");
				ImGui::SetItemTooltip("Climbs this small are allowed anywhere; meshes lower than this do not block it");
				replan |= ImGui::DragFloat("Wades to (m)", &nav.maxWaterDepth, 0.01f, 0.0f, 20.0f, "%.2f");
				ImGui::SetItemTooltip("Water deeper than this is in its way");
				replan |= ImGui::DragFloat("Grid cell (m)", &nav.cellSize, 0.01f, 0.1f, 5.0f, "%.2f");
				ImGui::SetItemTooltip("Finer finds narrower gaps, slower (at most 1024 cells a side)");

				if (replan) {
					nav.Invalidate();
					nav.replanTimer = 0.0f;
				}
				ImGui::TextDisabled(scene.IsPhysicsPlaying() ? "Playing: it walks" : "Play (F5) to walk it");
			}

			// --- Behaviour trees (BehaviorTreeComponent) ---
			namespace BehaviorEditor {
				using Node = Fox::Scene::BehaviorNode;
				using Type = Node::Type;

				struct Selection {
					Entity entity;
					std::vector<size_t> path;        // Child indices from the root
				};
				Selection selection;

				Node* At(Node& root, const std::vector<size_t>& path) {
					Node* node = &root;
					for (size_t i : path) {
						if (i >= node->children.size()) return nullptr;
						node = &node->children[i];
					}
					return node;
				}

				bool IsComposite(Type t) { return t <= Type::RandomSelector; }
				bool IsDecorator(Type t) { return t >= Type::Inverter && t <= Type::TimeLimit; }
				bool IsCondition(Type t) { return t >= Type::IsNear && t <= Type::Chance; }

				const char* Tip(Type t) {
					switch (t) {
					case Type::Sequence: return "Each child in turn while they succeed; carries on from where it was";
					case Type::Selector: return "Each child in turn until one succeeds; checks the earlier ones every frame, so they interrupt later ones";
					case Type::Parallel: return "All children at once; done when all succeed (or any, with Any)";
					case Type::RandomSelector: return "Like Selector, in a random order";
					case Type::Inverter: return "Success becomes failure and failure success";
					case Type::Succeeder: return "Succeeds whatever its child answers";
					case Type::Repeat: return "Runs its child a number of times (0: for ever)";
					case Type::RepeatUntilFail: return "Runs its child again and again until it fails";
					case Type::Cooldown: return "Lets its child run at most once every so many seconds";
					case Type::TimeLimit: return "Fails if its child takes longer than this";
					case Type::IsNear: return "Succeeds if the entity is within the distance";
					case Type::CanSee: return "Succeeds if the entity is within range, inside the field of view, and nothing is in between";
					case Type::Compare: return "Compares a blackboard value";
					case Type::Chance: return "Succeeds with a probability";
					case Type::Wait: return "Waits a while";
					case Type::MoveTo: return "Walks to a point, an entity or a stored position";
					case Type::Patrol: return "Walks to the next of its points (one per run; wrap it in Repeat or a Sequence)";
					case Type::Wander: return "Walks to a random place near where it started";
					case Type::Chase: return "Runs after an entity: success when it catches it, failure when it loses it";
					case Type::Flee: return "Runs away from an entity until far enough";
					case Type::Face: return "Turns towards an entity or stored position";
					case Type::Animate: return "Plays a clip of its Animator (once, waiting for its end, or looping)";
					case Type::AnimatorParam: return "Sets a parameter of its Animator's state machine";
					case Type::SetValue: return "Sets (or adds to) a blackboard value";
					case Type::Event: return "Tells its scripts: OnBehaviorEvent(name, detail)";
					case Type::Log: return "Writes to the log";
					case Type::Stop: return "Stops walking";
					default: return "";
					}
				}

				Node Make(Type t) {
					Node node;
					node.type = t;
					switch (t) {
					case Type::Repeat: node.a = 0.0f; break;
					case Type::Cooldown: node.a = 5.0f; break;
					case Type::TimeLimit: node.a = 10.0f; break;
					case Type::IsNear: node.a = 5.0f; break;
					case Type::CanSee: node.a = 12.0f; node.b = 120.0f; break;
					case Type::Chance: node.a = 0.5f; break;
					case Type::Wait: node.a = 2.0f; break;
					case Type::MoveTo: node.a = 0.5f; break;
					case Type::Patrol: node.a = 0.5f; break;
					case Type::Wander: node.a = 8.0f; break;
					case Type::Chase: node.a = 1.2f; node.b = 25.0f; break;
					case Type::Flee: node.a = 12.0f; break;
					case Type::Face: node.a = 270.0f; break;
					case Type::SetValue: node.a = 1.0f; node.op = Node::Op::Equal; break;
					default: break;
					}
					return node;
				}

				// A menu of node types; true and type set when one was picked
				bool TypeMenu(Type& picked, bool leavesToo = true) {
					bool chosen = false;
					auto group = [&](const char* title, Type first, Type last) {
						if (ImGui::BeginMenu(title)) {
							for (int t = static_cast<int>(first); t <= static_cast<int>(last); t++) {
								if (ImGui::MenuItem(Scene::BehaviorTypeName(t))) { picked = static_cast<Type>(t); chosen = true; }
								ImGui::SetItemTooltip("%s", Tip(static_cast<Type>(t)));
							}
							ImGui::EndMenu();
						}
					};
					group("Composite", Type::Sequence, Type::RandomSelector);
					group("Decorator", Type::Inverter, Type::TimeLimit);
					if (leavesToo) {
						group("Condition", Type::IsNear, Type::Chance);
						group("Action", Type::Wait, Type::Stop);
					}
					return chosen;
				}

				// Starting points
				Node Guard() {
					Node root = Make(Type::Selector);
					root.name = "Guard";
					Node chase = Make(Type::Sequence); chase.name = "Chase intruder";
					Node see = Make(Type::CanSee); see.entity = "Player"; see.key = "lastSeen";
					Node alert = Make(Type::SetValue); alert.key = "alert";
					Node run = Make(Type::Chase); run.entity = "Player";
					Node caught = Make(Type::Event); caught.text = "caught";
					chase.children = { see, alert, run, caught };
					Node search = Make(Type::Sequence); search.name = "Search where last seen";
					Node alerted = Make(Type::Compare); alerted.key = "alert"; alerted.a = 0.5f;
					Node go = Make(Type::MoveTo); go.key = "lastSeen"; go.a = 1.0f;
					Node look = Make(Type::Wait); look.a = 2.0f;
					Node calm = Make(Type::SetValue); calm.key = "alert"; calm.a = 0.0f;
					search.children = { alerted, go, look, calm };
					Node patrol = Make(Type::Sequence); patrol.name = "Patrol";
					Node walk = Make(Type::Patrol);
					walk.points = { glm::vec3(-6, 0, -6), glm::vec3(6, 0, -6), glm::vec3(6, 0, 6), glm::vec3(-6, 0, 6) };
					Node pause = Make(Type::Wait); pause.a = 1.0f; pause.b = 1.5f;
					patrol.children = { walk, pause };
					root.children = { chase, search, patrol };
					return root;
				}
				Node Wanderer() {
					Node root = Make(Type::Sequence);
					root.name = "Wander about";
					Node wander = Make(Type::Wander);
					Node rest = Make(Type::Wait); rest.a = 1.5f; rest.b = 3.0f;
					root.children = { wander, rest };
					return root;
				}
				Node Coward() {
					Node root = Make(Type::Selector);
					root.name = "Coward";
					Node danger = Make(Type::Sequence); danger.name = "Run from the player";
					Node near = Make(Type::IsNear); near.entity = "Player"; near.a = 6.0f;
					Node flee = Make(Type::Flee); flee.entity = "Player"; flee.a = 12.0f; flee.b = 4.0f;
					danger.children = { near, flee };
					root.children = { danger, Wanderer() };
					return root;
				}

				// The tree, one row per node: click to select, right-click for its menu. While playing, nodes are coloured
				// by their last answer (running yellow, success green, failure red)
				bool DrawNode(Entity entity, Node& root, Node& node, std::vector<size_t>& path, bool playing, bool& structure) {
					bool changed = false;
					const bool selected = selection.entity == entity && selection.path == path;
					ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_DefaultOpen | ImGuiTreeNodeFlags_SpanAvailWidth;
					if (node.children.empty()) flags |= ImGuiTreeNodeFlags_Leaf;
					if (selected) flags |= ImGuiTreeNodeFlags_Selected;
					std::string label = Scene::BehaviorTypeName(static_cast<int>(node.type));
					if (!node.name.empty()) label = node.name + "  (" + label + ")";
					if (!node.entity.empty()) label += "  " + node.entity;
					else if (!node.text.empty()) label += "  \"" + node.text + "\"";
					else if (!node.key.empty()) label += "  [" + node.key + "]";
					ImVec4 color = ImGui::GetStyleColorVec4(ImGuiCol_Text);
					if (IsComposite(node.type)) color = ImVec4(0.6f, 0.8f, 1.0f, 1.0f);
					else if (IsDecorator(node.type)) color = ImVec4(0.8f, 0.7f, 1.0f, 1.0f);
					else if (IsCondition(node.type)) color = ImVec4(1.0f, 0.85f, 0.55f, 1.0f);
					if (!node.enabled) color = ImVec4(0.5f, 0.5f, 0.5f, 1.0f);
					if (playing) {
						if (node.status == Node::Status::Running) color = ImVec4(1.0f, 0.95f, 0.3f, 1.0f);
						else if (node.status == Node::Status::Success) color = ImVec4(0.45f, 0.95f, 0.45f, 1.0f);
						else if (node.status == Node::Status::Failure) color = ImVec4(1.0f, 0.45f, 0.4f, 1.0f);
					}
					ImGui::PushID(&node);
					ImGui::PushStyleColor(ImGuiCol_Text, color);
					const bool open = ImGui::TreeNodeEx("##node", flags, "%s", label.c_str());
					ImGui::PopStyleColor();
					if (ImGui::IsItemClicked() && !ImGui::IsItemToggledOpen()) selection = { entity, path };
					ImGui::SetItemTooltip("%s", Tip(node.type));
					// Its menu
					enum class Do { Nothing, Delete, Up, Down, Duplicate } todo = Do::Nothing;
					if (ImGui::BeginPopupContextItem("menu")) {
						selection = { entity, path };
						const bool canHaveChildren = IsComposite(node.type) || (IsDecorator(node.type) && node.children.empty());
						if (canHaveChildren && ImGui::BeginMenu("Add child")) {
							Type t;
							if (TypeMenu(t)) { node.children.push_back(Make(t)); changed = structure = true; }
							ImGui::EndMenu();
						}
						if (!path.empty() && ImGui::BeginMenu("Wrap in")) {
							Type t;
							if (TypeMenu(t, false)) {
								Node wrapper = Make(t);
								wrapper.children.push_back(std::move(node));
								node = std::move(wrapper);
								changed = structure = true;
							}
							ImGui::EndMenu();
						}
						if (!path.empty()) {
							if (ImGui::MenuItem("Move up")) todo = Do::Up;
							if (ImGui::MenuItem("Move down")) todo = Do::Down;
							if (ImGui::MenuItem("Duplicate")) todo = Do::Duplicate;
							if (ImGui::MenuItem("Delete")) todo = Do::Delete;
						}
						if (ImGui::MenuItem(node.enabled ? "Disable" : "Enable")) { node.enabled = !node.enabled; changed = true; }
						ImGui::EndPopup();
					}
					if (open) {
						if (!structure) {
							for (size_t i = 0; i < node.children.size() && !structure; i++) {
								path.push_back(i);
								changed |= DrawNode(entity, root, node.children[i], path, playing, structure);
								path.pop_back();
							}
						}
						ImGui::TreePop();
					}
					ImGui::PopID();
					if (todo != Do::Nothing && !path.empty()) {
						std::vector<size_t> parentPath(path.begin(), path.end() - 1);
						Node* parent = At(root, parentPath);
						const size_t i = path.back();
						if (parent && i < parent->children.size()) {
							auto& c = parent->children;
							if (todo == Do::Delete) c.erase(c.begin() + i);
							else if (todo == Do::Up && i > 0) std::swap(c[i], c[i - 1]);
							else if (todo == Do::Down && i + 1 < c.size()) std::swap(c[i], c[i + 1]);
							else if (todo == Do::Duplicate) { Node copy = c[i]; Scene::ResetBehavior(copy); c.insert(c.begin() + i + 1, std::move(copy)); }
							selection = {};
							changed = structure = true;
						}
					}
					return changed;
				}

				bool EntityName(Scene& scene, const char* label, std::string& value) {
					bool changed = EditString(label, value);
					ImGui::SameLine();
					ImGui::PushID(label);
					if (ImGui::SmallButton("...")) ImGui::OpenPopup("names");
					ImGui::SetItemTooltip("Pick an entity");
					if (ImGui::BeginPopup("names")) {
						auto& graph = scene.GetSceneGraph();
						for (Entity e : graph.DepthFirst()) {
							const std::string& name = graph.GetName(e);
							if (ImGui::Selectable(name.c_str(), name == value)) { value = name; changed = true; }
						}
						ImGui::EndPopup();
					}
					ImGui::PopID();
					return changed;
				}

				// The selected node's settings
				void DrawSettings(Scene& scene, Entity entity, Node& node) {
					ImGui::SeparatorText(Scene::BehaviorTypeName(static_cast<int>(node.type)));
					ImGui::TextWrapped("%s", Tip(node.type));
					EditString("Label", node.name);
					ImGui::Checkbox("Enabled", &node.enabled);
					const glm::vec3 here(scene.GetSceneGraph().GetWorldMatrix(entity)[3]);
					auto op = [&](bool add) {
						int o = static_cast<int>(node.op);
						const char* items = add ? "Greater than\0Less than\0Equal to\0Not equal to\0Add\0" : "Greater than\0Less than\0Equal to\0Not equal to\0";
						if (!add && o > 3) o = 0;
						if (ImGui::Combo("Is", &o, items)) node.op = static_cast<Node::Op>(o);
					};
					switch (node.type) {
					case Type::Parallel: { bool any = node.a >= 0.5f; if (ImGui::Checkbox("Done when any child succeeds", &any)) node.a = any ? 1.0f : 0.0f; break; }
					case Type::Repeat: { int n = static_cast<int>(node.a); if (ImGui::InputInt("Times (0: for ever)", &n)) node.a = static_cast<float>(std::max(n, 0)); break; }
					case Type::Cooldown: ImGui::DragFloat("Seconds", &node.a, 0.1f, 0.0f, 3600.0f, "%.1f"); break;
					case Type::TimeLimit: ImGui::DragFloat("Seconds", &node.a, 0.1f, 0.0f, 3600.0f, "%.1f"); break;
					case Type::IsNear:
						EntityName(scene, "Entity", node.entity);
						ImGui::DragFloat("Within (m)", &node.a, 0.1f, 0.0f, 1000.0f, "%.1f");
						EditString("Store its position as", node.key);
						break;
					case Type::CanSee:
						EntityName(scene, "Entity", node.entity);
						ImGui::DragFloat("Range (m)", &node.a, 0.1f, 0.0f, 1000.0f, "%.1f");
						ImGui::SliderFloat("Field of view", &node.b, 1.0f, 360.0f, "%.0f deg");
						EditString("Store its position as", node.key);
						ImGui::SetItemTooltip("A position key for MoveTo or Face (where it was last seen)");
						break;
					case Type::Compare:
						EditString("Value", node.key);
						op(false);
						ImGui::DragFloat("Than", &node.a, 0.05f);
						break;
					case Type::Chance: ImGui::SliderFloat("Probability", &node.a, 0.0f, 1.0f, "%.2f"); break;
					case Type::Wait:
						ImGui::DragFloat("Seconds", &node.a, 0.05f, 0.0f, 3600.0f, "%.2f");
						ImGui::DragFloat("Plus up to (random)", &node.b, 0.05f, 0.0f, 3600.0f, "%.2f");
						break;
					case Type::MoveTo:
						EntityName(scene, "To entity", node.entity);
						if (node.entity.empty()) EditString("Or stored position", node.key);
						if (node.entity.empty() && node.key.empty()) {
							ImGui::DragFloat3("Or point", &node.point.x, 0.1f, 0.0f, 0.0f, "%.1f");
							ImGui::SameLine();
							if (ImGui::SmallButton("Here")) node.point = here;
						}
						ImGui::DragFloat("Arrive within (m)", &node.a, 0.05f, 0.1f, 100.0f, "%.2f");
						ImGui::DragFloat("Speed (m/s, 0: its own)", &node.b, 0.05f, 0.0f, 50.0f, "%.2f");
						break;
					case Type::Patrol: {
						int remove = -1;
						for (int i = 0; i < static_cast<int>(node.points.size()); i++) {
							ImGui::PushID(i);
							ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 70.0f);
							ImGui::DragFloat3("##p", &node.points[i].x, 0.1f, 0.0f, 0.0f, "%.1f");
							ImGui::SameLine();
							if (ImGui::SmallButton("Here")) node.points[i] = here;
							ImGui::SameLine();
							if (ImGui::SmallButton("x")) remove = i;
							ImGui::PopID();
						}
						if (remove >= 0) node.points.erase(node.points.begin() + remove);
						if (ImGui::Button("Add point here")) node.points.push_back(here);
						ImGui::SetItemTooltip("Where the entity is now: move it with the gizmo, add, move, add...");
						ImGui::Checkbox("Back and forth", &node.flag);
						ImGui::DragFloat("Arrive within (m)", &node.a, 0.05f, 0.1f, 100.0f, "%.2f");
						ImGui::DragFloat("Speed (m/s, 0: its own)", &node.b, 0.05f, 0.0f, 50.0f, "%.2f");
						break;
					}
					case Type::Wander:
						ImGui::DragFloat("Within (m) of its start", &node.a, 0.1f, 0.5f, 1000.0f, "%.1f");
						ImGui::DragFloat("Speed (m/s, 0: its own)", &node.b, 0.05f, 0.0f, 50.0f, "%.2f");
						break;
					case Type::Chase:
						EntityName(scene, "Entity", node.entity);
						ImGui::DragFloat("Caught within (m)", &node.a, 0.05f, 0.1f, 100.0f, "%.2f");
						ImGui::DragFloat("Gives up beyond (m, 0: never)", &node.b, 0.1f, 0.0f, 1000.0f, "%.1f");
						EditString("Store its position as", node.key);
						break;
					case Type::Flee:
						EntityName(scene, "From entity", node.entity);
						ImGui::DragFloat("Until (m) apart", &node.a, 0.1f, 0.5f, 1000.0f, "%.1f");
						ImGui::DragFloat("Speed (m/s, 0: its own)", &node.b, 0.05f, 0.0f, 50.0f, "%.2f");
						break;
					case Type::Face:
						EntityName(scene, "Entity", node.entity);
						if (node.entity.empty()) EditString("Or stored position", node.key);
						ImGui::DragFloat("Turn rate (deg/s, 0: its own)", &node.a, 1.0f, 0.0f, 2000.0f, "%.0f");
						break;
					case Type::Animate: {
						const auto* animator = scene.GetSceneGraph().GetRegistry().TryGet<Fox::Scene::AnimatorComponent>(entity);
						if (animator && ImGui::BeginCombo("Clip", node.text.c_str())) {
							for (const auto& clip : animator->loaded) {
								if (clip && ImGui::Selectable(clip->name.c_str(), clip->name == node.text)) node.text = clip->name;
							}
							ImGui::EndCombo();
						}
						else if (!animator) {
							EditString("Clip", node.text);
							ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "It has no Animator");
						}
						ImGui::Checkbox("Loop (the tree goes on at once)", &node.flag);
						ImGui::DragFloat("Fade (s, 0: the Animator's)", &node.a, 0.01f, 0.0f, 5.0f, "%.2f");
						break;
					}
					case Type::AnimatorParam:
						EditString("Parameter", node.key);
						ImGui::DragFloat("Value", &node.a, 0.05f);
						break;
					case Type::SetValue: {
						EditString("Value", node.key);
						bool add = node.op == Node::Op::Add;
						if (ImGui::Checkbox("Add to it", &add)) node.op = add ? Node::Op::Add : Node::Op::Equal;
						ImGui::DragFloat(add ? "Add" : "To", &node.a, 0.05f);
						break;
					}
					case Type::Event:
						EditString("Name", node.text);
						EditString("Detail", node.detail);
						ImGui::TextDisabled("Its scripts hear OnBehaviorEvent(name, detail)");
						break;
					case Type::Log: EditString("Text", node.text); break;
					default: break;
					}
				}
			}

			void DrawBehaviorTree(Scene& scene, Entity entity, State&) {
				using namespace BehaviorEditor;
				Fox::Scene::BehaviorTreeComponent& tree = scene.GetSceneGraph().GetRegistry().Get<Fox::Scene::BehaviorTreeComponent>(entity);
				const bool playing = scene.IsPlaying();
				ImGui::Checkbox("On", &tree.enabled);
				ImGui::SetItemTooltip("Acts while the game plays. With a Nav Agent it walks planned paths around obstacles;\n"
					"without one, straight over the ground");

				// From a file (shared by many NPCs) or its own
				static std::vector<std::string> files;
				static double listed = -10.0;
				if (ImGui::GetTime() - listed > 2.0) {
					files.clear();
					for (const std::string& file : Fox::Core::Project::ListFiles("BehaviorTrees", true)) {
						if (file.size() > 8 && file.compare(file.size() - 8, 8, ".bt.json") == 0) files.push_back(file);
					}
					listed = ImGui::GetTime();
				}
				if (ImGui::BeginCombo("Tree", tree.file.empty() ? "Its own (saved in the scene)" : tree.file.c_str())) {
					if (ImGui::Selectable("Its own (saved in the scene)", tree.file.empty())) { tree.file.clear(); tree.loadedFile.clear(); }
					for (const std::string& file : files) {
						if (ImGui::Selectable(file.c_str(), file == tree.file)) { tree.file = file; tree.loadedFile.clear(); }
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("A tree file (BehaviorTrees/*.bt.json) is shared: NPCs using it act alike. Edits here change\n"
					"the file only when saved");
				if (!tree.file.empty() && tree.loadedFile != tree.file) {
					std::string problem;
					if (Scene::LoadBehaviorTree(tree.file, tree.root, problem)) tree.loadedFile = tree.file;
					else tree.problem = problem;
				}
				static char saveName[128] = "BehaviorTrees/npc.bt.json";
				if (!tree.file.empty()) std::snprintf(saveName, sizeof(saveName), "%s", tree.file.c_str());
				ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 110.0f);
				ImGui::InputText("##save", saveName, sizeof(saveName));
				ImGui::SameLine();
				if (ImGui::Button("Save to file")) {
					std::string problem;
					if (Scene::SaveBehaviorTree(saveName, tree.root, problem)) { tree.file = saveName; tree.loadedFile = saveName; listed = -10.0; tree.problem.clear(); }
					else tree.problem = problem;
				}
				ImGui::SetItemTooltip("Writes this tree to the file and uses it from there");

				if (ImGui::Button("Start from...")) ImGui::OpenPopup("presets");
				ImGui::SetItemTooltip("Replaces the tree with a ready one to change");
				if (ImGui::BeginPopup("presets")) {
					auto preset = [&](const char* label, const char* tip, Node (*make)()) {
						if (ImGui::MenuItem(label)) { tree.root = make(); tree.file.clear(); tree.loadedFile.clear(); selection = {}; }
						ImGui::SetItemTooltip("%s", tip);
					};
					preset("Guard", "Patrols; chases \"Player\" when it sees it, then searches where it last saw it", Guard);
					preset("Wanderer", "Wanders about near where it started, resting now and then", Wanderer);
					preset("Coward", "Wanders; runs from \"Player\" when it comes near", Coward);
					ImGui::EndPopup();
				}

				ImGui::SeparatorText("Tree");
				ImGui::TextDisabled(playing ? "Yellow: running, green: succeeded, red: failed. Right-click a node for its menu"
					: "Right-click a node to add children, wrap, move or delete it");
				std::vector<size_t> path;
				bool structure = false;
				DrawNode(entity, tree.root, tree.root, path, playing, structure);
				if (playing && !tree.active.empty()) ImGui::Text("Doing: %s", tree.active.c_str());
				if (selection.entity == entity) {
					if (Node* node = At(tree.root, selection.path)) DrawSettings(scene, entity, *node);
				}

				ImGui::SeparatorText("Blackboard");
				ImGui::SetItemTooltip("Named values the nodes compare and set (scripts too: Entity.Behavior.Get/Set). Their start values");
				int remove = -1;
				for (int i = 0; i < static_cast<int>(tree.blackboard.size()); i++) {
					ImGui::PushID(i);
					auto& v = tree.blackboard[i];
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
					EditString("##name", v.name);
					ImGui::SameLine();
					ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - 30.0f);
					ImGui::DragFloat("##value", &v.value, 0.05f);
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) remove = i;
					if (playing) {
						const auto now = tree.values.find(v.name);
						if (now != tree.values.end()) { ImGui::SameLine(); ImGui::TextDisabled("now %.2f", now->second); }
					}
					ImGui::PopID();
				}
				if (remove >= 0) tree.blackboard.erase(tree.blackboard.begin() + remove);
				if (ImGui::SmallButton("Add value")) tree.blackboard.push_back({ "value", 0.0f });

				ImGui::SeparatorText("Movement");
				ImGui::DragFloat("Speed (m/s)", &tree.speed, 0.05f, 0.0f, 50.0f, "%.2f");
				ImGui::SetItemTooltip("Without a Nav Agent (with one, the agent's speed)");
				ImGui::DragFloat("Turn rate (deg/s)", &tree.turnRate, 1.0f, 1.0f, 2000.0f, "%.0f");
				ImGui::DragFloat("Eye height (m)", &tree.eyeHeight, 0.01f, 0.0f, 20.0f, "%.2f");
				ImGui::SetItemTooltip("Where Can See looks from");
				ImGui::Checkbox("Start again when done", &tree.restartOnEnd);
				if (!tree.problem.empty()) ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.3f, 1.0f), "%s", tree.problem.c_str());
			}

			const ComponentEditor COMPONENT_EDITORS[] = {
				{
					"Prefab", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<PrefabComponent>(entity); },
					[](Scene&, Entity) {}, // Made with Create Prefab (Hierarchy) or placed from Create > Prefab
					[](Scene& scene, Entity entity) { scene.UnpackPrefab(entity); },
					DrawPrefab,
				},
				{
					"Transform", false,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().HasTransform(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Transform")) {
							scene.GetSceneGraph().GetRegistry().Add<TransformComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<TransformComponent>(entity); },
					DrawTransform,
				},
				{
					"Mesh", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<MeshComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::BeginMenu("Mesh")) {
							if (ImGui::MenuItem("Model (glTF)")) {
								scene.AddMeshComponent(entity, MeshComponent::Type::Model);
							}
							for (MeshComponent::Type shape : { MeshComponent::Type::Sphere, MeshComponent::Type::Cube, MeshComponent::Type::Plane,
								MeshComponent::Type::Cylinder, MeshComponent::Type::Cone }) {
								if (ImGui::MenuItem(MeshComponent::TypeName(shape))) {
									scene.AddMeshComponent(entity, shape);
								}
							}
							if (ImGui::MenuItem("Tree")) {
								scene.AddMeshComponent(entity, MeshComponent::Type::Tree);
							}
							ImGui::EndMenu();
						}
					},
					[](Scene& scene, Entity entity) { scene.RemoveMeshComponent(entity); },
					DrawMesh,
				},
				{
					"Light", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<LightComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::BeginMenu("Light")) {
							if (ImGui::MenuItem("Directional (sun)")) {
								scene.AddLightComponent(entity, LightComponent::Type::Directional);
							}
							if (ImGui::MenuItem("Point")) {
								scene.AddLightComponent(entity, LightComponent::Type::Point);
							}
							if (ImGui::MenuItem("Spot")) {
								scene.AddLightComponent(entity, LightComponent::Type::Spot);
							}
							if (ImGui::MenuItem("Area")) {
								scene.AddLightComponent(entity, LightComponent::Type::Area);
							}
							ImGui::EndMenu();
						}
					},
					[](Scene& scene, Entity entity) { scene.RemoveLightComponent(entity); },
					DrawLight,
				},
				{
					"Water", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<WaterComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Water")) {
							scene.GetSceneGraph().GetRegistry().Add<WaterComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						auto& registry = scene.GetSceneGraph().GetRegistry();
						if (WaterComponent* water = registry.TryGet<WaterComponent>(entity)) {
							water->enabled = false; // Taken out (and its surface hidden) before the component goes
						}
						scene.Update(0.0f);
						registry.Remove<WaterComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawWater,
				},
				{
					"Physics", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<PhysicsComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Physics")) {
							scene.GetSceneGraph().GetRegistry().Add<PhysicsComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<PhysicsComponent>(entity); },
					DrawPhysics,
				},
				{
					"Script", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<ScriptComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Script (C#)")) {
							scene.GetSceneGraph().GetRegistry().Add<ScriptComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<ScriptComponent>(entity); },
					DrawScript,
				},
				{
					"Text", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<TextComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Text")) {
							scene.GetSceneGraph().GetRegistry().Add<TextComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<TextComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawTextInspector,
				},
				{
					"World UI canvas", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::UICanvasComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("World UI canvas")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::UICanvasComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::UICanvasComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawUICanvasInspector,
				},
				{
					"UI button", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::UIButtonComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("UI button")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::UIButtonComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::UIButtonComponent>(entity); },
					DrawUIButtonInspector,
				},
				{
					"UI draggable", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::UIDraggableComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("UI draggable")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::UIDraggableComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::UIDraggableComponent>(entity); },
					DrawUIDraggableInspector,
				},
				{
					"UI state machine", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::UIStateMachineComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("UI state machine (layout states)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::UIStateMachineComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::UIStateMachineComponent>(entity); },
					DrawUIStateMachineInspector,
				},
				{
					"UI animation", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::UIAnimationComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("UI animation")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::UIAnimationComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::UIAnimationComponent>(entity); },
					DrawUIAnimationInspector,
				},
				{
					"Sprite", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<SpriteComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Sprite (UI image)")) {
							scene.GetSceneGraph().GetRegistry().Add<SpriteComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<SpriteComponent>(entity); },
					DrawSpriteInspector,
				},
				{
					"Particles", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<ParticleComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Particles (fire, smoke, magic, custom)")) {
							scene.GetSceneGraph().GetRegistry().Add<ParticleComponent>(entity); // Placed by the scene's next frame
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<ParticleComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawParticles,
				},
				{
					"Cloth", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<ClothComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Cloth (curtain, flag, sheet)")) {
							scene.GetSceneGraph().GetRegistry().Add<ClothComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<ClothComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawCloth,
				},
				{
					"Clutter", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<ClutterComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Clutter (grass, stones...)")) {
							scene.GetSceneGraph().GetRegistry().Add<ClutterComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<ClutterComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawClutter,
				},
				{
					"Behavior tree", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::BehaviorTreeComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Behavior tree (an NPC that acts)")) {
							Fox::Scene::BehaviorTreeComponent tree;
							tree.root = BehaviorEditor::Wanderer();
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::BehaviorTreeComponent>(entity, tree);
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::BehaviorTreeComponent>(entity);
					},
					DrawBehaviorTree,
				},
				{
					"Path follower", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::PathFollowerComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Path follower (moves along a spline)")) {
							Fox::Scene::PathFollowerComponent path;
							const glm::vec3 here(scene.GetSceneGraph().GetWorldMatrix(entity)[3]);
							for (int i = 0; i < 6; i++) {
								const float angle = glm::two_pi<float>() * i / 6.0f;
								path.points.push_back(here + glm::vec3(std::cos(angle) * 12.0f, 0.0f, std::sin(angle) * 12.0f));
							}
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::PathFollowerComponent>(entity, path);
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::PathFollowerComponent>(entity);
					},
					DrawPathFollower,
				},
				{
					"Terrain path", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::TerrainPathComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Terrain path (a road or trail in the ground)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::TerrainPathComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::TerrainPathComponent>(entity);
					},
					DrawTerrainPath,
				},
				{
					"Flock", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::FlockComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Flock (birds, fish, a herd following this entity)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::FlockComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::FlockComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawFlock,
				},
				{
					"Sound", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<SoundComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Sound")) {
							auto& sound = scene.GetSceneGraph().GetRegistry().Add<SoundComponent>(entity);
							const auto files = scene.ListSounds();
							if (!files.empty()) sound.file = files.front();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.StopEntitySound(entity);
						scene.GetSceneGraph().GetRegistry().Remove<SoundComponent>(entity);
					},
					DrawSound,
				},
				{
					"Camera", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<CameraComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Camera")) {
							scene.GetSceneGraph().GetRegistry().Add<CameraComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<CameraComponent>(entity); },
					DrawCamera,
				},
				{
					"Animator", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::AnimatorComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Animator (plays a rigged model's clips)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::AnimatorComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::AnimatorComponent>(entity); },
					DrawAnimator,
				},
				{
					"IK", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::IKComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("IK (feet on the ground, look at, aim, goals)")) {
							auto& ik = scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::IKComponent>(entity);
							const std::vector<std::string> joints = scene.GetJointNames(entity);
							if (!joints.empty()) DetectIKJoints(ik, joints);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::IKComponent>(entity); },
					DrawIK,
				},
				{
					"Morph", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::MorphComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Morph (blend shape weights and waves)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::MorphComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::MorphComponent>(entity); },
					DrawMorph,
				},
				{
					"Face", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::FaceComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Face (expressions, talking, blinking)")) scene.EnsureFace(entity);
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::FaceComponent>(entity); },
					DrawFace,
				},
				{
					"Foliage push", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::FoliageComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Foliage push (bends aside when colliders walk into it)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::FoliageComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::FoliageComponent>(entity); },
					DrawFoliage,
				},
				{
					"Destructible", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::DestructibleComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Destructible (breaks into pieces)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::DestructibleComponent>(entity);
							scene.MarkStructureChanged();
						}
					},
					[](Scene& scene, Entity entity) {
						scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::DestructibleComponent>(entity);
						scene.MarkStructureChanged();
					},
					DrawDestructible,
				},
				{
					"Decal", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::DecalComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Decal (projected image)")) {
							Fox::Scene::DecalComponent decal;
							decal.image = "Textures/decals/scorch.png";
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::DecalComponent>(entity, decal);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::DecalComponent>(entity); },
					DrawDecal,
				},
				{
					"Material", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<Fox::Scene::MaterialComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Material (node materials over the model's own)")) {
							scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::MaterialComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<Fox::Scene::MaterialComponent>(entity); },
					DrawNodeMaterial,
				},
				{
					"Volume", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<VolumeComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Volume (smoke)")) {
							scene.GetSceneGraph().GetRegistry().Add<VolumeComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<VolumeComponent>(entity); },
					DrawVolume,
				},
				{
					"Nav Agent", true,
					[](Scene& scene, Entity entity) { return scene.GetSceneGraph().GetRegistry().Has<NavAgentComponent>(entity); },
					[](Scene& scene, Entity entity) {
						if (ImGui::MenuItem("Nav Agent")) {
							scene.GetSceneGraph().GetRegistry().Add<NavAgentComponent>(entity);
						}
					},
					[](Scene& scene, Entity entity) { scene.GetSceneGraph().GetRegistry().Remove<NavAgentComponent>(entity); },
					DrawNavAgent,
				},
			};
		}

		void SceneGraphEditor::ForgetLostSelection(Scene& scene, TransformGizmo& gizmo) {
			// A selection whose entity is gone (deleted, another scene loaded)
			if (gizmo.GetSelected() && !scene.GetSceneGraph().IsValid(gizmo.GetSelected())) {
				gizmo.Select({});
			}
		}

		// --- Hierarchy ---

		void SceneGraphEditor::DrawHierarchy(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawnPosition, bool* open, float uiScale) {
			ForgetLostSelection(scene, gizmo);
			(void)uiScale;
			if (!ImGui::Begin("Hierarchy", open)) {
				ImGui::End();
				ApplyPending(scene, gizmo, spawnPosition);
				return;
			}
			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
			const Entity selected = gizmo.GetSelected();

			if (ImGui::Button("+ Create")) {
				ImGui::OpenPopup("##create");
			}
			if (ImGui::BeginPopup("##create")) {
				if (ImGui::MenuItem("Empty")) {
					create = true;
					createUnder = {};
				}
				if (ImGui::MenuItem("Empty child of selected", nullptr, false, graph.IsValid(selected))) {
					create = true;
					createUnder = selected;
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Sphere")) {
					gizmo.Select(scene.AddSphereObject(spawnPosition + glm::vec3(0.0f, 1.0f, 0.0f), 1.0f, SceneEditor::SpherePreset(0)));
				}
				for (MeshComponent::Type shape : { MeshComponent::Type::Cube, MeshComponent::Type::Plane, MeshComponent::Type::Cylinder, MeshComponent::Type::Cone }) {
					if (ImGui::MenuItem(MeshComponent::TypeName(shape))) {
						gizmo.Select(SceneEditor::AddShapeOnGround(scene, shape, spawnPosition));
					}
				}
				if (ImGui::MenuItem("Tree")) {
					gizmo.Select(scene.AddTree(spawnPosition));
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Directional light")) {
					gizmo.Select(scene.AddLight(LightComponent::Type::Directional, spawnPosition + glm::vec3(0.0f, 20.0f, 0.0f)));
				}
				if (ImGui::MenuItem("Point light")) {
					gizmo.Select(scene.AddLight(LightComponent::Type::Point, spawnPosition + glm::vec3(0.0f, 2.0f, 0.0f)));
				}
				if (ImGui::MenuItem("Spot light")) {
					gizmo.Select(scene.AddLight(LightComponent::Type::Spot, spawnPosition + glm::vec3(0.0f, 4.0f, 0.0f)));
				}
				if (ImGui::MenuItem("Decal")) {
					gizmo.Select(scene.AddDecal(spawnPosition));
				}
				if (ImGui::BeginMenu("Destructible")) {
					if (ImGui::MenuItem("Wall")) gizmo.Select(scene.AddDestructible(spawnPosition, Scene::DestructiblePreset::Wall));
					if (ImGui::MenuItem("Pillar")) gizmo.Select(scene.AddDestructible(spawnPosition, Scene::DestructiblePreset::Pillar));
					if (ImGui::MenuItem("Crate")) gizmo.Select(scene.AddDestructible(spawnPosition, Scene::DestructiblePreset::Crate));
					if (ImGui::MenuItem("Glass pane")) gizmo.Select(scene.AddDestructible(spawnPosition, Scene::DestructiblePreset::GlassPane));
					ImGui::EndMenu();
				}
				if (ImGui::MenuItem("Area light")) {
					gizmo.Select(scene.AddLight(LightComponent::Type::Area, spawnPosition + glm::vec3(0.0f, 3.0f, 0.0f)));
				}
				ImGui::TextDisabled("Models: drag one in from the Content Browser (Ctrl+Space)");
				ImGui::EndPopup();
			}
			ImGui::SameLine();
			ImGui::TextDisabled("%zu entities", graph.GetEntityCount());

			// What is in the way of the view, out of it for now: the whole UI at once, or anything by its eye
			const std::vector<Entity> ui = ScreenUI(graph);
			size_t hiddenCount = 0;
			graph.GetRegistry().Each<Fox::Scene::NameComponent>([&](Entity, const Fox::Scene::NameComponent& name) { hiddenCount += name.hiddenInEditor ? 1 : 0; });
			ImGui::BeginDisabled(scene.IsPhysicsPlaying());
			if (!ui.empty()) {
				const bool shown = std::any_of(ui.begin(), ui.end(), [&](Entity e) { return !graph.IsHiddenInEditor(e); });
				if (ImGui::Button(shown ? "Hide UI###ui" : "Show UI###ui")) {
					for (Entity e : ui) {
						graph.SetHiddenInEditor(e, shown);
					}
				}
				ImGui::SetItemTooltip("%s", shown ? "Takes the screen's UI out of the view while you edit. The game shows it, and it is not saved" : "The screen's UI back in the view");
			}
			if (hiddenCount > 0) {
				if (!ui.empty()) {
					ImGui::SameLine();
				}
				if (ImGui::Button(("Show All (" + std::to_string(hiddenCount) + " hidden)###all").c_str())) {
					graph.GetRegistry().Each<Fox::Scene::NameComponent>([](Entity, Fox::Scene::NameComponent& name) { name.hiddenInEditor = false; });
				}
				ImGui::SetItemTooltip("Shows everything hidden with the eyes below");
			}
			ImGui::EndDisabled();

			ImGui::Separator();
			ImGui::BeginChild("##tree", ImVec2(0.0f, 0.0f));
			eyeLeft = ImGui::GetCursorScreenPos().x;
			ImGui::Indent(EyeWidth()); // The eyes' column
			const std::vector<Entity> roots = graph.GetRoots(); // A copy: nothing changes while drawing, but to be safe
			for (Entity root : roots) {
				DrawNode(scene, gizmo, root);
			}

			ImGui::Unindent(EyeWidth());

			// The empty space below: drop here to make a root, click to deselect, right-click to create
			const float rest = std::max(ImGui::GetContentRegionAvail().y, ImGui::GetFrameHeight());
			ImGui::InvisibleButton("##empty", ImVec2(std::max(ImGui::GetContentRegionAvail().x, 1.0f), rest));
			if (ImGui::IsItemClicked(ImGuiMouseButton_Left)) {
				gizmo.Select({});
			}
			if (ImGui::BeginDragDropTarget()) {
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ENTITY_PAYLOAD)) {
					moves.push_back({ *static_cast<const Entity*>(payload->Data), Entity{}, -1 });
				}
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ContentBrowser::MODEL_PAYLOAD)) {
					const auto* model = static_cast<const ContentBrowser::ModelPayload*>(payload->Data);
					modelDrops.push_back({ model->file, model->displacement, Entity{} });
				}
				ImGui::EndDragDropTarget();
			}
			if (ImGui::BeginPopupContextItem("##emptyMenu")) {
				if (ImGui::MenuItem("Create Empty")) {
					create = true;
					createUnder = {};
				}
				ImGui::EndPopup();
			}

			// Keys while the hierarchy has the focus
			if (ImGui::IsWindowFocused(ImGuiFocusedFlags_RootAndChildWindows) && !ImGui::GetIO().WantTextInput && graph.IsValid(selected)) {
				// Delete is the renderer's key; it only gets it when the windows do not take the keyboard
				if (ImGui::IsKeyPressed(ImGuiKey_Delete, false) && ImGui::GetIO().WantCaptureKeyboard) {
					toDelete = selected;
				}
			}
			ImGui::EndChild();
			ImGui::End();
			ApplyPending(scene, gizmo, spawnPosition);
		}

		void SceneGraphEditor::DrawNode(Scene& scene, TransformGizmo& gizmo, Entity entity) {
			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
			const std::vector<Entity>& children = graph.GetChildren(entity);
			const bool leaf = children.empty();

			// A row scrolled out of view: only its room (thousands of entities would take milliseconds a frame). A few
			// rows past the edges are kept for the arrow keys, and the selected one for its menu
			if (leaf && gizmo.GetSelected() != entity) {
				const float height = ImGui::GetTextLineHeight(), room = ImGui::GetTextLineHeightWithSpacing() * 4.0f;
				const float y = ImGui::GetCursorScreenPos().y;
				const ImVec2 lo = ImGui::GetWindowDrawList()->GetClipRectMin(), hi = ImGui::GetWindowDrawList()->GetClipRectMax();
				if (y + height < lo.y - room || y > hi.y + room) {
					ImGui::Dummy(ImVec2(1.0f, height));
					return;
				}
			}

			// Double-click focuses the camera on it (the arrow opens and closes it)
			ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;
			if (children.size() <= 32) {
				flags |= ImGuiTreeNodeFlags_DefaultOpen; // Big groups (painted meshes) start folded
			}
			if (leaf) {
				flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
			}
			if (gizmo.GetSelected() == entity) {
				flags |= ImGuiTreeNodeFlags_Selected;
			}

			ImGui::PushID(static_cast<int>(entity.index));
			ImGui::PushID(static_cast<int>(entity.generation));

			const bool inactive = !graph.IsActiveInHierarchy(entity);
			const Entity instance = scene.PrefabRootOf(entity);
			const bool colored = inactive || graph.IsValid(instance);
			if (colored) {
				ImGui::PushStyleColor(ImGuiCol_Text, inactive ? ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled)
					: instance == entity ? PREFAB_COLOR : PREFAB_PART_COLOR);
			}
			const std::string& name = graph.GetName(entity);
			const bool open = ImGui::TreeNodeEx("##node", flags, "%s", name.empty() ? "(unnamed)" : name.c_str());
			if (colored) {
				ImGui::PopStyleColor();
			}
			const float rowTop = ImGui::GetItemRectMin().y, rowBottom = ImGui::GetItemRectMax().y;

			if (ImGui::IsItemClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
				gizmo.Select(entity);
			}
			if (ImGui::IsItemHovered() && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && !ImGui::IsItemToggledOpen()) {
				gizmo.Select(entity);
				focusRequest = entity;
			}

			// Drag it somewhere else in the tree
			if (ImGui::BeginDragDropSource()) {
				ImGui::SetDragDropPayload(ENTITY_PAYLOAD, &entity, sizeof(Entity));
				ImGui::Text("%s", name.c_str());
				ImGui::EndDragDropSource();
			}
			if (ImGui::BeginDragDropTarget()) {
				// Top quarter: before it; bottom quarter: after it (unless its children show below); else: into it
				const ImVec2 min = ImGui::GetItemRectMin();
				const ImVec2 max = ImGui::GetItemRectMax();
				const float y = ImGui::GetMousePos().y;
				const float height = max.y - min.y;
				enum { Before, Into, After } zone = Into;
				if (y < min.y + height * 0.25f) {
					zone = Before;
				}
				else if (y > max.y - height * 0.25f && (leaf || !open)) {
					zone = After;
				}

				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ENTITY_PAYLOAD,
					ImGuiDragDropFlags_AcceptBeforeDelivery | ImGuiDragDropFlags_AcceptNoDrawDefaultRect)) {
					const Entity dragged = *static_cast<const Entity*>(payload->Data);
					const bool allowed = dragged != entity && !graph.IsAncestorOf(dragged, entity);
					ImDrawList* draw = ImGui::GetWindowDrawList();
					const ImU32 color = allowed ? ImGui::GetColorU32(ImGuiCol_DragDropTarget) : IM_COL32(200, 70, 60, 255);
					if (zone == Into) {
						draw->AddRect(min, max, color, 2.0f, 0, 2.0f);
					}
					else {
						const float lineY = zone == Before ? min.y : max.y;
						draw->AddLine(ImVec2(min.x, lineY), ImVec2(max.x, lineY), color, 2.0f);
					}

					if (payload->IsDelivery() && allowed) {
						if (zone == Into) {
							moves.push_back({ dragged, entity, -1 });
						}
						else {
							const int index = graph.GetSiblingIndex(entity);
							moves.push_back({ dragged, graph.GetParent(entity), zone == Before ? index : index + 1 });
						}
					}
				}
				// A model from the Content Browser becomes its child
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ContentBrowser::MODEL_PAYLOAD)) {
					const auto* model = static_cast<const ContentBrowser::ModelPayload*>(payload->Data);
					modelDrops.push_back({ model->file, model->displacement, entity });
				}
				// A material from the Content Browser goes on it (or on the model it is part of)
				if (const ImGuiPayload* payload = ImGui::AcceptDragDropPayload(ContentBrowser::MATERIAL_PAYLOAD)) {
					const auto* material = static_cast<const ContentBrowser::MaterialPayload*>(payload->Data);
					materialDrops.push_back({ material->file, entity });
				}
				ImGui::EndDragDropTarget();
			}

			if (ImGui::BeginPopupContextItem("##menu")) {
				gizmo.Select(entity);
				if (ImGui::MenuItem("Create Empty Child")) {
					create = true;
					createUnder = entity;
				}
				if (ImGui::MenuItem("Duplicate", "Ctrl+D")) {
					toDuplicate = entity;
				}
				if (ImGui::MenuItem("Duplicate as Instance")) {
					gizmo.Select(scene.DuplicateEntity(entity, true));
				}
				ImGui::SetItemTooltip("Trees in the copy stay the same trees: one geometry, edited together");
				if (ImGui::MenuItem("Drop to Ground", nullptr, false, graph.HasTransform(entity))) {
					MeshPainter::DropToGround(scene, entity);
				}
				if (ImGui::MenuItem("Unparent", nullptr, false, graph.IsValid(graph.GetParent(entity)))) {
					moves.push_back({ entity, Entity{}, -1 });
				}
				bool active = graph.IsActive(entity);
				if (ImGui::MenuItem("Active", nullptr, &active)) {
					graph.SetActive(entity, active);
				}
				bool hide = graph.IsHiddenInEditor(entity);
				if (ImGui::MenuItem("Hide in Editor", nullptr, &hide, !scene.IsPhysicsPlaying())) {
					graph.SetHiddenInEditor(entity, hide);
				}
				ImGui::SetItemTooltip("Out of the view while you edit, with everything under it. The game shows it, and it is not saved");
				ImGui::Separator();
				// Prefabs
				const Entity owner = scene.PrefabRootOf(entity);
				const bool isInstance = owner == entity;
				const bool insideInstance = graph.IsValid(owner) && !isInstance;
				if (ImGui::MenuItem(isInstance ? "Save as New Prefab" : "Create Prefab", nullptr, false, !insideInstance)) {
					std::string file, error;
					prefabMessage = scene.CreatePrefab(entity, graph.GetName(entity), file, error) ? "Saved " + file : error;
				}
				ImGui::SetItemTooltip(insideInstance ? "It is part of a prefab instance: unpack that first"
					: "Saves it and everything under it to Prefabs/, and makes it an instance");
				if (isInstance) {
					if (ImGui::MenuItem("Apply to Prefab")) {
						std::string error;
						prefabMessage = scene.ApplyPrefab(entity, error) ? "Applied to the prefab" : error;
					}
					if (ImGui::MenuItem("Revert to Prefab")) {
						std::string error;
						scene.RevertPrefab(entity, "", error);
					}
					if (ImGui::MenuItem("Unpack Prefab")) {
						scene.UnpackPrefab(entity);
					}
				}
				ImGui::Separator();
				if (ImGui::MenuItem("Delete", "Delete")) {
					toDelete = entity;
				}
				ImGui::EndPopup();
			}

			// What it is, faintly after the name
			if (const MeshComponent* mesh = graph.GetRegistry().TryGet<MeshComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("%s%s", MeshComponent::TypeName(mesh->type), mesh->enabled ? "" : " (off)");
			}
			if (const LightComponent* light = graph.GetRegistry().TryGet<LightComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("%s%s", LightComponent::TypeName(light->type), light->enabled ? "" : " (off)");
			}
			if (const WaterComponent* water = graph.GetRegistry().TryGet<WaterComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("Water%s", water->enabled ? "" : " (off)");
			}
			if (const PhysicsComponent* body = graph.GetRegistry().TryGet<PhysicsComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("%s %s%s", PhysicsComponent::MotionName(body->motion), body->trigger ? "trigger" : "body", body->enabled ? "" : " (off)");
			}
			if (const PrefabComponent* link = graph.GetRegistry().TryGet<PrefabComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextColored(PREFAB_COLOR, "[%s]", std::filesystem::path(link->file).stem().stem().string().c_str());
			}
			if (const ScriptComponent* component = graph.GetRegistry().TryGet<ScriptComponent>(entity)) {
				std::string names;
				for (const auto& entry : component->scripts) {
					names += (names.empty() ? "" : ", ") + entry.className;
				}
				ImGui::SameLine();
				ImGui::TextDisabled("%s%s", names.empty() ? "Script" : names.c_str(), component->enabled ? "" : " (off)");
			}
			if (const SoundComponent* sound = graph.GetRegistry().TryGet<SoundComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("%s%s", sound->music ? "Music" : "Sound", sound->enabled ? "" : " (off)");
			}
			if (const CameraComponent* camera = graph.GetRegistry().TryGet<CameraComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("Camera%s", camera->enabled ? "" : " (off)");
			}
			if (const VolumeComponent* volume = graph.GetRegistry().TryGet<VolumeComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("Volume%s", volume->enabled ? "" : " (off)");
			}
			if (const NavAgentComponent* nav = graph.GetRegistry().TryGet<NavAgentComponent>(entity)) {
				ImGui::SameLine();
				ImGui::TextDisabled("Agent%s", nav->enabled ? "" : " (off)");
			}

			// The eye at the start of its row: hides it and everything under it while editing, or shows it again
			{
				const ImVec2 after = ImGui::GetCursorScreenPos();
				const ImVec2 low(eyeLeft, rowTop), high(eyeLeft + EyeWidth(), rowBottom);
				const bool hidden = graph.IsHiddenInEditor(entity), playing = scene.IsPhysicsPlaying();
				bool above = false; // Hidden with something above it
				for (Entity up = graph.GetParent(entity); graph.IsValid(up) && !above; up = graph.GetParent(up)) {
					above = graph.IsHiddenInEditor(up);
				}
				ImGui::SetCursorScreenPos(low);
				ImGui::BeginDisabled(playing);
				if (ImGui::InvisibleButton("##eye", ImVec2(high.x - low.x, std::max(high.y - low.y, 1.0f)))) {
					graph.SetHiddenInEditor(entity, !hidden);
				}
				ImGui::EndDisabled();
				const bool hovered = ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled);
				if (hovered) {
					ImGui::SetTooltip("%s", playing ? "The game shows everything: hide things while it is stopped"
						: hidden ? "Hidden while you edit: click to show it"
						: above ? "Hidden with what it is under" : "Click to hide it while you edit (the game shows it, and it is not saved)");
				}
				const float alpha = playing ? 0.15f : hidden ? 0.95f : hovered ? 0.8f : above ? 0.35f : 0.25f;
				DrawEye(ImGui::GetWindowDrawList(), low, high, hidden || above, ImGui::GetColorU32(ImGuiCol_Text, alpha));
				ImGui::SetCursorScreenPos(after);
			}

			if (open && !leaf) {
				const std::vector<Entity> childList = children; // A copy: the menu above may have changed the graph
				for (Entity child : childList) {
					DrawNode(scene, gizmo, child);
				}
				ImGui::TreePop();
			}

			ImGui::PopID();
			ImGui::PopID();
		}

		void SceneGraphEditor::ApplyPending(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawnPosition) {
			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();

			for (const Move& move : moves) {
				if (graph.IsValid(move.entity)) {
					graph.SetParent(move.entity, move.parent, true, move.index);
				}
			}
			moves.clear();

			for (const ModelDrop& drop : modelDrops) {
				// Under an entity: where it is; a root: in front of the camera
				const bool child = graph.IsValid(drop.parent);
				const glm::vec3 position = child ? glm::vec3(graph.GetWorldMatrix(drop.parent)[3]) : spawnPosition;
				gizmo.Select(scene.AddModel(drop.file, drop.displacement, position, child ? drop.parent : Entity{}));
			}
			modelDrops.clear();

			for (const MaterialDrop& drop : materialDrops) {
				const Entity target = scene.FindMaterialTarget(drop.entity);
				std::string error;
				if (!graph.IsValid(target)) {
					std::cout << "Material: " << graph.GetName(drop.entity) << " takes no materials (only models and spheres do)\n";
				}
				else if (scene.AssignMaterialFile(target, drop.file, -1, error)) {
					gizmo.Select(target);
					std::cout << "Material: " << drop.file << " on " << graph.GetName(target) << "\n";
				}
				else {
					std::cout << "Material: " << error << "\n";
				}
			}
			materialDrops.clear();

			if (create) {
				create = false;
				const bool child = graph.IsValid(createUnder);
				const Entity entity = scene.CreateEmpty(child ? "Empty child" : "Empty", child ? createUnder : Entity{});
				if (!child) {
					Fox::Scene::Transform transform;
					transform.position = spawnPosition;
					graph.SetWorldTransform(entity, transform);
				}
				gizmo.Select(entity);
			}

			if (graph.IsValid(toDuplicate)) {
				gizmo.Select(scene.DuplicateEntity(toDuplicate));
			}
			toDuplicate = {};

			if (graph.IsValid(toDelete)) {
				if (graph.IsAncestorOf(toDelete, gizmo.GetSelected())) {
					gizmo.Select({});
				}
				scene.DestroyEntity(toDelete);
			}
			toDelete = {};
		}

		// --- Inspector ---

		void SceneGraphEditor::DrawInspector(Scene& scene, TransformGizmo& gizmo, bool* open, float uiScale) {
			ForgetLostSelection(scene, gizmo);
			if (!ImGui::Begin("Inspector", open)) {
				ImGui::End();
				return;
			}

			Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();
			const Entity entity = gizmo.GetSelected();
			if (!graph.IsValid(entity)) {
				ImGui::TextDisabled("Select an entity in the Hierarchy or in the view");
				ImGui::End();
				return;
			}

			// Active and name
			bool active = graph.IsActive(entity);
			if (ImGui::Checkbox("##active", &active)) {
				graph.SetActive(entity, active);
			}
			ImGui::SetItemTooltip("Active: off hides it and everything under it");
			ImGui::SameLine();
			if (!nameActive || nameEntity != entity) {
				std::snprintf(nameBuffer, sizeof(nameBuffer), "%s", graph.GetName(entity).c_str());
				nameEntity = entity;
			}
			ImGui::SetNextItemWidth(-1.0f);
			if (ImGui::InputText("##name", nameBuffer, sizeof(nameBuffer))) {
				graph.SetName(entity, nameBuffer);
			}
			nameActive = ImGui::IsItemActive();

			const Entity parent = graph.GetParent(entity);
			ImGui::TextDisabled("Entity %u.%u, %s%s", entity.index, entity.generation,
				graph.IsValid(parent) ? "child of " : "a root", graph.IsValid(parent) ? graph.GetName(parent).c_str() : "");
			const Entity owner = scene.PrefabRootOf(entity);
			if (graph.IsValid(owner) && owner != entity) {
				ImGui::TextColored(PREFAB_PART_COLOR, "Part of the prefab instance %s", graph.GetName(owner).c_str());
				ImGui::SameLine();
				if (ImGui::SmallButton("Select it")) {
					gizmo.Select(owner);
				}
				ImGui::TextDisabled("Changes here are overrides of that instance (Apply in its Prefab section)");
			}
			ImGui::Separator();

			// Its components
			const ComponentEditor* toRemove = nullptr;
			for (const ComponentEditor& editor : COMPONENT_EDITORS) {
				if (!editor.has(scene, entity)) {
					continue;
				}
				ImGui::PushID(editor.name);
				bool keep = true;
				const bool open = editor.closeButton
					// Its own ID: a field inside may have the section's name (Mesh > Mesh)
					? ImGui::CollapsingHeader((std::string(editor.name) + "##section").c_str(), &keep, ImGuiTreeNodeFlags_DefaultOpen)
					: ImGui::CollapsingHeader((std::string(editor.name) + "##section").c_str(), ImGuiTreeNodeFlags_DefaultOpen);
				if (ImGui::BeginPopupContextItem("##component")) {
					if (ImGui::MenuItem("Remove Component")) {
						keep = false;
					}
					ImGui::EndPopup();
				}
				if (open) {
					ImGui::Indent(4.0f * uiScale);
					editor.draw(scene, entity, state);
					ImGui::Unindent(4.0f * uiScale);
					ImGui::Spacing();
				}
				if (!keep) {
					toRemove = &editor;
				}
				ImGui::PopID();
			}
			if (toRemove) {
				toRemove->remove(scene, entity);
			}

			// Add Component
			ImGui::Separator();
			const float width = 200.0f * uiScale;
			ImGui::SetCursorPosX(ImGui::GetCursorPosX() + std::max((ImGui::GetContentRegionAvail().x - width) * 0.5f, 0.0f));
			if (ImGui::Button("Add Component", ImVec2(width, 0.0f))) {
				ImGui::OpenPopup("##add");
			}
			if (ImGui::BeginPopup("##add")) {
				bool any = false;
				for (const ComponentEditor& editor : COMPONENT_EDITORS) {
					if (!editor.has(scene, entity)) {
						editor.addMenu(scene, entity);
						any = true;
					}
				}
				if (!any) {
					ImGui::TextDisabled("It has every kind of component");
				}
				ImGui::EndPopup();
			}

			ImGui::End();
		}
	}
}
