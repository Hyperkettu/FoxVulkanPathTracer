#include "FoxRenderer.h"

#include "FoxVulkanPathTracer/Scene/Materials/MaterialGraph.h"
#include "FoxVulkanPathTracer/Core/TinyGLTF/json.hpp"

#include <algorithm>
#include <functional>
#include <set>

namespace Fox {

	namespace Scene {

		namespace Materials {

			using json = nlohmann::json;

			namespace {
				constexpr PinType F = PinType::Float;
				constexpr PinType C = PinType::Color;
				constexpr PinType V = PinType::Vector;
				constexpr PinType M = PinType::Material;

				glm::vec4 S(float v) { return glm::vec4(v); }
				glm::vec4 Rgb(float r, float g, float b, float a = 1.0f) { return glm::vec4(r, g, b, a); }

				const char* METALS = "Gold|Silver|Copper|Aluminium|Iron|Chrome|Brass|Titanium|Custom";
			}

			const std::vector<NodeType>& NodeTypes() {
				static const std::vector<NodeType> types = {
					// --- Inputs ---
					{ "constant", "Constant", "Inputs", "A number",
						{}, { { "Value", F } }, { { "Value", SettingKind::Float, S(0.0f) } } },
					{ "color", "Color", "Inputs", "A colour (and an alpha)",
						{}, { { "RGB", C }, { "Alpha", F } }, { { "Color", SettingKind::Color, Rgb(1, 1, 1) } } },
					{ "scalar_parameter", "Scalar Parameter", "Inputs",
						"A named number that objects (Inspector > Material) and scripts (Material.SetScalar) can change",
						{}, { { "Value", F } },
						{ { "Name", SettingKind::Name, S(0), "Amount" }, { "Default", SettingKind::Float, S(0.5f) },
						  { "Min", SettingKind::Float, S(0.0f) }, { "Max", SettingKind::Float, S(1.0f) } } },
					{ "color_parameter", "Color Parameter", "Inputs",
						"A named colour that objects (Inspector > Material) and scripts (Material.SetColor) can change",
						{}, { { "RGB", C }, { "Alpha", F } },
						{ { "Name", SettingKind::Name, S(0), "Tint" }, { "Default", SettingKind::Color, Rgb(1, 1, 1) } } },
					{ "texcoord", "Texture Coordinate", "Inputs", "The surface's texture coordinates, tiled and offset",
						{}, { { "UV", V } },
						{ { "Tiling", SettingKind::Vector2, glm::vec4(1, 1, 0, 0) }, { "Offset", SettingKind::Vector2, glm::vec4(0) } } },

					// --- Textures ---
					{ "texture", "Texture Sample", "Textures",
						"An image file: Color (sRGB) for colours, Linear for data (roughness, masks...), Normal map for normals",
						{ { "UV", V, glm::vec4(0), "Texture coordinates (unlinked: the surface's, tiled)" } },
						{ { "RGB", C }, { "R", F }, { "G", F }, { "B", F }, { "A", F } },
						{ { "File", SettingKind::File, S(0), "" }, { "Mode", SettingKind::Choice, S(0), "Color|Linear|Normal map" },
						  { "Tiling", SettingKind::Vector2, glm::vec4(1, 1, 0, 0) },
						  { "Flip green", SettingKind::Bool, S(0), "", "Normal maps made for DirectX (green down)" } } },
					{ "noise", "Noise", "Textures", "Smooth fractal noise in 0..1 (seamless when Scale is a whole number)",
						{ { "UV", V } }, { { "Value", F } },
						{ { "Scale", SettingKind::Float, S(8.0f), "", "Cells across the texture" }, { "Octaves", SettingKind::Float, S(4.0f) },
						  { "Seed", SettingKind::Float, S(0.0f) } } },
					{ "checker", "Checker", "Textures", "Squares of 0 and 1",
						{ { "UV", V } }, { { "Value", F } }, { { "Scale", SettingKind::Float, S(8.0f) } } },

					// --- Math (any width: floats, colours and vectors) ---
					{ "add", "Add", "Math", "A + B", { { "A", V, S(0) }, { "B", V, S(0) } }, { { "Result", V } }, {} },
					{ "subtract", "Subtract", "Math", "A - B", { { "A", V, S(0) }, { "B", V, S(0) } }, { { "Result", V } }, {} },
					{ "multiply", "Multiply", "Math", "A x B", { { "A", V, S(1) }, { "B", V, S(1) } }, { { "Result", V } }, {} },
					{ "divide", "Divide", "Math", "A / B", { { "A", V, S(1) }, { "B", V, S(1) } }, { { "Result", V } }, {} },
					{ "lerp", "Lerp", "Math", "From A (alpha 0) to B (alpha 1)",
						{ { "A", V, S(0) }, { "B", V, S(1) }, { "Alpha", F, S(0.5f), "", 0, 1 } }, { { "Result", V } }, {} },
					{ "one_minus", "One Minus", "Math", "1 - x", { { "Input", V, S(0) } }, { { "Result", V } }, {} },
					{ "power", "Power", "Math", "Base to the power of Exponent",
						{ { "Base", V, S(0.5f) }, { "Exponent", F, S(2.0f) } }, { { "Result", V } }, {} },
					{ "clamp", "Clamp", "Math", "Kept between Min and Max",
						{ { "Value", V, S(0) }, { "Min", F, S(0) }, { "Max", F, S(1) } }, { { "Result", V } }, {} },
					{ "remap", "Remap", "Math", "From the range In Min..In Max to Out Min..Out Max",
						{ { "Value", V, S(0) }, { "In Min", F, S(0) }, { "In Max", F, S(1) }, { "Out Min", F, S(0) }, { "Out Max", F, S(1) } },
						{ { "Result", V } }, {} },
					{ "min", "Min", "Math", "The smaller", { { "A", V, S(0) }, { "B", V, S(0) } }, { { "Result", V } }, {} },
					{ "max", "Max", "Math", "The larger", { { "A", V, S(0) }, { "B", V, S(0) } }, { { "Result", V } }, {} },
					{ "abs", "Abs", "Math", "|x|", { { "Input", V, S(0) } }, { { "Result", V } }, {} },

					// --- Utility ---
					{ "desaturate", "Desaturate", "Utility", "Towards grey by Fraction",
						{ { "Color", C, Rgb(1, 1, 1) }, { "Fraction", F, S(1.0f), "", 0, 1 } }, { { "RGB", C } }, {} },
					{ "make_color", "Make Color", "Utility", "A colour from channels",
						{ { "R", F, S(0) }, { "G", F, S(0) }, { "B", F, S(0) }, { "A", F, S(1) } }, { { "RGB", C }, { "RGBA", V } }, {} },
					{ "break_color", "Break Color", "Utility", "A colour's channels",
						{ { "Input", V, S(0) } }, { { "R", F }, { "G", F }, { "B", F }, { "A", F } }, {} },
					{ "normal_from_height", "Normal From Height", "Utility",
						"A normal (for a Normal input) from a height: bumps where it rises",
						{ { "Height", F, S(0) }, { "Strength", F, S(1.0f) } }, { { "Normal", C } }, {} },
					{ "blend_normals", "Blend Normals", "Utility", "Detail normal B over base normal A",
						{ { "A", C, Rgb(0, 0, 1) }, { "B", C, Rgb(0, 0, 1) } }, { { "Normal", C } }, {} },

					// --- Surfaces: the path tracer's materials ---
					{ "pbr", "Path Traced PBR", "Surfaces",
						"The path tracer's physically based surface: metal, dielectric, glass or glowing, layered as glTF does",
						{ { "Base Color", C, Rgb(0.8f, 0.8f, 0.8f) },
						  { "Opacity", F, S(1.0f), "Holes where below Opacity Clip (with Opacity Mask on)", 0, 1 },
						  { "Metallic", F, S(0.0f), "", 0, 1 },
						  { "Roughness", F, S(0.5f), "", 0, 1 },
						  { "Specular", F, S(1.0f), "Strength of a dielectric's reflection", 0, 1 },
						  { "Normal", C, Rgb(0, 0, 1), "Tangent space normal (a Normal map texture)" },
						  { "Normal Strength", F, S(1.0f), "", 0, 4 },
						  { "Emissive Color", C, Rgb(0, 0, 0), "Light it gives off (it lights its surroundings)" },
						  { "Emissive Strength", F, S(1.0f), "", 0, 0 },
						  { "Transmission", F, S(0.0f), "1: light passes through (glass)", 0, 1 },
						  { "IOR", F, S(1.5f), "Index of refraction: glass 1.5, water 1.33, diamond 2.42", 1, 3 },
						  { "Absorption Color", C, Rgb(1, 1, 1), "Glass: the colour light keeps after Absorption Distance" },
						  { "Absorption Distance", F, S(0.0f), "Metres (0: clear)", 0, 0 },
						  { "Ambient Occlusion", F, S(1.0f), "", 0, 1 } },
						{ { "Material", M } },
						{ { "Thin Walled", SettingKind::Bool, S(0), "", "Glass as a thin pane (light goes straight through) rather than a solid that refracts" },
						  { "Opacity Mask", SettingKind::Bool, S(0), "", "Holes where Opacity is below the clip (leaves, fences)" },
						  { "Opacity Clip", SettingKind::Float, S(0.5f), "", "", 0.01f, 1.0f } } },
					{ "glass", "Glass", "Surfaces", "Solid glass: refracts and is coloured inside by Tint over Tint Distance",
						{ { "Tint", C, Rgb(1, 1, 1) }, { "Roughness", F, S(0.0f), "", 0, 1 }, { "IOR", F, S(1.5f), "", 1, 3 },
						  { "Tint Distance", F, S(1.0f), "Metres of glass that tint light by Tint", 0, 0 }, { "Normal", C, Rgb(0, 0, 1) } },
						{ { "Material", M } },
						{ { "Thin Walled", SettingKind::Bool, S(0), "", "A thin pane (windows) instead of a solid" } } },
					{ "tinted_glass", "Tinted Glass", "Surfaces", "Coloured glass: the tint deepens with the thickness",
						{ { "Tint", C, Rgb(0.35f, 0.75f, 0.5f), "The colour light keeps after Tint Distance inside" }, { "Roughness", F, S(0.0f), "", 0, 1 },
						  { "IOR", F, S(1.52f), "", 1, 3 },
						  { "Tint Distance", F, S(1.0f), "Metres: thick parts are deeper in colour (smaller: darker)", 0, 0 }, { "Normal", C, Rgb(0, 0, 1) } },
						{ { "Material", M } }, { { "Thin Walled", SettingKind::Bool, S(0) } } },
					{ "frosted_glass", "Frosted Glass", "Surfaces", "Rough glass: blurs what is behind it",
						{ { "Tint", C, Rgb(1, 1, 1) }, { "Roughness", F, S(0.3f), "", 0, 1 }, { "IOR", F, S(1.5f), "", 1, 3 },
						  { "Tint Distance", F, S(1.0f), "", 0, 0 }, { "Normal", C, Rgb(0, 0, 1) } },
						{ { "Material", M } }, { { "Thin Walled", SettingKind::Bool, S(0) } } },
					{ "water", "Water", "Surfaces", "Water: refracts (IOR 1.33), and takes on Water Color over Clarity metres",
						{ { "Water Color", C, Rgb(0.45f, 0.78f, 0.82f) }, { "Clarity", F, S(2.0f), "Metres", 0, 0 },
						  { "Roughness", F, S(0.02f), "", 0, 1 }, { "IOR", F, S(1.333f), "", 1, 2 }, { "Normal", C, Rgb(0, 0, 1), "Waves" },
						  { "Normal Strength", F, S(1.0f), "", 0, 4 } },
						{ { "Material", M } }, {} },
					{ "metal", "Metal", "Surfaces", "A measured metal colour (or Custom: the Tint)",
						{ { "Tint", C, Rgb(1, 1, 1) }, { "Roughness", F, S(0.25f), "", 0, 1 }, { "Normal", C, Rgb(0, 0, 1) },
						  { "Normal Strength", F, S(1.0f), "", 0, 4 } },
						{ { "Material", M } }, { { "Metal", SettingKind::Choice, S(0), METALS } } },
					{ "mirror", "Mirror", "Surfaces", "A silvered mirror: reflects a sharp image of its surroundings, the sun and lamps included",
						{ { "Tint", C, Rgb(0.93f, 0.93f, 0.92f), "What the silvering reflects: a good mirror about 0.9, a coloured one tints the image" },
						  { "Roughness", F, S(0.0f), "0: a perfect mirror (below 0.04 it is treated as one); higher: misted, the image blurs", 0, 1 },
						  { "Normal", C, Rgb(0, 0, 1), "Tangent space normal: a warped (funhouse) mirror" },
						  { "Normal Strength", F, S(1.0f), "", 0, 4 } },
						{ { "Material", M } }, {} },
					{ "plastic", "Plastic", "Surfaces", "A coloured dielectric",
						{ { "Color", C, Rgb(0.7f, 0.1f, 0.1f) }, { "Roughness", F, S(0.35f), "", 0, 1 }, { "Specular", F, S(1.0f), "", 0, 1 },
						  { "Normal", C, Rgb(0, 0, 1) } },
						{ { "Material", M } }, {} },
					{ "emissive", "Emissive (Light)", "Surfaces", "Glows, and lights its surroundings",
						{ { "Color", C, Rgb(1.0f, 0.85f, 0.7f) }, { "Strength", F, S(10.0f), "", 0, 0 } },
						{ { "Material", M } }, {} },
					{ "blend", "Blend Materials", "Surfaces", "From A (alpha 0) to B (alpha 1), channel by channel (e.g. moss by a mask)",
						{ { "A", M }, { "B", M }, { "Alpha", F, S(0.5f), "", 0, 1 } }, { { "Material", M } }, {} },

					// --- Output ---
					{ "output", "Material Output", "Output", "What the surface is: link a surface node here",
						{ { "Material", M } }, {},
						{ { "UV scroll", SettingKind::Vector2, glm::vec4(0), "",
							"Slides the textures over the surface: UV per second along u and v (flowing water, lava, conveyor belts)", -2.0f, 2.0f } } },
				};
				return types;
			}

