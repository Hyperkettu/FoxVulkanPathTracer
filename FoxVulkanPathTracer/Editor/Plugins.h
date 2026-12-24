#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// Window > Plugins: parts of the editor that are off until they are turned on, because they need much of the computer
		// or large downloads. A plugin can only be turned on when the graphics card is good enough for it. Which are on is
		// kept for the user (%LOCALAPPDATA%/FoxEngine/Plugins.json), for all projects. Published games have no plugins.
		namespace Plugins {

			struct Plugin {
				const char* id;
				const char* name;
				const char* description;
				uint32_t videoMemoryGB; // The graphics card needs at least this much of its own memory
				bool nvidia;            // And must be NVIDIA's (it computes with CUDA)
			};

			// The TRELLIS.2 model generator (Editor/Trellis.h)
			constexpr const char* TRELLIS = "trellis2";
			// The Qwen3-TTS speech generator (Editor/Speech.h)
			constexpr const char* SPEECH = "qwen3-tts";

			// What the graphics card is (once, when it is known). Reads which plugins are on.
			void SetUp(const std::string& gpuName, uint64_t videoMemory, bool nvidia);
			const std::vector<Plugin>& All();

			// The graphics card is good enough for it; if not, why says what it lacks
			bool CanEnable(const std::string& id, std::string& why);
			// Turned on (and the graphics card is good enough)
			bool IsEnabled(const std::string& id);
			// False with why set if it cannot be turned on
			bool SetEnabled(const std::string& id, bool enabled, std::string& why);

			// Where a plugin keeps its downloaded files
			std::filesystem::path Folder(const std::string& id);

			// The window. openPlugin: a plugin's Open button
			void Draw(bool* open, const std::function<void(const std::string&)>& openPlugin, float uiScale);
		}
	}
}
