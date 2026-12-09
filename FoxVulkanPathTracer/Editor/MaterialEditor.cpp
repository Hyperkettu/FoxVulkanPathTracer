#include "FoxRenderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>

namespace Fox {

	namespace Editor {

		using namespace Fox::Scene::Materials;

		namespace {
			constexpr float NODE_WIDTH = 160.0f;
			constexpr float SURFACE_WIDTH = 200.0f;
			constexpr float HEADER = 24.0f;
			constexpr float ROW = 20.0f;
			constexpr float PIN_RADIUS = 5.0f;

			ImU32 PinColor(PinType type) {
				switch (type) {
				case PinType::Float: return IM_COL32(160, 160, 160, 255);
				case PinType::Color: return IM_COL32(230, 200, 60, 255);
				case PinType::Vector: return IM_COL32(150, 110, 230, 255);
				case PinType::Material: return IM_COL32(240, 130, 50, 255);
				}
				return IM_COL32_WHITE;
			}

			ImU32 HeaderColor(const std::string& category) {
				if (category == "Inputs") return IM_COL32(50, 105, 60, 255);
				if (category == "Textures") return IM_COL32(125, 55, 45, 255);
				if (category == "Math") return IM_COL32(50, 80, 125, 255);
				if (category == "Surfaces") return IM_COL32(150, 95, 25, 255);
				if (category == "Output") return IM_COL32(115, 40, 90, 255);
				return IM_COL32(80, 80, 85, 255);
			}

			bool Compatible(PinType a, PinType b) {
				return (a == PinType::Material) == (b == PinType::Material);
			}

			std::string Lower(std::string text) {
				std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return text;
			}

			std::vector<std::string> Options(const char* text) {
				std::vector<std::string> options;
				std::string current;
				for (const char* c = text; *c; c++) {
					if (*c == '|') { options.push_back(current); current.clear(); }
					else current += *c;
				}
				options.push_back(current);
				return options;
			}

			struct Layout {
				float width = NODE_WIDTH;
				float height = HEADER;
				size_t rows = 0;
			};

			Layout LayoutOf(const NodeType& type) {
				Layout layout;
				layout.width = std::string(type.category) == "Surfaces" || std::string(type.category) == "Output" ? SURFACE_WIDTH : NODE_WIDTH;
				layout.rows = std::max(type.inputs.size(), type.outputs.size());
				layout.height = HEADER + ROW * static_cast<float>(std::max<size_t>(layout.rows, 1)) + 6.0f;
				return layout;
			}

			glm::vec2 PinPosition(const MaterialNode& node, const NodeType& type, bool output, size_t index) {
				const Layout layout = LayoutOf(type);
				return node.position + glm::vec2(output ? layout.width : 0.0f, HEADER + ROW * (static_cast<float>(index) + 0.5f) + 3.0f);
			}

			int PinIndex(const std::vector<PinDef>& pins, const std::string& name) {
				for (size_t i = 0; i < pins.size(); i++) {
					if (name == pins[i].name) return static_cast<int>(i);
				}
				return -1;
			}

			// A short text of what a node holds, shown under its title
			std::string Summary(const MaterialNode& node) {
				if (node.type == "texture") {
					const std::string file = node.Text("File");
					return file.empty() ? "(no file)" : std::filesystem::path(file).filename().string();
				}
				if (node.type == "scalar_parameter" || node.type == "color_parameter") {
					return node.Text("Name");
				}
				if (node.type == "metal") {
					return node.Text("Metal");
				}
				return "";
			}
		}

		void MaterialEditor::Load(Scene& scene, const std::string& path) {
			auto& library = scene.GetMaterialLibrary();
			std::string error;
			const Graph* loaded = library.Graph(path, &error);
			if (!loaded) {
				status = error;
				statusIsError = true;
				return;
			}
			file = path;
			graph = *loaded;
			libraryVersion = library.GetVersion();
			pending = false;
			selection.clear();
			linking = false;
			draggingNodes = 0;
			frameNext = true;
			status = "Opened " + path;
			statusIsError = false;
		}

		void MaterialEditor::Changed() {
			pending = true;
		}

		void MaterialEditor::Push(Scene& scene, bool force) {
			if (!file.empty() && moved && !pending) {
				scene.GetMaterialLibrary().SetGraph(file, graph, false);
				libraryVersion = scene.GetMaterialLibrary().GetVersion();
			}
			moved = false;
			if (file.empty() || !pending) {
				return;
			}
			const double now = ImGui::GetTime();
			if (!force && now - lastPush < 0.15) {
				return;
			}
			auto& library = scene.GetMaterialLibrary();
			library.SetGraph(file, graph);
			libraryVersion = library.GetVersion();
			pending = false;
			lastPush = now;
		}

		void MaterialEditor::Frame(const glm::vec2& size) {
			if (graph.nodes.empty()) {
				pan = glm::vec2(20.0f);
				zoom = 1.0f;
				return;
			}
			glm::vec2 low(1e9f), high(-1e9f);
			for (const MaterialNode& node : graph.nodes) {
				const NodeType* type = FindNodeType(node.type);
				const Layout layout = type ? LayoutOf(*type) : Layout{};
				low = glm::min(low, node.position);
				high = glm::max(high, node.position + glm::vec2(layout.width, layout.height + ROW));
			}
			const glm::vec2 extent = high - low + glm::vec2(80.0f);
			zoom = std::clamp(std::min(size.x / extent.x, size.y / extent.y), 0.55f, 1.0f); // Readable: big graphs are centred
			pan = -low + (size / zoom - (high - low)) * 0.5f;
		}

