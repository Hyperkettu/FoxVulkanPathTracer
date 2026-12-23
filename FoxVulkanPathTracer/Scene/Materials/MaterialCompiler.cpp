#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Materials/MaterialCompiler.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <mutex>
#include <thread>

namespace Fox {

	namespace Scene {

		namespace Materials {

			namespace {
				// --- Images the graph samples (8 bit RGBA, loaded once) ---
				struct Image {
					int width = 0, height = 0;
					std::vector<uint8_t> pixels;
				};
				std::mutex cacheMutex;
				std::map<std::string, std::shared_ptr<Image>> imageCache;

				std::shared_ptr<Image> LoadImageFile(const std::string& file) {
					std::lock_guard<std::mutex> lock(cacheMutex);
					if (auto it = imageCache.find(file); it != imageCache.end()) return it->second;
					std::shared_ptr<Image> image;
					int w = 0, h = 0, channels = 0;
					if (stbi_uc* data = file.empty() ? nullptr : stbi_load(Fox::Core::Project::Resolve(file).c_str(), &w, &h, &channels, 4)) {
						image = std::make_shared<Image>();
						image->width = w;
						image->height = h;
						image->pixels.assign(data, data + static_cast<size_t>(w) * h * 4);
						stbi_image_free(data);
					}
					imageCache[file] = image;
					return image;
				}

				float SrgbToLinear(float c) { return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f); }
				float LinearToSrgb(float c) {
					c = std::clamp(c, 0.0f, 1.0f);
					return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
				}
				uint8_t Byte(float v) { return static_cast<uint8_t>(std::clamp(v * 255.0f + 0.5f, 0.0f, 255.0f)); }

				// Bilinear, repeating
				glm::vec4 Sample(const Image& image, glm::vec2 uv) {
					const float x = uv.x * image.width - 0.5f, y = uv.y * image.height - 0.5f;
					const float fx = std::floor(x), fy = std::floor(y);
					const float tx = x - fx, ty = y - fy;
					auto texel = [&](int ix, int iy) {
						ix = ((ix % image.width) + image.width) % image.width;
						iy = ((iy % image.height) + image.height) % image.height;
						const uint8_t* p = &image.pixels[(static_cast<size_t>(iy) * image.width + ix) * 4];
						return glm::vec4(p[0], p[1], p[2], p[3]) / 255.0f;
					};
					const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
					return glm::mix(glm::mix(texel(ix, iy), texel(ix + 1, iy), tx), glm::mix(texel(ix, iy + 1), texel(ix + 1, iy + 1), tx), ty);
				}

				// Value noise repeating every `period` cells
				float Hash(int x, int y, int seed) {
					uint32_t h = static_cast<uint32_t>(x) * 374761393u + static_cast<uint32_t>(y) * 668265263u + static_cast<uint32_t>(seed) * 2246822519u;
					h = (h ^ (h >> 13)) * 1274126177u;
					return static_cast<float>(h ^ (h >> 16)) / 4294967295.0f;
				}
				float ValueNoise(glm::vec2 p, int period, int seed) {
					const float fx = std::floor(p.x), fy = std::floor(p.y);
					float tx = p.x - fx, ty = p.y - fy;
					tx = tx * tx * (3.0f - 2.0f * tx);
					ty = ty * ty * (3.0f - 2.0f * ty);
					auto cell = [&](int x, int y) {
						x = ((x % period) + period) % period;
						y = ((y % period) + period) % period;
						return Hash(x, y, seed);
					};
					const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
					return glm::mix(glm::mix(cell(ix, iy), cell(ix + 1, iy), tx), glm::mix(cell(ix, iy + 1), cell(ix + 1, iy + 1), tx), ty);
				}

				// Measured base colours (linear) of metals
				const glm::vec3 METAL_COLORS[] = {
					{ 1.000f, 0.766f, 0.336f }, // Gold
					{ 0.972f, 0.960f, 0.915f }, // Silver
					{ 0.955f, 0.638f, 0.538f }, // Copper
					{ 0.913f, 0.922f, 0.924f }, // Aluminium
					{ 0.562f, 0.565f, 0.578f }, // Iron
					{ 0.549f, 0.556f, 0.554f }, // Chrome
					{ 0.910f, 0.778f, 0.423f }, // Brass
					{ 0.542f, 0.497f, 0.449f }, // Titanium
				};

