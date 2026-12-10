#pragma once

#include <filesystem>
#include <future>
#include <string>
#include <vector>

namespace Fox {
	namespace Core {
		// Two roots: the engine's folder (its compiled shaders and built-in assets: the sky, particle sprites, the
		// default tree textures, fonts) and the project's (a game's own scenes, models, textures, scripts and settings,
		// which can be a git repository of its own). The working directory is the project's, so the paths in scenes and
		// settings stay relative to it, and whatever the editor writes goes there. A file is opened from the project if
		// it has it, else from the engine (Resolve): a project uses the built-in assets without copying them, and
		// overrides one by having a file of the same path. Without a project of its own, the engine's folder is the
		// project (the demo scenes).
		namespace Project {
			// The file that makes a folder a project: {"name": "..."}
			constexpr const char* PROJECT_FILE = "FoxProject.json";
			// A file of this extension opens its folder's project when double-clicked
			constexpr const char* OPENER_EXTENSION = ".foxproject";

			// Finds both roots and makes the project's the working directory. A published game (Game.json, already
			// the working directory) is both. The editor: --project <folder> (or a FoxProject.json given as the
			// first argument), else the folder it was started in if that is a project, else the engine's folder.
			void SetUp(bool game);
			const std::filesystem::path& EngineRoot();
			const std::filesystem::path& ProjectRoot();
			// A project in a folder of its own (not the engine's)
			bool IsSeparate();
			// The project's name (its FoxProject.json, else its folder's name)
			const std::string& Name();
			// The scene its published game starts with (Scenes/....json), chosen in the Publish Game window and kept in
			// FoxProject.json; empty: the scene open in the editor. The engine's own is only for this session.
			const std::string& StartScene();
			void SetStartScene(const std::string& scene);
			// Set up failed for the folder asked for (the engine's folder is the project instead): why, else empty
			const std::string& SetUpProblem();
			// What opening the project did to it: a project of an older engine (FoxProject.json's engineVersion) is migrated
			// to this one's version (the steps are in Project.cpp), what it changes kept in .foxbackup/. Empty: nothing.
			// isProblem: it could not be, or the project is of a newer engine
			const std::string& Notice(bool& isProblem);

			// A relative path as it is opened: the project's file if it is there, else the engine's (its full path),
			// else the path as it was (so failures name it). Full paths and empty ones are as they are.
			std::string Resolve(const std::string& path);
			// Resolve's file is there
			bool Exists(const std::string& path);
			// The project's file or the engine's, without looking at the project (shaders)
			std::filesystem::path EnginePath(const std::string& relative);
			// The file came from the engine's folder (Resolve found it only there)
			bool FromEngine(const std::string& path);

			// Files under a folder of both roots, as relative paths with forward slashes ("Textures/a/b.png"), each
			// once (the project's where both have one), sorted. recursive: in its subfolders too.
			std::vector<std::string> ListFiles(const std::string& folder, bool recursive);
			// Its subfolders (not recursive), the same way
			std::vector<std::string> ListFolders(const std::string& folder);

			// A new project in folder (made if needed; one already there is left as it is): FoxProject.json, the asset
			// folders, a .gitignore and an IDE project for its scripts. False with error set if it cannot be made.
			bool Create(const std::filesystem::path& folder, const std::string& name, std::string& error);
			// Starts another editor on the project in folder (the caller then quits). False with error set if not.
			bool Launch(const std::filesystem::path& folder, std::string& error);
			// Projects opened before, the latest first (those still there)
			std::vector<std::filesystem::path> Recent();
			// A folder picked in the system's dialog; empty if cancelled
			// Shown on a thread of its own: Windows' dialogs need a single-threaded COM apartment, and the main thread is
			// multithreaded (the audio's). The future holds the folder, or nothing if cancelled.
			std::future<std::filesystem::path> PickFolder(const std::string& title, const std::filesystem::path& start = {});
			// The same for a file of these types ("*.png;*.jpg"), called typesName in the dialog
			std::future<std::filesystem::path> PickFile(const std::string& title, const std::filesystem::path& start, const std::string& typesName,
				const std::string& types);
		}
	}
}
