#pragma once

#include <string>
#include <vector>
#include <memory>
#include <map>

#include "FoxVulkanPathTracer/Scene/ECS/Entity.h"

// The components of scene entities.
//
// Every entity of a SceneGraph has a NameComponent, a HierarchyComponent and a WorldTransformComponent (kept by
// the graph), and a TransformComponent unless it was removed. The rest describe what the entity is:
//
//   TransformComponent  where it is, relative to its parent (on by default)
//   MeshComponent       it is rendered: a glTF model, a sphere or a generated tree
//   LightComponent      it gives light: a directional light (the sun), a point light or a spot light
//   WaterComponent      it is a body of water, simulated (shallow water equations) and refracting
//   PhysicsComponent    it is a rigid body (Jolt Physics, Scene/Physics.h): it falls, collides and floats in play mode
//   NavAgentComponent   it walks over the ground to a target, on a path found with A* (Scene/Navigation.h)
//   VolumeComponent     it is a volume of smoke (or glowing haze) that light scatters in (Shaders/volumes.slang)
//   CameraComponent     the game looks through it while it plays (it looks along its -Z axis)
//   ScriptComponent     C# scripts run on it while the game plays (Scripts/*.cs, see Scripting/ScriptHost.h)
//   PrefabComponent     it is an instance of a prefab (Prefabs/*.prefab.json): what is under it comes from there
//   SoundComponent      it plays a sound (in the world, from where it is) or background music (Audio/AudioEngine.h)
//   ClutterComponent    it scatters copies of a mesh over the ground around it: grass, flowers, stones (instanced)
//   PathFollowerComponent it moves along a spline through points while playing, facing where it goes
//   FlockComponent      a flock of copies (birds, fish, a herd) steered as boids after a leader (instanced)
//   BehaviorTreeComponent it acts by a behaviour tree: patrols, chases what it sees, flees, waits, animates (NPCs)
//   ParticleComponent   it emits particles: fire, magic sparks or leaves flying in the wind
//   ClothComponent      it is a piece of cloth: simulated, blown by the wind, colliding, and tearing if it may
//   TextComponent       vector text: on the screen (the game's UI) or in the world, flat, facing the camera or 3D
//   SpriteComponent     an image on the screen (the game's UI)
//   UIAnimationComponent animates the entity's UI element (sprite or screen text): steps in sequence, with easings
//   UIDraggableComponent lets the player drag the entity's UI element with the mouse
//   UIButtonComponent   makes the entity's UI element a button: hover and press feedback, plays animations on a click
//   UICanvasComponent   a UI in the world: the UI elements under it drawn onto a panel in the scene (fixed or billboard)
//   DestructibleComponent a box that breaks into pieces when hit, damaged or blown up (Chaos-style destruction)
//   AnimatorComponent   its rigged model (a skinned .glb) plays animation clips (.foxanim), cross fading between them
//   IKComponent         inverse kinematics on that pose: feet on the ground, look at, aim with a held weapon, goals
//   MorphComponent      morph target (blend shape) weights of its model, set or played by waves
//   FaceComponent       facial expressions, talking (lip sync from text) and blinking, on morph targets
//   FoliageComponent    plants that give way: physics colliders walking into it bend its branches (rigged: IK chains
//                       on springs), its clutter copies or its tree instances aside, and they spring back
//
// Adding a component type (e.g. audio):
//   1. the struct here
//   2. its inspector entry: COMPONENT_EDITORS in Editor/SceneGraphEditor.cpp
//   3. how it is saved: COMPONENT_SERIALIZERS in Scene/SceneFile.cpp
//   4. a system that acts on it (e.g. stepped from MainRayTracingScene::Update, as the mesh sync is)
namespace Fox {

	namespace Animation {
		class AnimationPlayer;
		struct AnimationClip;
	}

	namespace Scene {

		class WaterSimulation;
		class ClothSimulation;
		struct Fracture;
		class NavigationGrid;
		struct NavigationSearch;

		using Transform = Fox::Scene::RayTracing::RayTracingScene::ObjectTransform;

		// What the entity is called, and whether it (and everything under it) is in the scene at all
		struct NameComponent {
			std::string name;
			bool active = true;
			// Hidden with everything under it while editing (the eye in the Hierarchy), to see what is behind it. The game
			// shows it, and it is not saved
			bool hiddenInEditor = false;
		};

		// The scene graph: the entity's parent and its children in order
		struct HierarchyComponent {
			Fox::ECS::Entity parent;
			std::vector<Fox::ECS::Entity> children;
		};

		// Position, rotation and scale relative to the parent (to the world for a root)
		struct TransformComponent {
			Transform local;
		};

		// Where the entity is in the world: the parent's world matrix times its local transform (just the
		// parent's without a TransformComponent). Kept by SceneGraph::UpdateTransforms.
		struct WorldTransformComponent {
			glm::mat4 matrix{ 1.0f };
		};

		// The entity is rendered with this mesh
		struct MeshComponent {
			// Sphere, Cube, Plane, Cylinder and Cone are shapes (IsShape): generated, with a material of their own
			enum class Type { Model, Sphere, Tree, Cube, Plane, Cylinder, Cone };

			bool enabled = true; // Unchecked: stays in the scene, hidden (no rebuild to toggle)
			bool wireframe = false; // Its triangles' edges drawn over it (Environment > Image > Wireframe colour; no rebuild)
			// A glowing border around it in the image (OutlineRenderer; no rebuild). Scripts: Entity.SetOutline.
			glm::vec3 outlineColor{ 1.0f, 0.8f, 0.35f }; // As displayed
			float outlineStrength = 0.0f;                // 0: none, 1: full
			float outlineWidth = 20.0f;                  // Pixels the glow reaches, on a 1080 pixels high display
			Type type = Type::Model;

			// Model: a glTF file
			std::string file;          // .glb / .gltf, from the working directory
			bool displacement = false; // Relief reconstructed from its normal maps (slower to load)
			// Models and shapes: subdivided and displaced (Graphics/Geometry/Displacement.h). Baking it writes a new
			// model file with the result (MainRayTracingScene::BakeSurfaceDetail).
			Fox::Graphics::Geometry::SurfaceDetail detail;

			// Shapes, centred on the entity: a sphere's radius; a cube's size (x, y, z: a cuboid); a plane's size (x, z,
			// facing up); a cylinder's and a cone's radius and height (the cone's tip up)
			float radius = 1.0f;
			glm::vec3 size{ 1.0f };
			float height = 1.0f;
			// Texture coordinates: 0-1 across each face (stretched with the shape), or tiled: one repeat every tileSize
			// meters of its surface, so a longer wall gets more bricks instead of bigger ones (not spheres)
			bool tiled = false;
			float tileSize = 1.0f;
			SurfaceMaterial material;

			static bool IsShape(Type type) { return type != Type::Model && type != Type::Tree; }
			bool IsShape() const { return IsShape(type); }

			// Tree: generated from its settings (see Editor/TreeEditor)
			std::shared_ptr<Tree> tree;

			// Set by the scene when it is placed in the ray tracing scene
			bool placed = false;
			size_t object = 0;              // Its ray tracing scene object
			glm::mat4 placedMatrix{ 1.0f }; // The world matrix it was last given
			bool shown = true;              // The visibility it was last given

			static const char* TypeName(Type type) {
				switch (type) {
				case Type::Model: return "Model";
				case Type::Sphere: return "Sphere";
				case Type::Cube: return "Cube";
				case Type::Plane: return "Plane";
				case Type::Cylinder: return "Cylinder";
				case Type::Cone: return "Cone";
				default: return "Tree";
				}
			}
		};

		// The entity's model is rigged (its MeshComponent's .glb has a skin: an armature from Blender) and plays
		// animations: clips of its joints, each a .foxanim file (Animation/FoxAnimationFormat.md). The start clip plays
		// when the game starts (and in the editor, previewed); scripts play others (Entity.Animator), cross faded, and
		// hear the clips' events (OnAnimationEvent).
		// The Animator's state machine (MainRayTracingSceneAnimation.cpp): states that play a clip, or blend several clips
		// by a parameter (idle, walk and run by speed), and transitions between them when parameters say so, cross
		// faded. Scripts set parameters (Animator.SetFloat, SetBool, SetTrigger); the speed parameter is set by itself
		// from how fast the entity moves over the ground.
		struct AnimatorBlendClip {
			std::string clip;               // A clip's name (or file) of the Animator
			float threshold = 0.0f;         // The parameter's value where this clip plays alone
		};
		struct AnimatorState {
			std::string name;
			std::vector<AnimatorBlendClip> clips; // One: it plays; several: blended by parameter, in step (feet together)
			std::string parameter = "Speed";  // What blends several clips
			float speed = 1.0f;             // Playback rate
			bool loop = true;
			bool matchSpeed = true;         // Past the last clip's threshold the clips play faster (a run's stride keeps up)
		};
		struct AnimatorCondition {
			enum class Op { Greater = 0, Less, True, False, Trigger };
			std::string parameter;
			Op op = Op::Greater;
			float value = 0.0f;             // Greater, Less: compared with this
		};
		struct AnimatorTransition {
			std::string from;               // A state's name; empty or "*": any state (but the one it goes to)
			std::string to;
			std::vector<AnimatorCondition> conditions; // All must hold (none: only exitTime decides)
			float fade = 0.25f;             // Seconds of cross fade
			float exitTime = -1.0f;         // >= 0: only once the state has played this many of its cycles (1: through once)
		};
		struct AnimatorParameter {
			std::string name;
			float value = 0.0f;             // At the start (booleans and triggers: 0 or 1)
		};
		struct AnimatorStateMachine {
			bool enabled = false;
			std::string entry;              // The first state (empty: the first one)
			std::vector<AnimatorState> states;
			std::vector<AnimatorTransition> transitions;
			std::vector<AnimatorParameter> parameters;
			std::string speedParameter = "Speed"; // Set every frame to the entity's speed over the ground (m/s); empty: not
			float speedSmoothing = 0.12f;   // Seconds the measured speed is smoothed over

			// Kept by the scene
			struct Runtime {
				bool initialized = false;
				bool suspended = false;     // A script played a clip itself: the state machine waits (PlayState resumes it)
				int state = -1;
				std::map<std::string, float> values;
				glm::vec3 lastPosition{ 0.0f };
				bool hasLastPosition = false;
				float measuredSpeed = 0.0f;
				float speedScale = 1.0f;    // matchSpeed: the rate past the last threshold
			} runtime;
		};

		struct AnimatorComponent {
			bool enabled = true;
			std::vector<std::string> clips; // .foxanim files, from the working directory
			std::string startClip;          // A clip's name; empty: the first clip
			bool playOnStart = true;        // The start clip plays from the start; off: the rest pose until a script plays one
			bool previewInEditor = true;    // ... and in edit mode
			float speed = 1.0f;             // Playback rate (scripts may change it)
			float fade = 0.2f;              // Seconds of cross fade when a script plays a clip without saying
			AnimatorStateMachine stateMachine; // While enabled it chooses what plays (instead of the start clip)

			// Kept by the scene
			std::shared_ptr<Fox::Animation::AnimationPlayer> player;
			std::vector<std::shared_ptr<const Fox::Animation::AnimationClip>> loaded; // Per clip (null: it did not load)
			std::string loadedKey;          // The clip files loaded is of
			std::string problem;
			bool started = false;           // The start clip was started (since play began or stopped)
		};

		// Where an IK goal reaches or looks: a point in the world, or an entity (one of its joints if it is rigged),
		// offset in its frame. Scripts may bind an entity directly (entity: kept by the scene, not saved).
		struct IKTarget {
			std::string entity;             // An entity's name; empty: point is a world position
			std::string joint;              // A joint of that entity (rigged), or of this one when entity is empty and joint is set
			glm::vec3 point{ 0.0f };        // World position, or the offset in the entity's (joint's) frame

