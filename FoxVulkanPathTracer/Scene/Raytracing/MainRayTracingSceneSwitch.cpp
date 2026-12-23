// Switching scenes while the game plays (Scene.Load in scripts): the fade, the new scene in place of the old one, what
// comes along (kept entities with their running scripts) and scenes that wait for the game to come back to them.

#include "FoxRenderer.h"
#include "FoxVulkanPathTracer/Platform/GameConfig.h"

#include <algorithm>
#include <filesystem>

namespace Fox {

	namespace Scene {

		namespace RayTracing {

			namespace {
				constexpr int BLACK_FRAMES_BEFORE = 3; // Shown before loading blocks, so the screen is black (with its text) meanwhile
				constexpr int BLACK_FRAMES_AFTER = 8;  // The new scene's image settles under them
				constexpr int32_t EVENT_SCENE_CHANGED = 4;

				std::string LowerCase(std::string text) {
					std::transform(text.begin(), text.end(), text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
					return text;
				}

				// A published game's start scene is a copy of the project's: the file to read for one the scripts name
				std::string FileToRead(const std::string& scene) {
					const Fox::Platform::GameConfig& game = Fox::Platform::GetGameConfig();
					if (game.enabled && !game.sceneSource.empty() && LowerCase(scene) == LowerCase(game.sceneSource)) {
						return game.scene;
					}
					return scene;
				}
			}

			std::string MainRayTracingScene::SceneFileOf(const std::string& name) {
				std::string file = name;
				std::replace(file.begin(), file.end(), '\\', '/');
				if (file.empty()) {
					return file;
				}
				if (LowerCase(std::filesystem::path(file).extension().string()) != ".json") {
					file += ".json";
				}
				if (file.find('/') == std::string::npos) {
					file = "Scenes/" + file;
				}
				return std::filesystem::path(file).lexically_normal().generic_string();
			}

			void MainRayTracingScene::SetScenePath(const std::string& path) {
				if (physicsPlaying && playScene && playScene->switched) {
					playScene->scenePath = path;
				}
				else {
					scenePath = path;
				}
			}

			// --- Entities as the scripts know them ---

			uint64_t MainRayTracingScene::ScriptId(Entity entity) const {
				if (entity.IsNull()) {
					return 0;
				}
				if (!carriedIds.empty()) {
					if (auto found = carriedIds.find(entity); found != carriedIds.end()) {
						return found->second;
					}
				}
				return (static_cast<uint64_t>(entity.generation) << 32) | (static_cast<uint64_t>(entity.index) + 1);
			}

			MainRayTracingScene::Entity MainRayTracingScene::FromScriptId(uint64_t id) const {
				Entity entity;
				if (id == 0) {
					return entity;
				}
				if (!carriedEntities.empty()) {
					if (auto found = carriedEntities.find(id); found != carriedEntities.end()) {
						return found->second;
					}
				}
				entity.index = static_cast<uint32_t>(id & 0xffffffffu) - 1;
				entity.generation = static_cast<uint32_t>(id >> 32);
				return entity;
			}

			// --- What comes along ---

			void MainRayTracingScene::KeepEntity(Entity entity, bool keep) {
				const auto found = std::find(keptEntities.begin(), keptEntities.end(), entity);
				if (keep && found == keptEntities.end()) {
					keptEntities.push_back(entity);
				}
				else if (!keep && found != keptEntities.end()) {
					keptEntities.erase(found);
				}
			}

			bool MainRayTracingScene::IsEntityKept(Entity entity) const {
				for (Entity e = entity; graph.IsValid(e); e = graph.GetParent(e)) {
					if (std::find(keptEntities.begin(), keptEntities.end(), e) != keptEntities.end()) {
						return true;
					}
				}
				return false;
			}

			// The kept entities that are there, in the order they were kept, without those under another kept one
			std::vector<MainRayTracingScene::Entity> MainRayTracingScene::KeptRoots() const {
				std::vector<Entity> roots;
				for (Entity entity : keptEntities) {
					if (graph.IsValid(entity) && !IsEntityKept(graph.GetParent(entity))) {
						roots.push_back(entity);
					}
				}
				return roots;
			}

