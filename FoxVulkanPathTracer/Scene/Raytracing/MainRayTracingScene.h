#pragma once

#include <vector>
#include <memory>
#include <random>
#include <unordered_set>
#include <future>
#include <unordered_map>
#include <functional>

namespace Fox {

    namespace Scene {

        namespace Particles {
            struct Effect;
        }

        namespace RayTracing {

            class MainRayTracingScene : public Fox::Scene::RayTracing::RayTracingScene
            {
            public:
                MainRayTracingScene() = default;

                MainRayTracingScene(
                    VkDevice device,
                    VkPhysicalDevice physicalDevice,
                    VkQueue queue,
                    uint32_t queueFamilyIndex) : Fox::Scene::RayTracing::RayTracingScene(device, physicalDevice, queue, queueFamilyIndex) {
                    Initialize();
                }

               

                virtual ~MainRayTracingScene() {}


                virtual void Initialize() override;
                virtual void Update(float deltaTime) override;

                // Wind level of detail: trees small on screen get their wind every 2nd or 4th frame, the smallest stand
                // still. Off: every tree every frame.
                void SetWindLevelOfDetail(bool enabled) { windLevelOfDetail = enabled; }
                bool GetWindLevelOfDetail() const { return windLevelOfDetail; }
                // Trees (meshes; instances share one) last frame: blown every frame, every 2nd, every 4th, standing still
                struct WindStats { uint32_t every = 0, half = 0, quarter = 0, still = 0; };
                const WindStats& GetWindStats() const { return windStats; }

                // --- Scene content: what a scene file holds (Scenes/*.json, see SceneFile.cpp) ---

                // Types of scene content (Scene/SceneContent.h)
                using SurfaceMaterial = Fox::Scene::SurfaceMaterial;
                using SurfaceTextures = Fox::Scene::SurfaceTextures;
                using TreeLook = Fox::Scene::TreeLook;
                using Tree = Fox::Scene::Tree;
                using Entity = Fox::ECS::Entity;

                // Height fog: thickest at its base, thinning exponentially above it (Shaders/volumes.slang)
                struct Fog {
                    bool enabled = false;
                    float density = 0.02f;      // Extinction per metre at the base height
                    float falloff = 0.08f;      // Per metre: halves every ln(2) / falloff metres up
                    float baseHeight = -3.73f;  // Metres
                    glm::vec3 color{ 0.92f };   // Scattering albedo
                    float anisotropy = 0.6f;    // Forward scattering: glows around the sun
                };
                // A layer of clouds in the sky: noise drifting with the wind, lit (and shading) by the sun
                struct Clouds {
                    bool enabled = false;
                    float bottom = 250.0f;      // Metres
                    float top = 700.0f;
                    float coverage = 0.5f;      // 0..1
                    float density = 0.05f;      // Extinction per metre where densest
                    float size = 700.0f;        // Metres: the size of the noise's features
                    glm::vec3 wind{ 8.0f, 0.0f, 3.0f }; // m/s
                    float anisotropy = 0.7f;
                    float albedo = 0.98f;
                    bool shadows = true;        // Shade the ground
                };

                // Physics collision layers (Scene/Physics.h): their names and which collide with which
                struct PhysicsLayers {
                    std::array<std::string, Fox::Scene::PhysicsWorld::LAYER_COUNT> names{
                        "Default", "Ground", "Player", "Enemy", "Projectile", "Trigger", "Debris" };
                    // collides[i] bit j: layers i and j collide (kept symmetric)
                    std::array<uint32_t, Fox::Scene::PhysicsWorld::LAYER_COUNT> collides;
                    PhysicsLayers() { collides.fill(Fox::Scene::PhysicsWorld::ALL_LAYERS); }
                    std::string Name(int layer) const {
                        return layer >= 0 && layer < Fox::Scene::PhysicsWorld::LAYER_COUNT && !names[layer].empty()
                            ? names[layer] : "Layer " + std::to_string(layer);
                    }
                };

                // How the image is graded after tone mapping (Environment window > Image)
                using ImageGrade = Fox::Graphics::Vulkan::PostProcessor::Grade;

                // How the 2D UI scales with the window: its pixels are of this reference resolution, scaled by the window's
                // width (match 0), height (1) or between the two (logarithmically)
                struct UICanvas {
                    float referenceWidth = 1920.0f;
                    float referenceHeight = 1080.0f;
                    float match = 0.5f;
                    float ScaleFor(float width, float height) const {
                        const float w = std::log2(std::max(width, 1.0f) / std::max(referenceWidth, 1.0f));
                        const float h = std::log2(std::max(height, 1.0f) / std::max(referenceHeight, 1.0f));
                        return std::exp2(w + (h - w) * std::clamp(match, 0.0f, 1.0f));
                    }
                };

                // The culling grid (RayTracingScene::CullGrid, saved with the environment): cells over the XZ plane; while
                // enabled, only objects in the cells in use are in the acceleration structure. Which cells: those the
                // camera's view passes through (mode 0), or the cell the player stands in (mode 1, xz-wise: its height does
                // not matter), each with margin cells round them
                struct CullingGrid {
                    bool enabled = false;
                    int mode = 0;                // 0: the camera's view; 1: the player's cell and its neighbours
                    std::string player = "Player"; // Mode 1: the entity followed, by name (none such: the camera)
                    bool show = true;            // Its cells drawn over the ground in the editor (seen ones filled)
                    float originX = -256.0f;     // Its corner (metres)
                    float originZ = -256.0f;
                    float cellSizeX = 32.0f;     // Metres
                    float cellSizeZ = 32.0f;
                    int columns = 16;            // Cells along x
                    int rows = 16;               // Cells along z
                    float viewDistance = 300.0f; // How far along the view cells count as seen
                    int margin = 1;              // Cells around the seen ones that count too
                    bool keepOutside = true;     // Objects reaching outside the grid stay in
                    // While editing: only cells near the camera (across the XZ plane, whatever its height) keep their
                    // content, so a huge scene is as smooth to work in as a small one. The game is not affected.
                    bool editorLimit = true;
                    float editorDistance = 150.0f; // Metres from the camera to a cell's nearest point
                    bool showTimes = false;      // The frame's times (GPU, CPU, culling) written over the editor's view
                };
                // The game's own mouse pointer (Environment window > Mouse cursor): an image from Textures/ in place of the
                // system's arrow while the game plays with the pointer free (UI buttons shown, or a script frees it) and in
                // a published game. Scripts can change it (Cursor.Set) and hide it (Cursor.Visible).
                // Time of day (MainRayTracingSceneTimeOfDay.cpp): while enabled the hour places the sun (an entity's
                // directional light, "Sun" or the first one) on its path across the sky and colours it, a moon lights the
                // night instead, and the sky (the environment map) darkens and turns blue after sunset, warm at dawn and dusk
                struct TimeOfDay {
                    bool enabled = false;
                    float hour = 10.0f;              // 0..24
                    float dayLength = 1200.0f;       // Seconds of game time for a whole day (0: the hour stays)
                    bool runInEditor = false;        // Time passes in edit mode too (otherwise only while playing)
                    float latitude = 45.0f;          // Degrees: how high the sun climbs
                    int dayOfYear = 100;             // 1..365: the season (longer days in summer, north of the equator)
                    float north = 0.0f;              // Degrees about +y: where north is (0: towards -z, the sun rises at +x)
                    std::string sun = "Sun";         // The entity whose directional light is the sun (else the first one)
                    float sunIntensity = 18.0f;      // The sun's irradiance high in the sky
                    glm::vec3 sunColor{ 1.0f, 0.95f, 0.88f };
                    float moonIntensity = 0.35f;     // Moonlight's irradiance (0: no moon)
                    glm::vec3 moonColor{ 0.55f, 0.68f, 1.0f };
                    float nightSky = 0.03f;          // The sky's brightness at night, of its daytime brightness
                    glm::vec3 nightTint{ 0.35f, 0.48f, 1.0f };   // The night sky's colour
                    glm::vec3 twilightTint{ 1.0f, 0.62f, 0.42f }; // The sky's colour about sunrise and sunset
                    float nightExposure = 1.5f;      // Stops brighter the image is made at night, so it stays readable (still darker)
                };
                // What the time of day makes of the light now
                struct DaylightState {
                    float sunElevation = 90.0f;      // Degrees above the horizon (negative: below)
                    float sunAzimuth = 0.0f;         // Degrees from north towards east
                    float daylight = 1.0f;           // 0 at night .. 1 by day
                    float skyScale = 1.0f;           // The environment map's brightness
                    glm::vec3 skyTint{ 1.0f };
                    float exposureOffset = 0.0f;     // EV added to the image's exposure
                    bool moon = false;               // The light is the moon's
                };

                struct MouseCursor {
                    std::string image;            // Empty: the system's arrow
                    int hotspotX = 0;             // The pixel of the image that points (from its top left corner)
                    int hotspotY = 0;
                    float size = 32.0f;           // Pixels, its longer side (the image is scaled to it)
                    bool scaleWithUI = true;      // Scaled with the UI like the rest of it (size is then at the UI canvas's resolution)
                };
                struct Environment {
                    bool ground = true;
                    bool terrain = false; // A terrain (GetTerrain) instead of the flat ground plane
                    float groundHeight = -3.73f;
                    SurfaceMaterial groundMaterial{ glm::vec3(0.07f, 0.07f, 0.08f), 0.12f };
                    Fog fog;
                    Clouds clouds;
                    PhysicsLayers layers;
                    ImageGrade image;
                    UICanvas ui;
                    // One wind for every tree: degrees, where it blows to, from +x towards +z. The trees' own wind settings
                    // (Trees window) give its speed, gusts and how they respond.
                    float windDirection = 19.3f;
                    CullingGrid cullingGrid;
                    MouseCursor cursor;
                    TimeOfDay timeOfDay;
                    // The sky: an equirectangular HDR image lighting the scene from every direction, and how bright it is
                    std::string environmentMap = "Textures/environment_map.hdr";
                    float environmentIntensity = 1.0f;
                };

