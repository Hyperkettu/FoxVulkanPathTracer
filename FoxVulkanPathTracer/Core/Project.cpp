#include "FoxRenderer.h"

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#include <shobjidl.h>
#include <shlobj.h>
#endif

#include <fstream>
#include <set>

#include "FoxVulkanPathTracer/Core/Version.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

namespace Fox {

	namespace Core {

		namespace Project {

			namespace fs = std::filesystem;

			namespace {
				fs::path engineRoot;
				fs::path projectRoot;
				std::string projectName;
				std::string startScene;
				std::string problem;
				bool separate = false;

				fs::path ExecutableDirectory() {
#ifdef _WIN32
					wchar_t path[MAX_PATH];
					const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
					return fs::path(std::wstring(path, length)).parent_path();
#else
					return fs::current_path();
#endif
				}

				// The engine's folder: where its compiled shaders are
				bool IsEngineFolder(const fs::path& folder) {
					std::error_code error;
					return fs::is_regular_file(folder / "Shaders" / "raygen.spv", error);
				}

				fs::path Canonical(const fs::path& path) {
					std::error_code error;
					fs::path result = fs::weakly_canonical(fs::absolute(path, error), error);
					return error ? path : result;
				}

				// The command line's arguments (wide on Windows: folders with any letters in their names)
				std::vector<fs::path> Arguments() {
					std::vector<fs::path> arguments;
#ifdef _WIN32
					int count = 0;
					if (LPWSTR* list = CommandLineToArgvW(GetCommandLineW(), &count)) {
						for (int i = 1; i < count; i++) arguments.emplace_back(list[i]);
						LocalFree(list);
					}
#endif
					return arguments;
				}

				std::string ReadName(const fs::path& folder) {
					std::error_code error;
					std::ifstream in(folder / PROJECT_FILE);
					if (in) {
						const nlohmann::json json = nlohmann::json::parse(in, nullptr, false, true);
						if (json.is_object() && json.value("name", std::string()).size() > 0) {
							return json.value("name", std::string());
						}
					}
					const std::string name = folder.filename().string();
					return name.empty() ? std::string("Project") : name;
				}

				std::string ReadStartScene(const fs::path& folder) {
					std::ifstream in(folder / PROJECT_FILE);
					if (!in) return {};
					const nlohmann::json json = nlohmann::json::parse(in, nullptr, false, true);
					if (!json.is_object() || !json.contains("startScene") || !json["startScene"].is_string()) return {};
					return json["startScene"].get<std::string>();
				}

				fs::path RecentFile() {
#ifdef _WIN32
					wchar_t* value = nullptr;
					size_t length = 0;
					fs::path folder;
					if (_wdupenv_s(&value, &length, L"LOCALAPPDATA") == 0 && value) {
						folder = fs::path(value) / "FoxEngine";
						free(value);
					}
					return folder.empty() ? fs::path() : folder / "Projects.json";
#else
					return {};
#endif
				}

				std::vector<fs::path> ReadRecent() {
					std::vector<fs::path> folders;
					const fs::path file = RecentFile();
					std::ifstream in(file);
					if (!in) return folders;
					const nlohmann::json json = nlohmann::json::parse(in, nullptr, false, true);
					if (json.is_object() && json.contains("recent") && json["recent"].is_array()) {
						for (const auto& item : json["recent"]) {
							if (item.is_string()) folders.push_back(fs::path(item.get<std::string>()));
						}
					}
					return folders;
				}

				void Remember(const fs::path& folder) {
					const fs::path file = RecentFile();
					if (file.empty()) return;
					std::vector<fs::path> folders = ReadRecent();
					folders.erase(std::remove(folders.begin(), folders.end(), folder), folders.end());
					folders.insert(folders.begin(), folder);
					if (folders.size() > 12) folders.resize(12);
					nlohmann::json json;
					json["recent"] = nlohmann::json::array();
					for (const fs::path& f : folders) json["recent"].push_back(f.generic_string());
					std::error_code error;
					fs::create_directories(file.parent_path(), error);
					std::ofstream(file) << json.dump(2);
				}

