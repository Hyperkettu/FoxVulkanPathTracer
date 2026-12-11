#pragma once

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <exception>
#include <mutex>
#include <thread>
#include <type_traits>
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

		// Threads that stay around for the work of a frame: ParallelFor starts new ones every time, which costs more
		// than a millisecond of work is worth. Use ParallelRanges.
		class FrameWorkers {
		public:
			static FrameWorkers& Get() {
				static FrameWorkers workers;
				return workers;
			}

			~FrameWorkers() {
				{
					std::lock_guard<std::mutex> lock(mutex);
					stopping = true;
				}
				started.notify_all();
				for (std::thread& thread : threads) {
					thread.join();
				}
			}

			// Calls run(context) on this thread and on the workers that are free, and returns when all of them have
			// returned (a worker that has not woken by the time this thread is done does not join in). False: busy
			// with another call (of another thread, or a nested one); nothing was run.
			bool Run(void (*run)(void*), void* context) {
				if (threads.empty() || busy.exchange(true)) {
					return false;
				}
				{
					std::lock_guard<std::mutex> lock(mutex);
					job = run;
					jobContext = context;
					jobNumber++;
				}
				started.notify_all();
				run(context);
				{
					std::unique_lock<std::mutex> lock(mutex);
					job = nullptr;
					finished.wait(lock, [this] { return running == 0; });
				}
				busy = false;
				return true;
			}

		private:
			FrameWorkers() {
				const uint32_t count = std::min(std::max(std::thread::hardware_concurrency(), 1u) - 1u, 7u);
				for (uint32_t t = 0; t < count; t++) {
					threads.emplace_back([this] { Work(); });
				}
			}

			void Work() {
				uint64_t seen = 0;
				std::unique_lock<std::mutex> lock(mutex);
				for (;;) {
					started.wait(lock, [&] { return stopping || (job && jobNumber != seen); });
					if (stopping) {
						return;
					}
					seen = jobNumber;
					auto run = job;
					void* context = jobContext;
					running++;
					lock.unlock();
					run(context);
					lock.lock();
					if (--running == 0) {
						finished.notify_one();
					}
				}
			}

			std::mutex mutex;
			std::condition_variable started, finished;
			std::vector<std::thread> threads;
			void (*job)(void*) = nullptr;
			void* jobContext = nullptr;
			uint64_t jobNumber = 0;
			uint32_t running = 0;
			bool stopping = false;
			std::atomic<bool> busy{ false };
		};

		// work(begin, end) for pieces of [0, count) of at most grain items, on the frame workers and this thread;
		// returns when all are done. For work of a fraction of a millisecond and up, every frame. The pieces must not
		// depend on each other. An exception thrown by one is passed on (the first) after the rest have run.
		template <typename Work>
		void ParallelRanges(size_t count, size_t grain, Work&& work) {
			grain = std::max<size_t>(grain, 1);
			if (count <= grain) {
				if (count > 0) work(size_t(0), count);
				return;
			}
			struct Shared {
				std::atomic<size_t> next{ 0 };
				size_t count, grain;
				std::remove_reference_t<Work>* work;
				std::exception_ptr failure;
				std::mutex failureMutex;
			} shared;
			shared.count = count;
			shared.grain = grain;
			shared.work = &work;
			auto run = [](void* context) {
				Shared& s = *static_cast<Shared*>(context);
				for (size_t begin = s.next.fetch_add(s.grain); begin < s.count; begin = s.next.fetch_add(s.grain)) {
					try {
						(*s.work)(begin, std::min(begin + s.grain, s.count));
					}
					catch (...) {
						std::lock_guard<std::mutex> lock(s.failureMutex);
						if (!s.failure) {
							s.failure = std::current_exception();
						}
					}
				}
			};
			if (!FrameWorkers::Get().Run(run, &shared)) {
				run(&shared);
			}
			if (shared.failure) {
				std::rethrow_exception(shared.failure);
			}
		}
	}
}
