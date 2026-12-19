#include "FoxRenderer.h"

#include <algorithm>

namespace Fox {

	namespace Editor {

		namespace {
			using Fox::Scene::Cutscene;
			using Fox::Scene::CutsceneCameraKey;
			using Fox::Scene::CutsceneEvent;

			bool Text(const char* label, std::string& value) {
				char buffer[512];
				std::snprintf(buffer, sizeof(buffer), "%s", value.c_str());
				if (ImGui::InputText(label, buffer, sizeof(buffer))) {
					value = buffer;
					return true;
				}
				return false;
			}

			// A name typed, or picked from the scene's entities (the button beside it)
			void EntityField(const char* label, std::string& value, const std::vector<std::string>& names) {
				ImGui::PushID(label);
				const float button = ImGui::GetFrameHeight();
				ImGui::SetNextItemWidth(ImGui::CalcItemWidth() - button - ImGui::GetStyle().ItemInnerSpacing.x);
				Text("##name", value);
				ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
				if (ImGui::BeginCombo("##pick", nullptr, ImGuiComboFlags_NoPreview | ImGuiComboFlags_HeightLarge)) {
					if (ImGui::Selectable("(none)", value.empty())) value.clear();
					for (const std::string& name : names) {
						if (ImGui::Selectable(name.c_str(), name == value)) value = name;
					}
					ImGui::EndCombo();
				}
				ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
				ImGui::TextUnformatted(label);
				ImGui::PopID();
			}

			std::vector<std::string> EntityNames(Fox::Scene::RayTracing::MainRayTracingScene& scene) {
				std::vector<std::string> names;
				const auto& graph = scene.GetSceneGraph();
				for (auto entity : graph.DepthFirst()) {
					const std::string& name = graph.GetName(entity);
					if (!name.empty() && std::find(names.begin(), names.end(), name) == names.end()) names.push_back(name);
				}
				return names;
			}

			// An entity's world matrix by name (false: none)
			bool EntityMatrix(Fox::Scene::RayTracing::MainRayTracingScene& scene, const std::string& name, glm::mat4& matrix) {
				if (name.empty()) return false;
				const auto& graph = scene.GetSceneGraph();
				for (auto entity : graph.DepthFirst()) {
					if (graph.GetName(entity) == name) {
						matrix = graph.GetWorldMatrix(entity);
						return true;
					}
				}
				return false;
			}

			// The key made to show what the view shows now (in its entities' frames when it follows or looks at one)
			void KeyFromView(Fox::Scene::RayTracing::MainRayTracingScene& scene, CutsceneCameraKey& key, Fox::Graphics::Vulkan::Camera& camera) {
				const glm::vec3 position = camera.GetPosition();
				glm::mat4 m;
				float distance = 6.0f;
				if (EntityMatrix(scene, key.lookAt, m)) {
					distance = std::max(glm::distance(position, glm::vec3(m[3])), 0.5f);
				}
				const glm::vec3 target = position + camera.GetForward() * distance;
				key.position = EntityMatrix(scene, key.positionEntity, m) ? glm::vec3(glm::inverse(m) * glm::vec4(position, 1.0f)) : position;
				key.target = EntityMatrix(scene, key.lookAt, m) ? target - glm::vec3(m[3]) : target;
				key.fov = glm::degrees(camera.GetFov());
			}

			// In time order, keeping the order of equal times (insertion sort: few items; std::stable_sort cannot take
			// the over-aligned vectors in them)
			template <typename T>
			void SortByTime(std::vector<T>& items) {
				for (size_t i = 1; i < items.size(); i++) {
					for (size_t j = i; j > 0 && items[j].time < items[j - 1].time; j--) {
						std::swap(items[j], items[j - 1]);
					}
				}
			}

			const char* EaseName(CutsceneCameraKey::Ease ease) {
				switch (ease) {
				case CutsceneCameraKey::Ease::Linear: return "Linear";
				case CutsceneCameraKey::Ease::In: return "Ease in";
				case CutsceneCameraKey::Ease::Out: return "Ease out";
				default: return "Smooth";
				}
			}
		}

