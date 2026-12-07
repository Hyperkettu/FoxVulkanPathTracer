#pragma once

#include <string>

struct SDL_Cursor;

namespace Fox {

	namespace Platform {

		// The game's own mouse cursor: an image (png, jpg, tga...) made into the system's pointer (an SDL colour cursor),
		// scaled to a size, pointing from a hotspot. While it is in use, the editor's UI (Dear ImGui) leaves the pointer
		// alone; when it is not, the system's arrow is back and ImGui sets its shapes again.
		class MouseCursor {
		public:
			struct Request {
				std::string image;   // Empty: the system's arrow
				int hotspotX = 0;    // In the image's own pixels, from its top left corner
				int hotspotY = 0;
				int size = 32;       // Pixels on the screen: the image's longer side
				bool visible = true; // Off: no pointer shows (it still points and clicks)
			};

			MouseCursor() = default;
			MouseCursor(const MouseCursor&) = delete;
			MouseCursor& operator=(const MouseCursor&) = delete;
			~MouseCursor();

			// Every frame. active: the game's cursor applies (outside edit mode, or its preview); otherwise the editor's.
			// The image is loaded and the cursor made only when what is asked for changes.
			void Update(bool active, const Request& request);

			// The image could not be loaded: why (empty when it could)
			static const std::string& GetError() { return error; }

			// The editor's preview (Environment window > Mouse cursor): the game's cursor over the scene in edit mode too
			static inline bool preview = false;

		private:
			void Release();
			bool Make(const Request& request);

			SDL_Cursor* cursor = nullptr;
			std::string made;      // What the cursor was made from (image, hotspot and size): made again when it changes
			bool active = false;
			int shown = -1;        // SDL_ShowCursor as set last (-1: not yet)
			static inline std::string error;
		};
	}
}