                // The sun a new scene starts with (an entity with a directional LightComponent)
                struct Sun {
                    glm::vec3 direction{ 0.876f, 0.22f, 0.479f }; // Towards the sun
                    glm::vec3 color{ 1.0f, 0.58f, 0.30f };
                    float intensity = 18.0f;                       // Irradiance = colour * intensity
                    float angularRadius = 1.2f;                    // Degrees
                };
                // A root entity "Sun" in the graph with a directional light shining from direction
                static Entity CreateSun(Fox::Scene::SceneGraph& graph, const Sun& sun = Sun{});
                // The rotation that turns an entity's light to shine from this direction (towards the light)
                static glm::quat RotationTowards(const glm::vec3& towardsLight);

                struct CameraPose {
                    glm::vec3 position{ 29.0f, -2.6f, 17.0f };
                    glm::vec3 target{ 4.0f, -0.6f, -3.0f };
                };

                static constexpr const char* DEFAULT_SCENE_FILE = "Scenes/default.json";

                Environment& GetEnvironment() { return environment; }
                // The GPU's milliseconds in a section of the frame ("": all of it), set by the renderer (scripts' Profiler)
                std::function<float(const std::string&)> gpuTime;
                // The renderer's settings for scripts (Graphics, ScriptApi.h GraphicsControl), set by it
                std::function<float(int action, float value)> graphicsControl;
                std::chrono::steady_clock::time_point escapeAsked{}; // When a script last asked about the Escape key
                std::function<float(const std::string& scene, int quality, int resolution, int part)> sceneMemory;
                // The texture quality changed (TextureManager::SetSizeLimit): baked materials are baked again, and textures
                // short of it read again from their files, in place. The device must be idle. Returns how many were read
                int ApplyTextureLimit();
                // It shows more than a sky: something the texture quality changes
                bool HasTexturedWorld();
                // Set by the renderer: bytes of the GPU's own memory free now (VK_EXT_memory_budget), -1 when unknown
                std::function<int64_t()> videoMemoryFree;
                // Camera paths (saved with the scene) and the camera's flight
                Fox::Scene::CameraManager& GetCameraManager() { return cameraManager; }

                // --- Cutscenes (Scene/Cutscene.h, saved with the scene; MainRayTracingSceneCutscene.cpp) ---
                // Played while the game plays: one at a time; playing another ends the one playing
                std::vector<Fox::Scene::Cutscene>& GetCutscenes() { return cutscenes; }
                int FindCutscene(const std::string& name) const;
                bool PlayCutscene(int index);                    // False: no such cutscene, or the game is not playing
                void StopCutscene();                             // Ends it where it is
                void SkipCutscene();                             // To its end: what is left happens at once
                void PauseCutscene(bool paused) { cutscenePlayer.paused = paused; }
                bool IsCutscenePlaying() const { return cutscenePlayer.index >= 0; }
                bool IsCutscenePaused() const { return cutscenePlayer.paused; }
                int GetPlayingCutsceneIndex() const { return cutscenePlayer.index; }
                std::string GetPlayingCutscene() const;
                float GetCutsceneTime() const { return cutscenePlayer.time; }
                void SeekCutscene(float time) { cutscenePlayer.time = std::max(time, 0.0f); }
                // What the camera looks through while one plays (false: none plays, or it has no camera keys)
                bool GetCutsceneView(Fox::Scene::Cutscene::View& view);
                // A cutscene's camera at a time (the editor's preview)
                bool CutsceneViewAt(int index, float time, Fox::Scene::Cutscene::View& view);
                // Drawn over the image: letterbox bars (fraction of the screen each), black (0..1), the subtitle
                struct CutsceneOverlay {
                    bool playing = false, hideUI = false, skippable = false;
                    float letterbox = 0.0f, fade = 0.0f;
                    std::string speaker, text;
                };
                CutsceneOverlay GetCutsceneOverlay() const;

                // --- Terrain: in place of the ground plane while environment.terrain is on (see Editor/TerrainEditor) ---
                Fox::Scene::Terrain& GetTerrain() { return terrain; }
                bool IsTerrainPlaced() const { return terrainPlaced; }
                // The layers changed (textures, tiling, tint, ...) or the blend softness: their materials are replaced
                // in place, without a rebuild
                void ApplyTerrainLayers();
                // Sends what the brushes changed to the GPU; once per frame. strokeEnded: the terrain's acceleration
                // structure is built anew (during a stroke it is only refitted)
                void ApplyTerrainEdits(bool strokeEnded);
                // A layer's height map for baking it into the ground (TerrainBrush::bakeDisplacement): averaged down to
                // about half the height grid's spacing, so the relief a grid can hold is kept and the finer detail (which
                // would only alias) is left to the shading. nullptr: the layer has no height map (or it cannot be read).
                std::shared_ptr<const Fox::Scene::GrayImage> GetTerrainLayerHeight(int layer);
                // Any height map the same way, repeating every tiling metres (a terrain path's relief)
                std::shared_ptr<const Fox::Scene::GrayImage> GetTerrainHeightMap(const std::string& file, float tiling);
                // A terrain path's relief map when it is displaced: its own image or else its layer's height map (nullptr: none)
                std::shared_ptr<const Fox::Scene::GrayImage> GetTerrainPathDisplacement(const Fox::Scene::TerrainPathComponent& path);
                // The terrain's detail patches and the surfaces showing them (spares included), for the Terrain window
                int GetTerrainDetailSurfaceCount() const { return static_cast<int>(detailSurfaces.size()); }
                // Whether a terrain grid of this many heights along a side fits in the GPU memory free now: built, each
                // triangle takes about TERRAIN_BYTES_PER_TRIANGLE (vertices, indices, its acceleration structure), and
                // half as much again while it is built. Past it the build runs out and the GPU is lost (4097 x 4097 on an
                // 8 GB GPU). why: how much it needs and has, when it does not fit. Unknown free memory: true.
                static constexpr int64_t TERRAIN_BYTES_PER_TRIANGLE = 160;
                bool TerrainResolutionFits(int resolution, std::string& why) const;
                // The same for this many more triangles (refining a patch); what: named in why
                bool TerrainTrianglesFit(int64_t extraTriangles, const std::string& what, std::string& why) const;
                // The terrain's mesh patches placed (Terrain::MeshPatchCount when it was placed)
                int GetTerrainMeshPatchCount() const { return static_cast<int>(terrainPatchSurfaces.size()); }
                // The culling grid over the terrain: a cell per mesh patch (the whole terrain when it is one mesh) and a
                // ring of cells round it, enabled
                void FitCullingGridToTerrain();
                // Height of the ground under a point: the terrain where there is terrain, otherwise the ground plane
                float GetGroundHeightAt(float x, float z) const;

                // --- Entities: the scene graph (Scene/SceneGraph.h). Entities with a MeshComponent are rendered. ---

                Fox::Scene::SceneGraph& GetSceneGraph() { return graph; }

                // --- As JSON (SceneFile.cpp; the MCP server's tools): parts of the scene as its file writes them ---
                // Components by their key in the file ("transform", "mesh", "light", "physics", "script", ...)
                static std::vector<std::string> GetComponentKeys();
                std::string GetComponentsJson(Entity entity);    // { "transform": {...}, "mesh": {...}, ... }
                // Gives the entity the component read from value (replacing the one it has); the scene is rebuilt
                bool SetComponentJson(Entity entity, const std::string& key, const std::string& value, std::string& error);
                bool RemoveComponentJson(Entity entity, const std::string& key, std::string& error);
                // A new component's fields: every one, with its default
                static std::string GetDefaultComponentJson(const std::string& key, std::string& error);
                // "environment", "cameraPaths", "cutscenes"
                std::string GetSectionJson(const std::string& section, std::string& error);
                bool SetSectionJson(const std::string& section, const std::string& value, std::string& error);

                // New entities with a mesh (under parent, or a root), named after what they are
                Entity AddModel(const std::string& file, bool displacement, const glm::vec3& position, Entity parent = {});
                Entity AddSphereObject(const glm::vec3& position, float radius, const SurfaceMaterial& material, Entity parent = {});
                // A cube, plane, cylinder or cone (or sphere) of its default size ("Cube 3"), its material given
                Entity AddShapeObject(MeshComponent::Type type, const glm::vec3& position, const SurfaceMaterial& material, Entity parent = {});
                // A shape's default size (a 1 m cube, a 4 x 4 m plane, ...) and material
                static void SetShapeDefaults(MeshComponent& mesh);
                // A new tree standing on the ground at position (copying another's settings if given)
                Entity AddTree(const glm::vec3& position, const Tree* copyOf = nullptr, Entity parent = {});
                Entity CreateEmpty(const std::string& name, Entity parent = {});

                // Destroys the entity and everything under it; meshes among them leave the scene
                void DestroyEntity(Entity entity);
                // A copy of the entity and everything under it (trees are generated anew)
                // instanceTrees: trees under it stay the same trees (instances: one geometry, edited together)
                Entity DuplicateEntity(Entity entity, bool instanceTrees = false);

                // A new entity with a light of this type at position (a directional light shines straight down)
                Entity AddLight(Fox::Scene::LightComponent::Type type, const glm::vec3& position, Entity parent = {});
                // Gives the entity a light of this type (with defaults), or takes it away (dark right away). The scene
                // rebuilds once to make room for it; changes to a light afterwards need no rebuild.
                Fox::Scene::LightComponent& AddLightComponent(Entity entity, Fox::Scene::LightComponent::Type type);
                void RemoveLightComponent(Entity entity);

                // Gives the entity a mesh of this type (with defaults), or takes it away (hidden right away)
                Fox::Scene::MeshComponent& AddMeshComponent(Entity entity, Fox::Scene::MeshComponent::Type type);
                void RemoveMeshComponent(Entity entity);

