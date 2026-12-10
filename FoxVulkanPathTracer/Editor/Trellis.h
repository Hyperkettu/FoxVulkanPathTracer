#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct ImTextureData;

namespace Fox {

	namespace Editor {

		// The TRELLIS.2 plugin (Editor/Plugins.h): 3D models from a description or images, with Microsoft's TRELLIS.2 model.
		// TRELLIS.2 only takes images, so a description is first drawn as an image by a second model (FLUX.2 klein 4B).
		//
		// Everything runs as C++ programs without a window, started by this class on a thread of its own:
		//   FoxTrellis.exe  beside the editor's executable: ThirdParty/trellis (trellis.cpp), built with the solution
		//   sd-cli.exe      stable-diffusion.cpp's, downloaded
		// Programs of their own so that their video memory is freed when they end, stopping one is ending it, and one that
		// fails does not take the editor with it. They end when the editor does.
		// The models (about 25 GB) and libraries are downloaded by Install into Plugins::Folder.
		class TrellisGenerator {
		public:
			enum class Quality { Fast, Standard, High };

			struct Request {
				std::string text;                           // What to make; may be empty if there is a front image
				std::filesystem::path front, side, back;    // Images; empty: none. side and back are only references of front
				bool sideFacesLeft = true;                  // In the side image the front of the model is at the left
				bool applyText = true;                      // With both: the images are redrawn to match the text first
				std::string name;                           // The model's file name; empty: from the text or the front image
				Quality quality = Quality::Standard;
				uint32_t seed = 42;
				int faces = 0;                              // Triangles; 0: the quality's
			};

			struct Status {
				enum class Task { None, Install, Generate };
				Task task = Task::None;         // Running now
				std::string stage;              // What it is doing
				float progress = -1.0f;         // 0 to 1 of the stage, -1: not known
				double seconds = 0.0;           // Since it started
				bool failed = false;
				std::string message;            // The last result, or why it failed
				std::string model;              // The model made last: its path from the project's folder (Models/....glb)
				std::filesystem::path drawn;    // The front image drawn for it, if one was
				uint32_t models = 0;            // Made so far
			};

			TrellisGenerator() = default;
			~TrellisGenerator();

			// All of its files are there. Looked at every few seconds at most.
			bool IsInstalled();
			uint64_t BytesToDownload(); // What Install would download
			static const char* ProgramProblem(); // FoxTrellis.exe is not there: why, else null

			// Start it on its thread. False with error set if not (one is running, something is missing)
			bool Install(std::string& error);
			bool Generate(const Request& request, std::string& error);
			void Cancel();
			bool IsBusy() const { return busy; }
			Status GetStatus();

		private:
			bool Start(Status::Task task, std::function<void()> run, std::string& error);
			void RunInstall();
			void RunGenerate(Request request);
			void SetStage(const std::string& stage, float progress = -1.0f);
			void CheckFiles(bool now);

			std::thread worker;
			std::atomic<bool> busy{ false }, cancelled{ false };
			std::mutex mutex;
			Status status;
			std::chrono::steady_clock::time_point started;
			std::atomic<bool> checked{ false };
			std::chrono::steady_clock::time_point checkedAt;
			uint64_t missing = 0;
		};

		// Window > Generate 3D Model: the description, the images (front, side, back), and what is being made
		class TrellisWindow {
		public:
			// addToScene: puts the model (Models/....glb) in the scene. modelMade: one was just written
			void Draw(bool* open, TrellisGenerator& generator, const std::function<void(const std::string&)>& addToScene,
				const std::function<void(const std::string&)>& modelMade, float uiScale);

		private:
			// An image shown in the window
			struct Preview {
				std::filesystem::path path;
				ImTextureData* texture = nullptr;
				std::string problem;
			};
			void Show(Preview& preview, const std::filesystem::path& path);
			void ReleaseOld();
			void DrawInstall(TrellisGenerator& generator);
			void DrawSlot(const char* label, const char* hint, Preview& preview, int index, float size, bool optional);

			char text[2048] = {};
			char name[96] = {};
			Preview images[3]; // Front, side, back
			Preview drawn;     // The front image made from the text
			bool sideFacesLeft = true;
			bool applyText = true;
			int quality = 1;
			int seed = 42;
			int faces = 0;
			bool addWhenDone = true;
			uint32_t modelsSeen = 0;
			std::string error;
			std::vector<ImTextureData*> dying; // Textures until the GPU is done with them
			std::future<std::filesystem::path> picking;
			int pickingFor = -1;
		};
	}
}