				// --- The graph made fast to evaluate: nodes by index, inputs resolved ---
				enum class Kind {
					Constant, Color, ScalarParameter, ColorParameter, TexCoord, Texture, Noise, Checker,
					Add, Subtract, Multiply, Divide, Lerp, OneMinus, Power, Clamp, Remap, Min, Max, Abs,
					Desaturate, MakeColor, BreakColor, NormalFromHeight, BlendNormals,
					Pbr, Glass, TintedGlass, FrostedGlass, Water, Metal, Mirror, Plastic, Emissive, Blend, Output, Unknown
				};
				Kind KindOf(const std::string& id) {
					static const std::map<std::string, Kind> kinds = {
						{ "constant", Kind::Constant }, { "color", Kind::Color }, { "scalar_parameter", Kind::ScalarParameter },
						{ "color_parameter", Kind::ColorParameter }, { "texcoord", Kind::TexCoord }, { "texture", Kind::Texture },
						{ "noise", Kind::Noise }, { "checker", Kind::Checker }, { "add", Kind::Add }, { "subtract", Kind::Subtract },
						{ "multiply", Kind::Multiply }, { "divide", Kind::Divide }, { "lerp", Kind::Lerp }, { "one_minus", Kind::OneMinus },
						{ "power", Kind::Power }, { "clamp", Kind::Clamp }, { "remap", Kind::Remap }, { "min", Kind::Min }, { "max", Kind::Max },
						{ "abs", Kind::Abs }, { "desaturate", Kind::Desaturate }, { "make_color", Kind::MakeColor },
						{ "break_color", Kind::BreakColor }, { "normal_from_height", Kind::NormalFromHeight },
						{ "blend_normals", Kind::BlendNormals }, { "pbr", Kind::Pbr }, { "glass", Kind::Glass },
						{ "tinted_glass", Kind::TintedGlass }, { "frosted_glass", Kind::FrostedGlass }, { "water", Kind::Water },
						{ "metal", Kind::Metal }, { "mirror", Kind::Mirror }, { "plastic", Kind::Plastic }, { "emissive", Kind::Emissive }, { "blend", Kind::Blend },
						{ "output", Kind::Output },
					};
					auto it = kinds.find(id);
					return it == kinds.end() ? Kind::Unknown : it->second;
				}
				bool IsSurface(Kind k) { return k >= Kind::Pbr && k <= Kind::Blend; }

				// A value and how many of its channels mean something (1: a float, to be spread over all)
				struct Val {
					glm::vec4 v{ 0.0f };
					int width = 1;
				};
				glm::vec4 Wide(const Val& a) { return a.width == 1 ? glm::vec4(a.v.x) : a.v; }
				glm::vec3 AsColor(const Val& a) { return a.width == 1 ? glm::vec3(a.v.x) : glm::vec3(a.v); }
				float AsFloat(const Val& a) { return a.v.x; }

				struct In {
					int source = -1;   // Node index feeding it (-1: unlinked)
					int output = 0;    // Which output of that node
					Val value;         // Unlinked: the value typed in
				};

				struct Node {
					Kind kind = Kind::Unknown;
					std::vector<In> in;
					glm::vec4 a{ 0.0f }, b{ 0.0f };    // Settings: value / colour / tiling, offset ...
					std::shared_ptr<Image> image;
					std::string file;
					int mode = 0;                      // Texture: 0 colour, 1 linear, 2 normal map; Metal: which
					bool flag = false, flag2 = false;  // Texture: flip green; surfaces: thin walled, opacity mask
					float clip = 0.5f;
					int octaves = 4, seed = 0;
				};

				// Every channel of a surface at a point
				struct Surf {
					glm::vec3 base{ 0.8f };
					float opacity = 1.0f, metallic = 0.0f, roughness = 0.5f, specular = 1.0f;
					glm::vec3 normal{ 0.0f, 0.0f, 1.0f }; // Tangent space, strength applied
					glm::vec3 emissive{ 0.0f };
					float transmission = 0.0f, ior = 1.5f;
					glm::vec3 absorption{ 1.0f };
					float absorptionDistance = 0.0f;
					float occlusion = 1.0f;
					bool thin = false, mask = false;
					float clip = 0.5f;
				};

				enum Channel : uint32_t {
					BaseColor = 1, Opacity = 2, Metallic = 4, Roughness = 8, Specular = 16, NormalCh = 32, EmissiveCh = 64,
					Transmission = 128, Ior = 256, Absorption = 512, Occlusion = 1024, AllChannels = 2047
				};

				glm::vec3 StrengthNormal(glm::vec3 n, float strength) {
					n = glm::vec3(n.x * strength, n.y * strength, std::max(n.z, 1e-3f));
					const float l = glm::length(n);
					return l > 0.0f ? n / l : glm::vec3(0, 0, 1);
				}

				class Program {
				public:
					std::vector<Node> nodes;
					std::map<int, int> indexOf; // Graph id -> index
					std::vector<signed char> varies; // Per node: -1 unknown
					float delta = 1.0f / 512.0f;     // Normal From Height's step (surface uv)

