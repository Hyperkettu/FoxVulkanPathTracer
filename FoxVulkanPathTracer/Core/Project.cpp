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

#include <compare>
#include <cstdio>
#include <fstream>
#include <set>
#include <sstream>
#include <stdexcept>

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
				std::string notice;
				bool noticeIsProblem = false;

				constexpr const char* ASSET_FOLDERS[] = { "Scenes", "Models", "Textures", "Materials", "Effects", "Prefabs", "Scripts",
					"Sounds", "Animations", "Fonts", "Settings" };
				// Files as they were before a migration changed them
				constexpr const char* BACKUP_FOLDER = ".foxbackup";
				constexpr const char* OPENER_TEXT =
					"{\n  \"comment\": \"Double-click to open this project in Fox Engine. The project itself is FoxProject.json.\"\n}\n";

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

				// --- Migrating a project made or last opened by an older engine ---

				struct EngineVersion {
					int major = 0, minor = 0, patch = 0;
					auto operator<=>(const EngineVersion&) const = default;
				};
				constexpr EngineVersion ENGINE{ FOX_ENGINE_VERSION_MAJOR, FOX_ENGINE_VERSION_MINOR, FOX_ENGINE_VERSION_PATCH };

				bool ParseVersion(const std::string& text, EngineVersion& version) {
					return sscanf_s(text.c_str(), "%d.%d.%d", &version.major, &version.minor, &version.patch) >= 2;
				}

				std::string ReadText(const fs::path& file) {
					std::ifstream in(file, std::ios::binary);
					return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
				}

				void WriteText(const fs::path& file, const std::string& text) {
					std::ofstream out(file, std::ios::binary);
					out << text;
					out.flush();
					if (!out) throw std::runtime_error("cannot write " + file.string());
				}

				// What a migration works on: the project's folder, and where the files it changes are kept as they were
				struct Migration {
					fs::path root;
					fs::path backup;

					// Writes a file of the project (path relative to it), the one there before kept in the backup folder
					void Write(const fs::path& path, const std::string& text) const {
						const fs::path file = root / path;
						if (fs::exists(file)) {
							fs::create_directories((backup / path).parent_path());
							// (One a failed try kept is the older)
							fs::copy_file(file, backup / path, fs::copy_options::skip_existing);
						}
						fs::create_directories(file.parent_path());
						WriteText(file, text);
					}

					void AddMissing(const fs::path& path, const std::string& text) const {
						if (!fs::exists(root / path)) Write(path, text);
					}

					// Lines .gitignore does not have yet
					void Ignore(const std::string& comment, const std::vector<std::string>& lines) const {
						const std::string text = ReadText(root / ".gitignore");
						const std::string newline = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
						std::string added;
						for (const std::string& line : lines) {
							bool there = false;
							std::istringstream in(text);
							for (std::string have; std::getline(in, have);) {
								if (!have.empty() && have.back() == '\r') have.pop_back();
								there = there || have == line;
							}
							if (!there) added += line + newline;
						}
						if (added.empty()) return;
						const bool open = !text.empty() && text.back() != '\n';
						Write(".gitignore", text + (open ? newline : "") + "# " + comment + newline + added);
					}
				};

				// The steps, oldest first: each takes a project from before its version to it. To change what a project is made
				// of, add a step here with the engine's next version (Core/Version.h): it runs once, when a project of an older
				// version is opened. It may throw (the project is then left at its old version, and tried again next time), and
				// running it twice must do no harm. Scenes need none for their format: a file of any older version loads
				// (SceneFile.cpp), and is written as the latest when it is saved.
				struct MigrationStep {
					EngineVersion version;
					const char* what;
					void (*run)(const Migration& project);
				};
				const MigrationStep MIGRATIONS[] = {
					{ { 1, 1, 0 }, "asset folders, Open in Fox Engine file, backups ignored by git", [](const Migration& project) {
						for (const char* sub : ASSET_FOLDERS) fs::create_directories(project.root / sub);
						project.AddMissing(std::string("Open in Fox Engine") + OPENER_EXTENSION, OPENER_TEXT);
						project.Ignore("Files as they were before the project was migrated to a newer engine", { std::string(BACKUP_FOLDER) + "/" });
					} },
				};

				// Scripts/Scripts.csproj refers to the engine's scripting host (IntelliSense): to this engine's if the one it
				// names is gone (the engine moved, or another computer)
				void RepairScriptsProject(const Migration& project) {
					const fs::path path = fs::path("Scripts") / "Scripts.csproj";
					std::string text = ReadText(project.root / path);
					const std::string open = "<HintPath>", close = "</HintPath>";
					const size_t from = text.find(open);
					const size_t to = from == std::string::npos ? from : text.find(close, from);
					if (to == std::string::npos) return;
					const fs::path host = text.substr(from + open.size(), to - from - open.size());
					const fs::path ours = ExecutableDirectory() / "Scripting" / "FoxScripting.dll";
					std::error_code error;
					if (host.filename() != ours.filename() || !host.is_absolute() || fs::exists(host, error) || !fs::exists(ours, error)) return;
					text.replace(from + open.size(), to - from - open.size(), ours.string());
					project.Write(path, text);
				}

				// Brings a project to this engine's version, if it is of an older one
				void Migrate(const fs::path& root) {
					notice.clear();
					noticeIsProblem = false;
					std::string from = "an unknown version";
					std::vector<std::string> done;
					try {
						const std::string text = ReadText(root / PROJECT_FILE);
						nlohmann::ordered_json json = nlohmann::ordered_json::parse(text, nullptr, false, true);
						if (!json.is_object()) throw std::runtime_error(std::string(PROJECT_FILE) + " is not valid JSON");
						EngineVersion version; // None given: before any of them
						if (json.contains("engineVersion") && json["engineVersion"].is_string()) {
							const std::string given = json["engineVersion"].get<std::string>();
							if (!ParseVersion(given, version)) throw std::runtime_error("engineVersion \"" + given + "\" in " + PROJECT_FILE + " is not a version");
							from = given;
						}
						if (version == ENGINE) return;
						if (version > ENGINE) {
							notice = "This project was last opened by a newer Fox Engine (" + from + "): this is " FOX_ENGINE_VERSION_STRING ", which may not read all of it";
							noticeIsProblem = true;
							return;
						}
						const std::string backupName = (from[0] >= '0' && from[0] <= '9' ? from : std::string("before")) + "-to-" FOX_ENGINE_VERSION_STRING;
						const Migration project{ root, root / BACKUP_FOLDER / backupName };
						for (const MigrationStep& step : MIGRATIONS) {
							if (step.version <= version || step.version > ENGINE) continue;
							step.run(project);
							done.push_back(step.what);
						}
						RepairScriptsProject(project);
						// Last: a migration that failed is tried again
						json["engineVersion"] = FOX_ENGINE_VERSION_STRING;
						project.Write(PROJECT_FILE, json.dump(2) + "\n");
						notice = "Project migrated from " + (from[0] >= '0' && from[0] <= '9' ? "Fox Engine " + from : from) + " to Fox Engine " FOX_ENGINE_VERSION_STRING;
						for (size_t i = 0; i < done.size(); i++) notice += (i == 0 ? " (" : "; ") + done[i] + (i + 1 == done.size() ? ")" : "");
					}
					catch (const std::exception& e) {
						notice = std::string("The project could not be migrated to Fox Engine " FOX_ENGINE_VERSION_STRING ": ") + e.what();
						noticeIsProblem = true;
					}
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
				if (separate && !game) Migrate(projectRoot);
				projectName = separate ? ReadName(projectRoot) : std::string("Fox Engine");
				startScene = separate ? ReadStartScene(projectRoot) : std::string();
				if (!game) Remember(projectRoot);
			}

			const fs::path& EngineRoot() { return engineRoot; }
			const fs::path& ProjectRoot() { return projectRoot; }
			bool IsSeparate() { return separate; }
			const std::string& Name() { return projectName; }
			const std::string& SetUpProblem() { return problem; }
			const std::string& Notice(bool& isProblem) {
				isProblem = noticeIsProblem;
				return notice;
			}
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
				for (const char* sub : ASSET_FOLDERS) {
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
				write(root / (std::string("Open in Fox Engine") + OPENER_EXTENSION), OPENER_TEXT);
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
					"*.blend1\n"
					"# Files as they were before the project was migrated to a newer engine\n" +
					std::string(BACKUP_FOLDER) + "/\n");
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

			namespace {
				// The system's dialog for a folder, or for a file of these types ("*.png;*.jpg"; their name shown)
				std::future<fs::path> Pick(const std::string& title, const fs::path& start, bool folder, const std::string& typesName, const std::string& types) {
#ifdef _WIN32
				const HWND owner = GetActiveWindow();
				return std::async(std::launch::async, [title, start, folder, typesName, types, owner] {
				const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
				fs::path picked;
				IFileOpenDialog* dialog = nullptr;
				if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
					DWORD options = 0;
					dialog->GetOptions(&options);
					dialog->SetOptions(options | (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST) | FOS_FORCEFILESYSTEM);
					const std::wstring wideName = fs::path(typesName).native(), wideTypes = fs::path(types).native();
					const COMDLG_FILTERSPEC filter{ wideName.c_str(), wideTypes.c_str() };
					if (!folder && !types.empty()) dialog->SetFileTypes(1, &filter);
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
				(void)folder;
				(void)typesName;
				(void)types;
				return std::async(std::launch::deferred, [] { return fs::path(); });
#endif
			}
			}

			std::future<fs::path> PickFolder(const std::string& title, const fs::path& start) {
				return Pick(title, start, true, {}, {});
			}

			std::future<fs::path> PickFile(const std::string& title, const fs::path& start, const std::string& typesName, const std::string& types) {
				return Pick(title, start, false, typesName, types);
			}
		}
	}
}
