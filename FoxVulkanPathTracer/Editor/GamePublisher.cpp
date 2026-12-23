#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Editor/GamePublisher.h"
#include "FoxVulkanPathTracer/Platform/GameConfig.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"
#include "FoxVulkanPathTracer/Core/TinyGLTF/stb_image_write.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <fstream>
#include <regex>
#include <set>
#include <sstream>

#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shellapi.h>
#endif

namespace Fox {

	namespace Editor {

		namespace fs = std::filesystem;

		namespace {
			fs::path ExecutablePath() {
#ifdef _WIN32
				wchar_t path[MAX_PATH];
				const DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
				return fs::path(std::wstring(path, length));
#else
				return fs::current_path() / "FoxVulkanPathTracer";
#endif
			}

			// A name that works as a file name (letters, digits, spaces, - and _)
			std::string FileName(const std::string& name) {
				std::string out;
				for (char c : name) {
					const unsigned char u = static_cast<unsigned char>(c);
					if (std::isalnum(u) || c == ' ' || c == '-' || c == '_') out += c;
				}
				while (!out.empty() && out.back() == ' ') out.pop_back();
				while (!out.empty() && out.front() == ' ') out.erase(out.begin());
				return out.empty() ? std::string("Game") : out;
			}

			std::string Lower(std::string text) {
				std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return text;
			}

			std::string Megabytes(uint64_t bytes) {
				char text[32];
				std::snprintf(text, sizeof(text), "%.1f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
				return text;
			}

			// --- The game's icon ---

			void AppendU16(std::vector<uint8_t>& out, uint32_t value) {
				out.push_back(static_cast<uint8_t>(value & 0xff));
				out.push_back(static_cast<uint8_t>((value >> 8) & 0xff));
			}
			void AppendU32(std::vector<uint8_t>& out, uint32_t value) {
				AppendU16(out, value & 0xffff);
				AppendU16(out, value >> 16);
			}
			uint32_t ReadU16(const uint8_t* p) { return p[0] | (p[1] << 8); }
			uint32_t ReadU32(const uint8_t* p) { return ReadU16(p) | (ReadU16(p + 2) << 16); }

			// One image of an .ico: its directory entry's fields and its data (PNG or a DIB)
			struct IconImage {
				uint8_t width = 0, height = 0, colors = 0; // 0: 256
				uint16_t planes = 1, bitCount = 32;
				std::vector<uint8_t> data;
			};

			// The images of an .ico file (false: not one)
			bool ReadIco(const std::vector<uint8_t>& file, std::vector<IconImage>& images) {
				images.clear();
				if (file.size() < 6 || ReadU16(&file[0]) != 0 || ReadU16(&file[2]) != 1) return false;
				const uint32_t count = ReadU16(&file[4]);
				if (count == 0 || file.size() < 6 + count * 16) return false;
				for (uint32_t i = 0; i < count; i++) {
					const uint8_t* entry = &file[6 + i * 16];
					const uint32_t bytes = ReadU32(entry + 8), offset = ReadU32(entry + 12);
					if (bytes == 0 || offset > file.size() || bytes > file.size() - offset) return false;
					IconImage image;
					image.width = entry[0];
					image.height = entry[1];
					image.colors = entry[2];
					image.planes = static_cast<uint16_t>(ReadU16(entry + 4));
					image.bitCount = static_cast<uint16_t>(ReadU16(entry + 6));
					image.data.assign(file.begin() + offset, file.begin() + offset + bytes);
					images.push_back(std::move(image));
				}
				return true;
			}

			// A square RGBA image scaled to size x size: each pixel the average of the source pixels under it (weighted by
			// their alpha, so transparent pixels do not darken the edges)
			std::vector<uint8_t> ScaleSquare(const std::vector<uint8_t>& source, int sourceSize, int size) {
				std::vector<uint8_t> out(static_cast<size_t>(size) * size * 4);
				const double step = static_cast<double>(sourceSize) / size;
				for (int y = 0; y < size; y++) {
					const int y0 = static_cast<int>(y * step), y1 = std::max(y0 + 1, static_cast<int>((y + 1) * step));
					for (int x = 0; x < size; x++) {
						const int x0 = static_cast<int>(x * step), x1 = std::max(x0 + 1, static_cast<int>((x + 1) * step));
						double sum[4] = {};
						int count = 0;
						for (int sy = y0; sy < std::min(y1, sourceSize); sy++) {
							for (int sx = x0; sx < std::min(x1, sourceSize); sx++) {
								const uint8_t* p = &source[(static_cast<size_t>(sy) * sourceSize + sx) * 4];
								const double a = p[3] / 255.0;
								sum[0] += p[0] * a; sum[1] += p[1] * a; sum[2] += p[2] * a; sum[3] += p[3];
								count++;
							}
						}
						uint8_t* d = &out[(static_cast<size_t>(y) * size + x) * 4];
						const double alpha = count ? sum[3] / count : 0.0;
						const double weight = alpha > 0.0 ? alpha / 255.0 * count : 1.0;
						for (int c = 0; c < 3; c++) d[c] = static_cast<uint8_t>(std::clamp(sum[c] / weight + 0.5, 0.0, 255.0));
						d[3] = static_cast<uint8_t>(std::clamp(alpha + 0.5, 0.0, 255.0));
					}
				}
				return out;
			}

			// The game's icon as an .ico file's bytes: an .ico as it is, or an image (PNG, JPG, BMP, TGA...) made into one
			// in the sizes Windows shows (256 down to 16 pixels, each a PNG), padded to a square with transparency
			bool MakeIcon(const fs::path& file, std::vector<uint8_t>& ico, std::string& failure) {
				std::ifstream in(file, std::ios::binary);
				std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
				if (bytes.empty()) {
					failure = "Cannot read the icon " + file.string() + ".";
					return false;
				}
				std::vector<IconImage> images;
				if (Lower(file.extension().string()) == ".ico") {
					if (!ReadIco(bytes, images)) {
						failure = file.string() + " is not an icon file (.ico).";
						return false;
					}
					ico = std::move(bytes);
					return true;
				}
				int width = 0, height = 0, channels = 0;
				stbi_uc* pixels = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()), &width, &height, &channels, 4);
				if (!pixels) {
					failure = "The icon " + file.string() + " is not an image the engine reads (an .ico, PNG, JPG, BMP or TGA).";
					return false;
				}
				// Centred on a transparent square
				const int side = std::max(width, height);
				std::vector<uint8_t> square(static_cast<size_t>(side) * side * 4, 0);
				const int left = (side - width) / 2, top = (side - height) / 2;
				for (int y = 0; y < height; y++) {
					std::memcpy(&square[(static_cast<size_t>(y + top) * side + left) * 4], pixels + static_cast<size_t>(y) * width * 4, static_cast<size_t>(width) * 4);
				}
				stbi_image_free(pixels);