                // A MeshComponent was added, removed or now shows something else (type, file, sphere): the scene
                // rebuilds what it needs to. previous: its type before, if it had one.
                void MeshChanged(const Fox::Scene::MeshComponent* now, const Fox::Scene::MeshComponent::Type* previous);

                // The entity rendered as a ray tracing scene object; null for the ground, terrain or nothing
                Entity GetEntityOfObject(int object) const;

                // --- Water (WaterComponent, Scene/WaterSimulation.h) ---

                // A new entity with water, centred at position (its height is the water level)
                Entity AddWater(const glm::vec3& position, Entity parent = {});
                // The look of a water entity changed (colour, clarity, roughness): no rebuild
                void WaterLookChanged(Entity entity);
                // A click in edit mode: splashes the water it lands on (with splashing on); false if it hits none
                bool SplashWater(const glm::vec3& origin, const glm::vec3& direction);
                void RecordSimulations(VkCommandBuffer cmd, uint32_t frameSlot) override;

                // --- Play mode (F5): the game runs on a copy of the scene ---
                // Play starts the game systems (physics, agents, growing trees) on game time, which can be paused,
                // stepped a frame at a time and sped up or slowed down. Stopping puts the scene back as it was when
                // play started: entities created, destroyed, moved or changed while it played (by the game or by
                // hand) come back as they were. Saving while it plays saves the scene as it was.
                struct GameClock {
                    bool paused = false;
                    float timeScale = 1.0f;
                    int stepFrames = 0;    // Paused: frames still to step
                    double time = 0.0;     // Game seconds since play started
                    uint64_t frame = 0;    // Game frames since play started
                    float delta = 0.0f;    // This frame's step of game time
                };
                static constexpr float MAX_GAME_STEP = 0.1f; // Seconds: a long frame (a hitch, a breakpoint) counts as this
                static constexpr float STEP_FRAME = 1.0f / 60.0f;

                // The light the time of day makes now (environment.timeOfDay; while it is off: daytime, as the scene is)
                const DaylightState& GetDaylight() const { return daylight; }
                // The time of day's light at an hour: the direction towards the light (sun or moon), its colour and irradiance
                static DaylightState ComputeDaylight(const TimeOfDay& settings, glm::vec3& towardsLight, glm::vec3& color, float& intensity);

                bool StartPlay(std::string& error);
                // restore: put the scene back as it was when play started (false: keep it as it is now)
                void StopPlay(bool restore = true);
                bool IsPlaying() const { return physicsPlaying; }
                const GameClock& GetClock() const { return clock; }
                void SetPaused(bool paused) { clock.paused = paused; clock.stepFrames = 0; }
                void SetTimeScale(float scale) { clock.timeScale = glm::clamp(scale, 0.0f, 16.0f); }
                // Paused: advance one frame of STEP_FRAME (pauses if it was not)
                void StepFrame() { clock.paused = true; clock.stepFrames++; }
                // Seconds of animation (game time while playing): drifting clouds, smoke, water ripples
                float GetAnimationTime() const { return time; }
                // The entity the game looks through: the enabled CameraComponent of highest priority (null: none)
                Entity FindGameCamera() const;
                // A new entity with a CameraComponent, looking from position along forward
                Entity AddGameCamera(const glm::vec3& position, const glm::vec3& forward, float fovDegrees);

                // --- Audio (SoundComponent, Audio/AudioEngine.h) ---
                Fox::Audio::AudioEngine* GetAudio() { return audio && audio->IsReady() ? audio.get() : nullptr; }
                // The entity's sound component plays (music: as the background music), or stops
                bool PlayEntitySound(Entity entity);
                void StopEntitySound(Entity entity, float fadeSeconds = 0.0f);
                bool IsEntitySoundPlaying(Entity entity) const;
                // Where sounds are heard from (the renderer: the camera, every frame)
                void SetListener(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up);
                // The sound files in Sounds/
                std::vector<std::string> ListSounds() const;

                // --- Prefabs (PrefabComponent): entity trees saved in Prefabs/*.prefab.json, placed many times ---
                static constexpr const char* PREFAB_FOLDER = "Prefabs";
                // Saves the entity and everything under it as a new prefab (file receives its path) and makes the
                // entity an instance of it
                bool CreatePrefab(Entity root, const std::string& name, std::string& file, std::string& error);
                // A new instance of a prefab at position (under parent, or a root)
                Entity InstantiatePrefab(const std::string& file, const glm::vec3& position, Entity parent, std::string& error);
                // The instance the entity belongs to: itself or its nearest ancestor with a PrefabComponent (null: none)
                Entity PrefabRootOf(Entity entity) const;
                // What the instance changes from its prefab, by key (see PrefabComponent), as JSON text
                std::map<std::string, std::string> GetPrefabOverrides(Entity root);
                // The instance as it is becomes the prefab; every other instance updates, keeping its own overrides
                bool ApplyPrefab(Entity root, std::string& error);
                // Back to the prefab: one override (key), or all of them (empty key)
                bool RevertPrefab(Entity root, const std::string& key, std::string& error);
                // No longer an instance: what is under it stays, as ordinary entities
                void UnpackPrefab(Entity root);
                // The prefab files (Prefabs/*.prefab.json), and how many instances of one the scene has
                std::vector<std::string> ListPrefabs() const;
                size_t CountPrefabInstances(const std::string& file) const;

                // --- Scripts (ScriptComponent): C# in Scripts/*.cs, run while the game plays (Scripting/ScriptHost.h) ---
                // Off (null) when .NET or the scripting host is not there
                Fox::Scripting::ScriptHost* GetScripts() { return scripts && scripts->IsReady() ? scripts.get() : nullptr; }
                const std::string& GetScriptsError() const { return scriptsError; }
                // What the keyboard and mouse do this frame, for the scripts (the renderer fills it every frame)
                struct ScriptInput {
                    uint8_t keys[512] = {};
                    uint8_t previousKeys[512] = {};
                    uint8_t buttons[3] = {};
                    uint8_t previousButtons[3] = {};
                    glm::vec2 mouseDelta{ 0.0f };
                    glm::vec2 mousePosition{ 0.0f };
                    glm::vec2 displaySize{ 1.0f };   // Pixels: what mousePosition is of
                    bool pointerFree = false;        // A script keeps the mouse pointer free (to click the world) while playing
                    // A script's own mouse cursor (Cursor.Set) in place of the scene's (environment.cursor), and the pointer
                    // hidden (Cursor.Visible = false); both undone when play stops
                    bool cursorSet = false;
                    std::string cursorImage;         // Empty (with cursorSet): the system's arrow
                    int cursorHotspotX = 0;
                    int cursorHotspotY = 0;
                    bool cursorHidden = false;
                    // A script's zoom blur (Screen.ZoomBlur, ZoomBlurCenter) in place of the scene's (environment.image);
                    // undone when play stops. Below 0: the scene's
                    float zoomBlur = -1.0f;
                    bool zoomBlurCenterSet = false;
                    glm::vec2 zoomBlurCenter{ 0.5f };  // 0..1 of the screen from the top left
                    // A script's screen view (Screen.View: 0 the image, 1 world normals, 2 view normals) in place of the
                    // editor's (Render > View); undone when play stops. Below 0: the editor's
                    int view = -1;
                    // A script's tone mapping (Screen.ToneMapper: PostProcessor::ToneMapper) in place of the scene's
                    // (environment.image); undone when play stops. Below 0: the scene's
                    int toneMapper = -1;
                };
                ScriptInput& GetScriptInput() { return scriptInput; }
                // Named actions and axes for the scripts (Settings/Input.json; the Input Actions window edits them)
                Fox::Input::InputActions& GetInputActions() { return inputActions; }
                bool SaveInputActions(std::string& error) const { return inputActions.Save(Fox::Input::InputActions::FILE, error); }

                // --- Physics (PhysicsComponent, Scene/Physics.h): Play (F5) ---
                // Entities with a PhysicsComponent become rigid bodies on the ground or terrain; dynamic ones fall,
                // collide and float in water, and their transforms follow. Stopping puts every entity back where it was.
                bool StartPhysics(std::string& error);
                void StopPhysics();
                bool IsPhysicsPlaying() const { return physicsPlaying; }
                size_t GetPhysicsBodyCount() const { return playingBodies.size(); }
                // New entities with a dynamic body: a ball (a sphere mesh) and a box (Models/box.glb, a metre across)
                Entity AddPhysicsBall(const glm::vec3& position);
                Entity AddPhysicsCrate(const glm::vec3& position);

                // --- Destruction (DestructibleComponent, Scene/Fracture.h) ---
                enum class DestructiblePreset { Wall, Pillar, Crate, GlassPane };
                Entity AddDestructible(const glm::vec3& position, DestructiblePreset preset = DestructiblePreset::Wall);
                // While playing: strain to the entity's pieces around a world point (amount at the point, falling off to
                // nothing at radius). Returns how many pieces broke off.
                int DamageDestructible(Entity entity, const glm::vec3& point, float amount, float radius);
                // While playing: damage to every destructible around the point, and every dynamic body within radius
                // thrown away from it (speed m/s at the centre, falling off). Returns the pieces broken off.
                int Explode(const glm::vec3& point, float radius, float damage, float speed);
                // Every piece off (chunks flying together) / whole again where it stands
                int BreakDestructible(Entity entity);
                bool RepairDestructible(Entity entity);
                struct DestructibleState {
                    int pieces = 0;   // In all
                    int broken = 0;   // Broken off (and not yet gone)
                    int clusters = 0; // Rigid bodies its pieces are in now
                    bool intact = true;
                };
                bool GetDestructibleState(Entity entity, DestructibleState& state) const;
                size_t GetDestructionBodyCount() const { return destructionBodies.size(); }