				// Double-clicking a project opens it (per user, no administrator): a .foxproject file opens its folder's
				// project, and FoxProject.json gets "Open in Fox Engine" on its right-click menu (.json files are other
				// programs' to open). Written again only when this editor is not the one registered.
				void RegisterFileTypes() {
#ifdef _WIN32
					wchar_t exe[MAX_PATH];
					const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
					if (length == 0 || length >= MAX_PATH) return;
					const std::wstring path(exe, length);
					const std::wstring command = L"\"" + path + L"\" \"%1\"";
					const std::wstring icon = L"\"" + path + L"\",0";

					wchar_t current[1024] = {};
					DWORD size = sizeof(current);
					if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Classes\\FoxEngine.Project\\shell\\open\\command", nullptr,
						RRF_RT_REG_SZ, nullptr, current, &size) == ERROR_SUCCESS && command == current) {
						return;
					}
					auto set = [](const wchar_t* key, const wchar_t* name, const std::wstring& value) {
						RegSetKeyValueW(HKEY_CURRENT_USER, key, name, REG_SZ, value.c_str(),
							static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t)));
					};
					set(L"Software\\Classes\\.foxproject", nullptr, L"FoxEngine.Project");
					set(L"Software\\Classes\\FoxEngine.Project", nullptr, L"Fox Engine Project");
					set(L"Software\\Classes\\FoxEngine.Project\\DefaultIcon", nullptr, icon);
					set(L"Software\\Classes\\FoxEngine.Project\\shell\\open\\command", nullptr, command);
					const wchar_t* verb = L"Software\\Classes\\SystemFileAssociations\\.json\\shell\\FoxEngine.Open";
					set(verb, nullptr, L"Open in Fox Engine");
					set(verb, L"Icon", icon);
					set(verb, L"AppliesTo", L"System.FileName:=\"" + std::wstring(L"FoxProject.json") + L"\"");
					set(L"Software\\Classes\\SystemFileAssociations\\.json\\shell\\FoxEngine.Open\\command", nullptr, command);
					SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
#endif
				}

				bool IsRelative(const std::string& path) {
					return !path.empty() && !fs::path(path).is_absolute() && !fs::path(path).has_root_name();
				}

				void Collect(const fs::path& root, const std::string& folder, bool recursive, bool folders, std::set<std::string>& out) {
					std::error_code error;
					const bool absolute = fs::path(folder).is_absolute();
					const fs::path base = absolute ? fs::path(folder) : root / fs::path(folder);
					if (!fs::is_directory(base, error)) return;
					auto take = [&](const fs::directory_entry& entry) {
						std::error_code typeError;
						if (folders ? entry.is_directory(typeError) : entry.is_regular_file(typeError)) {
							// A folder given in full: its files in full too
							out.insert(absolute ? entry.path().lexically_normal().generic_string()
								: fs::relative(entry.path(), root, typeError).lexically_normal().generic_string());
						}
					};
					if (recursive) {
						for (auto it = fs::recursive_directory_iterator(base, fs::directory_options::skip_permission_denied, error);
							!error && it != fs::recursive_directory_iterator(); it.increment(error)) {
							take(*it);
						}
					}
					else {
						for (const auto& entry : fs::directory_iterator(base, error)) take(entry);
					}
				}

				std::vector<std::string> List(const std::string& folder, bool recursive, bool folders) {
					std::set<std::string> found;
					Collect(projectRoot.empty() ? fs::current_path() : projectRoot, folder, recursive, folders, found);
					if (separate && !fs::path(folder).is_absolute()) Collect(engineRoot, folder, recursive, folders, found);
					return std::vector<std::string>(found.begin(), found.end());
				}
			}

			void SetUp(bool game) {
				const fs::path started = Canonical(fs::current_path());
				const fs::path exeDirectory = Canonical(ExecutableDirectory());

				// The engine: the folder started in (Visual Studio starts it in the source folder), beside the executable
				// (installed, published), or the source folder from the build's output (x64/Release)
				engineRoot.clear();
				for (const fs::path& candidate : { started, exeDirectory, exeDirectory / ".." / ".." / "FoxVulkanPathTracer",
					exeDirectory / ".." / "FoxVulkanPathTracer" }) {
					if (IsEngineFolder(candidate)) {
						engineRoot = Canonical(candidate);
						break;
					}
				}
				if (engineRoot.empty()) engineRoot = started;

				fs::path project;
				if (!game) {
					const std::vector<fs::path> arguments = Arguments();
					for (size_t i = 0; i < arguments.size(); i++) {
						const std::wstring argument = arguments[i].native();
						if (argument == L"--project" && i + 1 < arguments.size()) {
							project = arguments[++i];
						}
						else if (argument.rfind(L"--project=", 0) == 0) {
							project = argument.substr(10);
						}
						else if (arguments[i].filename() == PROJECT_FILE || arguments[i].extension() == OPENER_EXTENSION) {
							project = arguments[i].parent_path(); // Opened with its project file, or double-clicked
						}
						else if (fs::is_directory(arguments[i]) && project.empty()) {
							project = arguments[i]; // A folder dropped on the executable
						}
					}
					std::error_code error;
					if (!project.empty()) {
						project = Canonical(project);
						if (project == engineRoot) {
							project.clear(); // The engine's own (its samples)
						}
						else if (!fs::is_regular_file(project / PROJECT_FILE, error)) {
							problem = project.string() + " is not a project (it has no " + PROJECT_FILE + ")";
							project.clear();
						}
					}
					else if (fs::is_regular_file(started / PROJECT_FILE, error)) {
						project = started;
					}
					else if (problem.empty()) {
						// Started plainly: the project last open (the engine's samples if that is gone)
						for (const fs::path& folder : ReadRecent()) {
							if (fs::is_regular_file(folder / PROJECT_FILE, error) || IsEngineFolder(folder)) {
								project = Canonical(folder);
								break;
							}
						}
						if (project == engineRoot) project.clear();
					}
					RegisterFileTypes();
				}
				projectRoot = project.empty() ? engineRoot : project;
				separate = projectRoot != engineRoot;
				std::error_code error;
				if (Canonical(fs::current_path()) != projectRoot) fs::current_path(projectRoot, error);
				projectName = separate ? ReadName(projectRoot) : std::string("Fox Engine");
				startScene = separate ? ReadStartScene(projectRoot) : std::string();
				if (!game) Remember(projectRoot);
			}

			const fs::path& EngineRoot() { return engineRoot; }
			const fs::path& ProjectRoot() { return projectRoot; }
			bool IsSeparate() { return separate; }
			const std::string& Name() { return projectName; }
			const std::string& SetUpProblem() { return problem; }
			const std::string& StartScene() { return startScene; }

			void SetStartScene(const std::string& scene) {
				if (scene == startScene) return;
				startScene = scene;
				if (!separate) return;
				// The rest of the file as it is (in its order); one that cannot be read is not written over
				const fs::path file = projectRoot / PROJECT_FILE;
				nlohmann::ordered_json json;
				{
					std::ifstream in(file);
					if (!in) return;
					json = nlohmann::ordered_json::parse(in, nullptr, false, true);
				}
				if (!json.is_object()) return;
				if (scene.empty()) json.erase("startScene");
				else json["startScene"] = scene;
				std::ofstream(file, std::ios::binary) << json.dump(2) << "\n";
			}

			std::string Resolve(const std::string& path) {
				if (!separate || !IsRelative(path)) return path;
				std::error_code error;
				const fs::path relative = fs::path(path);
				if (fs::exists(relative, error)) return path;
				const fs::path engine = engineRoot / relative;
				if (fs::exists(engine, error)) return engine.generic_string();
				return path;
			}

			bool Exists(const std::string& path) {
				std::error_code error;
				return !path.empty() && fs::exists(fs::path(Resolve(path)), error);
			}

			fs::path EnginePath(const std::string& relative) {
				return engineRoot.empty() ? fs::path(relative) : engineRoot / fs::path(relative);
			}

			bool FromEngine(const std::string& path) {
				return separate && IsRelative(path) && Resolve(path) != path;
			}

			std::vector<std::string> ListFiles(const std::string& folder, bool recursive) {
				return List(folder, recursive, false);
			}

			std::vector<std::string> ListFolders(const std::string& folder) {
				return List(folder, false, true);
			}

			bool Create(const fs::path& folder, const std::string& name, std::string& error) {
				std::error_code failed;
				const fs::path root = Canonical(folder);
				if (root.empty()) {
					error = "Choose a folder for the project.";
					return false;
				}
				if (root == engineRoot || IsEngineFolder(root)) {
					error = "That is the engine's folder: choose another one.";
					return false;
				}
				fs::create_directories(root, failed);
				if (failed) {
					error = "Cannot make " + root.string() + ": " + failed.message();
					return false;
				}
				if (fs::is_regular_file(root / PROJECT_FILE, failed)) {
					return true; // A project already: opened as it is
				}
				for (const char* sub : { "Scenes", "Models", "Textures", "Materials", "Effects", "Prefabs", "Scripts", "Sounds",
					"Animations", "Fonts", "Settings" }) {
					fs::create_directories(root / sub, failed);
				}
				auto write = [&](const fs::path& file, const std::string& text) {
					std::error_code exists;
					if (fs::exists(file, exists)) return true; // Theirs: kept
					std::ofstream out(file, std::ios::binary);
					out << text;
					return static_cast<bool>(out);
				};
				nlohmann::json project;
				project["name"] = name.empty() ? root.filename().string() : name;
				project["engineVersion"] = FOX_ENGINE_VERSION_STRING;
				if (!write(root / PROJECT_FILE, project.dump(2) + "\n")) {
					error = "Cannot write " + (root / PROJECT_FILE).string();
					return false;
				}
				// Double-click it to open the project (FoxProject.json itself opens in a text editor)
				write(root / (std::string("Open in Fox Engine") + OPENER_EXTENSION),
					"{\n  \"comment\": \"Double-click to open this project in Fox Engine. The project itself is FoxProject.json.\"\n}\n");
				write(root / ".gitignore",
					"# Written by the Fox Engine editor\n"
					"Editor.log\n"
					"Game.log\n"
					"# The editor's AI agent (MCP) server: per machine, may hold an access token\n"
					"Settings/Mcp.json\n"
					"# Start scenes being published\n"
					"Scenes/Start/\n"
					"# Build output of the scripts' IDE project\n"
					"Scripts/bin/\n"
					"Scripts/obj/\n"
					"# Blender's backups\n"
					"*.blend1\n");
				// IntelliSense for the scripts: the engine's scripting host, where this editor runs
				const fs::path host = ExecutableDirectory() / "Scripting" / "FoxScripting.dll";
				write(root / "Scripts" / "Scripts.csproj",
					"<Project Sdk=\"Microsoft.NET.Sdk\">\n\n"
					"  <!-- For editing the scripts in an IDE (IntelliSense, errors as you type, go to definition in the Fox API). The\n"
					"       engine does not use this file: it compiles Scripts/*.cs itself and reloads them whenever one is saved. -->\n"
					"  <PropertyGroup>\n"
					"    <TargetFramework>net10.0</TargetFramework>\n"
					"    <Nullable>disable</Nullable>\n"
					"    <AllowUnsafeBlocks>true</AllowUnsafeBlocks>\n"
					"  </PropertyGroup>\n\n"
					"  <ItemGroup>\n"
					"    <Reference Include=\"FoxScripting\">\n"
					"      <HintPath>" + host.string() + "</HintPath>\n"
					"    </Reference>\n"
					"  </ItemGroup>\n\n"
					"</Project>\n");
				return true;
			}

			bool Launch(const fs::path& folder, std::string& error) {
#ifdef _WIN32
				wchar_t exe[MAX_PATH];
				const DWORD length = GetModuleFileNameW(nullptr, exe, MAX_PATH);
				const fs::path root = Canonical(folder);
				std::wstring command = L"\"" + std::wstring(exe, length) + L"\" --project \"" + root.native() + L"\"";
				STARTUPINFOW startup{ sizeof(STARTUPINFOW) };
				PROCESS_INFORMATION process{};
				if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, 0, nullptr, root.c_str(), &startup, &process)) {
					error = "Cannot start the editor (error " + std::to_string(GetLastError()) + ")";
					return false;
				}
				CloseHandle(process.hThread);
				CloseHandle(process.hProcess);
				return true;