				for (int size : { 256, 128, 64, 48, 32, 24, 16 }) {
					const std::vector<uint8_t> scaled = ScaleSquare(square, side, size);
					IconImage image;
					image.width = image.height = static_cast<uint8_t>(size == 256 ? 0 : size);
					stbi_write_png_to_func([](void* context, void* data, int length) {
						auto* out = static_cast<std::vector<uint8_t>*>(context);
						out->insert(out->end(), static_cast<uint8_t*>(data), static_cast<uint8_t*>(data) + length);
					}, &image.data, size, size, 4, scaled.data(), size * 4);
					if (image.data.empty()) {
						failure = "Cannot make the icon from " + file.string() + ".";
						return false;
					}
					images.push_back(std::move(image));
				}
				ico.clear();
				AppendU16(ico, 0);
				AppendU16(ico, 1);
				AppendU16(ico, static_cast<uint32_t>(images.size()));
				uint32_t offset = static_cast<uint32_t>(6 + images.size() * 16);
				for (const IconImage& image : images) {
					ico.push_back(image.width);
					ico.push_back(image.height);
					ico.push_back(image.colors);
					ico.push_back(0);
					AppendU16(ico, image.planes);
					AppendU16(ico, image.bitCount);
					AppendU32(ico, static_cast<uint32_t>(image.data.size()));
					AppendU32(ico, offset);
					offset += static_cast<uint32_t>(image.data.size());
				}
				for (const IconImage& image : images) ico.insert(ico.end(), image.data.begin(), image.data.end());
				return true;
			}

#ifdef _WIN32
			// Gives an executable another icon: its icon resources (the engine's, from FoxVulkanPathTracer.rc) replaced by
			// those of an .ico, so Explorer, the taskbar, shortcuts and the windows (SDL's and the splash's take the
			// executable's first icon) show it
			bool SetExecutableIcon(const fs::path& executable, const std::vector<uint8_t>& ico, std::string& failure) {
				std::vector<IconImage> images;
				if (!ReadIco(ico, images)) {
					failure = "The icon is not an icon file.";
					return false;
				}
				// The icon resources there now, to remove: names (numbers, or text) and languages
				struct Resource { LPCWSTR type; std::wstring name; WORD id = 0; WORD language = 0; };
				struct Found { LPCWSTR type; std::vector<Resource> list; };
				Found found;
				if (HMODULE module = LoadLibraryExW(executable.c_str(), nullptr, LOAD_LIBRARY_AS_DATAFILE | LOAD_LIBRARY_AS_IMAGE_RESOURCE)) {
					for (LPCWSTR type : { RT_GROUP_ICON, RT_ICON }) {
						found.type = type;
						EnumResourceNamesW(module, type, [](HMODULE module, LPCWSTR type, LPWSTR name, LONG_PTR parameter) -> BOOL {
							auto* found = reinterpret_cast<Found*>(parameter);
							Resource resource;
							resource.type = found->type;
							if (IS_INTRESOURCE(name)) resource.id = static_cast<WORD>(reinterpret_cast<ULONG_PTR>(name));
							else resource.name = name;
							struct Context { Found* found; Resource resource; } context{ found, resource };
							EnumResourceLanguagesW(module, type, name, [](HMODULE, LPCWSTR, LPCWSTR, WORD language, LONG_PTR parameter) -> BOOL {
								auto* context = reinterpret_cast<Context*>(parameter);
								Resource resource = context->resource;
								resource.language = language;
								context->found->list.push_back(resource);
								return TRUE;
							}, reinterpret_cast<LONG_PTR>(&context));
							return TRUE;
						}, reinterpret_cast<LONG_PTR>(&found));
					}
					FreeLibrary(module);
				}
				// The new ones in the language of the old group (the one the program loads), else neutral
				WORD language = MAKELANGID(LANG_NEUTRAL, SUBLANG_NEUTRAL);
				for (const Resource& resource : found.list) {
					if (resource.type == RT_GROUP_ICON) {
						language = resource.language;
						break;
					}
				}

				HANDLE update = BeginUpdateResourceW(executable.c_str(), FALSE);
				if (!update) {
					failure = "Cannot change the icon of " + executable.string() + " (error " + std::to_string(GetLastError()) + ").";
					return false;
				}
				bool ok = true;
				for (const Resource& resource : found.list) {
					const LPCWSTR name = resource.name.empty() ? MAKEINTRESOURCEW(resource.id) : resource.name.c_str();
					ok = ok && UpdateResourceW(update, resource.type, name, resource.language, nullptr, 0);
				}
				// Each image an RT_ICON (numbered from 1), and the group naming them: resource 1, the program's icon
				std::vector<uint8_t> group;
				AppendU16(group, 0);
				AppendU16(group, 1);
				AppendU16(group, static_cast<uint32_t>(images.size()));
				for (size_t i = 0; i < images.size() && ok; i++) {
					const IconImage& image = images[i];
					ok = UpdateResourceW(update, RT_ICON, MAKEINTRESOURCEW(i + 1), language, const_cast<uint8_t*>(image.data.data()),
						static_cast<DWORD>(image.data.size()));
					group.push_back(image.width);
					group.push_back(image.height);
					group.push_back(image.colors);
					group.push_back(0);
					AppendU16(group, image.planes);
					AppendU16(group, image.bitCount);
					AppendU32(group, static_cast<uint32_t>(image.data.size()));
					AppendU16(group, static_cast<uint32_t>(i + 1));
				}
				ok = ok && UpdateResourceW(update, RT_GROUP_ICON, MAKEINTRESOURCEW(1), language, group.data(), static_cast<DWORD>(group.size()));
				if (!ok) {
					failure = "Cannot change the icon of " + executable.string() + " (error " + std::to_string(GetLastError()) + ").";
					EndUpdateResourceW(update, TRUE); // Discarded
					return false;
				}
				if (!EndUpdateResourceW(update, FALSE)) {
					failure = "Cannot write the icon into " + executable.string() + " (error " + std::to_string(GetLastError()) + ").";
					return false;
				}
				return true;
			}
#endif

			// The asset folders a game reads (the rest of what it needs, scripts, shaders and settings, goes whole)
			const std::vector<std::string>& AssetFolderNames() {
				static const std::vector<std::string> folders = {
					"Animations", "Effects", "Fonts", "Materials", "Models", "Prefabs", "Scenes", "Sounds", "Textures" };
				return folders;
			}

			// Blender's own files are the models' sources, not the game's
			bool SourceOnly(const fs::path& file) {
				const std::string extension = Lower(file.extension().string());
				return extension == ".blend" || extension == ".blend1";
			}

			// Under a build folder of a C# project (bin, obj): not a script of the game
			bool InBuildFolder(const fs::path& relative) {
				for (const auto& part : relative) {
					const std::string p = Lower(part.string());
					if (p == "bin" || p == "obj") return true;
				}
				return false;
			}

			std::string ReadText(const fs::path& file) {
				std::ifstream in(file, std::ios::binary);
				std::stringstream text;
				text << in.rdbuf();
				return text.str();
			}

			// --- The assets a game uses ---

			// Follows what the start scene and the scripts name: every string in a scene, prefab, material or effect
			// file (and every string literal of a script) that is the path of a file under an asset folder is one, and
			// those files are read in turn. A .gltf's buffers and images are named relative to it.
			// A file of the project, or else of the engine (paths as in the project: relative, forward slashes)
			bool IsAssetFile(const std::string& path) {
				std::error_code error;
				return fs::is_regular_file(fs::path(Fox::Core::Project::Resolve(path)), error);
			}

			// A scene file as the project names it: from its folder, forward slashes ("" when it is not in it)
			std::string ProjectPath(const std::string& file) {
				if (file.empty()) return {};
				std::error_code error;
				fs::path path(file);
				if (path.is_absolute()) path = fs::relative(path, fs::current_path(), error);
				const std::string normal = path.lexically_normal().generic_string();
				if (error || normal.rfind("..", 0) == 0 || normal.find(':') != std::string::npos) return {};
				return normal;
			}

			// The same file (Windows' names: any case)
			bool SameFile(const std::string& a, const std::string& b) {
				return !a.empty() && Lower(a) == Lower(b);
			}

