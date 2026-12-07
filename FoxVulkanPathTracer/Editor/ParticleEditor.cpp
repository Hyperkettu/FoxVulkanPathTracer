#include "FoxRenderer.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <filesystem>
#include <map>

namespace Fox {

	namespace Editor {

		namespace {
			using P = Fox::Scene::ParticleComponent;

			std::string Lower(std::string text) {
				std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
				return text;
			}

			ImU32 ToColor(const glm::vec4& c) {
				const glm::vec4 s = glm::clamp(c, glm::vec4(0.0f), glm::vec4(1.0f));
				return IM_COL32(static_cast<int>(s.r * 255.0f), static_cast<int>(s.g * 255.0f), static_cast<int>(s.b * 255.0f), 255);
			}

			// The colour keys a gradient shows when the emitter has none (its colour, opaque)
			void EnsureKeys(P& particles) {
				if (particles.colors.empty()) {
					particles.colors.push_back({ 0.0f, glm::vec4(particles.color, 1.0f) });
					particles.colors.push_back({ 1.0f, glm::vec4(particles.color, 1.0f) });
				}
			}

			glm::vec4 Sample(const std::vector<P::ColorKey>& keys, float t) {
				if (keys.empty()) return glm::vec4(1.0f);
				if (t <= keys.front().t) return keys.front().color;
				for (size_t i = 1; i < keys.size(); i++) {
					if (t <= keys[i].t) {
						return glm::mix(keys[i - 1].color, keys[i].color, (t - keys[i - 1].t) / std::max(keys[i].t - keys[i - 1].t, 1e-6f));
					}
				}
				return keys.back().color;
			}

			const char* EffectName(P::Effect effect) {
				switch (effect) {
				case P::Effect::Fire: return "Fire";
				case P::Effect::Magic: return "Magic";
				case P::Effect::Leaves: return "Leaves";
				case P::Effect::Orbs: return "Orbs";
				case P::Effect::Sparks: return "Sparks";
				case P::Effect::Rain: return "Rain";
				case P::Effect::Custom: return "Custom";
				}
				return "?";
			}

			template<typename E>
			bool EnumCombo(const char* label, E& value, std::initializer_list<const char*> names) {
				int index = static_cast<int>(value);
				std::vector<const char*> items(names);
				if (ImGui::Combo(label, &index, items.data(), static_cast<int>(items.size()))) {
					value = static_cast<E>(index);
					return true;
				}
				return false;
			}
		}

		ParticleEditor::Entity ParticleEditor::RootOf(Scene& scene, Entity entity) const {
			auto& graph = scene.GetSceneGraph();
			if (!graph.IsValid(entity)) return Entity{};
			auto& registry = graph.GetRegistry();
			// An emitter of a composite: the parent without particles of its own whose children emit
			const Entity parent = graph.GetParent(entity);
			if (registry.Has<P>(entity) && graph.IsValid(parent) && !registry.Has<P>(parent)) {
				return parent;
			}
			return entity;
		}

		std::vector<ParticleEditor::Entity> ParticleEditor::EmittersOf(Scene& scene, Entity of) const {
			std::vector<Entity> emitters;
			auto& graph = scene.GetSceneGraph();
			if (!graph.IsValid(of)) return emitters;
			for (Entity e : graph.Subtree(of)) {
				if (graph.GetRegistry().Has<P>(e)) emitters.push_back(e);
			}
			return emitters;
		}

