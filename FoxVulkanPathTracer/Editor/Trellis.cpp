#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/Trellis.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/stb_image_write.h"
#include "imgui_internal.h" // RegisterUserTexture

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#undef min
#undef max
#endif

namespace Fox {

	namespace Editor {

		namespace fs = std::filesystem;

		namespace {
			// --- What is downloaded: fixed versions, checked against their SHA-256 ---

			struct Download {
				const char* url;
				const char* file;      // Where it goes in the plugin's folder
				uint64_t size;
				const char* sha256;
				const char* unpack;    // A .zip: the folder it is unpacked into (and the .zip deleted); else null
			};

#define FOX_TRELLIS_GGUF "https://huggingface.co/ilintar/trellis2-gguf/resolve/a57397bd3d351599d9729fc144b3f87c3f87d65b/"
			const Download DOWNLOADS[] = {
				// The CUDA libraries FoxTrellis.exe needs (from trellis.cpp's release)
				{ "https://github.com/pwilkin/trellis.cpp/releases/download/v0.8.1/trellis-cuda-windows-x64.zip", "downloads/trellis.zip",
					715040905, "d2ea7b57174d3bff438064faf0b5fbcc55c29c31e6bba5f41030936fa366ed48", "runtime/trellis" },
				{ "https://github.com/leejet/stable-diffusion.cpp/releases/download/master-1218-1f84309/sd-master-1f84309-bin-win-vulkan-x64.zip",
					"downloads/sd.zip", 32600937, "fb69212ee17136baab83ad483f295c8fbd96efb9603f81142342c042794e9ba6", "runtime/sd" },
				// TRELLIS.2, and the models it uses: DINOv3 (sees the image), BiRefNet (cuts out its background)
				{ FOX_TRELLIS_GGUF "birefnet.gguf", "models/trellis/birefnet.gguf", 882749024,
					"10c5dd4dcac904cf81c9a16180eb66f167dd52ab55867f54a44567b0b2babbc1", nullptr },
				{ FOX_TRELLIS_GGUF "dinov3.gguf", "models/trellis/dinov3.gguf", 606773440,
					"b2e84087aebeb06440da4f5970413153f7f27f71ede7bab993e82accd839d936", nullptr },
				{ FOX_TRELLIS_GGUF "ss_dec.gguf", "models/trellis/ss_dec.gguf", 147379392,
					"2790b5eecb261cc877d9bf175ce2bd6dd48cd65be8c042c5f5bc023dfca01cf7", nullptr },
				{ FOX_TRELLIS_GGUF "ss_flow.gguf", "models/trellis/ss_flow.gguf", 2586488480,
					"1dfbef1b80ddea422a6189ff9ac29a244c4482cfbaa01870a0c0ea76d3fb9ae6", nullptr },
				{ FOX_TRELLIS_GGUF "shape_dec.gguf", "models/trellis/shape_dec.gguf", 948745344,
					"d3230b649031b55728da2d8818f092eab9ad6f1e72fd01f6cbff6bfada5d7d47", nullptr },
				{ FOX_TRELLIS_GGUF "shape_flow_512.gguf", "models/trellis/shape_flow_512.gguf", 2586636032,
					"fef397f3600e2fab327a98b3edd3cc8377e9741eef870f3ea3f40235875828fb", nullptr },
				{ FOX_TRELLIS_GGUF "shape_flow_1024.gguf", "models/trellis/shape_flow_1024.gguf", 2586636032,
					"7d0e9903bf132a5d78f289eaa2fa4050bcd52c689716406cbf66b76cdfa4656c", nullptr },
				{ FOX_TRELLIS_GGUF "tex_dec.gguf", "models/trellis/tex_dec.gguf", 948713888,
					"858d1e0079254e1d1f0596d7fa3a747d21bfe80f83d810e735a1e0b9db550322", nullptr },
				{ FOX_TRELLIS_GGUF "tex_flow_512.gguf", "models/trellis/tex_flow_512.gguf", 2586734336,
					"0e81b8213191369dc023eb270650f0ccded29f39bf0bbb7a1fe5d4bcefc15b79", nullptr },
				{ FOX_TRELLIS_GGUF "tex_flow_1024.gguf", "models/trellis/tex_flow_1024.gguf", 2586734336,
					"c0a51917c1e5a9dad4d8a49cdf47553e21fd47716d46e53c5f44fcc7bf7f3af1", nullptr },
				// FLUX.2 klein 4B, with its text encoder and image decoder: the description drawn as an image
				{ "https://huggingface.co/leejet/FLUX.2-klein-4B-GGUF/resolve/3b1f5a9dc3abb32238b053aeb3d823c30afdacbd/flux-2-klein-4b-Q8_0.gguf",
					"models/image/flux-2-klein-4b-Q8_0.gguf", 4300629440, "0bba6951258ec8f92d51114a8fa13e66828297bfff58a738f52729b3ef66fa28", nullptr },
				{ "https://huggingface.co/Comfy-Org/Flux-2-Klein-4B/resolve/5b3abca5c0dc1ecd4eaf3340868d09063fc1c965/split_files/vae/flux2-vae.safetensors",
					"models/image/flux2-vae.safetensors", 336211292, "868fe7b343cc8f3a19dbcfcafbc3d5f888802be3f89bd81b65b3621a066ce8f3", nullptr },
				{ "https://huggingface.co/unsloth/Qwen3-4B-GGUF/resolve/22c9fc8a8c7700b76a1789366280a6a5a1ad1120/Qwen3-4B-Q4_K_M.gguf",
					"models/image/Qwen3-4B-Q4_K_M.gguf", 2497281312, "f6f851777709861056efcdad3af01da38b31223a3ba26e61a4f8bf3a2195813a", nullptr },
			};
#undef FOX_TRELLIS_GGUF

			fs::path PluginFolder() {
				return Plugins::Folder(Plugins::TRELLIS);
			}

			// Says that a .zip was unpacked, all of it: its SHA-256, in the folder it went to
			fs::path UnpackedMark(const Download& download) {
				return PluginFolder() / download.unpack / "unpacked.txt";
			}