			// The scenes a game can start with: the project's own (not the engine's samples)
			std::vector<std::string> ProjectScenes() {
				std::vector<std::string> scenes;
				for (const std::string& file : Fox::Core::Project::ListFiles("Scenes", true)) {
					if (Lower(fs::path(file).extension().string()) != ".json") continue;
					if (file.rfind("Scenes/Start/", 0) == 0 || Fox::Core::Project::FromEngine(file)) continue;
					scenes.push_back(file);
				}
				return scenes;
			}

			class AssetCollector {
			public:
				std::set<std::string> files;   // As the game names them (the project's, else the engine's), forward slashes
				std::set<std::string> missing; // Named, not there

				void Add(const std::string& file) {
					if (!seen.insert(file).second) return;
					files.insert(file);
					const std::string extension = Lower(fs::path(file).extension().string());
					if (extension == ".json" || extension == ".foxmat" || extension == ".foxfx" || extension == ".gltf" || extension == ".cs") {
						queue.push_back(file);
					}
				}

				// A script: scanned, but copied with the other scripts (not an asset)
				void Scan(const std::string& file) {
					queue.push_back(file);
				}

				// Not an asset of the game, whatever names it
				void Skip(const std::string& file) {
					seen.insert(file);
				}

				void Run() {
					while (!queue.empty()) {
						const std::string file = queue.front();
						queue.pop_front();
						ScanFile(file);
					}
					// What the engine loads itself, for what the game has
					if (particles) {
						for (const std::string& file : Fox::Core::Project::ListFiles("Textures/particles", true)) files.insert(file);
						AddIfThere("Textures/vahtera/vahtera_leaf.png"); // Falling leaves
					}
					if (box) {
						AddIfThere("Models/box.glb"); // Spawn("box")
					}
				}

				void AddIfThere(const std::string& file) {
					if (IsAssetFile(file)) files.insert(file);
				}

			private:
				std::deque<std::string> queue;
				std::set<std::string> seen;
				bool particles = false; // Particle effects in it: the built-in effects' sprites
				bool box = false;

				static bool InAssetFolder(const std::string& path) {
					const std::string top = Lower(path.substr(0, path.find('/')));
					for (const std::string& folder : AssetFolderNames()) {
						if (Lower(folder) == top) return true;
					}
					return false;
				}

				// A string as a path from the project's folder, if it can be one
				static std::string Normalize(std::string text) {
					while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) text.pop_back();
					while (!text.empty() && std::isspace(static_cast<unsigned char>(text.front()))) text.erase(text.begin());
					if (text.empty() || text.size() > 400 || text.find('\n') != std::string::npos) return {};
					std::replace(text.begin(), text.end(), '\\', '/');
					if (text.rfind("./", 0) == 0) text = text.substr(2);
					if (text.empty() || text[0] == '/' || text.find(':') != std::string::npos) return {};
					const std::string normal = fs::path(text).lexically_normal().generic_string();
					if (normal.empty() || normal.rfind("..", 0) == 0) return {};
					return normal;
				}

				void Consider(const std::string& text, bool fromScript) {
					const std::string path = Normalize(text);
					if (path.empty()) return;
					std::error_code error;
					if (path.find('/') != std::string::npos && InAssetFolder(path)) {
						if (IsAssetFile(path)) {
							if (!SourceOnly(path)) Add(path);
						}
						else if (!fs::is_directory(fs::path(Fox::Core::Project::Resolve(path)), error) && fs::path(path).has_extension()) {
							missing.insert(path);
						}
						return;
					}
					// Scripts name materials, effects, prefabs and scenes by name too
					if (fromScript && path.find('/') == std::string::npos && path.size() < 100) {
						if (Lower(path) == "box") box = true;
						for (const std::string& candidate : { "Materials/" + path + ".foxmat", "Effects/" + path + ".foxfx",
							"Prefabs/" + path + ".prefab.json", "Scenes/" + path + ".json" }) {
							if (IsAssetFile(candidate)) Add(candidate);
						}
					}
				}

				// fromScript: a script's fields, as set in the Inspector (which name scenes and such by name, as scripts do)
				void Walk(const nlohmann::json& value, bool fromScript = false) {
					if (value.is_string()) {
						Consider(value.get<std::string>(), fromScript);
					}
					else if (value.is_object()) {
						for (const auto& [key, item] : value.items()) {
							if (key == "particles" && item.is_object()) particles = true;
							Walk(item, fromScript || key == "fields");
						}
					}
					else if (value.is_array()) {
						for (const auto& item : value) Walk(item, fromScript);
					}
				}