			const NodeType* FindNodeType(const std::string& id) {
				for (const NodeType& type : NodeTypes()) {
					if (id == type.id) return &type;
				}
				return nullptr;
			}

			namespace {
				const PinDef* FindPin(const std::vector<PinDef>& pins, const std::string& name) {
					for (const PinDef& pin : pins) {
						if (name == pin.name) return &pin;
					}
					return nullptr;
				}
				const SettingDef* FindSetting(const NodeType& type, const std::string& name) {
					for (const SettingDef& setting : type.settings) {
						if (name == setting.name) return &setting;
					}
					return nullptr;
				}
				bool Convertible(PinType from, PinType to) {
					return (from == PinType::Material) == (to == PinType::Material);
				}
			}

			glm::vec4 MaterialNode::Number(const std::string& name) const {
				if (auto it = values.find(name); it != values.end()) {
					// A choice given by its text (the editor, MCP): its index
					if (!it->second.text.empty()) {
						const NodeType* t = FindNodeType(type);
						const SettingDef* setting = t ? FindSetting(*t, name) : nullptr;
						if (setting && setting->kind == SettingKind::Choice) {
							const std::string options = setting->text;
							size_t start = 0;
							for (int index = 0;; index++) {
								const size_t end = options.find('|', start);
								if (options.compare(start, end == std::string::npos ? std::string::npos : end - start, it->second.text) == 0) {
									return glm::vec4(static_cast<float>(index));
								}
								if (end == std::string::npos) break;
								start = end + 1;
							}
						}
					}
					return it->second.number;
				}
				if (const NodeType* t = FindNodeType(type)) {
					if (const PinDef* pin = FindPin(t->inputs, name)) return pin->value;
					if (const SettingDef* setting = FindSetting(*t, name)) return setting->value;
				}
				return glm::vec4(0.0f);
			}