			bool IsThere(const Download& download) {
				std::error_code error;
				if (download.unpack) {
					std::ifstream in(UnpackedMark(download));
					std::string mark;
					return in >> mark && mark == download.sha256;
				}
				const uintmax_t size = fs::file_size(PluginFolder() / download.file, error);
				return !error && size == download.size;
			}

			// --- Text ---

			std::string Utf8(const fs::path& path) {
				const std::u8string text = path.u8string();
				return std::string(text.begin(), text.end());
			}
			fs::path FromUtf8(const std::string& text) {
				return fs::path(std::u8string(text.begin(), text.end()));
			}

			std::string Trimmed(const std::string& text) {
				std::string result;
				for (char c : text) result += c == '\n' || c == '\r' || c == '\t' ? ' ' : c;
				const size_t first = result.find_first_not_of(' ');
				if (first == std::string::npos) return {};
				return result.substr(first, result.find_last_not_of(' ') - first + 1);
			}

			// A file name of a text: its first words, letters and digits only
			std::string FileName(const std::string& text) {
				std::string result;
				int words = 0;
				bool gap = false;
				for (unsigned char c : text) {
					if (std::isalnum(c) || c == '-' || c == '_') {
						if (gap && !result.empty()) {
							if (++words >= 5) break;
							result += '_';
						}
						gap = false;
						result += static_cast<char>(c);
						if (result.size() >= 48) break;
					}
					else {
						gap = true;
					}
				}
				// Names Windows keeps for devices
				std::string lower;
				for (char c : result) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
				if (lower == "con" || lower == "nul" || lower == "aux" || lower == "prn"
					|| (lower.size() == 4 && (lower.compare(0, 3, "com") == 0 || lower.compare(0, 3, "lpt") == 0))) {
					result += "_model";
				}
				return result.empty() ? "model" : result;
			}

			// --- Images ---

			struct Pixels {
				stbi_uc* data = nullptr;
				int width = 0, height = 0, channels = 0;
				~Pixels() { if (data) stbi_image_free(data); }
			};

			// As stored (its own number of channels, unless asked for)
			bool LoadImageFile(const fs::path& path, int wantedChannels, Pixels& pixels, std::string& error) {
				std::ifstream in(path, std::ios::binary);
				if (!in) {
					error = "Cannot open " + Utf8(path);
					return false;
				}
				const std::vector<char> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				pixels.data = bytes.empty() ? nullptr : stbi_load_from_memory(reinterpret_cast<const stbi_uc*>(bytes.data()), static_cast<int>(bytes.size()),
					&pixels.width, &pixels.height, &pixels.channels, wantedChannels);
				if (!pixels.data) {
					error = Utf8(path.filename()) + " is not an image that can be read (PNG, JPG, BMP or TGA)";
					return false;
				}
				if (wantedChannels) pixels.channels = wantedChannels;
				return true;
			}

			// No larger than size, averaging the pixels
			std::vector<uint8_t> Shrunk(const Pixels& image, int size, int& width, int& height) {
				const float scale = std::min(1.0f, static_cast<float>(size) / std::max(image.width, image.height));
				width = std::max(1, static_cast<int>(image.width * scale));
				height = std::max(1, static_cast<int>(image.height * scale));
				std::vector<uint8_t> result(static_cast<size_t>(width) * height * image.channels);
				for (int y = 0; y < height; y++) {
					const int y0 = static_cast<int>(static_cast<int64_t>(y) * image.height / height);
					const int y1 = std::max(y0 + 1, static_cast<int>(static_cast<int64_t>(y + 1) * image.height / height));
					for (int x = 0; x < width; x++) {
						const int x0 = static_cast<int>(static_cast<int64_t>(x) * image.width / width);
						const int x1 = std::max(x0 + 1, static_cast<int>(static_cast<int64_t>(x + 1) * image.width / width));
						for (int c = 0; c < image.channels; c++) {
							uint64_t sum = 0;
							for (int v = y0; v < y1; v++) {
								for (int u = x0; u < x1; u++) sum += image.data[(static_cast<size_t>(v) * image.width + u) * image.channels + c];
							}
							result[(static_cast<size_t>(y) * width + x) * image.channels + c] =
								static_cast<uint8_t>(sum / (static_cast<uint64_t>(y1 - y0) * (x1 - x0)));
						}
					}
				}
				return result;
			}

			// Any image the engine reads as a PNG for the programs (keeping its transparency)
			bool CopyAsPng(const fs::path& from, const fs::path& to, std::string& error) {
				Pixels image;
				if (!LoadImageFile(from, 0, image, error)) return false;
				if (image.channels == 2 || image.channels == 1) { // Grey
					const int channels = image.channels == 2 ? 4 : 3;
					stbi_image_free(image.data);
					image.data = nullptr;
					if (!LoadImageFile(from, channels, image, error)) return false;
				}
				int width = 0, height = 0;
				const std::vector<uint8_t> pixels = Shrunk(image, 2048, width, height);
				std::ofstream out(to, std::ios::binary);
				stbi_write_png_to_func([](void* context, void* data, int size) {
					static_cast<std::ofstream*>(context)->write(static_cast<const char*>(data), size);
				}, &out, width, height, image.channels, pixels.data(), width * image.channels);
				out.flush();
				if (!out) {
					error = "Cannot write " + Utf8(to);
					return false;
				}
				return true;
			}

			// --- Programs ---

			fs::path ProgramFile() {
#ifdef _WIN32
				wchar_t path[MAX_PATH];
				const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
				return fs::path(std::wstring(path, length)).parent_path() / "FoxTrellis.exe";
#else
				return {};
#endif
			}

#ifdef _WIN32
			fs::path SystemProgram(const wchar_t* name) {
				wchar_t folder[MAX_PATH];
				const UINT length = GetSystemDirectoryW(folder, MAX_PATH);
				return fs::path(std::wstring(folder, length)) / name;
			}

			// An argument of a command line, as programs read it back (CommandLineToArgvW's rules)
			std::wstring Quoted(const std::wstring& argument) {
				std::wstring result = L"\"";
				size_t slashes = 0;
				for (wchar_t c : argument) {
					if (c == L'\\') {
						slashes++;
						continue;
					}
					result.append(c == L'"' ? slashes * 2 + 1 : slashes, L'\\');
					slashes = 0;
					result += c;
				}
				result.append(slashes * 2, L'\\');
				return result + L"\"";
			}