#else
				(void)folder;
				error = "Opening another project starts the editor again: Windows only";
				return false;
#endif
			}

			std::vector<fs::path> Recent() {
				// Read once (the menus ask every frame; the list changes only when an editor starts)
				static const std::vector<fs::path> folders = [] {
					std::vector<fs::path> found;
					for (const fs::path& folder : ReadRecent()) {
						std::error_code error;
						if (fs::is_regular_file(folder / PROJECT_FILE, error) || IsEngineFolder(folder)) found.push_back(folder);
					}
					return found;
				}();
				return folders;
			}

			std::future<fs::path> PickFolder(const std::string& title, const fs::path& start) {
#ifdef _WIN32
				const HWND owner = GetActiveWindow();
				return std::async(std::launch::async, [title, start, owner] {
				const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
				fs::path picked;
				IFileOpenDialog* dialog = nullptr;
				if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
					DWORD options = 0;
					dialog->GetOptions(&options);
					dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
					const std::wstring wideTitle = fs::path(title).native();
					dialog->SetTitle(wideTitle.c_str());
					std::error_code error;
					if (!start.empty() && fs::is_directory(start, error)) {
						IShellItem* item = nullptr;
						if (SUCCEEDED(SHCreateItemFromParsingName(Canonical(start).c_str(), nullptr, IID_PPV_ARGS(&item)))) {
							dialog->SetFolder(item);
							item->Release();
						}
					}
					if (SUCCEEDED(dialog->Show(owner))) {
						IShellItem* result = nullptr;
						if (SUCCEEDED(dialog->GetResult(&result))) {
							PWSTR path = nullptr;
							if (SUCCEEDED(result->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
								picked = path;
								CoTaskMemFree(path);
							}
							result->Release();
						}
					}
					dialog->Release();
				}
				if (SUCCEEDED(com)) CoUninitialize();
				return picked;
				});
#else
				(void)title;
				(void)start;
				return std::async(std::launch::deferred, [] { return fs::path(); });
#endif
			}
		}
	}
}