			std::string MaterialNode::Text(const std::string& name) const {
				if (auto it = values.find(name); it != values.end()) {
					if (!it->second.text.empty()) return it->second.text;
					if (const NodeType* t = FindNodeType(type); t && FindSetting(*t, name) && FindSetting(*t, name)->kind == SettingKind::Choice) {
						// A choice saved as its index
						std::string options = FindSetting(*t, name)->text;
						int index = static_cast<int>(it->second.number.x + 0.5f);
						size_t start = 0;
						for (int i = 0; i < index && start != std::string::npos; i++) {
							start = options.find('|', start);
							if (start != std::string::npos) start++;
						}
						if (start == std::string::npos) return "";
						const size_t end = options.find('|', start);
						return options.substr(start, end == std::string::npos ? std::string::npos : end - start);
					}
					return it->second.text;
				}
				if (const NodeType* t = FindNodeType(type)) {
					if (const SettingDef* setting = FindSetting(*t, name)) {
						if (setting->kind == SettingKind::Choice) {
							const std::string options = setting->text;
							return options.substr(0, options.find('|'));
						}
						return setting->text;
					}
				}
				return "";
			}

			MaterialNode* MaterialGraph::Find(int id) {
				for (MaterialNode& node : nodes) {
					if (node.id == id) return &node;
				}
				return nullptr;
			}