			// This process's environment with folder first in PATH (where the program's libraries are)
			std::vector<wchar_t> Environment(const fs::path& folder) {
				std::vector<wchar_t> block;
				wchar_t* strings = GetEnvironmentStringsW();
				bool found = false;
				for (const wchar_t* s = strings; s && *s; s += wcslen(s) + 1) {
					std::wstring line = s;
					if (_wcsnicmp(s, L"PATH=", 5) == 0) {
						line = L"PATH=" + folder.native() + L";" + line.substr(5);
						found = true;
					}
					block.insert(block.end(), line.begin(), line.end());
					block.push_back(L'\0');
				}
				if (strings) FreeEnvironmentStringsW(strings);
				if (!found) {
					const std::wstring line = L"PATH=" + folder.native();
					block.insert(block.end(), line.begin(), line.end());
					block.push_back(L'\0');
				}
				block.push_back(L'\0');
				return block;
			}

			struct Handle {
				HANDLE handle = nullptr;
				~Handle() { Close(); }
				void Close() {
					if (handle && handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
					handle = nullptr;
				}
			};

			// Runs a program without a window to its end (or until cancelled), giving each line it prints to onLine, and calling
			// onTick often. Its exit code; -1 with error set if it did not start, or was cancelled.
			int Run(const fs::path& program, const std::vector<std::wstring>& arguments, const fs::path& folder, const fs::path& libraries,
				const std::atomic<bool>& cancelled, const std::function<void(const std::string&)>& onLine, const std::function<void()>& onTick,
				std::string& error) {
				std::wstring command = Quoted(program.native());
				for (const std::wstring& argument : arguments) command += L" " + Quoted(argument);

				SECURITY_ATTRIBUTES inherited{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
				Handle read, write, nothing, job;
				nothing.handle = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherited, OPEN_EXISTING, 0, nullptr);
				job.handle = CreateJobObjectW(nullptr, nullptr); // It ends when this handle does (the editor's end too)
				JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
				limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
				if (!CreatePipe(&read.handle, &write.handle, &inherited, 0) || !SetHandleInformation(read.handle, HANDLE_FLAG_INHERIT, 0)
					|| nothing.handle == INVALID_HANDLE_VALUE || !job.handle
					|| !SetInformationJobObject(job.handle, JobObjectExtendedLimitInformation, &limits, sizeof(limits))) {
					error = "Cannot prepare to start " + Utf8(program.filename()) + " (error " + std::to_string(GetLastError()) + ")";
					return -1;
				}

				// Only these handles are inherited, none of the engine's other ones
				HANDLE handles[] = { write.handle, nothing.handle };
				SIZE_T bytes = 0;
				InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
				std::vector<uint8_t> list(bytes);
				STARTUPINFOEXW startup{};
				startup.lpAttributeList = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(list.data());
				if (!InitializeProcThreadAttributeList(startup.lpAttributeList, 1, 0, &bytes)) {
					error = "Cannot prepare to start " + Utf8(program.filename());
					return -1;
				}
				UpdateProcThreadAttribute(startup.lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles, sizeof(handles), nullptr, nullptr);
				startup.StartupInfo.cb = sizeof(startup);
				startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
				startup.StartupInfo.hStdInput = nothing.handle;
				startup.StartupInfo.hStdOutput = write.handle;
				startup.StartupInfo.hStdError = write.handle;
				std::vector<wchar_t> environment = Environment(libraries);
				PROCESS_INFORMATION info{};
				const BOOL ok = CreateProcessW(program.c_str(), command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED
					| CREATE_UNICODE_ENVIRONMENT | EXTENDED_STARTUPINFO_PRESENT | BELOW_NORMAL_PRIORITY_CLASS, environment.data(), folder.c_str(),
					&startup.StartupInfo, &info);
				const DWORD failure = GetLastError();
				DeleteProcThreadAttributeList(startup.lpAttributeList);
				write.Close(); // Only the program's is left: the pipe ends when it does
				if (!ok) {
					error = "Cannot start " + Utf8(program) + " (error " + std::to_string(failure) + ")";
					return -1;
				}
				Handle process{ info.hProcess }, thread{ info.hThread };
				AssignProcessToJobObject(job.handle, process.handle);
				ResumeThread(thread.handle);

				std::string line;
				auto take = [&](const char* data, size_t count) {
					for (size_t i = 0; i < count; i++) {
						if (data[i] != '\n' && data[i] != '\r') {
							line += data[i];
							continue;
						}
						if (!line.empty()) onLine(line);
						line.clear();
					}
				};
				bool ended = false;
				while (true) {
					if (cancelled) {
						TerminateJobObject(job.handle, 1);
						WaitForSingleObject(process.handle, 10000);
						error = "Cancelled";
						return -1;
					}
					DWORD available = 0;
					char buffer[4096];
					if (PeekNamedPipe(read.handle, nullptr, 0, nullptr, &available, nullptr) && available > 0) {
						DWORD count = 0;
						if (ReadFile(read.handle, buffer, std::min<DWORD>(available, sizeof(buffer)), &count, nullptr)) take(buffer, count);
						continue;
					}
					if (ended) break; // And everything it printed is read
					ended = WaitForSingleObject(process.handle, 100) == WAIT_OBJECT_0;
					onTick();
				}
				if (!line.empty()) onLine(line);
				DWORD code = 0;
				GetExitCodeProcess(process.handle, &code);
				return static_cast<int>(code);
			}