			Fox::ECS::Entity bound{};       // Set by scripts: used instead of the name while it is valid
			bool boundSet = false;
			Fox::ECS::Entity found{};       // Kept by the scene: the entity the name was found as
			std::string foundName;
		};

		// A limb of three joints: hip, knee, ankle; shoulder (upper arm), elbow, wrist
		struct IKLimb {
			std::string upper, middle, end;
		};

		// Runtime inverse kinematics on a rigged model, after its Animator's pose (Animation/InverseKinematics.h), in
		// this order: feet on the ground (the hips lowered so the lower foot reaches), the upper body aiming a held
		// weapon (or a hand) at a target with the other hand on the weapon, the head looking at a target, then any
		// goals of its own (a hand on a door handle, a tail curled round something). Each part fades in and out over
		// its blend time when it is switched or its target appears or goes.
		struct IKComponent {
			bool enabled = true;
			bool inEditor = true;           // Also in edit mode (feet, look and goals shown as they would be)
			float weight = 1.0f;            // All of it

			struct Feet {
				bool enabled = true;
				std::string hips = "Hips";
				IKLimb left{ "UpperLeg.L", "LowerLeg.L", "Foot.L" };
				IKLimb right{ "UpperLeg.R", "LowerLeg.R", "Foot.R" };
				glm::vec3 kneeForward{ 0.0f, 0.0f, 1.0f }; // Model space (rest): where knees bend when a leg is straight
				float rayAbove = 0.5f;      // Metres above a foot the ground is looked for from
				float rayBelow = 0.6f;      // ... and below it
				float maxHipsDrop = 0.4f;   // Metres the hips may come down for a foot on lower ground
				float maxFootRaise = 0.5f;  // Metres a foot may be raised for higher ground
				bool alignToSlope = true;   // Planted feet tilt with the ground under them
				float maxSlope = 35.0f;     // Degrees they tilt at most
				float plantHeight = 0.08f;  // Metres above its rest height an ankle counts as lifted (no tilt)
				float smoothing = 14.0f;    // How fast offsets follow the ground (1/s)
				float weight = 1.0f;
			} feet;

			struct LookAt {
				bool enabled = false;
				std::vector<std::string> joints{ "Neck", "Head" }; // Root first; the last one looks
				std::vector<float> shares{ 0.4f, 0.6f };           // How much of the turn each takes
				glm::vec3 forward{ 0.0f, 0.0f, 1.0f };             // Where the last joint looks in the rest pose (model space)
				IKTarget target;
				float maxAngle = 75.0f;     // Degrees from where the animation looks
				float speed = 8.0f;         // How fast it follows a moving target (1/s)
				float blendTime = 0.3f;     // Seconds to fade in or out
				float weight = 1.0f;
			} lookAt;

			struct Aim {
				bool enabled = false;
				std::vector<std::string> joints{ "Spine", "Chest", "UpperArm.R", "Hand.R" }; // Turned to aim, root first
				std::vector<float> shares{ 0.25f, 0.35f, 0.7f, 0.5f };
				std::string hand = "Hand.R";                       // The joint holding the weapon (the aim's effector)
				std::string weapon;                                // An entity held in hand (moved there each frame); empty: none
				glm::vec3 gripPosition{ 0.0f, 0.08f, 0.0f };      // The weapon's place in the hand joint's frame
				glm::vec3 gripRotation{ 0.0f };                    // ... and its turn (degrees)
				glm::vec3 axis{ 0.0f, 0.0f, 1.0f };                // The weapon's local direction it aims along (no weapon: the hand's)
				glm::vec3 muzzle{ 0.0f };                          // Where the aim starts, in the weapon's (hand's) frame
				IKTarget target;
				bool aiming = true;         // false: the weapon is held (and the support hand on it) but not aimed
				bool supportHand = false;   // The other hand holds the weapon too
				IKLimb support{ "UpperArm.L", "LowerArm.L", "Hand.L" };
				glm::vec3 supportGrip{ 0.0f, 0.0f, 0.25f };       // Where it holds it, in the weapon's frame
				glm::vec3 elbowOut{ 0.0f, -1.0f, -0.3f };          // Model space (rest): where the support elbow points
				float maxAngle = 60.0f;     // Degrees each joint turns at most
				int iterations = 6;
				float speed = 12.0f;
				float blendTime = 0.25f;
				float weight = 1.0f;
			} aim;

			// Goals of its own, by name (scripts address them)
			struct Goal {
				enum class Type { TwoBone, Chain, LookAt };
				std::string name = "Goal";
				bool enabled = true;
				Type type = Type::TwoBone;
				std::vector<std::string> joints;  // TwoBone: upper, middle, end; Chain: root .. effector; LookAt: root .. the one that looks
				IKTarget target;
				glm::vec3 pole{ 0.0f };            // TwoBone: where the middle joint bends (model space); zero: as animated
				bool matchRotation = false;        // TwoBone: the end takes the target's rotation (an entity's or joint's)
				glm::vec3 forward{ 0.0f, 0.0f, 1.0f }; // LookAt: the looking direction in the rest pose
				float maxAngle = 90.0f;            // LookAt: degrees; Chain: per joint and pass
				int iterations = 10;               // Chain
				float blendTime = 0.25f;
				float weight = 1.0f;
			};
			std::vector<Goal> goals;

			// Kept by the scene
			struct State {
				bool initialized = false;
				float footOffset[2]{ 0.0f, 0.0f };
				glm::vec3 footNormal[2]{ glm::vec3(0.0f, 1.0f, 0.0f), glm::vec3(0.0f, 1.0f, 0.0f) };
				float hipsDrop = 0.0f;
				float lookBlend = 0.0f, aimBlend = 0.0f;
				glm::vec3 lookPoint{ 0.0f }, aimPoint{ 0.0f };
				bool lookPointSet = false, aimPointSet = false;
				std::vector<float> goalBlend;
				Fox::ECS::Entity weaponFound{};
				std::string weaponFoundName;
			} state;
			std::string problem;
		};

		// Morph targets (blend shapes) of the entity's model: a .glb with shape keys (with or without a skin; one
		// without is placed as a rigged model with a single still joint). Each target moves the vertices by its
		// weight (0 none, 1 all of it; outside 0..1 too) before any skinning, on the GPU. Weights are set here (the
		// editor, scripts) or played by waves; a target not set keeps the file's default (MainRayTracingSceneAnimation.cpp).
		struct MorphComponent {
			bool enabled = true;           // Off: the file's defaults
			bool inEditor = true;          // Waves also play in edit mode (not just while the game plays)
			float smoothing = 0.08f;       // Seconds a weight takes to settle at a new value (0: at once)
			struct Weight {
				std::string target;
				float weight = 0.0f;
			};
			std::vector<Weight> weights;
			// A target animated without clips: breathing, blinking, a wobble
			struct Wave {
				std::string target;
				bool enabled = true;
				enum class Shape { Sine, Pulse } shape = Shape::Sine;
				float period = 2.0f;       // Seconds for one cycle
				float low = 0.0f, high = 1.0f;
				float pulse = 0.25f;       // Pulse: seconds it lasts (up and back down), once a cycle
				float phase = 0.0f;        // 0..1 of a cycle
				float jitter = 0.0f;       // Pulse: cycles longer by up to this fraction at random (blinks)
			};
			std::vector<Wave> waves;
		};

		// Facial expressions and talking on a model with morph targets (MainRayTracingSceneFace.cpp, Scene/Face.h):
		//   expressions  named sets of target weights (Happy: the smile at 1, the brows up a little); the face blends
		//                into the one shown over blendTime
		//   talking      a line of text becomes visemes (mouth shapes: A, E, O, U, M, F, L) from its letters, timed at
		//                speechRate or stretched over a given duration; the jaw and lips follow them while it talks
		//   blinking     the blink targets close now and then by themselves (and stay as closed as the expression has them)
		//   eyes         the eyeballs turn to a gaze (yaw, pitch) or follow an entity (or the camera), with small darts
		// Its weights go on top of the MorphComponent's (it needs none). The defaults (made for the model's targets when
		// there are none) find targets by name: this engine's fox (JawOpen, MouthWide, MouthRound, Smile, Frown, BrowsUp,
		// BrowsAngry, BlinkL, BlinkR, EyesLeft, EyesRight, EyesUp, EyesDown) or ARKit's (jawOpen, mouthSmileLeft,
		// mouthPucker, browInnerUp, eyeBlinkLeft, eyeLookOutLeft ...).
		struct FaceComponent {
			bool enabled = true;
			bool inEditor = true;              // Also in edit mode (expressions, a test line, blinking)
			struct Pose {
				std::string name;
				std::vector<MorphComponent::Weight> weights;
			};
			std::vector<Pose> expressions;     // Neutral, Happy, Sad, Angry, Surprised ...
			std::string expression = "Neutral"; // The one shown
			float expressionWeight = 1.0f;     // How much of it
			float blendTime = 0.35f;           // Seconds from one expression to the next
			std::vector<Pose> visemes;         // Mouth shapes by name: A (ah), E (ee), O (oh), U (oo), M (m b p), F (f v), L (l t d n s)
			float speechRate = 14.0f;          // Letters a second
			float mouthIntensity = 1.0f;       // How far the mouth moves talking
			float mouthSmoothing = 0.05f;      // Seconds a mouth shape takes to form
			bool autoBlink = true;
			std::vector<std::string> blinkTargets; // Closed (at 1) in a blink
			float blinkInterval = 3.5f;        // Seconds between blinks, on average
			float blinkDuration = 0.16f;       // Seconds one takes (closing and opening)
			float blinkJitter = 0.6f;          // Intervals vary by up to this fraction
			// Eyes: the targets turning both eyeballs each way (at 1: as far as its range, degrees)
			bool eyesMove = true;
			std::vector<std::string> eyeLeft, eyeRight, eyeUp, eyeDown; // Left: to its own left
			float eyeYawRange = 22.0f, eyeUpRange = 13.0f, eyeDownRange = 15.0f;
			float gazeYaw = 0.0f, gazePitch = 0.0f; // Degrees from straight ahead: + to its left, + up
			std::string lookAt;                // An entity the eyes follow (its face's eyes if it has one), "Camera": the
			                                   // view; empty: the gaze
			float eyeSpeed = 0.05f;            // Seconds the eyes take to turn
			bool eyeDarts = true;              // Small quick glances around where they look, now and then
			float dartAmount = 2.5f;           // Degrees
			float dartInterval = 1.3f;         // Seconds between them, on average
			bool defaultsMade = false;         // The expressions and visemes were made for the model's targets

			// Kept by the scene
			struct SpeechKey {
				float time = 0.0f;
				int viseme = -1;               // Into visemes; -1: the mouth at rest
				float strength = 1.0f;
			};
			struct State {
				std::vector<SpeechKey> speech; // The line being said
				std::string line;
				float speechTime = 0.0f, speechLength = 0.0f, intensity = 1.0f;
				bool talking = false;
				float blend = -1.0f;           // Blend time of the expression asked for last (< 0: blendTime)
				std::vector<std::string> targets; // The model's; the weights below are parallel to them
				std::vector<float> expressionNow, mouthNow;
				float blinkClock = 0.0f, nextBlink = 1.5f, blinkStart = -10.0f;
				uint32_t blinkSeed = 1;
				float eyeYaw = 0.0f, eyePitch = 0.0f;       // Where the eyes look now (degrees)
				float dartYaw = 0.0f, dartPitch = 0.0f, nextDart = 0.8f;
				bool eyesFound = false;                     // eyeCentre and eyeJoint were found (from the eye targets)
				glm::vec3 eyeCentre{ 0.0f };                // Between the eyes, bind pose (model space)
				int eyeJoint = -1;                          // The joint the eyes follow
				glm::vec3 eyeWorld{ 0.0f };                 // Between the eyes, last frame (world)
				bool eyeWorldSet = false;
				Fox::ECS::Entity lookFound{};
				std::string lookFoundName;
			} state;
		};

