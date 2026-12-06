#pragma once

#include <cstdint>
#include <streambuf>
#include <string>
#include <vector>

namespace Fox {

	namespace Editor {

		// Window > Log: what the engine prints (std::cout, std::cerr), also in Editor.log and on the console
		namespace Log {

			// Collects what is written to it, line by line (main.cpp writes std::cout and std::cerr to it). Any thread.
			std::streambuf* Capture();

			// The last count lines (oldest first) as "hh:mm:ss text": those containing filter (any case), only errors and
			// warnings if errorsOnly, only those added after line number since (lines are numbered from 1 as they come)
			std::vector<std::string> Recent(size_t count, const std::string& filter = {}, bool errorsOnly = false, uint64_t since = 0);
			uint64_t LineCount(); // Lines ever added

			// The window: the lines with their times, a filter, errors and warnings in colour
			void Draw(bool* open);
		}
	}
}