					bool Build(const MaterialGraph& graph, const std::map<std::string, glm::vec4>& parameters, std::vector<std::string>& messages) {
						for (const MaterialNode& n : graph.nodes) {
							indexOf[n.id] = static_cast<int>(nodes.size());
							nodes.emplace_back();
						}
						for (const MaterialNode& n : graph.nodes) {
							Node& node = nodes[indexOf[n.id]];
							const NodeType* type = FindNodeType(n.type);
							node.kind = KindOf(n.type);
							if (!type) continue;
							for (const PinDef& pin : type->inputs) {
								In input;
								if (const MaterialLink* link = graph.LinkInto(n.id, pin.name)) {
									input.source = indexOf[link->fromNode];
									const NodeType* from = FindNodeType(graph.Find(link->fromNode)->type);
									for (size_t o = 0; o < from->outputs.size(); o++) {
										if (link->fromPin == from->outputs[o].name) input.output = static_cast<int>(o);
									}
								}
								else {
									input.value.v = n.Number(pin.name);
									const glm::vec4 v = input.value.v;
									input.value.width = pin.type == PinType::Float ? 1 : pin.type == PinType::Color ? 3
										: (v.x == v.y && v.y == v.z && v.z == v.w) ? 1 : 4;
								}
								node.in.push_back(input);
							}
							switch (node.kind) {
							case Kind::Constant: node.a = n.Number("Value"); break;
							case Kind::Color: node.a = n.Number("Color"); break;
							case Kind::ScalarParameter:
							case Kind::ColorParameter: {
								const std::string name = n.Text("Name");
								auto it = parameters.find(name);
								node.a = it != parameters.end() ? it->second : n.Number("Default");
								if (node.kind == Kind::ScalarParameter) {
									const float lo = n.Number("Min").x, hi = n.Number("Max").x;
									if (lo < hi) node.a = glm::vec4(std::clamp(node.a.x, lo, hi));
								}
								break;
							}
							case Kind::TexCoord: node.a = n.Number("Tiling"); node.b = n.Number("Offset"); break;
							case Kind::Output: node.a = n.Number("UV scroll"); break;
							case Kind::Texture:
								node.file = n.Text("File");
								node.image = LoadImageFile(node.file);
								node.mode = static_cast<int>(n.Number("Mode").x + 0.5f);
								node.a = n.Number("Tiling");
								node.flag = n.Flag("Flip green");
								if (!node.image) {
									messages.push_back(node.file.empty() ? "A Texture Sample has no file" : "Cannot read " + node.file);
								}
								break;
							case Kind::Noise:
								node.a = n.Number("Scale");
								node.octaves = std::clamp(static_cast<int>(n.Number("Octaves").x + 0.5f), 1, 8);
								node.seed = static_cast<int>(n.Number("Seed").x);
								break;
							case Kind::Checker: node.a = n.Number("Scale"); break;
							case Kind::Pbr:
								node.flag = n.Flag("Thin Walled");
								node.flag2 = n.Flag("Opacity Mask");
								node.clip = n.Number("Opacity Clip").x;
								break;
							case Kind::Glass: case Kind::TintedGlass: case Kind::FrostedGlass:
								node.flag = n.Flag("Thin Walled");
								break;
							case Kind::Metal: node.mode = static_cast<int>(n.Number("Metal").x + 0.5f); break;
							case Kind::Unknown: messages.push_back("Unknown node type " + n.type); break;
							default: break;
							}
						}
						varies.assign(nodes.size(), -1);
						return true;
					}

					// Whether a node's outputs change over the surface
					bool Varies(int i) {
						if (i < 0) return false;
						if (varies[i] >= 0) return varies[i] != 0;
						varies[i] = 0; // (no loops: the graph refuses them)
						const Node& node = nodes[i];
						bool v = node.kind == Kind::Texture || node.kind == Kind::TexCoord || node.kind == Kind::Noise || node.kind == Kind::Checker;
						for (const In& input : node.in) v = v || Varies(input.source);
						varies[i] = v ? 1 : 0;
						return v;
					}
					bool InVaries(int i, int pin) { return pin < static_cast<int>(nodes[i].in.size()) && Varies(nodes[i].in[pin].source); }

					// Which channels of a surface node vary
					uint32_t SurfaceMask(int i) {
						if (i < 0) return 0;
						const Node& node = nodes[i];
						auto any = [&](std::initializer_list<int> pins) { for (int p : pins) if (InVaries(i, p)) return true; return false; };
						uint32_t m = 0;
						auto set = [&](uint32_t channel, std::initializer_list<int> pins) { if (any(pins)) m |= channel; };
						switch (node.kind) {
						case Kind::Pbr:
							set(BaseColor, { 0 }); set(Opacity, { 1 }); set(Metallic, { 2 }); set(Roughness, { 3 }); set(Specular, { 4 });
							set(NormalCh, { 5, 6 }); set(EmissiveCh, { 7, 8 }); set(Transmission, { 9 }); set(Ior, { 10 });
							set(Absorption, { 11, 12 }); set(Occlusion, { 13 });
							break;
						case Kind::Glass: case Kind::TintedGlass: case Kind::FrostedGlass:
							set(BaseColor, { 0 }); set(Absorption, { 0, 3 }); set(Roughness, { 1 }); set(Ior, { 2 }); set(NormalCh, { 4 });
							break;
						case Kind::Water:
							set(Absorption, { 0, 1 }); set(Roughness, { 2 }); set(Ior, { 3 }); set(NormalCh, { 4, 5 });
							break;
						case Kind::Metal: case Kind::Mirror:
							set(BaseColor, { 0 }); set(Roughness, { 1 }); set(NormalCh, { 2, 3 });
							break;
						case Kind::Plastic:
							set(BaseColor, { 0 }); set(Roughness, { 1 }); set(Specular, { 2 }); set(NormalCh, { 3 });
							break;
						case Kind::Emissive:
							set(BaseColor, { 0 }); set(EmissiveCh, { 0, 1 });
							break;
						case Kind::Blend:
							m = SurfaceMask(node.in[0].source) | SurfaceMask(node.in[1].source) | (InVaries(i, 2) ? AllChannels : 0u);
							break;
						default: break;
						}
						return m;
					}