		// Foliage that gives way to what moves through it: bodies with a physics collider (dynamic or kinematic: a
		// character's capsule, a rolling ball) push it aside and it springs back (MainRayTracingSceneFoliage.cpp).
		// It works on whatever the entity is:
		//   a rigged model (a bush, a fern: a skinned .glb)  every branch (each chain of joints out to a tip) bends
		//                                                    by IK so the pusher passes, on a spring of its own
		//   a Clutter scatter (grass, flowers)              each copy near a pusher tilts away from it
		//   a generated tree                                 the whole tree (each instance) leans away: for saplings
		struct FoliageComponent {
			bool enabled = true;
			bool walkThrough = true;    // Nav agents' paths go through it (it bends aside) instead of round it
			float strength = 1.0f;      // How far it gives way: 1 out of the pusher's way, less: it is pressed against
			float maxAngle = 60.0f;     // Degrees a branch or plant bends at most
			float frequency = 1.4f;     // Hz: how quickly it springs back
			float damping = 0.35f;      // 0: swings forever, 1: no overshoot
			float margin = 0.08f;       // Metres added to the pushers' radii
			float height = 0.6f;        // Metres: a clutter copy's (times its scale) or a tree's height
			int maxChain = 4;           // Rigged: joints per branch (from its tip back towards the root)

			// Kept by the scene
			struct Spring {
				glm::vec3 offset{ 0.0f }, velocity{ 0.0f }; // Rigged: the branch tip's offset (model space); tilts: angles (x, z)
			};
			struct Branch {
				std::vector<int> chain;  // Root first; the last joint is pushed
				Spring spring;
			};
			std::vector<Branch> branches;
			const void* branchesOf = nullptr; // The skeleton they were found on
			std::map<uint32_t, Spring> copies; // Clutter copies (by index) tilted now
			std::vector<Spring> instances;     // A tree's instances
			const void* copyIndexOf = nullptr; // The clutter positions the index is of
			size_t copyIndexCount = 0;
			std::map<int64_t, std::vector<uint32_t>> copyIndex; // Clutter copies by 1 m cell (placed space)
			bool moving = false;               // Something is bent or swinging: posed every frame
		};

		// The entity is a body of water (Scene/WaterSimulation.h): a rectangle of water on the ground, centred where
		// the entity is, filled up to its height, then left to flow (over the terrain, into hollows) and stirred by
		// wind, rain and splashes. Its rotation and scale are not used.
		struct WaterComponent {
			bool enabled = true;
			glm::vec2 size{ 30.0f, 30.0f }; // Metres along x and z
			float cellSize = 0.2f;          // Metres; at most 512 cells a side

			// Its look: clear water is a dielectric (index of refraction 1.333) that absorbs red first
			glm::vec3 color{ 0.62f, 0.85f, 0.86f }; // What white light is tinted to after `clarity` metres in it
			float clarity = 3.0f;                   // Metres
			float roughness = 0.02f;
			float waves = 1.0f;       // Strength of the waves a metre long and longer that move its surface
			float ripples = 1.0f;     // Strength of the wind's ripples finer than the simulation (shading)

			// Its motion
			float viscosity = 0.001f;  // m^2/s (eddy viscosity: the turbulence the grid cannot resolve; water itself: 1e-6)
			float friction = 0.003f;   // Bed friction
			float windSpeed = 6.0f;    // m/s, 10 m above the water
			float windDirection = 30.0f; // Degrees: where it blows to, from +x towards +z
			float gust = 0.6f;         // 0..1
			float rain = 0.0f;         // Drops per square metre and second
			float dropSize = 0.4f;     // Metres (the ring it makes; at least two cells)
			float dropStrength = 0.02f; // Metres
			bool splashOnClick = true; // Clicking it in edit mode splashes it

			// A current (a river): the water is held above its level where it flows in and below it where it flows
			// out, so it runs from one to the other along its bed, as fast as the slope and the bed's friction let it
			bool current = false;
			glm::vec2 inflow{ -10.0f, 0.0f };  // Metres from the water's centre, along x and z
			glm::vec2 outflow{ 10.0f, 0.0f };
			float inflowRise = 0.15f;  // Metres above the water's level (the entity's height)
			float outflowDrop = 0.15f; // Metres below it
			float flowRadius = 2.0f;   // Metres: the area held at each end

			// Foam and spray
			float foam = 1.0f;         // How much foam breaking and churning water makes
			float foamLifetime = 6.0f; // Seconds for foam to fade to a third
			float spray = 1.0f;        // How many droplets are thrown up
			float dropletSize = 0.01f; // Metres (radius)
			uint32_t sprayDroplets = 16384; // Room for droplets in flight (0: no spray)

			// Out of the camera's sight it is updated less, and far away not at all, unless this is on
			bool alwaysUpdate = false;

			// Set by the scene
			bool placed = false;
			size_t surface = 0;
			size_t spraySurface = 0;
			bool hasSpray = false;
			enum class Pace { Full, Slow, Paused };
			Pace pace = Pace::Full;    // How often it is updated now
			uint32_t skippedFrames = 0; // Since its last update
			float skippedTime = 0.0f;
			float floatingFor = 0.0f;  // Seconds it is still kept moving for what floated in it
			uint32_t sprayQuietFrames = 0; // Frames the spray had no droplet flying (its structure is left as it is)
			std::shared_ptr<WaterSimulation> simulation;
			glm::mat4 placedMatrix{ 1.0f };

			Fox::Graphics::Vulkan::Material ToMaterial() const {
				Fox::Graphics::Vulkan::Material material;
				material.baseColor[0] = material.baseColor[1] = material.baseColor[2] = 1.0f;
				material.roughness = roughness;
				material.metallic = 0.0f;
				material.transmission = 1.0f;
				material.ior = 1.333f;
				const float tint[3] = { color.r, color.g, color.b };
				material.SetAttenuation(tint, clarity);
				// Water (Shaders/water_waves.slang): the wind (m/s, x and z) and the ripples' strength in fields water
				// has no other use for
				material.layerMaterial = -2;
				const float angle = glm::radians(windDirection);
				material.uvScale[0] = std::cos(angle) * windSpeed;
				material.uvScale[1] = std::sin(angle) * windSpeed;
				material.normalScale = ripples;
				return material;
			}
		};

		// The entity is a rigid body (Scene/Physics.h), simulated while physics plays (Physics > Play, F5): a dynamic
		// body falls and collides and its transform follows, a kinematic one follows its transform and pushes what is
		// in the way, a static one stays. Dimensions are in the entity's space: its world scale scales them.
		struct PhysicsComponent {
			enum class Motion { Static, Dynamic, Kinematic };
			// Auto: a sphere mesh's sphere, a model's convex hull (moving) or its triangles (static), a tree's trunk
			// (a capsule), or else the box
			enum class Shape { Auto, Box, Sphere, Capsule, ConvexHull, Mesh };

			bool enabled = true;
			Motion motion = Motion::Dynamic;
			Shape shape = Shape::Auto;
			glm::vec3 halfExtents{ 0.5f };  // Box
			float radius = 0.5f;            // Sphere, capsule
			float halfHeight = 0.5f;        // Capsule: half its straight part, along y
			glm::vec3 center{ 0.0f };       // The shape's centre, from the entity's origin

			float mass = 0.0f;              // kg; 0: from the density and the shape's volume
			float density = 500.0f;         // kg/m^3 (water 1000: lighter floats)
			float friction = 0.5f;
			float restitution = 0.2f;       // Bounciness
			float linearDamping = 0.05f;
			float angularDamping = 0.05f;
			bool continuous = false;        // Swept collision, for fast small bodies
			int layer = 0;                  // Collision layer (names and which collide: Environment > Collision layers)
			bool trigger = false;           // Collides with nothing, tells its scripts what enters and leaves it

			// In water (a WaterComponent's): lifted by what it displaces, slowed and carried by the flow, and it splashes
			bool floats = true;
			float waterDrag = 0.5f;

			// Set while physics plays
			uint32_t body = 0xffffffffu;

			static const char* MotionName(Motion motion) {
				switch (motion) {
				case Motion::Static: return "Static";
				case Motion::Dynamic: return "Dynamic";
				default: return "Kinematic";
				}
			}
			static const char* ShapeName(Shape shape) {
				switch (shape) {
				case Shape::Auto: return "Auto";
				case Shape::Box: return "Box";
				case Shape::Sphere: return "Sphere";
				case Shape::Capsule: return "Capsule";
				case Shape::ConvexHull: return "Convex hull";
				default: return "Triangle mesh";
				}
			}
		};

		// The entity walks over the ground (Scene/Navigation.h): given a target (Shift + click on the ground in edit
		// mode, or the Inspector), it finds a way there with A* around obstacles (meshes taller than a step), slopes
		// too steep and water too deep, and walks it while the scene plays (F5), turning to face where it goes and
		// keeping its height above the ground. In edit mode the way shows in the view.
		struct NavAgentComponent {
			enum class Forward { PlusZ, MinusZ, PlusX, MinusX };

			bool enabled = true;
			float speed = 2.0f;          // m/s
			float turnRate = 360.0f;     // Degrees per second
			float radius = 0.4f;         // Metres it keeps from obstacles
			float height = 1.8f;         // Metres: what is higher above the ground than this does not block it
			float maxSlope = 35.0f;      // Degrees
			float maxStep = 0.3f;        // Metres it can step up or down anywhere
			float maxWaterDepth = 0.4f;  // Metres it wades through
			float cellSize = 0.5f;       // Metres: the grid it plans on
			Forward forward = Forward::PlusZ; // Which of its axes is its front
			bool alignToGround = false;  // Tilts with the slope

			bool hasTarget = false;
			glm::vec3 target{ 0.0f };

			// Kept by the scene
			std::vector<glm::vec3> path;   // On the ground, from where it was planned
			size_t next = 1;               // The waypoint it walks to
			bool planned = false;          // path is for the current target and start
			bool reachable = false;        // The path ends at the target (not just near it)
			bool arrived = false;
			glm::vec3 plannedFrom{ 0.0f };
			uint64_t plannedGeneration = 0; // The scene's obstacle generation it was planned with
			std::shared_ptr<const NavigationGrid> grid; // The grid it was planned on (shown for the selected agent)
			float replanTimer = 0.0f;
			// The last search of the whole terrain that found no way: not again for a while for nearly the same trip
			// (an agent chasing someone it cannot get to plans several times a second)
			float wideSearchWait = 0.0f;
			glm::vec3 wideSearchFrom{ 0.0f }, wideSearchTo{ 0.0f };
			// While playing the whole terrain is searched on another thread: it walks on as near as it can get meanwhile
			std::shared_ptr<NavigationSearch> wideSearch;
			glm::vec3 plannedTo{ 0.0f };    // The target path was planned for
			std::string status;
			// While the scene plays
			float groundOffset = 0.0f;     // Its height above the ground when play started
			float yaw = 0.0f;              // Heading of its front, radians from +x towards +z
			float startYaw = 0.0f;
			glm::quat startRotation{ 1.0f, 0.0f, 0.0f, 0.0f };
			glm::vec3 scale{ 1.0f };

			glm::vec3 ForwardAxis() const {
				switch (forward) {
				case Forward::PlusZ: return glm::vec3(0.0f, 0.0f, 1.0f);
				case Forward::MinusZ: return glm::vec3(0.0f, 0.0f, -1.0f);
				case Forward::PlusX: return glm::vec3(1.0f, 0.0f, 0.0f);
				default: return glm::vec3(-1.0f, 0.0f, 0.0f);
				}
			}

