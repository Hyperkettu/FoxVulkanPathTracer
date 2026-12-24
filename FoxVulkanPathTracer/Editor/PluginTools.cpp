#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/PluginTools.h"

#ifdef _WIN32
#include <windows.h>
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")
#undef min
#undef max
#endif

namespace Fox {

	namespace Editor {

		namespace PluginTools {

			namespace fs = std::filesystem;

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
			std::string FileName(const std::string& text, const char* fallback) {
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
					result += "_";
				}
				return result.empty() ? fallback : result;
			}

			std::string Gigabytes(uint64_t bytes) {
				char text[32];
				std::snprintf(text, sizeof(text), "%.1f GB", bytes / 1e9);
				return text;
			}
			fs::path BesideEditor(const char* name) {
#ifdef _WIN32
				wchar_t path[MAX_PATH];
				const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
				return fs::path(std::wstring(path, length)).parent_path() / name;
#else
				return name;
#endif
			}

			// --- Programs ---

#ifdef _WIN32
			namespace {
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
			}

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

			namespace {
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
			}
#endif

			// --- Downloads ---

			namespace {
				// Says that a .zip was unpacked, all of it: its SHA-256, in the folder it went to
				fs::path UnpackedMark(const fs::path& folder, const Download& download) {
					return folder / download.unpack / "unpacked.txt";
				}

				bool IsThere(const fs::path& folder, const Download& download) {
					std::error_code error;
					if (download.unpack) {
						std::ifstream in(UnpackedMark(folder, download));
						std::string mark;
						return in >> mark && mark == download.sha256;
					}
					const uintmax_t size = fs::file_size(folder / download.file, error);
					return !error && size == download.size;
				}
			}

			uint64_t BytesMissing(const fs::path& folder, const std::vector<Download>& downloads) {
				uint64_t missing = 0;
				for (const Download& download : downloads) {
					if (IsThere(folder, download)) continue;
					std::error_code error;
					const uintmax_t part = fs::file_size(folder / (std::string(download.file) + ".part"), error);
					missing += download.size - (error ? 0 : std::min<uint64_t>(part, download.size));
					missing = std::max<uint64_t>(missing, 1); // One downloaded but not checked yet
				}
				return missing;
			}

			void InstallFiles(const fs::path& folder, const std::vector<Download>& downloads, const std::atomic<bool>& cancelled,
				const std::function<void(const std::string&, float)>& setStage) {
#ifdef _WIN32
				std::error_code failed;
				fs::create_directories(folder, failed);

				// Room for it (the .zips unpacked are larger)
				uint64_t needed = 0, total = 0, before = 0;
				for (const Download& download : downloads) {
					total += download.size;
					if (!IsThere(folder, download)) needed += download.unpack ? download.size * 3 : download.size;
				}
				const fs::space_info space = fs::space(folder, failed);
				if (!failed && space.available < needed + 2000000000ull) {
					throw std::runtime_error("Not enough room on " + Utf8(folder.root_name()) + ": needs " + Gigabytes(needed + 2000000000ull) + ", has "
						+ Gigabytes(space.available));
				}

				for (const Download& download : downloads) {
					const fs::path target = folder / download.file, part = folder / (std::string(download.file) + ".part");
					const std::string name = Utf8(target.filename());
					if (!IsThere(folder, download)) {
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
								setStage("Downloading " + name + ": " + Gigabytes(before + bytes) + " of " + Gigabytes(total),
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
							setStage("Checking " + name, static_cast<float>(static_cast<double>(bytes) / download.size));
						});
						if (cancelled) throw std::runtime_error("The download was stopped. Download goes on from where it was.");
						if (sha != download.sha256) {
							fs::remove(part, failed);
							throw std::runtime_error(name + " did not arrive intact (its checksum is wrong). Download gets it again.");
						}
						fs::rename(part, target, failed);
						if (failed) throw std::runtime_error("Cannot write " + Utf8(target));
						if (download.unpack) {
							setStage("Unpacking " + name, -1.0f);
							const fs::path into = folder / download.unpack;
							fs::create_directories(into, failed);
							std::string last;
							const int code = Run(SystemProgram(L"tar.exe"), { L"-xf", target.native(), L"-C", into.native() }, folder, {}, cancelled,
								[&](const std::string& line) { last = line; }, [] {}, error);
							if (code != 0) throw std::runtime_error("Cannot unpack " + name + ": " + (error.empty() ? last : error));
							std::ofstream(UnpackedMark(folder, download)) << download.sha256 << "\n";
							fs::remove(target, failed);
						}
					}
					before += download.size;
				}
#else
				throw std::runtime_error("Only on Windows");
#endif
			}
		}
	}
}