					Val InVal(const Node& node, int pin, glm::vec2 uv) {
						if (pin >= static_cast<int>(node.in.size())) return Val{};
						const In& input = node.in[pin];
						return input.source >= 0 ? Eval(input.source, input.output, uv) : input.value;
					}
					float InF(const Node& node, int pin, glm::vec2 uv) { return AsFloat(InVal(node, pin, uv)); }
					glm::vec3 InC(const Node& node, int pin, glm::vec2 uv) { return AsColor(InVal(node, pin, uv)); }
					glm::vec2 InUV(const Node& node, int pin, glm::vec2 uv, glm::vec2 tiling) {
						if (pin < static_cast<int>(node.in.size()) && node.in[pin].source >= 0) return glm::vec2(Wide(InVal(node, pin, uv)));
						return uv * tiling;
					}

					Val Eval(int i, int out, glm::vec2 uv) {
						const Node& node = nodes[i];
						auto math2 = [&](auto op) {
							const Val a = InVal(node, 0, uv), b = InVal(node, 1, uv);
							return Val{ op(Wide(a), Wide(b)), std::max(a.width, b.width) };
						};
						switch (node.kind) {
						case Kind::Constant: return Val{ glm::vec4(node.a.x), 1 };
						case Kind::Color:
						case Kind::ColorParameter:
							return out == 0 ? Val{ node.a, 3 } : Val{ glm::vec4(node.a.w), 1 };
						case Kind::ScalarParameter: return Val{ glm::vec4(node.a.x), 1 };
						case Kind::TexCoord: return Val{ glm::vec4(uv * glm::vec2(node.a) + glm::vec2(node.b), 0.0f, 0.0f), 2 };
						case Kind::Texture: {
							if (!node.image) return out == 0 ? Val{ glm::vec4(0.0f), 3 } : Val{};
							glm::vec4 t = Sample(*node.image, InUV(node, 0, uv, glm::vec2(node.a)));
							if (node.mode == 0) t = glm::vec4(SrgbToLinear(t.x), SrgbToLinear(t.y), SrgbToLinear(t.z), t.w);
							else if (node.mode == 2) {
								glm::vec3 n = glm::vec3(t) * 2.0f - 1.0f;
								if (node.flag) n.y = -n.y;
								const float l = glm::length(n);
								t = glm::vec4(l > 0.0f ? n / l : glm::vec3(0, 0, 1), t.w);
							}
							if (out == 0) return Val{ t, 3 };
							return Val{ glm::vec4(t[std::clamp(out - 1, 0, 3)]), 1 };
						}
						case Kind::Noise: {
							const glm::vec2 p = InUV(node, 0, uv, glm::vec2(1.0f));
							const float scale = std::max(node.a.x, 1.0f);
							float sum = 0.0f, amplitude = 0.5f, total = 0.0f, frequency = scale;
							for (int o = 0; o < node.octaves; o++) {
								const int period = std::max(1, static_cast<int>(std::lround(frequency)));
								sum += ValueNoise(p * static_cast<float>(period), period, node.seed + o * 31) * amplitude;
								total += amplitude;
								amplitude *= 0.5f;
								frequency *= 2.0f;
							}
							return Val{ glm::vec4(sum / total), 1 };
						}
						case Kind::Checker: {
							const glm::vec2 p = InUV(node, 0, uv, glm::vec2(1.0f)) * node.a.x;
							const int c = static_cast<int>(std::floor(p.x)) + static_cast<int>(std::floor(p.y));
							return Val{ glm::vec4((c & 1) ? 1.0f : 0.0f), 1 };
						}
						case Kind::Add: return math2([](glm::vec4 a, glm::vec4 b) { return a + b; });
						case Kind::Subtract: return math2([](glm::vec4 a, glm::vec4 b) { return a - b; });
						case Kind::Multiply: return math2([](glm::vec4 a, glm::vec4 b) { return a * b; });
						case Kind::Divide: return math2([](glm::vec4 a, glm::vec4 b) {
							return glm::vec4(b.x != 0 ? a.x / b.x : 0, b.y != 0 ? a.y / b.y : 0, b.z != 0 ? a.z / b.z : 0, b.w != 0 ? a.w / b.w : 0); });
						case Kind::Min: return math2([](glm::vec4 a, glm::vec4 b) { return glm::min(a, b); });
						case Kind::Max: return math2([](glm::vec4 a, glm::vec4 b) { return glm::max(a, b); });
						case Kind::Lerp: {
							const Val a = InVal(node, 0, uv), b = InVal(node, 1, uv);
							return Val{ glm::mix(Wide(a), Wide(b), InF(node, 2, uv)), std::max(a.width, b.width) };
						}
						case Kind::OneMinus: { const Val a = InVal(node, 0, uv); return Val{ glm::vec4(1.0f) - Wide(a), a.width }; }
						case Kind::Abs: { const Val a = InVal(node, 0, uv); return Val{ glm::abs(Wide(a)), a.width }; }
						case Kind::Power: {
							const Val a = InVal(node, 0, uv);
							return Val{ glm::pow(glm::max(Wide(a), glm::vec4(0.0f)), glm::vec4(InF(node, 1, uv))), a.width };
						}
						case Kind::Clamp: {
							const Val a = InVal(node, 0, uv);
							return Val{ glm::clamp(Wide(a), glm::vec4(InF(node, 1, uv)), glm::vec4(InF(node, 2, uv))), a.width };
						}
						case Kind::Remap: {
							const Val a = InVal(node, 0, uv);
							const float inMin = InF(node, 1, uv), inMax = InF(node, 2, uv), outMin = InF(node, 3, uv), outMax = InF(node, 4, uv);
							const float range = inMax - inMin;
							const glm::vec4 t = range != 0.0f ? (Wide(a) - inMin) / range : glm::vec4(0.0f);
							return Val{ outMin + t * (outMax - outMin), a.width };
						}
						case Kind::Desaturate: {
							const glm::vec3 c = InC(node, 0, uv);
							const float grey = glm::dot(c, glm::vec3(0.2126f, 0.7152f, 0.0722f));
							return Val{ glm::vec4(glm::mix(c, glm::vec3(grey), InF(node, 1, uv)), 1.0f), 3 };
						}
						case Kind::MakeColor: {
							const glm::vec4 c(InF(node, 0, uv), InF(node, 1, uv), InF(node, 2, uv), InF(node, 3, uv));
							return Val{ c, out == 0 ? 3 : 4 };
						}
						case Kind::BreakColor: {
							const glm::vec4 c = Wide(InVal(node, 0, uv));
							return Val{ glm::vec4(c[std::clamp(out, 0, 3)]), 1 };
						}
						case Kind::NormalFromHeight: {
							if (node.in[0].source < 0) return Val{ glm::vec4(0, 0, 1, 1), 3 };
							const float d = delta;
							const float hx = InF(node, 0, uv + glm::vec2(d, 0)) - InF(node, 0, uv - glm::vec2(d, 0));
							const float hy = InF(node, 0, uv + glm::vec2(0, d)) - InF(node, 0, uv - glm::vec2(0, d));
							const float k = InF(node, 1, uv) * 0.05f / (2.0f * d);
							return Val{ glm::vec4(glm::normalize(glm::vec3(-hx * k, -hy * k, 1.0f)), 1.0f), 3 };
						}
						case Kind::BlendNormals: {
							const glm::vec3 a = InC(node, 0, uv), b = InC(node, 1, uv);
							const glm::vec3 n(a.x + b.x, a.y + b.y, a.z * b.z);
							const float l = glm::length(n);
							return Val{ glm::vec4(l > 0 ? n / l : glm::vec3(0, 0, 1), 1.0f), 3 };
						}
						default:
							return Val{};
						}
					}