                // --- Skeletal animation (AnimatorComponent, Animation/SkeletalAnimation.h) ---
                // Models whose .glb has a skin are placed as skinned meshes (the GPU deforms them, their structures
                // refitted); an AnimatorComponent on the entity poses them from its clips.
                bool IsRigged(Entity entity) const { return rigged.count(entity) > 0; }
                struct AnimatorState {
                    bool rigged = false;
                    size_t joints = 0;
                    std::string clip;             // Playing (or held at its end); empty: the rest pose
                    float time = 0.0f, duration = 0.0f;
                    bool playing = false, paused = false;
                    std::vector<std::string> clips; // The names of its clips (empty name: did not load)
                    std::string state;            // The state machine's state (empty: none, or it waits for a script)
                };
                bool GetAnimatorState(Entity entity, AnimatorState& state) const;
                // A clip of the entity's Animator by name (or by file); fade < 0: its default; loop -1: the clip's own,
                // 0 once, 1 repeat. False: no such clip.
                bool PlayAnimation(Entity entity, const std::string& clip, float fade = -1.0f, int loop = -1, float startTime = 0.0f);
                void StopAnimation(Entity entity, float fade = -1.0f);
                void PauseAnimation(Entity entity, bool paused);
                void SeekAnimation(Entity entity, float time);
                // The state machine's parameters (Animator.SetFloat / SetBool / SetTrigger): false: no such Animator
                bool SetAnimatorParameter(Entity entity, const std::string& name, float value);
                float GetAnimatorParameter(Entity entity, const std::string& name) const;
                // Into a state at once (fade < 0: the Animator's fade); resumes a state machine a script's clip paused
                bool PlayAnimatorState(Entity entity, const std::string& state, float fade = -1.0f);
                // A joint's world matrix as it is posed now (attach things to hands); false: no such joint
                bool GetJointTransform(Entity entity, const std::string& joint, glm::mat4& world) const;
                std::vector<std::string> GetJointNames(Entity entity) const;
                // Morph targets of the entity's model (empty: none) and their weights as they are now
                std::vector<std::string> GetMorphTargetNames(Entity entity) const;
                float GetMorphWeight(Entity entity, const std::string& target) const;

                // --- Faces (FaceComponent, MainRayTracingSceneFace.cpp) ---
                // The entity's face, added (with the defaults for its model's targets) if it has none; nullptr: no such entity
                Fox::Scene::FaceComponent* EnsureFace(Entity entity);
                // Shows an expression (by name, any case; empty: Neutral) at weight, blended over blendTime seconds
                // (< 0: the face's). False: no such expression
                bool SetFaceExpression(Entity entity, const std::string& expression, float weight = 1.0f, float blendTime = -1.0f);
                // Says a line: the mouth moves through its visemes, over duration seconds (0: at the face's speech rate).
                // False: nothing to say
                bool FaceSay(Entity entity, const std::string& text, float duration = 0.0f, float intensity = 1.0f);
                void FaceStopTalking(Entity entity);
                bool FaceIsTalking(Entity entity) const;
                // The eyes turn to yaw (+: to its left) and pitch (+: up), degrees from straight ahead
                bool SetFaceGaze(Entity entity, float yaw, float pitch);
                // The eyes follow an entity (by name; its face's eyes if it has one), "Camera": the view; empty: the gaze
                bool SetFaceLookAt(Entity entity, const std::string& target);
                // New entity: a rigged model with an Animator playing the given clips
                Entity AddAnimatedModel(const std::string& file, const std::vector<std::string>& clips, const glm::vec3& position);

                // --- Navigation (NavAgentComponent, Scene/Navigation.h) ---
                // Agents walk to their targets while the scene plays (F5, with physics), on paths found with A* over
                // the ground: around meshes in the way, slopes too steep and water too deep. In edit mode their
                // paths are planned (and shown) as they are moved.
                // The way for the agent from one point to another (status says how it went)
                // grid: receives the grid it was planned on (where obstacles, slopes and water block it)
                // background: when there is no way near by, the whole terrain is searched on another thread instead of
                // now, and this receives that search (null: not needed)
                Fox::Scene::NavigationGrid::Result FindPath(Entity agent, const glm::vec3& from, const glm::vec3& to, std::string& status,
                    std::shared_ptr<const Fox::Scene::NavigationGrid>* grid = nullptr,
                    std::shared_ptr<Fox::Scene::NavigationSearch>* background = nullptr);
                // Sends the agent to a point on the ground (it plans its way at once)
                void SetNavTarget(Entity agent, const glm::vec3& target);
                // Every agent plans again (obstacles or the ground changed)
                void InvalidatePaths();
                // A new agent: a ball with a nose, facing +z
                Entity AddNavAgent(const glm::vec3& position);
                // Where a ray from the camera meets the ground (terrain or ground plane)
                bool RaycastGround(const glm::vec3& origin, const glm::vec3& direction, glm::vec3& hit) const;

                // --- Volumetrics: fog and clouds (Environment), smoke (VolumeComponent) ---
                // Fills the path tracer's media settings; returns how many smoke volumes there were (only the
                // first MAX_VOLUMES are used)
                size_t FillVolumeConstants(Fox::Graphics::Vulkan::CameraUBO& constants) const;
                // A new entity with a smoke volume at position
                Entity AddSmoke(const glm::vec3& position, bool glowing = false);
                // An entity scattering grass around position (ClutterComponent)
                Entity AddClutter(const glm::vec3& position);
                // A flock leader above position (FlockComponent) flying a loop around it (PathFollowerComponent)
                Entity AddFlock(const glm::vec3& position);
                // Behaviour trees: the name of a node type; a tree file (BehaviorTrees/*.bt.json) read or written;
                // scripts' access (action 0 set value, 1 get value, 2 enable, 3 enabled?, 4 restart, 5 is action name running)
                static const char* BehaviorTypeName(int type);
                static void ResetBehavior(Fox::Scene::BehaviorNode& node); // Its running state (and its children's) cleared
                static bool LoadBehaviorTree(const std::string& file, Fox::Scene::BehaviorNode& root, std::string& problem);
                static bool SaveBehaviorTree(const std::string& file, const Fox::Scene::BehaviorNode& root, std::string& problem);
                float BehaviorControl(Entity entity, int action, const std::string& name, float value);
                // An entity emitting an effect (ParticleComponent)
                Entity AddParticles(const glm::vec3& position, Fox::Scene::ParticleComponent::Effect effect);
                // A particle effect (Scene/Particles/ParticleEffects.h) at position: one entity, or a root with an emitter
                // entity each (at their offsets); returns the root
                Entity AddParticleEffect(const Fox::Scene::Particles::Effect& effect, const glm::vec3& position);
                // The effect an entity and its descendants make (their emitters, at their offsets from it)
                Fox::Scene::Particles::Effect GetParticleEffect(Entity entity) const;
                // How many of an emitter's particles are alive
                size_t CountParticles(Entity entity) const;
                // An entity of cloth (ClothComponent): a curtain, a flag, a sheet or a net
                Entity AddCloth(const glm::vec3& position, Fox::Scene::ClothComponent::Kind kind);
                // The mouse and cloth (edit mode and play mode): take hold of the cloth under the ray and pull it (Drag
                // with each new ray, Release to let go), or cut it there. True when the ray met a cloth.
                bool GrabCloth(const glm::vec3& origin, const glm::vec3& direction);
                void DragCloth(const glm::vec3& origin, const glm::vec3& direction);
                void ReleaseCloth();
                bool IsHoldingCloth() const { return !clothHeld.IsNull(); }
                // A stroke: each call cuts along from where the last one of the stroke did (none yet: just there)
                bool CutCloth(const glm::vec3& origin, const glm::vec3& direction);
                void EndClothCut() { clothCutStroke = false; }
                // Text (TextComponent) and the UI's sprites (SpriteComponent)
                Entity AddText(const glm::vec3& position, Fox::Scene::TextComponent::Space space, Fox::Scene::TextComponent::Style style,
                    bool billboard = false, const std::string& font = "", Entity parent = {});
                Entity AddSprite(Entity parent = {}, bool panel = false);
                // A UI in the world (UICanvasComponent) with a panel and a text in it
                Entity AddWorldCanvas(const glm::vec3& position, bool billboard);

                // The camera this frame (set before the frame's update): billboards turn to it, the screen's 3D text is
                // held in front of it (UpdateViewObjects)
                void SetViewCamera(const glm::vec3& position, const glm::vec3& forward, const glm::vec3& up, float fovY, float aspect);
                void UpdateViewObjects(); // Also decides what the culling grid keeps in the acceleration structure
                // The grid's cells around the scene's objects (entities with a mesh), cellSize metres each, plus a cell of room
                void FitCullingGrid(float cellSize);
                // Mode 1 of the culling grid: whether its player entity was found in the last frame (else the camera stood in)
                bool IsCullingPlayerFound() const { return cullingPlayerFound; }

                // Whether a placed mesh moved, appeared or disappeared since the last call (for the denoisers)
                bool TakeObjectsChanged() {
                    const bool changed = objectsChanged;
                    objectsChanged = false;
                    return changed;
                }

                // Entities with a tree mesh, in hierarchy order, and their trees
                std::vector<Entity> GetTreeEntities() const;
                Tree* GetTree(Entity entity);
                // How many entities show this tree (its instances)
                size_t CountUsers(const Tree* tree) const;
                // A new entity showing an existing tree (an instance of it), standing at position
                // rebuild false: the scene is not told yet (MarkStructureChanged / MarkTreesChanged later, e.g. once a
                // paint stroke ends, so the scene rebuilds once for many)
                Entity AddTreeInstance(const std::shared_ptr<Tree>& tree, const Fox::Scene::Transform& transform, const std::string& name,
                    Entity parent = {}, bool rebuild = true);
                Entity AddModelInstance(const std::string& file, bool displacement, const Fox::Scene::Transform& transform, const std::string& name,
                    Entity parent = {}, bool rebuild = true);
                // A model's lowest point in its own space (loads the model if it is not loaded yet; 0 if it cannot be)
                float GetModelBottom(const std::string& file, bool displacement, const Fox::Graphics::Geometry::SurfaceDetail& detail = {});
                // Writes a model's or shape's surface detail into a new model file (Models/Baked/<name>.glb in the project)
                // and makes the entity use it, without detail of its own: the relief is then part of the model, loads
                // at once and can be detailed again. False with error set if it cannot be.
                bool BakeSurfaceDetail(Entity entity, std::string& file, std::string& error);

