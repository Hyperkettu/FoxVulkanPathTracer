#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace Fox {

	namespace Audio { class AudioEngine; }

	namespace Editor {

		// The Qwen3-TTS plugin (Editor/Plugins.h): a text said aloud by Alibaba's Qwen3-TTS 1.7B VoiceDesign, in a voice made
		// from a description of it.
		//
		// FoxSpeech.exe (ThirdParty/qwentts, built with the solution) does it, started without a window by this class on a
		// thread of its own: its video memory is free again when it ends, and stopping is ending it. It computes with Vulkan,
		// or on the processor. The model (2.3 GB) is downloaded by Install into Plugins::Folder.
		class SpeechGenerator {
		public:
			struct Request {
				std::string text;       // What to say
				std::string voice;      // Who says it, and how: the description the model makes the voice from
				std::string language;   // One of LANGUAGES; empty: as the text is
				int seed = -1;          // Another one is another voice of the same description; below 0: a random one
				float variation = 0.9f; // How freely it speaks (the model's temperature)
				bool processor = false; // Not on the graphics card
				std::string saveAs;     // Saved with this name when done; empty: only a take
			};

			// One it has said: a .wav in the plugin's folder until the editor ends, unless it is saved
			struct Take {
				int number = 0;
				Request request;             // Its seed is the one it was made with
				std::filesystem::path file;
				float seconds = 0.0f;        // Its length
				std::string saved;           // Where it was saved in the project (Sounds/Speech/....wav); empty: not
			};

			struct Status {
				enum class Task { None, Install, Generate };
				Task task = Task::None;         // Running now
				std::string stage;              // What it is doing
				float progress = -1.0f;         // 0 to 1 of the stage, -1: not known
				double seconds = 0.0;           // Since it started
				bool failed = false;
				std::string message;            // The last result, or why it failed
				int takes = 0;                  // Made so far
				int saves = 0;                  // Saved so far
			};

			static const std::vector<const char*>& Languages(); // What it speaks ("English", ...)

			SpeechGenerator() = default;
			~SpeechGenerator();

			// Its model is there. Looked at every few seconds at most.
			bool IsInstalled();
			uint64_t BytesToDownload(); // What Install would download
			static const char* ProgramProblem(); // FoxSpeech.exe is not there: why, else null

			// Start it on its thread. False with error set if not (one is running, something is missing)
			bool Install(std::string& error);
			bool Generate(const Request& request, std::string& error);
			void Cancel();
			bool IsBusy() const { return busy; }
			Status GetStatus();
			std::vector<Take> GetTakes(); // The newest first

			// Copies a take into the project: Sounds/Speech/<name>.wav (name_2 if there is one). Empty name: from its text.
			// Its path from the project's folder; empty with error set if it cannot
			std::string Save(int take, const std::string& name, std::string& error);
			void Discard(int take); // Forgets it and deletes its file (not what was saved of it)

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
			std::vector<Take> takes;
			std::filesystem::path takesFolder; // This editor's own
			std::chrono::steady_clock::time_point started;
			std::atomic<bool> checked{ false };
			std::chrono::steady_clock::time_point checkedAt;
			uint64_t missing = 0;
		};

		// Window > Generate Speech: the text, the voice, its tone, and the takes to listen to and save
		class SpeechWindow {
		public:
			// audio: plays the takes (null: no sound device). saved: one was just saved in the project (Sounds/Speech/....wav)
			void Draw(bool* open, SpeechGenerator& generator, Audio::AudioEngine* audio, const std::function<void(const std::string&)>& saved,
				float uiScale);

		private:
			void DrawInstall(SpeechGenerator& generator);
			void DrawVoice();
			void DrawTone();
			void DrawTakes(SpeechGenerator& generator, Audio::AudioEngine* audio, float uiScale);
			std::string Description() const; // Of the voice and the tone, as the model gets it
			void Play(Audio::AudioEngine* audio, const SpeechGenerator::Take& take);

			char text[4096] = {};
			int language = 0;           // 0: as the text is, else Languages()[language - 1]
			// The voice: indices of the choices in Speech.cpp (0: not said)
			int gender = 0, age = 0, pitch = 0, timbre = 0;
			char accent[96] = {};
			char voiceDetails[512] = {};
			// The tone
			int emotion = 0, strength = 1, pace = 0, loudness = 0;
			char toneDetails[512] = {};
			bool ownDescription = false; // Written by hand instead
			char description[1536] = {};

			bool randomSeed = true;
			int seed = 42;
			float variation = 0.9f;
			bool processor = false;
			bool playWhenDone = true;

			int takesSeen = 0, savesSeen = 0;
			int playing = 0;            // The take being played
			int64_t sound = 0;
			int naming = 0;             // The take a name is being given to
			char name[96] = {};
			std::string error, notice;
		};
	}
}