			// Plan again (the target, the ground or obstacles changed)
			void Invalidate() {
				planned = false;
				arrived = false;
			}
		};

		// The entity is a volume of smoke: a puff (or box) of `size` metres around it, turned and scaled with it,
		// filled with noisy density drifting with `velocity`. The path tracer scatters light in it
		// (Shaders/volumes.slang): lit by the sun and sky, casting shadows, optionally glowing. Up to 8 at a time.
		struct VolumeComponent {
			bool enabled = true;
			glm::vec3 size{ 4.0f, 4.0f, 4.0f }; // Metres
			bool round = true;                   // A puff (ellipsoid); off: fills the box
			float softness = 0.6f;               // How gradually it thins towards its edge (0..1)
			float density = 0.7f;                // Extinction per metre where densest
			glm::vec3 color{ 0.55f, 0.55f, 0.57f }; // Scattering albedo: white smoke scatters, black absorbs
			float anisotropy = 0.3f;             // -1 back, 0 even, 1 forward scattering
			glm::vec3 glow{ 1.0f, 0.45f, 0.12f };
			float glowStrength = 0.0f;           // Radiance it gives off (fire, embers)
			float noiseSize = 0.8f;              // Metres
			float noiseStrength = 0.8f;          // 0: even density
			glm::vec3 velocity{ 0.0f, 0.6f, 0.0f }; // How its noise drifts (rising smoke), m/s
		};

		// The game looks through the entity while it plays (Play mode, F5): from where it is, along its -Z axis (as
		// glTF cameras and the lights do), with this field of view. Of several, the enabled one with the highest
		// priority; F8 lets go of it (a free camera) and takes it again.
		// A decal: an image projected onto whatever surfaces pass through the entity's box (size: width along X, height
		// along Y, depth along Z), from its +Z side along -Z, wrapping round corners and curves as a projector would.
		// The image's alpha cuts it out; colour, roughness, metallic and a normal map are painted over the surface,
		// fading on surfaces turned away from the projection (maxAngle) and towards the box's front and back (depthFade).
		// Ray traced: seen in reflections too. Higher layers are painted over lower ones.
		struct DecalComponent {
			bool enabled = true;
			std::string image;            // Colour and alpha (sRGB)
			std::string normalMap;        // Optional: bumps (green up), relative to the decal's own axes
			glm::vec3 color{ 1.0f };      // Multiplies the image
			float opacity = 1.0f;
			glm::vec3 size{ 1.0f, 1.0f, 0.5f };
			float roughness = 0.6f;       // Painted where it covers (if paintRoughness)
			bool paintRoughness = true;
			float metallic = 0.0f;        // Painted where it covers (if paintMetallic): paint over metal is not metal
			bool paintMetallic = true;
			float normalStrength = 1.0f;
			float maxAngle = 75.0f;       // Degrees between a surface and the projection beyond which it fades out
			float depthFade = 0.2f;       // Of the box's depth: fades in from its front and out to its back
			int layer = 0;

			// Set by the scene
			std::string loadedImage, loadedNormalMap;
			int imageTexture = -1, normalTexture = -1;
			std::string problem;
		};

		// The entity's model (or sphere) is drawn with node materials (Materials/*.foxmat, made in Window > Material
		// Editor, Scene/Materials) in place of its own: one for every material slot of the model, or one per slot.
		// Parameters set the materials' Scalar / Color Parameter nodes for this entity alone (it then gets copies of
		// the materials of its own). Scripts: Material.Assign, Material.SetScalar / SetColor.
		struct MaterialComponent {
			bool enabled = true;
			std::string material;                         // For every slot without one of its own ("": the model's own)
			std::vector<std::string> slots;               // Per material slot of the model ("": material)
			std::map<std::string, glm::vec4> parameters;  // Over the materials' parameter defaults

			const std::string& For(size_t slot) const { return slot < slots.size() && !slots[slot].empty() ? slots[slot] : material; }

			// Set by the scene
			std::string problem;
		};

		// The entity is a box that breaks, after Unreal's Chaos destruction (Scene/Fracture.h): fractured in advance into
		// convex pieces (Voronoi), drawn together as the whole box. While the game plays the pieces are held together in
		// clusters, each one rigid body; pieces connect where they touch. Damage (hits, explosions, scripts) adds strain
		// to the pieces it reaches, falling off with distance; a piece strained past its strength breaks off, with the
		// pieces of its chunk that break at once. What is left splits where it no longer connects: parts still on an
		// anchor (a piece on the box's bottom, when anchored) stay put, the rest fall as clusters of their own, and
		// break further when they land hard. Loose debris fades away after a while. Scripts: Entity.Destructible,
		// Destruction.Explode, and OnBreak.
		struct DestructibleComponent {
			bool enabled = true;
			glm::vec3 size{ 2.0f, 2.0f, 0.3f }; // The box (metres), centred on the entity; its scale applies too
			int pieces = 48;
			int chunks = 10;                    // Coarser groups of pieces that break off together (0: each alone)
			int seed = 1;
			glm::vec3 detailCenter{ 0.0f };     // Smaller pieces around here (the box's space, metres) ...
			float detailBias = 0.0f;            // ... by this much (0: even)

			SurfaceMaterial outside{ glm::vec3(0.62f, 0.6f, 0.57f), 0.85f };
			std::string outsideTexture;         // Albedo image (normal / roughness maps beside it are found by name)
			SurfaceMaterial inside{ glm::vec3(0.42f, 0.4f, 0.37f), 0.95f };
			std::string insideTexture;
			float tiling = 1.0f;                // Texture repeats per metre

			float strength = 400.0f;            // Damage a piece takes before it breaks off
			float impactDamage = 1.0f;          // Damage per kg m/s of a hit's momentum (above the speed below)
			float minImpactSpeed = 2.0f;        // m/s: softer hits do nothing
			float damageRadius = 0.7f;          // m: how far a hit's damage spreads, falling off
			bool anchored = true;               // Pieces on its bottom hold (a wall); else the whole box is dynamic
			float breakSpeed = 1.5f;            // m/s: freed pieces fly from the damage at up to this speed

			float density = 2000.0f;            // kg/m^3
			float friction = 0.6f;
			float restitution = 0.1f;
			int layer = 0;
			float debrisLifetime = 10.0f;       // s: loose single pieces sink away after this (0: they stay)

			// Set by the scene
			bool placed = false;
			std::string placedKey;
			std::shared_ptr<Fracture> fracture;
			std::vector<size_t> objects;        // Two per piece: outside, inside (SIZE_MAX: none)
			glm::mat4 placedMatrix{ 1.0f };
			bool shown = true;
			std::string problem;
		};

		struct CameraComponent {
			bool enabled = true;
			float fov = 60.0f; // Vertical, degrees
			int priority = 0;
		};

		// The entity plays a sound file (Sounds/: mp3, wav, flac) while the game plays: when play starts (Play on
		// start), or when a script asks (Entity.Sound.Play()). In the world it is heard from where the entity is,
		// following it, quieter with distance; music is background music instead (one track at a time, the same
		// everywhere). The Inspector's Preview plays it in edit mode too.
		struct SoundComponent {
			bool enabled = true;
			std::string file;
			float volume = 1.0f;
			float pitch = 1.0f;
			bool loop = false;
			bool playOnStart = true;
			bool music = false;        // Background music (not placed in the world)
			bool spatial = true;       // Placed at the entity (else heard the same everywhere)
			float minDistance = 2.0f;  // Metres: full volume within this
			float maxDistance = 60.0f; // Metres: quieter until this far

			int64_t voice = 0;         // Playing (Audio::AudioEngine handle; 0: not)
		};

		// The entity scatters copies of a mesh over the ground around it: grass, flowers, stones, bushes. The mesh can be
		// any glTF model or a generated tuft of grass blades. Every copy is its own top level instance of the one mesh
		// (its acceleration structure is shared), so thousands cost little memory. Copies stand on the ground (the
		// terrain or the ground plane) on a jittered grid, with random size and turn, tilted towards the ground's
		// slope; too steep ground is left bare. They can turn to face the camera every frame (billboards: for flat
		// cards) and sway in the wind (the scene's direction). Moving the entity moves them; once it stops they are
		// scattered again over the ground where it is.
		struct ClutterComponent {
			bool enabled = true;
			std::string model;                 // Models/*.glb or .gltf; empty: a generated tuft of grass
			glm::vec2 size{ 20.0f, 20.0f };    // Metres along the entity's x and z, centred on it
			float density = 4.0f;              // Copies per square metre
			uint32_t seed = 1;
			float minScale = 0.7f;
			float maxScale = 1.3f;
			bool randomTurn = true;            // Random turn about the up axis
			float alignToGround = 0.5f;        // 0: upright, 1: along the ground's normal
			float maxSlope = 40.0f;            // Degrees: steeper ground is left bare
			float sink = 0.02f;                // Metres into the ground (times the copy's scale)
			float edgeFade = 0.2f;             // How much of the area (from its edges in) the copies thin out over: no hard border
			int terrainLayer = -1;             // Only where this terrain layer is painted (thinning out where it fades); -1: anywhere
			bool faceCamera = false;           // Billboards: each copy turns about its up axis to face the camera (+Z towards it)
			float sway = 1.0f;                 // In the wind: 0 still, 1 grass-like
			// The generated grass
			glm::vec3 grassColor{ 0.20f, 0.33f, 0.07f };
			float grassHeight = 0.35f;         // Metres
			int blades = 14;                   // Per tuft

			// Set by the scene
			bool placed = false;               // In the last rebuild (whether or not any copy fit)
			bool placedEnabled = false;
			size_t object = SIZE_MAX;          // Its object, SIZE_MAX if none
			glm::mat4 placedMatrix{ 1.0f };    // Its world matrix when scattered
			float movedAgo = -1.0f;            // Seconds since it last moved (scattered again after a moment); < 0: not moved
			uint32_t copies = 0;
			uint64_t triangles = 0;            // Per copy
			std::string problem;
			// Per copy, for turning and swaying them
			std::vector<glm::vec3> positions;
			std::vector<glm::mat4> shapes;     // Tilt to the ground and size (no turn, no position)
			std::vector<float> turns;          // Radians about the up axis
			std::vector<float> phases;
		};

		// The entity moves along a path while the game plays: a Catmull-Rom spline through its points (world space;
		// it passes through every one), at a speed, turning to face the way it goes and banking into turns. Anything
		// can lead a flock this way (FlockComponent), or patrol, or fly a camera rig. When play stops it is back where
		// it was (the scene is restored).
		struct PathFollowerComponent {
			enum class Forward { PlusZ, MinusZ, PlusX, MinusX };
			enum class End { Loop, PingPong, Stop }; // An open path's end (a closed one always loops)

			bool enabled = true;
			std::vector<glm::vec3> points;     // At least 2 (4+ for curves)
			bool closed = true;                // From the last point back to the first
			End end = End::PingPong;
			float speed = 5.0f;                // m/s along the path
			float startOffset = 0.0f;          // Metres along the path where it starts
			bool faceDirection = true;         // Turned to where it goes (its front: forward)
			Forward forward = Forward::PlusZ;
			float bank = 0.5f;                 // Leaning into turns: 0 none, 1 strongly (fliers)
			bool followGround = false;         // Kept height metres above the ground (the points' heights ignored)
			float height = 0.0f;

			// Kept by the scene
			float distance = 0.0f;             // Metres along the path now
			float direction = 1.0f;            // Ping-pong: -1 on the way back
			bool started = false;
			float roll = 0.0f;                 // Radians, smoothed
			size_t builtHash = 0;              // The points the table below was built for
			std::vector<glm::vec3> samples;    // The spline, sampled
			std::vector<float> lengths;        // Distance to each sample
		};

