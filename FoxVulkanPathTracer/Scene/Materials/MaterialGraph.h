#pragma once

// Node based materials (Editor/MaterialEditor, Window > Material Editor), like Unreal's: a graph of nodes whose links
// carry values from outputs to inputs, ending in a Material Output fed by a surface node (Path Traced PBR, Glass,
// Water, Metal...). An input left unlinked takes the value typed into the node itself, so every channel (base colour,
// roughness, metallic, normal...) is a constant or anything a graph makes of textures and maths.
//
// The path tracer has one material model (Graphics/Vulkan/Material.h: factors and textures per channel), so a graph
// is compiled into it (MaterialCompiler.h): what does not vary over the surface is folded into constants, and what
// does (textures, noise, maths on them) is evaluated per texel on the CPU and baked into textures.
//
// Saved as JSON (.foxmat, under Materials/): { "version": 1, "nodes": [ { "id", "type", "x", "y", "values": {...} } ],
// "links": [ { "from": id, "out": "pin", "to": id, "in": "pin" } ] }. Values are keyed by an input pin's or a
// setting's name: numbers or arrays of up to four, or text (files, names, choices).

#include <map>
#include <string>
#include <vector>

#include <glm/glm.hpp>

namespace Fox {

	namespace Scene {

		namespace Materials {

			// What a pin carries. Float, Color (rgb) and Vector (rgba / uv) convert into each other as Unreal's do: a
			// float fills every channel, a wider value gives a float its first channel.
			enum class PinType { Float, Color, Vector, Material };

			struct PinDef {
				const char* name;
				PinType type;
				glm::vec4 value{ 0.0f };   // An unlinked input's value (until the node's own is typed in)
				const char* tooltip = "";
				float min = 0.0f, max = 0.0f; // Slider range for an unlinked float input (min == max: a drag field)
			};

			// A setting of the node itself (not a pin)
			enum class SettingKind { Float, Color, Vector2, Bool, File, Name, Choice };
			struct SettingDef {
				const char* name;
				SettingKind kind;
				glm::vec4 value{ 0.0f };
				const char* text = "";     // File / Name: the default; Choice: the options, separated by '|'
				const char* tooltip = "";
				float min = 0.0f, max = 0.0f;
			};

			struct NodeType {
				const char* id;            // Saved in files: never change
				const char* title;
				const char* category;      // Inputs, Textures, Math, Utility, Surfaces, Output
				const char* description;
				std::vector<PinDef> inputs;
				std::vector<PinDef> outputs;
				std::vector<SettingDef> settings;
			};

			// Every kind of node, in menu order
			const std::vector<NodeType>& NodeTypes();
			const NodeType* FindNodeType(const std::string& id);

			// A value typed into a node: an input pin's (used while it is unlinked) or a setting's
			struct NodeValue {
				glm::vec4 number{ 0.0f };
				std::string text;
			};

			struct MaterialNode {
				int id = 0;
				std::string type;
				glm::vec2 position{ 0.0f };            // In the editor's canvas
				std::map<std::string, NodeValue> values; // By pin or setting name; missing: the type's default

				glm::vec4 Number(const std::string& name) const; // Its value, or the type's default
				std::string Text(const std::string& name) const;
				bool Flag(const std::string& name) const { return Number(name).x > 0.5f; }
			};

			struct MaterialLink {
				int fromNode = 0;
				std::string fromPin;
				int toNode = 0;
				std::string toPin;
			};

			class MaterialGraph {
			public:
				std::vector<MaterialNode> nodes;
				std::vector<MaterialLink> links;

				MaterialNode* Find(int id);
				const MaterialNode* Find(int id) const;
				// A new node of a type (with the type's defaults); 0 if there is no such type
				int Add(const std::string& type, glm::vec2 position = glm::vec2(0.0f));
				// The node and its links
				void Remove(int id);
				// Links output fromPin of fromNode to input toPin of toNode, replacing what fed that input. False (and
				// nothing changes) when the pins do not exist, the types cannot convert, or it would make a loop.
				bool Connect(int fromNode, const std::string& fromPin, int toNode, const std::string& toPin, std::string* error = nullptr);
				void Disconnect(int toNode, const std::string& toPin);
				// What feeds an input (nullptr: unlinked)
				const MaterialLink* LinkInto(int toNode, const std::string& toPin) const;
				// Whether `from` is reached from `to`'s inputs (a link from -> to would close a loop)
				bool Feeds(int from, int to) const;
				// The Material Output node (0: none)
				int Output() const;
				int NextId() const;

				// The named parameters (Scalar / Color Parameter nodes): name -> default
				std::map<std::string, glm::vec4> Parameters() const;
				// Whether a parameter feeds a surface's emission: it may start (or stop) glowing while the game plays
				bool GlowHasParameters() const;

				std::string ToJson() const;
				// Replaces this graph; false (graph unchanged) with the reason when the text is not a material
				bool FromJson(const std::string& text, std::string& error);

				// A new graph from a template: "pbr", "textured_pbr", "glass", "tinted_glass", "frosted_glass", "water",
				// "metal", "gold", "mirror", "plastic", "emissive", "diamond", "ice". False for an unknown name.
				static bool FromTemplate(const std::string& name, MaterialGraph& graph);
				static const std::vector<std::pair<std::string, std::string>>& Templates(); // name, title
			};
		}
	}
}