			bool MainRayTracingScene::IsSceneWaiting(const std::string& file) const {
				return waitingScenes.count(LowerCase(SceneFileOf(file))) != 0;
			}

			void MainRayTracingScene::ForgetScene(const std::string& file) {
				const auto found = waitingScenes.find(LowerCase(SceneFileOf(file)));
				if (found == waitingScenes.end()) {
					return;
				}
				// (Their OnStop finds their entities gone)
				if (Fox::Scripting::ScriptHost* host = GetScripts()) {
					for (const auto& [instance, entity] : found->second.scripts) {
						host->DestroyInstance(instance);
					}
				}
				waitingScenes.erase(found);
			}

			// --- Switching ---

			bool MainRayTracingScene::RequestScene(const SceneRequest& request, std::string& error) {
				if (!physicsPlaying) {
					error = "the game is not playing";
					return false;
				}
				if (sceneSwitch.phase == SceneSwitch::Phase::Hold || sceneSwitch.phase == SceneSwitch::Phase::Due) {
					return true; // One is being loaded already
				}
				SceneRequest wanted = request;
				wanted.file = SceneFileOf(request.file);
				if (wanted.file.empty() || (!IsSceneWaiting(wanted.file) && !Fox::Core::Project::Exists(FileToRead(wanted.file)))) {
					error = "there is no scene \"" + request.file + "\"";
					return false;
				}
				wanted.fade = std::clamp(request.fade, 0.0f, 10.0f);
				sceneSwitch.request = wanted;
				sceneSwitch.frames = 0;
				sceneSwitch.phase = wanted.fade > 0.0f ? SceneSwitch::Phase::FadeOut : SceneSwitch::Phase::Due;
				return true;
			}

			void MainRayTracingScene::UpdateSceneSwitch(float dt) {
				// (A long frame, as the one that reads the picture, does not skip the fade)
				const float step = sceneSwitch.request.fade > 0.0f ? std::min(dt, 0.05f) / sceneSwitch.request.fade : 1.0f;
				switch (sceneSwitch.phase) {
				case SceneSwitch::Phase::FadeOut:
					sceneSwitch.fade = std::min(sceneSwitch.fade + step, 1.0f);
					if (sceneSwitch.fade >= 1.0f) {
						sceneSwitch.phase = SceneSwitch::Phase::Hold;
						sceneSwitch.frames = 0;
					}
					break;
				case SceneSwitch::Phase::Hold:
					if (++sceneSwitch.frames >= BLACK_FRAMES_BEFORE) {
						sceneSwitch.phase = SceneSwitch::Phase::Due;
					}
					break;
				case SceneSwitch::Phase::FadeIn:
					if (sceneSwitch.fade > 0.0f && ++sceneSwitch.frames < BLACK_FRAMES_AFTER) {
						break;
					}
					sceneSwitch.fade = std::max(sceneSwitch.fade - step, 0.0f);
					if (sceneSwitch.fade <= 0.0f) {
						sceneSwitch.phase = SceneSwitch::Phase::None;
					}
					break;
				default:
					break;
				}
			}

			float MainRayTracingScene::GetSceneFade(std::string& text) const {
				const bool loading = sceneSwitch.phase == SceneSwitch::Phase::Hold || sceneSwitch.phase == SceneSwitch::Phase::Due;
				text = loading && sceneSwitch.fade >= 1.0f ? sceneSwitch.request.text : std::string();
				return sceneSwitch.phase == SceneSwitch::Phase::None ? 0.0f : sceneSwitch.fade;
			}

