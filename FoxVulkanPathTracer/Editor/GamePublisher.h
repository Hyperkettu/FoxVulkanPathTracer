#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Fox {

	namespace Scene::RayTracing { class MainRayTracingScene; }

	namespace Editor {

		// File > Publish Game: the scene open in the editor made into a game that runs without the editor. A folder
		// with the engine's executable (named after the game), its libraries (SDL2 and the C++ runtime too, so it runs
		// on computers without them) and C# host, its assets and Game.json, which makes the engine start as that game
		// (Platform/GameConfig). The copying runs on a thread of its own.
		//
		//   Assets      by default only those the game uses: what the start scene names (models, textures, materials,
		//               effects, prefabs, sounds, fonts, animations, other scenes), followed through the files it names
		//               (a prefab's, a material's textures, a .gltf's buffers and images), what the scripts name in
		//               their strings, and what the engine itself loads (the environment map, the splash image, the
		//               default font, the particle sprites when there are particles). Or every file of the asset folders.
		//   Installer   optionally a Windows setup program for the game (Inno Setup 6), beside the game's folder: it
		//               installs for the user, adds Start menu (and desktop) shortcuts and an entry in Windows' installed
		//               apps to uninstall it from, and offers the .NET runtime's download when the game has scripts.
		class GamePublisher {
		public:
			struct Context {
				Fox::Scene::RayTracing::MainRayTracingScene* scene = nullptr;
				glm::vec3 cameraPosition{ 0.0f };   // The editor's view (saved with the scene)
				glm::vec3 cameraTarget{ 0.0f, 0.0f, -1.0f };
				std::string scenePath;              // The scene file open in the editor (its name is the default game name)
				std::vector<std::string> presets;   // Render presets the game can start with
				int preset = 0;                     // The editor's
				std::string pipeline;               // The editor's render pipeline (the game keeps it)
			};

			// What to publish (the window's fields; MCP's publish_game gives them too)
			struct Options {
				std::string name;                   // The game's (its executable's, its folder's) name
				std::string folder;                 // Where it goes, from the project's folder
				bool fullscreen = true;
				int preset = -1;                    // Of Context::presets; -1: the editor's
				bool onlyUsedAssets = true;         // false: every file of the asset folders
				bool installer = false;             // Also a setup program (needs Inno Setup 6)
				std::string version = "1.0.0";      // The installer's
				std::string publisher;              // The installer's (shown in Windows' installed apps)
			};

			struct Status {
				bool busy = false;
				bool succeeded = false;
				std::string message;                // The last result
				std::string folder;                 // The game published last
				std::string installer;              // Its setup program, if one was made
				uint32_t assetFiles = 0;            // Asset files in it
				uint64_t assetBytes = 0;
				uint32_t leftOutFiles = 0;          // Asset files of the project it did not need
				uint64_t leftOutBytes = 0;
				std::vector<std::string> missing;   // Files the game names that are not there
			};

			GamePublisher();
			~GamePublisher();

			void Draw(bool* open, const Context& context, float uiScale);

			// Starts publishing (false, with the reason, when it cannot start)
			bool Publish(const Context& context, const Options& options, std::string& error);
			Status GetStatus();
			bool IsBusy() const { return busy; }

			// Inno Setup's compiler (ISCC.exe), or empty when it is not installed
			static std::string FindInnoSetup();

		private:
			struct Job {
				std::filesystem::path source, target;
				uintmax_t bytes = 0;
			};
			// Everything the worker thread needs
			struct Plan {
				std::vector<Job> jobs;
				std::filesystem::path output;
				std::string gameConfig, renderSettings;
				std::vector<std::filesystem::path> temporary; // The start scene's files, saved for it into the project
				std::string innoSetup;                        // ISCC.exe; empty: no installer
				std::string installerScript;                  // The .iss
				std::filesystem::path installerFile;          // The setup program it makes
				Status summary;                               // What the result tells (asset counts, missing files)
			};

			void Run(Plan plan);

			char name[64] = {};
			char folder[512] = {};
			char version[32] = "1.0.0";
			char publisherName[64] = {};
			bool fullscreen = true;
			bool onlyUsedAssets = true;
			bool installer = false;
			int preset = -1;
			bool initialized = false;
			std::string innoSetup; // Looked for when the window opens, and on Look again

			std::thread worker;
			std::atomic<bool> busy{ false };
			std::atomic<int> phase{ 0 }; // 1: copying, 2: making the installer
			std::atomic<uint64_t> bytesDone{ 0 }, bytesTotal{ 0 };
			std::atomic<uint32_t> filesDone{ 0 }, filesTotal{ 0 };
			double installerStarted = 0.0;
			std::mutex mutex;
			Status status;
			std::string executable; // The published game's executable's file name
		};
	}
}
