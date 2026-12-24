#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/Plugins.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

namespace Fox {

	namespace Editor {

		namespace Plugins {

			namespace fs = std::filesystem;

			namespace {
				std::string gpu = "unknown graphics card";
				uint64_t memory = 0;
				bool isNvidia = false;
				std::set<std::string> wanted; // Turned on by the user (on another graphics card perhaps)
				std::string problem;

				constexpr double GB = 1024.0 * 1024.0 * 1024.0;
				// A "24 GB" card shows a little less than 24 GB (what the driver keeps for itself)
				constexpr double TOLERANCE = 0.96;

				fs::path UserFolder() {
#ifdef _WIN32
					wchar_t* value = nullptr;
					size_t length = 0;
					fs::path folder;
					if (_wdupenv_s(&value, &length, L"LOCALAPPDATA") == 0 && value) {
						folder = fs::path(value) / "FoxEngine";
						free(value);
					}
					return folder;
#else
					return {};
#endif
				}

				const Plugin* Find(const std::string& id) {
					for (const Plugin& plugin : All()) {
						if (id == plugin.id) return &plugin;
					}
					return nullptr;
				}

				bool Save(std::string& why) {
					const fs::path folder = UserFolder();
					std::error_code error;
					fs::create_directories(folder, error);
					nlohmann::json json;
					json["enabled"] = nlohmann::json::array();
					for (const std::string& id : wanted) json["enabled"].push_back(id);
					std::ofstream out(folder / "Plugins.json");
					out << json.dump(2);
					out.flush();
					if (!out) {
						why = "Cannot write " + (folder / "Plugins.json").string();
						return false;
					}
					return true;
				}
			}

			const std::vector<Plugin>& All() {
				static const std::vector<Plugin> plugins = {
					{ TRELLIS, "TRELLIS.2 Model Generator",
						"Makes a textured 3D model (.glb) from a description, or from images of it: the front, and if you have them the side "
						"and the back. It runs on this computer. The first use downloads about 25 GB.",
						24, true },
					{ SPEECH, "Qwen3-TTS Speech Generator",
						"Says what you write, in a voice you describe: who it is, and in which tone (Qwen3-TTS 1.7B VoiceDesign). Listen to the "
						"takes and save the good ones into the project. It runs on this computer. The first use downloads 2.3 GB.",
						4, false },
				};
				return plugins;
			}

			void SetUp(const std::string& gpuName, uint64_t videoMemory, bool nvidia) {
				gpu = gpuName;
				memory = videoMemory;
				isNvidia = nvidia;
#ifdef _WIN32
				// For testing: as if the card had only this much memory
				wchar_t* value = nullptr;
				size_t length = 0;
				if (_wdupenv_s(&value, &length, L"FOX_VIDEO_MEMORY_GB") == 0 && value) {
					memory = std::min(memory, static_cast<uint64_t>(std::max(0.0, _wtof(value)) * GB));
					free(value);
				}
#endif
				wanted.clear();
				std::ifstream in(UserFolder() / "Plugins.json");
				if (!in) return;
				const nlohmann::json json = nlohmann::json::parse(in, nullptr, false, true);
				if (json.is_object() && json.contains("enabled") && json["enabled"].is_array()) {
					for (const auto& id : json["enabled"]) {
						if (id.is_string()) wanted.insert(id.get<std::string>());
					}
				}
			}

			bool CanEnable(const std::string& id, std::string& why) {
				const Plugin* plugin = Find(id);
				if (!plugin) {
					why = "No such plugin: " + id;
					return false;
				}
				if (memory < plugin->videoMemoryGB * GB * TOLERANCE) {
					char text[256];
					std::snprintf(text, sizeof(text), "Needs a graphics card with at least %u GB of video memory. %s has %.0f GB.",
						plugin->videoMemoryGB, gpu.c_str(), std::floor(memory / GB + 0.5));
					why = text;
					return false;
				}
				if (plugin->nvidia && !isNvidia) {
					why = "Needs an NVIDIA graphics card (it computes with CUDA). This one is " + gpu + ".";
					return false;
				}
#ifndef _WIN32
				why = "Only on Windows";
				return false;
#else
				return true;
#endif
			}

			bool IsEnabled(const std::string& id) {
				std::string why;
				return wanted.count(id) != 0 && CanEnable(id, why);
			}

			bool SetEnabled(const std::string& id, bool enabled, std::string& why) {
				if (enabled && !CanEnable(id, why)) {
					return false;
				}
				if (enabled) wanted.insert(id);
				else wanted.erase(id);
				return Save(why);
			}

			fs::path Folder(const std::string& id) {
				return UserFolder() / "Plugins" / (id == TRELLIS ? "Trellis2" : id == SPEECH ? "Qwen3TTS" : id);
			}

			void Draw(bool* open, const std::function<void(const std::string&)>& openPlugin, float uiScale) {
				if (!ImGui::Begin("Plugins", open)) {
					ImGui::End();
					return;
				}
				ImGui::TextDisabled("%s, %.0f GB of video memory", gpu.c_str(), std::floor(memory / GB + 0.5));
				for (const Plugin& plugin : All()) {
					ImGui::PushID(plugin.id);
					ImGui::SeparatorText(plugin.name);
					std::string why;
					const bool can = CanEnable(plugin.id, why);
					bool enabled = IsEnabled(plugin.id);
					ImGui::BeginDisabled(!can);
					if (ImGui::Checkbox("Enabled", &enabled)) {
						problem.clear();
						SetEnabled(plugin.id, enabled, problem);
					}
					ImGui::EndDisabled();
					if (IsEnabled(plugin.id)) {
						ImGui::SameLine();
						ImGui::Dummy(ImVec2(6.0f * uiScale, 0.0f));
						ImGui::SameLine();
						if (ImGui::Button("Open")) openPlugin(plugin.id);
					}
					ImGui::TextWrapped("%s", plugin.description);
					if (!can) {
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.35f, 1.0f));
						ImGui::TextWrapped("%s", why.c_str());
						ImGui::PopStyleColor();
					}
					ImGui::PopID();
				}
				if (!problem.empty()) {
					ImGui::Spacing();
					ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
					ImGui::TextWrapped("%s", problem.c_str());
					ImGui::PopStyleColor();
				}
				ImGui::End();
			}
		}
	}
}