                // Models, spheres and the environment changed: everything is rebuilt (RebuildScene)
                void MarkStructureChanged() { structureChanged = true; }
                // A decal above position, projecting down onto what is under it
                Entity AddDecal(const glm::vec3& position, const std::string& image = "Textures/decals/scorch.png");
                // The decals of the scene's entities to the shaders (textures loaded as their files change), each frame
                void SyncDecals();
                // An area light's panel, into the scene being built
                void PlaceAreaLight(Entity entity, LightComponent& light);
                // A model's mesh placed at once, without a rebuild, when the scene has its mesh (see AddLivePlacement)
                bool PlaceLive(Entity entity, MeshComponent& mesh);
                bool HasStructureChanged() const { return structureChanged; }

                // Rebuilds the whole scene from its content: models (loaded once, then reused), spheres, ground,
                // sun and trees. Call with the device idle; the scene's GPU resources are all new afterwards.
                // Models that fail to load are left out and reported in error (returns false).
                bool RebuildScene(std::string& error);

                // An empty scene (default environment, the sun, no objects)
                void ClearContent();

                // Saves the content, where objects are now (gizmos included) and the camera
                bool SaveToFile(const std::string& path, const CameraPose& camera, std::string& error);
                // Replaces the content with a file's (RebuildScene shows it); camera receives the saved view
                bool LoadFromFile(const std::string& path, CameraPose& camera, std::string& error);

                // The scene file the content is from (Scenes/....json; empty: a new scene). While the game plays: the
                // scene it is in now.
                const std::string& GetScenePath() const { return scenePath; }
                // Saved to another file (while the game plays: that of the scene being edited)
                void SetScenePath(const std::string& path);
                // All that a scene file holds but the camera, as text: whether two are the same tells whether the scene
                // has changes not saved yet
                std::string ContentText();
                static bool SameContent(const std::string& a, const std::string& b);

                // --- Switching scenes while the game plays (MainRayTracingSceneSwitch.cpp) ---
                // A script asks for another scene: the screen fades out, the renderer switches between two frames
                // (IsSceneSwitchDue: SwitchScene, a rebuild, FinishSceneSwitch), and it fades in again. Stopping play
                // puts the scene being edited back, whichever one the game is in.
                struct SceneRequest {
                    std::string file;
                    std::string at;           // An entity of the new scene the first kept entity is placed at
                    bool keep = false;        // The scene left waits as it is, to continue when the game is back in it
                    float fade = 0.5f;        // Seconds, out and in again
                    std::string text;         // On the black screen while it loads
                    std::string picture;      // An image over the whole screen instead of the black ("": none)
                };
                bool RequestScene(const SceneRequest& request, std::string& error);
                bool IsSwitchingScene() const { return sceneSwitch.phase != SceneSwitch::Phase::None && sceneSwitch.phase != SceneSwitch::Phase::FadeIn; }
                bool IsSceneSwitchDue() const { return physicsPlaying && sceneSwitch.phase == SceneSwitch::Phase::Due; }
                // False: the new scene cannot be loaded, the game stays in this one
                bool SwitchScene(const CameraPose& camera, std::string& error);
                void FinishSceneSwitch();
                // The black over the screen (0..1) and the text on it
                float GetSceneFade(std::string& text) const;
                // The picture shown in place of the black ("": none)
                const std::string& GetScenePicture() const { return sceneSwitch.request.picture; }
                // An entity (and all under it) that comes along to the next scene, its scripts running on
                void KeepEntity(Entity entity, bool keep);
                bool IsEntityKept(Entity entity) const;
                bool IsSceneWaiting(const std::string& file) const;
                void ForgetScene(const std::string& file);
                // A scene as scripts name it ("level2"): Scenes/level2.json
                static std::string SceneFileOf(const std::string& name);
                // An entity as the scripts know it: one kept through a switch is another entity now, with the same id
                uint64_t ScriptId(Entity entity) const;
                Entity FromScriptId(uint64_t id) const;

                // A camera pose to apply, after the scene file it came from was loaded
                bool TakePendingCamera(CameraPose& camera) {
                    if (!hasPendingCamera) return false;
                    camera = pendingCamera;
                    hasPendingCamera = false;
                    return true;
                }

                // --- Trees: generated, placed and changed while the scene renders (see Editor/TreeEditor) ---

                // Changes take effect with ApplyTreeChanges, which the renderer calls with the device idle
                void MarkTreesChanged() { treesChanged = true; }
                bool HaveTreesChanged() const { return treesChanged; }
                // Regenerates the trees marked for it and rebuilds the trees on the GPU. Returns false with error
                // set when they do not fit (the previous trees stay).
                bool ApplyTreeChanges(std::string& error);

                float GetGroundHeight() const;
                Fox::Scene::TextureLibrary& GetTextureLibrary() { return *textureLibrary; }
                // Node materials (Scene/Materials): edits to them, and to Material components, show the next frame
                Fox::Scene::Materials::MaterialLibrary& GetMaterialLibrary() { return *materialLibrary; }
                // The material slots of an entity's model (1 for a sphere; 0 for anything else)
                size_t GetMaterialSlotCount(Entity entity);
                // Puts a material file on an entity's model or sphere through its Material component: on every slot
                // (slot < 0) or on one. An empty file gives the slot its own material back. False, with the reason,
                // when the entity takes no materials or the file cannot be read.
                bool AssignMaterialFile(Entity entity, const std::string& file, int slot, std::string& error);
                // The entity, or its nearest ancestor, that takes node materials (a model or a sphere); null if none
                Entity FindMaterialTarget(Entity entity);
                // World space box around what an entity and everything under it draws. Without geometry: a small box
                // around its position (false only for an invalid entity).
                bool GetEntityBounds(Entity entity, glm::vec3& boundsMin, glm::vec3& boundsMax) const;

            private:
                Fox::Scene::SceneGraph graph;
                std::vector<Entity> objectEntities; // By ray tracing scene object

                // Moves and shows / hides the placed meshes as their entities are now
                void SyncMeshes();
                // Water: drops (rain and wind gusts) and a rebuild once moved water has come to rest
                void UpdateWater(float dt);
                // How often it needs its update: whether this frame's camera sees it, and how far away it is
                Fox::Scene::WaterComponent::Pace WaterPace(Fox::Scene::WaterComponent& water) const;
                // Clutter (ClutterComponent): scattered with the rebuild; turned, swayed and followed every frame
                void PlaceClutter(const std::vector<Entity>& entities, std::string& problems);
                void UpdateClutter(float dt);
                // Flocks (FlockComponent): their copies made with the rebuild; steered as boids every frame
                // (MainRayTracingSceneFlocks.cpp). Path followers (PathFollowerComponent): moved along their splines while playing
                void PlaceFlocks(const std::vector<Entity>& entities, std::string& problems);
                void UpdateFlocks(float dt);
                void UpdatePathFollowers(float dt);
                // Behaviour trees (BehaviorTreeComponent): NPCs act while playing (MainRayTracingSceneBehavior.cpp)
                void UpdateBehaviorTrees(float dt);
                Entity FlockLeader(Entity entity, const Fox::Scene::FlockComponent& flock) const;
                static void MakeBird(const glm::vec3& color, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices, std::vector<uint32_t>& indices,
                    Fox::Graphics::Vulkan::Material& material);
                // Particles (ParticleComponent): their surfaces and lights made with the rebuild; simulated every frame
                void PlaceParticles(const std::vector<Entity>& entities, std::string& problems);
                void UpdateParticles(float dt);
                void SimulateParticles(Entity entity, Fox::Scene::ParticleComponent& emitter, float dt);
                // Custom emitters (MainRayTracingSceneParticles.cpp)
                void SimulateCustomParticles(Entity entity, Fox::Scene::ParticleComponent& emitter, float dt);
                bool MakeCustomParticleMaterial(const Fox::Scene::ParticleComponent& emitter, Fox::Graphics::Vulkan::Material& material, std::string& problem);
                // What a custom emitter's material is made from (another: it is placed again)
                static std::string CustomParticleLook(const Fox::Scene::ParticleComponent& emitter);
                // An emitter's material (its effect's look); false, with the problem, when it cannot be made
                bool MakeParticleMaterial(const Fox::Scene::ParticleComponent& emitter, Fox::Graphics::Vulkan::Material& material, std::string& problem);
                // Emitters that turn up between rebuilds (Effects.Spawn, the editor's effects, one switched on or given
                // another look): each rebuild reserves spare particle surfaces of a few sizes and dark lights, and such
                // an emitter takes them at once instead of the whole scene being rebuilt for it (a hitch of seconds in
                // a big scene). One that fits none (rain; leaves and custom emitters casting shadows) still rebuilds.
                // Switched off or destroyed, an emitter is out of sight at once and hands its surface and lights back.
                struct ParticleSlot {
                    size_t surface = SIZE_MAX;
                    uint32_t capacity = 0;     // Particles it has room for
                    bool used = false;
                    Entity owner{};
                    std::vector<size_t> lights; // Taken from the spare lights by its emitter
                };
                std::vector<ParticleSlot> particleSlots;
                std::vector<size_t> spareParticleLights;
                uint32_t extraParticleSlots = 0; // Grows when the spares ran out: more of them with the next rebuild
                void ReserveParticleSlots();
                // Places the emitter on its own surface or a spare one, with spare lights; false: needs the rebuild
                bool PlaceParticlesLive(Entity entity, Fox::Scene::ParticleComponent& emitter);
                // Out of sight: its surface emptied and its lights dark, both handed back; the emitter unplaced
                void ReleaseParticles(Entity entity, Fox::Scene::ParticleComponent& emitter);
                void ClearParticleSurface(size_t surface, uint32_t capacity);
                bool OwnsParticleSurface(Entity entity, const Fox::Scene::ParticleComponent& emitter) const;
                int ParticleSlotOf(size_t surface) const;
                // Fire's volumetric flames, after the smoke volumes (count used so far); returns the count
                uint32_t FillFlameVolumes(Fox::Graphics::Vulkan::CameraUBO& constants, uint32_t count, size_t& found) const;
                // Cloth (ClothComponent): its surface made with the rebuild; simulated every frame
                void PlaceCloths(const std::vector<Entity>& entities, std::string& problems);
                void UpdateCloths(float dt);
                Fox::Graphics::Vulkan::Material ClothMaterial(const Fox::Scene::ClothComponent& cloth, std::string& problem);
                static std::string ClothKey(const Fox::Scene::ClothComponent& cloth);
                Entity clothHeld{};
                bool clothCutStroke = false;
                glm::vec3 clothCutOrigin{ 0.0f }, clothCutDirection{ 0.0f, 0.0f, -1.0f };
                std::unordered_map<uint64_t, glm::vec3> clothColliderPositions; // Where each collider was the last frame
                // A surface's material: colour and roughness, and with an albedo image whatever maps lie beside it (by name)
                Fox::Graphics::Vulkan::Material MaterialWithMaps(Fox::Graphics::Vulkan::Material material, const std::string& albedo, std::string& problem);