			bool MainRayTracingScene::SwitchScene(const CameraPose& camera, std::string& error) {
				const SceneRequest request = sceneSwitch.request;
				sceneSwitch.phase = SceneSwitch::Phase::FadeIn; // Whatever happens now
				sceneSwitch.frames = 0;
				sceneSwitch.carried.clear();

				// The new scene first: when it cannot be read, the game stays where it is
				SceneContents next;
				const auto waiting = waitingScenes.find(LowerCase(request.file));
				sceneSwitch.resumed = waiting != waitingScenes.end();
				if (sceneSwitch.resumed) {
					next = std::move(waiting->second);
					waitingScenes.erase(waiting);
				}
				else if (!ReadSceneFile(FileToRead(request.file), next, error)) {
					return false;
				}

				// The scripts of this scene stop, while everything is there (or wait with it); those that come along run on
				Fox::Scripting::ScriptHost* host = GetScripts();
				const bool keepScene = request.keep && !scenePath.empty() && LowerCase(scenePath) != LowerCase(request.file);
				SceneContents left;
				const std::unordered_map<int64_t, Entity> running = runningScripts; // OnStop may change things
				for (const auto& [instance, entity] : running) {
					if (graph.IsValid(entity) && IsEntityKept(entity)) {
						continue;
					}
					if (keepScene && graph.IsValid(entity)) {
						left.scripts[instance] = entity;
					}
					else if (host) {
						host->DestroyInstance(instance);
					}
					runningScripts.erase(instance);
				}

				// Its sounds stop (music plays on), but those of what comes along
				const std::vector<Entity> roots = KeptRoots();
				if (audio) {
					std::vector<Fox::Audio::AudioEngine::Handle> voices;
					for (Entity root : roots) {
						for (Entity entity : graph.Subtree(root)) {
							const auto* sound = graph.GetRegistry().TryGet<Fox::Scene::SoundComponent>(entity);
							if (sound && sound->voice != 0) voices.push_back(sound->voice);
						}
					}
					audio->StopSounds(voices);
				}

				// Its bodies go, everything staying where it is
				playSnapshot.clear();
				StopPhysics();

				// The scene play started in comes back when play stops
				if (playScene && !playScene->switched) {
					playScene->switched = true;
					playScene->terrain = terrain;
					playScene->terrain.blendTextures.clear(); // The GPU's: reused by the next scene
					playScene->paths = cameraManager.GetPaths();
					playScene->activePath = cameraManager.GetActivePath();
					playScene->cutscenes = cutscenes;
					playScene->scenePath = scenePath;
				}

				// What comes along, into the new scene
				graph.UpdateTransforms();
				std::vector<std::pair<Entity, Entity>> copies;
				std::vector<Entity> newRoots;
				for (Entity root : roots) {
					// An entity of its name there: it takes its place (the Player each level has, to try it out alone)
					Entity own;
					if (!sceneSwitch.resumed) {
						for (Entity entity : next.graph.DepthFirst()) {
							const bool copied = std::any_of(copies.begin(), copies.end(), [&](const auto& pair) { return pair.second == entity; });
							if (!copied && next.graph.GetName(entity) == graph.GetName(root)) {
								own = entity;
								break;
							}
						}
					}
					const Entity copy = next.graph.CopyFrom(graph, root, copies);
					if (next.graph.IsValid(own)) {
						if (next.graph.HasTransform(own) && next.graph.HasTransform(copy)) {
							Fox::Scene::Transform place = next.graph.GetWorldTransform(own);
							place.scale = next.graph.GetWorldTransform(copy).scale;
							next.graph.SetWorldTransform(copy, place);
						}
						next.graph.DestroyEntity(own);
					}
					newRoots.push_back(copy);
				}
				for (Entity root : roots) {
					graph.DestroyEntity(root);
				}
				if (!request.at.empty() && !newRoots.empty()) {
					bool found = false;
					for (Entity entity : next.graph.DepthFirst()) {
						if (next.graph.GetName(entity) == request.at && next.graph.HasTransform(entity)) {
							Fox::Scene::Transform place = next.graph.GetWorldTransform(entity);
							place.scale = next.graph.GetWorldTransform(newRoots[0]).scale;
							next.graph.SetWorldTransform(newRoots[0], place);
							found = true;
							break;
						}
					}
					if (!found) {
						std::cout << "Scene: no entity \"" << request.at << "\" to start at in " << request.file << "\n";
					}
				}

				// The scripts know them by the ids they had
				for (const auto& [before, now] : copies) {
					const uint64_t id = ScriptId(before);
					carriedIds.erase(before);
					carriedIds[now] = id;
					carriedEntities[id] = now;
					sceneSwitch.carried.insert(now);
					if (auto* scripted = next.graph.GetRegistry().TryGet<Fox::Scene::ScriptComponent>(now)) {
						for (const auto& entry : scripted->scripts) {
							if (runningScripts.count(entry.instance)) runningScripts[entry.instance] = now;
						}
					}
				}
				keptEntities = newRoots;

				// This scene waits, or is gone
				if (keepScene) {
					left.graph = std::move(graph);
					left.environment = environment;
					left.terrain = std::move(terrain);
					terrain.blendTextures = std::move(left.terrain.blendTextures);
					terrain.blendTextureResolution = left.terrain.blendTextureResolution;
					left.paths = cameraManager.GetPaths();
					left.activePath = cameraManager.GetActivePath();
					left.cutscenes = cutscenes;
					left.camera = camera;
					left.input = scriptInput;
					waitingScenes[LowerCase(scenePath)] = std::move(left);
				}

				// The mouse as a game starts with it, or as the scene's scripts had it
				const ScriptInput cursor = sceneSwitch.resumed ? next.input : ScriptInput{};
				scriptInput.pointerFree = cursor.pointerFree;
				scriptInput.cursorSet = cursor.cursorSet;
				scriptInput.cursorImage = cursor.cursorImage;
				scriptInput.cursorHotspotX = cursor.cursorHotspotX;
				scriptInput.cursorHotspotY = cursor.cursorHotspotY;
				scriptInput.cursorHidden = cursor.cursorHidden;
				scriptInput.zoomBlur = cursor.zoomBlur;
				scriptInput.zoomBlurCenterSet = cursor.zoomBlurCenterSet;
				scriptInput.zoomBlurCenter = cursor.zoomBlurCenter;
				scriptInput.view = cursor.view;
				scriptInput.toneMapper = cursor.toneMapper;

				for (const auto& [instance, entity] : next.scripts) {
					runningScripts[instance] = entity;
				}
				ReplaceContents(std::move(next));
				scenePath = request.file;
				return true;
			}