			const MaterialNode* MaterialGraph::Find(int id) const {
				for (const MaterialNode& node : nodes) {
					if (node.id == id) return &node;
				}
				return nullptr;
			}

			int MaterialGraph::NextId() const {
				int id = 0;
				for (const MaterialNode& node : nodes) id = std::max(id, node.id);
				return id + 1;
			}

			int MaterialGraph::Add(const std::string& type, glm::vec2 position) {
				if (!FindNodeType(type)) return 0;
				MaterialNode node;
				node.id = NextId();
				node.type = type;
				node.position = position;
				nodes.push_back(std::move(node));
				return nodes.back().id;
			}

			void MaterialGraph::Remove(int id) {
				nodes.erase(std::remove_if(nodes.begin(), nodes.end(), [id](const MaterialNode& n) { return n.id == id; }), nodes.end());
				links.erase(std::remove_if(links.begin(), links.end(),
					[id](const MaterialLink& l) { return l.fromNode == id || l.toNode == id; }), links.end());
			}

			const MaterialLink* MaterialGraph::LinkInto(int toNode, const std::string& toPin) const {
				for (const MaterialLink& link : links) {
					if (link.toNode == toNode && link.toPin == toPin) return &link;
				}
				return nullptr;
			}

			void MaterialGraph::Disconnect(int toNode, const std::string& toPin) {
				links.erase(std::remove_if(links.begin(), links.end(),
					[&](const MaterialLink& l) { return l.toNode == toNode && l.toPin == toPin; }), links.end());
			}

