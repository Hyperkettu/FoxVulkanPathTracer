#pragma once

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// What the generator plugins (Trellis.h, Speech.h) share: their downloads, running programs, and texts
		namespace PluginTools {

			// A file a plugin needs: a fixed version, checked against its SHA-256
			struct Download {
				const char* url;
				const char* file;      // Where it goes in the plugin's folder
				uint64_t size;
				const char* sha256;
				const char* unpack;    // A .zip: the folder it is unpacked into (and the .zip deleted); else null
			};

			// What is still to be downloaded (0: everything is there)
			uint64_t BytesMissing(const std::filesystem::path& folder, const std::vector<Download>& downloads);
			// Downloads what is missing, going on from where it was if it was stopped. Throws why if it cannot.
			// setStage: what it is doing, and how far it is (0 to 1; -1: not known)
			void InstallFiles(const std::filesystem::path& folder, const std::vector<Download>& downloads, const std::atomic<bool>& cancelled,
				const std::function<void(const std::string&, float)>& setStage);

			// A file beside the editor's executable
			std::filesystem::path BesideEditor(const char* name);
#ifdef _WIN32
			// Runs a program without a window to its end (or until cancelled), giving each line it prints to onLine, and calling
			// onTick often. folder: where it runs; libraries: searched for its .dlls first. It ends when the editor does.
			// Its exit code; -1 with error set if it did not start, or was cancelled.
			int Run(const std::filesystem::path& program, const std::vector<std::wstring>& arguments, const std::filesystem::path& folder,
				const std::filesystem::path& libraries, const std::atomic<bool>& cancelled, const std::function<void(const std::string&)>& onLine,
				const std::function<void()>& onTick, std::string& error);
#endif

			std::string Utf8(const std::filesystem::path& path);
			std::filesystem::path FromUtf8(const std::string& text);
			// On one line, without spaces at its ends
			std::string Trimmed(const std::string& text);
			// A file name of a text: its first words, letters and digits only. fallback: when it has none
			std::string FileName(const std::string& text, const char* fallback);
			std::string Gigabytes(uint64_t bytes);
		}
	}
}
