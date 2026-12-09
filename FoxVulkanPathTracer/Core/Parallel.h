#pragma once

#include <algorithm>
#include <atomic>
#include <exception>
#include <mutex>
#include <thread>
#include <vector>

namespace Fox {
	namespace Core {
		// Runs work(i) for i in [0, count) on up to one thread per core, and returns when all are done. The items
		// must not depend on each other. An exception thrown by an item is passed on (the first one) after the rest
		// have run. Nesting is allowed (an item may run its own ParallelFor).
		template <typename Work>
		void ParallelFor(size_t count, Work&& work) {
			if (count == 0) {
				return;
			}
			const size_t threadCount = std::min<size_t>(count, std::clamp(std::thread::hardware_concurrency(), 1u, 64u));
			if (threadCount == 1) {
				for (size_t i = 0; i < count; i++) {
					work(i);
				}
				return;
			}
			std::atomic<size_t> next{ 0 };
			std::exception_ptr failure;
			std::mutex failureMutex;
			auto run = [&]() {
				for (size_t i = next++; i < count; i = next++) {
					try {
						work(i);
					}
					catch (...) {
						std::lock_guard<std::mutex> lock(failureMutex);
						if (!failure) {
							failure = std::current_exception();
						}
					}
				}
			};
			std::vector<std::thread> threads;
			threads.reserve(threadCount - 1);
			for (size_t t = 1; t < threadCount; t++) {
				threads.emplace_back(run);
			}
			run(); // This thread takes its share too
			for (std::thread& thread : threads) {
				thread.join();
			}
			if (failure) {
				std::rethrow_exception(failure);
			}
		}
	}
}