		void ParticleEditor::Draw(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, bool* open, float uiScale) {
			ImGui::SetNextWindowSizeConstraints(ImVec2(640.0f * uiScale, 320.0f * uiScale), ImVec2(FLT_MAX, FLT_MAX));
			if (!ImGui::Begin("Particle Editor###ParticleEditor", open)) {
				ImGui::End();
				return;
			}
			if (ImGui::IsWindowAppearing() || hasRequest) {
				ImGui::SetWindowFocus();
			}
			auto& graph = scene.GetSceneGraph();

			// What to edit: asked for, else follow the selection when it changes to something that emits
			const Entity selected = gizmo.GetSelected();
			if (hasRequest) {
				hasRequest = false;
				root = RootOf(scene, requested);
				emitter = graph.GetRegistry().Has<P>(requested) ? requested : Entity{};
			}
			else if (selected != lastSelected && graph.IsValid(selected)) {
				const Entity candidate = RootOf(scene, selected);
				if (!EmittersOf(scene, candidate).empty()) {
					root = candidate;
					emitter = graph.GetRegistry().Has<P>(selected) ? selected : Entity{};
				}
			}
			lastSelected = selected;
			if (!graph.IsValid(root)) root = Entity{};
			const std::vector<Entity> emitters = EmittersOf(scene, root);
			if (!graph.IsValid(emitter) || !graph.GetRegistry().Has<P>(emitter) || std::find(emitters.begin(), emitters.end(), emitter) == emitters.end()) {
				emitter = emitters.empty() ? Entity{} : emitters.front();
			}

			const double now = ImGui::GetTime();
			if (now - listedAt > 3.0) {
				listedAt = now;
				files = Fox::Scene::Particles::ListFiles();
				sprites = Fox::Scene::TextureLibrary::ListImages("Textures/particles");
			}

			const float libraryWidth = 200.0f * uiScale;
			const float effectWidth = 230.0f * uiScale;
			ImGui::BeginChild("Library", ImVec2(libraryWidth, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
			DrawLibrary(scene, gizmo, spawn, uiScale);
			ImGui::EndChild();
			ImGui::SameLine();
			ImGui::BeginChild("Effect", ImVec2(effectWidth, 0.0f), ImGuiChildFlags_Borders | ImGuiChildFlags_ResizeX);
			DrawEffect(scene, gizmo, uiScale);
			ImGui::EndChild();
			ImGui::SameLine();
			ImGui::BeginChild("Modules", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
			DrawModules(scene, uiScale);
			ImGui::EndChild();
			ImGui::End();
		}

		void ParticleEditor::DrawLibrary(Scene& scene, TransformGizmo& gizmo, const glm::vec3& spawn, float uiScale) {
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputTextWithHint("##filter", "Search effects", filter, sizeof(filter));
			const std::string wanted = Lower(filter);
			auto shown = [&](const std::string& text) { return wanted.empty() || Lower(text).find(wanted) != std::string::npos; };
			auto place = [&](const Fox::Scene::Particles::Effect& effect) {
				const Entity e = scene.AddParticleEffect(effect, spawn);
				gizmo.Select(e);
				root = e;
				emitter = Entity{};
				status = "Placed " + effect.name;
				statusIsError = false;
			};

			ImGui::SeparatorText("Built in");
			std::map<std::string, std::vector<const Fox::Scene::Particles::Effect*>> byCategory;
			std::vector<std::string> order;
			for (const auto& effect : Fox::Scene::Particles::BuiltIn()) {
				if (!shown(effect.name + " " + effect.category + " " + effect.description)) continue;
				if (byCategory.find(effect.category) == byCategory.end()) order.push_back(effect.category);
				byCategory[effect.category].push_back(&effect);
			}
			for (const std::string& category : order) {
				ImGui::SetNextItemOpen(true, ImGuiCond_Once);
				if (ImGui::TreeNode(category.c_str())) {
					for (const auto* effect : byCategory[category]) {
						if (ImGui::Selectable(effect->name.c_str())) {
							place(*effect);
						}
						ImGui::SetItemTooltip("%s\n(click: place it in front of the camera)", effect->description.c_str());
					}
					ImGui::TreePop();
				}
			}

			ImGui::SeparatorText("Effect files");
			if (files.empty()) ImGui::TextDisabled("None yet (Effects/*.foxfx)");
			for (const std::string& path : files) {
				const std::string name = std::filesystem::path(path).stem().string();
				if (!shown(name)) continue;
				if (ImGui::Selectable((name + "##" + path).c_str())) {
					Fox::Scene::Particles::Effect effect;
					std::string error;
					if (Fox::Scene::Particles::Find(path, effect, error)) {
						place(effect);
					}
					else {
						status = error;
						statusIsError = true;
					}
				}
				ImGui::SetItemTooltip("%s", path.c_str());
			}

			ImGui::SeparatorText("In the scene");
			auto& graph = scene.GetSceneGraph();
			int listed = 0;
			graph.GetRegistry().Each<P>([&](Entity e, P& particles) {
				const Entity effectRoot = RootOf(scene, e);
				if (effectRoot != e && graph.GetRegistry().Has<P>(effectRoot)) return;
				if (effectRoot != e && EmittersOf(scene, effectRoot).front() != e) return; // A composite once
				const std::string name = graph.GetName(effectRoot);
				if (!shown(name)) return;
				ImGui::PushID(static_cast<int>(effectRoot.index));
				if (ImGui::Selectable(name.c_str(), effectRoot == root)) {
					root = effectRoot;
					emitter = e;
					gizmo.Select(effectRoot);
					lastSelected = effectRoot;
				}
				ImGui::SetItemTooltip("%s", EffectName(particles.effect));
				ImGui::PopID();
				listed++;
			});
			if (listed == 0) ImGui::TextDisabled("No emitters");
			(void)uiScale;
		}

		void ParticleEditor::DrawEffect(Scene& scene, TransformGizmo& gizmo, float uiScale) {
			auto& graph = scene.GetSceneGraph();
			auto& registry = graph.GetRegistry();
			if (!graph.IsValid(root)) {
				ImGui::TextWrapped("Select an entity with particles, or place an effect from the library.");
				return;
			}
			std::vector<Entity> emitters = EmittersOf(scene, root);
			ImGui::TextUnformatted(graph.GetName(root).c_str());
			ImGui::TextDisabled("%zu emitter%s", emitters.size(), emitters.size() == 1 ? "" : "s");

			// --- Playback (all its emitters) ---
			ImGui::SeparatorText("Playback");
			bool paused = !emitters.empty() && registry.Get<P>(emitters.front()).paused;
			if (ImGui::Button(paused ? "Play" : "Pause")) {
				for (Entity e : emitters) registry.Get<P>(e).paused = !paused;
			}
			ImGui::SameLine();
			if (ImGui::Button("Restart")) {
				for (Entity e : emitters) registry.Get<P>(e).restart = true;
			}
			ImGui::SetItemTooltip("Every particle gone, every emitter's cycle from the start (an explosion again)");
			ImGui::SameLine();
			if (ImGui::Button("Burst")) {
				for (Entity e : emitters) registry.Get<P>(e).burstNow += burstCount;
			}
			ImGui::SameLine();
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::DragInt("##burst", &burstCount, 1.0f, 1, 2000);
			float speed = emitters.empty() ? 1.0f : registry.Get<P>(emitters.front()).playSpeed;
			ImGui::SetNextItemWidth(-FLT_MIN);
			if (ImGui::SliderFloat("##speed", &speed, 0.05f, 3.0f, "Speed %.2fx", ImGuiSliderFlags_Logarithmic)) {
				for (Entity e : emitters) registry.Get<P>(e).playSpeed = speed;
			}

			// --- Its emitters ---
			ImGui::SeparatorText("Emitters");
			size_t alive = 0, room = 0;
			for (Entity e : emitters) {
				P& particles = registry.Get<P>(e);
				const size_t count = scene.CountParticles(e);
				alive += count;
				room += particles.particles.size();
				ImGui::PushID(static_cast<int>(e.index));
				ImGui::Checkbox("##on", &particles.enabled);
				ImGui::SameLine();
				const std::string label = graph.GetName(e) + "  (" + EffectName(particles.effect) + ")";
				if (ImGui::Selectable(label.c_str(), e == emitter)) {
					emitter = e;
				}
				ImGui::SetItemTooltip("%zu / %zu alive%s", count, particles.particles.size(), particles.problem.empty() ? "" : ("\n" + particles.problem).c_str());
				ImGui::PopID();
			}
			ImGui::TextDisabled("%zu particles alive of %zu", alive, room);

			if (ImGui::Button("Add emitter")) {
				ImGui::OpenPopup("AddEmitter");
			}
			if (ImGui::BeginPopup("AddEmitter")) {
				auto addChild = [&](const std::string& name, const P& settings, const glm::vec3& offset) {
					Entity parent = root;
					// A single emitter becomes a composite: a root above it
					if (registry.Has<P>(root)) {
						const Entity old = root;
						const Fox::Scene::Transform world = graph.GetWorldTransform(old);
						const Entity group = graph.CreateEntity(graph.GetName(old), graph.GetParent(old));
						graph.SetWorldTransform(group, world);
						graph.SetParent(old, group, true);
						root = group;
						parent = group;
					}
					const Entity child = graph.CreateEntity(name, parent);
					Fox::Scene::Transform local;
					local.position = offset;
					graph.SetLocalTransform(child, local);
					registry.Add<P>(child, settings);
					scene.MarkStructureChanged();
					emitter = child;
					gizmo.Select(child);
					lastSelected = child;
				};
				if (ImGui::MenuItem("Blank custom emitter")) {
					addChild("Emitter", Fox::Scene::Particles::CustomDefaults(), glm::vec3(0.0f));
				}
				ImGui::Separator();
				for (const auto& effect : Fox::Scene::Particles::BuiltIn()) {
					if (ImGui::BeginMenu(effect.name.c_str())) {
						for (const auto& part : effect.emitters) {
							if (ImGui::MenuItem(part.name.c_str())) {
								addChild(part.name, part.settings, part.offset);
							}
						}
						ImGui::EndMenu();
					}
				}
				ImGui::EndPopup();
			}
			ImGui::SameLine();
			if (ImGui::Button("Duplicate") && graph.IsValid(emitter)) {
				const Entity copy = scene.DuplicateEntity(emitter);
				if (graph.IsValid(copy)) {
					emitter = copy;
					scene.MarkStructureChanged();
				}
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(emitters.size() < 2 || emitter == root);
			if (ImGui::Button("Remove") && graph.IsValid(emitter)) {
				scene.DestroyEntity(emitter);
				emitter = Entity{};
				scene.MarkStructureChanged();
			}
			ImGui::EndDisabled();

			// --- Save ---
			ImGui::SeparatorText("Save as an effect file");
			ImGui::SetNextItemWidth(-FLT_MIN);
			ImGui::InputText("##save", saveName, sizeof(saveName));
			if (ImGui::Button("Save effect")) {
				Fox::Scene::Particles::Effect effect = scene.GetParticleEffect(root);
				effect.name = saveName;
				effect.category = "Saved";
				const std::string path = Fox::Scene::Particles::PathOf(saveName);
				std::string error;
				if (Fox::Scene::Particles::Save(effect, path, error)) {
					status = "Saved " + path;
					statusIsError = false;
					listedAt = -100.0;
				}
				else {
					status = error;
					statusIsError = true;
				}
			}
			ImGui::SetItemTooltip("Writes Effects/<name>.foxfx: its emitters and their settings, placed again from the library, "
				"by scripts (Effects.Spawn) or MCP");
			ImGui::SameLine();
			if (ImGui::Button("Copy JSON")) {
				ImGui::SetClipboardText(Fox::Scene::Particles::ToJson(scene.GetParticleEffect(root)).c_str());
				status = "Copied the effect as JSON";
				statusIsError = false;
			}
			if (!status.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text, statusIsError ? ImVec4(1.0f, 0.45f, 0.4f, 1.0f) : ImVec4(0.6f, 0.85f, 0.6f, 1.0f));
				ImGui::TextWrapped("%s", status.c_str());
				ImGui::PopStyleColor();
			}
			(void)uiScale;
		}

		bool ParticleEditor::DrawGradient(P& particles, float uiScale) {
			EnsureKeys(particles);
			auto& keys = particles.colors;
			bool changed = false;
			ImDrawList* draw = ImGui::GetWindowDrawList();
			const float width = ImGui::GetContentRegionAvail().x;
			const float barHeight = 22.0f * uiScale, markerHeight = 12.0f * uiScale;
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("gradient", ImVec2(width, barHeight + markerHeight));
			const bool hovered = ImGui::IsItemHovered();
			// Checkers behind (alpha), then the gradient in strips
			const float cell = 6.0f * uiScale;
			for (float x = 0.0f; x < width; x += cell) {
				for (float y = 0.0f; y < barHeight; y += cell) {
					const bool dark = (static_cast<int>(x / cell) + static_cast<int>(y / cell)) % 2 == 0;
					draw->AddRectFilled(ImVec2(origin.x + x, origin.y + y), ImVec2(origin.x + std::min(x + cell, width), origin.y + std::min(y + cell, barHeight)),
						dark ? IM_COL32(70, 70, 70, 255) : IM_COL32(110, 110, 110, 255));
				}
			}
			const int strips = 64;
			for (int i = 0; i < strips; i++) {
				const float t0 = static_cast<float>(i) / strips, t1 = static_cast<float>(i + 1) / strips;
				const glm::vec4 c = Sample(keys, 0.5f * (t0 + t1));
				const ImU32 color = IM_COL32(static_cast<int>(glm::clamp(c.r, 0.0f, 1.0f) * 255), static_cast<int>(glm::clamp(c.g, 0.0f, 1.0f) * 255),
					static_cast<int>(glm::clamp(c.b, 0.0f, 1.0f) * 255), static_cast<int>(glm::clamp(c.a, 0.0f, 1.0f) * 255));
				draw->AddRectFilled(ImVec2(origin.x + t0 * width, origin.y), ImVec2(origin.x + t1 * width + 1.0f, origin.y + barHeight), color);
			}
			draw->AddRect(origin, ImVec2(origin.x + width, origin.y + barHeight), IM_COL32(20, 20, 20, 255));
			// Keys: markers under the bar; click to pick, drag to move, double click the bar to add
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			int hoveredKey = -1;
			for (int i = 0; i < static_cast<int>(keys.size()); i++) {
				const float x = origin.x + keys[i].t * width;
				const float y = origin.y + barHeight;
				const bool picked = i == selectedKey;
				draw->AddTriangleFilled(ImVec2(x, y), ImVec2(x - 6.0f * uiScale, y + markerHeight), ImVec2(x + 6.0f * uiScale, y + markerHeight),
					ToColor(keys[i].color));
				draw->AddTriangle(ImVec2(x, y), ImVec2(x - 6.0f * uiScale, y + markerHeight), ImVec2(x + 6.0f * uiScale, y + markerHeight),
					picked ? IM_COL32(255, 255, 255, 255) : IM_COL32(20, 20, 20, 255), picked ? 2.0f : 1.0f);
				if (std::abs(mouse.x - x) < 7.0f * uiScale && mouse.y >= y - 2.0f && mouse.y <= y + markerHeight + 2.0f) hoveredKey = i;
			}
			if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoveredKey >= 0) {
				selectedKey = hoveredKey;
				draggingKey = hoveredKey;
			}
			if (draggingKey >= 0 && draggingKey < static_cast<int>(keys.size())) {
				if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
					keys[draggingKey].t = glm::clamp((mouse.x - origin.x) / std::max(width, 1.0f), 0.0f, 1.0f);
					changed = true;
				}
				else {
					// Kept in order
					const P::ColorKey moved = keys[draggingKey];
					std::sort(keys.begin(), keys.end(), [](const P::ColorKey& a, const P::ColorKey& b) { return a.t < b.t; });
					for (int i = 0; i < static_cast<int>(keys.size()); i++) {
						if (keys[i].t == moved.t && keys[i].color == moved.color) selectedKey = i;
					}
					draggingKey = -1;
				}
			}
			if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoveredKey < 0) {
				const float t = glm::clamp((mouse.x - origin.x) / std::max(width, 1.0f), 0.0f, 1.0f);
				keys.push_back({ t, Sample(keys, t) });
				std::sort(keys.begin(), keys.end(), [](const P::ColorKey& a, const P::ColorKey& b) { return a.t < b.t; });
				for (int i = 0; i < static_cast<int>(keys.size()); i++) if (keys[i].t == t) selectedKey = i;
				changed = true;
			}
			ImGui::SetItemTooltip("Colour and opacity over a particle's life. Click a key to edit it, drag it to move it, double click the bar to add one");
			selectedKey = std::clamp(selectedKey, 0, static_cast<int>(keys.size()) - 1);
			P::ColorKey& key = keys[selectedKey];
			ImGui::SetNextItemWidth(-90.0f * uiScale);
			changed |= ImGui::ColorEdit4("##key", &key.color.x, ImGuiColorEditFlags_AlphaBar | ImGuiColorEditFlags_AlphaPreviewHalf);
			ImGui::SameLine();
			ImGui::SetNextItemWidth(42.0f * uiScale);
			if (ImGui::DragFloat("##t", &key.t, 0.005f, 0.0f, 1.0f, "%.2f")) {
				changed = true;
			}
			ImGui::SameLine();
			ImGui::BeginDisabled(keys.size() <= 1);
			if (ImGui::SmallButton("x")) {
				keys.erase(keys.begin() + selectedKey);
				selectedKey = std::max(0, selectedKey - 1);
				changed = true;
			}
			ImGui::EndDisabled();
			ImGui::SetItemTooltip("Remove this key");
			return changed;
		}