		// A path laid into the terrain: a road, a trail, a riverbed. A Catmull-Rom spline through its points (world space,
		// on the ground), width metres across, blending into the ground over its shoulders. Generated as a route over the
		// terrain through waypoints (gentle slopes preferred, Scene/TerrainPath.h) or drawn point by point (Window > Paths),
		// then applied: the ground under it levelled along its length and a terrain layer painted on it, as one terrain
		// stroke (undoable). The heights and paint are the terrain's; the path itself stays to be edited and applied again.
		struct TerrainPathComponent {
			bool enabled = true;
			std::vector<glm::vec3> points;     // The spline's control points (world)
			std::vector<glm::vec3> waypoints;  // Where a generated route goes through (empty: drawn by hand)
			bool closed = false;               // From the last point back to the first

			// Its shape in the ground
			float width = 3.0f;                // Metres across its surface
			float shoulder = 2.5f;             // Metres on each side over which it blends into the ground
			float flatten = 0.85f;             // 0..1: how far the ground goes to the path's level (1: level across, a road)
			float depth = 0.08f;               // Metres it is sunk below the ground around it (worn in)
			float smoothing = 12.0f;           // Metres along it over which its level is averaged (fewer bumps, gentler grades)
			// Its surface: a terrain layer painted along it (-1: none)
			int layer = -1;
			float paint = 1.0f;                // 0..1: how much of the layer
			float edgeSoftness = 0.8f;         // Metres over which the paint fades at its edges
			float edgeNoise = 0.5f;            // 0..1: ragged edges (a trail) or straight ones (a road)
			// Relief on its surface: a height map (mid grey stays, white up, black down) baked into the ground where it is
			// painted, into the terrain's detail patches (finer than its grid) when it has them
			bool displace = false;
			std::string displacementMap;       // An image; empty: the layer's own height map
			float displacementStrength = 0.12f; // Metres from black to white
			float displacementTiling = 2.0f;   // Metres one repeat of the map covers
			bool displacementAlongPath = true; // Laid along the path (its stones follow its turns); off: in world space

			// The route generator: the cheapest way over the terrain from each waypoint to the next
			float slopeCost = 8.0f;            // How much steepness costs against distance (0: straight lines)
			float maxSlope = 25.0f;            // Degrees: steeper climbs and sidehills are avoided unless nothing else goes
			float meander = 0.25f;             // 0..1: wandering (natural trails) instead of the shortest way
			float pointSpacing = 10.0f;        // Metres between the control points it makes
			uint32_t seed = 1;                 // The meander's and the ragged edges' pattern
		};

		// A flock: many copies of a mesh (a generated bird or any model) flying, swimming or walking together, steered
		// as boids (Reynolds): apart from their nearest neighbours, along with them, towards them; and after a
		// leader. The leader is this entity (moved by anything: a PathFollowerComponent, a script, physics, an agent,
		// the gizmo) or another entity named by leader. The copies are one instanced object (Scene/Raytracing/
		// MainRayTracingSceneFlocks.cpp), simulated every frame (in edit mode too, unless previewInEditor is off).
		struct FlockComponent {
			enum class Mode { Air, Ground };   // Ground: they walk on the ground (a herd), turning only about up

			bool enabled = true;
			std::string model;                 // Models/*.glb; empty: a generated bird (wings out, +Z its front)
			glm::vec3 birdColor{ 0.12f, 0.12f, 0.14f };
			int count = 40;
			uint32_t seed = 1;
			std::string leader;                // An entity's name; empty: this entity
			bool drawLeader = true;            // The leader drawn as one of the flock (a copy at its place, leaderScale bigger)
			float leaderScale = 1.4f;
			Mode mode = Mode::Air;
			float minScale = 0.8f, maxScale = 1.2f;
			float minSpeed = 2.0f, maxSpeed = 9.0f; // m/s
			float maxAcceleration = 14.0f;     // m/s2: how fast they can turn and speed up
			float neighbourRadius = 3.0f;      // Metres: whom each one sees
			float separationRadius = 1.0f;     // Metres: closer than this they push apart
			float separation = 1.6f;           // Weights of the steering behaviours
			float alignment = 1.0f;
			float cohesion = 0.7f;
			float follow = 1.2f;               // Towards the place behind the leader
			float followDistance = 4.0f;       // Metres behind the leader that the flock gathers
			float spread = 5.0f;               // Metres: how far around that place they may roam before being pulled back hard
			float minHeight = 1.5f;            // Air: metres above the ground they keep at least
			float bank = 0.6f;                 // Leaning into turns
			float flap = 1.0f;                 // Generated birds: wingbeats (as a bob and a pitch); 0 gliding
			bool previewInEditor = true;

			// Kept by the scene
			bool placed = false;
			bool placedEnabled = false;
			size_t object = SIZE_MAX;
			uint32_t copies = 0;               // Members drawn (the leader's copy not counted)
			std::string problem;
			std::vector<glm::vec3> positions, velocities;
			std::vector<float> scales, phases, rolls;
			glm::vec3 leaderPrevious{ 0.0f };
			glm::vec3 leaderVelocity{ 0.0f };
			bool leaderKnown = false;
		};

		// A node of a behaviour tree (BehaviorTreeComponent). Every frame the tree is ticked from its root: a node
		// answers Success, Failure or Running (not done yet: ticked again next frame, where it left off).
		//   Composites (children, in order):
		//     Sequence        each child in turn while they succeed (fails at the first failing one): "do this, then that"
		//     Selector        each child in turn until one succeeds (fails if all do): "try this, else that"
		//     Parallel        all children every tick; succeeds when all have (a = 1: when any has), fails when one fails
		//     RandomSelector  like Selector, in a random order (shuffled each time it starts)
		//   Decorators (one child):
		//     Inverter        success <-> failure          Succeeder  always success once the child is done
		//     Repeat          the child a times (0: for ever), failing if it fails
		//     RepeatUntilFail the child again and again until it fails (then: success)
		//     Cooldown        the child at most once every a seconds (failure while cooling down)
		//     TimeLimit       failure when the child runs longer than a seconds
		//   Conditions (succeed or fail at once):
		//     IsNear          entity within a metres (stores its position in key, if set)
		//     CanSee          entity within a metres, inside a b-degree field of view ahead, nothing in between
		//                     (physics, while playing); its position goes to key, if set
		//     Compare         the blackboard value key compared (op) with a
		//     Chance          succeeds with probability a (0..1)
		//   Actions:
		//     Wait            a seconds (plus up to b more, random)
		//     MoveTo          to point, entity's place or key's stored position; done within a metres. Speed b (0: the
		//                     agent's). With a NavAgentComponent it walks a planned path; without, straight over the ground
		//     Patrol          to the next of points (success there; then on to the next one next time; flag: ping-pong)
		//     Wander          to a random place within a metres of where it started
		//     Chase           after entity: success within a metres, failure once farther than b (lost it)
		//     Flee            away from entity until at least a metres apart (success), at speed b
		//     Face            turn towards entity (or key's position) at a degrees per second; success when facing it
		//     Animate         play clip text (flag: loop; else once and wait for its end), fade a; with the Animator's
		//                     state machine on it resumes when the clip ends (or when the node is cut short)
		//     AnimatorParam   set the Animator's parameter key to a (a state machine's)
		//     SetValue        blackboard key = a (op Add: += a)
		//     Event           tells the entity's scripts: OnBehaviorEvent(text, detail)
		//     Log             writes text to the log
		//     Stop            stops moving
		struct BehaviorNode {
			enum class Type {
				Sequence, Selector, Parallel, RandomSelector,
				Inverter, Succeeder, Repeat, RepeatUntilFail, Cooldown, TimeLimit,
				IsNear, CanSee, Compare, Chance,
				Wait, MoveTo, Patrol, Wander, Chase, Flee, Face, Animate, AnimatorParam, SetValue, Event, Log, Stop,
				Count
			};
			enum class Op { Greater, Less, Equal, NotEqual, Add };
			enum class Status { Idle, Running, Success, Failure };

			Type type = Type::Sequence;
			std::string name;               // A label (empty: the type's)
			bool enabled = true;            // Off: skipped (as if it had succeeded)
			std::vector<BehaviorNode> children;
			std::string entity;             // An entity's name (IsNear, CanSee, MoveTo, Chase, Flee, Face)
			std::string key;                // A blackboard value (Compare, SetValue, AnimatorParam) or stored position
			std::string text;               // Clip, event or log text
			std::string detail;             // Event: its detail
			float a = 0.0f, b = 0.0f;       // The node's numbers (see above)
			Op op = Op::Greater;
			bool flag = false;              // Animate: loop; Patrol: ping-pong
			glm::vec3 point{ 0.0f };        // MoveTo
			std::vector<glm::vec3> points;  // Patrol

			// Kept by the scene while the game plays
			Status status = Status::Idle;   // Its last answer (shown in the editor)
			bool running = false;
			size_t current = 0;             // Composites: the child it is at; Patrol: the point it goes to
			int count = 0;                  // Repeat: done so far
			int direction = 1;              // Patrol ping-pong
			float timer = 0.0f;             // Wait, TimeLimit, Animate; Cooldown: time left
			float duration = 0.0f;          // Wait: how long this time
			glm::vec3 goal{ 0.0f };         // Wander: where to
			std::vector<size_t> order;      // RandomSelector
		};

		// The entity acts by a behaviour tree (see BehaviorNode): patrolling, chasing what it sees, fleeing, waiting,
		// playing animations, telling its scripts. It moves through its NavAgentComponent if it has one (a path
		// around obstacles), otherwise straight over the ground. Runs while the game plays
		// (MainRayTracingSceneBehavior.cpp); scripts read and write its blackboard (Entity.Behavior).
		struct BehaviorTreeComponent {
			struct Value {
				std::string name;
				float value = 0.0f;
			};
			bool enabled = true;
			std::string file;               // BehaviorTrees/*.bt.json: the tree from there (shared by many); empty: root
			BehaviorNode root;
			std::vector<Value> blackboard;  // Values at the start
			float speed = 2.0f;             // m/s when moving without a nav agent (and MoveTo's b is 0)
			float turnRate = 360.0f;        // Degrees per second, without a nav agent
			float eyeHeight = 1.6f;         // Metres above its origin it sees from (CanSee)
			bool restartOnEnd = true;       // Once the root is done it starts again (off: it stops)

			// Kept by the scene
			bool started = false;
			std::string loadedFile;
			std::string problem;
			std::string active;             // The action running now (shown over it in the editor)
			std::map<std::string, float> values;
			std::map<std::string, glm::vec3> positions;
			glm::vec3 home{ 0.0f };         // Where it was when play started (Wander)
			uint32_t rng = 1;
			bool moving = false;            // An action moved it this frame (else it stops)
			bool wasMoving = false;
			float agentSpeed = -1.0f;       // Its nav agent's own speed, while a node sets another
			float groundOffset = 0.0f;      // Without a nav agent: its height above the ground when play started
		};

		struct UITextCache; // UI/GameUI.cpp

		// Where a UI element (sprite, screen text) is, in its parent's rectangle: the screen's, or that of the nearest
		// entity above it in the hierarchy that is a UI element (whose position, rotation, scale, alpha and tint it then
		// follows). Pixels are of the reference resolution (UICanvas): the whole UI scales with the window.
		//   anchorMin = anchorMax: a point of the parent's rectangle (0, 0 its top left, 1, 1 its bottom right); the element
		//     is size big, its pivot offset pixels from that point
		//   apart (on an axis): the element stretches between the two points, size added to that (negative: smaller)
		struct UILayout {
			glm::vec2 anchorMin{ 0.5f, 0.5f };
			glm::vec2 anchorMax{ 0.5f, 0.5f };
			glm::vec2 offset{ 0.0f };    // Pixels from the anchor (point), or of the pivot within the stretched rectangle
			glm::vec2 size{ 128.0f, 128.0f }; // Pixels (sprites; a text's size is its text's)
			glm::vec2 pivot{ 0.5f, 0.5f }; // The element's own point there, 0..1 (also the world text's origin)
			float rotation = 0.0f;       // Degrees, clockwise, about the pivot
			glm::vec2 scale{ 1.0f };
			int layer = 0;               // Among its siblings: higher in front
		};