			// The SHA-256 of a file, in hexadecimal (empty: it cannot be read, or cancelled)
			std::string Sha256(const fs::path& file, const std::atomic<bool>& cancelled, const std::function<void(uint64_t)>& onBytes) {
				std::ifstream in(file, std::ios::binary);
				BCRYPT_ALG_HANDLE algorithm = nullptr;
				BCRYPT_HASH_HANDLE hash = nullptr;
				std::string result;
				if (in && BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0
					&& BCryptCreateHash(algorithm, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
					std::vector<char> buffer(4 << 20);
					uint64_t done = 0;
					bool ok = true;
					while (ok && !cancelled) {
						in.read(buffer.data(), static_cast<std::streamsize>(buffer.size()));
						const std::streamsize count = in.gcount();
						if (count <= 0) break;
						ok = BCryptHashData(hash, reinterpret_cast<PUCHAR>(buffer.data()), static_cast<ULONG>(count), 0) == 0;
						onBytes(done += static_cast<uint64_t>(count));
					}
					UCHAR digest[32];
					if (ok && !cancelled && BCryptFinishHash(hash, digest, sizeof(digest), 0) == 0) {
						char text[3];
						for (UCHAR byte : digest) {
							std::snprintf(text, sizeof(text), "%02x", byte);
							result += text;
						}
					}
				}
				if (hash) BCryptDestroyHash(hash);
				if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
				return result;
			}
#endif

			// "12/30" somewhere in a line, after what: how far (-1: no such thing)
			float Fraction(const std::string& line, const std::string& after) {
				const size_t start = line.find(after);
				if (start == std::string::npos) return -1.0f;
				for (size_t slash = line.find('/', start); slash != std::string::npos; slash = line.find('/', slash + 1)) {
					size_t begin = slash;
					while (begin > start && std::isdigit(static_cast<unsigned char>(line[begin - 1]))) begin--;
					if (begin == slash || slash + 1 >= line.size() || !std::isdigit(static_cast<unsigned char>(line[slash + 1]))) continue;
					const int done = std::atoi(line.c_str() + begin), all = std::atoi(line.c_str() + slash + 1);
					return all > 0 ? std::clamp(static_cast<float>(done) / all, 0.0f, 1.0f) : -1.0f;
				}
				return -1.0f;
			}

			std::string Gigabytes(uint64_t bytes) {
				char text[32];
				std::snprintf(text, sizeof(text), "%.1f GB", bytes / 1e9);
				return text;
			}
		}

		// --- The generator ---

		TrellisGenerator::~TrellisGenerator() {
			cancelled = true;
			if (worker.joinable()) worker.join();
		}

		const char* TrellisGenerator::ProgramProblem() {
			static bool there = false; // Looked for until it is there
			if (!there) {
				std::error_code error;
				there = fs::is_regular_file(ProgramFile(), error);
			}
			return there ? nullptr : "FoxTrellis.exe is not beside the editor's executable: build the FoxTrellis project of the engine's solution.";
		}

		void TrellisGenerator::CheckFiles(bool now) {
			const auto time = std::chrono::steady_clock::now();
			if (!now && checked && time - checkedAt < std::chrono::seconds(5)) return;
			checked = true;
			checkedAt = time;
			missing = 0;
			for (const Download& download : DOWNLOADS) {
				if (IsThere(download)) continue;
				std::error_code error;
				const uintmax_t part = fs::file_size(PluginFolder() / (std::string(download.file) + ".part"), error);
				missing += download.size - (error ? 0 : std::min<uint64_t>(part, download.size));
				missing = std::max<uint64_t>(missing, 1); // One downloaded but not checked yet
			}
		}

		bool TrellisGenerator::IsInstalled() {
			CheckFiles(false);
			return missing == 0;
		}

		uint64_t TrellisGenerator::BytesToDownload() {
			CheckFiles(false);
			return missing;
		}

		TrellisGenerator::Status TrellisGenerator::GetStatus() {
			std::lock_guard<std::mutex> lock(mutex);
			Status result = status;
			if (busy) result.seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
			else result.task = Status::Task::None;
			return result;
		}

		void TrellisGenerator::SetStage(const std::string& stage, float progress) {
			std::lock_guard<std::mutex> lock(mutex);
			status.stage = stage;
			status.progress = progress;
		}

		void TrellisGenerator::Cancel() {
			cancelled = true;
		}

		bool TrellisGenerator::Start(Status::Task task, std::function<void()> run, std::string& error) {
			if (busy) {
				error = "Busy already";
				return false;
			}
			if (worker.joinable()) worker.join();
			cancelled = false;
			{
				std::lock_guard<std::mutex> lock(mutex);
				status.task = task;
				status.stage = "Starting";
				status.progress = -1.0f;
				status.failed = false;
				status.message.clear();
			}
			started = std::chrono::steady_clock::now();
			busy = true;
			worker = std::thread([this, run = std::move(run)] {
				std::string problem;
				try {
					run();
				}
				catch (const std::exception& e) {
					problem = e.what();
				}
				{
					std::lock_guard<std::mutex> lock(mutex);
					if (!problem.empty()) {
						status.failed = true;
						status.message = problem;
					}
					if (!status.message.empty()) std::cout << "TRELLIS.2: " << status.message << "\n";
				}
				checked = false; // The files may be there now
				busy = false;
			});
			return true;
		}

		bool TrellisGenerator::Install(std::string& error) {
			if (!Plugins::IsEnabled(Plugins::TRELLIS)) {
				error = "The TRELLIS.2 plugin is not enabled (Window > Plugins)";
				return false;
			}
			checked = false;
			return Start(Status::Task::Install, [this] { RunInstall(); }, error);
		}