				void ScanFile(const std::string& file) {
					const std::string extension = Lower(fs::path(file).extension().string());
					const std::string text = ReadText(fs::path(Fox::Core::Project::Resolve(file)));
					if (extension == ".cs") {
						// String literals (regular and verbatim)
						static const std::regex literal(R"re(@?"((?:[^"\\\n]|\\.)*)")re");
						for (auto it = std::sregex_iterator(text.begin(), text.end(), literal); it != std::sregex_iterator(); ++it) {
							std::string value = (*it)[1].str();
							// \\ in a regular literal is one backslash
							std::string unescaped;
							for (size_t i = 0; i < value.size(); i++) {
								if (value[i] == '\\' && i + 1 < value.size() && it->str()[0] != '@') {
									unescaped += value[++i];
								}
								else {
									unescaped += value[i];
								}
							}
							Consider(unescaped, true);
						}
						if (text.find("Effects.") != std::string::npos || text.find(".Particles") != std::string::npos) particles = true;
						return;
					}
					const nlohmann::json json = nlohmann::json::parse(text, nullptr, false);
					if (json.is_discarded()) return;
					if (extension == ".foxfx") particles = true;
					if (extension == ".gltf") {
						// Its buffers and images, beside it
						const fs::path folder = fs::path(file).parent_path();
						for (const char* list : { "buffers", "images" }) {
							if (!json.contains(list) || !json[list].is_array()) continue;
							for (const auto& item : json[list]) {
								const std::string uri = item.value("uri", std::string());
								if (uri.empty() || uri.rfind("data:", 0) == 0) continue;
								std::string decoded;
								for (size_t i = 0; i < uri.size(); i++) {
									if (uri[i] == '%' && i + 2 < uri.size()) {
										decoded += static_cast<char>(std::stoi(uri.substr(i + 1, 2), nullptr, 16));
										i += 2;
									}
									else {
										decoded += uri[i];
									}
								}
								const std::string path = (folder / decoded).lexically_normal().generic_string();
								if (IsAssetFile(path)) files.insert(path);
								else missing.insert(path);
							}
						}
						return;
					}
					Walk(json);
				}
			};

			// --- The installer ---

			// The same for every version of a game (so a newer one installs over the older), its own for each game
			std::string AppId(const std::string& key) {
				auto fnv = [&](uint64_t hash) {
					for (unsigned char c : key) {
						hash ^= c;
						hash *= 1099511628211ull;
					}
					return hash;
				};
				const uint64_t a = fnv(14695981039346656037ull), b = fnv(0x6a09e667f3bcc909ull);
				uint8_t bytes[16];
				for (int i = 0; i < 8; i++) {
					bytes[i] = static_cast<uint8_t>(a >> (i * 8));
					bytes[8 + i] = static_cast<uint8_t>(b >> (i * 8));
				}
				bytes[6] = static_cast<uint8_t>((bytes[6] & 0x0F) | 0x40); // A version 4 (random-like) GUID
				bytes[8] = static_cast<uint8_t>((bytes[8] & 0x3F) | 0x80);
				char text[40];
				std::snprintf(text, sizeof(text), "%02X%02X%02X%02X-%02X%02X-%02X%02X-%02X%02X-%02X%02X%02X%02X%02X%02X",
					bytes[0], bytes[1], bytes[2], bytes[3], bytes[4], bytes[5], bytes[6], bytes[7],
					bytes[8], bytes[9], bytes[10], bytes[11], bytes[12], bytes[13], bytes[14], bytes[15]);
				return text;
			}

			// A value of an Inno Setup directive: { starts a constant there, so a literal one is doubled
			std::string InnoValue(const std::string& text) {
				std::string out;
				for (char c : text) {
					if (c == '"' || c == '\r' || c == '\n') continue;
					out += c;
					if (c == '{') out += '{';
				}
				return out;
			}

			// Digits and dots only (Windows' version resource wants 1 to 4 numbers)
			bool NumericVersion(const std::string& version) {
				if (version.empty()) return false;
				int dots = 0;
				for (char c : version) {
					if (c == '.') dots++;
					else if (!std::isdigit(static_cast<unsigned char>(c))) return false;
				}
				return dots <= 3 && version.front() != '.' && version.back() != '.';
			}

			std::string InstallerScript(const std::string& gameName, const std::string& fileName, const std::string& exeName,
				const std::string& version, const std::string& publisher, const fs::path& gameFolder, const fs::path& outputFolder,
				const std::string& outputName, const fs::path& icon, bool hasScripts) {
				const std::string name = InnoValue(gameName);
				std::ostringstream iss;
				iss << "; " << gameName << "'s setup program, made by Fox Engine's Publish Game\n\n"
					<< "[Setup]\n"
					<< "AppId={{" << AppId("FoxGame:" + Lower(fileName)) << "}\n"
					<< "AppName=" << name << "\n"
					<< "AppVersion=" << InnoValue(version) << "\n"
					<< "AppVerName=" << name << " " << InnoValue(version) << "\n";
				if (!publisher.empty()) iss << "AppPublisher=" << InnoValue(publisher) << "\n";
				if (NumericVersion(version)) iss << "VersionInfoVersion=" << version << "\n";
				iss << "VersionInfoProductName=" << name << "\n"
					<< "VersionInfoDescription=" << name << " Setup\n"
					<< "; Per user (no administrator needed): {autopf} is %LOCALAPPDATA%\\Programs, where the game may write its log\n"
					<< "PrivilegesRequired=lowest\n"
					<< "DefaultDirName={autopf}\\" << InnoValue(fileName) << "\n"
					<< "DefaultGroupName=" << name << "\n"
					<< "DisableProgramGroupPage=yes\n"
					<< "ArchitecturesAllowed=x64compatible\n"
					<< "ArchitecturesInstallIn64BitMode=x64compatible\n"
					<< "MinVersion=10.0\n";
				std::error_code error;
				if (fs::is_regular_file(icon, error)) iss << "SetupIconFile=" << InnoValue(icon.string()) << "\n";
				iss << "UninstallDisplayIcon={app}\\" << InnoValue(exeName) << "\n"
					<< "UninstallDisplayName=" << name << "\n"
					<< "WizardStyle=modern\n"
					<< "Compression=lzma2\n"
					<< "SolidCompression=yes\n"
					<< "OutputDir=" << InnoValue(outputFolder.string()) << "\n"
					<< "OutputBaseFilename=" << InnoValue(outputName) << "\n"
					<< "; A running game is closed before its files are replaced or removed\n"
					<< "CloseApplications=yes\n\n"
					<< "[Languages]\n"
					<< "Name: \"english\"; MessagesFile: \"compiler:Default.isl\"\n\n"
					<< "[Tasks]\n"
					<< "Name: \"desktopicon\"; Description: \"{cm:CreateDesktopIcon}\"; GroupDescription: \"{cm:AdditionalIcons}\"; Flags: unchecked\n\n"
					<< "[Files]\n"
					<< "Source: \"" << InnoValue(gameFolder.string()) << "\\*\"; DestDir: \"{app}\"; Flags: ignoreversion recursesubdirs createallsubdirs\n\n"
					<< "[Icons]\n"
					<< "Name: \"{autoprograms}\\" << name << "\"; Filename: \"{app}\\" << InnoValue(exeName) << "\"; WorkingDir: \"{app}\"\n"
					<< "Name: \"{autodesktop}\\" << name << "\"; Filename: \"{app}\\" << InnoValue(exeName) << "\"; WorkingDir: \"{app}\"; Tasks: desktopicon\n\n"
					<< "[Run]\n"
					<< "Filename: \"{app}\\" << InnoValue(exeName) << "\"; WorkingDir: \"{app}\"; Description: \"{cm:LaunchProgram," << name
					<< "}\"; Flags: nowait postinstall skipifsilent\n\n"
					<< "[UninstallDelete]\n"
					<< "; What the game made itself\n"
					<< "Type: files; Name: \"{app}\\Game.log\"\n"
					<< "Type: filesandordirs; Name: \"{app}\\Scripts\\bin\"\n"
					<< "Type: filesandordirs; Name: \"{app}\\Scripts\\obj\"\n";
				if (hasScripts) {
					std::string pascalName;
					for (char c : gameName) {
						pascalName += c;
						if (c == '\'') pascalName += '\'';
					}
					iss << "\n[Code]\n"
						<< "// The game's scripts run on .NET 10\n"
						<< "function DotNetRuntimeInstalled(): Boolean;\n"
						<< "var\n  Found: TFindRec;\n"
						<< "begin\n"
						<< "  Result := FindFirst(ExpandConstant('{commonpf64}\\dotnet\\shared\\Microsoft.NETCore.App\\10.*'), Found);\n"
						<< "  if Result then\n    FindClose(Found);\n"
						<< "end;\n\n"
						<< "procedure CurStepChanged(CurStep: TSetupStep);\n"
						<< "var\n  ErrorCode: Integer;\n"
						<< "begin\n"
						<< "  if (CurStep = ssPostInstall) and not DotNetRuntimeInstalled() and not WizardSilent() then\n"
						<< "  begin\n"
						<< "    if MsgBox('" << pascalName << " needs the .NET 10 runtime, which is not installed.' + #13#10#13#10 + "
						<< "'Open the .NET 10 download page?', mbConfirmation, MB_YESNO) = IDYES then\n"
						<< "      ShellExec('open', 'https://dotnet.microsoft.com/download/dotnet/10.0', '', '', SW_SHOWNORMAL, ewNoWait, ErrorCode);\n"
						<< "  end;\n"
						<< "end;\n";
				}
				return iss.str();
			}

#ifdef _WIN32
			// Runs a program without a window, its output into a file; its exit code (-1: it could not start)
			int RunHidden(const std::wstring& commandLine, const fs::path& workingDirectory, const fs::path& outputFile) {
				SECURITY_ATTRIBUTES security{ sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE };
				HANDLE output = CreateFileW(outputFile.wstring().c_str(), GENERIC_WRITE, FILE_SHARE_READ, &security, CREATE_ALWAYS,
					FILE_ATTRIBUTE_NORMAL, nullptr);
				STARTUPINFOW startup{};
				startup.cb = sizeof(startup);
				startup.dwFlags = STARTF_USESTDHANDLES;
				startup.hStdOutput = output;
				startup.hStdError = output;
				startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
				PROCESS_INFORMATION process{};
				std::wstring command = commandLine;
				const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW, nullptr,
					workingDirectory.wstring().c_str(), &startup, &process);
				DWORD code = static_cast<DWORD>(-1);
				if (started) {
					WaitForSingleObject(process.hProcess, INFINITE);
					GetExitCodeProcess(process.hProcess, &code);
					CloseHandle(process.hThread);
					CloseHandle(process.hProcess);
				}
				if (output != INVALID_HANDLE_VALUE) CloseHandle(output);
				return started ? static_cast<int>(code) : -1;
			}

			// Where this process loaded a library from (empty: not loaded)
			fs::path LoadedLibrary(const wchar_t* name) {
				HMODULE module = GetModuleHandleW(name);
				if (!module) return {};
				wchar_t path[MAX_PATH];
				const DWORD length = GetModuleFileNameW(module, path, MAX_PATH);
				return length ? fs::path(std::wstring(path, length)) : fs::path();
			}
#endif
		}