		// Vector text in a TrueType / OpenType font (Fonts/, Text/VectorText.h): the glyphs' outlines, sharp at any size.
		//   Screen + Flat      the game's UI: drawn over the image at a fraction of the screen (GameUI)
		//   World  + Flat      a flat sign of real geometry in the world, lit like everything else; or a billboard,
		//                      turning to face the camera
		//   World  + Extruded  3D letters (depth), subdivided and displaced by a height map if wanted
		//   Screen + Extruded  3D letters in the UI: geometry held in front of the camera, lit by the world around it;
		//                      only rays from the camera see it (no shadows on the world, no reflections)
		// A fill image textures it and a mask (alpha, or brightness) cuts it: decorated text. Sizes: in the world metres
		// of an em, on the screen pixels of an em at 1080 lines.
		struct TextComponent {
			enum class Space { World, Screen };
			enum class Style { Flat, Extruded };
			bool enabled = true;
			std::string text = "Text";
			std::string font;            // Fonts/*.ttf or .otf; empty: the first one there
			Space space = Space::World;
			Style style = Style::Flat;
			bool billboard = false;      // World: turns to face the camera
			float size = 1.0f;           // World: metres; screen: pixels at 1080 lines
			int align = 1;               // 0 left, 1 centre, 2 right
			float lineSpacing = 1.0f;    // Of the font's line height
			float letterSpacing = 0.0f;  // Ems
			glm::vec4 color{ 1.0f };     // On the screen its alpha too
			std::string fill;            // An image textured over its bounds
			std::string mask;            // An image whose alpha (or brightness) cuts it out over its bounds
			float roughness = 0.4f;      // Geometry (world, 3D)
			float metallic = 0.0f;
			float emission = 0.0f;       // Glow: emitted radiance of its colour
			float depth = 0.2f;          // Extruded: ems
			int subdivisions = 0;        // Extruded: every triangle split in four this many times (for displacement)
			std::string displacement;    // Extruded: a height map over its bounds (0.5 grey: none)
			float displacementScale = 0.03f; // Ems from black to white
			UILayout layout{ { 0.5f, 0.1f }, { 0.5f, 0.1f } }; // Screen: where (UILayout); its pivot is the world text's origin too

			// Set by the scene
			bool placed = false;
			std::string placedKey;
			size_t object = SIZE_MAX;
			uint64_t triangles = 0;
			std::string problem;
			std::shared_ptr<UITextCache> cache; // Screen text's outlines
			std::string uiTextureKey;
			int uiTexture = -1;
		};

		// An image on the screen (the game's UI), over the 3D image and under the editor
		struct SpriteComponent {
			bool enabled = true;
			std::string image;           // Empty: a plain rectangle of the colour
			std::string mask;            // Alpha (or brightness) cutting it out
			glm::vec4 color{ 1.0f };     // Multiplies the image
			UILayout layout;
			bool keepAspect = true;      // Width from the height and the image's proportions (not when stretched across)

			// Set by the UI
			std::string textureKey;
			int texture = -1;
			std::string problem;
		};

		// Animates its entity's UI element (sprite or screen text): steps played in order, each moving one property from
		// where the steps before left it (or from its own start) to a value, over a time, with an easing. A step "with the
		// previous" starts with the step before it instead of after. Values are on top of the layout: position an offset
		// in pixels, scale a factor, rotation degrees added, alpha and tint factors. Children follow (alpha and tint too).
		struct UIAnimationComponent {
			enum class Property { Position, Scale, Rotation, Alpha, Tint };
			enum class Easing {
				Linear, SineIn, SineOut, SineInOut, QuadIn, QuadOut, QuadInOut, CubicIn, CubicOut, CubicInOut,
				ExpoIn, ExpoOut, ExpoInOut, BackIn, BackOut, BackInOut, ElasticIn, ElasticOut, ElasticInOut, BounceIn, BounceOut, BounceInOut
			};
			enum class Repeat { Once, Loop, PingPong };
			struct Step {
				Property property = Property::Position;
				glm::vec4 to{ 0.0f };     // Position: x, y; scale: x, y; rotation, alpha: x; tint: r, g, b
				bool useFrom = false;     // From this value, not from where the steps before left it
				glm::vec4 from{ 0.0f };
				float duration = 0.5f;    // Seconds
				float delay = 0.0f;       // Before it starts
				Easing easing = Easing::QuadOut;
				bool withPrevious = false; // Starts with the step before (in parallel), not after it
			};
			bool enabled = true;
			std::vector<Step> steps;
			Repeat repeat = Repeat::Once;
			float speed = 1.0f;
			bool playOnStart = true;      // When the game starts playing (UI.Play starts it from a script)
			bool previewInEditor = true;  // Plays (on repeat) in edit mode

			// Set by the UI
			float time = 0.0f;
			bool playing = false;
			bool triggered = false;      // Played by a button or script: to its end, also in edit mode
		};

		// A UI in the 3D world: the UI elements (sprites, screen texts, with their layouts, animations and buttons) under
		// this entity in the hierarchy are drawn into its own picture instead of onto the screen, and that picture is a
		// panel in the scene: lit like everything else (and glowing, if wanted), hidden behind what is in front of it,
		// seen in reflections. It keeps the entity's orientation (its front is +Z), or turns to face the camera
		// (billboard). Its buttons are clicked where the mouse ray meets it; within interactDistance of the camera they
		// free the pointer outside edit mode.
		struct UICanvasComponent {
			bool enabled = true;
			glm::vec2 resolution{ 1024.0f, 512.0f }; // Its pixels: its UI's rectangle (and the picture's size)
			float width = 2.0f;           // Metres (the height from the resolution's proportions)
			bool billboard = false;       // Turns to face the camera
			float glow = 1.0f;            // Emitted light of the picture (0: lit only, like paint)
			float interactDistance = 12.0f; // Metres: closer, its buttons take the pointer

			// Set by the scene and the UI
			bool placed = false;
			std::string placedKey;
			size_t object = SIZE_MAX;
			int texture = -1;
			uint64_t drawnHash = 0;
			std::vector<uint8_t> pixels;
		};

		// The entity's UI element (sprite or screen text) is a button: under the mouse it takes the hover tint and scale,
		// pressed the pressed scale. A click (in play or edit mode) plays the UI animations of the entities named in
		// playOnClick (comma separated) from the start, and those of everything under them if withChildren. Scripts can
		// ask UI.Clicked(entity).
		struct UIButtonComponent {
			bool enabled = true;
			std::string playOnClick;      // Entity names, e.g. "Inventory panel"
			bool withChildren = true;     // Their children's animations too
			// Entities switched on by a click (comma separated names), for activeSeconds (then off again; 0: they stay
			// on). In edit mode and play mode alike, no script needed: e.g. a "Rain" emitter, inactive in the scene.
			std::string activateOnClick;
			float activeSeconds = 10.0f;
			// A UI layout state to go to on a click: "State" (the nearest state machine above the button, else the first
			// that has the state) or "Machine: State" (the machine on the entity of that name)
			std::string stateOnClick;
			glm::vec3 hoverTint{ 1.0f, 0.85f, 0.6f };
			float hoverScale = 1.06f;
			float pressedScale = 0.94f;

			// Set by the UI
			bool hovered = false;
			bool pressed = false;
			bool clicked = false;         // In the frame it was clicked (until the next UI frame)
			uint32_t clicks = 0;
			std::vector<std::pair<Fox::ECS::Entity, float>> activated; // What it switched on, and the seconds left
		};

		// The player can drag the entity's UI element (sprite or screen text, on the screen) with the mouse while the game
		// plays: its layout's offset follows. Scripts can ask UI.Dragging, UI.DragStarted, UI.Dropped, UI.DroppedOn.
		struct UIDraggableComponent {
			enum class Axis { Both, Horizontal, Vertical };
			bool enabled = true;
			Axis axis = Axis::Both;
			bool stayInside = true;      // Its parent's rectangle (the screen)
			bool toFront = true;         // Before its siblings while dragged
			float snap = 0.0f;           // A grid of this many reference pixels (0: none)
			// Where it may be dropped: element names, comma separated, "Slot*" for every name starting with Slot (empty:
			// any element but those it is under)
			std::string dropOn;
			bool snapToTarget = false;   // Dropped on one, it centres itself there
			bool returnBack = false;     // Dropped elsewhere, it goes back where it was

			// Set by the UI
			bool dragging = false;
			bool started = false;        // In the frame its drag started
			bool dropped = false;        // In the frame it was let go
			Fox::ECS::Entity droppedOn{}; // On what, in that frame
		};

		// A layout state machine for the UI elements under its entity: named states, each a layout of the elements (their
		// UILayout and an alpha), and animated transitions between them. Going to a state (a button's stateOnClick, a
		// script's UI.SetState, a state's own next after its hold time) moves every element from where it is to where
		// the state has it, each starting a stagger after the one before (in an order), with an easing, and with combo
		// effects on the way: an arc (a swoop to the side of its path), spins, a pop (a scale bump) and a fade dip. An
		// element a state has no pose for keeps its own layout there. The machine drives the layouts only once a state
		// is chosen (in play mode: its initial state when the game starts); the elements' own layouts are what is
		// edited, and a state is captured from them (or applied to them to edit it). Step animations (UIAnimation)
		// still play on top.
		struct UIStateMachineComponent {
			using Easing = UIAnimationComponent::Easing;
			struct Pose {
				std::string element;      // The name of a UI element under the machine's entity
				UILayout layout;
				float alpha = 1.0f;       // 0: hidden in this state (it fades)
			};
			struct State {
				std::string name = "State";
				std::vector<Pose> poses;
				std::string next;         // Goes on to this state by itself after hold seconds (a sequence); empty: stays
				float hold = 1.0f;
			};
			enum class Order { InOrder, Reverse, FromCenter, Random };
			struct Transition {
				std::string from = "*";   // A state's name, or * for any
				std::string to;
				float duration = 0.6f;    // Seconds, each element
				Easing easing = Easing::CubicInOut;
				float stagger = 0.05f;    // Seconds between one element's start and the next's
				Order order = Order::InOrder;
				float arc = 0.0f;         // Pixels: swoops this far to the side of its path half way (negative: the other side)
				int spins = 0;            // Whole turns on the way
				float pop = 0.0f;         // Scale bump half way (0.2: a fifth larger)
				float fade = 0.0f;        // Alpha dip half way (0..1)
			};

			bool enabled = true;
			std::vector<State> states;
			std::vector<Transition> transitions; // The first matching one; none matching: the default
			Transition defaultTransition;
			std::string initial;          // The state the game starts in; empty: the first

			// Set by the UI (and by buttons and scripts: requested)
			std::string requested;        // Go to this state (taken on the next UI frame)
			std::string current;          // Empty: not driving the layouts
			std::string previous;
			bool transitioning = false;
			Transition active;            // The transition playing
			float time = 0.0f;            // Into it
			float stateTime = 0.0f;       // In the current state since arriving
			std::vector<Pose> fromPoses;  // Where the elements were when it started (also mid-way: it starts from there)
			std::vector<Pose> shownPoses; // Where they were drawn last frame

			const State* FindState(const std::string& name) const {
				for (const State& state : states) if (state.name == name) return &state;
				return nullptr;
			}
			State* FindState(const std::string& name) {
				for (State& state : states) if (state.name == name) return &state;
				return nullptr;
			}
		};