		void TrellisGenerator::RunInstall() {
#ifdef _WIN32
			const fs::path folder = PluginFolder();
			std::error_code failed;
			fs::create_directories(folder, failed);

			// Room for it (the .zips unpacked are larger)
			uint64_t needed = 0, total = 0, before = 0;
			for (const Download& download : DOWNLOADS) {
				total += download.size;
				if (!IsThere(download)) needed += download.unpack ? download.size * 3 : download.size;
			}
			const fs::space_info space = fs::space(folder, failed);
			if (!failed && space.available < needed + 2000000000ull) {
				throw std::runtime_error("Not enough room on " + Utf8(folder.root_name()) + ": needs " + Gigabytes(needed + 2000000000ull) + ", has "
					+ Gigabytes(space.available));
			}

			for (const Download& download : DOWNLOADS) {
				const fs::path target = folder / download.file, part = folder / (std::string(download.file) + ".part");
				const std::string name = Utf8(target.filename());
				if (!IsThere(download)) {
					fs::create_directories(target.parent_path(), failed);
					std::string error;
					auto size = [](const fs::path& file) {
						std::error_code e;
						const uintmax_t bytes = fs::file_size(file, e);
						return e ? uint64_t(0) : static_cast<uint64_t>(bytes);
					};
					// What a run that was stopped left: gone on with
					if (size(target) == download.size) fs::rename(target, part, failed);
					if (size(part) > download.size) fs::remove(part, failed);
					for (int attempt = 0; size(part) < download.size; attempt++) {
						auto progress = [&] {
							const uint64_t bytes = std::min(size(part), download.size);
							SetStage("Downloading " + name + ": " + Gigabytes(before + bytes) + " of " + Gigabytes(total),
								static_cast<float>(static_cast<double>(before + bytes) / total));
						};
						progress();
						std::string last;
						const int code = Run(SystemProgram(L"curl.exe"), { L"--fail", L"--location", L"--silent", L"--show-error", L"--proto", L"=https",
							L"--user-agent", L"FoxEngine", L"--connect-timeout", L"30", L"--speed-limit", L"1000", L"--speed-time", L"60", L"--continue-at", L"-",
							L"--output", part.native(), fs::path(download.url).native() }, folder, {}, cancelled,
							[&](const std::string& line) { last = line; }, progress, error);
						if (cancelled) throw std::runtime_error("The download was stopped. Download goes on from where it was.");
						if (code == 0) break;
						if (attempt >= 4) throw std::runtime_error("Cannot download " + name + ": " + (error.empty() ? last : error));
						for (int i = 0; i < 30 && !cancelled; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
					}
					const std::string sha = Sha256(part, cancelled, [&](uint64_t bytes) {
						SetStage("Checking " + name, static_cast<float>(static_cast<double>(bytes) / download.size));
					});
					if (cancelled) throw std::runtime_error("The download was stopped. Download goes on from where it was.");
					if (sha != download.sha256) {
						fs::remove(part, failed);
						throw std::runtime_error(name + " did not arrive intact (its checksum is wrong). Download gets it again.");
					}
					fs::rename(part, target, failed);
					if (failed) throw std::runtime_error("Cannot write " + Utf8(target));
					if (download.unpack) {
						SetStage("Unpacking " + name);
						const fs::path into = folder / download.unpack;
						fs::create_directories(into, failed);
						std::string last;
						const int code = Run(SystemProgram(L"tar.exe"), { L"-xf", target.native(), L"-C", into.native() }, folder, {}, cancelled,
							[&](const std::string& line) { last = line; }, [] {}, error);
						if (code != 0) throw std::runtime_error("Cannot unpack " + name + ": " + (error.empty() ? last : error));
						std::ofstream(UnpackedMark(download)) << download.sha256 << "\n";
						fs::remove(target, failed);
					}
				}
				before += download.size;
			}
			std::lock_guard<std::mutex> lock(mutex);
			status.message = "The models are ready";
#else
			throw std::runtime_error("Only on Windows");
#endif
		}

		bool TrellisGenerator::Generate(const Request& request, std::string& error) {
			if (!Plugins::IsEnabled(Plugins::TRELLIS)) {
				error = "The TRELLIS.2 plugin is not enabled (Window > Plugins)";
				return false;
			}
			if (const char* problem = ProgramProblem()) {
				error = problem;
				return false;
			}
			if (!busy) CheckFiles(true);
			if (missing != 0) {
				error = "The models are not downloaded yet (Window > Generate 3D Model)";
				return false;
			}
			if (Trimmed(request.text).empty() && request.front.empty()) {
				error = "Describe the model, or give its front image";
				return false;
			}
			for (const fs::path& image : { request.front, request.side, request.back }) {
				std::error_code failed;
				if (!image.empty() && !fs::is_regular_file(image, failed)) {
					error = "No such image: " + Utf8(image);
					return false;
				}
			}
			return Start(Status::Task::Generate, [this, request] { RunGenerate(request); }, error);
		}

		void TrellisGenerator::RunGenerate(Request request) {
#ifdef _WIN32
			const fs::path folder = PluginFolder(), work = folder / "work";
			std::error_code failed;
			fs::remove_all(work, failed);
			fs::create_directories(work, failed);
			std::ofstream log(work / "log.txt");
			request.text = Trimmed(request.text);
			std::string error;

			auto give = [&](const fs::path& image, const char* name) {
				if (!image.empty() && !CopyAsPng(image, work / name, error)) throw std::runtime_error(error);
				return !image.empty();
			};
			bool front = give(request.front, "front.png");
			const bool side = give(request.side, "side.png"), back = give(request.back, "back.png");

			// The last things a program printed, for when it fails
			std::vector<std::string> printed;
			auto keep = [&](const std::string& line) {
				log << line << "\n";
				log.flush();
				printed.push_back(line);
				if (printed.size() > 40) printed.erase(printed.begin());
			};
			auto failure = [&](const std::string& what, int code) {
				if (cancelled) return std::string("Cancelled");
				if (!error.empty()) return error;
				std::string reason;
				for (const std::string& line : printed) {
					std::string lower;
					for (char c : line) lower += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
					if (lower.find("out of memory") != std::string::npos || lower.find("failed to allocate") != std::string::npos) {
						return what + " ran out of video memory. Close other programs that use the graphics card, or choose a lower quality.";
					}
					if (lower.find("error") != std::string::npos || lower.find("failed") != std::string::npos
						|| line.compare(0, 9, "[trellis]") == 0) {
						reason = line;
					}
				}
				if (reason.empty() && !printed.empty()) reason = printed.back();
				char number[32];
				std::snprintf(number, sizeof(number), code < 0 ? "0x%08X" : "%d", static_cast<unsigned>(code));
				return what + " failed (" + number + ")" + (reason.empty() ? "" : ": " + reason);
			};

			// --- The description drawn as an image, or the images redrawn to match it ---

			auto draw = [&](const std::string& prompt, const std::vector<const wchar_t*>& references, const wchar_t* output, const std::string& stage) {
				SetStage(stage);
				std::vector<std::wstring> arguments = { L"--diffusion-model", L"models/image/flux-2-klein-4b-Q8_0.gguf", L"--vae",
					L"models/image/flux2-vae.safetensors", L"--llm", L"models/image/Qwen3-4B-Q4_K_M.gguf", L"--offload-to-cpu",
					L"--cfg-scale", L"1.0", L"--steps", L"4", L"--sampling-method", L"euler", L"-W", L"1024", L"-H", L"1024",
					L"--seed", std::to_wstring(request.seed & 0x7fffffffu), L"-p", FromUtf8(prompt).native(), L"-o", output };
				for (const wchar_t* reference : references) {
					arguments.push_back(L"-r");
					arguments.push_back(reference);
				}
				printed.clear();
				const int code = Run(folder / "runtime" / "sd" / "sd-cli.exe", arguments, folder, folder / "runtime" / "sd", cancelled,
					[&](const std::string& line) {
						keep(line);
						// "|====>    | 2/4 - 5.5it/s": drawing, not loading (those are of hundreds)
						if (line.find("it/s") != std::string::npos || line.find("s/it") != std::string::npos) SetStage(stage, Fraction(line, "|"));
					}, [] {}, error);
				if (code != 0 || !fs::is_regular_file(folder / output, failed)) throw std::runtime_error(failure("Drawing the image", code));
			};
			const char* LOOK = " The whole object alone in the middle of the image, nothing cut off, on a plain white background, soft even light, no shadow, sharp details.";

			if (!request.text.empty() && !front) {
				// A slightly turned view tells the most about the shape, when it is the only one
				std::vector<const wchar_t*> references;
				if (side) references.push_back(L"work/side.png");
				if (back) references.push_back(L"work/back.png");
				const std::string prompt = references.empty()
					? request.text + ". Seen from the front, turned slightly to the side and from slightly above."
					: "The same object as in the reference images, seen straight from its front: " + request.text + ".";
				draw(prompt + LOOK, references, L"work/front.png", "Drawing the description");
				front = true;
				std::lock_guard<std::mutex> lock(mutex);
				status.drawn = work / "front.png";
			}
			else if (!request.text.empty() && request.applyText) {
				draw("Change the object in the image to match this description: " + request.text + ". Keep its view, pose and framing the same." + LOOK,
					{ L"work/front.png" }, L"work/front_drawn.png", "Drawing the front from the description");
				{
					std::lock_guard<std::mutex> lock(mutex);
					status.drawn = work / "front_drawn.png";
				}
				// The others after the new front
				for (const auto& [has, name, from, to] : { std::make_tuple(side, "side", L"work/side.png", L"work/side_drawn.png"),
					std::make_tuple(back, "back", L"work/back.png", L"work/back_drawn.png") }) {
					if (!has) continue;
					draw(std::string("Change the object in image 1 to be the object in image 2, seen from its ") + name
						+ ". Keep the view, pose and framing of image 1. The object is: " + request.text + "." + LOOK,
						{ from, L"work/front_drawn.png" }, to, std::string("Drawing the ") + name + " from the description");
				}
			}
			else {
				std::lock_guard<std::mutex> lock(mutex);
				status.drawn.clear();
			}
			auto image = [&](const char* name) {
				std::wstring drawn = L"work/" + fs::path(name).native() + L"_drawn.png";
				return fs::exists(folder / drawn, failed) ? drawn : L"work/" + fs::path(name).native() + L".png";
			};

			// --- The model ---

			const wchar_t* resolution[] = { L"512", L"1024", L"1536" };
			const wchar_t* atlas[] = { L"2048", L"2048", L"4096" };
			const int q = std::clamp(static_cast<int>(request.quality), 0, 2);
			std::vector<std::wstring> arguments = { image("front"), L"work/model.glb", L"--models", L"models/trellis", L"--res", resolution[q],
				L"--atlas", atlas[q], L"--seed", std::to_wstring(request.seed), L"--webp", L"off", L"--require-gpu" };
			if (request.faces > 0) {
				arguments.push_back(L"--faces");
				arguments.push_back(std::to_wstring(std::clamp(request.faces, 1000, 1000000)));
			}
			if (side) {
				// 90: from the model's right (as the viewer of its front sees it), where its front is at the left
				arguments.push_back(L"--view");
				arguments.push_back(image("side") + (request.sideFacesLeft ? L":90" : L":270"));
			}
			if (back) {
				arguments.push_back(L"--view");
				arguments.push_back(image("back") + L":180");
			}
			SetStage("Loading the models");
			printed.clear();
			std::string stage = "Loading the models";
			const int code = Run(ProgramFile(), arguments, folder, folder / "runtime" / "trellis", cancelled, [&](const std::string& line) {
				keep(line);
				static const std::pair<const char*, const char*> STAGES[] = { { "[1/", "1 of 7: Cutting out the background" },
					{ "[2/", "2 of 7: Looking at the images" }, { "[3/", "3 of 7: Finding the rough shape" }, { "[4/", "4 of 7: Finding the detailed shape" },
					{ "[5/", "5 of 7: Making the mesh" }, { "[6/", "6 of 7: Painting it" }, { "[7/", "7 of 7: Simplifying and unwrapping the mesh" } };
				for (const auto& [mark, text] : STAGES) {
					if (line.compare(0, std::strlen(mark), mark) == 0) {
						stage = text;
						SetStage(stage);
						return;
					}
				}
				if (line.find("[flow] [") != std::string::npos) SetStage(stage, Fraction(line, "[flow]"));
			}, [] {}, error);
			const fs::path made = work / "model.glb";
			if (code != 0 || !fs::is_regular_file(made, failed)) throw std::runtime_error(failure("Making the model", code));

			// --- Into the project's Models folder: a separate project's, else the engine's ---

			SetStage("Saving the model");
			const fs::path models = Core::Project::ProjectRoot() / "Models";
			fs::create_directories(models, failed);
			const std::string base = FileName(!Trimmed(request.name).empty() ? request.name
				: !request.text.empty() ? request.text : Utf8(request.front.stem()));
			std::string name = base;
			for (int i = 2; fs::exists(models / (name + ".glb"), failed); i++) name = base + "_" + std::to_string(i);
			fs::copy_file(made, models / (name + ".glb"), failed);
			if (failed) throw std::runtime_error("Cannot write " + Utf8(models / (name + ".glb")) + ": " + failed.message());
			fs::remove(made, failed);
			fs::remove(work / "model.ply", failed); // What it also writes, large
			fs::remove(work / "model_base.png", failed);

			std::lock_guard<std::mutex> lock(mutex);
			status.model = "Models/" + name + ".glb";
			status.models++;
			char text[64];
			const int seconds = static_cast<int>(std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count());
			std::snprintf(text, sizeof(text), " in %d min %02d s", seconds / 60, seconds % 60);
			status.message = "Made " + status.model + text;
#else
			(void)request;
			throw std::runtime_error("Only on Windows");
#endif
		}

		// --- The window ---

		void TrellisWindow::Show(Preview& preview, const fs::path& path) {
			if (preview.texture) {
				// The GPU may still draw with it: ImGui's renderer destroys it some frames later
				preview.texture->WantDestroyNextFrame = true;
				dying.push_back(preview.texture);
				preview.texture = nullptr;
			}
			preview.path = path;
			preview.problem.clear();
			if (path.empty()) return;
			Pixels image;
			if (!LoadImageFile(path, 4, image, preview.problem)) return;
			int width = 0, height = 0;
			const std::vector<uint8_t> pixels = Shrunk(image, 256, width, height);
			preview.texture = IM_NEW(ImTextureData)();
			preview.texture->Create(ImTextureFormat_RGBA32, width, height);
			std::memcpy(preview.texture->GetPixels(), pixels.data(), pixels.size());
			ImGui::RegisterUserTexture(preview.texture);
		}

		void TrellisWindow::ReleaseOld() {
			for (size_t i = 0; i < dying.size();) {
				if (dying[i]->Status != ImTextureStatus_Destroyed) {
					i++;
					continue;
				}
				ImGui::UnregisterUserTexture(dying[i]);
				IM_DELETE(dying[i]);
				dying.erase(dying.begin() + i);
			}
		}

		void TrellisWindow::DrawSlot(const char* label, const char* hint, Preview& preview, int index, float size, bool optional) {
			ImGui::PushID(index);
			ImGui::BeginGroup();
			ImGui::TextUnformatted(label);
			if (optional) {
				ImGui::SameLine(0.0f, ImGui::GetStyle().ItemInnerSpacing.x);
				ImGui::TextDisabled("(optional)");
			}
			const bool waiting = picking.valid();
			ImGui::BeginDisabled(waiting);
			const ImVec2 corner = ImGui::GetCursorScreenPos();
			const bool pick = ImGui::Button("##image", ImVec2(size, size));
			const bool hovered = ImGui::IsItemHovered();
			ImDrawList* list = ImGui::GetWindowDrawList();
			if (preview.texture) {
				const float scale = (size - 6.0f) / std::max(preview.texture->Width, preview.texture->Height);
				const ImVec2 half(preview.texture->Width * scale * 0.5f, preview.texture->Height * scale * 0.5f);
				const ImVec2 center(corner.x + size * 0.5f, corner.y + size * 0.5f);
				list->AddImage(preview.texture->GetTexRef(), ImVec2(center.x - half.x, center.y - half.y), ImVec2(center.x + half.x, center.y + half.y));
			}
			else {
				const char* words = preview.problem.empty() ? "Choose..." : "Cannot be read";
				const ImVec2 extent = ImGui::CalcTextSize(words);
				list->AddText(ImVec2(corner.x + (size - extent.x) * 0.5f, corner.y + (size - extent.y) * 0.5f), ImGui::GetColorU32(ImGuiCol_TextDisabled), words);
			}
			if (hovered) ImGui::SetTooltip("%s", !preview.problem.empty() ? preview.problem.c_str() : preview.path.empty() ? hint : Utf8(preview.path).c_str());
			if (pick) {
				pickingFor = index;
				const fs::path start = preview.path.empty() ? Core::Project::ProjectRoot() : preview.path.parent_path();
				picking = Core::Project::PickFile(std::string(label) + " image", start, "Images", "*.png;*.jpg;*.jpeg;*.bmp;*.tga");
			}
			ImGui::EndDisabled();
			if (!preview.path.empty()) {
				if (ImGui::SmallButton("Remove")) Show(preview, {});
			}
			else {
				ImGui::Dummy(ImVec2(0.0f, ImGui::GetTextLineHeight()));
			}
			ImGui::EndGroup();
			ImGui::PopID();
		}

		void TrellisWindow::DrawInstall(TrellisGenerator& generator) {
			ImGui::TextWrapped("The models are to be downloaded first: %s, into", Gigabytes(generator.BytesToDownload()).c_str());
			ImGui::TextDisabled("%s", Utf8(PluginFolder()).c_str());
			ImGui::Spacing();
			ImGui::BulletText("TRELLIS.2 4B, by Microsoft (MIT licence)");
			ImGui::BulletText("DINOv3, by Meta (DINOv3 licence)");
			ImGui::BulletText("BiRefNet (MIT licence)");
			ImGui::BulletText("FLUX.2 klein 4B, by Black Forest Labs (Apache 2.0)");
			ImGui::BulletText("Qwen3 4B, by Alibaba (Apache 2.0)");
			ImGui::BulletText("trellis.cpp and stable-diffusion.cpp (MIT licence),");
			ImGui::TextDisabled("      with NVIDIA's CUDA libraries (NVIDIA's licence)");
			ImGui::Spacing();
			ImGui::TextDisabled("From github.com and huggingface.co.");
			if (ImGui::Button("Download")) {
				error.clear();
				generator.Install(error);
			}
		}

		void TrellisWindow::Draw(bool* open, TrellisGenerator& generator, const std::function<void(const std::string&)>& addToScene,
			const std::function<void(const std::string&)>& modelMade, float uiScale) {
			ReleaseOld();
			const TrellisGenerator::Status status = generator.GetStatus();
			const bool busy = status.task != TrellisGenerator::Status::Task::None;
			if (status.models != modelsSeen && !busy) {
				modelsSeen = status.models;
				modelMade(status.model);
				if (addWhenDone) addToScene(status.model);
			}
			if (picking.valid() && picking.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
				const fs::path picked = picking.get();
				if (!picked.empty() && pickingFor >= 0) Show(images[pickingFor], picked);
				pickingFor = -1;
			}
			if (!*open) return;
			if (!ImGui::Begin("Generate 3D Model", open)) {
				ImGui::End();
				return;
			}

			const bool installed = generator.IsInstalled();
			const char* programProblem = TrellisGenerator::ProgramProblem();
			if (programProblem) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.65f, 0.35f, 1.0f));
				ImGui::TextWrapped("%s", programProblem);
				ImGui::PopStyleColor();
			}
			// What is going on, or the last result
			if (busy) {
				ImGui::TextWrapped("%s", status.stage.c_str());
				char overlay[64];
				const int seconds = static_cast<int>(status.seconds);
				if (status.progress >= 0.0f) std::snprintf(overlay, sizeof(overlay), "%.0f %%", status.progress * 100.0f);
				else overlay[0] = '\0';
				ImGui::ProgressBar(status.progress >= 0.0f ? status.progress : -static_cast<float>(ImGui::GetTime()), ImVec2(-FLT_MIN, 0.0f), overlay);
				if (ImGui::Button("Cancel")) generator.Cancel();
				ImGui::SameLine();
				ImGui::TextDisabled("%d min %02d s", seconds / 60, seconds % 60);
				ImGui::Separator();
			}
			const std::string& message = !error.empty() ? error : status.message;
			const bool said = !busy && !message.empty();
			if (said) {
				ImGui::PushStyleColor(ImGuiCol_Text, !error.empty() || status.failed ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.9f, 0.6f, 1.0f));
				ImGui::TextWrapped("%s", message.c_str());
				ImGui::PopStyleColor();
			}
			if (!busy && !status.model.empty()) {
				if (ImGui::Button("Add to Scene")) addToScene(status.model);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", status.model.c_str());
			}
			if (said || (!busy && !status.model.empty())) ImGui::Separator();