			void MainRayTracingScene::FinishSceneSwitch() {
				std::string error;
				if (!StartPhysics(error)) {
					std::cout << "Scene: " << error << "\n";
				}

				// Its sounds that play from the start (back in a scene that waited: those that go on and on)
				std::vector<Entity> starting;
				graph.GetRegistry().Each<Fox::Scene::SoundComponent>([&](Entity entity, Fox::Scene::SoundComponent& sound) {
					if (sceneSwitch.carried.count(entity)) {
						return;
					}
					sound.voice = 0;
					if (!sound.enabled || !sound.playOnStart || (sceneSwitch.resumed && !sound.loop) || !graph.IsActiveInHierarchy(entity)) {
						return;
					}
					// The music playing already plays on
					if (sound.music && audio && audio->GetMusicFile() == sound.file) {
						sound.voice = audio->GetMusic();
						return;
					}
					starting.push_back(entity);
				});
				for (Entity entity : starting) {
					PlayEntitySound(entity);
				}
				std::cout << "Scene: the game is in " << scenePath << (sceneSwitch.resumed ? " again" : "");
				if (!sceneSwitch.carried.empty()) {
					std::cout << ", " << sceneSwitch.carried.size() << " entities came along";
				}
				std::cout << "\n";
				if (Fox::Scripting::ScriptHost* host = GetScripts()) {
					host->Event(0, EVENT_SCENE_CHANGED, scenePath.c_str(), "");
				}
			}

			void MainRayTracingScene::StopSceneSwitching() {
				sceneSwitch = SceneSwitch{};
				keptEntities.clear();
				waitingScenes.clear();
				carriedEntities.clear();
				carriedIds.clear();
			}
		}
	}
}
