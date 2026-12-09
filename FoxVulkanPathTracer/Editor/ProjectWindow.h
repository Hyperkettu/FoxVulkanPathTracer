#pragma once

#include <filesystem>
#include <future>
#include <string>

namespace Fox {

	namespace Editor {

		// File > New Project... and Open Project...: a game's project in a folder of its own (see Core/Project.h).
		// The editor opens a project by starting again on it: this one quits, so the scene is to be saved first.
		class ProjectWindow {
		public:
			void ShowNew();
			void ShowOpen();
			void Draw(float uiScale);
			// Opens the project in folder (starts the editor on it, then quits). False with message set if not.
			static bool Switch(const std::filesystem::path& folder, std::string& message);

		private:
			enum class Tab { New, Open };
			bool open = false;
			Tab tab = Tab::Open;
			bool selectTab = false;
			char name[128] = {};
			char folder[1024] = {};
			std::string message;
			bool failed = false;
			std::future<std::filesystem::path> picking; // The folder dialog, while it is open
		};
	}
}