		GamePublisher::GamePublisher() = default;

		GamePublisher::~GamePublisher() {
			if (worker.joinable()) {
				worker.join();
			}
		}

		std::string GamePublisher::FindInnoSetup() {
#ifdef _WIN32
			std::vector<fs::path> candidates;
			wchar_t found[MAX_PATH];
			if (SearchPathW(nullptr, L"ISCC.exe", nullptr, MAX_PATH, found, nullptr)) candidates.push_back(found);
			for (const char* variable : { "LOCALAPPDATA", "ProgramFiles(x86)", "ProgramFiles" }) {
				char* value = nullptr;
				size_t length = 0;
				if (_dupenv_s(&value, &length, variable) == 0 && value) {
					const fs::path base(value);
					free(value);
					candidates.push_back(std::string(variable) == "LOCALAPPDATA" ? base / "Programs" / "Inno Setup 6" / "ISCC.exe"
						: base / "Inno Setup 6" / "ISCC.exe");
				}
			}
			std::error_code error;
			for (const fs::path& candidate : candidates) {
				if (fs::is_regular_file(candidate, error)) return candidate.string();
			}
#endif
			return {};
		}

		GamePublisher::Status GamePublisher::GetStatus() {
			std::lock_guard<std::mutex> lock(mutex);
			Status result = status;
			result.busy = busy;
			return result;
		}

		void GamePublisher::Draw(bool* open, const Context& context, float uiScale) {
			if (!*open) {
				initialized = false; // Looked at again (the scene's name, Inno Setup) when it opens next
				return;
			}
			// A name from the scene's, and a folder beside the project's
			if (!initialized) {
				initialized = true;
				if (name[0] == '\0') {
					std::string stem = fs::path(context.scenePath).stem().string();
					if (stem.empty() || stem == "default") stem = "My Game";
					std::replace(stem.begin(), stem.end(), '_', ' ');
					if (!stem.empty()) stem[0] = static_cast<char>(std::toupper(static_cast<unsigned char>(stem[0])));
					std::snprintf(name, sizeof(name), "%s", stem.c_str());
					const std::string target = (fs::path("..") / "Published" / FileName(stem)).generic_string();
					std::snprintf(folder, sizeof(folder), "%s", target.c_str());
				}
				innoSetup = FindInnoSetup();
			}
			if (preset < 0) {
				preset = std::clamp(context.preset, 0, std::max(static_cast<int>(context.presets.size()) - 1, 0));
			}

			// Its width fixed, its height whatever it holds (the progress and the result below the button)
			const float width = 500.0f * uiScale;
			ImGui::SetNextWindowSizeConstraints(ImVec2(width, 0.0f), ImVec2(width, FLT_MAX));
			ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
			if (!ImGui::Begin("Publish Game", open, ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_AlwaysAutoResize)) {
				ImGui::End();
				return;
			}
			ImGui::PushTextWrapPos(width - ImGui::GetStyle().WindowPadding.x);
			const bool working = busy;
			ImGui::TextWrapped("The project made into a game that runs without the editor: it starts playing its start scene "
				"at once, through the scene's game camera.");
			ImGui::Spacing();

			ImGui::BeginDisabled(working);
			ImGui::SeparatorText("Game");
			ImGui::InputText("Name", name, sizeof(name));
			ImGui::InputText("Folder", folder, sizeof(folder));
			ImGui::SetItemTooltip("Where the game goes (from the project's folder). Published there before: replaced.");
			ImGui::InputText("Version", version, sizeof(version));
			ImGui::SetItemTooltip("Shown on the splash screen; an installer's newer version installs over an older one (numbers and dots, e.g. 1.2.0)");
			{
				const std::string chosen = Fox::Core::Project::StartScene();
				const std::string openScene = ProjectPath(context.scenePath);
				const std::string openLabel = "The open scene" + (openScene.empty() ? std::string() : " (" + openScene + ")");
				if (ImGui::BeginCombo("Start scene", chosen.empty() ? openLabel.c_str() : chosen.c_str())) {
					if (ImGui::IsWindowAppearing()) scenes = ProjectScenes();
					if (ImGui::Selectable((openLabel + "##open").c_str(), chosen.empty())) Fox::Core::Project::SetStartScene("");
					if (!scenes.empty()) ImGui::Separator();
					for (const std::string& scene : scenes) {
						if (ImGui::Selectable(scene.c_str(), scene == chosen)) Fox::Core::Project::SetStartScene(scene);
					}
					ImGui::EndCombo();
				}
				ImGui::SetItemTooltip("The scene the game starts with: whichever is open in the editor, or always the same one "
					"of the project's scenes (remembered in the project).");
				if (chosen.empty() || SameFile(chosen, openScene)) ImGui::TextDisabled("It is open: it goes in as it is now.");
				else if (IsAssetFile(chosen)) ImGui::TextDisabled("It is not open: it goes in as it was last saved.");
				else ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.35f, 1.0f), "Not found: %s", chosen.c_str());
			}

			ImGui::SeparatorText("Splash screen and icon");
			auto fileField = [](const char* label, char* text, size_t size, const char* tooltip, const char* empty) {
				ImGui::InputText(label, text, size);
				ImGui::SetItemTooltip("%s", tooltip);
				std::error_code fileError;
				if (text[0] == '\0') ImGui::TextDisabled("%s", empty);
				else if (!fs::is_regular_file(fs::path(text), fileError)) ImGui::TextColored(ImVec4(1.0f, 0.6f, 0.35f, 1.0f), "Not found: %s", text);
			};
			fileField("Splash image", splash, sizeof(splash),
				"Shown while the game loads, with the game's name and version under it: a PNG, JPG, BMP or TGA of any size "
				"(the splash takes its proportions, up to two fifths of the screen's width). From the project's folder "
				"(Textures/...) or a full path.", "Empty: the Fox Engine logo");
			fileField("Icon", icon, sizeof(icon),
				"The game's icon, written into its executable: Explorer, the taskbar, the window, shortcuts, Windows' installed "
				"apps and the installer show it. An .ico as it is, or an image (PNG...) made into one in the sizes Windows uses: "
				"square, 256 x 256 or more, looks best (others are padded with transparency).", "Empty: the Fox Engine icon");

			ImGui::SeparatorText("Start-up");
			ImGui::Checkbox("Fullscreen", &fullscreen);
			ImGui::SetItemTooltip("T switches between fullscreen and a window while the game runs");
			if (!context.presets.empty()) {
				const char* current = context.presets[std::clamp(preset, 0, static_cast<int>(context.presets.size()) - 1)].c_str();
				if (ImGui::BeginCombo("Render preset", current)) {
					for (int p = 0; p < static_cast<int>(context.presets.size()); p++) {
						if (ImGui::Selectable(context.presets[p].c_str(), p == preset)) preset = p;
					}
					ImGui::EndCombo();
				}
			}
			ImGui::TextDisabled("Render pipeline: %s", context.pipeline.c_str());