			bool MaterialGraph::Feeds(int from, int to) const {
				// Walks upstream from `to`
				std::set<int> seen;
				std::vector<int> stack{ to };
				while (!stack.empty()) {
					const int id = stack.back();
					stack.pop_back();
					if (id == from) return true;
					if (!seen.insert(id).second) continue;
					for (const MaterialLink& link : links) {
						if (link.toNode == id) stack.push_back(link.fromNode);
					}
				}
				return false;
			}

			bool MaterialGraph::Connect(int fromNode, const std::string& fromPin, int toNode, const std::string& toPin, std::string* error) {
				auto fail = [&](const std::string& why) { if (error) *error = why; return false; };
				const MaterialNode* from = Find(fromNode);
				const MaterialNode* to = Find(toNode);
				if (!from || !to) return fail("No such node");
				const PinDef* out = FindPin(FindNodeType(from->type)->outputs, fromPin);
				const PinDef* in = FindPin(FindNodeType(to->type)->inputs, toPin);
				if (!out) return fail("Node " + std::to_string(fromNode) + " (" + from->type + ") has no output \"" + fromPin + "\"");
				if (!in) return fail("Node " + std::to_string(toNode) + " (" + to->type + ") has no input \"" + toPin + "\"");
				if (!Convertible(out->type, in->type)) return fail("A material links only to a material input, a value only to a value input");
				if (fromNode == toNode || Feeds(toNode, fromNode)) return fail("That link would make a loop");
				Disconnect(toNode, toPin);
				links.push_back({ fromNode, fromPin, toNode, toPin });
				return true;
			}

			int MaterialGraph::Output() const {
				for (const MaterialNode& node : nodes) {
					if (node.type == "output") return node.id;
				}
				return 0;
			}

			bool MaterialGraph::GlowHasParameters() const {
				for (const MaterialLink& link : links) {
					const MaterialNode* surface = Find(link.toNode);
					if (!surface || (surface->type != "emissive" && link.toPin.rfind("Emissive", 0) != 0)) {
						continue;
					}
					for (const MaterialNode& node : nodes) {
						if ((node.type == "scalar_parameter" || node.type == "color_parameter")
							&& (node.id == link.fromNode || Feeds(node.id, link.fromNode))) {
							return true;
						}
					}
				}
				return false;
			}