		// One particle of a ParticleComponent (simulated on the CPU, MainRayTracingScene::UpdateParticles)
		struct Particle {
			glm::vec3 position{ 0.0f }, previousPosition{ 0.0f };
			glm::vec3 velocity{ 0.0f };
			glm::quat orientation{ 1.0f, 0.0f, 0.0f, 0.0f }, previousOrientation{ 1.0f, 0.0f, 0.0f, 0.0f }; // Leaves
			glm::vec3 spin{ 0.0f };      // Leaves: angular velocity (rad/s, world); sprites: x = turn in the image plane
			float size = 0.1f;
			float previousSize = 0.1f;
			float age = 0.0f;
			float life = 1.0f;
			float phase = 0.0f;          // Decorrelates flicker and swirl
			bool landed = false;         // Leaves: lying on the ground or the water
			bool mote = false;           // Orbs: a glittering mote around them, not an orb
			float shade = 0.0f;          // Orbs: 0 the first colour .. 1 the second
			float hover = 1.0f;          // Orbs: metres above the ground it floats at
			// Custom emitters
			float rotation = 0.0f;       // Turned in the image plane (radians)
			float rotationSpeed = 0.0f;  // rad/s
			glm::vec3 hue{ 1.0f };       // Its own shade: the colour over its life is multiplied by this
			float frame = 0.0f;          // Flipbook: its frame (random flipbooks) or where it starts
			float seed = 0.0f;           // 0..1, for its flicker
			bool alive = false;
		};

		// The entity emits particles, simulated on the CPU and traced as real geometry (a quad each):
		//   Fire    glowing flame sprites rising, cooling from white-yellow to red and soot; a flickering point light
		//   Magic   glowing sparks swirling up around it in the colour; a point light in the colour
		//   Orbs    glowing orbs drifting and hovering over the area, each its own shade between two colours, with
		//           glittering motes twinkling around them; the first dozen orbs light what is under them (enchanted)
		//   Sparks  bursts of glowing sparks flying out (away from the entity's -Z: off a wall it faces with its +Z), white
		//           hot fading to the colour, falling and bouncing off the ground
		//   Rain    raindrops falling over an area around the camera (it follows), carried by the scene's wind, each a
		//           streak along its fall (as an eye or a camera smears it); they splash where they land, on the ground
		//           and on water. While it rains the scene gets wet: surfaces darken and turn glossy (tops most), and
		//           water ripples with the drops; afterwards it dries.
		//   Leaves  leaves (a texture with alpha: its normal, roughness, metallic and ambient occlusion maps are found
		//           beside it) flying in the scene's wind and fluttering down. Each is a rigid plate: the air pushes it
		//           along its normal in proportion to its area facing the relative wind, at the centre of pressure
		//           (off centre, upwind, unless the flow is head-on): that turns it, damped by the air. They land and
		//           lie on the ground (or float on water) until their life is over.
		// Fire, magic and orbs face the camera and cast no shadows; leaves cast them.
		//   Fire also burns as a volumetric flame (volumetric): a turbulent, glowing teardrop of gas path traced in the
		//           media (Shaders/volumes.slang), coloured by its temperature, with the sprites licking up around it.
		//   Custom  a modular emitter, every module a setting below (the Particle Editor's presets: smoke, steam, embers,
		//           snow, dust, fireworks, fountains, explosions, portals, ...): where they are born (a shape), how they
		//           are thrown (a direction in a cone, or outwards), the forces on them (gravity or buoyancy, drag,
		//           curl-noise turbulence, a vortex, attraction, the wind), their colour and opacity and size over
		//           their life (keys), how they look (glowing, lit like smoke, burning by heat, or liquid), how they are
		//           drawn (facing the camera, stretched along their motion, lying flat, tumbling), their image
		//           (a flipbook), soft alpha, shadows, what they do on the ground, and when they are born (bursts,
		//           a duration, looping with a delay).
		struct ParticleComponent {
			enum class Effect { Fire, Magic, Leaves, Orbs, Sparks, Rain, Custom };
			enum class Shape { Point, Sphere, Hemisphere, Box, Disc, Ring, Cone, Line };
			enum class Render { Billboard, Stretched, Flat, Tumbling };
			enum class Look { Glow, Lit, Heat, Liquid };
			enum class Collision { None, Bounce, Die, Stick };
			enum class Flipbook { OverLife, Random, Loop };
			struct ColorKey { float t = 0.0f; glm::vec4 color{ 1.0f }; }; // Over its life (0..1); alpha: opacity
			struct SizeKey { float t = 0.0f; float size = 1.0f; };           // Times its size
			bool enabled = true;
			Effect effect = Effect::Fire;
			uint32_t maxParticles = 320;
			float rate = 260.0f;         // Born per second
			float lifetime = 0.75f;      // Seconds (leaves: flying and lying)
			float size = 0.5f;           // Metres
			float speed = 1.0f;          // Fire: rising (m/s); magic: around (m/s); leaves: thrown (m/s)
			float spread = 0.35f;        // Metres: fire's base radius; magic's ring; leaves: half the area they start over
			float height = 0.0f;         // Leaves: metres above the entity they start at
			glm::vec3 color{ 1.0f, 0.55f, 0.2f }; // Fire: its light's colour; magic: the sparks' and light's colour
			glm::vec3 color2{ 0.85f, 0.45f, 1.0f }; // Orbs: the other colour (each orb is a shade between the two)
			float brightness = 12.0f;    // Glow (emitted radiance)
			float windSpeed = 4.0f;      // m/s of the scene's wind (Environment > Wind towards) it is carried by
			bool light = true;           // Fire and magic: a point light that flickers with it; orbs: one each (the first dozen)
			// Light emitting particles: each frame the litParticles brightest particles are point lights of their own colour
			// and brightness, lighting what is around them (flashes of sparks on a wall). Any effect but orbs (which have theirs)
			bool particleLights = false;
			int litParticles = 8;
			float particleLightIntensity = 1.0f; // Irradiance at 1 m of a particle at full brightness
			int burst = 0;               // Particles born at once; rate is then bursts per second (at random times). 0: steady
			float ramp = 0.0f;           // Seconds to start and stop (its rate eases in when it is switched on, out when off)
			bool followCamera = false;   // Born around the camera, not the entity (rain)
			float lightIntensity = 4.0f; // Irradiance at 1 m
			std::string texture;         // Leaves: the albedo image (empty: Textures/vahtera/vahtera_leaf.png)
			float playSpeed = 1.0f;      // Its simulation's speed (0.25: slow motion)

			// Fire: also a volumetric flame (Shaders/volumes.slang) of this height (0: from its radius and rise)
			bool volumetric = true;
			float flameHeight = 0.0f;
			float turbulence = 0.6f;     // Fire's flame: how turbulent (0..1.5); custom: curl noise (m/s^2)

			// --- Custom emitters (Effect::Custom); the shape and directions are in the entity's own axes ---
			Shape shape = Shape::Sphere;
			glm::vec3 shapeSize{ 0.2f };  // Sphere, hemisphere, disc, cone: x its radius; box: half extents; ring: x its
			                              // radius, y its thickness; line: x its half length
			bool fromSurface = false;     // Born on the shape's surface (a shell), not throughout it
			glm::vec3 direction{ 0.0f, 1.0f, 0.0f }; // Thrown along this (at speed), within cone degrees of it
			float cone = 20.0f;
			float radial = 0.0f;          // 0..1: thrown outwards from the centre instead (explosions, fireworks)
			float speedVariation = 0.3f;  // Each one's speed, life and size vary by up to these fractions
			float lifeVariation = 0.3f;
			float sizeVariation = 0.3f;
			float gravity = -9.81f;       // m/s^2 up: negative falls, positive rises (hot gas)
			float drag = 0.5f;            // Of its velocity lost per second (relative to the wind)
			float turbulenceScale = 1.0f; // Metres across an eddy
			float vortex = 0.0f;          // Swirling around the entity's up axis (rad/s)
			float attraction = 0.0f;      // m/s^2 towards the entity (negative: away)
			float spinSpeed = 1.0f;       // Turning in the image plane (rad/s, either way, at random up to this)
			std::vector<ColorKey> colors; // Over its life; empty: color, opaque
			std::vector<SizeKey> sizes;   // Over its life; empty: its size throughout
			float colorVariation = 0.0f;  // Each one's hue shifted at random by up to this (0..1: all the way round)
			bool burstHue = false;        // Every burst in a random hue of its own (fireworks)
			Look look = Look::Glow;
			Render render = Render::Billboard;
			float stretch = 0.04f;        // Stretched: seconds of its motion it is smeared over
			std::string sprite = "Textures/particles/soft.png"; // Its image (alpha: its shape); empty: a plain square
			int columns = 1, rows = 1;    // The image is a flipbook of columns x rows frames (left to right, top down)
			Flipbook flipbook = Flipbook::OverLife;
			float flipbookSpeed = 1.0f;   // Over its life: times through; loop: frames per second
			bool softAlpha = true;        // Its alpha blends (stochastically, in any order); else cut out at 0.3
			float opacity = 1.0f;
			bool castShadows = false;
			float roughness = 0.8f;       // Lit and liquid
			float flicker = 0.0f;         // Its brightness flickering (0..1)
			float cooling = 1.0f;         // Heat: how fast it cools over its life (1: out at its end)
			Collision collision = Collision::None;
			float bounciness = 0.3f;      // Bounce: of its speed kept
			float duration = 0.0f;        // Seconds it is born for each cycle (0: for ever)
			bool loop = true;             // With a duration: again after loopDelay
			float delay = 0.0f;           // Seconds before it starts (each cycle)
			float loopDelay = 1.0f;
			glm::vec3 burstArea{ 0.0f };  // Each burst somewhere in this box (half extents, entity axes) around it

			// The defaults of an effect
			static ParticleComponent Preset(Effect effect) {
				ParticleComponent p;
				p.effect = effect;
				if (effect == Effect::Magic) {
					p.maxParticles = 256; p.rate = 120.0f; p.lifetime = 1.6f; p.size = 0.09f; p.speed = 2.5f; p.spread = 0.6f;
					p.color = glm::vec3(0.35f, 0.6f, 1.0f); p.brightness = 25.0f; p.windSpeed = 0.0f; p.lightIntensity = 2.0f;
				}
				else if (effect == Effect::Orbs) {
					p.maxParticles = 160; p.rate = 8.0f; p.lifetime = 12.0f; p.size = 0.18f; p.speed = 0.35f; p.spread = 10.0f;
					p.height = 1.2f; p.color = glm::vec3(0.55f, 0.85f, 1.0f); p.color2 = glm::vec3(0.85f, 0.45f, 1.0f);
					p.brightness = 4.0f; p.windSpeed = 0.6f; p.lightIntensity = 1.2f; // Not too bright: the tone curve bleaches very bright colours white
				}
				else if (effect == Effect::Sparks) {
					p.maxParticles = 220; p.rate = 1.2f; p.burst = 40; p.lifetime = 0.8f; p.size = 0.07f; p.speed = 5.0f; p.spread = 0.05f;
					p.color = glm::vec3(0.45f, 0.75f, 1.0f); p.brightness = 14.0f; p.windSpeed = 0.5f; p.light = false;
					p.particleLights = true; p.litParticles = 8; p.particleLightIntensity = 1.2f;
				}
				else if (effect == Effect::Rain) {
					p.maxParticles = 9000; p.rate = 7000.0f; p.lifetime = 4.0f; p.size = 0.012f; p.speed = 9.0f; p.spread = 22.0f;
					p.height = 14.0f; p.color = glm::vec3(0.72f, 0.77f, 0.82f); p.brightness = 0.35f; p.windSpeed = 3.0f; p.light = false;
					p.ramp = 1.5f; p.followCamera = true;
				}
				else if (effect == Effect::Leaves) {
					p.maxParticles = 300; p.rate = 10.0f; p.lifetime = 25.0f; p.size = 0.14f; p.speed = 0.5f; p.spread = 6.0f;
					p.height = 8.0f; p.color = glm::vec3(1.0f); p.brightness = 0.0f; p.windSpeed = 5.0f; p.light = false;
				}
				return p;
			}