			ImGui::SeparatorText("Assets");
			ImGui::Checkbox("Only the assets the game uses", &onlyUsedAssets);
			ImGui::SetItemTooltip("What the start scene names (models, textures, materials, effects, prefabs, sounds, fonts, "
				"animations, other scenes), what those files name in turn, what the scripts name in their strings, and what the "
				"engine loads itself.\nOff: every file of Models, Textures, Materials, Effects, Sounds, Fonts, Animations, Prefabs and Scenes.");
			ImGui::TextDisabled(onlyUsedAssets ? "A script loading a file from a path it builds at run time (not written out in it) needs it switched off."
				: "Every asset of the project goes in.");

			ImGui::Checkbox("All the project's scenes", &allScenes);
			ImGui::SetItemTooltip("Scenes the game goes to with Scene.Load go in when a script (or a script's field in the Inspector) "
				"names them.\nOn: every scene of the project with its assets, for names made at run time (\"level\" + number).");

			ImGui::SeparatorText("Installer");
			ImGui::BeginDisabled(innoSetup.empty());
			ImGui::Checkbox("Make an installer for the game", &installer);
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("A Windows setup program beside the game's folder: it installs the game for the user, adds "
				"Start menu (and desktop) shortcuts, and lists it in Windows' installed apps, to uninstall it from.");
			if (innoSetup.empty()) {
				installer = false;
				ImGui::TextDisabled("Needs Inno Setup 6: winget install JRSoftware.InnoSetup");
				ImGui::SameLine();
				if (ImGui::SmallButton("Look again")) innoSetup = FindInnoSetup();
			}
			if (installer) {
				ImGui::InputText("Publisher", publisherName, sizeof(publisherName));
				ImGui::SetItemTooltip("Shown in Windows' installed apps (optional)");
			}

			ImGui::Spacing();
			if (ImGui::Button("Publish", ImVec2(120.0f * uiScale, 0.0f))) {
				Options options;
				options.name = name;
				options.folder = folder;
				options.startScene = Fox::Core::Project::StartScene();
				options.fullscreen = fullscreen;
				options.preset = preset;
				options.onlyUsedAssets = onlyUsedAssets;
				options.allScenes = allScenes;
				options.installer = installer;
				options.version = version;
				options.publisher = publisherName;
				options.splash = splash;
				options.icon = icon;
				std::string error;
				if (!Publish(context, options, error)) {
					std::lock_guard<std::mutex> lock(mutex);
					status.message = error;
					status.succeeded = false;
				}
			}
			ImGui::EndDisabled();

			// Progress, then the result
			if (busy) {
				if (phase == 2) {
					char label[96];
					std::snprintf(label, sizeof(label), "Making the installer (Inno Setup)... %.0f s", ImGui::GetTime() - installerStarted);
					ImGui::ProgressBar(-1.0f * static_cast<float>(ImGui::GetTime()), ImVec2(-1.0f, 0.0f), label);
				}
				else {
					const uint64_t total = std::max<uint64_t>(bytesTotal, 1);
					const float fraction = static_cast<float>(static_cast<double>(bytesDone) / static_cast<double>(total));
					const std::string label = std::to_string(filesDone.load()) + " / " + std::to_string(filesTotal.load()) + " files, "
						+ Megabytes(bytesDone) + " of " + Megabytes(bytesTotal);
					ImGui::ProgressBar(fraction, ImVec2(-1.0f, 0.0f), label.c_str());
				}
				if (phase == 2 && installerStarted == 0.0) installerStarted = ImGui::GetTime();
			}
			else {
				installerStarted = 0.0;
				std::lock_guard<std::mutex> lock(mutex);
				if (!status.message.empty()) {
					ImGui::Spacing();
					if (status.succeeded) ImGui::TextWrapped("%s", status.message.c_str());
					else {
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.35f, 1.0f));
						ImGui::TextWrapped("%s", status.message.c_str());
						ImGui::PopStyleColor();
					}
					if (status.succeeded && !status.otherScenes.empty()) {
						std::string names;
						for (const std::string& scene : status.otherScenes) names += (names.empty() ? "" : ", ") + fs::path(scene).stem().string();
						ImGui::TextWrapped("Other scenes in it: %s", names.c_str());
					}
					if (status.succeeded && !status.missing.empty()) {
						ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.75f, 0.35f, 1.0f));
						ImGui::TextWrapped("%zu files the game names are not in the project:", status.missing.size());
						for (size_t i = 0; i < status.missing.size() && i < 8; i++) ImGui::BulletText("%s", status.missing[i].c_str());
						ImGui::PopStyleColor();
					}