		void MaterialEditor::Draw(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, bool* open, float uiScale) {
			ImGui::SetNextWindowSizeConstraints(ImVec2(600.0f * uiScale, 320.0f * uiScale), ImVec2(FLT_MAX, FLT_MAX));
			const bool unsaved = pending || moved || (!file.empty() && scene.GetMaterialLibrary().IsUnsaved(file));
			const std::string title = "Material Editor" + (file.empty() ? std::string() : " - " + file + (unsaved ? " *" : "")) + "###MaterialEditor";
			if (!ImGui::Begin(title.c_str(), open)) {
				ImGui::End();
				Push(scene, true);
				return;
			}
			auto& library = scene.GetMaterialLibrary();
			if (ImGui::IsWindowAppearing() || !requestedFile.empty()) {
				ImGui::SetWindowFocus(); // Over the Inspector it is placed on
			}
			if (!requestedFile.empty()) {
				Push(scene, true);
				Load(scene, requestedFile);
				requestedFile.clear();
			}

			// Changed elsewhere (MCP, scripts): read again, unless something is being edited here
			if (!file.empty() && !pending && library.GetVersion() != libraryVersion && !ImGui::IsAnyItemActive() && !linking && !draggingNodes) {
				if (const Graph* current = library.Graph(file)) {
					if (current->ToJson() != graph.ToJson()) {
						graph = *current;
						std::erase_if(selection, [&](int id) { return !graph.Find(id); });
					}
				}
				libraryVersion = library.GetVersion();
			}

			const float listWidth = 170.0f * uiScale;
			const float detailsWidth = 270.0f * uiScale;
			ImGui::BeginChild("Files", ImVec2(listWidth, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
			DrawFileList(scene, uiScale);
			ImGui::EndChild();
			ImGui::SameLine();

			const float canvasWidth = std::max(ImGui::GetContentRegionAvail().x - detailsWidth - ImGui::GetStyle().ItemSpacing.x, 100.0f);
			ImGui::BeginChild("CanvasFrame", ImVec2(canvasWidth, 0.0f), ImGuiChildFlags_Borders, ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoMove);
			if (file.empty()) {
				ImGui::TextDisabled("Open a material on the left, or create one from a template.");
			}
			else {
				DrawCanvas(scene, uiScale);
			}
			ImGui::EndChild();
			ImGui::SameLine();

			ImGui::BeginChild("Details", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
			DrawDetails(scene, gizmo, spawn, uiScale);
			ImGui::EndChild();

			Push(scene, false);
			ImGui::End();
		}

		void MaterialEditor::DrawFileList(Scene& scene, float uiScale) {
			auto& library = scene.GetMaterialLibrary();
			const double now = ImGui::GetTime();
			if (now - listedAt > 2.0) {
				files = MaterialLibrary::List();
				listedAt = now;
			}

			ImGui::SeparatorText("New material");
			ImGui::SetNextItemWidth(-1.0f);
			ImGui::InputText("##name", newName, sizeof(newName));
			const auto& templates = MaterialGraph::Templates();
			newTemplate = std::clamp(newTemplate, 0, static_cast<int>(templates.size()) - 1);
			ImGui::SetNextItemWidth(-1.0f);
			if (ImGui::BeginCombo("##template", templates[newTemplate].second.c_str())) {
				for (int i = 0; i < static_cast<int>(templates.size()); i++) {
					if (ImGui::Selectable(templates[i].second.c_str(), i == newTemplate)) newTemplate = i;
				}
				ImGui::EndCombo();
			}
			if (ImGui::Button("Create", ImVec2(-1.0f, 0.0f))) {
				const std::string path = MaterialLibrary::PathOf(newName);
				std::error_code ec;
				MaterialGraph made;
				std::string error;
				if (std::string(newName).empty()) {
					status = "Give the material a name";
					statusIsError = true;
				}
				else if (std::filesystem::exists(path, ec) || Fox::Core::Project::Exists(path) || library.Graph(path)) {
					status = path + " already exists";
					statusIsError = true;
				}
				else if (!MaterialGraph::FromTemplate(templates[newTemplate].first, made)) {
					status = "Unknown template";
					statusIsError = true;
				}
				else {
					Push(scene, true);
					library.SetGraph(path, made);
					if (library.Save(path, error)) {
						Load(scene, path);
						status = "Created " + path;
						listedAt = -100.0;
					}
					else {
						status = error;
						statusIsError = true;
					}
				}
			}

			ImGui::SeparatorText("Materials");
			if (files.empty()) {
				ImGui::TextDisabled("None yet (%s/)", MaterialLibrary::FOLDER);
			}
			for (const std::string& path : files) {
				const std::string label = std::filesystem::path(path).stem().string() + (library.IsUnsaved(path) ? " *" : "");
				if (ImGui::Selectable((label + "##" + path).c_str(), path == file)) {
					if (path != file) {
						Push(scene, true);
						Load(scene, path);
					}
				}
				if (ImGui::IsItemHovered()) {
					ImGui::SetTooltip("%s", path.c_str());
				}
			}
			(void)uiScale;
		}

		void MaterialEditor::DrawCanvas(Scene& scene, float uiScale) {
			ImDrawList* draw = ImGui::GetWindowDrawList();
			ImGuiIO& io = ImGui::GetIO();
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			const ImVec2 size(std::max(ImGui::GetContentRegionAvail().x, 50.0f), std::max(ImGui::GetContentRegionAvail().y, 50.0f));
			if (frameNext) {
				Frame(glm::vec2(size.x, size.y) / uiScale);
				frameNext = false;
			}

			ImGui::InvisibleButton("##canvas", size, ImGuiButtonFlags_MouseButtonLeft | ImGuiButtonFlags_MouseButtonRight | ImGuiButtonFlags_MouseButtonMiddle);
			const bool hovered = ImGui::IsItemHovered();
			const bool focused = ImGui::IsWindowFocused(ImGuiFocusedFlags_ChildWindows);
			const float scale = zoom * uiScale;

			auto toScreen = [&](const glm::vec2& p) { return ImVec2(origin.x + (p.x + pan.x) * scale, origin.y + (p.y + pan.y) * scale); };
			auto toCanvas = [&](const ImVec2& s) { return glm::vec2((s.x - origin.x) / scale - pan.x, (s.y - origin.y) / scale - pan.y); };

			// --- Pan and zoom ---
			if (hovered && io.MouseWheel != 0.0f) {
				const glm::vec2 before = toCanvas(io.MousePos);
				zoom = std::clamp(zoom * std::pow(1.15f, io.MouseWheel), 0.25f, 2.0f);
				const float newScale = zoom * uiScale;
				const glm::vec2 after((io.MousePos.x - origin.x) / newScale - pan.x, (io.MousePos.y - origin.y) / newScale - pan.y);
				pan += after - before;
			}
			const float panScale = zoom * uiScale;
			const bool spaceDown = ImGui::IsKeyDown(ImGuiKey_Space) && !io.WantTextInput;
			if (ImGui::IsItemActive() && (ImGui::IsMouseDragging(ImGuiMouseButton_Middle, 0.0f) || (spaceDown && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)))) {
				pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y) / panScale;
			}

			draw->PushClipRect(origin, ImVec2(origin.x + size.x, origin.y + size.y), true);
			draw->AddRectFilled(origin, ImVec2(origin.x + size.x, origin.y + size.y), IM_COL32(28, 28, 32, 255));
			const float step = 32.0f * scale;
			if (step > 6.0f) {
				for (float x = std::fmod(pan.x * scale, step); x < size.x; x += step) {
					draw->AddLine(ImVec2(origin.x + x, origin.y), ImVec2(origin.x + x, origin.y + size.y), IM_COL32(45, 45, 52, 255));
				}
				for (float y = std::fmod(pan.y * scale, step); y < size.y; y += step) {
					draw->AddLine(ImVec2(origin.x, origin.y + y), ImVec2(origin.x + size.x, origin.y + y), IM_COL32(45, 45, 52, 255));
				}
			}

			// --- What is under the mouse ---
			struct PinHit { int node = 0; std::string pin; bool output = false; PinType type = PinType::Float; };
			PinHit pinHit;
			int nodeHit = 0;
			const float pinPick = std::max(8.0f * scale, 6.0f);
			if (hovered) {
				for (auto it = graph.nodes.rbegin(); it != graph.nodes.rend() && !pinHit.node; ++it) {
					const NodeType* type = FindNodeType(it->type);
					if (!type) continue;
					for (int side = 0; side < 2 && !pinHit.node; side++) {
						const auto& pins = side ? type->outputs : type->inputs;
						for (size_t i = 0; i < pins.size(); i++) {
							const ImVec2 p = toScreen(PinPosition(*it, *type, side == 1, i));
							const float dx = io.MousePos.x - p.x, dy = io.MousePos.y - p.y;
							if (dx * dx + dy * dy <= pinPick * pinPick) {
								pinHit = { it->id, pins[i].name, side == 1, pins[i].type };
								break;
							}
						}
					}
				}
				const glm::vec2 mouse = toCanvas(io.MousePos);
				for (auto it = graph.nodes.rbegin(); it != graph.nodes.rend(); ++it) {
					const NodeType* type = FindNodeType(it->type);
					const Layout layout = type ? LayoutOf(*type) : Layout{};
					const float extra = Summary(*it).empty() ? 0.0f : ROW;
					if (mouse.x >= it->position.x && mouse.x <= it->position.x + layout.width && mouse.y >= it->position.y
						&& mouse.y <= it->position.y + layout.height + extra) {
						nodeHit = it->id;
						break;
					}
				}
			}

			// --- Mouse ---
			if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !spaceDown) {
				if (pinHit.node) {
					if (io.KeyAlt) {
						if (pinHit.output) {
							std::erase_if(graph.links, [&](const MaterialLink& link) { return link.fromNode == pinHit.node && link.fromPin == pinHit.pin; });
						}
						else {
							graph.Disconnect(pinHit.node, pinHit.pin);
						}
						Changed();
					}
					else if (!pinHit.output && graph.LinkInto(pinHit.node, pinHit.pin)) {
						// Pick up the link that feeds the input, to drop it elsewhere
						const MaterialLink link = *graph.LinkInto(pinHit.node, pinHit.pin);
						graph.Disconnect(pinHit.node, pinHit.pin);
						Changed();
						linking = true;
						linkNode = link.fromNode;
						linkPin = link.fromPin;
						linkFromOutput = true;
					}
					else {
						linking = true;
						linkNode = pinHit.node;
						linkPin = pinHit.pin;
						linkFromOutput = pinHit.output;
					}
				}
				else if (nodeHit) {
					if (io.KeyCtrl || io.KeyShift) {
						if (!selection.erase(nodeHit)) selection.insert(nodeHit);
					}
					else if (!selection.count(nodeHit)) {
						selection = { nodeHit };
					}
					draggingNodes = selection.count(nodeHit) ? 1 : 0;
					// To the front
					auto it = std::find_if(graph.nodes.begin(), graph.nodes.end(), [&](const MaterialNode& node) { return node.id == nodeHit; });
					if (it != graph.nodes.end()) std::rotate(it, it + 1, graph.nodes.end());
				}
				else {
					boxSelecting = true;
					boxStart = toCanvas(io.MousePos);
					if (!io.KeyCtrl && !io.KeyShift) selection.clear();
				}
			}
			if (draggingNodes && ImGui::IsMouseDragging(ImGuiMouseButton_Left, 0.0f)) {
				const glm::vec2 delta(io.MouseDelta.x / scale, io.MouseDelta.y / scale);
				if (delta != glm::vec2(0.0f)) {
					for (MaterialNode& node : graph.nodes) {
						if (selection.count(node.id)) node.position += delta;
					}
					draggingNodes = 2;
				}
			}
			if (ImGui::IsMouseReleased(ImGuiMouseButton_Left)) {
				if (linking) {
					if (pinHit.node && pinHit.output != linkFromOutput && pinHit.node != linkNode) {
						std::string error;
						const bool linked = linkFromOutput
							? graph.Connect(linkNode, linkPin, pinHit.node, pinHit.pin, &error)
							: graph.Connect(pinHit.node, pinHit.pin, linkNode, linkPin, &error);
						if (linked) Changed();
						else { status = error; statusIsError = true; }
					}
					else if (!pinHit.node && hovered) {
						// Dropped on nothing: add a node there, linked
						openAddMenu = true;
						addPosition = toCanvas(io.MousePos);
						addFromNode = linkNode;
						addFromPin = linkPin;
						addFromOutput = linkFromOutput;
					}
					linking = false;
				}
				if (draggingNodes == 2) {
					moved = true; // Only where the nodes are: no compiling
				}
				draggingNodes = 0;
				if (boxSelecting) {
					const glm::vec2 end = toCanvas(io.MousePos);
					const glm::vec2 low = glm::min(boxStart, end), high = glm::max(boxStart, end);
					for (const MaterialNode& node : graph.nodes) {
						const NodeType* type = FindNodeType(node.type);
						const Layout layout = type ? LayoutOf(*type) : Layout{};
						if (node.position.x < high.x && node.position.x + layout.width > low.x && node.position.y < high.y && node.position.y + layout.height > low.y) {
							selection.insert(node.id);
						}
					}
					boxSelecting = false;
				}
			}
			if (hovered && ImGui::IsMouseReleased(ImGuiMouseButton_Right) && ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).x * ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).x
				+ ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).y * ImGui::GetMouseDragDelta(ImGuiMouseButton_Right).y < 16.0f) {
				if (nodeHit) {
					if (!selection.count(nodeHit)) selection = { nodeHit };
					ImGui::OpenPopup("NodeMenu");
				}
				else {
					openAddMenu = true;
					addPosition = toCanvas(io.MousePos);
					addFromNode = 0;
				}
			}
			// Right drag pans as well
			if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Right, 4.0f)) {
				pan += glm::vec2(io.MouseDelta.x, io.MouseDelta.y) / panScale;
			}

			// --- Keys ---
			auto removeSelected = [&] {
				for (int id : selection) {
					const MaterialNode* node = graph.Find(id);
					if (node && node->type != "output") graph.Remove(id);
				}
				selection.clear();
				Changed();
			};
			auto duplicateSelected = [&] {
				std::map<int, int> copies;
				std::set<int> added;
				for (int id : selection) {
					const MaterialNode* node = graph.Find(id);
					if (!node || node->type == "output") continue;
					const MaterialNode original = *node;
					const int copy = graph.Add(original.type, original.position + glm::vec2(30.0f, 30.0f));
					if (MaterialNode* made = graph.Find(copy)) made->values = original.values;
					copies[id] = copy;
					added.insert(copy);
				}
				const std::vector<MaterialLink> links = graph.links;
				for (const MaterialLink& link : links) {
					if (copies.count(link.fromNode) && copies.count(link.toNode)) {
						graph.Connect(copies[link.fromNode], link.fromPin, copies[link.toNode], link.toPin);
					}
				}
				if (!added.empty()) {
					selection = added;
					Changed();
				}
			};
			if (focused && !io.WantTextInput) {
				if ((ImGui::IsKeyPressed(ImGuiKey_Delete, false) || ImGui::IsKeyPressed(ImGuiKey_Backspace, false)) && !selection.empty()) {
					removeSelected();
				}
				if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_D, false)) {
					duplicateSelected();
				}
				if (!io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
					Frame(glm::vec2(size.x, size.y) / uiScale);
				}
			}

			// --- Links ---
			ImFont* font = ImGui::GetFont();
			const float fontSize = ImGui::GetFontSize() * zoom;
			auto curve = [&](ImVec2 a, ImVec2 b, ImU32 color, float thickness) {
				const float d = std::max(std::abs(b.x - a.x) * 0.5f, 40.0f * scale);
				draw->AddBezierCubic(a, ImVec2(a.x + d, a.y), ImVec2(b.x - d, b.y), b, color, thickness * std::max(zoom, 0.5f));
			};
			for (const MaterialLink& link : graph.links) {
				const MaterialNode* from = graph.Find(link.fromNode);
				const MaterialNode* to = graph.Find(link.toNode);
				const NodeType* fromType = from ? FindNodeType(from->type) : nullptr;
				const NodeType* toType = to ? FindNodeType(to->type) : nullptr;
				if (!fromType || !toType) continue;
				const int out = PinIndex(fromType->outputs, link.fromPin), in = PinIndex(toType->inputs, link.toPin);
				if (out < 0 || in < 0) continue;
				const bool lit = selection.count(link.fromNode) || selection.count(link.toNode);
				curve(toScreen(PinPosition(*from, *fromType, true, out)), toScreen(PinPosition(*to, *toType, false, in)),
					lit ? IM_COL32(255, 255, 255, 255) : PinColor(fromType->outputs[out].type), lit ? 3.0f : 2.2f);
			}
			if (linking) {
				if (const MaterialNode* node = graph.Find(linkNode)) {
					if (const NodeType* type = FindNodeType(node->type)) {
						const auto& pins = linkFromOutput ? type->outputs : type->inputs;
						const int index = PinIndex(pins, linkPin);
						if (index >= 0) {
							const ImVec2 pin = toScreen(PinPosition(*node, *type, linkFromOutput, index));
							const ImVec2 mouse = io.MousePos;
							linkFromOutput ? curve(pin, mouse, PinColor(pins[index].type), 2.5f) : curve(mouse, pin, PinColor(pins[index].type), 2.5f);
						}
					}
				}
			}

			// --- Nodes ---
			const int output = graph.Output();
			for (const MaterialNode& node : graph.nodes) {
				const NodeType* type = FindNodeType(node.type);
				if (!type) continue;
				const Layout layout = LayoutOf(*type);
				const std::string summary = Summary(node);
				const float height = layout.height + (summary.empty() ? 0.0f : ROW);
				const ImVec2 a = toScreen(node.position);
				const ImVec2 b = toScreen(node.position + glm::vec2(layout.width, height));
				const float rounding = 5.0f * scale;
				draw->AddRectFilled(ImVec2(a.x + 3.0f, a.y + 4.0f), ImVec2(b.x + 3.0f, b.y + 4.0f), IM_COL32(0, 0, 0, 90), rounding);
				draw->AddRectFilled(a, b, IM_COL32(42, 42, 48, 245), rounding);
				draw->AddRectFilled(a, ImVec2(b.x, a.y + HEADER * scale), HeaderColor(type->category), rounding, ImDrawFlags_RoundCornersTop);
				const bool selected = selection.count(node.id) > 0;
				draw->AddRect(a, b, selected ? IM_COL32(255, 170, 40, 255) : (node.id == nodeHit ? IM_COL32(140, 140, 150, 255) : IM_COL32(20, 20, 24, 255)),
					rounding, 0, selected ? 2.0f : 1.0f);
				draw->AddText(font, fontSize, ImVec2(a.x + 8.0f * scale, a.y + (HEADER * scale - fontSize) * 0.5f), IM_COL32_WHITE, type->title);
				if (node.id == output) {
					draw->AddCircleFilled(ImVec2(b.x - 10.0f * scale, a.y + HEADER * scale * 0.5f), 3.5f * scale, IM_COL32(255, 255, 255, 200));
				}

				for (size_t i = 0; i < type->inputs.size(); i++) {
					const PinDef& pin = type->inputs[i];
					const ImVec2 p = toScreen(PinPosition(node, *type, false, i));
					const bool linked = graph.LinkInto(node.id, pin.name) != nullptr;
					const bool hot = pinHit.node == node.id && !pinHit.output && pinHit.pin == pin.name;
					if (linked) draw->AddCircleFilled(p, PIN_RADIUS * scale, PinColor(pin.type));
					else draw->AddCircle(p, PIN_RADIUS * scale, PinColor(pin.type), 0, 1.5f);
					if (hot) draw->AddCircle(p, (PIN_RADIUS + 3.0f) * scale, IM_COL32_WHITE, 0, 1.5f);
					std::string label = pin.name;
					if (!linked && pin.type == PinType::Float) {
						char value[32];
						std::snprintf(value, sizeof(value), " %.2f", node.Number(pin.name).x);
						label += value;
					}
					draw->AddText(font, fontSize * 0.9f, ImVec2(p.x + 9.0f * scale, p.y - fontSize * 0.45f), linked ? IM_COL32(230, 230, 230, 255) : IM_COL32(170, 170, 175, 255), label.c_str());
					if (!linked && pin.type == PinType::Color) {
						const glm::vec4 c = glm::clamp(node.Number(pin.name), 0.0f, 1.0f);
						const float textWidth = font->CalcTextSizeA(fontSize * 0.9f, FLT_MAX, 0.0f, label.c_str()).x;
						const ImVec2 s(p.x + 14.0f * scale + textWidth, p.y - 5.0f * scale);
						draw->AddRectFilled(s, ImVec2(s.x + 14.0f * scale, s.y + 10.0f * scale), ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, 1.0f)), 2.0f);
					}
				}
				for (size_t i = 0; i < type->outputs.size(); i++) {
					const PinDef& pin = type->outputs[i];
					const ImVec2 p = toScreen(PinPosition(node, *type, true, i));
					const bool linked = std::any_of(graph.links.begin(), graph.links.end(),
						[&](const MaterialLink& link) { return link.fromNode == node.id && link.fromPin == pin.name; });
					const bool hot = pinHit.node == node.id && pinHit.output && pinHit.pin == pin.name;
					if (linked) draw->AddCircleFilled(p, PIN_RADIUS * scale, PinColor(pin.type));
					else draw->AddCircle(p, PIN_RADIUS * scale, PinColor(pin.type), 0, 1.5f);
					if (hot) draw->AddCircle(p, (PIN_RADIUS + 3.0f) * scale, IM_COL32_WHITE, 0, 1.5f);
					const float width = font->CalcTextSizeA(fontSize * 0.9f, FLT_MAX, 0.0f, pin.name).x;
					draw->AddText(font, fontSize * 0.9f, ImVec2(p.x - 9.0f * scale - width, p.y - fontSize * 0.45f), IM_COL32(230, 230, 230, 255), pin.name);
				}
				// Constants show their value
				if (node.type == "color" || node.type == "color_parameter") {
					const glm::vec4 c = glm::clamp(node.type == "color" ? node.Number("Color") : node.Number("Default"), 0.0f, 1.0f);
					const ImVec2 s(a.x + 8.0f * scale, a.y + (HEADER + 4.0f) * scale);
					draw->AddRectFilled(s, ImVec2(s.x + 40.0f * scale, s.y + ROW * scale * 0.8f), ImGui::ColorConvertFloat4ToU32(ImVec4(c.x, c.y, c.z, 1.0f)), 3.0f);
				}
				else if (node.type == "constant" || node.type == "scalar_parameter") {
					char value[32];
					std::snprintf(value, sizeof(value), "%.3g", node.type == "constant" ? node.Number("Value").x : node.Number("Default").x);
					draw->AddText(font, fontSize, ImVec2(a.x + 8.0f * scale, a.y + (HEADER + 3.0f) * scale), IM_COL32(220, 220, 140, 255), value);
				}
				if (!summary.empty()) {
					draw->AddText(font, fontSize * 0.85f, ImVec2(a.x + 8.0f * scale, b.y - ROW * scale + 2.0f * scale), IM_COL32(200, 190, 150, 255), summary.c_str());
				}
			}

			if (boxSelecting) {
				const ImVec2 a = toScreen(boxStart), b = io.MousePos;
				draw->AddRectFilled(a, b, IM_COL32(255, 170, 40, 30));
				draw->AddRect(a, b, IM_COL32(255, 170, 40, 160));
			}
			draw->PopClipRect();

			// Help along the bottom
			ImGui::SetCursorScreenPos(ImVec2(origin.x + 6.0f, origin.y + size.y - ImGui::GetTextLineHeightWithSpacing()));
			ImGui::TextDisabled("Right click: add   Drag pins: link   Wheel: zoom   F: frame  (?)");
			if (ImGui::IsItemHovered()) {
				ImGui::SetTooltip("Right click: add a node (type to search)\nDrag from a pin to a pin: link; from a linked input: move its link\n"
					"Drop a link on nothing: add a node there, linked\nAlt + click a pin: break its links\nMiddle or right drag, or Space + drag: pan\n"
					"Wheel: zoom   F: frame the graph\nDelete: remove   Ctrl+D: duplicate   Ctrl / Shift + click: add to the selection");
			}

			// --- Menus ---
			if (ImGui::BeginPopup("NodeMenu")) {
				if (ImGui::MenuItem("Duplicate", "Ctrl+D")) duplicateSelected();
				if (ImGui::MenuItem("Break links")) {
					std::erase_if(graph.links, [&](const MaterialLink& link) { return selection.count(link.fromNode) || selection.count(link.toNode); });
					Changed();
				}
				if (ImGui::MenuItem("Remove", "Del")) removeSelected();
				ImGui::EndPopup();
			}
			DrawAddMenu(scene);
		}

		void MaterialEditor::DrawAddMenu(Scene& scene) {
			if (openAddMenu) {
				ImGui::OpenPopup("AddNode");
				search[0] = 0;
				openAddMenu = false;
			}
			if (!ImGui::BeginPopup("AddNode")) {
				return;
			}
			if (ImGui::IsWindowAppearing()) {
				ImGui::SetKeyboardFocusHere();
			}
			ImGui::SetNextItemWidth(220.0f);
			ImGui::InputTextWithHint("##search", "Search nodes", search, sizeof(search));
			const std::string filter = Lower(search);

			// Linking from a pin: only nodes with a pin it can link to
			PinType fromType = PinType::Float;
			bool fromKnown = false;
			if (addFromNode) {
				if (const MaterialNode* node = graph.Find(addFromNode)) {
					if (const NodeType* type = FindNodeType(node->type)) {
						const auto& pins = addFromOutput ? type->outputs : type->inputs;
						if (const int index = PinIndex(pins, addFromPin); index >= 0) {
							fromType = pins[index].type;
							fromKnown = true;
						}
					}
				}
			}

			std::string category;
			int shown = 0;
			for (const NodeType& type : NodeTypes()) {
				if (std::string(type.id) == "output" && graph.Output()) continue;
				if (!filter.empty() && Lower(type.title).find(filter) == std::string::npos && Lower(type.id).find(filter) == std::string::npos
					&& Lower(type.category).find(filter) == std::string::npos) {
					continue;
				}
				const auto& targets = addFromOutput ? type.inputs : type.outputs;
				const PinDef* target = nullptr;
				for (const PinDef& pin : targets) {
					if (!fromKnown || Compatible(fromType, pin.type)) { target = &pin; break; }
				}
				if (fromKnown && !target) continue;
				if (type.category != category) {
					category = type.category;
					ImGui::SeparatorText(category.c_str());
				}
				shown++;
				const bool enter = shown == 1 && !filter.empty() && ImGui::IsKeyPressed(ImGuiKey_Enter, false);
				if (ImGui::Selectable(type.title) || enter) {
					const int id = graph.Add(type.id, addPosition);
					if (id && fromKnown && target) {
						if (addFromOutput) graph.Connect(addFromNode, addFromPin, id, target->name);
						else graph.Connect(id, target->name, addFromNode, addFromPin);
					}
					if (id) {
						selection = { id };
						Changed();
					}
					addFromNode = 0;
					ImGui::CloseCurrentPopup();
				}
				if (ImGui::IsItemHovered() && type.description[0]) {
					ImGui::SetTooltip("%s", type.description);
				}
			}
			if (shown == 0) {
				ImGui::TextDisabled("No such node");
			}
			ImGui::EndPopup();
			(void)scene;
		}

		bool MaterialEditor::DrawNodeValues(MaterialNode& node) {
			const NodeType* type = FindNodeType(node.type);
			if (!type) {
				ImGui::TextDisabled("Unknown node type %s", node.type.c_str());
				return false;
			}
			bool changed = false;
			auto tooltip = [](const char* text) {
				if (text && text[0] && ImGui::IsItemHovered()) ImGui::SetTooltip("%s", text);
			};
			auto setNumber = [&](const std::string& name, const glm::vec4& value) {
				node.values[name].number = value;
				changed = true;
			};

			const double now = ImGui::GetTime();
			if (now - listedAt > 10.0 || images.empty()) {
				images = Fox::Scene::TextureLibrary::ListImages("Textures");
			}

			for (const SettingDef& setting : type->settings) {
				ImGui::PushID(setting.name);
				glm::vec4 value = node.Number(setting.name);
				std::string text = node.Text(setting.name);
				switch (setting.kind) {
				case SettingKind::Float:
					if (setting.min < setting.max ? ImGui::SliderFloat(setting.name, &value.x, setting.min, setting.max)
						: ImGui::DragFloat(setting.name, &value.x, 0.01f)) setNumber(setting.name, value);
					break;
				case SettingKind::Color:
					if (ImGui::ColorEdit3(setting.name, &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) setNumber(setting.name, value);
					break;
				case SettingKind::Vector2:
					if (ImGui::DragFloat2(setting.name, &value.x, 0.01f)) setNumber(setting.name, value);
					break;
				case SettingKind::Bool: {
					bool flag = value.x > 0.5f;
					if (ImGui::Checkbox(setting.name, &flag)) setNumber(setting.name, glm::vec4(flag ? 1.0f : 0.0f));
					break;
				}
				case SettingKind::File:
					if (ImGui::BeginCombo(setting.name, text.empty() ? "(none)" : text.c_str(), ImGuiComboFlags_HeightLarge)) {
						if (ImGui::Selectable("(none)", text.empty())) { node.values[setting.name].text.clear(); changed = true; }
						for (const std::string& image : images) {
							if (ImGui::Selectable(image.c_str(), image == text)) { node.values[setting.name].text = image; changed = true; }
						}
						ImGui::EndCombo();
					}
					break;
				case SettingKind::Name: {
					char buffer[128];
					std::snprintf(buffer, sizeof(buffer), "%s", text.c_str());
					if (ImGui::InputText(setting.name, buffer, sizeof(buffer))) { node.values[setting.name].text = buffer; changed = true; }
					break;
				}
				case SettingKind::Choice: {
					const std::vector<std::string> options = Options(setting.text);
					if (ImGui::BeginCombo(setting.name, text.c_str())) {
						for (const std::string& option : options) {
							if (ImGui::Selectable(option.c_str(), option == text)) { node.values[setting.name].text = option; changed = true; }
						}
						ImGui::EndCombo();
					}
					break;
				}
				}
				tooltip(setting.tooltip);
				ImGui::PopID();
			}

			if (!type->inputs.empty()) {
				ImGui::SeparatorText("Inputs");
			}
			for (const PinDef& pin : type->inputs) {
				ImGui::PushID(pin.name);
				if (const MaterialLink* link = graph.LinkInto(node.id, pin.name)) {
					const MaterialNode* from = graph.Find(link->fromNode);
					const NodeType* fromType = from ? FindNodeType(from->type) : nullptr;
					if (ImGui::SmallButton("x")) {
						graph.Disconnect(node.id, pin.name);
						changed = true;
					}
					else {
						if (ImGui::IsItemHovered()) ImGui::SetTooltip("Break the link (the value typed in is used again)");
						ImGui::SameLine();
						ImGui::Text("%s  <-  %s.%s", pin.name, fromType ? fromType->title : "?", link->fromPin.c_str());
					}
				}
				else {
					glm::vec4 value = node.Number(pin.name);
					switch (pin.type) {
					case PinType::Float:
						if (pin.min < pin.max ? ImGui::SliderFloat(pin.name, &value.x, pin.min, pin.max)
							: ImGui::DragFloat(pin.name, &value.x, 0.01f)) setNumber(pin.name, value);
						break;
					case PinType::Color:
						if (ImGui::ColorEdit3(pin.name, &value.x, ImGuiColorEditFlags_Float | ImGuiColorEditFlags_HDR)) setNumber(pin.name, value);
						break;
					case PinType::Vector:
						if (ImGui::DragFloat3(pin.name, &value.x, 0.01f)) setNumber(pin.name, value);
						break;
					case PinType::Material:
						ImGui::TextDisabled("%s: link a surface node", pin.name);
						break;
					}
				}
				tooltip(pin.tooltip);
				ImGui::PopID();
			}
			return changed;
		}

		void MaterialEditor::DrawDetails(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, float uiScale) {
			auto& library = scene.GetMaterialLibrary();
			auto& registry = scene.GetSceneGraph().GetRegistry();
			if (file.empty()) {
				ImGui::TextWrapped("Node materials replace a model's or a sphere's own materials through a Material component. "
					"Every input of a surface node is a constant until something is linked into it: textures, noise, parameters and maths.");
			}
			else {
				const float half = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;
				if (ImGui::Button("Save", ImVec2(half, 0.0f))) {
					Push(scene, true);
					std::string error;
					if (library.Save(file, error)) { status = "Saved " + file; statusIsError = false; }
					else { status = error; statusIsError = true; }
				}
				ImGui::SameLine();
				if (ImGui::Button("Revert", ImVec2(-1.0f, 0.0f))) {
					std::string error;
					if (library.Reload(file, error)) {
						Load(scene, file);
						status = "Read " + file + " again";
						statusIsError = false;
					}
					else { status = error; statusIsError = true; }
				}
				const Fox::ECS::Entity selected = gizmo.GetSelected();
				const size_t slots = scene.GetMaterialSlotCount(selected);
				ImGui::BeginDisabled(slots == 0);
				if (ImGui::Button("Apply to selected", ImVec2(half, 0.0f))) {
					Push(scene, true);
					auto* component = registry.TryGet<Fox::Scene::MaterialComponent>(selected);
					if (!component) component = &registry.Add<Fox::Scene::MaterialComponent>(selected, Fox::Scene::MaterialComponent{});
					component->material = file;
					component->slots.clear();
					status = "Applied to " + scene.GetSceneGraph().GetName(selected);
					statusIsError = false;
				}
				ImGui::EndDisabled();
				if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled)) {
					ImGui::SetTooltip(slots ? "Gives the selected entity a Material component with this material on every slot"
						: "Select a model or a sphere");
				}
				ImGui::SameLine();
				if (ImGui::Button("Preview sphere", ImVec2(-1.0f, 0.0f))) {
					Push(scene, true);
					const Fox::ECS::Entity sphere = scene.AddSphereObject(spawn + glm::vec3(0.0f, 1.0f, 0.0f), 1.0f, Fox::Scene::SurfaceMaterial{});
					Fox::Scene::MaterialComponent component;
					component.material = file;
					registry.Add<Fox::Scene::MaterialComponent>(sphere, std::move(component));
					scene.GetSceneGraph().SetName(sphere, std::filesystem::path(file).stem().string() + " preview");
					gizmo.Select(sphere);
				}
			}
			if (!status.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text, statusIsError ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.85f, 0.6f, 1.0f));
				ImGui::TextWrapped("%s", status.c_str());
				ImGui::PopStyleColor();
			}
			if (file.empty()) {
				return;
			}

			if (selection.size() == 1) {
				if (MaterialNode* node = graph.Find(*selection.begin())) {
					const NodeType* type = FindNodeType(node->type);
					ImGui::SeparatorText(type ? type->title : node->type.c_str());
					if (type && type->description[0]) {
						ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
						ImGui::TextWrapped("%s", type->description);
						ImGui::PopStyleColor();
					}
					ImGui::PushItemWidth(-110.0f * uiScale);
					if (DrawNodeValues(*node)) {
						Changed();
					}
					ImGui::PopItemWidth();
				}
			}
			else if (selection.size() > 1) {
				ImGui::SeparatorText("Selection");
				ImGui::Text("%zu nodes", selection.size());
			}

			// The material as compiled (as everything using it without parameters of its own sees it)
			ImGui::SeparatorText("Compiled");
			const auto& resolved = library.Resolve(file);
			if (!resolved.ok) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
				ImGui::TextWrapped("%s", resolved.problem.c_str());
				ImGui::PopStyleColor();
			}
			else {
				const auto& m = resolved.material;
				const char* kind = m.IsSolidGlass() ? "solid glass" : m.IsThinGlass() ? "thin glass" : m.IsAlphaTested() ? "alpha tested" : "opaque";
				ImGui::Text("%s, %.1f ms", kind, resolved.milliseconds);
				ImGui::TextDisabled("roughness %.2f  metallic %.2f  IOR %.2f", m.roughness, m.metallic, m.ior);
				for (const std::string& line : resolved.baked) {
					ImGui::BulletText("%s", line.c_str());
				}
			}
			for (const std::string& message : resolved.messages) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.8f, 0.45f, 1.0f));
				ImGui::TextWrapped("%s", message.c_str());
				ImGui::PopStyleColor();
			}
			const auto parameters = graph.Parameters();
			if (!parameters.empty()) {
				ImGui::SeparatorText("Parameters");
				ImGui::TextDisabled("Per entity: the Material component; scripts: Material.SetScalar / SetColor");
				for (const auto& [name, value] : parameters) {
					ImGui::BulletText("%s = %.3g, %.3g, %.3g", name.c_str(), value.x, value.y, value.z);
				}
			}
		}
	}
}
