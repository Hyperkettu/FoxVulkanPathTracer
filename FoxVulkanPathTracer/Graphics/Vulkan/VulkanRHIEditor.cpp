// The editor's user interface (edit mode, E key): the menu bar and its commands, the windows it opens, the content
// browser and the status bar. See Editor/EditorShell.h for the frame around the windows.

#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Core/Version.h"
#include "FoxVulkanPathTracer/Graphics/Geometry/Spline.h"

namespace Fox {

	namespace Graphics {

		namespace Vulkan {

			namespace Managers = Fox::Graphics::Managers::Vulkan;

			namespace {
				using Window = Fox::Editor::EditorShell::Window;
				using Fox::Scene::LightComponent;
			}

			void VulkanRHI::RunDeferredCommands() {
				// Menu commands that replace rendering resources run here, between frames
				std::vector<std::function<void()>> commands;
				commands.swap(deferredCommands);
				for (auto& command : commands) {
					command();
				}
			}

			void VulkanRHI::Defer(std::function<void()> command) {
				deferredCommands.push_back(std::move(command));
			}

			void VulkanRHI::BuildEditor() {
				using Scene = Fox::Scene::RayTracing::MainRayTracingScene;
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				Scene& scene = *raytracingScene;
				Fox::Scene::SceneGraph& graph = scene.GetSceneGraph();

				Scene::CameraPose pose;
				pose.position = camera->GetPosition();
				pose.target = camera->GetPosition() + camera->GetForward();
				if (scene.IsPlaying()) {
					pose.position = editorView.position; // Saved with the scene: not the game's view
					pose.target = editorView.position + editorView.forward;
				}

				// New entities stand on the ground in front of the camera
				glm::vec3 forward = camera->GetForward();
				forward.y = 0.0f;
				forward = glm::dot(forward, forward) > 1e-6f ? glm::normalize(forward) : glm::vec3(1.0f, 0.0f, 0.0f);
				glm::vec3 spawn = camera->GetPosition() + forward * 12.0f;
				spawn.y = scene.GetGroundHeightAt(spawn.x, spawn.z);

				// Selecting something shows it in the Inspector
				const auto selected = gizmo.GetSelected();
				if (selected != lastSelection && graph.IsValid(selected)) {
					shell.SetOpen(Window::Inspector, true);
				}
				lastSelection = selected;

				// Shortcuts the menus show (letters stay with the camera and the renderer's keys)
				if (!ImGui::GetIO().WantTextInput) {
					if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_S)) {
						sceneEditor.Save(scene, pose);
					}
					if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_D) && graph.IsValid(selected)) {
						gizmo.Select(scene.DuplicateEntity(selected));
					}
					if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Z)) {
						// With the terrain brush on, its strokes; otherwise the UI moves
						if (!(terrainEditor.IsBrushActive() && terrainEditor.Undo(scene))) {
							Fox::UI::Editing::Undo(scene);
						}
						undoKeyUsed = true;
					}
					if (ImGui::IsKeyChordPressed(ImGuiMod_Ctrl | ImGuiKey_Y)) {
						Fox::UI::Editing::Redo(scene);
					}
				}

				BuildMenus(pose, spawn);
				RunMcpCommands(); // An agent's menu commands (Window > AI Agent (MCP))
				shell.DrawMenuBar(uiScale);

				// --- Windows ---

				if (shell.IsOpen(Window::Hierarchy)) {
					shell.Place(Window::Hierarchy, uiScale);
					sceneGraphEditor.DrawHierarchy(scene, gizmo, spawn, shell.OpenFlag(Window::Hierarchy), uiScale);
				}
				if (shell.IsOpen(Window::Inspector)) {
					shell.Place(Window::Inspector, uiScale);
					sceneGraphEditor.DrawInspector(scene, gizmo, shell.OpenFlag(Window::Inspector), uiScale);
				}
				if (shell.IsOpen(Window::ContentBrowser)) {
					Fox::Editor::ContentBrowser::Actions actions;
					actions.addModel = [&](const std::string& file, bool displacement) {
						// Models carry their own height above the ground plane (e.g. the cabin's foundation)
						glm::vec3 position = spawn;
						position.y = spawn.y - scene.GetEnvironment().groundHeight;
						gizmo.Select(scene.AddModel(file, displacement, position));
						sceneEditor.SetStatus("Loading " + file + "...", false);
					};
					actions.addFont = [&](const std::string& file) {
						gizmo.Select(scene.AddText(glm::vec3(0.0f), Fox::Scene::TextComponent::Space::Screen, Fox::Scene::TextComponent::Style::Flat, false, file));
					};
					actions.openScene = [&](const std::string& file) {
						sceneEditor.AskUnsaved(scene, "Opening " + file, {}, [this, file] { sceneEditor.Open(*raytracingScene, gizmo, file); });
					};
					actions.openMaterial = [&](const std::string& file) {
						materialEditor.Open(file);
						shell.SetOpen(Window::Materials, true);
					};
					shell.Place(Window::ContentBrowser, uiScale);
					contentBrowser.Draw(shell.OpenFlag(Window::ContentBrowser), actions, uiScale);
				}
				if (shell.IsOpen(Window::Environment)) {
					shell.Place(Window::Environment, uiScale);
					sceneEditor.Draw(scene, shell.OpenFlag(Window::Environment), uiScale);
				}
				if (shell.IsOpen(Window::Trees)) {
					shell.Place(Window::Trees, uiScale);
					treeEditor.Draw(scene, gizmo, camera->GetPosition(), camera->GetForward(), shell.OpenFlag(Window::Trees), uiScale);
				}
				if (shell.IsOpen(Window::Camera)) {
					shell.Place(Window::Camera, uiScale);
					if (cameraEditor.Draw(scene.GetCameraManager(), *camera, GizmoView(), shell.OpenFlag(Window::Camera), uiScale)) {
						ResetHistory(); // The camera jumped
					}
				}
				if (shell.IsOpen(Window::Materials)) {
					shell.Place(Window::Materials, uiScale);
					materialEditor.Draw(scene, gizmo, spawn, shell.OpenFlag(Window::Materials), uiScale);
				}
				if (shell.IsOpen(Window::Particles)) {
					shell.Place(Window::Particles, uiScale);
					particleEditor.Draw(scene, gizmo, spawn, shell.OpenFlag(Window::Particles), uiScale);
				}
				if (shell.IsOpen(Window::Cutscenes)) {
					shell.Place(Window::Cutscenes, uiScale);
					if (cutsceneEditor.Draw(scene, *camera, shell.OpenFlag(Window::Cutscenes), uiScale)) {
						ResetHistory(); // The camera jumped
					}
				}
				if (shell.IsOpen(Window::Terrain)) {
					shell.Place(Window::Terrain, uiScale);
					terrainEditor.Draw(scene, GizmoView(), MouseInDisplayPixels(), ImGui::GetIO().WantCaptureMouse, shell.OpenFlag(Window::Terrain), uiScale);
				}
				else {
					terrainEditor.SetBrushActive(false); // The brush shows in its window: no painting without it
				}
				if (shell.IsOpen(Window::Paths)) {
					shell.Place(Window::Paths, uiScale);
					pathEditor.Draw(scene, gizmo, spawn, shell.OpenFlag(Window::Paths), uiScale);
				}
				else {
					pathEditor.SetActive(false); // The tool shows in its window: no clicks without it
				}
				if (shell.IsOpen(Window::MeshPaint)) {
					shell.Place(Window::MeshPaint, uiScale);
					meshPainter.Draw(scene, GizmoView(), shell.OpenFlag(Window::MeshPaint), uiScale);
				}
				else {
					meshPainter.SetActive(false); // The brush shows in its window: no painting without it
				}

				// One brush at a time: turning one on turns the others off
				if (meshPainter.IsActive() && !painterWasActive) {
					terrainEditor.SetBrushActive(false);
					pathEditor.SetActive(false);
				}
				else if (terrainEditor.IsBrushActive() && !terrainBrushWasActive) {
					meshPainter.SetActive(false);
					pathEditor.SetActive(false);
				}
				else if (pathEditor.IsActive() && !pathToolWasActive) {
					meshPainter.SetActive(false);
					terrainEditor.SetBrushActive(false);
				}
				painterWasActive = meshPainter.IsActive();
				terrainBrushWasActive = terrainEditor.IsBrushActive();
				pathToolWasActive = pathEditor.IsActive();
				pathEditor.DrawOverlay(scene, gizmo, GizmoView(), uiScale);

				if (showAgentPaths) {
					DrawAgentPaths();
				}
				DrawFollowerPaths();
				DrawBehaviorOverlay();
				DrawVolumeBounds();
				DrawCullingGrid();
				DrawCameraFrustum();
				DrawPlayToolbar();

				if (shell.IsOpen(Window::Controls)) {
					shell.Place(Window::Controls, uiScale);
					DrawControls();
				}
				if (publishOpen) {
					publisher.Draw(&publishOpen, PublishContext(), uiScale);
				}
				projectWindow.Draw(uiScale);
				if (shell.IsOpen(Window::Plugins)) {
					shell.Place(Window::Plugins, uiScale);
					Fox::Editor::Plugins::Draw(shell.OpenFlag(Window::Plugins), [&](const std::string& id) {
						if (id == Fox::Editor::Plugins::TRELLIS) shell.SetOpen(Window::Trellis, true);
						if (id == Fox::Editor::Plugins::SPEECH) shell.SetOpen(Window::Speech, true);
					}, uiScale);
				}
				if (!Fox::Editor::Plugins::IsEnabled(Fox::Editor::Plugins::TRELLIS)) {
					shell.SetOpen(Window::Trellis, false);
					if (trellis.IsBusy()) trellis.Cancel(); // Turned off while it was making one
				}
				if (shell.IsOpen(Window::Trellis)) {
					shell.Place(Window::Trellis, uiScale);
				}
				// Also when it is closed: what it was making goes on
				trellisWindow.Draw(shell.OpenFlag(Window::Trellis), trellis, [&](const std::string& file) { AddGeneratedModel(file, spawn); },
					[&](const std::string& file) {
						contentBrowser.Refresh();
						sceneEditor.SetStatus("Made " + file, false);
					}, uiScale);
				if (!Fox::Editor::Plugins::IsEnabled(Fox::Editor::Plugins::SPEECH)) {
					shell.SetOpen(Window::Speech, false);
					if (speech.IsBusy()) speech.Cancel();
				}
				if (shell.IsOpen(Window::Speech)) {
					shell.Place(Window::Speech, uiScale);
				}
				speechWindow.Draw(shell.OpenFlag(Window::Speech), speech, scene.GetAudio(), [&](const std::string& file) {
					contentBrowser.Refresh();
					sceneEditor.SetStatus("Saved " + file, false);
				}, uiScale);
				if (shell.IsOpen(Window::Log)) {
					shell.Place(Window::Log, uiScale);
					Fox::Editor::Log::Draw(shell.OpenFlag(Window::Log));
				}
				if (shell.IsOpen(Window::Mcp)) {
					shell.Place(Window::Mcp, uiScale);
					DrawMcpWindow(shell.OpenFlag(Window::Mcp));
				}
				if (shell.IsOpen(Window::Profiler)) {
					shell.Place(Window::Profiler, uiScale);
					DrawProfiler();
				}
				if (shell.IsOpen(Window::Input)) {
					shell.Place(Window::Input, uiScale);
					DrawInputActions();
				}
				else {
					inputCapture = InputCapture{};
				}
				sceneEditor.DrawSaveAs(scene, pose, uiScale);
				sceneEditor.DrawUnsaved(scene, pose, uiScale);

				// A material dragged from the Content Browser onto an object in the view
				HandleViewportMaterialDrop();
				// An entity double-clicked in the Hierarchy: the camera flies to it
				const auto focusEntity = sceneGraphEditor.TakeFocusRequest();
				if (graph.IsValid(focusEntity)) {
					FocusOn(focusEntity);
				}

				// --- Status bar ---
				bool isError = false;
				std::string status = sceneEditor.GetStatus(isError);
				if (status.empty()) {
					status = sceneEditor.GetPath().empty() ? "New scene (not saved yet)" : sceneEditor.GetPath();
				}
				// The project migrated to this engine's version (or not): said for a while after it opens
				bool noticeIsProblem = false;
				const std::string& notice = Fox::Core::Project::Notice(noticeIsProblem);
				static const double firstDrawn = ImGui::GetTime();
				if (!notice.empty() && !isError && ImGui::GetTime() - firstDrawn < 20.0) {
					status = notice;
					isError = noticeIsProblem;
				}
				std::string hint = graph.IsValid(selected) ? graph.GetName(selected) + "   |   " : std::string();
				hint += Fox::Editor::TransformGizmo::ModeName(gizmo.GetMode());
				hint += !raytracingScene->IsPlaying() ? "   |   F5 play"
					: cameraEjected ? "   |   Free camera: W A S D R F fly, right mouse looks  F8 back to the game  F5 stop"
					: "   |   Playing: F5 stop  F6 pause  F7 step  F8 free camera";
				if (graph.IsValid(selected) && graph.GetRegistry().Has<Fox::Scene::NavAgentComponent>(selected)) {
					hint += "   |   Shift+click: send it there";
				}
				hint += "   |   F1 find   Ctrl+Space content   E leave edit mode";
				shell.DrawStatusBar(status, isError, hint, uiScale);
			}

			void VulkanRHI::AddGeneratedModel(const std::string& file, const glm::vec3& spawn) {
				auto& scene = *raytracingScene;
				// Its origin is in its middle: up by what is below that
				glm::vec3 position = spawn;
				position.y -= scene.GetModelBottom(file, false);
				gizmo.Select(scene.AddModel(file, false, position));
				sceneEditor.SetStatus("Added " + file, false);
			}

			Fox::Editor::GamePublisher::Context VulkanRHI::PublishContext() {
				auto& camera = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera();
				Fox::Editor::GamePublisher::Context context;
				context.scene = raytracingScene.get();
				context.cameraPosition = camera->GetPosition();
				context.cameraTarget = camera->GetPosition() + camera->GetForward();
				context.scenePath = sceneEditor.GetPath();
				for (RenderPreset p : { RenderPreset::Auto, RenderPreset::Quality, RenderPreset::Balanced, RenderPreset::Performance,
					RenderPreset::Laptop30, RenderPreset::Laptop25 }) {
					if (p == preset) context.preset = static_cast<int>(context.presets.size());
					context.presets.push_back(PresetName(p));
				}
				context.pipeline = PipelineName(renderPipeline);
				context.textureQuality = Managers::TextureQualityName(textureQuality);
				return context;
			}

			void VulkanRHI::HandleViewportMaterialDrop() {
				const ImGuiPayload* payload = ImGui::GetDragDropPayload();
				const bool dragging = payload && payload->IsDataType(Fox::Editor::ContentBrowser::MATERIAL_PAYLOAD);
				// Over the view: over none of the editor's windows
				const bool overView = !ImGui::IsWindowHovered(ImGuiHoveredFlags_AnyWindow);
				if (!dragging) {
					if (!pickRequested && std::none_of(pickPurposes.begin(), pickPurposes.end(),
						[this](PickPurpose purpose) { return purpose == PickPurpose::MaterialDrop; })) {
						materialHover = {};
					}
					return;
				}
				const auto* material = static_cast<const Fox::Editor::ContentBrowser::MaterialPayload*>(payload->Data);
				if (!overView) {
					materialHover = {};
					return;
				}
				const glm::vec2 mouse = MouseInDisplayPixels();
				if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
					// Dropped: the material goes on what the path tracer sees at that pixel (ReadPickResult)
					dropMaterial = material->file;
					pickRequested = true;
					pickPurpose = PickPurpose::MaterialDrop;
					pickMouse = mouse;
					return;
				}
				// Still dragging: what is under the mouse, a frame or two late
				if (!pickRequested) {
					pickRequested = true;
					pickPurpose = PickPurpose::MaterialHover;
					pickMouse = mouse;
				}
				auto& graph = raytracingScene->GetSceneGraph();
				const std::string label = graph.IsValid(materialHover) ? "Onto " + graph.GetName(materialHover) : "Nothing here takes materials";
				// Above the cursor: the drag's own tooltip is below it
				const ImVec2 at(ImGui::GetMousePos().x + 18.0f, ImGui::GetMousePos().y - 36.0f);
				ImDrawList* draw = ImGui::GetForegroundDrawList();
				const ImVec2 size = ImGui::CalcTextSize(label.c_str());
				draw->AddRectFilled(ImVec2(at.x - 6.0f, at.y - 3.0f), ImVec2(at.x + size.x + 6.0f, at.y + size.y + 3.0f), IM_COL32(20, 24, 32, 220), 4.0f);
				draw->AddText(at, graph.IsValid(materialHover) ? IM_COL32(140, 220, 140, 255) : IM_COL32(230, 150, 120, 255), label.c_str());
			}

			void VulkanRHI::DrawPlayToolbar() {
				// Above the view, in the middle: play / stop, pause, step, speed, game time and which camera
				auto& scene = *raytracingScene;
				const bool playing = scene.IsPlaying();
				const ImGuiViewport* viewport = ImGui::GetMainViewport();
				ImGui::SetNextWindowPos(ImVec2(viewport->WorkPos.x + viewport->WorkSize.x * 0.5f, viewport->WorkPos.y + 4.0f * uiScale),
					ImGuiCond_Always, ImVec2(0.5f, 0.0f));
				ImGui::SetNextWindowBgAlpha(0.85f);
				const ImGuiWindowFlags flags = ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoSavedSettings
					| ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoMove;
				if (!ImGui::Begin("##play", nullptr, flags)) {
					ImGui::End();
					return;
				}
				if (playing) {
					ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.65f, 0.2f, 0.18f, 1.0f));
				}
				if (ImGui::Button(playing ? "Stop" : "Play")) {
					Defer([this] { TogglePlay(); });
				}
				if (playing) {
					ImGui::PopStyleColor();
				}
				ImGui::SetItemTooltip(playing ? "F5: stop; the scene goes back as it was" : "F5: play the game on a copy of the scene");
				ImGui::BeginDisabled(!playing);
				ImGui::SameLine();
				const bool paused = playing && scene.GetClock().paused;
				if (ImGui::Button(paused ? "Resume" : "Pause")) {
					scene.SetPaused(!paused);
				}
				ImGui::SetItemTooltip("F6");
				ImGui::SameLine();
				if (ImGui::Button("Step")) {
					scene.StepFrame();
				}
				ImGui::SetItemTooltip("F7: one frame (1/60 s), paused");
				ImGui::EndDisabled();
				ImGui::SameLine();
				float speed = scene.GetClock().timeScale;
				ImGui::SetNextItemWidth(90.0f * uiScale);
				if (ImGui::SliderFloat("##speed", &speed, 0.0f, 4.0f, "%.2fx", ImGuiSliderFlags_Logarithmic)) {
					scene.SetTimeScale(speed);
				}
				ImGui::SetItemTooltip("Game speed (double click to type)");
				if (playing) {
					const auto& clock = scene.GetClock();
					ImGui::SameLine();
					ImGui::Text("%.1f s  frame %llu", clock.time, static_cast<unsigned long long>(clock.frame));
					ImGui::SameLine();
					const bool hasCamera = static_cast<bool>(scene.FindGameCamera());
					ImGui::BeginDisabled(!hasCamera);
					if (ImGui::Button(LooksThroughGameCamera() ? "Game camera" : "Free camera")) {
						RunKeyCommand(SDL_SCANCODE_F8);
					}
					ImGui::EndDisabled();
					ImGui::SetItemTooltip(hasCamera ? "F8: look through the game's camera, or fly freely (the game gets no keys or mouse then)"
						: "No game camera: Create > Game Camera (an entity with a Camera component)");
				}
				ImGui::End();
			}

			void VulkanRHI::DrawCameraFrustum() {
				// The selected game camera: where it looks and how wide (not while looking through it)
				auto& graph = raytracingScene->GetSceneGraph();
				const auto selected = gizmo.GetSelected();
				const auto* component = graph.IsValid(selected) ? graph.GetRegistry().TryGet<Fox::Scene::CameraComponent>(selected) : nullptr;
				if (!component || LooksThroughGameCamera()) {
					return;
				}
				const glm::mat4 world = graph.GetWorldMatrix(selected);
				const glm::vec3 origin(world[3]);
				const glm::vec3 forward = -glm::normalize(glm::vec3(world[2]));
				const glm::vec3 up = glm::normalize(glm::vec3(world[1]));
				const glm::vec3 right = glm::normalize(glm::vec3(world[0]));
				const float length = 2.0f;
				const float halfHeight = std::tan(glm::radians(component->fov) * 0.5f) * length;
				const float aspect = static_cast<float>(gbuffer->extent.width) / std::max(static_cast<float>(gbuffer->extent.height), 1.0f);
				const float halfWidth = halfHeight * aspect;
				glm::vec3 corners[4] = {
					origin + forward * length - right * halfWidth - up * halfHeight,
					origin + forward * length + right * halfWidth - up * halfHeight,
					origin + forward * length + right * halfWidth + up * halfHeight,
					origin + forward * length - right * halfWidth + up * halfHeight,
				};
				glm::vec2 apex, pixels[4];
				if (!Fox::Editor::TransformGizmo::Project(GizmoView(), origin, apex)) {
					return;
				}
				for (int i = 0; i < 4; i++) {
					if (!Fox::Editor::TransformGizmo::Project(GizmoView(), corners[i], pixels[i])) {
						return;
					}
				}
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				const ImU32 color = IM_COL32(255, 220, 120, 200);
				for (int i = 0; i < 4; i++) {
					draw->AddLine(ImVec2(apex.x, apex.y), ImVec2(pixels[i].x, pixels[i].y), color, 1.2f * uiScale);
					draw->AddLine(ImVec2(pixels[i].x, pixels[i].y), ImVec2(pixels[(i + 1) % 4].x, pixels[(i + 1) % 4].y), color, 1.2f * uiScale);
				}
				// Its up side
				const glm::vec3 top = origin + forward * length + up * halfHeight * 1.4f;
				glm::vec2 topPixel;
				if (Fox::Editor::TransformGizmo::Project(GizmoView(), top, topPixel)) {
					draw->AddTriangleFilled(ImVec2(topPixel.x, topPixel.y), ImVec2(pixels[2].x, pixels[2].y), ImVec2(pixels[3].x, pixels[3].y), IM_COL32(255, 220, 120, 90));
				}
			}

			void VulkanRHI::DrawVolumeBounds() {
				// The selected smoke volume's box, so its extent shows where it is thin
				auto& graph = raytracingScene->GetSceneGraph();
				const auto selected = gizmo.GetSelected();
				const auto* volume = graph.IsValid(selected) ? graph.GetRegistry().TryGet<Fox::Scene::VolumeComponent>(selected) : nullptr;
				// A decal's box too, and which way it projects
				const auto* decal = graph.IsValid(selected) ? graph.GetRegistry().TryGet<Fox::Scene::DecalComponent>(selected) : nullptr;
				if (!volume && !decal) {
					return;
				}
				const glm::mat4 box = graph.GetWorldMatrix(selected) * glm::scale(glm::mat4(1.0f), volume ? volume->size : decal->size);
				if (decal) {
					glm::vec2 from, to;
					if (Fox::Editor::TransformGizmo::Project(GizmoView(), glm::vec3(box * glm::vec4(0.0f, 0.0f, 0.5f, 1.0f)), from)
						&& Fox::Editor::TransformGizmo::Project(GizmoView(), glm::vec3(box * glm::vec4(0.0f, 0.0f, -0.5f, 1.0f)), to)) {
						ImGui::GetBackgroundDrawList()->AddLine(ImVec2(from.x, from.y), ImVec2(to.x, to.y), IM_COL32(255, 170, 60, 200), 2.0f * uiScale);
						ImGui::GetBackgroundDrawList()->AddCircleFilled(ImVec2(to.x, to.y), 4.0f * uiScale, IM_COL32(255, 170, 60, 220));
					}
				}
				glm::vec2 corners[8];
				for (int i = 0; i < 8; i++) {
					const glm::vec3 local((i & 1) ? 0.5f : -0.5f, (i & 2) ? 0.5f : -0.5f, (i & 4) ? 0.5f : -0.5f);
					if (!Fox::Editor::TransformGizmo::Project(GizmoView(), glm::vec3(box * glm::vec4(local, 1.0f)), corners[i])) {
						return;
					}
				}
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				const ImU32 color = decal ? IM_COL32(255, 170, 60, 170) : IM_COL32(200, 200, 255, 160);
				for (int i = 0; i < 8; i++) {
					for (int axis = 1; axis < 8; axis <<= 1) {
						if (!(i & axis)) {
							draw->AddLine(ImVec2(corners[i].x, corners[i].y), ImVec2(corners[i | axis].x, corners[i | axis].y), color, 1.2f * uiScale);
						}
					}
				}
			}

			void VulkanRHI::DrawFrameTimes() {
				auto& scene = *raytracingScene;
				const auto& grid = scene.GetEnvironment().cullingGrid;
				if (!grid.showTimes || !profiler || scene.IsPlaying()) { // (A game shows its own: Scripts/PerformanceHud.cs)
					return;
				}
				const auto& stats = scene.GetGridCullStats();
				const float frame = CpuTime("frame");
				char text[256];
				std::vector<std::pair<std::string, ImU32>> lines;
				const ImU32 bright = IM_COL32(255, 255, 255, 255), soft = IM_COL32(185, 200, 215, 255);
				std::snprintf(text, sizeof(text), "GPU %.1f ms    CPU %.1f ms    frame %.1f ms (%.0f fps)", profiler->GetFrameMilliseconds(), CpuTime(""),
					frame, frame > 0.0f ? 1000.0f / frame : 0.0f);
				lines.emplace_back(text, bright);
				// The GPU's sections that take something, a few to a line
				std::string row = "GPU:";
				int inRow = 0;
				for (const auto& [name, milliseconds] : profiler->GetSections()) {
					if (milliseconds < 0.05f) continue;
					if (inRow == 5) {
						lines.emplace_back(row, soft);
						row = "    ";
						inRow = 0;
					}
					std::snprintf(text, sizeof(text), "%s %s %.1f", inRow > 0 ? " |" : "", name.c_str(), milliseconds);
					row += text;
					inRow++;
				}
				if (inRow > 0) lines.emplace_back(row, soft);
				std::snprintf(text, sizeof(text), "CPU: scene update %.1f | record %.1f | editor %.1f | grid culling %.2f", CpuTime("scene update"), CpuTime("record"),
					CpuTime("ui"), stats.milliseconds);
				lines.emplace_back(text, soft);
				if (grid.enabled) {
					std::snprintf(text, sizeof(text), "Grid: %u of %u cells, %u instances in, %u out", stats.activeCells, stats.cells, stats.keptInstances, stats.culledInstances);
					lines.emplace_back(text, IM_COL32(130, 235, 160, 255));
				}
				else {
					lines.emplace_back("Grid culling off: " + std::to_string(scene.GetInstanceCount()) + " instances in", IM_COL32(245, 190, 110, 255));
				}
				// Under the play toolbar, in the middle
				ImVec2 size(0.0f, 0.0f);
				const float step = ImGui::GetTextLineHeightWithSpacing();
				for (const auto& [line, color] : lines) size.x = std::max(size.x, ImGui::CalcTextSize(line.c_str()).x);
				size.y = step * lines.size();
				const ImGuiViewport* viewport = ImGui::GetMainViewport();
				const ImVec2 at(viewport->WorkPos.x + (viewport->WorkSize.x - size.x) * 0.5f, viewport->WorkPos.y + (editMode ? 48.0f : 14.0f) * uiScale);
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				const float pad = 8.0f * uiScale;
				draw->AddRectFilled(ImVec2(at.x - pad, at.y - pad * 0.6f), ImVec2(at.x + size.x + pad, at.y + size.y + pad * 0.4f), IM_COL32(12, 16, 22, 185), 5.0f * uiScale);
				for (size_t i = 0; i < lines.size(); i++) {
					draw->AddText(ImVec2(at.x, at.y + step * i), lines[i].second, lines[i].first.c_str());
				}
			}

			void VulkanRHI::DrawCullingGrid() {
				auto& scene = *raytracingScene;
				const auto& grid = scene.GetEnvironment().cullingGrid;
				if (!grid.show) {
					return;
				}
				const int columns = std::clamp(grid.columns, 1, 4096);
				const int rows = std::clamp(grid.rows, 1, 4096);
				const glm::vec2 cell(std::max(grid.cellSizeX, 0.5f), std::max(grid.cellSizeZ, 0.5f));
				const glm::vec2 origin(grid.originX, grid.originZ);
				const std::vector<uint8_t>& active = scene.GetActiveCells();
				const bool hasActive = grid.enabled && active.size() == static_cast<size_t>(columns) * rows;

				// The cells around the camera only (a big grid would be thousands of lines)
				const glm::vec3 eye = Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera()->GetPosition();
				const int reach = 48;
				const int cx = static_cast<int>(std::floor((eye.x - origin.x) / cell.x));
				const int cz = static_cast<int>(std::floor((eye.z - origin.y) / cell.y));
				const int x0 = std::clamp(cx - reach, 0, columns), x1 = std::clamp(cx + reach + 1, 0, columns);
				const int z0 = std::clamp(cz - reach, 0, rows), z1 = std::clamp(cz + reach + 1, 0, rows);
				if (x0 >= x1 || z0 >= z1) {
					return;
				}
				const auto view = GizmoView();
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				auto ground = [&](float x, float z) { return glm::vec3(x, scene.GetGroundHeightAt(x, z) + 0.12f, z); };
				// The corners' heights once
				const int nx = x1 - x0 + 1, nz = z1 - z0 + 1;
				std::vector<glm::vec2> pixels(static_cast<size_t>(nx) * nz);
				std::vector<uint8_t> shown(pixels.size(), 0);
				for (int j = 0; j < nz; j++) {
					for (int i = 0; i < nx; i++) {
						const glm::vec2 at = origin + glm::vec2(x0 + i, z0 + j) * cell;
						shown[static_cast<size_t>(j) * nx + i] = Fox::Editor::TransformGizmo::Project(view, ground(at.x, at.y), pixels[static_cast<size_t>(j) * nx + i]) ? 1 : 0;
					}
				}
				// Cells in use: filled (seen green, margin yellow)
				if (hasActive) {
					for (int z = z0; z < z1; z++) {
						for (int x = x0; x < x1; x++) {
							const uint8_t state = active[static_cast<size_t>(z) * columns + x];
							if (!state) continue;
							const size_t a = static_cast<size_t>(z - z0) * nx + (x - x0), b = a + 1, c = a + nx + 1, d = a + nx;
							if (!shown[a] || !shown[b] || !shown[c] || !shown[d]) continue;
							draw->AddQuadFilled(ImVec2(pixels[a].x, pixels[a].y), ImVec2(pixels[b].x, pixels[b].y), ImVec2(pixels[c].x, pixels[c].y),
								ImVec2(pixels[d].x, pixels[d].y), state == 1 ? IM_COL32(80, 230, 120, 45) : IM_COL32(240, 210, 80, 40));
						}
					}
				}
				// The lines, along the ground in pieces of at most 4 m so they follow it
				const ImU32 lineColor = grid.enabled ? IM_COL32(120, 220, 255, 110) : IM_COL32(200, 200, 200, 80);
				const ImU32 edgeColor = IM_COL32(120, 220, 255, 220);
				auto groundLine = [&](glm::vec2 from, glm::vec2 to, ImU32 color, float width) {
					const int pieces = std::clamp(static_cast<int>(glm::distance(from, to) / 4.0f), 1, 16);
					glm::vec2 previous;
					bool hasPrevious = false;
					for (int k = 0; k <= pieces; k++) {
						const glm::vec2 p = glm::mix(from, to, static_cast<float>(k) / pieces);
						glm::vec2 pixel;
						const bool ok = Fox::Editor::TransformGizmo::Project(view, ground(p.x, p.y), pixel);
						if (ok && hasPrevious) {
							draw->AddLine(ImVec2(previous.x, previous.y), ImVec2(pixel.x, pixel.y), color, width);
						}
						previous = pixel;
						hasPrevious = ok;
					}
				};
				for (int x = x0; x <= x1; x++) {
					const bool border = x == 0 || x == columns;
					groundLine(origin + glm::vec2(x, z0) * cell, origin + glm::vec2(x, z1) * cell, border ? edgeColor : lineColor, (border ? 2.5f : 1.0f) * uiScale);
				}
				for (int z = z0; z <= z1; z++) {
					const bool border = z == 0 || z == rows;
					groundLine(origin + glm::vec2(x0, z) * cell, origin + glm::vec2(x1, z) * cell, border ? edgeColor : lineColor, (border ? 2.5f : 1.0f) * uiScale);
				}
			}

			void VulkanRHI::DrawBehaviorOverlay() {
				// Behaviour trees: the action each NPC is doing, over its head (all while playing with agent paths shown,
				// else the selected one), and the selected one's patrol routes
				auto& scene = *raytracingScene;
				auto& graph = scene.GetSceneGraph();
				const auto selected = gizmo.GetSelected();
				const auto view = GizmoView();
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				const bool playing = scene.IsPlaying();
				graph.GetRegistry().Each<Fox::Scene::BehaviorTreeComponent>([&](Fox::ECS::Entity entity, Fox::Scene::BehaviorTreeComponent& tree) {
					if (!graph.IsActiveInHierarchy(entity)) return;
					const bool isSelected = entity == selected;
					if (!isSelected && !(playing && showAgentPaths)) return;
					const glm::vec3 position(graph.GetWorldMatrix(entity)[3]);
					if (isSelected) {
						// Patrol routes, from every Patrol node
						std::vector<const Fox::Scene::BehaviorNode*> stack{ &tree.root };
						while (!stack.empty()) {
							const Fox::Scene::BehaviorNode* node = stack.back();
							stack.pop_back();
							for (const auto& child : node->children) stack.push_back(&child);
							if (node->type != Fox::Scene::BehaviorNode::Type::Patrol || node->points.empty()) continue;
							std::vector<ImVec2> line;
							for (size_t i = 0; i <= node->points.size(); i++) {
								if (i == node->points.size() && node->flag) break;
								const glm::vec3& p = node->points[i % node->points.size()];
								glm::vec2 pixel;
								if (!Fox::Editor::TransformGizmo::Project(view, p, pixel)) { line.clear(); continue; }
								line.emplace_back(pixel.x, pixel.y);
								if (i < node->points.size()) {
									draw->AddCircleFilled(ImVec2(pixel.x, pixel.y), 4.0f * uiScale, IM_COL32(120, 220, 255, 230));
									char number[8];
									std::snprintf(number, sizeof(number), "%zu", i + 1);
									draw->AddText(ImVec2(pixel.x + 6.0f * uiScale, pixel.y - 8.0f * uiScale), IM_COL32(120, 220, 255, 230), number);
								}
							}
							if (line.size() > 1) draw->AddPolyline(line.data(), static_cast<int>(line.size()), IM_COL32(120, 220, 255, 170), ImDrawFlags_None, 1.5f * uiScale);
						}
					}
					if (!playing || tree.active.empty()) return;
					glm::vec2 pixel;
					if (!Fox::Editor::TransformGizmo::Project(view, position + glm::vec3(0.0f, tree.eyeHeight + 0.5f, 0.0f), pixel)) return;
					const ImVec2 size = ImGui::CalcTextSize(tree.active.c_str());
					const ImVec2 at(pixel.x - size.x * 0.5f, pixel.y - size.y);
					draw->AddRectFilled(ImVec2(at.x - 4.0f, at.y - 2.0f), ImVec2(at.x + size.x + 4.0f, at.y + size.y + 2.0f), IM_COL32(0, 0, 0, 150), 4.0f);
					draw->AddText(at, IM_COL32(255, 240, 120, 255), tree.active.c_str());
				});
			}

			void VulkanRHI::DrawFollowerPaths() {
				// The selected entity's path (PathFollowerComponent): the spline through its points, and the points
				auto& scene = *raytracingScene;
				auto& graph = scene.GetSceneGraph();
				const auto selected = gizmo.GetSelected();
				if (selected.IsNull() || !graph.IsValid(selected)) return;
				const Fox::Scene::PathFollowerComponent* path = graph.GetRegistry().TryGet<Fox::Scene::PathFollowerComponent>(selected);
				if (!path || path->points.size() < 2) return;
				const auto view = GizmoView();
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				const ImU32 color = path->enabled ? IM_COL32(255, 205, 80, 220) : IM_COL32(160, 160, 160, 160);
				const float width = 2.0f * uiScale;
				const int n = static_cast<int>(path->points.size());
				const int segments = path->closed ? n : n - 1;
				auto at = [&](int i) {
					if (path->closed) return path->points[((i % n) + n) % n];
					if (i < 0) return path->points[0] * 2.0f - path->points[1];
					if (i >= n) return path->points[n - 1] * 2.0f - path->points[n - 2];
					return path->points[i];
				};
				std::vector<ImVec2> line;
				auto flush = [&] {
					if (line.size() > 1) draw->AddPolyline(line.data(), static_cast<int>(line.size()), color, ImDrawFlags_None, width);
					line.clear();
				};
				for (int s = 0; s < segments; s++) {
					for (int k = (s == 0 ? 0 : 1); k <= 16; k++) {
						glm::vec3 p = Fox::Graphics::Geometry::CatmullRom(at(s - 1), at(s), at(s + 1), at(s + 2), k / 16.0f);
						if (path->followGround) p.y = scene.GetGroundHeightAt(p.x, p.z) + path->height;
						glm::vec2 pixel;
						if (Fox::Editor::TransformGizmo::Project(view, p, pixel)) line.emplace_back(pixel.x, pixel.y);
						else flush();
					}
				}
				flush();
				for (int i = 0; i < n; i++) {
					glm::vec2 pixel;
					if (Fox::Editor::TransformGizmo::Project(view, path->points[i], pixel)) {
						draw->AddCircleFilled(ImVec2(pixel.x, pixel.y), (i == 0 ? 5.0f : 3.5f) * uiScale, color);
					}
				}
			}

			void VulkanRHI::DrawAgentPaths() {
				// Every agent's way: its path along the ground, the waypoint it walks to, and its target
				auto& scene = *raytracingScene;
				auto& graph = scene.GetSceneGraph();
				const auto view = GizmoView();
				const auto selected = gizmo.GetSelected();
				ImDrawList* draw = ImGui::GetBackgroundDrawList();
				graph.GetRegistry().Each<Fox::Scene::NavAgentComponent>([&](Fox::ECS::Entity entity, Fox::Scene::NavAgentComponent& nav) {
					if (!nav.enabled || !nav.hasTarget || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					const bool isSelected = entity == selected;

					// Around the selected agent: the cells it may not stand on (obstacles grown by its radius, slopes
					// too steep to stand on are not marked: they block only steps between cells)
					if (isSelected && nav.grid) {
						const auto& grid = *nav.grid;
						const glm::vec3 at(graph.GetWorldMatrix(entity)[3]);
						const float reach = 15.0f;
						int c0, r0, c1, r1;
						grid.CellAt(at.x - reach, at.z - reach, c0, r0);
						grid.CellAt(at.x + reach, at.z + reach, c1, r1);
						c0 = std::max(c0, 0);
						r0 = std::max(r0, 0);
						c1 = std::min(c1, grid.Columns() - 1);
						r1 = std::min(r1, grid.Rows() - 1);
						for (int r = r0; r <= r1; r++) {
							for (int c = c0; c <= c1; c++) {
								if (!grid.IsBlocked(c, r)) {
									continue;
								}
								const glm::vec2 p = grid.CellCentre(c, r);
								glm::vec2 pixel;
								if (Fox::Editor::TransformGizmo::Project(view, glm::vec3(p.x, grid.Height(c, r) + 0.05f, p.y), pixel)) {
									draw->AddCircleFilled(ImVec2(pixel.x, pixel.y), 1.6f * uiScale, IM_COL32(255, 70, 60, 150), 6);
								}
							}
						}
					}

					const ImU32 color = !nav.reachable ? IM_COL32(255, 150, 70, isSelected ? 240 : 140)
						: IM_COL32(90, 220, 255, isSelected ? 240 : 140);
					const float width = (isSelected ? 2.5f : 1.5f) * uiScale;

					// Along the ground (split into short pieces, so it follows the terrain), from where it is now
					std::vector<glm::vec3> way;
					if (scene.IsPhysicsPlaying() && nav.next < nav.path.size()) {
						way.push_back(glm::vec3(graph.GetWorldMatrix(entity)[3]));
						way.insert(way.end(), nav.path.begin() + nav.next, nav.path.end());
					}
					else if (!scene.IsPhysicsPlaying()) {
						way = nav.path;
					}
					std::vector<ImVec2> points;
					auto flush = [&] {
						if (points.size() > 1) {
							draw->AddPolyline(points.data(), static_cast<int>(points.size()), color, ImDrawFlags_None, width);
						}
						points.clear();
					};
					for (size_t i = 0; i + 1 < way.size(); i++) {
						const glm::vec3 a = way[i], b = way[i + 1];
						const int pieces = std::max(1, static_cast<int>(glm::distance(glm::vec2(a.x, a.z), glm::vec2(b.x, b.z)) / 0.5f));
						for (int k = (i == 0 ? 0 : 1); k <= pieces; k++) {
							glm::vec3 p = glm::mix(a, b, static_cast<float>(k) / pieces);
							p.y = scene.GetGroundHeightAt(p.x, p.z) + 0.08f;
							glm::vec2 pixel;
							if (Fox::Editor::TransformGizmo::Project(view, p, pixel)) {
								points.emplace_back(pixel.x, pixel.y);
							}
							else {
								flush();
							}
						}
					}
					flush();
					// Turns
					for (size_t i = 1; i + 1 < way.size(); i++) {
						glm::vec3 p = way[i];
						p.y = scene.GetGroundHeightAt(p.x, p.z) + 0.08f;
						glm::vec2 pixel;
						if (Fox::Editor::TransformGizmo::Project(view, p, pixel)) {
							draw->AddCircleFilled(ImVec2(pixel.x, pixel.y), 2.5f * uiScale, color);
						}
					}
					// The target: a ring on the ground
					const int segments = 24;
					ImVec2 ring[segments];
					int count = 0;
					for (int i = 0; i < segments; i++) {
						const float angle = glm::two_pi<float>() * i / segments;
						glm::vec3 p = nav.target + glm::vec3(std::cos(angle), 0.0f, std::sin(angle)) * 0.4f;
						p.y = scene.GetGroundHeightAt(p.x, p.z) + 0.08f;
						glm::vec2 pixel;
						if (!Fox::Editor::TransformGizmo::Project(view, p, pixel)) {
							count = 0;
							break;
						}
						ring[count++] = ImVec2(pixel.x, pixel.y);
					}
					if (count > 2) {
						draw->AddPolyline(ring, count, color, ImDrawFlags_Closed, width);
					}
				});
			}

			void VulkanRHI::BuildMenus(const Fox::Scene::RayTracing::MainRayTracingScene::CameraPose& pose, const glm::vec3& spawn) {
				using Mode = Fox::Editor::TransformGizmo::Mode;
				auto& scene = *raytracingScene;
				auto& graph = scene.GetSceneGraph();
				const auto selected = gizmo.GetSelected();
				const bool hasSelection = graph.IsValid(selected);
				auto& shell = this->shell;

				shell.BeginFrame();

				// --- File ---
				shell.Add("File/New Scene", [this, &scene] {
					sceneEditor.AskUnsaved(scene, "A new scene", {}, [this] { sceneEditor.NewScene(*raytracingScene, gizmo); });
				}, "", true, -1, "clear empty");
				shell.Add("File/Open Scene...", [&] {
					contentBrowser.ShowFolder("Scenes");
					shell.SetOpen(Window::ContentBrowser, true);
				}, "", true, -1, "load file json");
				shell.Add("File/Save Scene", [&scene, pose, this] { sceneEditor.Save(scene, pose); }, "Ctrl+S", true, -1,
					sceneEditor.GetPath());
				shell.Add("File/Save Scene As...", [&] { sceneEditor.RequestSaveAs(); }, "", true, -1, "file path");
				shell.Separator("File");
				shell.Add("File/Publish Game...", [this] { publishOpen = true; }, "", true, -1, "export build standalone release ship game exe");
				shell.Separator("File");
				// Projects: a game's own folder (Core/Project.h); opening one starts the editor again on it
				shell.Add("File/New Project...", [this] { projectWindow.ShowNew(); }, "", true, -1, "create game folder repository git");
				shell.Add("File/Open Project...", [this] { projectWindow.ShowOpen(); }, "", true, -1, "switch game folder repository");
				for (const std::filesystem::path& recent : Fox::Core::Project::Recent()) {
					if (recent == Fox::Core::Project::ProjectRoot()) continue;
					std::string label = recent == Fox::Core::Project::EngineRoot() ? std::string("Fox Engine (samples)") : recent.filename().string();
					std::replace(label.begin(), label.end(), '/', '-');
					shell.Add("File/Open Recent/" + label, [recent] {
						std::string message;
						if (!Fox::Editor::ProjectWindow::Switch(recent, message)) std::cout << "Project: " << message << "\n";
					}, "", true, -1, recent.string());
				}
				shell.Separator("File");
				shell.Add("File/Quit", [] {
					SDL_Event quit{};
					quit.type = SDL_QUIT;
					SDL_PushEvent(&quit);
				}, "Esc", true, -1, "exit close");

				// --- Edit ---
				// (Commands run later this frame, from the menu bar: what they need is captured by value or lives on)
				shell.Add("Edit/Undo UI Move", [&scene] { Fox::UI::Editing::Undo(scene); }, "Ctrl+Z", Fox::UI::Editing::CanUndo(), -1, "sprite text drag back");
				shell.Add("Edit/Redo UI Move", [&scene] { Fox::UI::Editing::Redo(scene); }, "Ctrl+Y", Fox::UI::Editing::CanRedo(), -1, "sprite text drag again");
				shell.Add("Edit/Move UI with Mouse", [] { Fox::UI::Editing::enabled = !Fox::UI::Editing::enabled; }, "", true, Fox::UI::Editing::enabled ? 1 : 0,
					"sprite text drag select click");
				shell.Separator("Edit");
				shell.Add("Edit/Duplicate", [this, &scene, selected] { gizmo.Select(scene.DuplicateEntity(selected)); }, "Ctrl+D", hasSelection, -1, "copy entity");
				shell.Add("Edit/Delete", [&] { RunKeyCommand(SDL_SCANCODE_DELETE); }, "Delete", hasSelection, -1, "remove entity");
				shell.Add("Edit/Deselect", [&] { gizmo.Select({}); }, "", hasSelection, -1, "selection");
				{
					const auto owner = hasSelection ? scene.PrefabRootOf(selected) : Fox::ECS::Entity{};
					const bool isInstance = hasSelection && owner == selected;
					shell.Add("Edit/Prefab/Create Prefab", [&scene, selected] {
						std::string file, error;
						if (!scene.CreatePrefab(selected, scene.GetSceneGraph().GetName(selected), file, error)) {
							std::cout << "Prefab: " << error << "\n";
						}
					}, "", hasSelection && (!graph.IsValid(owner) || isInstance), -1, "prefab save template reusable");
					shell.Add("Edit/Prefab/Apply to Prefab", [&scene, selected] {
						std::string error;
						if (!scene.ApplyPrefab(selected, error)) std::cout << "Prefab: " << error << "\n";
					}, "", isInstance, -1, "prefab update all instances");
					shell.Add("Edit/Prefab/Revert to Prefab", [&scene, selected] {
						std::string error;
						scene.RevertPrefab(selected, "", error);
					}, "", isInstance, -1, "prefab overrides reset");
					shell.Add("Edit/Prefab/Unpack Prefab", [&scene, selected] { scene.UnpackPrefab(selected); }, "", isInstance, -1, "prefab unlink");
				}
				shell.Add("Edit/Duplicate as Instance", [this, &scene, selected] { gizmo.Select(scene.DuplicateEntity(selected, true)); }, "",
					hasSelection, -1, "copy tree instance shared");
				shell.Add("Edit/Drop to Ground", [this, &scene, selected] { Fox::Editor::MeshPainter::DropToGround(scene, selected); }, "",
					hasSelection, -1, "snap floor terrain height");
				shell.Separator("Edit");
				shell.Add("Edit/Move Tool", [&] { RunKeyCommand(SDL_SCANCODE_Z); }, "Z", true, gizmo.GetMode() == Mode::Translate, "gizmo translate");
				shell.Add("Edit/Rotate Tool", [&] { RunKeyCommand(SDL_SCANCODE_X); }, "X", true, gizmo.GetMode() == Mode::Rotate, "gizmo turn");
				shell.Add("Edit/Scale Tool", [&] { RunKeyCommand(SDL_SCANCODE_C); }, "C", true, gizmo.GetMode() == Mode::Scale, "gizmo size");
				shell.Separator("Edit");
				shell.Add("Edit/Mesh Paint/Brush On", [&] { RunKeyCommand(SDL_SCANCODE_M); }, "M", true, meshPainter.IsActive() ? 1 : 0,
					"paint scatter foliage forest trees models");
				shell.Add("Edit/Mesh Paint/Mesh Paint Window", [&shell] { shell.SetOpen(Window::MeshPaint, true); }, "", true, -1, "paint scatter");
				shell.Add("Edit/Terrain Brush/Brush On", [&] {
					shell.SetOpen(Window::Terrain, true);
					RunKeyCommand(SDL_SCANCODE_B);
				}, "B", scene.GetEnvironment().terrain, terrainEditor.IsBrushActive(), "sculpt paint terrain");
				shell.Add("Edit/Terrain Brush/Undo Stroke", [&] { terrainEditor.Undo(scene); }, "Ctrl+Z", terrainEditor.CanUndo(scene), -1,
					"terrain undo sculpt paint bake back");
				shell.Add("Edit/Terrain Brush/Bigger Brush", [&] { RunKeyCommand(SDL_SCANCODE_RIGHTBRACKET); }, "]", true, -1, "terrain radius");
				shell.Add("Edit/Terrain Brush/Smaller Brush", [&] { RunKeyCommand(SDL_SCANCODE_LEFTBRACKET); }, "[", true, -1, "terrain radius");
				shell.Add("Edit/Paths/Edit Points", [&] {
					shell.SetOpen(Window::Paths, true);
					pathEditor.SetActive(!pathEditor.IsActive());
				}, "", scene.IsTerrainPlaced(), pathEditor.IsActive() ? 1 : 0, "road trail path draw points spline terrain");
				shell.Add("Edit/Paths/New Path", [&] {
					shell.SetOpen(Window::Paths, true);
					gizmo.Select(Fox::Editor::PathEditor::NewPath(scene, spawn));
					pathEditor.SetActive(true);
				}, "", scene.IsTerrainPlaced(), -1, "road trail path create");
				shell.Add("Edit/Paths/Generate Route", [&] { pathEditor.Generate(scene, gizmo); }, "",
					Fox::Editor::PathEditor::Selected(scene, gizmo) != nullptr, -1, "road trail path route a* pathfinding terrain");
				shell.Add("Edit/Paths/Apply to Terrain", [&] { pathEditor.Apply(scene, gizmo); }, "",
					Fox::Editor::PathEditor::Selected(scene, gizmo) != nullptr, -1, "road trail path flatten paint carve terrain");
				shell.Separator("Edit");
				shell.Add("Edit/Leave Edit Mode", [&] { SetEditMode(false); }, "E", true, -1, "play exit");

				// --- Create ---
				shell.Add("Create/Empty", [&] {
					const auto entity = scene.CreateEmpty("Empty");
					Fox::Scene::Transform transform;
					transform.position = spawn;
					graph.SetWorldTransform(entity, transform);
					gizmo.Select(entity);
				}, "", true, -1, "entity group");
				shell.Add("Create/Empty Child", [this, &scene, selected] { gizmo.Select(scene.CreateEmpty("Empty child", selected)); }, "", hasSelection, -1, "entity group");
				shell.Separator("Create");
				shell.Add("Create/Model...", [&] {
					contentBrowser.ShowFolder("Models");
					shell.SetOpen(Window::ContentBrowser, true);
				}, "", true, -1, "gltf glb mesh content");
				if (Fox::Editor::Plugins::IsEnabled(Fox::Editor::Plugins::TRELLIS)) {
					shell.Add("Create/Generate 3D Model...", [&] { shell.SetOpen(Window::Trellis, true); }, "", true, -1, "trellis ai text image to 3d glb mesh");
				}
				for (int i = 0; i < Fox::Editor::SceneEditor::SPHERE_PRESET_COUNT; i++) {
					shell.Add(std::string("Create/Sphere/") + Fox::Editor::SceneEditor::SPHERE_PRESETS[i], [&, i] {
						gizmo.Select(scene.AddSphereObject(spawn + glm::vec3(0.0f, 1.0f, 0.0f), 1.0f, Fox::Editor::SceneEditor::SpherePreset(i)));
					}, "", true, -1, "ball mesh");
				}
				for (Fox::Scene::MeshComponent::Type shape : { Fox::Scene::MeshComponent::Type::Cube, Fox::Scene::MeshComponent::Type::Plane,
					Fox::Scene::MeshComponent::Type::Cylinder, Fox::Scene::MeshComponent::Type::Cone }) {
					shell.Add(std::string("Create/") + Fox::Scene::MeshComponent::TypeName(shape), [&, shape] {
						gizmo.Select(Fox::Editor::SceneEditor::AddShapeOnGround(scene, shape, spawn));
					}, "", true, -1, "shape mesh primitive box cuboid cylinder cone plane floor wall");
				}
				shell.Add("Create/Tree", [&] { gizmo.Select(scene.AddTree(spawn)); }, "", true, -1, "plant mesh");
				using ParticleEffect = Fox::Scene::ParticleComponent::Effect;
				shell.Add("Create/Effects/Fire", [&] { gizmo.Select(scene.AddParticles(spawn, ParticleEffect::Fire)); }, "", true, -1,
					"particles flames campfire burning");
				shell.Add("Create/Effects/Magic", [&] { gizmo.Select(scene.AddParticles(spawn + glm::vec3(0.0f, 0.2f, 0.0f), ParticleEffect::Magic)); }, "", true, -1,
					"particles sparks glow spell swirl");
				shell.Add("Create/Effects/Rain", [&] { gizmo.Select(scene.AddParticles(spawn, ParticleEffect::Rain)); }, "", true, -1,
					"weather rain storm drops wet shower");
				shell.Add("Create/Effects/Sparks", [&] { gizmo.Select(scene.AddParticles(spawn + glm::vec3(0.0f, 1.5f, 0.0f), ParticleEffect::Sparks)); }, "", true, -1,
					"particles sparks bursts electric welding flashes light emitting");
				shell.Add("Create/Effects/Magic Orbs", [&] { gizmo.Select(scene.AddParticles(spawn, ParticleEffect::Orbs)); }, "", true, -1,
					"particles orbs wisps fairy lights fireflies enchanted glow");
				shell.Add("Create/Effects/Falling Leaves", [&] { gizmo.Select(scene.AddParticles(spawn, ParticleEffect::Leaves)); }, "", true, -1,
					"particles leaves autumn wind flying");
				// The rest of the effect library (the Particle Editor has them all, and the effect files)
				for (const Fox::Scene::Particles::Effect& effect : Fox::Scene::Particles::BuiltIn()) {
					static const std::set<std::string> classic = { "Fire", "Magic", "Rain", "Sparks", "Magic orbs", "Falling leaves" };
					if (classic.count(effect.name)) {
						continue;
					}
					const Fox::Scene::Particles::Effect* chosen = &effect;
					shell.Add("Create/Effects/" + effect.category + "/" + effect.name, [&, chosen] { gizmo.Select(scene.AddParticleEffect(*chosen, spawn)); }, "", true, -1,
						"particles vfx effect " + effect.description);
				}
				using ClothKind = Fox::Scene::ClothComponent::Kind;
				shell.Add("Create/Cloth/Curtain (textured)", [&] { gizmo.Select(scene.AddCloth(spawn + glm::vec3(0.0f, 2.8f, 0.0f), ClothKind::Curtain)); }, "", true, -1,
					"cloth fabric curtain drape hanging textured simulation");
				shell.Add("Create/Cloth/Flag", [&] { gizmo.Select(scene.AddCloth(spawn + glm::vec3(0.0f, 3.0f, 0.0f), ClothKind::Flag)); }, "", true, -1,
					"cloth fabric flag banner wind plain simulation");
				shell.Add("Create/Cloth/Sheet (falls and drapes)", [&] { gizmo.Select(scene.AddCloth(spawn + glm::vec3(0.0f, 2.5f, 0.0f), ClothKind::Sheet)); }, "", true, -1,
					"cloth fabric sheet blanket tablecloth plain drape simulation");
				shell.Add("Create/Cloth/Net (tearable)", [&] { gizmo.Select(scene.AddCloth(spawn + glm::vec3(0.0f, 1.5f, 0.0f), ClothKind::Net)); }, "", true, -1,
					"cloth fabric net hammock trampoline tear break rip simulation");
				using TextSpace = Fox::Scene::TextComponent::Space;
				using TextStyle = Fox::Scene::TextComponent::Style;
				// UI elements go under the selected one when it is a UI element itself (they follow it)
				const auto uiParent = [&scene, selected]() {
					const auto& registry = scene.GetSceneGraph().GetRegistry();
					if (!scene.GetSceneGraph().IsValid(selected)) return decltype(selected){};
					const auto* text = registry.TryGet<Fox::Scene::TextComponent>(selected);
					const bool ui = registry.Has<Fox::Scene::SpriteComponent>(selected) || registry.Has<Fox::Scene::UICanvasComponent>(selected)
						|| (text && text->space == Fox::Scene::TextComponent::Space::Screen && text->style == Fox::Scene::TextComponent::Style::Flat);
					return ui ? selected : decltype(selected){};
				};
				shell.Add("Create/UI/Text", [&, uiParent] { gizmo.Select(scene.AddText(spawn, TextSpace::Screen, TextStyle::Flat, false, "", uiParent())); }, "", true, -1,
					"game ui hud label score vector font");
				shell.Add("Create/UI/World Canvas", [&] { gizmo.Select(scene.AddWorldCanvas(spawn, false)); }, "", true, -1,
					"world space ui sign panel screen in the world");
				shell.Add("Create/UI/World Canvas (billboard)", [&] { gizmo.Select(scene.AddWorldCanvas(spawn, true)); }, "", true, -1,
					"world space ui label marker facing camera");
				shell.Add("Create/UI/Panel", [&, uiParent] { gizmo.Select(scene.AddSprite(uiParent(), true)); }, "", true, -1,
					"game ui hud box window container background");
				shell.Add("Create/UI/3D Text", [&] { gizmo.Select(scene.AddText(spawn, TextSpace::Screen, TextStyle::Extruded)); }, "", true, -1,
					"game ui hud title extruded font");
				shell.Add("Create/UI/Sprite", [&, uiParent] { gizmo.Select(scene.AddSprite(uiParent())); }, "", true, -1, "game ui hud image icon picture");
				shell.Add("Create/Text/World Text", [&] { gizmo.Select(scene.AddText(spawn, TextSpace::World, TextStyle::Flat)); }, "", true, -1,
					"sign label vector font");
				shell.Add("Create/Text/Billboard Text", [&] { gizmo.Select(scene.AddText(spawn, TextSpace::World, TextStyle::Flat, true)); }, "", true, -1,
					"label facing camera name tag font");
				shell.Add("Create/Text/3D Text", [&] { gizmo.Select(scene.AddText(spawn, TextSpace::World, TextStyle::Extruded)); }, "", true, -1,
					"extruded letters title logo font");
				shell.Add("Create/Clutter (grass)", [&] { gizmo.Select(scene.AddClutter(spawn)); }, "", true, -1,
					"grass foliage scatter instanced instances billboard flowers stones rocks");
				shell.Add("Create/Flock (birds)", [&] { gizmo.Select(scene.AddFlock(spawn)); }, "", true, -1,
					"boids birds fish school herd swarm leader follow path spline instanced");
				shell.Add("Create/Water", [&] { gizmo.Select(scene.AddWater(spawn + glm::vec3(0.0f, 0.8f, 0.0f))); }, "", true, -1,
					"lake pond river sea ocean fluid simulation");
				shell.Add("Create/Physics/Ball", [&] { gizmo.Select(scene.AddPhysicsBall(spawn + glm::vec3(-1.0f, 3.0f, 0.0f))); }, "", true, -1,
					"rigid body sphere drop");
				shell.Add("Create/Physics/Box", [&] { gizmo.Select(scene.AddPhysicsCrate(spawn + glm::vec3(1.0f, 3.0f, 0.0f))); }, "", true, -1,
					"rigid body crate cube drop");
				shell.Add("Create/Game Camera", [&] {
					gizmo.Select(scene.AddGameCamera(pose.position, glm::normalize(pose.target - pose.position), glm::degrees(Managers::SceneManager::Get().GetCurrentScene()->GetMainCamera()->GetFov())));
				}, "", true, -1, "camera play view look through");
				prefabListAge += ImGui::GetIO().DeltaTime;
				if (prefabListAge > 2.0f) {
					prefabFiles = scene.ListPrefabs();
					prefabListAge = 0.0f;
				}
				for (const std::string& file : prefabFiles) {
					const std::string name = std::filesystem::path(file).stem().stem().string();
					shell.Add("Create/Prefab/" + name, [&scene, this, file, spawn] {
						std::string error;
						const auto entity = scene.InstantiatePrefab(file, spawn, {}, error);
						if (entity) {
							gizmo.Select(entity);
						}
						else {
							std::cout << "Prefab: " << error << "\n";
						}
					}, "", true, -1, "prefab instance place " + name);
				}
				if (prefabFiles.empty()) {
					shell.Add("Create/Prefab/(none yet: right-click an entity > Create Prefab)", [] {}, "", false, -1, "prefab");
				}
				auto addSound = [&scene, this](const glm::vec3& at, bool music) {
					const auto entity = scene.CreateEmpty(music ? "Music" : "Sound");
					Fox::Scene::Transform transform;
					transform.position = at;
					scene.GetSceneGraph().SetWorldTransform(entity, transform);
					auto& sound = scene.GetSceneGraph().GetRegistry().Add<Fox::Scene::SoundComponent>(entity);
					const auto files = scene.ListSounds();
					if (!files.empty()) sound.file = files.front();
					sound.music = music;
					sound.loop = music;
					gizmo.Select(entity);
				};
				shell.Add("Create/Audio/Sound", [addSound, spawn] { addSound(spawn + glm::vec3(0.0f, 1.0f, 0.0f), false); }, "", true, -1,
					"audio sfx effect 3d emitter speaker");
				shell.Add("Create/Audio/Background Music", [addSound, spawn] { addSound(spawn, true); }, "", true, -1, "audio song soundtrack loop");
				shell.Add("Create/Effects/Smoke", [&] { gizmo.Select(scene.AddSmoke(spawn + glm::vec3(0.0f, 2.5f, 0.0f))); }, "", true, -1,
					"volume volumetric smoke steam haze");
				shell.Add("Create/Effects/Glowing Smoke", [&] { gizmo.Select(scene.AddSmoke(spawn + glm::vec3(0.0f, 2.5f, 0.0f), true)); }, "", true, -1,
					"volume volumetric fire embers glow");
				shell.Add("Create/Effects/Fog", [&] { scene.GetEnvironment().fog.enabled = !scene.GetEnvironment().fog.enabled; }, "", true,
					scene.GetEnvironment().fog.enabled ? 1 : 0, "volumetric height fog mist haze atmosphere");
				shell.Add("Create/Effects/Clouds", [&] { scene.GetEnvironment().clouds.enabled = !scene.GetEnvironment().clouds.enabled; }, "", true,
					scene.GetEnvironment().clouds.enabled ? 1 : 0, "volumetric cloud layer sky weather");
				shell.Add("Create/Navigation/Agent", [&] { gizmo.Select(scene.AddNavAgent(spawn)); }, "", true, -1,
					"nav agent walker pathfinding a star character");
				shell.Separator("Create");
				shell.Add("Create/Light/Directional Light", [&] {
					gizmo.Select(scene.AddLight(LightComponent::Type::Directional, spawn + glm::vec3(0.0f, 20.0f, 0.0f)));
				}, "", true, -1, "sun");
				shell.Add("Create/Light/Point Light", [&] {
					gizmo.Select(scene.AddLight(LightComponent::Type::Point, spawn + glm::vec3(0.0f, 2.0f, 0.0f)));
				}, "", true, -1, "lamp bulb");
				shell.Add("Create/Light/Spot Light", [&] {
					gizmo.Select(scene.AddLight(LightComponent::Type::Spot, spawn + glm::vec3(0.0f, 4.0f, 0.0f)));
				}, "", true, -1, "lamp cone");
				using Preset = Fox::Scene::RayTracing::MainRayTracingScene::DestructiblePreset;
				shell.Add("Create/Destructible/Wall", [&] { gizmo.Select(scene.AddDestructible(spawn, Preset::Wall)); }, "", true, -1,
					"destructible destruction break fracture chaos wall voronoi");
				shell.Add("Create/Destructible/Pillar", [&] { gizmo.Select(scene.AddDestructible(spawn, Preset::Pillar)); }, "", true, -1,
					"destructible destruction break fracture chaos pillar column");
				shell.Add("Create/Destructible/Crate", [&] { gizmo.Select(scene.AddDestructible(spawn, Preset::Crate)); }, "", true, -1,
					"destructible destruction break fracture chaos crate box");
				shell.Add("Create/Destructible/Glass Pane", [&] { gizmo.Select(scene.AddDestructible(spawn, Preset::GlassPane)); }, "", true, -1,
					"destructible destruction break shatter glass window pane");
				shell.Add("Create/Decal", [&] { gizmo.Select(scene.AddDecal(spawn)); }, "", true, -1,
					"decal projected image paint graffiti scorch poster sticker splat");
				shell.Add("Create/Light/Area Light", [&] {
					gizmo.Select(scene.AddLight(LightComponent::Type::Area, spawn + glm::vec3(0.0f, 3.0f, 0.0f)));
				}, "", true, -1, "panel rectangle soft box quad emissive window");

				// --- Play ---
				const bool playing = scene.IsPlaying();
				shell.Add("Play/Play", [this] { Defer([this] { TogglePlay(); }); }, "F5", true, playing ? 1 : 0,
					"start stop game simulate physics run");
				shell.Add("Play/Pause", [this] { RunKeyCommand(SDL_SCANCODE_F6); }, "F6", playing, playing && scene.GetClock().paused ? 1 : 0,
					"freeze game time resume");
				shell.Add("Play/Step Frame", [this] { RunKeyCommand(SDL_SCANCODE_F7); }, "F7", playing, -1, "advance one frame paused");
				shell.Add("Play/Free Camera", [this] { RunKeyCommand(SDL_SCANCODE_F8); }, "F8", playing, playing && cameraEjected ? 1 : 0,
					"eject possess game camera fly");
				shell.Add("Play/Reload Scripts", [&scene] {
					if (auto* host = scene.GetScripts()) {
						host->Reload();
					}
				}, "", scene.GetScripts() != nullptr, -1, "csharp c# compile hot reload");
				for (float speed : { 0.1f, 0.25f, 0.5f, 1.0f, 2.0f, 4.0f }) {
					char label[32];
					std::snprintf(label, sizeof(label), "Play/Speed/%gx", speed);
					shell.Add(label, [&scene, speed] { scene.SetTimeScale(speed); }, "", true,
						scene.GetClock().timeScale == speed ? 1 : 0, "time scale slow motion fast forward");
				}

				// --- Physics ---
				shell.Add("Physics/Add Body to Selection", [&scene, selected] {
					auto& registry = scene.GetSceneGraph().GetRegistry();
					if (!registry.Has<Fox::Scene::PhysicsComponent>(selected)) {
						registry.Add<Fox::Scene::PhysicsComponent>(selected);
					}
				}, "", hasSelection, -1, "rigid body component");
				shell.Add("Physics/Add Nav Agent to Selection", [&scene, selected] {
					auto& registry = scene.GetSceneGraph().GetRegistry();
					if (!registry.Has<Fox::Scene::NavAgentComponent>(selected)) {
						registry.Add<Fox::Scene::NavAgentComponent>(selected);
					}
				}, "", hasSelection, -1, "navigation pathfinding a star walk agent component");
				shell.Add("Physics/Show Agent Paths", [this] { showAgentPaths = !showAgentPaths; }, "", true, showAgentPaths ? 1 : 0,
					"navigation pathfinding a star route overlay");

				// --- Window ---
				auto windowItem = [&](Window window, const std::string& label, const std::string& shortcut, const std::string& keywords) {
					shell.Add("Window/" + label, [&shell, window] { shell.Toggle(window); }, shortcut, true, shell.IsOpen(window) ? 1 : 0,
						"show hide panel " + keywords);
				};
				windowItem(Window::Hierarchy, "Hierarchy", "", "entities tree scene graph");
				windowItem(Window::Inspector, "Inspector", "", "components properties");
				windowItem(Window::ContentBrowser, "Content Browser", "Ctrl+Space", "files assets models scenes textures");
				shell.Separator("Window");
				windowItem(Window::Environment, "Environment", "", "ground plane");
				windowItem(Window::Trees, "Trees", "", "tree editor");
				windowItem(Window::Terrain, "Terrain", "", "sculpt paint");
				windowItem(Window::MeshPaint, "Mesh Paint", "", "scatter paint trees models density foliage");
				windowItem(Window::Paths, "Paths", "", "road trail path riverbed route generate terrain spline");
				windowItem(Window::Camera, "Camera Paths", "", "flight keys");
				windowItem(Window::Cutscenes, "Cutscenes", "", "cinematic timeline sequence camera shots subtitles events");
				windowItem(Window::Materials, "Material Editor", "", "node material graph shader pbr glass water metal textures unreal");
				windowItem(Window::Particles, "Particle Editor", "", "particles effects vfx emitter fire smoke explosion snow fireworks niagara cascade");
				windowItem(Window::Profiler, "GPU Profiler", "", "performance timing frame triangles memory statistics stats");
				windowItem(Window::Input, "Input Actions", "", "keys bindings controls jump axis rebind");
				windowItem(Window::Log, "Log", "", "console output messages errors warnings print editor.log");
				windowItem(Window::Mcp, "AI Agent (MCP)", "", "mcp model context protocol claude ai agent llm server automation tools");
				shell.Separator("Window");
				windowItem(Window::Plugins, "Plugins", "", "extensions enable disable trellis model speech voice generator ai");
				if (Fox::Editor::Plugins::IsEnabled(Fox::Editor::Plugins::TRELLIS)) {
					windowItem(Window::Trellis, "Generate 3D Model", "", "trellis ai generator text image to 3d glb mesh make create");
				}
				if (Fox::Editor::Plugins::IsEnabled(Fox::Editor::Plugins::SPEECH)) {
					windowItem(Window::Speech, "Generate Speech", "", "qwen tts ai voice talk say dialogue sound text to speech");
				}
				shell.Separator("Window");
				shell.Add("Window/Close All", [&shell] {
					for (int i = 0; i < static_cast<int>(Window::Count); i++) {
						shell.SetOpen(static_cast<Window>(i), false);
					}
				}, "", true, -1, "hide");
				shell.Add("Window/Reset Layout", [&shell] { shell.ResetLayout(); }, "", true, -1, "arrange tidy positions");

				// --- Render (between frames: these replace rendering resources) ---
				for (size_t i = 0; i < denoisers.size(); i++) {
					shell.Add(std::string("Render/Denoiser/") + denoisers[i]->GetName(), [this, i] { Defer([this, i] { SelectDenoiser(i); }); },
						"", true, i == activeDenoiser ? 1 : 0, "denoise");
				}
				shell.Add("Render/Denoiser/Next Denoiser", [this] { Defer([this] { RunKeyCommand(SDL_SCANCODE_N); }); }, "N", true, -1, "denoise");
				for (int i = 0; i < static_cast<int>(RayTracing::UpscalingMode::Count); i++) {
					const auto mode = static_cast<RayTracing::UpscalingMode>(i);
					shell.Add(std::string("Render/Resolution/") + RayTracing::UpscalingModeName(mode), [this, mode] { Defer([this, mode] { SetUpscalingMode(mode); }); },
						"", true, mode == upscalingMode ? 1 : 0, "upscaling quality dlss");
				}
				shell.Add("Render/Resolution/Next", [this] { Defer([this] { RunKeyCommand(SDL_SCANCODE_U); }); }, "U", true, -1, "upscaling");
				for (float pixels : { 0.5f, 1.0f, 2.0f, 4.0f, 8.0f, 16.0f }) {
					char label[64];
					std::snprintf(label, sizeof(label), "Render/Tree Detail/%g pixel%s of error", pixels, pixels == 1.0f ? "" : "s");
					shell.Add(label, [this, pixels] { raytracingScene->SetClusterLodThreshold(pixels); }, "",
						raytracingScene->HasClusterMeshes(), raytracingScene->GetClusterLodThreshold() == pixels ? 1 : 0, "lod level of detail clusters nanite quality");
				}
				for (RenderPreset p : { RenderPreset::Auto, RenderPreset::Quality, RenderPreset::Balanced, RenderPreset::Performance, RenderPreset::Laptop30, RenderPreset::Laptop25 }) {
					std::string label = std::string("Render/Preset/") + PresetName(p);
					if (p == RenderPreset::Auto) {
						label += std::string(" (") + PresetName(modestGpu ? RenderPreset::Balanced : RenderPreset::Quality) + " here)";
					}
					shell.Add(label, [this, p] { Defer([this, p] { SetRenderPreset(p); }); }, "", true, preset == p ? 1 : 0,
						"render speed laptop bounces frame cap fps");
				}
				{
					const char* views[] = { "Render/View/Image", "Render/View/World Normals", "Render/View/View Normals" };
					for (int v = 0; v < 3; v++) {
						shell.Add(views[v], [this, v] { normalView = v; }, "", true, normalView == v ? 1 : 0,
							"debug normals normal map shading surface visualize buffer");
					}
				}
				shell.Add("Render/High Quality Water", [this] { highQualityWater = !highQualityWater; SaveRenderSettings(); }, "",
					true, highQualityWater ? 1 : 0, "water lake river reflection refraction ripples waves quality performance");
				for (int q = static_cast<int>(Managers::TextureQuality::Count) - 1; q >= 0; q--) {
					const auto quality = static_cast<Managers::TextureQuality>(q);
					const uint32_t limit = Managers::TextureQualityLimit(quality);
					shell.Add(std::string("Render/Texture Quality/") + Managers::TextureQualityName(quality)
						+ (limit == UINT32_MAX ? std::string(" (as they are)") : " (" + std::to_string(limit) + " texels at most)"),
						[this, quality] { Defer([this, quality] { SetTextureQuality(quality); }); }, "", true, quality == textureQuality ? 1 : 0,
						"texture resolution size memory vram 4k 8k low high ultra performance");
				}
				shell.Add("Render/Compress Textures", [this] {
					compressTextures = !compressTextures;
					Managers::TextureManager::Get().SetCompressing(compressTextures);
					SaveRenderSettings();
					std::cout << "Textures loaded from now on are " << (compressTextures ? "" : "not ") << "compressed; for all of them, restart the engine\n";
				}, "", true, compressTextures ? 1 : 0, "bc7 texture compression memory vram 4k 8k quality");
				shell.Add("Render/Lighter on Battery", [this] { Defer([this] { lighterOnBattery = !lighterOnBattery; SaveRenderSettings(); UpdateBatteryMode(true); }); }, "",
					modestGpu, lighterOnBattery ? 1 : 0, "laptop power unplugged charger saver performance fps");
				shell.Add("Render/Lighter When Hot", [this] { lighterWhenHot = !lighterWhenHot; SaveRenderSettings(); }, "",
					modestGpu, lighterWhenHot ? 1 : 0, "laptop heat thermal throttle temperature cool spike performance fps");
				for (RenderPipeline p : { RenderPipeline::RealTime, RenderPipeline::Hybrid }) {
					shell.Add(std::string("Render/Pipeline/") + PipelineName(p), [this, p] { Defer([this, p] { SetRenderPipeline(p); }); }, "", true,
						renderPipeline == p ? 1 : 0, "path tracing hybrid nanite lumen raster rasterize visibility buffer pipeline");
				}
				shell.Add("Render/Pipeline/Screen Traces (hybrid)", [this] { screenTraces = !screenTraces; SaveRenderSettings(); ResetHistory(); }, "",
					renderPipeline == RenderPipeline::Hybrid, screenTraces ? 1 : 0, "ssr screen space reflections lumen bounce previous frame");
				shell.Add("Render/Pipeline/Occlusion Culling (hybrid)", [this] { occlusionCulling = !occlusionCulling; SaveRenderSettings(); }, "",
					renderPipeline == RenderPipeline::Hybrid, occlusionCulling ? 1 : 0, "hiz depth pyramid nanite clusters hidden");
				shell.Add("Render/Pipeline/Tree Level of Detail for the Raster (hybrid)", [this] { rasterLod = !rasterLod; SaveRenderSettings(); }, "",
					renderPipeline == RenderPipeline::Hybrid, rasterLod ? 1 : 0, "nanite lod clusters trees pixels raster cut");
				shell.Add("Render/Pipeline/Software Raster for Small Triangles (hybrid)", [this] { softwareRaster = !softwareRaster; SaveRenderSettings(); }, "",
					renderPipeline == RenderPipeline::Hybrid, softwareRaster ? 1 : 0, "nanite compute rasterizer tiny triangles");
				shell.Add("Render/Vsync", [this] { Defer([this] { RunKeyCommand(SDL_SCANCODE_V); }); }, "V", true, vsync ? 1 : 0, "frame rate");
				shell.Separator("Render");
				char samples[64];
				std::snprintf(samples, sizeof(samples), "Render/More Samples per Pixel (now %u)", samplesPerPixel);
				shell.Add(samples, [this] { RunKeyCommand(SDL_SCANCODE_4); }, "4", samplesPerPixel < 16, -1, "spp quality");
				std::snprintf(samples, sizeof(samples), "Render/Fewer Samples per Pixel (now %u)", samplesPerPixel);
				shell.Add(samples, [this] { RunKeyCommand(SDL_SCANCODE_3); }, "3", samplesPerPixel > 1, -1, "spp speed");
				shell.Add("Render/Brighter Exposure", [this] { RunKeyCommand(SDL_SCANCODE_2); }, "2", true, -1, "ev light");
				shell.Add("Render/Darker Exposure", [this] { RunKeyCommand(SDL_SCANCODE_1); }, "1", true, -1, "ev dark");
				shell.Add("Render/Brighter Sky", [this] { RunKeyCommand(SDL_SCANCODE_0); }, "0", true, -1, "environment map intensity");
				shell.Add("Render/Darker Sky", [this] { RunKeyCommand(SDL_SCANCODE_9); }, "9", true, -1, "environment map intensity");

				// --- Camera ---
				auto& cameraManager = scene.GetCameraManager();
				shell.Add("Camera/Fly the Path", [this] { RunKeyCommand(SDL_SCANCODE_P); }, "P", true, cameraManager.IsPlaying() ? 1 : 0, "play stop animation");
				shell.Add("Camera/Add Key from the View", [this] { RunKeyCommand(SDL_SCANCODE_K); }, "K", true, -1, "path keyframe");
				shell.Add("Camera/Camera Paths Window", [&shell] { shell.SetOpen(Window::Camera, true); }, "", true, -1, "edit paths");
				shell.Separator("Camera");
				shell.Add("Camera/Focus on Selected", [this] { FocusOn(gizmo.GetSelected()); }, "Double-click in Hierarchy",
					raytracingScene->GetSceneGraph().IsValid(gizmo.GetSelected()), -1, "frame zoom look at fly to selection");

				// --- Help ---
				shell.Add("Help/Find a Command", [&shell] { shell.FocusFind(); }, "F1", true, -1, "search menu");
				shell.Add("Help/Controls", [&shell] { shell.Toggle(Window::Controls); }, "", true, shell.IsOpen(Window::Controls) ? 1 : 0,
					"keys keyboard mouse shortcuts help");
				// The engine's version (Core/Version.h), as a line of its own at the menu's end
				shell.Separator("Help");
				shell.Add("Help/" FOX_ENGINE_NAME " " FOX_ENGINE_VERSION_STRING, [] {}, "", false, -1, "version about");
			}

			void VulkanRHI::DrawProfiler() {
				if (!ImGui::Begin("GPU Profiler", shell.OpenFlag(Window::Profiler))) {
					ImGui::End();
					return;
				}
				auto& scene = *raytracingScene;
				auto count = [](uint64_t n) {
					char text[32];
					if (n >= 1000000000ull) std::snprintf(text, sizeof(text), "%.2f G", n / 1e9);
					else if (n >= 1000000ull) std::snprintf(text, sizeof(text), "%.2f M", n / 1e6);
					else if (n >= 10000ull) std::snprintf(text, sizeof(text), "%.1f k", n / 1e3);
					else std::snprintf(text, sizeof(text), "%llu", static_cast<unsigned long long>(n));
					return std::string(text);
				};
				auto bytes = [](uint64_t n) {
					char text[32];
					if (n >= (1ull << 30)) std::snprintf(text, sizeof(text), "%.2f GiB", n / double(1ull << 30));
					else std::snprintf(text, sizeof(text), "%.1f MiB", n / double(1ull << 20));
					return std::string(text);
				};

				// --- Frame ---
				const float gpu = profiler ? profiler->GetFrameMilliseconds() : 0.0f;
				float cpuAverage = 0.0f;
				for (float ms : cpuHistory) cpuAverage += ms;
				cpuAverage /= static_cast<float>(cpuHistory.size());
				ImGui::Text("%s", gpuName.c_str());
				ImGui::Text("GPU %.2f ms busy   |   frame %.2f ms (%.0f fps)", gpu, cpuAverage, cpuAverage > 0.0f ? 1000.0f / cpuAverage : 0.0f);
				ImGui::TextDisabled("%ux%u -> %ux%u, %s, %s, %u spp, %u bounces, preset %s%s%s",
					gbuffer->extent.width, gbuffer->extent.height, capabilities.currentExtent.width, capabilities.currentExtent.height,
					denoisers[activeDenoiser]->GetName(), RayTracing::UpscalingModeName(upscalingMode), samplesPerPixel, maxBounces,
					PresetName(EffectivePreset()), batteryMode ? " (lighter: on battery)" : "", vsync ? ", vsync" : "");

				if (profiler && profiler->IsSupported()) {
					const std::vector<float> history = profiler->GetHistory();
					const float peak = std::max({ profiler->GetPeakMilliseconds(), 16.7f, *std::max_element(cpuHistory.begin(), cpuHistory.end()) });
					char overlay[64];
					std::snprintf(overlay, sizeof(overlay), "GPU busy, peak %.1f ms", profiler->GetPeakMilliseconds());
					ImGui::PlotLines("##gpu", history.data(), static_cast<int>(history.size()), 0, overlay, 0.0f, peak * 1.1f,
						ImVec2(-1.0f, 60.0f * uiScale));
					std::vector<float> cpu(cpuHistory.size());
					for (size_t i = 0; i < cpu.size(); i++) cpu[i] = cpuHistory[(cpuHistoryNext + i) % cpuHistory.size()];
					ImGui::PlotLines("##cpu", cpu.data(), static_cast<int>(cpu.size()), 0, "Frame (CPU, with waits)", 0.0f, peak * 1.1f,
						ImVec2(-1.0f, 45.0f * uiScale));
					ImGui::TextDisabled("Both graphs: the last 240 frames, the same scale (0 to %.0f ms)", peak * 1.1f);

					// --- Passes ---
					ImGui::SeparatorText("Passes (GPU, averaged)");
					if (ImGui::BeginTable("##passes", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
						ImGui::TableSetupColumn("Pass", ImGuiTableColumnFlags_WidthFixed, 90.0f * uiScale);
						ImGui::TableSetupColumn("ms", ImGuiTableColumnFlags_WidthFixed, 55.0f * uiScale);
						ImGui::TableSetupColumn("share");
						for (const auto& [name, ms] : profiler->GetSections()) {
							ImGui::TableNextRow();
							ImGui::TableNextColumn();
							ImGui::TextUnformatted(name.c_str());
							ImGui::TableNextColumn();
							ImGui::Text("%.2f", ms);
							ImGui::TableNextColumn();
							char share[16];
							std::snprintf(share, sizeof(share), "%.0f %%", gpu > 0.0f ? 100.0f * ms / gpu : 0.0f);
							ImGui::ProgressBar(gpu > 0.0f ? ms / gpu : 0.0f, ImVec2(-1.0f, 0.0f), share);
						}
						ImGui::EndTable();
					}
				}
				else {
					ImGui::TextDisabled("This GPU has no timestamp queries: no timings");
				}

				// --- Geometry ---
				const auto stats = scene.GetGeometryStats();
				ImGui::SeparatorText("Acceleration structures");
				if (ImGui::BeginTable("##geometry", 2, ImGuiTableFlags_SizingFixedFit)) {
					auto row = [](const char* label, const std::string& value, const char* tip = nullptr) {
						ImGui::TableNextRow();
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(label);
						if (tip) ImGui::SetItemTooltip("%s", tip);
						ImGui::TableNextColumn();
						ImGui::TextUnformatted(value.c_str());
					};
					row("Triangles traced", count(stats.tracedTriangles),
						"In the visible instances of the top level structure: every triangle a ray can hit this frame (instances counted each time)");
					if (stats.clusterInstances > 0) {
						row("  of them in tree clusters", "~" + count(stats.clusterTriangles) + " (" + count(stats.clustersSelected) + " clusters, "
							+ count(stats.clusterInstances) + " trees)", "Cluster level of detail: the triangles chosen for this view, estimated from the clusters' average size");
					}
					row("Triangles stored", count(stats.storedTriangles), "In the bottom level structures, each once: instances share them");
					row("Bottom level structures", count(stats.blasCount) + ", " + bytes(stats.blasBytes));
					row("Top level instances", count(stats.visibleInstances) + " visible of " + count(stats.tlasInstances) + ", " + bytes(stats.tlasBytes));
					if (stats.clusterBytes > 0) row("Cluster structures", bytes(stats.clusterBytes));
					row("Objects", count(stats.objects));
					row("Vertices", count(stats.vertices) + ", buffers " + bytes(stats.geometryBytes));
					row("Materials / lights", count(stats.materials) + " / " + count(stats.lights));
					const auto& wind = scene.GetWindStats();
					if (wind.every + wind.half + wind.quarter + wind.still > 0) {
						row("Trees in the wind", std::to_string(wind.every) + " every frame, " + std::to_string(wind.half) + " 2nd, "
							+ std::to_string(wind.quarter) + " 4th, " + std::to_string(wind.still) + " still",
							scene.GetWindLevelOfDetail() ? "Wind level of detail (Balanced and Performance presets): by each tree's height on screen"
							: "Wind level of detail off (Quality preset): every tree every frame");
					}
					const uint64_t pixels = static_cast<uint64_t>(gbuffer->extent.width) * gbuffer->extent.height * samplesPerPixel;
					row("Paths per second", count(cpuAverage > 0.0f ? static_cast<uint64_t>(pixels * 1000.0 / cpuAverage) : 0),
						"Render pixels x paths per pixel x frames per second (each path: a camera ray and its bounces and shadow rays)");
					ImGui::EndTable();
				}

				// --- The hybrid path tracer's raster ---
				if (renderPipeline == RenderPipeline::Hybrid && hybrid) {
					const auto& raster = hybrid->GetStats();
					ImGui::SeparatorText("Hybrid raster (Nanite style)");
					if (ImGui::BeginTable("##hybrid", 2, ImGuiTableFlags_SizingFixedFit)) {
						auto row = [](const char* label, const std::string& value, const char* tip = nullptr) {
							ImGui::TableNextRow();
							ImGui::TableNextColumn();
							ImGui::TextUnformatted(label);
							if (tip) ImGui::SetItemTooltip("%s", tip);
							ImGui::TableNextColumn();
							ImGui::TextUnformatted(value.c_str());
						};
						row("Triangles rasterized", count(raster.triangles), "Drawn into the visibility buffer this frame: the first hits the path tracer reads instead of tracing camera rays");
						row("  in software", count(raster.softwareTriangles), "Triangles of clusters small on screen, rasterized in a compute shader (64-bit atomics) instead of by the hardware");
						row("Clusters drawn", count(raster.drawsPhase1) + " + " + count(raster.drawsPhase2),
							"Phase 1: visible last frame. Phase 2: hidden last frame, visible now (tested against this frame's depth pyramid)");
						row("Clusters tested", count(raster.clustersTested), "Up to 128 triangles each, in the instances that passed their own frustum test");
						row("  outside the view", count(raster.clustersOutside));
						row("  hidden (occlusion)", count(raster.clustersOccluded > raster.drawsPhase2 ? raster.clustersOccluded - raster.drawsPhase2 : 0),
							"Behind what is drawn: the depth pyramid of the previous frame, then of this one");
						row("Instances in view", count(raster.instancesVisible));
						row("Clusters in the scene", count(raster.chunks) + ", buffers " + bytes(raster.memory));
						if (raster.overflow > 0) row("Did not fit", count(raster.overflow), "Draws or candidates beyond the lists' room this frame");
						ImGui::EndTable();
					}
				}

				// --- Memory ---
				ImGui::SeparatorText("Video memory");
				{
					const auto& textures = Managers::TextureManager::Get();
					const auto compression = textures.GetCompression();
					ImGui::TextDisabled("Textures %s; %u of them compressed, which saves %s", bytes(textures.GetBindlessTextureBytes()).c_str(),
						compression.textures, bytes(compression.savedBytes).c_str());
				}
				if (memoryBudget) {
					VkPhysicalDeviceMemoryBudgetPropertiesEXT budget{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_BUDGET_PROPERTIES_EXT };
					VkPhysicalDeviceMemoryProperties2 properties{ VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MEMORY_PROPERTIES_2 };
					properties.pNext = &budget;
					vkGetPhysicalDeviceMemoryProperties2(physicalDevice, &properties);
					for (uint32_t h = 0; h < properties.memoryProperties.memoryHeapCount; h++) {
						if (!(properties.memoryProperties.memoryHeaps[h].flags & VK_MEMORY_HEAP_DEVICE_LOCAL_BIT)) continue;
						const uint64_t used = budget.heapUsage[h], available = budget.heapBudget[h];
						const uint64_t size = properties.memoryProperties.memoryHeaps[h].size;
						if (size < (256ull << 20)) continue; // The small BAR window
						char label[96];
						std::snprintf(label, sizeof(label), "%s of %s (heap %s)", bytes(used).c_str(), bytes(available).c_str(), bytes(size).c_str());
						ImGui::ProgressBar(available > 0 ? static_cast<float>(used) / available : 0.0f, ImVec2(-1.0f, 0.0f), label);
						ImGui::SetItemTooltip("This process's use of the GPU's own memory, against what the driver says it may use now");
					}
				}
				else {
					ImGui::TextDisabled("No VK_EXT_memory_budget: memory use unknown");
				}
				ImGui::End();
			}

			void VulkanRHI::DrawInputActions() {
				using Actions = Fox::Input::InputActions;
				auto& scene = *raytracingScene;
				Actions& input = scene.GetInputActions();
				if (!ImGui::Begin("Input Actions", shell.OpenFlag(Window::Input))) {
					ImGui::End();
					return;
				}
				bool changed = false;

				// Listening: the first key pressed becomes the binding (Escape: never mind)
				if (CapturingInput()) {
					const auto& keys = scene.GetScriptInput();
					for (int code = 1; code < 512; code++) {
						if (!keys.keys[code] || keys.previousKeys[code]) {
							continue;
						}
						if (code != SDL_SCANCODE_ESCAPE) {
							Actions::Binding binding;
							binding.code = code;
							std::vector<Actions::Binding>* list = nullptr;
							if (inputCapture.action >= 0 && inputCapture.action < static_cast<int>(input.actions.size())) {
								list = &input.actions[inputCapture.action].bindings;
							}
							else if (inputCapture.axis >= 0 && inputCapture.axis < static_cast<int>(input.axes.size())) {
								auto& axis = input.axes[inputCapture.axis];
								list = inputCapture.negative ? &axis.negative : &axis.positive;
							}
							if (list && std::find(list->begin(), list->end(), binding) == list->end()) {
								list->push_back(binding);
								changed = true;
							}
						}
						inputCapture = InputCapture{};
						break;
					}
				}

				ImGui::TextWrapped("Scripts ask for these by name: Input.GetAction(\"Jump\"), Input.GetAxis(\"MoveX\"). Saved to %s.", Actions::FILE);

				// A row of bindings: each a button that removes it, then + to listen for a key, and the mouse buttons
				auto bindings = [&](std::vector<Actions::Binding>& list, bool listening, const std::function<void()>& startListening) {
					int remove = -1;
					for (size_t i = 0; i < list.size(); i++) {
						ImGui::PushID(static_cast<int>(i));
						if (ImGui::SmallButton(Actions::BindingName(list[i]).c_str())) {
							remove = static_cast<int>(i);
						}
						ImGui::SetItemTooltip("Click to remove");
						ImGui::PopID();
						ImGui::SameLine();
					}
					if (remove >= 0) {
						list.erase(list.begin() + remove);
						changed = true;
					}
					if (listening) {
						ImGui::TextColored(ImVec4(1.0f, 0.85f, 0.3f, 1.0f), "press a key... (Esc: cancel)");
					}
					else {
						if (ImGui::SmallButton("+ key")) {
							startListening();
						}
						ImGui::SameLine();
						if (ImGui::SmallButton("+ mouse")) {
							ImGui::OpenPopup("mouse");
						}
						if (ImGui::BeginPopup("mouse")) {
							for (int button = 0; button < 3; button++) {
								Actions::Binding binding;
								binding.kind = Actions::Binding::Kind::Mouse;
								binding.code = button;
								if (ImGui::Selectable(Actions::BindingName(binding).c_str())
									&& std::find(list.begin(), list.end(), binding) == list.end()) {
									list.push_back(binding);
									changed = true;
								}
							}
							ImGui::EndPopup();
						}
					}
				};

				auto nameField = [&](std::string& name) {
					char text[64];
					std::snprintf(text, sizeof(text), "%s", name.c_str());
					ImGui::SetNextItemWidth(130.0f * uiScale);
					if (ImGui::InputText("##name", text, sizeof(text), ImGuiInputTextFlags_EnterReturnsTrue | ImGuiInputTextFlags_AutoSelectAll)
						|| (ImGui::IsItemDeactivatedAfterEdit())) {
						name = text;
						changed = true;
					}
				};

				ImGui::SeparatorText("Actions (buttons)");
				int removeAction = -1;
				for (size_t i = 0; i < input.actions.size(); i++) {
					auto& action = input.actions[i];
					ImGui::PushID(static_cast<int>(i));
					nameField(action.name);
					ImGui::SameLine();
					const bool listening = inputCapture.action == static_cast<int>(i);
					bindings(action.bindings, listening, [&] { inputCapture = InputCapture{}; inputCapture.action = static_cast<int>(i); });
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) {
						removeAction = static_cast<int>(i);
					}
					ImGui::SetItemTooltip("Remove the action");
					ImGui::PopID();
				}
				if (removeAction >= 0) {
					input.actions.erase(input.actions.begin() + removeAction);
					inputCapture = InputCapture{};
					changed = true;
				}
				if (ImGui::Button("Add action")) {
					input.actions.push_back({ "Action" + std::to_string(input.actions.size() + 1), {} });
					changed = true;
				}

				ImGui::SeparatorText("Axes (-1..1)");
				int removeAxis = -1;
				for (size_t i = 0; i < input.axes.size(); i++) {
					auto& axis = input.axes[i];
					ImGui::PushID(1000 + static_cast<int>(i));
					nameField(axis.name);
					ImGui::SameLine();
					if (ImGui::SmallButton("x")) {
						removeAxis = static_cast<int>(i);
					}
					ImGui::SetItemTooltip("Remove the axis");
					ImGui::Indent();
					ImGui::PushID("positive");
					ImGui::TextDisabled("+1");
					ImGui::SameLine();
					bindings(axis.positive, inputCapture.axis == static_cast<int>(i) && !inputCapture.negative,
						[&] { inputCapture = InputCapture{}; inputCapture.axis = static_cast<int>(i); });
					ImGui::PopID();
					ImGui::PushID("negative");
					ImGui::TextDisabled("-1");
					ImGui::SameLine();
					bindings(axis.negative, inputCapture.axis == static_cast<int>(i) && inputCapture.negative,
						[&] { inputCapture = InputCapture{}; inputCapture.axis = static_cast<int>(i); inputCapture.negative = true; });
					ImGui::PopID();
					ImGui::Unindent();
					ImGui::PopID();
				}
				if (removeAxis >= 0) {
					input.axes.erase(input.axes.begin() + removeAxis);
					inputCapture = InputCapture{};
					changed = true;
				}
				if (ImGui::Button("Add axis")) {
					input.axes.push_back({ "Axis" + std::to_string(input.axes.size() + 1), {}, {} });
					changed = true;
				}
				ImGui::SameLine();
				if (ImGui::Button("Reset to defaults")) {
					input = Actions::Defaults();
					inputCapture = InputCapture{};
					changed = true;
				}

				if (changed) {
					std::string error;
					if (!scene.SaveInputActions(error)) {
						std::cout << "Input: " << error << "\n";
					}
				}
				ImGui::End();
			}

			void VulkanRHI::DrawControls() {
				if (!ImGui::Begin("Controls", shell.OpenFlag(Window::Controls))) {
					ImGui::End();
					return;
				}
				const char* rows[][2] = {
					{ "E", "Edit mode on / off (the mouse pointer and these windows)" },
					{ "F1", "Find a command: type part of its name" },
					{ "Ctrl+Space", "Content Browser" },
					{ "W A S D, R F", "Fly (right mouse button + drag looks around in edit mode)" },
					{ "Left click", "Select what is under the pointer" },
					{ "Z / X / C", "Move / rotate / scale gizmo; Ctrl while dragging snaps" },
					{ "Delete", "Delete the selected entity and everything under it" },
					{ "Ctrl+D", "Duplicate the selected entity" },
					{ "Ctrl+S", "Save the scene" },
					{ "B, [ ]", "Terrain brush on / off, its radius" },
					{ "M, [ ]", "Mesh paint brush on / off, its radius; Ctrl + left mouse erases" },
					{ "K, P", "Camera path: add a key from the view, fly the path" },
					{ "N, U, V", "Next denoiser, render resolution, vsync" },
					{ "1 / 2", "Exposure down / up" },
					{ "3 / 4", "Samples per pixel down / up" },
					{ "9 / 0", "Sky darker / brighter" },
					{ "T", "Fullscreen" },
					{ "Esc", "Quit" },
				};
				if (ImGui::BeginTable("##controls", 2, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
					for (const auto& row : rows) {
						ImGui::TableNextRow();
						ImGui::TableSetColumnIndex(0);
						ImGui::TextUnformatted(row[0]);
						ImGui::TableSetColumnIndex(1);
						ImGui::TextUnformatted(row[1]);
					}
					ImGui::EndTable();
				}
				ImGui::End();
			}
		}
	}
}