                // Destruction (MainRayTracingSceneDestruction.cpp): pieces placed with the rebuild (two objects each:
                // outside and inside), clusters of them as bodies while playing
                struct DestructionCluster {
                    std::vector<int> pieces;
                    uint32_t body = 0xffffffffu;
                    bool fixed = false;  // Static: on an anchor
                    bool single = false; // A lone piece: debris, it breaks no further
                    bool gone = false;
                    float age = 0.0f;    // Seconds since it broke off
                    float fade = 0.0f;   // 0..1 shrinking away (debris past its lifetime)
                    glm::vec3 position{ 0.0f }, previousPosition{ 0.0f };
                    glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f }, previousRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
                    bool hasStates = false;
                    bool moved = true;   // Its pieces need placing
                };
                struct PlayingDestructible {
                    Entity entity;
                    std::shared_ptr<Fox::Scene::Fracture> fracture;
                    glm::vec3 scale{ 1.0f };
                    std::string shapeKey;          // Its pieces' hulls in the shape cache
                    std::vector<float> damage;     // Per piece
                    std::vector<int> clusterOf;    // Per piece: its cluster (-1: gone)
                    std::vector<char> released;    // Per piece: it has broken off
                    std::vector<DestructionCluster> clusters;
                    int broken = 0;                // Pieces broken off and still there
                    void CountBroken() {
                        broken = 0;
                        for (size_t i = 0; i < released.size(); i++) broken += released[i] && clusterOf[i] >= 0 ? 1 : 0;
                    }
                    bool intact = true;
                    size_t placedRebuild = 0;      // The rebuild its objects were last placed for
                };
                std::vector<PlayingDestructible> destructibles;
                std::unordered_map<uint32_t, std::pair<size_t, size_t>> destructionBodies; // Body: (destructible, cluster)
                struct BreakEvent {
                    Entity entity;
                    glm::vec3 point{ 0.0f };
                    int pieces = 0;
                };
                std::vector<BreakEvent> breakEvents; // For the scripts (OnBreak), after the contacts
                std::mt19937 destructionRandom{ 7u };
                void PlaceDestructibles(const std::vector<Entity>& entities, std::string& problems);
                // Edit mode: pieces follow their entity, a change of shape or looks rebuilds; playing: drawn as their clusters are
                void SyncDestructibles();
                void UpdateDestructionMembers();          // Destructibles join and leave the play (before stepping)
                void DestructionBeforeStep();             // Each physics step: the states drawn between
                void UpdateDestruction(float dt);         // After stepping: where the clusters are, debris fading
                void DestructionContacts(const std::vector<Fox::Scene::PhysicsWorld::ContactEvent>& events);
                void DispatchBreaks();
                void StopDestruction();
                PlayingDestructible* FindDestructible(Entity entity);
                const PlayingDestructible* FindDestructible(Entity entity) const;
                bool StartDestructible(Entity entity, Fox::Scene::DestructibleComponent& component);
                void RemoveDestructible(size_t index);
                uint32_t AddClusterBody(size_t index, DestructionCluster& cluster, const glm::vec3& position, const glm::quat& rotation);
                // Pieces broken off: they leave their clusters (flying from point), and the clusters split where they no longer connect
                void ReleasePieces(size_t index, const std::vector<int>& pieces, const glm::vec3& point);
                int DamagePieces(size_t index, const glm::vec3& point, float amount, float radius);

                // Skeletal animation (MainRayTracingSceneAnimation.cpp): a rig per model file (its skinned mesh, built
                // once), the entities placed with one, and their Animators posed every frame
                struct Rig {
                    Fox::Graphics::Geometry::SkinnedMesh mesh;           // One joint more than the skeleton: static parts
                    std::shared_ptr<const Fox::Animation::Skeleton> skeleton;
                };
                std::map<std::string, std::shared_ptr<Rig>> rigs;        // By model file
                struct RiggedPlacement {
                    size_t skinnedMesh = 0;
                    std::shared_ptr<Rig> rig;
                    std::vector<glm::mat4> jointModel;                   // Model space, as last posed
                    std::vector<glm::mat4> skin;
                    bool posed = false;                                  // Given its joints since it was placed
                    Fox::Animation::Pose ikPose;                         // The Animator's pose with the IK applied
                    bool ikApplied = false;                              // Last posed with IK (without: pose it again)
                    // Morph targets: their weights as given to the GPU, and the waves' clock and random cycle lengths
                    std::vector<float> morphWeights;
                    float morphTime = 0.0f;
                    std::vector<float> morphCycleStart, morphCycleLength;
                };
                void UpdateMorphs(float dt);
                // A face's weights on top of wanted (parallel to targets); false: it has none on
                bool ApplyFace(Entity entity, const RiggedPlacement& placement, const std::vector<std::string>& targets,
                    std::vector<float>& wanted, float dt);
                // A face's eyes: their place (bind pose) and joint, from the vertices its eye targets move
                void FindFaceEyes(Fox::Scene::FaceComponent& face, const RiggedPlacement& placement);
                std::unordered_map<Entity, RiggedPlacement> rigged;
                bool animatorsPlaying = false;
                std::shared_ptr<Rig> RigOf(const std::string& file, const Fox::Graphics::Geometry::Vulkan::Mesh& model);
                // With the rebuild: false when it is not rigged (or could not be placed so: then placed as it is)
                bool PlaceRigged(Entity entity, const std::string& file, const Fox::Graphics::Geometry::Vulkan::Mesh& model,
                    const glm::mat4& world, const std::string& name, std::string& problems,
                    const std::vector<Fox::Graphics::Vulkan::Material>* overrides = nullptr);
                void UpdateAnimators(float dt);
                // Inverse kinematics (MainRayTracingSceneIK.cpp): on the pose an Animator gave, each frame
                bool IKActive(Entity entity, const Fox::Scene::IKComponent& ik) const;
                void SolveIK(Entity entity, RiggedPlacement& placement, Fox::Scene::IKComponent& ik, Fox::Animation::Pose& pose, float dt);
                // A target's world position (and rotation); false: it is not there (no such entity or joint)
                bool ResolveIKTarget(Entity self, Fox::Scene::IKTarget& target, const glm::mat4& selfWorld, Fox::Animation::PoseEditor& editor,
                    glm::vec3& position, glm::quat* rotation);
                Entity FindNamedEntity(const std::string& name, Entity& found, std::string& foundName) const;
                // The culling grid's player (mode 1), looked up by name
                Entity cullingPlayer;
                std::string cullingPlayerName;
                bool cullingPlayerFound = false;
                // The ground under a point (physics bodies while playing, else the terrain): straight down from origin
                bool CastIKGround(Entity self, const glm::vec3& origin, float length, glm::vec3& hit, glm::vec3& normal) const;
                bool ikMovedEntities = false;                            // A held weapon was moved this frame