			// Set by the scene
			bool placed = false;
			Effect placedEffect = Effect::Fire;
			uint32_t placedMax = 0;
			std::string placedTexture;
			size_t surface = SIZE_MAX;   // Its simulated surface
			uint32_t capacity = 0;       // Particles its surface has room for
			std::vector<size_t> lights;  // Fire and magic: one; orbs: one per orb slot of the first dozen
			std::vector<size_t> particleLightIndices; // Light emitting particles: litParticles of them
			std::vector<Particle> particles;
			float spawnCarry = 0.0f;
			float strength = 0.0f;       // Its rate's share now (ramp)
			std::string placedLook;      // Custom: the settings its material was made from (another: rebuilt)
			bool paused = false;         // The Particle Editor's pause (and scripts')
			bool restart = false;        // Asked to start over (cleared once it has)
			int burstNow = 0;            // Asked to give off this many at once
			float cycleTime = 0.0f;      // Custom: seconds into its cycle (duration, delay)
			bool cycleBurst = false;     // Custom: this cycle's opening burst given
			glm::vec3 burstCenter{ 0.0f };
			glm::vec3 burstColor{ 1.0f };
			glm::vec3 lastOrigin{ 0.0f };
			float waited = 0.0f;         // Seconds it has waited for a surface to show it, while playing
			bool idle = false;           // No particle alive, and its surface already shows none (nothing to upload)
			uint32_t random = 1;
			std::string problem;
		};

		// The entity is a piece of cloth (Scene/Cloth.h), simulated in edit mode and play mode alike: a sheet of
		// size metres, hanging down from the entity (in its x-y plane, the top edge's middle at its origin) or lying
		// flat (in its x-z plane, centred), held by its pins where the entity puts them (move the entity: the pins
		// follow). It falls, drapes and flutters in the scene's wind; collides with the ground, with itself, and with
		// physics shapes that are spheres, capsules and boxes (a dynamic body is pushed back: a net catches a ball);
		// and, tearable, tears where it is stretched too far. Alt + drag in the view pulls it; Alt + Shift + drag
		// cuts it. Plain (its colour) or textured: an albedo image, with the normal, roughness, metallic and
		// occlusion maps beside it found by their names.
		struct ClothComponent {
			enum class Pins { None, TopEdge, TopCorners, LeftEdge, Corners };
			enum class Kind { Curtain, Flag, Sheet, Net };

			bool enabled = true;
			glm::vec2 size{ 2.0f, 2.0f };  // Metres: width (x), height (down, or z when flat)
			int resolution = 40;           // Segments across its width (more: finer folds, slower)
			bool flat = false;             // Lying in the x-z plane (else hanging)
			Pins pins = Pins::TopEdge;
			float density = 0.25f;         // kg/m^2: silk 0.05, cotton 0.15, canvas 0.4
			float stretch = 0.0f;          // Compliance (m/N): 0 as stiff as it gets; e.g. 1e-4 a little stretchy
			float bend = 0.5f;             // Bending compliance (m/N): 0.01 stiff canvas, 1+ soft silk
			float damping = 0.3f;          // Velocity lost per second (fraction)
			float thickness = 0.012f;      // Metres kept from what it lies on
			float friction = 0.5f;
			bool selfCollision = true;
			int substeps = 16;             // More: stiffer and steadier, slower
			float windSpeed = 4.0f;        // m/s of the scene's wind (Environment > Wind towards) blowing on it
			float drag = 1.0f;             // How hard the air pushes on it
			bool tearable = false;
			float tearStrain = 1.6f;       // An edge stretched to this many times its length breaks

			glm::vec3 color{ 0.8f };
			float roughness = 0.85f;
			std::string texture;           // Albedo image (empty: plain)
			glm::vec2 tiling{ 1.0f };      // The image repeated across and down
			float alphaCutoff = 0.0f;      // > 0: transparent parts of the image are holes (lace, a net)

			static ClothComponent Preset(Kind kind) {
				ClothComponent c;
				if (kind == Kind::Curtain) {
					c.size = glm::vec2(2.0f, 2.4f); c.resolution = 40; c.pins = Pins::TopEdge; c.density = 0.3f; c.bend = 0.8f;
					c.texture = "Textures/fabric/fabric_albedo.png"; c.tiling = glm::vec2(2.0f, 2.4f); c.color = glm::vec3(1.0f);
					c.windSpeed = 1.5f;
				}
				else if (kind == Kind::Flag) {
					c.size = glm::vec2(1.8f, 1.2f); c.resolution = 36; c.pins = Pins::LeftEdge; c.density = 0.15f; c.bend = 2.0f;
					c.windSpeed = 7.0f; c.color = glm::vec3(0.75f, 0.08f, 0.06f); c.roughness = 0.7f;
				}
				else if (kind == Kind::Sheet) {
					c.size = glm::vec2(2.2f, 2.2f); c.resolution = 48; c.flat = true; c.pins = Pins::None; c.density = 0.2f; c.bend = 1.0f;
					c.windSpeed = 0.0f; c.friction = 0.8f; c.drag = 0.4f; c.color = glm::vec3(0.86f, 0.85f, 0.82f);
				}
				else {
					c.size = glm::vec2(2.4f, 2.4f); c.resolution = 40; c.flat = true; c.pins = Pins::Corners; c.density = 0.35f; c.bend = 0.3f;
					c.windSpeed = 1.0f; c.tearable = true; c.tearStrain = 1.5f; c.texture = "Textures/fabric/fabric_albedo.png";
					c.tiling = glm::vec2(2.4f); c.color = glm::vec3(1.0f);
				}
				return c;
			}
			static const char* KindName(Kind kind) {
				switch (kind) {
				case Kind::Curtain: return "Curtain";
				case Kind::Flag: return "Flag";
				case Kind::Sheet: return "Sheet";
				default: return "Net";
				}
			}

			// Set by the scene
			bool placed = false;
			std::string placedKey;        // What its surface was made for (a change rebuilds the scene)
			std::string placedLook;       // Its material's values (a change updates the material)
			size_t surface = SIZE_MAX;
			std::shared_ptr<ClothSimulation> simulation;
			bool reset = false;           // Back to its rest shape (and whole again) with the next update
			bool hidden = false;          // Its vertices are hidden (the entity is inactive)
			std::string problem;
		};

		// The entity is an instance of a prefab: an entity tree saved in a file (Prefabs/*.prefab.json), placed any
		// number of times. Its components and everything under it come from the prefab, with this instance's own
		// changes on top (overrides): changing the prefab changes every instance, except where an instance has
		// changed something itself. Its transform and name are its own.
		//
		// Overrides are found by comparing the instance with its prefab (MainRayTracingScene::GetPrefabOverrides);
		// they are kept here (when the scene is saved) as JSON text by key: "path|component|field", where path names
		// the entity under the instance ("" for itself, "Wheel/Hub" below it), "@active" in place of a component is
		// whether it is active, and a key without a field is a whole component added (or removed: null).
		struct PrefabComponent {
			std::string file;
			std::map<std::string, std::string> overrides;
		};

		// C# scripts on the entity (classes deriving from Fox.Script in Scripts/*.cs): while the game plays each gets
		// OnStart, then OnUpdate every frame. Their public fields' values are set here (as text) and saved with the
		// scene; a field not listed keeps the value the class gives it.
		struct ScriptComponent {
			struct Entry {
				std::string className;
				std::map<std::string, std::string> fields;
				int64_t instance = 0; // Its running script while playing (0: none)
			};
			bool enabled = true;
			std::vector<Entry> scripts;
		};

		// The entity gives light. It shines along its -Z axis (as glTF lights do): a directional light's entity
		// is turned to aim it (its position does not matter), point and spot lights are where the entity is.
		struct LightComponent {
			// Area: a rectangle (size, in the entity's XY plane) that glows, seen and sampled as a light: its emitted
			// radiance is colour times intensity, towards the entity's -Z (or both ways, twoSided)
			enum class Type { Directional, Point, Spot, Area };

			bool enabled = true; // Unchecked: dark, without a rebuild
			Type type = Type::Directional;
			glm::vec3 color{ 1.0f };
			// Directional: irradiance on a surface facing it (times colour). Point / spot: intensity, the irradiance
			// it gives 1 m away (falls off with the square of the distance).
			float intensity = 10.0f;
			float angularRadius = 0.27f;   // Directional: apparent radius of its disc in degrees (the real sun 0.27). Larger = softer shadows
			float radius = 0.0f;           // Point / spot: radius of the bulb in metres. 0 = hard shadows
			float innerConeAngle = 20.0f;  // Spot: full light within this angle of its axis (degrees)
			float outerConeAngle = 30.0f;  // Spot: none beyond this one
			glm::vec2 size{ 1.0f, 1.0f };  // Area: width and height in metres (along the entity's X and Y)
			bool twoSided = false;         // Area: glows on both sides (else towards -Z only)

			// Set by the scene when it is placed in the ray tracing scene
			bool placed = false;
			size_t index = 0;                      // In the scene's light buffer
			Fox::Graphics::Vulkan::Light uploaded; // As it was last given to the scene
			// Area: its panel, an emissive object of the scene (its triangles are its lights), as last given
			size_t object = SIZE_MAX;
			glm::mat4 placedMatrix{ 0.0f };
			glm::vec3 placedEmission{ -1.0f };
			bool placedTwoSided = false;

			glm::vec3 Emission() const { return color * std::max(intensity, 0.0f); }
			// Area: the panel's matrix, a unit square scaled to its size in the entity's space
			glm::mat4 PanelMatrix(const glm::mat4& world) const {
				return world * glm::scale(glm::mat4(1.0f), glm::vec3(std::max(size.x, 0.01f), std::max(size.y, 0.01f), 1.0f));
			}

			// The shader's light for an entity with this world matrix
			Fox::Graphics::Vulkan::Light ToLight(const glm::mat4& world, bool shown) const {
				Fox::Graphics::Vulkan::Light light{};
				const glm::vec3 back = glm::vec3(world[2]); // +Z: where it shines from
				const glm::vec3 towardsLight = glm::dot(back, back) > 1e-12f ? glm::normalize(back) : glm::vec3(0.0f, 1.0f, 0.0f);
				light.color = shown ? color * intensity : glm::vec3(0.0f);
				switch (type) {
				case Type::Directional:
					light.type = 0;
					light.normal = towardsLight;
					light.area = glm::radians(std::max(angularRadius, 0.001f));
					break;
				case Type::Point:
				case Type::Spot: {
					light.type = type == Type::Point ? 1 : 2;
					light.position = glm::vec3(world[3]);
					light.normal = -towardsLight;
					light.area = std::max(radius, 0.0f);
					const float outer = glm::radians(glm::clamp(outerConeAngle, 0.1f, 179.0f));
					const float inner = glm::radians(glm::clamp(std::min(innerConeAngle, outerConeAngle - 0.05f), 0.0f, 179.0f));
					light.tangentX = glm::vec3(std::cos(outer), std::cos(inner), 0.0f);
					break;
				}
				}
				return light;
			}

			static bool Same(const Fox::Graphics::Vulkan::Light& a, const Fox::Graphics::Vulkan::Light& b) {
				return a.type == b.type && a.position == b.position && a.normal == b.normal && a.tangentX == b.tangentX
					&& a.color == b.color && a.area == b.area;
			}

			static const char* TypeName(Type type) {
				switch (type) {
				case Type::Directional: return "Directional light";
				case Type::Point: return "Point light";
				case Type::Area: return "Area light";
				default: return "Spot light";
				}
			}
		};
	}
}