		bool CutsceneEditor::PreviewAt(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::Graphics::Vulkan::Camera& camera, float time) {
			Cutscene::View view;
			if (!scene.CutsceneViewAt(selected, time, view)) {
				return false;
			}
			camera.SetPosition(view.position);
			camera.SetCameraTarget(view.position + view.forward);
			camera.SetFov(glm::radians(glm::clamp(view.fov, 5.0f, 170.0f)));
			return true;
		}

		bool CutsceneEditor::Draw(Fox::Scene::RayTracing::MainRayTracingScene& scene, Fox::Graphics::Vulkan::Camera& camera, bool* open, float uiScale) {
			bool moved = false;
			if (!ImGui::Begin("Cutscenes", open)) {
				ImGui::End();
				previewing = false;
				return false;
			}
			auto& cutscenes = scene.GetCutscenes();
			if (selected >= static_cast<int>(cutscenes.size())) selected = static_cast<int>(cutscenes.size()) - 1;
			if (selected < 0 && !cutscenes.empty()) selected = 0;

			// --- Which one ---
			if (ImGui::BeginCombo("Cutscene", selected >= 0 ? cutscenes[selected].name.c_str() : "(none)")) {
				for (int i = 0; i < static_cast<int>(cutscenes.size()); i++) {
					ImGui::PushID(i);
					if (ImGui::Selectable(cutscenes[i].name.c_str(), i == selected)) {
						selected = i;
						previewTime = 0.0f;
					}
					ImGui::PopID();
				}
				ImGui::EndCombo();
			}
			if (ImGui::Button("New")) {
				Cutscene cutscene;
				cutscene.name = "Cutscene " + std::to_string(cutscenes.size() + 1);
				cutscenes.push_back(cutscene);
				selected = static_cast<int>(cutscenes.size()) - 1;
				previewTime = 0.0f;
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(selected < 0);
			if (ImGui::Button("Duplicate")) {
				Cutscene copy = cutscenes[selected];
				copy.name += " copy";
				cutscenes.push_back(copy);
				selected = static_cast<int>(cutscenes.size()) - 1;
			}
			ImGui::SameLine();
			if (ImGui::Button("Delete")) {
				if (scene.GetPlayingCutsceneIndex() >= 0) scene.StopCutscene();
				cutscenes.erase(cutscenes.begin() + selected);
				selected = std::min(selected, static_cast<int>(cutscenes.size()) - 1);
			}
			ImGui::EndDisabled();
			if (selected < 0) {
				ImGui::TextWrapped("A cutscene is a timeline of camera shots and events (animations, walks, looks, expressions, sounds, "
					"subtitles, script events) the game plays while the player watches. Scripts play them with Cutscenes.Play(\"name\").");
				ImGui::End();
				return false;
			}
			Cutscene& cutscene = cutscenes[selected];
			const std::vector<std::string> names = EntityNames(scene);

			// --- Playback ---
			ImGui::SeparatorText("Playback");
			if (scene.IsPlaying()) {
				const bool playing = scene.GetPlayingCutsceneIndex() == selected;
				if (ImGui::Button(playing ? "Restart" : "Play")) scene.PlayCutscene(selected);
				ImGui::SameLine();
				ImGui::BeginDisabled(!playing);
				if (ImGui::Button("Skip")) scene.SkipCutscene();
				ImGui::SameLine();
				if (ImGui::Button("Stop")) scene.StopCutscene();
				ImGui::EndDisabled();
				if (playing) {
					ImGui::SameLine();
					ImGui::Text("%.1f / %.1f s", scene.GetCutsceneTime(), cutscene.duration);
				}
			}
			else {
				if (ImGui::Button(previewing ? "Stop preview" : "Preview camera")) {
					previewing = !previewing;
					if (previewing && previewTime >= cutscene.duration) previewTime = 0.0f;
				}
				ImGui::SetItemTooltip("Flies the camera through its keys (edit mode: events happen only when the game plays, F5)");
				if (previewing) {
					previewTime += ImGui::GetIO().DeltaTime;
					if (previewTime >= cutscene.duration) {
						previewTime = cutscene.duration;
						previewing = false;
					}
					moved |= PreviewAt(scene, camera, previewTime);
				}
			}
			if (ImGui::SliderFloat("Time", &previewTime, 0.0f, std::max(cutscene.duration, 0.01f), "%.2f s")) {
				moved |= PreviewAt(scene, camera, previewTime);
			}
			ImGui::SetItemTooltip("Shows where its camera is then; new keys and events are added at this time");

			// --- Settings ---
			if (ImGui::CollapsingHeader("Settings", ImGuiTreeNodeFlags_DefaultOpen)) {
				Text("Name", cutscene.name);
				ImGui::DragFloat("Duration", &cutscene.duration, 0.05f, 0.1f, 600.0f, "%.2f s");
				ImGui::Checkbox("Play on start", &cutscene.playOnStart);
				ImGui::SameLine();
				ImGui::Checkbox("Skippable", &cutscene.skippable);
				ImGui::SetItemTooltip("Space or Enter skips it: what is left happens at once");
				ImGui::Checkbox("Hide game UI", &cutscene.hideUI);
				ImGui::SameLine();
				ImGui::Checkbox("Block input", &cutscene.blockInput);
				ImGui::SetItemTooltip("Scripts see no keys or clicks while it plays");
				ImGui::Checkbox("Letterbox", &cutscene.letterbox);
				if (cutscene.letterbox) {
					ImGui::SameLine();
					ImGui::SetNextItemWidth(120.0f * uiScale);
					ImGui::SliderFloat("##bars", &cutscene.letterboxSize, 0.02f, 0.25f, "bars %.2f");
				}
				ImGui::DragFloatRange2("Fade in / out", &cutscene.fadeIn, &cutscene.fadeOut, 0.01f, 0.0f, 5.0f, "%.2f s", "%.2f s");
			}

			// --- Camera keys ---
			if (ImGui::CollapsingHeader("Camera", ImGuiTreeNodeFlags_DefaultOpen)) {
				if (cutscene.camera.empty()) {
					ImGui::TextDisabled("No keys: the game's camera stays");
				}
				int remove = -1;
				for (int i = 0; i < static_cast<int>(cutscene.camera.size()); i++) {
					CutsceneCameraKey& key = cutscene.camera[i];
					ImGui::PushID(i);
					char title[128];
					std::snprintf(title, sizeof(title), "%.2f s%s%s%s###key", key.time, key.cut ? "  cut" : "",
						key.path.empty() ? "" : "  path", key.lookAt.empty() ? "" : "  look");
					const bool open = ImGui::TreeNode(title);
					ImGui::SameLine(ImGui::GetContentRegionAvail().x - 150.0f * uiScale + ImGui::GetCursorPosX());
					if (ImGui::SmallButton("View")) {
						previewTime = key.time;
						moved |= PreviewAt(scene, camera, key.time + 1e-4f);
					}
					ImGui::SetItemTooltip("Shows the view at this key");
					ImGui::SameLine();
					if (ImGui::SmallButton("Set")) KeyFromView(scene, key, camera);
					ImGui::SetItemTooltip("Takes the view as it is now");
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) remove = i;
					if (open) {
						ImGui::DragFloat("Time", &key.time, 0.01f, 0.0f, cutscene.duration, "%.2f s");
						ImGui::Checkbox("Cut to it", &key.cut);
						ImGui::SameLine();
						if (ImGui::BeginCombo("Ease", EaseName(key.ease))) {
							for (int e = 0; e < 4; e++) {
								const auto ease = static_cast<CutsceneCameraKey::Ease>(e);
								if (ImGui::Selectable(EaseName(ease), ease == key.ease)) key.ease = ease;
							}
							ImGui::EndCombo();
						}
						ImGui::DragFloat3(key.positionEntity.empty() ? "Position" : "Offset (its frame)", &key.position.x, 0.02f);
						EntityField("Follow", key.positionEntity, names);
						ImGui::DragFloat3(key.lookAt.empty() ? "Look at point" : "Look offset", &key.target.x, 0.02f);
						EntityField("Look at", key.lookAt, names);
						ImGui::SliderFloat("FOV", &key.fov, 10.0f, 120.0f, "%.0f deg");
						if (ImGui::BeginCombo("Fly path", key.path.empty() ? "(none)" : key.path.c_str())) {
							if (ImGui::Selectable("(none)", key.path.empty())) key.path.clear();
							for (const auto& path : scene.GetCameraManager().GetPaths()) {
								if (ImGui::Selectable(path.name.c_str(), path.name == key.path)) key.path = path.name;
							}
							ImGui::EndCombo();
						}
						ImGui::SetItemTooltip("From this key on, the camera flies this camera path (Camera Paths window)");
						ImGui::TreePop();
					}
					ImGui::PopID();
				}
				if (remove >= 0) cutscene.camera.erase(cutscene.camera.begin() + remove);
				if (ImGui::Button("Add key from view")) {
					CutsceneCameraKey key;
					key.time = previewTime;
					KeyFromView(scene, key, camera);
					cutscene.camera.push_back(key);
				}
				ImGui::SetItemTooltip("At the time on the slider");
				// Keys stay in time order
				SortByTime(cutscene.camera);
			}

			// --- Events ---
			if (ImGui::CollapsingHeader("Events", ImGuiTreeNodeFlags_DefaultOpen)) {
				int remove = -1;
				for (int i = 0; i < static_cast<int>(cutscene.events.size()); i++) {
					CutsceneEvent& event = cutscene.events[i];
					ImGui::PushID(i);
					char title[256];
					std::snprintf(title, sizeof(title), "%.2f s  %s  %s %s###event", event.time, Fox::Scene::CutsceneEventTypeName(event.type),
						event.entity.c_str(), event.type == CutsceneEvent::Type::Subtitle ? event.target.c_str() : event.name.c_str());
					const bool open = ImGui::TreeNode(title);
					ImGui::SameLine(ImGui::GetContentRegionAvail().x - 30.0f * uiScale + ImGui::GetCursorPosX());
					if (ImGui::SmallButton("x")) remove = i;
					if (open) {
						ImGui::DragFloat("Time", &event.time, 0.01f, 0.0f, cutscene.duration, "%.2f s");
						if (ImGui::BeginCombo("Type", Fox::Scene::CutsceneEventTypeName(event.type))) {
							for (int t = 0; t <= static_cast<int>(CutsceneEvent::Type::Eyes); t++) {
								const auto type = static_cast<CutsceneEvent::Type>(t);
								if (ImGui::Selectable(Fox::Scene::CutsceneEventTypeName(type), type == event.type)) event.type = type;
							}
							ImGui::EndCombo();
						}
						const auto fields = Fox::Scene::CutsceneEventFieldsOf(event.type);
						if (fields.entity) EntityField(event.type == CutsceneEvent::Type::Script ? "Entity (none: all)" : "Entity", event.entity, names);
						if (fields.name) {
							if (event.type == CutsceneEvent::Type::Animation) {
								// The entity's clips to pick from
								Fox::Scene::RayTracing::MainRayTracingScene::AnimatorState state;
								std::vector<std::string> clips;
								for (auto entity : scene.GetSceneGraph().DepthFirst()) {
									if (scene.GetSceneGraph().GetName(entity) == event.entity && scene.GetAnimatorState(entity, state)) {
										clips = state.clips;
										break;
									}
								}
								EntityField(fields.nameLabel, event.name, clips);
							}
							else if (event.type == CutsceneEvent::Type::Morph) {
								std::vector<std::string> targets;
								for (auto entity : scene.GetSceneGraph().DepthFirst()) {
									if (scene.GetSceneGraph().GetName(entity) == event.entity) {
										targets = scene.GetMorphTargetNames(entity);
										break;
									}
								}
								EntityField(fields.nameLabel, event.name, targets);
							}
							else if (event.type == CutsceneEvent::Type::Expression) {
								// The entity's face's expressions (the defaults for its model when it has no face yet)
								std::vector<std::string> expressions;
								for (auto entity : scene.GetSceneGraph().DepthFirst()) {
									if (scene.GetSceneGraph().GetName(entity) != event.entity) continue;
									if (const auto* face = scene.GetSceneGraph().GetRegistry().TryGet<Fox::Scene::FaceComponent>(entity)) {
										for (const auto& pose : face->expressions) expressions.push_back(pose.name);
									}
									else {
										Fox::Scene::FaceComponent defaults;
										Fox::Scene::Faces::MakeDefaults(defaults, scene.GetMorphTargetNames(entity));
										for (const auto& pose : defaults.expressions) expressions.push_back(pose.name);
									}
									break;
								}
								EntityField(fields.nameLabel, event.name, expressions);
							}
							else if (event.type == CutsceneEvent::Type::Talk) {
								char line[512];
								std::snprintf(line, sizeof(line), "%s", event.name.c_str());
								if (ImGui::InputTextMultiline(fields.nameLabel, line, sizeof(line), ImVec2(0.0f, ImGui::GetTextLineHeight() * 3.0f))) event.name = line;
							}
							else {
								Text(fields.nameLabel, event.name);
							}
						}
						if (fields.target) {
							if (event.type == CutsceneEvent::Type::Subtitle || event.type == CutsceneEvent::Type::Talk) Text(fields.targetLabel, event.target);
							else if (event.type == CutsceneEvent::Type::Eyes) {
								// The view too, and nothing (the gaze below)
								std::vector<std::string> lookable = { "Camera" };
								lookable.insert(lookable.end(), names.begin(), names.end());
								EntityField(fields.targetLabel, event.target, lookable);
								ImGui::SetItemTooltip("Empty: the eyes turn to the gaze below");
							}
							else EntityField(fields.targetLabel, event.target, names);
						}
						if (fields.position) {
							ImGui::DragFloat3(event.type == CutsceneEvent::Type::LookAt && !event.target.empty() ? "Offset" : "Position", &event.position.x, 0.02f);
							if (ImGui::SmallButton("Where the view looks")) {
								glm::vec3 hit;
								if (scene.RaycastGround(camera.GetPosition(), camera.GetForward(), hit)) event.position = hit;
							}
							ImGui::SetItemTooltip("The ground point in the middle of the view");
						}
						if (fields.rotation && event.type == CutsceneEvent::Type::Eyes) {
							if (event.target.empty()) {
								float gaze[2] = { event.rotation.y, event.rotation.x };
								if (ImGui::DragFloat2("Gaze", gaze, 0.25f, -40.0f, 40.0f, "%.1f deg")) {
									event.rotation.y = gaze[0];
									event.rotation.x = gaze[1];
								}
								ImGui::SetItemTooltip("Yaw (+: to its left), pitch (+: up), from straight ahead");
							}
						}
						else if (fields.rotation) ImGui::DragFloat3("Rotation", &event.rotation.x, 0.5f, -360.0f, 360.0f, "%.1f deg");
						if (fields.value) ImGui::SliderFloat(event.type == CutsceneEvent::Type::Talk ? "Intensity" : "Weight", &event.value, -1.0f, 2.0f, "%.2f");
						if (fields.duration) {
							ImGui::DragFloat("Duration", &event.duration, 0.01f, 0.0f, 60.0f, "%.2f s");
							if (event.type == CutsceneEvent::Type::Talk) ImGui::SetItemTooltip("0: as long as the line takes at the face's speech rate");
						}
						if (fields.fade) ImGui::DragFloat("Fade", &event.fade, 0.01f, 0.0f, 5.0f, "%.2f s");
						if (fields.loop) {
							int loop = glm::clamp(event.loop, -1, 1) + 1;
							if (ImGui::Combo("Loop", &loop, "Clip's own\0Once\0Repeat\0")) event.loop = loop - 1;
						}
						ImGui::TreePop();
					}
					ImGui::PopID();
				}
				if (remove >= 0) cutscene.events.erase(cutscene.events.begin() + remove);
				if (ImGui::Button("Add event")) {
					CutsceneEvent event;
					event.time = previewTime;
					event.type = CutsceneEvent::Type::Animation;
					cutscene.events.push_back(event);
				}
				ImGui::SameLine();
				if (ImGui::Button("Sort by time")) {
					SortByTime(cutscene.events);
				}
			}
			ImGui::End();
			return moved;
		}
	}
}