					Surf EvalSurface(int i, glm::vec2 uv) {
						Surf s;
						if (i < 0) return s;
						const Node& node = nodes[i];
						switch (node.kind) {
						case Kind::Pbr:
							s.base = InC(node, 0, uv);
							s.opacity = InF(node, 1, uv);
							s.metallic = InF(node, 2, uv);
							s.roughness = InF(node, 3, uv);
							s.specular = InF(node, 4, uv);
							s.normal = StrengthNormal(InC(node, 5, uv), InF(node, 6, uv));
							s.emissive = InC(node, 7, uv) * InF(node, 8, uv);
							s.transmission = InF(node, 9, uv);
							s.ior = InF(node, 10, uv);
							s.absorption = InC(node, 11, uv);
							s.absorptionDistance = InF(node, 12, uv);
							s.occlusion = InF(node, 13, uv);
							s.thin = node.flag;
							s.mask = node.flag2;
							s.clip = node.clip;
							break;
						case Kind::Glass: case Kind::TintedGlass: case Kind::FrostedGlass: {
							const glm::vec3 tint = InC(node, 0, uv);
							s.thin = node.flag;
							s.base = s.thin ? tint : glm::vec3(1.0f); // A pane is tinted at its surface, a solid inside
							s.roughness = InF(node, 1, uv);
							s.ior = InF(node, 2, uv);
							s.absorption = tint;
							s.absorptionDistance = s.thin ? 0.0f : InF(node, 3, uv);
							s.normal = StrengthNormal(InC(node, 4, uv), 1.0f);
							s.transmission = 1.0f;
							s.metallic = 0.0f;
							break;
						}
						case Kind::Water:
							s.base = glm::vec3(1.0f);
							s.absorption = InC(node, 0, uv);
							s.absorptionDistance = InF(node, 1, uv);
							s.roughness = InF(node, 2, uv);
							s.ior = InF(node, 3, uv);
							s.normal = StrengthNormal(InC(node, 4, uv), InF(node, 5, uv));
							s.transmission = 1.0f;
							break;
						case Kind::Metal: {
							const glm::vec3 tint = InC(node, 0, uv);
							s.base = node.mode >= 0 && node.mode < 8 ? METAL_COLORS[node.mode] * tint : tint;
							s.metallic = 1.0f;
							s.roughness = InF(node, 1, uv);
							s.normal = StrengthNormal(InC(node, 2, uv), InF(node, 3, uv));
							break;
						}
						case Kind::Mirror:
							// The silver behind the glass: a metal reflection of the tint's colour. Smooth enough (below
							// MIRROR_ROUGHNESS in bsdf.slang) it is a perfect mirror, which also shows the sun and lamps
							s.base = InC(node, 0, uv);
							s.metallic = 1.0f;
							s.roughness = InF(node, 1, uv);
							s.normal = StrengthNormal(InC(node, 2, uv), InF(node, 3, uv));
							break;
						case Kind::Plastic:
							s.base = InC(node, 0, uv);
							s.roughness = InF(node, 1, uv);
							s.specular = InF(node, 2, uv);
							s.normal = StrengthNormal(InC(node, 3, uv), 1.0f);
							break;
						case Kind::Emissive: {
							const glm::vec3 color = InC(node, 0, uv);
							s.base = color;
							s.emissive = color * InF(node, 1, uv);
							s.roughness = 0.6f;
							break;
						}
						case Kind::Blend: {
							const Surf a = EvalSurface(node.in[0].source, uv), b = EvalSurface(node.in[1].source, uv);
							const float t = std::clamp(InF(node, 2, uv), 0.0f, 1.0f);
							s.base = glm::mix(a.base, b.base, t);
							s.opacity = glm::mix(a.opacity, b.opacity, t);
							s.metallic = glm::mix(a.metallic, b.metallic, t);
							s.roughness = glm::mix(a.roughness, b.roughness, t);
							s.specular = glm::mix(a.specular, b.specular, t);
							s.normal = glm::normalize(glm::mix(a.normal, b.normal, t) + glm::vec3(0, 0, 1e-4f));
							s.emissive = glm::mix(a.emissive, b.emissive, t);
							s.transmission = glm::mix(a.transmission, b.transmission, t);
							s.ior = glm::mix(a.ior, b.ior, t);
							s.absorption = glm::mix(a.absorption, b.absorption, t);
							s.absorptionDistance = glm::mix(a.absorptionDistance, b.absorptionDistance, t);
							s.occlusion = glm::mix(a.occlusion, b.occlusion, t);
							s.thin = t < 0.5f ? a.thin : b.thin;
							s.mask = a.mask || b.mask;
							s.clip = a.mask ? a.clip : b.clip;
							break;
						}
						default: break;
						}
						return s;
					}