		bool ParticleEditor::DrawSizeCurve(P& particles, float uiScale) {
			auto& keys = particles.sizes;
			if (keys.empty()) {
				keys.push_back({ 0.0f, 1.0f });
				keys.push_back({ 1.0f, 1.0f });
			}
			bool changed = false;
			float top = 1.0f;
			for (const auto& k : keys) top = std::max(top, k.size);
			top = std::ceil(top * 1.25f);
			ImDrawList* draw = ImGui::GetWindowDrawList();
			const float width = ImGui::GetContentRegionAvail().x;
			const float height = 80.0f * uiScale;
			const ImVec2 origin = ImGui::GetCursorScreenPos();
			ImGui::InvisibleButton("curve", ImVec2(width, height));
			const bool hovered = ImGui::IsItemHovered();
			draw->AddRectFilled(origin, ImVec2(origin.x + width, origin.y + height), IM_COL32(30, 32, 36, 255));
			for (int g = 1; g < 4; g++) {
				const float y = origin.y + height * g / 4.0f;
				draw->AddLine(ImVec2(origin.x, y), ImVec2(origin.x + width, y), IM_COL32(55, 58, 64, 255));
			}
			auto toScreen = [&](float t, float s) { return ImVec2(origin.x + t * width, origin.y + height - s / top * height); };
			for (size_t i = 1; i < keys.size(); i++) {
				draw->AddLine(toScreen(keys[i - 1].t, keys[i - 1].size), toScreen(keys[i].t, keys[i].size), IM_COL32(120, 200, 255, 255), 2.0f);
			}
			draw->AddLine(toScreen(0.0f, keys.front().size), toScreen(keys.front().t, keys.front().size), IM_COL32(120, 200, 255, 140), 1.0f);
			draw->AddLine(toScreen(keys.back().t, keys.back().size), toScreen(1.0f, keys.back().size), IM_COL32(120, 200, 255, 140), 1.0f);
			const ImVec2 mouse = ImGui::GetIO().MousePos;
			int hoveredKey = -1;
			for (int i = 0; i < static_cast<int>(keys.size()); i++) {
				const ImVec2 p = toScreen(keys[i].t, keys[i].size);
				const bool picked = i == selectedSizeKey;
				draw->AddCircleFilled(p, (picked ? 5.0f : 4.0f) * uiScale, picked ? IM_COL32(255, 255, 255, 255) : IM_COL32(120, 200, 255, 255));
				if (std::abs(mouse.x - p.x) < 7.0f * uiScale && std::abs(mouse.y - p.y) < 7.0f * uiScale) hoveredKey = i;
			}
			draw->AddText(ImVec2(origin.x + 4.0f, origin.y + 2.0f), IM_COL32(150, 150, 150, 255), ("x" + std::to_string(static_cast<int>(top))).c_str());
			if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Left) && hoveredKey >= 0) {
				selectedSizeKey = hoveredKey;
				draggingSizeKey = hoveredKey;
			}
			if (hovered && ImGui::IsMouseClicked(ImGuiMouseButton_Right) && hoveredKey >= 0 && keys.size() > 1) {
				keys.erase(keys.begin() + hoveredKey);
				selectedSizeKey = 0;
				changed = true;
			}
			if (draggingSizeKey >= 0 && draggingSizeKey < static_cast<int>(keys.size())) {
				if (ImGui::IsMouseDown(ImGuiMouseButton_Left)) {
					keys[draggingSizeKey].t = glm::clamp((mouse.x - origin.x) / std::max(width, 1.0f), 0.0f, 1.0f);
					keys[draggingSizeKey].size = std::max(0.0f, (origin.y + height - mouse.y) / height * top);
					changed = true;
				}
				else {
					std::sort(keys.begin(), keys.end(), [](const P::SizeKey& a, const P::SizeKey& b) { return a.t < b.t; });
					draggingSizeKey = -1;
				}
			}
			if (hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left) && hoveredKey < 0) {
				const float t = glm::clamp((mouse.x - origin.x) / std::max(width, 1.0f), 0.0f, 1.0f);
				keys.push_back({ t, std::max(0.0f, (origin.y + height - mouse.y) / height * top) });
				std::sort(keys.begin(), keys.end(), [](const P::SizeKey& a, const P::SizeKey& b) { return a.t < b.t; });
				changed = true;
			}
			ImGui::SetItemTooltip("Size over a particle's life (times its size). Drag a point, double click to add one, right click to remove it");
			selectedSizeKey = std::clamp(selectedSizeKey, 0, static_cast<int>(keys.size()) - 1);
			ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.5f);
			changed |= ImGui::DragFloat("Time##sk", &keys[selectedSizeKey].t, 0.005f, 0.0f, 1.0f, "%.2f");
			ImGui::SameLine();
			ImGui::SetNextItemWidth(-40.0f * uiScale);
			changed |= ImGui::DragFloat("Size##sk", &keys[selectedSizeKey].size, 0.01f, 0.0f, 50.0f, "%.2f");
			return changed;
		}

		void ParticleEditor::DrawModules(Scene& scene, float uiScale) {
			auto& graph = scene.GetSceneGraph();
			if (!graph.IsValid(emitter) || !graph.GetRegistry().Has<P>(emitter)) {
				ImGui::TextDisabled("No emitter selected");
				return;
			}
			P& p = graph.GetRegistry().Get<P>(emitter);
			ImGui::PushID(static_cast<int>(emitter.index));
			ImGui::PushItemWidth(-140.0f * uiScale);
			ImGui::TextUnformatted(graph.GetName(emitter).c_str());
			if (!p.problem.empty()) {
				ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.45f, 0.4f, 1.0f));
				ImGui::TextWrapped("%s", p.problem.c_str());
				ImGui::PopStyleColor();
			}

			int effect = static_cast<int>(p.effect);
			const char* effects[] = { "Fire (volumetric)", "Magic", "Falling leaves", "Magic orbs", "Sparks", "Rain", "Custom (modules)" };
			if (ImGui::Combo("Type", &effect, effects, IM_ARRAYSIZE(effects)) && effect != static_cast<int>(p.effect)) {
				const P::Effect chosen = static_cast<P::Effect>(effect);
				p = chosen == P::Effect::Custom ? Fox::Scene::Particles::CustomDefaults() : P::Preset(chosen);
			}
			ImGui::SetItemTooltip("Custom: every module below. The others are the classic effects with their own motion");

			auto section = [](const char* name, bool open = false) {
				ImGui::SetNextItemOpen(open, ImGuiCond_Once);
				return ImGui::CollapsingHeader(name);
			};

			// --- Emission ---
			if (section("Emission", true)) {
				int most = static_cast<int>(p.maxParticles);
				if (ImGui::DragInt("Max particles", &most, 4.0f, 1, 16384)) p.maxParticles = static_cast<uint32_t>(std::clamp(most, 1, 16384));
				ImGui::SetItemTooltip("Room for this many (a rebuild when it changes)");
				ImGui::DragFloat(p.burst > 0 ? "Bursts per s" : "Rate (per s)", &p.rate, 0.5f, 0.0f, 20000.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				ImGui::DragInt("Burst", &p.burst, 1.0f, 0, 5000);
				ImGui::SetItemTooltip("Particles born at once. With a duration: once each cycle as it starts; else the rate is bursts per second");
				if (p.effect == P::Effect::Custom) {
					ImGui::DragFloat("Duration (s)", &p.duration, 0.01f, 0.0f, 600.0f, "%.2f");
					ImGui::SetItemTooltip("Seconds it gives off particles each cycle (0: for ever)");
					if (p.duration > 0.0f) {
						ImGui::Checkbox("Loop", &p.loop);
						if (p.loop) ImGui::DragFloat("Loop delay (s)", &p.loopDelay, 0.05f, 0.0f, 600.0f, "%.2f");
					}
					ImGui::DragFloat("Start delay (s)", &p.delay, 0.01f, 0.0f, 600.0f, "%.2f");
					ImGui::DragFloat3("Burst area", &p.burstArea.x, 0.05f, 0.0f, 500.0f, "%.2f");
					ImGui::SetItemTooltip("Each burst somewhere in this box (half extents) around it: fireworks over the sky");
				}
				ImGui::DragFloat("Ramp (s)", &p.ramp, 0.05f, 0.0f, 30.0f, "%.2f");
				ImGui::SetItemTooltip("Seconds to start and stop when switched on and off");
			}

			if (p.effect != P::Effect::Custom) {
				// --- The classic effects: their settings ---
				if (section("Settings", true)) {
					ImGui::DragFloat("Lifetime (s)", &p.lifetime, 0.01f, 0.05f, 120.0f, "%.2f");
					ImGui::DragFloat("Size (m)", &p.size, 0.005f, 0.001f, 10.0f, "%.3f");
					ImGui::DragFloat("Speed (m/s)", &p.speed, 0.01f, 0.0f, 50.0f, "%.2f");
					ImGui::DragFloat(p.effect == P::Effect::Fire ? "Radius (m)" : "Spread (m)", &p.spread, 0.005f, 0.0f, 100.0f, "%.3f");
					if (p.effect == P::Effect::Leaves || p.effect == P::Effect::Orbs || p.effect == P::Effect::Rain) {
						ImGui::DragFloat("Height (m)", &p.height, 0.05f, 0.0f, 100.0f, "%.2f");
					}
					ImGui::ColorEdit3(p.effect == P::Effect::Fire ? "Light colour" : "Colour", &p.color.x);
					if (p.effect == P::Effect::Orbs) ImGui::ColorEdit3("Second colour", &p.color2.x);
					ImGui::DragFloat("Brightness", &p.brightness, 0.1f, 0.0f, 500.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
					ImGui::DragFloat("Wind (m/s)", &p.windSpeed, 0.05f, 0.0f, 40.0f, "%.2f");
					ImGui::Checkbox("Around the camera", &p.followCamera);
				}
				if (p.effect == P::Effect::Fire && section("Volumetric flame", true)) {
					ImGui::Checkbox("Volumetric", &p.volumetric);
					ImGui::SetItemTooltip("A path traced flame of glowing gas: a turbulent teardrop coloured by its temperature, the sprites licking around it");
					if (p.volumetric) {
						ImGui::DragFloat("Flame height (m)", &p.flameHeight, 0.01f, 0.0f, 20.0f, "%.2f");
						ImGui::SetItemTooltip("0: from its radius and how fast it rises");
						ImGui::SliderFloat("Turbulence", &p.turbulence, 0.0f, 1.5f, "%.2f");
					}
				}
			}
			else {
				// --- Shape ---
				if (section("Shape", true)) {
					EnumCombo("Shape", p.shape, { "Point", "Sphere", "Hemisphere", "Box", "Disc", "Ring", "Cone", "Line" });
					switch (p.shape) {
					case P::Shape::Point: break;
					case P::Shape::Box: ImGui::DragFloat3("Half extents (m)", &p.shapeSize.x, 0.01f, 0.0f, 500.0f, "%.2f"); break;
					case P::Shape::Ring:
						ImGui::DragFloat("Radius (m)", &p.shapeSize.x, 0.01f, 0.0f, 500.0f, "%.2f");
						ImGui::DragFloat("Thickness (m)", &p.shapeSize.y, 0.005f, 0.0f, 50.0f, "%.3f");
						break;
					case P::Shape::Line: ImGui::DragFloat("Half length (m)", &p.shapeSize.x, 0.01f, 0.0f, 500.0f, "%.2f"); break;
					default: ImGui::DragFloat("Radius (m)", &p.shapeSize.x, 0.01f, 0.0f, 500.0f, "%.2f"); break;
					}
					if (p.shape != P::Shape::Point && p.shape != P::Shape::Line) ImGui::Checkbox("From its surface", &p.fromSurface);
					ImGui::DragFloat("Height (m)", &p.height, 0.05f, -100.0f, 500.0f, "%.2f");
					ImGui::SetItemTooltip("The shape this far up the entity's axis");
					ImGui::Checkbox("Around the camera", &p.followCamera);
					ImGui::SetItemTooltip("Born around the camera (snow, rain, dust wherever you are)");
				}
				// --- Velocity ---
				if (section("Velocity", true)) {
					ImGui::DragFloat3("Direction", &p.direction.x, 0.01f, -1.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Cone (deg)", &p.cone, 0.0f, 180.0f, "%.0f");
					ImGui::SliderFloat("Outwards", &p.radial, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("Thrown away from the centre instead (explosions, fireworks)");
					ImGui::DragFloat("Speed (m/s)", &p.speed, 0.02f, 0.0f, 200.0f, "%.2f");
					ImGui::SliderFloat("Speed variation", &p.speedVariation, 0.0f, 1.0f, "%.2f");
				}
				// --- Forces ---
				if (section("Forces", true)) {
					ImGui::DragFloat("Gravity (m/s2)", &p.gravity, 0.02f, -50.0f, 50.0f, "%.2f");
					ImGui::SetItemTooltip("Up: negative falls (-9.81), positive rises (hot gas, smoke)");
					ImGui::DragFloat("Drag (1/s)", &p.drag, 0.01f, 0.0f, 50.0f, "%.2f");
					ImGui::SetItemTooltip("How fast it takes the air's speed (the wind)");
					ImGui::DragFloat("Wind (m/s)", &p.windSpeed, 0.05f, 0.0f, 40.0f, "%.2f");
					ImGui::DragFloat("Turbulence (m/s2)", &p.turbulence, 0.02f, 0.0f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("Curl noise: swirling eddies (they never bunch particles up)");
					ImGui::DragFloat("Eddy size (m)", &p.turbulenceScale, 0.01f, 0.01f, 100.0f, "%.2f");
					ImGui::DragFloat("Vortex (rad/s)", &p.vortex, 0.01f, -50.0f, 50.0f, "%.2f");
					ImGui::SetItemTooltip("Swirling around the entity's up axis");
					ImGui::DragFloat("Attraction (m/s2)", &p.attraction, 0.02f, -100.0f, 100.0f, "%.2f");
					ImGui::SetItemTooltip("Pulled towards the entity (negative: pushed away)");
				}
				// --- Lifetime and size ---
				if (section("Lifetime and size", true)) {
					ImGui::DragFloat("Lifetime (s)", &p.lifetime, 0.01f, 0.02f, 600.0f, "%.2f");
					ImGui::SliderFloat("Life variation", &p.lifeVariation, 0.0f, 1.0f, "%.2f");
					ImGui::DragFloat("Size (m)", &p.size, 0.002f, 0.0005f, 50.0f, "%.3f");
					ImGui::SliderFloat("Size variation", &p.sizeVariation, 0.0f, 1.0f, "%.2f");
					ImGui::DragFloat("Spin (rad/s)", &p.spinSpeed, 0.02f, 0.0f, 100.0f, "%.2f");
					ImGui::TextDisabled("Size over life");
					DrawSizeCurve(p, uiScale);
				}
				// --- Colour ---
				if (section("Colour and opacity", true)) {
					DrawGradient(p, uiScale);
					ImGui::SliderFloat("Opacity", &p.opacity, 0.0f, 1.0f, "%.2f");
					ImGui::SliderFloat("Hue variation", &p.colorVariation, 0.0f, 1.0f, "%.2f");
					ImGui::SetItemTooltip("Each particle's hue turned at random by up to this (1: any colour; confetti)");
					ImGui::Checkbox("A hue per burst", &p.burstHue);
					ImGui::SetItemTooltip("Every burst its own colour (fireworks)");
				}
				// --- Rendering ---
				if (section("Rendering", true)) {
					EnumCombo("Look", p.look, { "Glow", "Lit (smoke)", "Heat (fire, embers)", "Liquid" });
					ImGui::SetItemTooltip("Glow: gives off light in its colour. Lit: lit by the scene like smoke or dust. Heat: glows by its\n"
						"temperature (white hot to red), cooling over its life. Liquid: glossy, like water");
					if (p.look == P::Look::Glow || p.look == P::Look::Heat) {
						ImGui::DragFloat("Brightness", &p.brightness, 0.1f, 0.0f, 1000.0f, "%.1f", ImGuiSliderFlags_Logarithmic);
						ImGui::SliderFloat("Flicker", &p.flicker, 0.0f, 1.0f, "%.2f");
					}
					if (p.look == P::Look::Heat) {
						ImGui::DragFloat("Cooling", &p.cooling, 0.01f, 0.0f, 5.0f, "%.2f");
						ImGui::SetItemTooltip("How fast it cools over its life (1: out at its end)");
					}
					if (p.look == P::Look::Lit || p.look == P::Look::Liquid) {
						ImGui::SliderFloat("Roughness", &p.roughness, 0.0f, 1.0f, "%.2f");
					}
					EnumCombo("Drawn", p.render, { "Facing the camera", "Stretched by motion", "Lying flat", "Tumbling" });
					if (p.render == P::Render::Stretched) ImGui::DragFloat("Stretch (s)", &p.stretch, 0.001f, 0.0f, 2.0f, "%.3f");
					const std::string shown = p.sprite.empty() ? "(plain square)" : p.sprite;
					if (ImGui::BeginCombo("Image", shown.c_str(), ImGuiComboFlags_HeightLarge)) {
						if (ImGui::Selectable("(plain square)", p.sprite.empty())) p.sprite.clear();
						for (const std::string& image : sprites) {
							if (ImGui::Selectable(image.c_str(), image == p.sprite)) {
								p.sprite = image;
								const bool sheet = image.find("_sheet") != std::string::npos;
								p.columns = sheet ? 4 : 1;
								p.rows = sheet ? 4 : 1;
							}
						}
						ImGui::EndCombo();
					}
					ImGui::SetItemTooltip("Its alpha is its shape; *_sheet images are 4 x 4 flipbooks");
					int grid[2] = { p.columns, p.rows };
					if (ImGui::DragInt2("Flipbook (cols, rows)", grid, 0.05f, 1, 16)) {
						p.columns = std::clamp(grid[0], 1, 16);
						p.rows = std::clamp(grid[1], 1, 16);
					}
					if (p.columns * p.rows > 1) {
						EnumCombo("Frames", p.flipbook, { "Over its life", "A random one", "Looping" });
						ImGui::DragFloat(p.flipbook == P::Flipbook::Loop ? "Frames per s" : "Times through", &p.flipbookSpeed, 0.02f, 0.0f, 120.0f, "%.2f");
					}
					ImGui::Checkbox("Soft alpha", &p.softAlpha);
					ImGui::SetItemTooltip("Its transparency blends (smoke, glows); off: cut out where alpha is under 0.3 (crisp, cheaper)");
					ImGui::SameLine();
					ImGui::Checkbox("Casts shadows", &p.castShadows);
				}
				// --- Collision ---
				if (section("Collision")) {
					EnumCombo("On the ground", p.collision, { "Passes through", "Bounces", "Dies", "Sticks (and fades)" });
					if (p.collision == P::Collision::Bounce) ImGui::SliderFloat("Bounciness", &p.bounciness, 0.0f, 1.0f, "%.2f");
				}
			}

			// --- Lights ---
			if (p.effect != P::Effect::Leaves && section("Lights")) {
				ImGui::Checkbox("Light", &p.light);
				ImGui::SetItemTooltip("A point light at the emitter, as bright as it burns");
				if (p.light) {
					if (p.effect == P::Effect::Custom) ImGui::ColorEdit3("Light colour", &p.color.x);
					ImGui::DragFloat("Light intensity", &p.lightIntensity, 0.05f, 0.0f, 1000.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
				}
				if (p.effect != P::Effect::Orbs) {
					ImGui::Checkbox("Light emitting particles", &p.particleLights);
					ImGui::SetItemTooltip("The brightest particles are point lights of their own colour each frame");
					if (p.particleLights) {
						ImGui::SliderInt("Lit particles", &p.litParticles, 1, 64);
						ImGui::DragFloat("Particle light", &p.particleLightIntensity, 0.02f, 0.0f, 100.0f, "%.2f");
					}
				}
			}
			ImGui::PopItemWidth();
			ImGui::PopID();
		}
	}
}