                // Foliage pushed aside (FoliageComponent, MainRayTracingSceneFoliage.cpp): what pushes, gathered once a
                // frame from the moving physics bodies (a capsule each: from a to b, radius)
                struct FoliagePusher {
                    Entity entity;
                    glm::vec3 a{ 0.0f }, b{ 0.0f };
                    float radius = 0.0f;
                };
                std::vector<FoliagePusher> foliagePushers;
                void CollectFoliagePushers();
                // Rigged foliage: its branches bent on their springs (pose: the pose to bend). True while it moves.
                bool PushFoliageBranches(Entity entity, RiggedPlacement& placement, Fox::Scene::FoliageComponent& foliage,
                    Fox::Animation::Pose& pose, float dt);
                // Clutter: the copies' tilt springs; tilts receives each copy to rebuild this frame and its tilt (world
                // space axis times angle; zero: back upright)
                void PushFoliageCopies(Entity entity, Fox::Scene::ClutterComponent& clutter, Fox::Scene::FoliageComponent& foliage,
                    float dt, std::vector<std::pair<uint32_t, glm::vec3>>& tilts);
                // A tree's (or anything's) instance standing at base, height tall: its tilt spring, stepped (world axis times angle)
                glm::vec3 PushFoliageInstance(Fox::Scene::FoliageComponent& foliage, size_t instance, const glm::vec3& base,
                    const glm::vec3& up, float height, float dt);
                bool WalksThroughFoliage(Entity entity) const;
                void LoadAnimatorClips(Fox::Scene::AnimatorComponent& animator);
                // The index of a clip of the animator, by name or file; -1 if none
                static int FindClip(const Fox::Scene::AnimatorComponent& animator, const std::string& clip);
                // The state machine's frame: parameters, transitions, the blend's weights (MainRayTracingSceneAnimation.cpp)
                void UpdateAnimatorStateMachine(Entity entity, Fox::Scene::AnimatorComponent& animator, float dt);
                void EnterAnimatorState(Fox::Scene::AnimatorComponent& animator, int state, float fade);
                void PoseRigged(RiggedPlacement& placement, const Fox::Animation::Pose* pose);
                // Orbs: the slots kept for orbs (the rest are motes)
                static size_t OrbSlots(const Fox::Scene::ParticleComponent& emitter) {
                    return std::max<size_t>(1, emitter.particles.size() / 4);
                }
                // Water surfaces' rectangles and levels (leaves float on them, clutter keeps out of them)
                struct Pond { glm::vec3 centre; glm::vec2 half; };
                std::vector<Pond> ponds;
                float particleTime = 0.0f;
                float wetness = 0.0f;  // Rain soaking the scene: 0..1, rising while it rains, drying after
                float rainNow = 0.0f;  // How hard it rains now: 0..1 (of a full rain emitter)
            public:
                // How wet the scene is (the shaders darken and gloss surfaces by it)
                float GetWetness() const { return wetness; }
            private:
                // Text: its geometry made with the rebuild; its object following its entity (or the camera)
                void PlaceTexts(const std::vector<Entity>& entities, std::string& problems);
                void PlaceCanvases(const std::vector<Entity>& entities);
                static std::string CanvasKey(const Fox::Scene::UICanvasComponent& canvas);
                void UpdateTexts();
                static std::string TextKey(const Fox::Scene::TextComponent& text);
                struct ViewCamera {
                    glm::vec3 position{ 0.0f }, forward{ 0.0f, 0.0f, -1.0f }, up{ 0.0f, 1.0f, 0.0f };
                    float fovY = 1.0f, aspect = 1.5f;
                } viewCamera;
                static constexpr float SCREEN_TEXT_DISTANCE = 0.25f; // Metres in front of the camera the screen's 3D text is held
                static void MakeGrassTuft(const Fox::Scene::ClutterComponent& clutter, std::vector<Fox::Graphics::Vulkan::Vertex>& vertices,
                    std::vector<uint32_t>& indices);
                bool windLevelOfDetail = true;
                WindStats windStats;
                uint32_t windFrame = 0;
                void PlaceWater(Entity entity, Fox::Scene::WaterComponent& water);
                struct PendingWater {
                    Entity entity;
                    std::vector<float> bed, depth;
                    Fox::Scene::WaterSimulation::Grid grid;
                    uint32_t droplets = 0;
                };
                std::vector<PendingWater> pendingWater; // Placed, simulations made after Build

                std::unique_ptr<Fox::Audio::AudioEngine> audio;
                void UpdateAudio();

                // Prefabs: loaded files (kept until they change on disk; their trees shared by all instances)
                struct PrefabAsset {
                    std::string entities;    // JSON list, as in a scene file
                    std::string treeAssets;  // JSON list
                    std::vector<std::shared_ptr<Tree>> trees;
                    std::filesystem::file_time_type written{};
                };
                std::map<std::string, std::shared_ptr<PrefabAsset>> prefabs;
                std::shared_ptr<PrefabAsset> LoadPrefab(const std::string& file, std::string& error);
                bool SavePrefabFile(Entity root, const std::string& file, std::string& error);
                // Fills an instance (in graph, which may not be the scene's yet): its components and what is under it
                bool InstantiateInto(Fox::Scene::SceneGraph& target, Entity root, int depth, std::string& error);
                // Every instance in the graph whose ancestors are not instances (they fill their own)
                void InstantiateAll(Fox::Scene::SceneGraph& target);
                // Empties an instance and fills it again from its prefab with these overrides
                void RebuildPrefabInstance(Entity root, const std::map<std::string, std::string>& overrides);
                // Every instance's overrides from how it is now (before the scene is saved)
                void RefreshPrefabOverrides();

                // Scripts: the host, and which running script belongs to which entity
                friend struct ScriptBindings;
                std::unique_ptr<Fox::Scripting::ScriptHost> scripts;
                std::string scriptsError;
                ScriptInput scriptInput;
                Fox::Input::InputActions inputActions;
                std::unordered_map<int64_t, Entity> runningScripts;
                void InitializeScripts();
                void UpdateScripts(float step); // Starts scripts added since, stops removed ones, runs them
                void StopScripts();

                // Play mode: the clock, and the scene as it was when play started
                GameClock clock;
                float AdvanceClock(float realDelta);
                struct PlaySnapshot {
                    std::string entities, treeAssets;           // The entities as saved (JSON)
                    std::vector<std::shared_ptr<Tree>> trees;   // The trees they refer to, by asset id
                    Environment environment;
                    std::vector<Entity> order;                  // Every entity, depth first
                    std::vector<std::pair<size_t, std::string>> hidden; // Hidden in the editor: where in order, and its name
                    size_t rebuilds = 0;
                    // The game went to another scene: what else of this one has to come back
                    bool switched = false;
                    Fox::Scene::Terrain terrain;
                    std::vector<Fox::Scene::CameraPath> paths;
                    int activePath = 0;
                    std::vector<Fox::Scene::Cutscene> cutscenes;
                    std::string scenePath;
                    // Put component values back in place (apply), or check that they still fit (the same entities
                    // with the same components): the quick way back, without a rebuild
                    std::vector<std::function<bool(bool apply)>> restores;
                };
                std::unique_ptr<PlaySnapshot> playScene;
                size_t rebuildCount = 0;
                void TakePlaySnapshot();
                void RestorePlaySnapshot();
                std::optional<CullingGrid> playCullingGrid; // The scene's own, while a script's settings are in its place

                // All of a scene: read from a file, or one that waits for the game to come back
                struct SceneContents {
                    Fox::Scene::SceneGraph graph;
                    Environment environment;
                    Fox::Scene::Terrain terrain;
                    std::vector<Fox::Scene::CameraPath> paths;
                    int activePath = 0;
                    std::vector<Fox::Scene::Cutscene> cutscenes;
                    CameraPose camera;
                    // Of one that waits: its running scripts, and the mouse as they had it
                    std::unordered_map<int64_t, Entity> scripts;
                    ScriptInput input;
                };
                bool ReadSceneFile(const std::string& path, SceneContents& contents, std::string& error);
                void ReplaceContents(SceneContents&& contents);
                void ReplaceTerrain(Fox::Scene::Terrain&& newTerrain);

                std::string scenePath;
                struct SceneSwitch {
                    enum class Phase { None, FadeOut, Hold, Due, FadeIn };
                    Phase phase = Phase::None;
                    SceneRequest request;
                    float fade = 0.0f;                  // How black the screen is
                    int frames = 0;                     // Black frames shown
                    bool resumed = false;               // The scene waited
                    std::unordered_set<Entity> carried; // Entities that came along
                };
                SceneSwitch sceneSwitch;
                std::vector<Entity> keptEntities;                     // Come along to the next scene
                std::map<std::string, SceneContents> waitingScenes;   // By file, lower case
                std::unordered_map<uint64_t, Entity> carriedEntities; // By the id scripts know them by
                std::unordered_map<Entity, uint64_t> carriedIds;
                void UpdateSceneSwitch(float dt);
                std::vector<Entity> KeptRoots() const;
                void StopSceneSwitching(); // Play stopped