			if (!busy && !installed) {
				DrawInstall(generator);
			}
			else if (status.task != TrellisGenerator::Status::Task::Install) {
				ImGui::BeginDisabled(busy);
				ImGui::TextUnformatted("Describe the model");
				ImGui::InputTextMultiline("##text", text, sizeof(text), ImVec2(-FLT_MIN, ImGui::GetTextLineHeight() * 3.5f), ImGuiInputTextFlags_WordWrap);

				ImGui::Spacing();
				const float gap = ImGui::GetStyle().ItemSpacing.x;
				const float size = std::clamp((ImGui::GetContentRegionAvail().x - gap * 2.0f) / 3.0f, 60.0f * uiScale, 160.0f * uiScale);
				const bool hasText = !Trimmed(text).empty();
				DrawSlot("Front", "An image of the model from its front", images[0], 0, size, hasText);
				ImGui::SameLine();
				DrawSlot("Side", "An image of the same model from its side", images[1], 1, size, true);
				ImGui::SameLine();
				DrawSlot("Back", "An image of the same model from behind", images[2], 2, size, true);

				const bool hasFront = !images[0].path.empty();
				if (!images[1].path.empty()) {
					ImGui::TextUnformatted("In the side image its front is at the");
					ImGui::SameLine();
					if (ImGui::RadioButton("left", sideFacesLeft)) sideFacesLeft = true;
					ImGui::SameLine();
					if (ImGui::RadioButton("right", !sideFacesLeft)) sideFacesLeft = false;
				}
				if (hasText && hasFront) {
					ImGui::Checkbox("Redraw the images to match the description", &applyText);
					if (ImGui::IsItemHovered()) ImGui::SetTooltip("Turn it off when the images already show the model you want:\nimages that agree with each other give the best model");
					if (!applyText) ImGui::TextDisabled("The description only gives the model its name");
				}
				else if (hasText) {
					ImGui::TextDisabled("The front is drawn from the description first");
				}

				ImGui::Spacing();
				const char* qualities[] = { "Fast (about 2 minutes)", "Standard (about 5 minutes)", "High (the slowest)" };
				const float field = -ImGui::CalcTextSize("Triangles").x - ImGui::GetStyle().ItemInnerSpacing.x;
				ImGui::SetNextItemWidth(field);
				ImGui::Combo("Quality", &quality, qualities, IM_ARRAYSIZE(qualities));
				ImGui::SetNextItemWidth(field);
				ImGui::InputInt("Triangles", &faces, 10000, 50000);
				faces = faces <= 0 ? 0 : std::clamp(faces, 1000, 1000000);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("How many triangles the model has at most.\n0: as the quality has it (150 000 to 300 000)");
				ImGui::SetNextItemWidth(field);
				ImGui::InputInt("Seed", &seed);
				seed = std::max(seed, 0);
				if (ImGui::IsItemHovered()) ImGui::SetTooltip("Another number makes another model of the same");
				ImGui::SetNextItemWidth(field);
				ImGui::InputTextWithHint("Name", "From the description", name, sizeof(name));
				ImGui::EndDisabled();
				ImGui::Checkbox("Add to the scene when done", &addWhenDone);
				const bool badImage = std::any_of(std::begin(images), std::end(images), [](const Preview& p) { return !p.problem.empty(); });
				ImGui::BeginDisabled(busy || programProblem || badImage || (!hasText && !hasFront));
				if (ImGui::Button("Generate", ImVec2(-FLT_MIN, 0.0f))) {
					TrellisGenerator::Request request;
					request.text = text;
					request.front = images[0].path;
					request.side = images[1].path;
					request.back = images[2].path;
					request.sideFacesLeft = sideFacesLeft;
					request.applyText = applyText;
					request.name = name;
					request.quality = static_cast<TrellisGenerator::Quality>(quality);
					request.seed = static_cast<uint32_t>(seed);
					request.faces = faces;
					error.clear();
					generator.Generate(request, error);
				}
				ImGui::EndDisabled();
				ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
				ImGui::TextWrapped("Saved in %s", Utf8(Core::Project::ProjectRoot() / "Models").c_str());
				ImGui::PopStyleColor();
			}

			if (drawn.path != status.drawn) Show(drawn, status.drawn);
			if (drawn.texture) {
				ImGui::SeparatorText("Drawn from the description");
				const float size = std::min(ImGui::GetContentRegionAvail().x, 200.0f * uiScale);
				ImGui::Image(drawn.texture->GetTexRef(), ImVec2(size, size * drawn.texture->Height / drawn.texture->Width));
			}
			ImGui::End();
		}
	}
}