			std::map<std::string, glm::vec4> MaterialGraph::Parameters() const {
				std::map<std::string, glm::vec4> parameters;
				for (const MaterialNode& node : nodes) {
					if (node.type == "scalar_parameter" || node.type == "color_parameter") {
						parameters[node.Text("Name")] = node.Number("Default");
					}
				}
				return parameters;
			}

			std::string MaterialGraph::ToJson() const {
				json nodesJson = json::array();
				for (const MaterialNode& node : nodes) {
					json values = json::object();
					const NodeType* type = FindNodeType(node.type);
					for (const auto& [name, value] : node.values) {
						bool isText = false;
						bool isChoice = false;
						if (type) {
							if (const SettingDef* setting = FindSetting(*type, name)) {
								isText = setting->kind == SettingKind::File || setting->kind == SettingKind::Name;
								isChoice = setting->kind == SettingKind::Choice;
							}
						}
						if (isText) values[name] = value.text;
						else if (isChoice) values[name] = node.Text(name);
						else values[name] = { value.number.x, value.number.y, value.number.z, value.number.w };
					}
					nodesJson.push_back({ { "id", node.id }, { "type", node.type }, { "x", node.position.x }, { "y", node.position.y },
						{ "values", values } });
				}
				json linksJson = json::array();
				for (const MaterialLink& link : links) {
					linksJson.push_back({ { "from", link.fromNode }, { "out", link.fromPin }, { "to", link.toNode }, { "in", link.toPin } });
				}
				return json{ { "version", 1 }, { "nodes", nodesJson }, { "links", linksJson } }.dump(1, '\t');
			}

			bool MaterialGraph::FromJson(const std::string& text, std::string& error) {
				json root = json::parse(text, nullptr, false);
				if (root.is_discarded() || !root.is_object()) {
					error = "Not JSON";
					return false;
				}
				MaterialGraph graph;
				for (const json& n : root.value("nodes", json::array())) {
					MaterialNode node;
					node.id = n.value("id", 0);
					node.type = n.value("type", std::string());
					node.position = glm::vec2(n.value("x", 0.0f), n.value("y", 0.0f));
					const NodeType* type = FindNodeType(node.type);
					if (!type) {
						error = "Unknown node type \"" + node.type + "\"";
						return false;
					}
					if (node.id <= 0 || graph.Find(node.id)) {
						error = "Node ids must be unique and above 0 (" + std::to_string(node.id) + ")";
						return false;
					}
					// Kept in a variable: items() of a temporary would outlive it (the loop then reads freed memory)
					const json values = n.value("values", json::object());
					for (const auto& [name, value] : values.items()) {
						NodeValue v;
						const SettingDef* setting = FindSetting(*type, name);
						if (!setting && !FindPin(type->inputs, name)) {
							error = "Node " + std::to_string(node.id) + " (" + node.type + ") has no input or setting \"" + name + "\"";
							return false;
						}
						if (value.is_string()) {
							v.text = value.get<std::string>();
							if (setting && setting->kind == SettingKind::Choice) {
								// Its index too
								std::string options = setting->text;
								int index = 0, found = -1;
								size_t start = 0;
								while (true) {
									const size_t end = options.find('|', start);
									if (options.substr(start, end == std::string::npos ? std::string::npos : end - start) == v.text) found = index;
									if (end == std::string::npos) break;
									start = end + 1;
									index++;
								}
								if (found < 0) {
									error = "\"" + v.text + "\" is not one of " + options;
									return false;
								}
								v.number = glm::vec4(static_cast<float>(found));
								v.text.clear();
							}
						}
						else if (value.is_number() || value.is_boolean()) {
							const float f = value.is_boolean() ? (value.get<bool>() ? 1.0f : 0.0f) : value.get<float>();
							v.number = glm::vec4(f);
						}
						else if (value.is_array()) {
							for (size_t i = 0; i < std::min<size_t>(value.size(), 4); i++) {
								v.number[static_cast<int>(i)] = value[i].is_number() ? value[i].get<float>() : 0.0f;
							}
							if (value.size() == 3) v.number.w = 1.0f;
						}
						node.values[name] = v;
					}
					graph.nodes.push_back(std::move(node));
				}
				for (const json& l : root.value("links", json::array())) {
					std::string why;
					if (!graph.Connect(l.value("from", 0), l.value("out", std::string()), l.value("to", 0), l.value("in", std::string()), &why)) {
						error = "Link " + l.dump() + ": " + why;
						return false;
					}
				}
				*this = std::move(graph);
				return true;
			}