                // Physics while it plays: the bodies of the entities, and where every entity was before it started
                std::unique_ptr<Fox::Scene::PhysicsWorld> physics;
                bool physicsPlaying = false;
                struct PlayingBody {
                    Entity entity;
                    uint32_t body = 0;
                    Fox::Scene::PhysicsComponent::Motion motion = Fox::Scene::PhysicsComponent::Motion::Dynamic;
                    glm::vec3 scale{ 1.0f };
                    bool floats = true;
                    float buoyancy = 1.0f;   // Water's density over the body's
                    float waterDrag = 0.5f;
                    float extent = 0.5f;     // Half its horizontal size, metres
                    bool inWater = false;
                    float wakeTimer = 0.0f;
                    glm::mat4 written{ 1.0f }; // The world matrix physics last gave it (anything else: it was moved by hand)
                    // Its last two physics steps' states: drawn between them (physics steps at 60 Hz, frames come at
                    // their own rate: drawn where the last step left it, a ball would move unevenly, 1 or 2 steps a frame)
                    glm::vec3 previousPosition{ 0.0f }, currentPosition{ 0.0f };
                    glm::quat previousRotation{ 1.0f, 0.0f, 0.0f, 0.0f }, currentRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
                    bool hasStates = false;
                };
                std::vector<PlayingBody> playingBodies;
                std::vector<std::pair<Entity, Fox::Scene::Transform>> playSnapshot;
                bool DescribeBody(Entity entity, const Fox::Scene::PhysicsComponent& component, Fox::Scene::PhysicsWorld::BodyDesc& desc);
                // A body for the entity's component, playing from now; false if its shape could not be made
                bool AddPlayingBody(Entity entity, Fox::Scene::PhysicsComponent& component);
                // It has a destructible switched on: that makes its bodies (a Physics component on it is left out)
                bool Breaks(Entity entity) const {
                    const auto* d = graph.GetRegistry().TryGet<Fox::Scene::DestructibleComponent>(entity);
                    return d && d->enabled;
                }
                std::unordered_set<Entity> failedBodies; // Not tried again while it plays
                void UpdatePhysics(float dt);
                // Contacts and triggers that began or ended this frame, to the entities' scripts
                void DispatchContacts(const std::vector<Fox::Scene::PhysicsWorld::ContactEvent>& events);
                // Agents: plans their paths, and walks them while playing
                void UpdateNavigation(float dt);
                void StartNavigation();
                // A model's triangles (without displacement) with its glTF nodes' transforms applied, as the renderer
                // places them: obstacles for navigation, shapes for physics. Kept by file; null when it cannot be loaded.
                struct ModelShape {
                    std::vector<glm::vec3> positions;
                    std::vector<uint32_t> indices;
                    glm::vec3 low{ 0.0f }, high{ 0.0f };
                };
                std::map<std::string, std::shared_ptr<ModelShape>> modelShapes;
                const ModelShape* ModelShapeOf(const std::string& file);
                // An enabled agent or part of one (they move: not obstacles)
                bool IsNavAgentPart(Entity entity) const;
                // What an obstacle fills, seen from above: for every cell of a navigation grid the heights it is at. Kept
                // from plan to plan, and for every agent (whatever its height and step), until the obstacle moves.
                struct NavFootprint {
                    struct Span {
                        int column, row; // Cells from the grid's origin
                        float low, high; // Metres, in the world
                    };
                    glm::mat4 world{ 0.0f };          // Where it was, and what it was
                    glm::vec4 dimensions{ 0.0f };
                    const ModelShape* shape = nullptr;
                    glm::vec3 low{ 0.0f }, high{ 0.0f };
                    std::vector<Span> spans;
                    bool made = false;                // spans is up to date (made when a path first comes near)
                    bool rough = false;               // spans is its bounding box: small, and moving all the time
                    int moves = 0;
                    double movedAt = 0.0;             // navClock
                };
                std::map<float, std::unordered_map<Entity, NavFootprint>> navFootprints; // By cell size
                std::map<float, std::vector<float>> navHeights; // The terrain's height at every cell, by cell size
                glm::vec2 navOrigin{ 0.0f };                    // Where the cells of navFootprints count from
                double navClock = 0.0;
                std::vector<std::future<void>> navSearches;     // Running (NavigationSearch::Run)
                void MakeNavSpans(const MeshComponent& mesh, NavFootprint& footprint, float cell, const glm::ivec2& first, const glm::ivec2& last);
                // The cells from first (counted from navOrigin), with their heights and what blocks an agent there:
                // obstacles and deep water, not yet grown by its radius
                std::shared_ptr<Fox::Scene::NavigationGrid> BuildNavigationGrid(Entity agent, const Fox::Scene::NavAgentComponent& settings,
                    bool onTerrain, const glm::ivec2& first, int columns, int rows, float cell, size_t& obstacles);
                uint64_t obstacleGeneration = 0; // Counts the frames obstacles moved in
                bool meshesMoved = false;        // Set by SyncMeshes: obstacles may be elsewhere
                bool pathsStale = false;         // Edit mode: agents plan again once things stop moving
                float meshesQuietFor = 0.0f;
                float frameTime = 0.0f;
                float waterMovedFor = -1.0f;            // Seconds since water was last moved (-1: not moving)
                std::mt19937 waterRandom{ 4242u };
                // The placed lights as their entities are now
                void SyncLights();
                // Moves the hour on (step: seconds) and lights the scene by it (MainRayTracingSceneTimeOfDay.cpp)
                void UpdateTimeOfDay(float step);
                DaylightState daylight;
                // The sun as it was before the time of day took it over: put back when it is turned off
                struct SunBefore { bool taken = false; Entity entity{}; glm::vec3 color{ 1.0f }; float intensity = 0.0f; glm::quat rotation{ 1.0f, 0.0f, 0.0f, 0.0f }; };
                SunBefore sunBefore;
                bool objectsChanged = false;
                // Meshes whose object is no longer theirs (the objects were rebuilt without them) are not placed
                void ForgetStalePlacements();
                Environment environment;
                Fox::Scene::CameraManager cameraManager;
                std::vector<Fox::Scene::Cutscene> cutscenes;
                struct CutscenePlayer {
                    int index = -1;
                    float time = 0.0f;
                    bool paused = false;
                    bool wasPlaying = false;
                    std::vector<size_t> order;   // Its events by time
                    size_t nextEvent = 0;
                    struct Glide { Entity entity; Fox::Scene::Transform from, to; float start, duration; };
                    std::vector<Glide> glides;
                    struct Subtitle { std::string speaker, text; float until = 0.0f; } subtitle;
                    float afterFade = 0.0f, afterFadeLength = 0.0f; // Back from black after it
                    std::unordered_map<std::string, Entity> entities; // Found by name
                } cutscenePlayer;
                void UpdateCutscene(float dt);
                void EndCutscene(bool skipped);
                void FireCutsceneEvent(const Fox::Scene::Cutscene& cutscene, const Fox::Scene::CutsceneEvent& event, bool skipping);
                Entity FindCutsceneEntity(const std::string& name);
                Fox::Scene::Terrain terrain;
                size_t terrainSurface = 0;
                bool terrainPlaced = false;
                // The surface of each mesh patch (Terrain::MeshPatchRange), the first is terrainSurface (with the layer
                // materials and the glow lights); refitted during a stroke: built anew when it ends
                std::vector<size_t> terrainPatchSurfaces;
                std::vector<char> terrainPatchEdited;
                // Surfaces for the terrain's detail patches (baked relief): one per patch and a few spare, so baking into
                // new ground needs no rebuild until they run out. detailSurfacePatch: the patch each shows (-1: spare).
                static constexpr int SPARE_DETAIL_SURFACES = 6;
                std::vector<size_t> detailSurfaces;
                std::vector<int> detailSurfacePatch;
                std::vector<char> detailSurfaceEdited; // Refitted during the stroke: built anew when it ends
                bool detailNeedsSurfaces = false;      // A patch found no spare: the scene is rebuilt when the stroke ends
                // Glowing ground (layers with an emissive map) as light: triangles over where it is painted, at most
                // this many (Terrain::GlowTriangles), reserved when the terrain is placed with a glowing layer
                static constexpr uint32_t TERRAIN_GLOW_LIGHTS = 8192;
                bool terrainGlowReserved = false;
                bool TerrainGlows() const;
                void UpdateTerrainGlow();
                void PlaceTerrainDetail();
                void ApplyTerrainDetail(bool strokeEnded);
                void PlaceTerrain();
                void ResetTerrain();
                Fox::Graphics::Vulkan::Material TerrainSurfaceMaterial() const;
                // TerrainSurfaceMaterial for the terrain surface whose material is at index: its layers' and the material
                // with blend maps 5-8 after it (TerrainLayerMaterials) pointed at
                Fox::Graphics::Vulkan::Material TerrainSurfaceMaterialAt(uint32_t index) const;
                std::vector<Fox::Graphics::Vulkan::Material> TerrainLayerMaterials();
                bool structureChanged = false;
                CameraPose pendingCamera;
                bool hasPendingCamera = false;

                // Loaded glTF files, by file and displacement: reused when added again or the scene rebuilds
                std::map<std::string, std::unique_ptr<Fox::Graphics::Geometry::Vulkan::Mesh>> loadedModels;
                struct ModelSource {
                    std::string file;
                    bool displacement = false;
                    Fox::Graphics::Geometry::SurfaceDetail detail;
                };
                std::map<std::string, ModelSource> modelSources; // What they were loaded from, by the same key
                std::map<std::string, float> modelBottoms; // GetModelBottom, by the same key
                Fox::Graphics::Geometry::Vulkan::Mesh& LoadModel(const std::string& file, bool displacement, const Fox::Graphics::Geometry::SurfaceDetail& detail = {});
                // Loading a scene is mostly reading and decoding images. Before a rebuild places anything, the model
                // files not loaded yet and the image files of the terrain and trees are read and decoded on all cores
                // at once; the rebuild then only uploads them (LoadModel, the texture library).
                void PrefetchAssets(const std::vector<Entity>& entities);

                bool treesChanged = false;
                std::unique_ptr<Fox::Scene::TextureLibrary> textureLibrary;

                // Node materials (MainRayTracingSceneMaterials.cpp): the entities placed with a Material component,
                // and the materials they were given, so that edits to the materials and their parameters are written
                // into the material buffer live (a change of surface kind, alpha testing or emission rebuilds)
                std::unique_ptr<Fox::Scene::Materials::MaterialLibrary> materialLibrary;
                struct MaterialUser {
                    Entity entity;
                    size_t object = 0;
                    bool rigged = false;
                    std::string key;                                         // The component's materials, as placed
                    std::vector<Fox::Graphics::Vulkan::Material> base;       // The model's own
                    std::vector<Fox::Graphics::Vulkan::Material> applied;    // As in the material buffer
                    uint64_t libraryVersion = 0;
                    std::map<std::string, glm::vec4> parameters;
                };
                std::vector<MaterialUser> materialUsers;
                // Whether a parameter of one of its materials drives its glow (its lights are then reserved: reserveGlow)
                bool GlowMayChange(const Fox::Scene::MaterialComponent& component);
                // The materials of a Material component over a model's own (base); false when none applies. variant:
                // keeps the model's geometry apart from its other placements (see RayTracingScene::AddMesh).
                static std::string MaterialOwner(Entity entity); // Whose baked textures (MaterialLibrary): an entity with parameters of its own
                bool NodeMaterials(Entity entity, Fox::Scene::MaterialComponent& component,
                    std::vector<Fox::Graphics::Vulkan::Material>& materials, uint64_t* variant, bool rigged);
                static std::string MaterialKey(const Fox::Scene::MaterialComponent& component);
                // With the rebuild: after an entity was placed (object), with the materials it was given
                void AddMaterialUser(Entity entity, const std::vector<Fox::Graphics::Vulkan::Material>& base,
                    const std::vector<Fox::Graphics::Vulkan::Material>& applied, bool rigged);
                // Each frame
                void UpdateNodeMaterials();
                float time = 0.0f;

                std::vector<Fox::Graphics::Vulkan::Material> MaterialsFor(const TreeLook& look);
                void GenerateTreeMesh(Tree& tree);

               
            };
        }
    }
}