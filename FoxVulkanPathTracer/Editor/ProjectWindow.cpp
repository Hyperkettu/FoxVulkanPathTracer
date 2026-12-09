#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/ProjectWindow.h"

namespace Fox {

	namespace Editor {

		namespace fs = std::filesystem;
		namespace Project = Fox::Core::Project;

		void ProjectWindow::ShowNew() {
			open = true;
			tab = Tab::New;
			selectTab = true;
			message.clear();
			if (name[0] == '\0') std::snprintf(name, sizeof(name), "%s", "My Game");
			if (folder[0] == '\0') {
				// Beside the engine's folder (or this project's), in a folder of the name
				const fs::path beside = (Project::IsSeparate() ? Project::ProjectRoot() : Project::EngineRoot()).parent_path().parent_path() / "MyGame";
				std::snprintf(folder, sizeof(folder), "%s", beside.string().c_str());
			}
		}

		void ProjectWindow::ShowOpen() {
			open = true;
			tab = Tab::Open;
			selectTab = true;
			message.clear();
		}

		bool ProjectWindow::Switch(const fs::path& folder, std::string& message) {
			std::error_code error;
			if (!fs::is_regular_file(folder / Project::PROJECT_FILE, error) && !fs::is_regular_file(folder / "Shaders" / "raygen.spv", error)) {
				message = folder.string() + " is not a project (it has no " + Project::PROJECT_FILE + "): New Project makes it one.";
				return false;
			}
			if (!Project::Launch(folder, message)) {
				return false;
			}
			std::cout << "Project: opening " << folder.string() << " in a new editor\n";
			SDL_Event quit{};
			quit.type = SDL_QUIT;
			SDL_PushEvent(&quit);
			return true;
		}

		void ProjectWindow::Draw(float uiScale) {
			if (!open) {
				return;
			}
			const float width = 560.0f * uiScale;
			ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, FLT_MAX));
			ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			if (!ImGui::Begin("Project", &open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
				ImGui::End();
				return;
			}
			ImGui::PushTextWrapPos(width - ImGui::GetStyle().WindowPadding.x);
			ImGui::TextWrapped("A project is a game's own folder: its scenes, models, textures, sounds, scripts and settings, which can be a "
				"git repository of its own. The engine's built-in assets (the sky, particle sprites, tree and terrain textures, "
				"fonts) are used from the engine's folder wherever the project has no file of that path.");
			ImGui::TextDisabled("Open now: %s (%s)", Project::Name().c_str(), Project::ProjectRoot().string().c_str());
			ImGui::Spacing();

			auto folderField = [&](const char* title) {
				ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - ImGui::CalcTextSize("Browse...").x - ImGui::GetStyle().FramePadding.x * 2.0f
					- ImGui::GetStyle().ItemSpacing.x - ImGui::CalcTextSize("Folder").x - ImGui::GetStyle().ItemInnerSpacing.x);
				ImGui::InputText("Folder", folder, sizeof(folder));
				ImGui::SameLine();
				const bool busy = picking.valid();
				if (busy && picking.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
					const fs::path picked = picking.get();
					if (!picked.empty()) std::snprintf(folder, sizeof(folder), "%s", picked.string().c_str());
				}
				ImGui::BeginDisabled(busy);
				if (ImGui::Button("Browse...")) {
					const fs::path current(folder);
					picking = Project::PickFolder(title, current.empty() ? fs::path() : current.has_filename() ? current.parent_path() : current);
				}
				ImGui::EndDisabled();
			};

			// The tab asked for, read before the tabs are drawn (drawing the Open tab sets tab)
			const Tab wanted = tab;
			if (ImGui::BeginTabBar("##projectTabs")) {
				if (ImGui::BeginTabItem("Open", nullptr, selectTab && wanted == Tab::Open ? ImGuiTabItemFlags_SetSelected : 0)) {
					tab = Tab::Open;
					folderField("Open a project");
					const bool ready = folder[0] != '\0';
					ImGui::BeginDisabled(!ready);
					if (ImGui::Button("Open Project")) {
						failed = !Switch(fs::path(folder), message);
					}
					ImGui::EndDisabled();
					const auto recent = Project::Recent();
					if (!recent.empty()) {
						ImGui::SeparatorText("Recent");
						for (const fs::path& project : recent) {
							const bool current = project == Project::ProjectRoot();
							const std::string label = (project == Project::EngineRoot() ? std::string("Fox Engine (samples)")
								: project.filename().string()) + "##" + project.string();
							if (ImGui::Selectable(label.c_str(), current, current ? ImGuiSelectableFlags_Disabled : 0)) {
								failed = !Switch(project, message);
							}
							ImGui::SameLine();
							ImGui::TextDisabled("%s", project.string().c_str());
						}
					}
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("New", nullptr, selectTab && wanted == Tab::New ? ImGuiTabItemFlags_SetSelected : 0)) {
					tab = Tab::New;
					ImGui::InputText("Name", name, sizeof(name));
					folderField("A folder for the new project");
					ImGui::TextDisabled("Made in it: %s, the asset folders, a .gitignore, Scripts/Scripts.csproj (for an IDE) and Open in Fox Engine%s (double-click it to open the project).", Project::PROJECT_FILE, Project::OPENER_EXTENSION);
					const bool ready = folder[0] != '\0';
					ImGui::BeginDisabled(!ready);
					if (ImGui::Button("Create and Open")) {
						std::string error;
						if (Project::Create(fs::path(folder), name, error)) {
							failed = !Switch(fs::path(folder), message);
						}
						else {
							failed = true;
							message = error;
						}
					}
					ImGui::EndDisabled();
					ImGui::EndTabItem();
				}
				ImGui::EndTabBar();
			}
			selectTab = false;
			ImGui::Spacing();
			ImGui::TextDisabled("The editor starts again on the project: save the scene first.");
			if (!message.empty()) {
				ImGui::TextColored(failed ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.9f, 0.6f, 1.0f), "%s", message.c_str());
			}
			ImGui::PopTextWrapPos();
			ImGui::End();
		}
	}
}