			const std::vector<std::pair<std::string, std::string>>& MaterialGraph::Templates() {
				static const std::vector<std::pair<std::string, std::string>> templates = {
					{ "pbr", "Path Traced PBR" }, { "textured_pbr", "Textured PBR" }, { "glass", "Glass" },
					{ "tinted_glass", "Tinted Glass" }, { "frosted_glass", "Frosted Glass" }, { "water", "Water" },
					{ "metal", "Metal (brushed steel)" }, { "gold", "Gold" }, { "mirror", "Mirror" }, { "plastic", "Plastic" }, { "emissive", "Emissive (light)" },
					{ "diamond", "Diamond" }, { "ice", "Ice" },
				};
				return templates;
			}

			bool MaterialGraph::FromTemplate(const std::string& name, MaterialGraph& graph) {
				graph = MaterialGraph();
				const int output = graph.Add("output", glm::vec2(420.0f, 0.0f));
				auto surface = [&](const char* type) {
					const int id = graph.Add(type, glm::vec2(80.0f, 0.0f));
					graph.Connect(id, "Material", output, "Material");
					return id;
				};
				auto set = [&](int id, const char* key, glm::vec4 value) { graph.Find(id)->values[key].number = value; };
				if (name == "pbr") {
					surface("pbr");
				}
				else if (name == "textured_pbr") {
					const int pbr = surface("pbr");
					graph.Find(pbr)->position = glm::vec2(140.0f, 0.0f);
					const int albedo = graph.Add("texture", glm::vec2(-260.0f, -120.0f));
					graph.Find(albedo)->values["File"].text = "Textures/bark/albedo.png";
					const int rough = graph.Add("texture", glm::vec2(-260.0f, 110.0f));
					graph.Find(rough)->values["File"].text = "Textures/bark/roughness.png";
					set(rough, "Mode", S(1));
					const int normal = graph.Add("texture", glm::vec2(-260.0f, 340.0f));
					graph.Find(normal)->values["File"].text = "Textures/bark/normal.png";
					set(normal, "Mode", S(2));
					graph.Connect(albedo, "RGB", pbr, "Base Color");
					graph.Connect(rough, "R", pbr, "Roughness");
					graph.Connect(normal, "RGB", pbr, "Normal");
				}
				else if (name == "glass") surface("glass");
				else if (name == "tinted_glass") surface("tinted_glass");
				else if (name == "frosted_glass") surface("frosted_glass");
				else if (name == "water") {
					const int water = surface("water");
					graph.Find(water)->position = glm::vec2(140.0f, 0.0f);
					// Gentle waves: noise made into a normal
					const int noise = graph.Add("noise", glm::vec2(-380.0f, 120.0f));
					set(noise, "Scale", S(6.0f));
					const int bumps = graph.Add("normal_from_height", glm::vec2(-140.0f, 140.0f));
					set(bumps, "Strength", S(0.6f));
					graph.Connect(noise, "Value", bumps, "Height");
					graph.Connect(bumps, "Normal", water, "Normal");
				}
				else if (name == "metal") {
					const int metal = surface("metal");
					set(metal, "Metal", S(4)); // Iron
					set(metal, "Roughness", S(0.35f));
				}
				else if (name == "gold") {
					const int metal = surface("metal");
					set(metal, "Roughness", S(0.15f));
				}
				else if (name == "mirror") surface("mirror");
				else if (name == "plastic") surface("plastic");
				else if (name == "emissive") surface("emissive");
				else if (name == "diamond") {
					const int glass = surface("glass");
					set(glass, "IOR", S(2.42f));
				}
				else if (name == "ice") {
					const int glass = surface("frosted_glass");
					set(glass, "IOR", S(1.31f));
					set(glass, "Roughness", S(0.12f));
					set(glass, "Tint", Rgb(0.75f, 0.9f, 1.0f));
					set(glass, "Tint Distance", S(0.5f));
				}
				else {
					return false;
				}
				return true;
			}
		}
	}
}