#ifdef _WIN32
					if (status.succeeded && !status.folder.empty()) {
						if (ImGui::Button("Open Folder")) {
							ShellExecuteW(nullptr, L"open", fs::path(status.folder).wstring().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
						}
						ImGui::SameLine();
						if (ImGui::Button("Run Game")) {
							const fs::path exe = fs::path(status.folder) / executable;
							ShellExecuteW(nullptr, L"open", exe.wstring().c_str(), nullptr, fs::path(status.folder).wstring().c_str(), SW_SHOWNORMAL);
						}
						if (!status.installer.empty()) {
							ImGui::SameLine();
							if (ImGui::Button("Show Installer")) {
								const std::wstring arguments = L"/select,\"" + fs::path(status.installer).wstring() + L"\"";
								ShellExecuteW(nullptr, L"open", L"explorer.exe", arguments.c_str(), nullptr, SW_SHOWNORMAL);
							}
						}
					}
#endif
				}
			}
			ImGui::PopTextWrapPos();
			ImGui::End();
		}

		bool GamePublisher::Publish(const Context& context, const Options& options, std::string& failure) {
			if (busy) {
				failure = "A game is being published already.";
				return false;
			}
			if (!context.scene) {
				failure = "No scene.";
				return false;
			}
			if (worker.joinable()) {
				worker.join();
			}

			const std::string gameName = options.name.empty() ? std::string("Game") : options.name;
			const std::string fileName = FileName(gameName);
			std::error_code error;
			const fs::path project = fs::current_path();
			const fs::path output = fs::weakly_canonical(fs::absolute(fs::path(options.folder)), error);
			if (options.folder.empty() || output.empty()) {
				failure = "Choose a folder for the game.";
				return false;
			}
			// Not into the project (it would copy itself) nor over something that is not a game published before
			const fs::path relative = fs::relative(output, project, error);
			if (output == project || (!relative.empty() && relative.native()[0] != L'.')) {
				failure = "The game's folder must be outside the project's folder.";
				return false;
			}
			if (fs::exists(output, error) && !fs::is_empty(output, error) && !fs::exists(output / Fox::Platform::GAME_CONFIG_FILE, error)) {
				failure = output.string() + " has other files in it: choose an empty folder or a new one.";
				return false;
			}
			std::string innoSetupPath;
			if (options.installer) {
				innoSetupPath = FindInnoSetup();
				if (innoSetupPath.empty()) {
					failure = "Making an installer needs Inno Setup 6 (winget install JRSoftware.InnoSetup).";
					return false;
				}
			}

			// The splash image: one of the project's goes in with the assets, one from elsewhere into the game's Splash folder
			std::string splashAsset;  // As Game.json names it
			fs::path splashOutside;   // A file from outside the project
			if (!options.splash.empty()) {
				const fs::path file(options.splash);
				int imageWidth = 0, imageHeight = 0, imageChannels = 0;
				if (!fs::is_regular_file(file, error)) {
					failure = "The splash image " + options.splash + " is not there.";
					return false;
				}
				if (!stbi_info(file.string().c_str(), &imageWidth, &imageHeight, &imageChannels)) {
					failure = "The splash image " + options.splash + " is not an image the engine reads (PNG, JPG, BMP or TGA).";
					return false;
				}
				const fs::path absolute = fs::weakly_canonical(fs::absolute(file), error);
				const fs::path inProject = fs::relative(absolute, project, error);
				if (!inProject.empty() && !inProject.is_absolute() && inProject.native()[0] != L'.') {
					splashAsset = inProject.generic_string();
				}
				else {
					splashOutside = absolute;
					splashAsset = "Splash/" + absolute.filename().generic_string();
				}
			}
			// The icon, made now: a file that is not one is found before anything is copied
			std::vector<uint8_t> iconData;
			if (!options.icon.empty()) {
#ifdef _WIN32
				if (!MakeIcon(fs::path(options.icon), iconData, failure)) return false;
#else
				failure = "Games get an icon of their own on Windows only.";
				return false;
#endif
			}

			// The start scene: one of the project's, as saved, or the open one as it is now, saved where the game finds it
			// (paths in scene files are from the game's folder: saved into the project, copied with its other files, then
			// taken out of the project again)
			Plan plan;
			std::string startScene = ProjectPath(options.startScene);
			const std::string openScene = ProjectPath(context.scenePath);
			if (!options.startScene.empty() && !SameFile(startScene, openScene)) {
				if (startScene.empty() || Lower(fs::path(startScene).extension().string()) != ".json" || !IsAssetFile(startScene)) {
					failure = "The start scene " + options.startScene + " is not there: choose another one.";
					return false;
				}
				plan.summary.startScene = startScene;
			}
			else {
				plan.summary.startScene = openScene;
				startScene = "Scenes/Start/" + fileName + ".json";
				Fox::Scene::RayTracing::MainRayTracingScene::CameraPose pose;
				pose.position = context.cameraPosition;
				pose.target = context.cameraTarget;
				std::string saveError;
				if (!context.scene->SaveToFile(startScene, pose, saveError)) {
					failure = "Cannot save the scene: " + saveError;
					return false;
				}
				for (const auto& entry : fs::directory_iterator("Scenes/Start", error)) {
					if (entry.path().stem().string().rfind(fileName, 0) == 0) plan.temporary.push_back(entry.path());
				}
			}

			// What goes into the game
			auto add = [&](const fs::path& source, const fs::path& target) {
				std::error_code sizeError;
				const uintmax_t size = fs::file_size(source, sizeError);
				plan.jobs.push_back({ source, target, sizeError ? 0 : size });
			};
			const fs::path exe = ExecutablePath();
			const fs::path exeDirectory = exe.parent_path();
			const std::string exeName = fileName + exe.extension().string();
			add(exe, exeName);
			std::set<std::string> libraries;
			for (const auto& entry : fs::directory_iterator(exeDirectory, error)) {
				if (entry.is_regular_file() && Lower(entry.path().extension().string()) == ".dll") {
					add(entry.path(), entry.path().filename());
					libraries.insert(Lower(entry.path().filename().string()));
				}
			}
#ifdef _WIN32
			// What the executable needs beyond Windows and the GPU's driver, from wherever this editor loaded it (SDL2 from
			// the Vulkan SDK, the C++ runtime from Windows' folder): computers without them run the game too
			for (const wchar_t* library : { L"SDL2.dll", L"msvcp140.dll", L"vcruntime140.dll", L"vcruntime140_1.dll" }) {
				const fs::path loaded = LoadedLibrary(library);
				if (!loaded.empty() && !libraries.count(Lower(loaded.filename().string()))) {
					add(loaded, loaded.filename());
				}
			}
#endif
			error.clear();
			// The C# host (beside the executable)
			for (auto it = fs::recursive_directory_iterator(exeDirectory / "Scripting", error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
				const std::string extension = Lower(it->path().extension().string());
				if (it->is_regular_file() && extension != ".pdb" && extension != ".xml") {
					add(it->path(), fs::path("Scripting") / fs::relative(it->path(), exeDirectory / "Scripting"));
				}
			}
			error.clear();

			// Scripts (compiled together when the game starts: all of them), compiled shaders and settings
			std::vector<std::string> scripts;
			for (auto it = fs::recursive_directory_iterator("Scripts", error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
				const fs::path path = it->path().lexically_normal();
				if (it->is_regular_file() && Lower(path.extension().string()) == ".cs" && !InBuildFolder(path)) {
					add(path, path);
					scripts.push_back(path.generic_string());
				}
			}
			error.clear();
			// The engine's compiled shaders
			const fs::path shaders = Fox::Core::Project::EnginePath("Shaders");
			for (auto it = fs::recursive_directory_iterator(shaders, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
				if (it->is_regular_file() && Lower(it->path().extension().string()) == ".spv") add(it->path(), fs::path("Shaders") / fs::relative(it->path(), shaders));
			}
			error.clear();
			// The project's settings, and the engine's where it has none
			for (const std::string& setting : Fox::Core::Project::ListFiles("Settings", false)) {
				const std::string file = fs::path(setting).filename().string();
				// Render.json is the game's own (written below); Mcp.json is the editor's AI agent server
				if (Lower(fs::path(setting).extension().string()) == ".json" && file != "Render.json" && file != "Mcp.json") {
					add(fs::path(Fox::Core::Project::Resolve(setting)), fs::path(setting));
				}
			}

			// The assets: those it uses, or all of them
			// (What the level names is followed either way: it may be the engine's built-in assets, which "all of them"
			// does not mean)
			std::set<std::string> assets;
			{
				AssetCollector collector;
				collector.Add(startScene);
				if (startScene != openScene && SameFile(plan.summary.startScene, openScene)) {
					collector.Skip(openScene); // The start scene is it, as it is now
				}
				if (options.allScenes) {
					for (const std::string& scene : ProjectScenes()) collector.Add(scene);
				}
				for (const std::string& script : scripts) collector.Scan(script);
				collector.Run();
				// The engine's own: the environment map, the splash image, the font text falls back to
				collector.AddIfThere("Textures/environment_map.hdr");
				if (splashAsset.empty()) collector.AddIfThere("Textures/Fox Engine Logo.png");
				else if (splashOutside.empty()) collector.AddIfThere(splashAsset);
				const std::string font = Fox::Text::DefaultFont();
				if (!font.empty()) collector.AddIfThere(font);
				assets = collector.files;
				for (const std::string& file : assets) {
					if (file.rfind("Scenes/", 0) == 0 && Lower(fs::path(file).extension().string()) == ".json" && file != startScene) {
						plan.summary.otherScenes.push_back(file);
					}
				}
				plan.summary.missing.assign(collector.missing.begin(), collector.missing.end());
			}
			if (!options.onlyUsedAssets) {
				assets.insert(startScene);
				for (const auto& file : plan.temporary) assets.insert(file.lexically_normal().generic_string());
			}
			// Every file of the asset folders: those left out are counted (or, with all of them, taken)
			for (const std::string& assetFolder : AssetFolderNames()) {
				for (auto it = fs::recursive_directory_iterator(assetFolder, error); !error && it != fs::recursive_directory_iterator(); it.increment(error)) {
					if (!it->is_regular_file() || SourceOnly(it->path())) continue;
					const std::string path = it->path().lexically_normal().generic_string();
					if (path.rfind("Scenes/Start/", 0) == 0) continue; // Other games' start scenes, being published
					if (!options.onlyUsedAssets) {
						assets.insert(path);
					}
					else if (!assets.count(path)) {
						std::error_code sizeError;
						const uintmax_t size = fs::file_size(it->path(), sizeError);
						plan.summary.leftOutFiles++;
						plan.summary.leftOutBytes += sizeError ? 0 : size;
					}
				}
				error.clear();
			}
			for (const std::string& asset : assets) {
				const size_t before = plan.jobs.size();
				add(fs::path(Fox::Core::Project::Resolve(asset)), fs::path(asset)); // The project's, else the engine's
				plan.summary.assetFiles++;
				plan.summary.assetBytes += plan.jobs[before].bytes;
			}

			if (!splashOutside.empty()) add(splashOutside, splashAsset);

			// The game's start-up, and its render settings
			nlohmann::json game;
			game["name"] = gameName;
			game["scene"] = startScene;
			if (!openScene.empty() && SameFile(plan.summary.startScene, openScene)) game["sceneSource"] = openScene; // What its scripts call it
			game["fullscreen"] = options.fullscreen;
			game["version"] = options.version.empty() ? std::string("1.0.0") : options.version;
			if (!splashAsset.empty()) game["splash"] = splashAsset;
			nlohmann::json render;
			const int presetIndex = options.preset < 0 ? context.preset : options.preset;
			render["preset"] = context.presets.empty() ? std::string("Auto") : context.presets[std::clamp(presetIndex, 0, static_cast<int>(context.presets.size()) - 1)];
			render["pipeline"] = context.pipeline;
			if (!context.textureQuality.empty()) render["textureQuality"] = context.textureQuality;
			plan.output = output;
			plan.gameConfig = game.dump(2);
			plan.renderSettings = render.dump(2);
			plan.executable = exeName;
			plan.icon = std::move(iconData);

			// Its installer, beside its folder
			if (options.installer) {
				std::string versionText = options.version.empty() ? std::string("1.0.0") : options.version;
				std::string versionName; // Its dots kept: "My Game Setup 1.2.0"
				for (char c : versionText) {
					if (std::isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-') versionName += c;
				}
				const std::string outputName = fileName + " Setup" + (versionName.empty() ? std::string() : " " + versionName);
				plan.innoSetup = innoSetupPath;
				plan.installerFile = output.parent_path() / (outputName + ".exe");
				// The setup program's own icon: the game's (written out for Inno Setup), else the engine's
				fs::path setupIcon = Fox::Core::Project::EnginePath("FoxEngine.ico");
				if (!plan.icon.empty()) {
					plan.iconFile = fs::temp_directory_path(error) / ("FoxPublish-" + fileName + ".ico");
					std::ofstream(plan.iconFile, std::ios::binary).write(reinterpret_cast<const char*>(plan.icon.data()), static_cast<std::streamsize>(plan.icon.size()));
					setupIcon = plan.iconFile;
				}
				plan.installerScript = InstallerScript(gameName, fileName, exeName, versionText, options.publisher, output,
					output.parent_path(), outputName, setupIcon, !scripts.empty());
			}

			{
				std::lock_guard<std::mutex> lock(mutex);
				status = Status{};
				executable = exeName;
			}
			uint64_t total = 0;
			for (const Job& job : plan.jobs) total += job.bytes;
			bytesTotal = total;
			bytesDone = 0;
			filesTotal = static_cast<uint32_t>(plan.jobs.size());
			filesDone = 0;
			phase = 1;
			busy = true;
			worker = std::thread(&GamePublisher::Run, this, std::move(plan));
			return true;
		}

		void GamePublisher::Run(Plan plan) {
			std::string failure;
			std::error_code error;
			const fs::path& output = plan.output;
			// A game published there before: replaced as a whole (no files left from it)
			if (fs::exists(output / Fox::Platform::GAME_CONFIG_FILE, error)) {
				fs::remove_all(output, error);
				if (error) failure = "Cannot replace " + output.string() + ": " + error.message() + " (is the game running?)";
			}
			for (const Job& job : plan.jobs) {
				if (!failure.empty()) break;
				const fs::path target = output / job.target;
				fs::create_directories(target.parent_path(), error);
				if (!fs::copy_file(job.source, target, fs::copy_options::overwrite_existing, error) || error) {
					failure = "Cannot copy " + job.source.string() + ": " + error.message();
					break;
				}
				bytesDone += job.bytes;
				filesDone++;
			}
#ifdef _WIN32
			if (failure.empty() && !plan.icon.empty()) {
				SetExecutableIcon(output / plan.executable, plan.icon, failure);
			}
#endif
			if (failure.empty()) {
				std::ofstream(output / Fox::Platform::GAME_CONFIG_FILE) << plan.gameConfig << "\n";
				fs::create_directories(output / "Settings", error);
				std::ofstream(output / "Settings" / "Render.json") << plan.renderSettings << "\n";
			}
			// The start scene saved for it is the game's alone
			for (const fs::path& file : plan.temporary) {
				fs::remove(file, error);
			}
			if (fs::is_empty("Scenes/Start", error)) {
				fs::remove("Scenes/Start", error);
			}

			// The installer: Inno Setup compiles a script for the folder just published
			std::string installerMade;
			if (failure.empty() && !plan.innoSetup.empty()) {
				phase = 2;
#ifdef _WIN32
				const fs::path work = fs::temp_directory_path(error) / ("FoxPublish-" + std::to_string(GetCurrentProcessId()));
				fs::create_directories(work, error);
				const fs::path script = work / "Game.iss";
				const fs::path log = work / "iscc.log";
				std::ofstream(script, std::ios::binary) << plan.installerScript;
				fs::remove(plan.installerFile, error);
				const std::wstring command = L"\"" + fs::path(plan.innoSetup).wstring() + L"\" /Q \"" + script.wstring() + L"\"";
				const int code = RunHidden(command, work, log);
				if (code == 0 && fs::is_regular_file(plan.installerFile, error)) {
					installerMade = plan.installerFile.string();
					fs::remove_all(work, error);
				}
				else {
					std::string tail = ReadText(log);
					if (tail.size() > 700) tail = "..." + tail.substr(tail.size() - 700);
					failure = "The game is in " + output.string() + ", but Inno Setup could not make its installer (" +
						(code < 0 ? std::string("it did not start") : "exit code " + std::to_string(code)) + "; its script is " +
						script.string() + "):\n" + tail;
				}
#else
				failure = "Installers are made on Windows only.";
#endif
			}

			if (!plan.iconFile.empty()) fs::remove(plan.iconFile, error);

			{
				std::lock_guard<std::mutex> lock(mutex);
				status = plan.summary;
				status.succeeded = failure.empty();
				status.folder = output.string();
				status.installer = installerMade;
				if (status.succeeded) {
					status.message = "Published to " + output.string() + ": " + std::to_string(plan.jobs.size() + 2) + " files, " +
						Megabytes(bytesTotal) + ". Assets: " + std::to_string(status.assetFiles) + " files, " + Megabytes(status.assetBytes);
					if (status.leftOutFiles > 0) {
						status.message += " (" + std::to_string(status.leftOutFiles) + " files, " + Megabytes(status.leftOutBytes) +
							", of the project left out: the game does not use them)";
					}
					status.message += ".";
					if (!installerMade.empty()) {
						std::error_code sizeError;
						status.message += " Installer: " + installerMade + " (" + Megabytes(fs::file_size(installerMade, sizeError)) + ").";
					}
					status.message += " Run " + executable + " there (it needs the .NET runtime for its scripts, as the editor does).";
				}
				else {
					status.message = failure;
				}
			}
			std::cout << "Publish: " << (failure.empty() ? "published to " + output.string() + (installerMade.empty() ? std::string() : ", installer " + installerMade)
				: failure) << "\n";
			phase = 0;
			busy = false;
		}
	}
}