					// Nodes reached from node i (itself included)
					void Reach(int i, std::vector<char>& seen) {
						if (i < 0 || seen[i]) return;
						seen[i] = 1;
						for (const In& input : nodes[i].in) Reach(input.source, seen);
					}
				};

				// The texture node an input is fed straight from (its RGB), or -1
				int DirectTexture(Program& p, int node, int pin, int mode, glm::vec2 tiling) {
					if (node < 0 || pin >= static_cast<int>(p.nodes[node].in.size())) return -1;
					const In& input = p.nodes[node].in[pin];
					if (input.source < 0 || input.output != 0) return -1;
					const Node& t = p.nodes[input.source];
					if (t.kind != Kind::Texture || !t.image || t.mode != mode || t.flag || t.in[0].source >= 0) return -1;
					if (std::abs(t.a.x - tiling.x) > 1e-4f || std::abs(t.a.y - tiling.y) > 1e-4f) return -1;
					return input.source;
				}
			}

			void ClearImageCache() {
				std::lock_guard<std::mutex> lock(cacheMutex);
				imageCache.clear();
			}

			CompiledMaterial Compile(const MaterialGraph& graph, const std::map<std::string, glm::vec4>& parameters, int maxBakedSize) {
				const auto started = std::chrono::steady_clock::now();
				CompiledMaterial result;
				Program p;
				p.Build(graph, parameters, result.messages);

				const int outputId = graph.Output();
				if (!outputId) {
					result.messages.push_back("No Material Output node");
					return result;
				}
				const int output = p.indexOf[outputId];
				const int root = p.nodes[output].in.empty() ? -1 : p.nodes[output].in[0].source;
				if (root < 0 || !IsSurface(p.nodes[root].kind)) {
					result.messages.push_back("Link a surface node (Path Traced PBR, Glass, Water...) to the Material Output");
					return result;
				}

				const uint32_t mask = p.SurfaceMask(root);
				const Surf center = p.EvalSurface(root, glm::vec2(0.5f));

				// --- One tile: the tiling every texture repeats a whole number of times in ---
				std::vector<char> seen(p.nodes.size(), 0);
				p.Reach(root, seen);
				struct Source { glm::vec2 tiling; glm::ivec2 size; };
				std::vector<Source> sources;
				for (size_t i = 0; i < p.nodes.size(); i++) {
					if (!seen[i]) continue;
					const Node& n = p.nodes[i];
					if (n.kind == Kind::Texture && n.in[0].source < 0) {
						sources.push_back({ glm::max(glm::vec2(n.a), glm::vec2(1e-3f)), n.image ? glm::ivec2(n.image->width, n.image->height) : glm::ivec2(256) });
					}
					else if (n.kind == Kind::TexCoord) {
						sources.push_back({ glm::max(glm::vec2(n.a), glm::vec2(1e-3f)), glm::ivec2(512) });
					}
					else if ((n.kind == Kind::Noise || n.kind == Kind::Checker) && n.in[0].source < 0) {
						sources.push_back({ glm::vec2(1.0f), glm::ivec2(512) });
					}
				}
				glm::vec2 tile(1.0f);
				for (int axis = 0; axis < 2; axis++) {
					float smallest = 1e9f;
					for (const Source& s : sources) smallest = std::min(smallest, s.tiling[axis]);
					if (sources.empty() || smallest <= 0.0f) continue;
					bool whole = true;
					for (const Source& s : sources) {
						const float ratio = s.tiling[axis] / smallest;
						whole = whole && std::abs(ratio - std::round(ratio)) < 1e-3f;
					}
					tile[axis] = whole ? smallest : 1.0f;
				}
				glm::ivec2 size(256);
				for (const Source& s : sources) {
					size = glm::max(size, glm::ivec2(glm::vec2(s.size) * (s.tiling / tile) + 0.5f));
				}
				const int fullSize = glm::clamp(std::max(size.x, size.y), 64, 2048);
				size = glm::clamp(size, glm::ivec2(64), glm::ivec2(glm::clamp(maxBakedSize, 64, 2048)));
				p.delta = 1.0f / (static_cast<float>(std::max(size.x, size.y)) * std::max(tile.x, tile.y));

				// --- Channels fed straight by a file ---
				const Kind rootKind = p.nodes[root].kind;
				int directBase = -1, directNormal = -1, directEmissive = -1;
				if (rootKind == Kind::Pbr) {
					directBase = DirectTexture(p, root, 0, 0, tile);
					if (directBase >= 0 && (mask & Opacity)) {
						// Only when the opacity is the same texture's alpha
						const In& opacity = p.nodes[root].in[1];
						if (!(opacity.source == directBase && opacity.output == 4)) directBase = -1;
					}
					if (!p.InVaries(root, 8)) directEmissive = DirectTexture(p, root, 7, 0, tile);
				}
				int normalPin = -1, strengthPin = -1;
				switch (rootKind) {
				case Kind::Pbr: normalPin = 5; strengthPin = 6; break;
				case Kind::Glass: case Kind::TintedGlass: case Kind::FrostedGlass: normalPin = 4; break;
				case Kind::Water: normalPin = 4; strengthPin = 5; break;
				case Kind::Metal: case Kind::Mirror: normalPin = 2; strengthPin = 3; break;
				case Kind::Plastic: normalPin = 3; break;
				default: break;
				}
				float normalStrength = 1.0f;
				if (normalPin >= 0 && (strengthPin < 0 || !p.InVaries(root, strengthPin))) {
					directNormal = DirectTexture(p, root, normalPin, 2, tile);
					if (strengthPin >= 0) normalStrength = p.InF(p.nodes[root], strengthPin, glm::vec2(0.5f));
				}

				const bool bakeBase = (mask & (BaseColor | Opacity)) && directBase < 0;
				const bool bakePacked = (mask & (Metallic | Roughness | Occlusion)) != 0;
				const bool bakeNormal = (mask & NormalCh) && directNormal < 0;
				const bool bakeEmissive = (mask & EmissiveCh) && directEmissive < 0;

				// --- Bake ---
				std::shared_ptr<BakedImage> base, packed, normal, emissive;
				auto make = [&](bool needed) {
					if (!needed) return std::shared_ptr<BakedImage>();
					auto image = std::make_shared<BakedImage>();
					image->width = size.x;
					image->height = size.y;
					image->fullSize = fullSize;
					image->rgba.assign(static_cast<size_t>(size.x) * size.y * 4, 255);
					return image;
				};
				base = make(bakeBase);
				packed = make(bakePacked);
				normal = make(bakeNormal);
				emissive = make(bakeEmissive);
				std::vector<glm::vec3> glow(bakeEmissive ? static_cast<size_t>(size.x) * size.y : 0);
				if (bakeBase || bakePacked || bakeNormal || bakeEmissive) {
					const unsigned threadCount = std::clamp(std::thread::hardware_concurrency(), 1u, 32u);
					std::vector<std::thread> threads;
					for (unsigned t = 0; t < threadCount; t++) {
						threads.emplace_back([&, t]() {
							Program local = p; // Each thread its own (varies is filled in already)
							for (int y = static_cast<int>(t); y < size.y; y += static_cast<int>(threadCount)) {
								for (int x = 0; x < size.x; x++) {
									const glm::vec2 tileUv((x + 0.5f) / size.x, (y + 0.5f) / size.y);
									const Surf s = local.EvalSurface(root, tileUv / tile);
									const size_t at = (static_cast<size_t>(y) * size.x + x);
									if (base) {
										uint8_t* d = &base->rgba[at * 4];
										d[0] = Byte(LinearToSrgb(s.base.x)); d[1] = Byte(LinearToSrgb(s.base.y)); d[2] = Byte(LinearToSrgb(s.base.z));
										d[3] = Byte(std::clamp(s.opacity, 0.0f, 1.0f));
									}
									if (packed) {
										uint8_t* d = &packed->rgba[at * 4];
										d[0] = Byte(s.occlusion); d[1] = Byte(s.roughness); d[2] = Byte(s.metallic); d[3] = 255;
									}
									if (normal) {
										uint8_t* d = &normal->rgba[at * 4];
										d[0] = Byte(s.normal.x * 0.5f + 0.5f); d[1] = Byte(s.normal.y * 0.5f + 0.5f); d[2] = Byte(s.normal.z * 0.5f + 0.5f); d[3] = 255;
									}
									if (emissive) glow[at] = glm::max(s.emissive, glm::vec3(0.0f));
								}
							}
						});
					}
					for (std::thread& thread : threads) thread.join();
				}
				float glowScale = 0.0f;
				if (emissive) {
					for (const glm::vec3& g : glow) glowScale = std::max({ glowScale, g.x, g.y, g.z });
					for (size_t i = 0; i < glow.size(); i++) {
						const glm::vec3 c = glowScale > 0.0f ? glow[i] / glowScale : glm::vec3(0.0f);
						uint8_t* d = &emissive->rgba[i * 4];
						d[0] = Byte(LinearToSrgb(c.x)); d[1] = Byte(LinearToSrgb(c.y)); d[2] = Byte(LinearToSrgb(c.z)); d[3] = 255;
					}
				}

				// --- The material ---
				Fox::Graphics::Vulkan::Material& m = result.material;
				const bool baseFromFile = directBase >= 0;
				m.baseColor[0] = (bakeBase || baseFromFile) ? 1.0f : center.base.x;
				m.baseColor[1] = (bakeBase || baseFromFile) ? 1.0f : center.base.y;
				m.baseColor[2] = (bakeBase || baseFromFile) ? 1.0f : center.base.z;
				m.baseColor[3] = (bakeBase || (baseFromFile && (mask & Opacity))) ? 1.0f : std::clamp(center.opacity, 0.0f, 1.0f);
				m.metallic = bakePacked ? 1.0f : std::clamp(center.metallic, 0.0f, 1.0f);
				m.roughness = bakePacked ? 1.0f : std::clamp(center.roughness, 0.0f, 1.0f);
				m.specularWeight = std::max(center.specular, 0.0f);
				m.transmission = std::clamp(center.transmission, 0.0f, 1.0f);
				m.ior = center.thin ? 0.0f : std::max(center.ior, 1.0f);
				m.SetAttenuation(&center.absorption.x, center.absorptionDistance);
				m.normalScale = directNormal >= 0 ? normalStrength : 1.0f;
				if (directEmissive >= 0) {
					const float strength = p.InF(p.nodes[root], 8, glm::vec2(0.5f));
					m.emissive[0] = m.emissive[1] = m.emissive[2] = std::max(strength, 0.0f);
				}
				else if (bakeEmissive) {
					m.emissive[0] = m.emissive[1] = m.emissive[2] = glowScale;
				}
				else {
					m.emissive[0] = std::max(center.emissive.x, 0.0f);
					m.emissive[1] = std::max(center.emissive.y, 0.0f);
					m.emissive[2] = std::max(center.emissive.z, 0.0f);
				}
				m.occlusionStrength = bakePacked ? 1.0f : 0.0f;
				m.alphaCutoff = center.mask ? std::clamp(center.clip, 0.01f, 1.0f) : 0.0f;
				m.uvScale[0] = tile.x;
				m.uvScale[1] = tile.y;
				// The output's scroll is in the mesh's UV per second; the textures repeat `tile` times in that
				m.uvScroll[0] = p.nodes[output].a.x * tile.x;
				m.uvScroll[1] = p.nodes[output].a.y * tile.y;

				if (baseFromFile) result.baseColor = { p.nodes[directBase].file, nullptr, true };
				else if (base) result.baseColor = { "", base, true };
				if (packed) result.packed = { "", packed, false };
				if (directNormal >= 0) result.normal = { p.nodes[directNormal].file, nullptr, false };
				else if (normal) result.normal = { "", normal, false };
				if (directEmissive >= 0) result.emissive = { p.nodes[directEmissive].file, nullptr, true };
				else if (emissive) result.emissive = { "", emissive, true };

				// --- What was done, and what the path tracer cannot follow ---
				const glm::ivec2 bakedSize = size;
				auto note = [&](bool baked, const char* what) {
					if (baked) result.baked.push_back(std::string(what) + " (" + std::to_string(bakedSize.x) + " x " + std::to_string(bakedSize.y) + ")");
				};
				note(bakeBase, "Base colour and opacity");
				note(bakePacked, "Occlusion, roughness and metallic");
				note(bakeNormal, "Normal");
				note(bakeEmissive, "Emission");
				if (baseFromFile) result.baked.push_back("Base colour: " + p.nodes[directBase].file + " as it is");
				if (directNormal >= 0) result.baked.push_back("Normal: " + p.nodes[directNormal].file + " as it is");
				if (directEmissive >= 0) result.baked.push_back("Emission: " + p.nodes[directEmissive].file + " as it is");
				const std::pair<uint32_t, const char*> single[] = {
					{ Specular, "Specular" }, { Transmission, "Transmission" }, { Ior, "IOR" }, { Absorption, "Absorption" } };
				for (const auto& [channel, name] : single) {
					if (mask & channel) {
						result.messages.push_back(std::string(name) + " varies over the surface; the path tracer takes one value (the middle's)");
					}
				}
				if (!bakePacked && center.occlusion < 0.999f) {
					result.messages.push_back("A constant Ambient Occlusion is ignored (it darkens only through a texture)");
				}
				if (m.transmission > 0.0f && m.transmission <= 0.5f) {
					result.messages.push_back("Transmission up to 0.5 is drawn opaque: glass needs more than 0.5");
				}
				if (m.IsSolidGlass()) {
					result.messages.push_back("Solid glass: the mesh must be closed (watertight) with outward normals");
				}
				if (tile != glm::vec2(1.0f)) {
					char text[96];
					std::snprintf(text, sizeof(text), "Tiled %g x %g by the material (baked over one tile)", tile.x, tile.y);
					result.baked.push_back(text);
				}
				result.ok = true;
				result.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
				return result;
			}
		}
	}
}
