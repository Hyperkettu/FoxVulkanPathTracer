#pragma once

#include <cstdint>

namespace Fox {

	namespace Scripting {

		// The contract between the engine and the C# scripting host (Scripting/FoxScripting, Native.cs mirrors this):
		// the order of the fields is what matters. Strings are UTF-8 and zero terminated; vectors are float arrays.
		//
		// Entities are 64 bit ids: generation << 32 | (index + 1), so 0 is "none".

		enum class ComponentType : int32_t { Mesh = 0, Light, Physics, NavAgent, Volume, Camera, Script, Water, Sound, Destructible, Animator, IK, Morph, Face };

		enum class Property : int32_t {
			PhysicsVelocity = 0,     // vec3, read / write (playing)
			PhysicsAngularVelocity,  // vec3, read / write (playing)
			PhysicsMass,             // read (playing)
			NavTarget,               // vec3, read (write with SetNavTarget)
			NavSpeed,
			NavArrived,              // read
			NavHasTarget,            // read; write 0: no target
			LightColor,              // vec3
			LightIntensity,
			LightEnabled,
			MeshVisible,
			CameraFov,               // degrees
			VolumeDensity,
			VolumeColor,             // vec3
			VolumeGlow,
			PhysicsLayer,            // read / write (playing: moves the body to it)
			PhysicsTrigger,          // read
			SoundVolume,             // The entity's Sound component (applies to it playing too)
			SoundPitch,
			SoundLoop,
			SoundFile,               // Not a number: see SetSoundFile
			CameraEnabled,           // The entity's Camera component: on (of the enabled ones, the highest priority is looked through)
			CameraPriority,
			MeshShapeSize,           // vec3, the entity's shape: a cube's or plane's size, a cylinder's or cone's (radius, height, 0),
			                         // a sphere's (radius, 0, 0). Writing it rebuilds the scene once
		};

		// Camera paths from scripts (NativeApi::CameraPathControl)
		enum class CameraPathAction : int32_t {
			Play = 0,   // name: that path (else the active one); from where it is, from the start once it ended. 1 if it can be flown
			Pause,      // Stops where it is (Play goes on from there)
			Stop,       // Stops and goes back to the start
			Seek,       // value: seconds into it (paused: the camera is put there)
			IsPlaying,
			Time,       // Seconds into the active path
			Duration,   // Seconds of one flight of the active path (name: of that one)
			Find,       // The index of the path of that name, -1 if none
			Count,
		};

		// Cutscenes from scripts (NativeApi::CutsceneControl); name: a cutscene of the scene
		enum class CutsceneAction : int32_t {
			Play = 0,   // name; 1 if it started (the game is playing and there is such a cutscene)
			Stop,       // Ends the playing one where it is
			Skip,       // To its end: what is left happens at once
			Pause,      // value != 0: paused, 0: going on
			IsPlaying,  // name: that one (else any)
			Time,       // Seconds into the playing one
			Duration,   // name: of that one (else the playing one)
			Exists,     // name
			Count,
			Seek,       // value: seconds into the playing one (events before it do not happen)
			IsPaused,
		};

		// Destructibles from scripts (NativeApi::DestructibleControl)
		enum class DestructibleAction : int32_t {
			BreakAll = 0, // Every piece off (playing); returns how many broke
			Repair,       // Whole again where it stands (playing)
			Pieces,       // How many pieces it has
			Broken,       // How many are broken off (and not yet gone)
			Clusters,     // How many rigid bodies its pieces are in
			IsIntact,     // 1: nothing broken yet
			GetStrength,  // The damage a piece takes before it breaks off
			SetStrength,  // value
			GetAnchored,  // 1: pieces on its bottom hold
			SetAnchored,  // value != 0 (takes effect when play starts, or on Repair)
		};

		// Skeletal animation from scripts (NativeApi::AnimatorControl): the entity's AnimatorComponent
		enum class AnimatorAction : int32_t {
			Play = 0,   // name: a clip (its name or file); value: fade seconds (< 0: the Animator's); loops as the clip says. 1 if found
			PlayLoop,   // ... repeating
			PlayOnce,   // ... once, holding its last pose
			Stop,       // Back to the rest pose over value seconds (< 0: the Animator's fade)
			Pause,
			Resume,
			IsPlaying,  // 1: a looping clip, or one not at its end
			IsPaused,
			GetTime,    // Seconds into the clip
			SetTime,    // value
			Duration,   // Of the clip called name, else of the one playing
			GetSpeed,
			SetSpeed,   // value (1: as made; negative: backwards)
			ClipCount,
			HasClip,    // name
			JointCount, // 0: the model is not rigged
			SetParameter, // The state machine's parameter name to value (booleans 0 / 1)
			GetParameter, // name
			SetTrigger,   // name: 1 until a transition uses it
			PlayState,    // name: into that state over value seconds (< 0: the Animator's fade); 1 if found
			HasStateMachine,
		};
		// Node materials from scripts (NativeApi::MaterialControl): the entity's MaterialComponent, and parameters of
		// material files for everything using them. value4: in (Set) or out (Get), four floats.
		enum class MaterialAction : int32_t {
			Has = 0,          // 1: the entity has a Material component
			Assign,           // file on slot (-1: every slot); adds the component
			Remove,           // the component
			SetParameter,     // name, value4: for this entity alone
			GetParameter,     // name -> value4 (its own, else the material's); returns 1 if the material has it
			ResetParameter,   // name: back to the material's
			SetGlobal,        // file, name, value4: for everything using the material
			GetGlobal,        // file, name -> value4
			Enabled,          // slot 0 / 1; < 0: just ask
			SlotCount,        // material slots of its model (1: a sphere)
			Exists,           // file: 1 if it is a material that can be read
		};
		// Particles from scripts (NativeApi::ParticleControl): the entity's ParticleComponent; Enabled, Restart, Paused,
		// Burst, Speed and Alive act on its descendants' too (a composite effect plays as one). Settings are named as in
		// effect files and scene files ("rate", "gravity", "colors", ...); their values are JSON ("2.5", "[1, 0.5, 0]",
		// "\"lit\"").
		enum class ParticleAction : int32_t {
			Has = 0,     // 1: it emits (it or its descendants)
			Enabled,     // value 0 / 1; < 0: just ask
			Restart,     // every particle gone, every cycle from the start
			Paused,      // value 0 / 1; < 0: just ask
			Burst,       // value: this many at once
			Alive,       // particles alive now
			SetSetting,  // name, text: its JSON value; returns 1 if it took it
			GetSetting,  // name -> its JSON value into buffer; returns its length (-1: no such setting)
			Speed,       // value: its simulation speed (1 normal); < 0: just ask
			UseEffect,   // text: a built-in effect or effect file: this emitter takes its first emitter's settings
		};

		// ScriptApi UIControl: the UI elements on the screen
		enum class UIAction : int32_t {
			GetOffset = 0, // its layout's offset (reference pixels) into xy; 0 if it is not a UI element
			SetOffset,
			GetPosition,   // its pivot on the screen (pixels) into xy; 0 if it was not drawn
			SetPosition,
			GetSize,       // pixels, into xy
			Contains,      // xy is on it
			Draggable,     // xy[0] 0 / 1: the player may drag it (adds the component); < 0: just ask
			Dragging,
			DragStarted,   // this frame
			Dropped,       // this frame
			SetSize,       // its layout's size (reference pixels) from xy
		};
		// Morph targets from scripts (NativeApi::MorphControl): the entity's MorphComponent. name: a target
		enum class MorphAction : int32_t {
			Get = 0,    // its weight now
			Set,        // value: kept until cleared
			Clear,      // back to the file's default
			Count,      // targets of the model
			Has,        // 1: the model has the target
			WaveOn,     // value != 0: its waves play
			GetEnabled, SetEnabled,
			// Its face (FaceComponent, added if it has none)
			SetExpression, // name: an expression (empty: Neutral), value: its weight; 1 if it has it
			Say,           // name: the line, value: seconds (0: at the face's speech rate); 1 if it says something
			StopTalking,
			IsTalking,
			LookAt,        // name: an entity the eyes follow ("Camera": the view; empty: the gaze)
			GazeYaw,       // value: degrees, + to its left (the eyes stop following anything)
			GazePitch,     // value: degrees, + up
		};
		// Inverse kinematics from scripts (NativeApi::IKControl): the entity's IKComponent. name: a goal's name (goal
		// actions) or a joint (target actions: the target's joint); vec3: a point (world, or offset in the target's frame);
		// other: a target entity (0: none, vec3 is a world point)
		enum class IKAction : int32_t {
			GetEnabled = 0, SetEnabled,   // value
			GetWeight, SetWeight,         // value 0..1
			GetFeet, SetFeet,             // value != 0: feet on the ground
			LookAt,                       // looks at other (its joint name) or the point; on
			StopLooking,                  // fades out
			GetLookWeight, SetLookWeight,
			AimAt,                        // aims at other (its joint name) or the point; on
			StopAiming,                   // keeps holding the weapon
			GetAimWeight, SetAimWeight,
			SetWeapon,                    // other: the entity held in the aiming hand (0: none)
			SetSupportHand,               // value != 0: the other hand on the weapon
			GoalTarget,                   // name: the goal; other (its joint: none) or the point; on. 0: no such goal
			GoalOff,                      // name
			GetGoalWeight, SetGoalWeight, // name, value
			GoalCount,
			HasGoal,                      // name
			IsLooking, IsAiming,          // 1 while their blend is above zero
		};

		// Contact events to scripts (ManagedApi::Contact)
		// Break: the entity's DestructibleComponent lost pieces (data7 = point (3), how many pieces)
		enum class ContactKind : int32_t { CollisionEnter = 0, CollisionExit, TriggerEnter, TriggerExit, Break };

		// Shapes for casts and overlaps: size4 = radius (sphere), half extents (box), radius and half height (capsule, along y)
		enum class QueryShapeType : int32_t { Sphere = 0, Box, Capsule };

		// NativeApi::SceneControl: what (Scene in Engine.cs)
		enum class SceneAction : int32_t { Keep = 0, DontKeep, IsKept, IsLoading, IsWaiting, Forget };

		// The engine's functions (ScriptBindings in MainRayTracingSceneScripting.cpp)
		struct NativeApi {
			void (*Log)(int32_t level, const char* message); // 0 info, 1 warning, 2 error

			uint64_t (*FindEntity)(const char* name);
			int32_t (*IsValid)(uint64_t entity);
			int32_t (*GetName)(uint64_t entity, char* buffer, int32_t capacity); // Length (bytes, without the zero)
			void (*SetName)(uint64_t entity, const char* name);
			int32_t (*GetActive)(uint64_t entity);
			void (*SetActive)(uint64_t entity, int32_t active);
			uint64_t (*GetParent)(uint64_t entity);
			void (*SetParent)(uint64_t entity, uint64_t parent);  // Keeps its world transform
			int32_t (*GetChildren)(uint64_t entity, uint64_t* children, int32_t capacity); // How many there are
			// Position (3), rotation (quaternion x y z w), scale (3): world (1) or relative to the parent (0)
			void (*GetTransform)(uint64_t entity, int32_t world, float* transform10);
			void (*SetTransform)(uint64_t entity, int32_t world, const float* transform10);

			uint64_t (*CreateEntity)(const char* name, uint64_t parent);
			uint64_t (*Spawn)(const char* what, const float* position3);
			uint64_t (*Duplicate)(uint64_t entity);
			void (*Destroy)(uint64_t entity);

			int32_t (*HasComponent)(uint64_t entity, int32_t type);
			int32_t (*AddComponent)(uint64_t entity, int32_t type);
			void (*RemoveComponent)(uint64_t entity, int32_t type);
			int32_t (*GetProperty)(uint64_t entity, int32_t property, float* value4);
			int32_t (*SetProperty)(uint64_t entity, int32_t property, const float* value4);
			void (*AddImpulse)(uint64_t entity, const float* linear3, const float* angular3); // Either may be null
			int32_t (*AddScript)(uint64_t entity, const char* className);
			void (*SetNavTarget)(uint64_t entity, const float* target3);

			// The first physics body or ground along the ray: hit7 = point (3), normal (3), distance
			int32_t (*Raycast)(const float* origin3, const float* direction3, float maxDistance, uint64_t ignore, uint64_t* entity, float* hit7);

			int32_t (*GetKey)(int32_t scancode, int32_t mode);   // mode 0: held, 1: pressed this frame, 2: released this frame
			int32_t (*GetMouseButton)(int32_t button, int32_t mode); // 0 left, 1 middle, 2 right
			void (*GetMouse)(float* value4);                     // Delta x, y this frame; position x, y
			void (*GetTime)(double* value4);                     // Game time, delta, time scale, frame
			uint64_t (*GetGameCamera)();

			// Queries (physics bodies while playing; the ground only otherwise). Hits are point (3), normal (3), distance;
			// entity 0 for the ground. They return how many there were (filling up to capacity, nearest first).
			int32_t (*RaycastAll)(const float* origin3, const float* direction3, float maxDistance, uint32_t layerMask, uint64_t ignore,
				int32_t triggers, uint64_t* entities, float* hits7, int32_t capacity);
			int32_t (*ShapeCast)(int32_t shape, const float* size4, const float* origin3, const float* rotation4, const float* direction3,
				float maxDistance, uint32_t layerMask, uint64_t ignore, int32_t triggers, uint64_t* entity, float* hit7);
			int32_t (*Overlap)(int32_t shape, const float* size4, const float* center3, const float* rotation4, uint32_t layerMask,
				uint64_t ignore, int32_t triggers, uint64_t* entities, int32_t capacity);
			int32_t (*GetLayerName)(int32_t layer, char* buffer, int32_t capacity);
			int32_t (*LayerFromName)(const char* name); // -1: none of that name

			// Named input (Settings/Input.json): an action held / pressed / released (mode as GetKey), an axis -1..1
			int32_t (*GetAction)(const char* name, int32_t mode);
			float (*GetAxis)(const char* name);

			// Sound (Audio/AudioEngine.h). Handles are 0 when nothing plays.
			int64_t (*PlaySound)(const char* file, int32_t spatial, const float* position3, float volume, float pitch, int32_t loop,
				float minDistance, float maxDistance);
			void (*StopSound)(int64_t sound, float fadeSeconds);
			int32_t (*SoundIsPlaying)(int64_t sound);
			void (*SetSoundParameter)(int64_t sound, int32_t parameter, const float* value3); // 0 volume, 1 pitch, 2 position
			int64_t (*PlayMusic)(const char* file, int32_t loop, float volume, float fadeSeconds);
			void (*StopMusic)(float fadeSeconds);
			float (*GetBusVolume)(int32_t bus);                  // 0 master, 1 music, 2 effects
			void (*SetBusVolume)(int32_t bus, float volume);
			int32_t (*EntitySound)(uint64_t entity, int32_t action); // 0 play, 1 stop, 2 is it playing
			void (*SetSoundFile)(uint64_t entity, const char* file);
			void (*SetText)(uint64_t entity, const char* text); // TextComponent (UI or world)
			void (*PlayUIAnimation)(uint64_t entity, int32_t play); // 1: from the start, 0: stop
			int32_t (*UIClicked)(uint64_t entity);                  // Its UI button was clicked this frame
			// UI layout state machines (UIStateMachineComponent): go to a state ("State" or "Machine: State", from the
			// machine on or above the entity), and the state it is in or going to (its name into buffer; its length)
			void (*SetUIState)(uint64_t entity, const char* state);
			int32_t (*GetUIState)(uint64_t entity, char* buffer, int32_t capacity);
			// Camera paths (CameraPathAction); while one plays it is what the game looks through (a cutscene)
			float (*CameraPathControl)(int32_t action, const char* name, float value);
			// The view (the camera looked through, as last drawn): a point of the screen (pixels, from its top left) to a
			// ray (origin, direction: 6 floats), a world point to the screen (x, y, distance in front; 0 if behind the
			// camera), and the screen's size in pixels (width, height)
			void (*ScreenToRay)(const float* point2, float* ray6);
			int32_t (*WorldToScreen)(const float* point3, float* screen3);
			void (*GetScreenSize)(float* size2);
			// Destruction (DestructibleComponent, while playing): strain to the entity's pieces around a point (amount
			// at the point, nothing at radius; returns the pieces broken off), an explosion (damage to every destructible
			// around, and every dynamic body within radius thrown away at up to speed m/s; returns the pieces broken
			// off), and DestructibleAction
			int32_t (*DamageDestructible)(uint64_t entity, const float* point3, float amount, float radius);
			int32_t (*Explode)(const float* point3, float radius, float damage, float speed);
			float (*DestructibleControl)(uint64_t entity, int32_t action, float value);
			// Skeletal animation (AnimatorAction); names of the clip playing (what 0), of clip index (1) and of joint index (2)
			// into buffer (their length); a joint's world transform as posed now (transform10 as GetTransform; 0: no joint)
			float (*AnimatorControl)(uint64_t entity, int32_t action, const char* name, float value);
			int32_t (*GetAnimatorName)(uint64_t entity, int32_t what, int32_t index, char* buffer, int32_t capacity);
			int32_t (*GetJointTransform)(uint64_t entity, const char* joint, float* transform10);
			// The mouse pointer is over a game UI button (a click there is the button's, not the world's)
			int32_t (*PointerOverUI)();
			// value 0 / 1: the mouse pointer is captured (looks around) / free to click, outside edit mode; < 0: just ask
			int32_t (*PointerFree)(int32_t value);
			// Inverse kinematics (IKAction)
			float (*IKControl)(uint64_t entity, int32_t action, const char* name, const float* vec3, uint64_t other, float value);
			// Morph targets (MorphAction)
			float (*MorphControl)(uint64_t entity, int32_t action, const char* name, float value);
			// Cutscenes (CutsceneAction), and the name of the one playing (its length; 0: none)
			float (*CutsceneControl)(int32_t action, const char* name, float value);
			int32_t (*GetPlayingCutscene)(char* buffer, int32_t capacity);
			// The mouse cursor (CursorAction): Set (text: an image, a, b: its hotspot), Reset (the scene's again), Visible
			// (a 0 / 1; < 0: just ask; returns 1 if shown), Image (the one in use into text, a: its capacity; its length)
			int32_t (*CursorControl)(int32_t action, char* text, int32_t a, int32_t b);
			// Node materials (MaterialAction), and the material file of a slot of the entity (-1: the one for every slot;
			// its length into buffer)
			float (*MaterialControl)(uint64_t entity, int32_t action, const char* file, const char* name, float* value4, int32_t slot);
			int32_t (*GetMaterialFile)(uint64_t entity, int32_t slot, char* buffer, int32_t capacity);
			// Particles (ParticleAction); buffer: GetSetting's answer
			float (*ParticleControl)(uint64_t entity, int32_t action, const char* name, const char* text, float value, char* buffer, int32_t capacity);
			// A particle effect (built in, or an effect file) at position (under parent when not 0): its root entity (0: none)
			uint64_t (*SpawnEffect)(const char* name, const float* position, uint64_t parent);
			// The built-in effects' names and the effect files, one a line; its length
			int32_t (*ListEffects)(char* buffer, int32_t capacity);
			// Time of day (TimeOfDayAction): set when set is 1 (value), the value now
			float (*TimeOfDayControl)(int32_t action, int32_t set, float value);
			// A text's font file: set when set is not null ("" the default; a bare file name is looked for in Fonts/);
			// the font it uses now, its length
			int32_t (*TextFont)(uint64_t entity, const char* set, char* buffer, int32_t capacity);
			// The font files in Fonts/, one a line; its length
			int32_t (*ListFonts)(char* buffer, int32_t capacity);
			// The screen's UI elements (UIAction; xy: the action's point, or its answer), and one of them (what 0: the
			// topmost at xy, not the entity; 1: what the entity was dropped on this frame; 2: the one the player drags)
			float (*UIControl)(uint64_t entity, int32_t action, float* xy);
			uint64_t (*UIElement)(int32_t what, uint64_t entity, const float* xy);
			// Another scene: at, an entity of it the first kept entity is placed at; keep: the scene left waits as it is;
			// fade in seconds; text, shown while it loads, and a picture over the whole screen ("": black). 0: there is no such scene.
			int32_t (*LoadScene)(const char* file, const char* at, int32_t keep, float fade, const char* text, const char* picture);
			int32_t (*SceneControl)(int32_t action, uint64_t entity, const char* file); // SceneAction
			// The scene the game is in (Scenes/....json); its length
			int32_t (*GetSceneFile)(char* buffer, int32_t capacity);
			// The culling grid (0 on, 1 cell size, 2 margin, 3 view distance; read only: 4 cells in use, 5 cells, 6 instances
			// kept, 7 instances culled, 8 CPU milliseconds): set when set is 1 (value), the value now
			float (*GridCullControl)(int32_t action, int32_t set, float value);
			// The GPU's milliseconds in a section of the frame ("trace", "tlas"...; "": the whole frame), or the CPU's
			// ("cpu:scene update"...; "cpu:" its work without the waits, "cpu:frame" everything)
			float (*GpuTime)(const char* section);
			// The zoom blur: 0 set the strength (a; below 0 the scene's), 1 set the centre (a, b: 0..1 from the top left; a
			// below 0 the scene's), 2 the strength now, 3 and 4 the centre now. The screen's view (Screen.View): 5 set it (a: 0
			// the image, 1 world normals, 2 view normals; below 0 the editor's), 6 the one set (-1: none)
			float (*ZoomBlurControl)(int32_t action, float a, float b);
			// The entity's behaviour tree (BehaviorTreeComponent): 0 set blackboard value name, 1 get it, 2 enable (value),
			// 3 enabled?, 4 restart, 5 is the action called name running?, 6 has it a behaviour tree?
			float (*BehaviorControl)(uint64_t entity, int32_t action, const char* name, float value);
			// The action its tree is running now (empty: none); length in bytes
			int32_t (*GetBehaviorActive)(uint64_t entity, char* buffer, int32_t capacity);
			// The glowing border around the entity's mesh and those under it (MeshComponent::outlineStrength): color3 as
			// displayed, strength 0 (none) .. 1, width in pixels at 1080p. Returns how many meshes took it.
			int32_t (*SetOutline)(uint64_t entity, const float* color3, float strength, float width);
			// The renderer's settings (kept in Settings/Render.json): 0 the texture quality (0 low, 1 medium, 2 high, 3 very
			// high, 4 ultra high), 1 set it. Read only: 2 the textures' MiB of video memory, 3 the GPU's MiB, 4 MiB the game uses.
			// The game's own quality, in place of the engine's preset while it plays (read, set): 5, 6 the render resolution
			// (0 ultra performance .. 4 native), 7, 8 light bounces, 9, 10 frames per second at most (0: any), 11, 12 detailed
			// water. Read only: 13 whether it was ever set, 14 MiB the system lets the game use, 15 the resolution rendered at
			// now, 16 why it is lighter now (1 battery, 2 heat), 17 what was lowered for lack of video memory (1 textures, 2 the
			// resolution); 18 forgets that; 19 a laptop or mid-range GPU, 20 DLSS makes the image
			float (*GraphicsControl)(int32_t action, float value);
			// MiB of video memory the game takes in a scene (Scenes/....json) at a texture quality and resolution (-1: now's), as
			// measured when it was last played; below 0: it never was. part: 0 all, 1 its textures, 2 whether it fits (1, 0)
			float (*SceneMemory)(const char* file, int32_t quality, int32_t resolution, int32_t part);
		};

		// The scripting host's functions (Host.cs; Bootstrap fills them in)
		struct ManagedApi {
			int32_t (*Initialize)(const NativeApi* api, const char* scriptsDirectory); // Compiles the scripts
			int32_t (*Reload)();                                  // Compiles them again; running ones carry over
			int64_t (*CreateInstance)(uint64_t entity, const char* className, const char* fieldsJson); // 0: failed
			void (*DestroyInstance)(int64_t instance);
			void (*Update)(float deltaTime);
			void (*StopAll)();
			int32_t (*GetInfo)(char* buffer, int32_t capacity);  // JSON of classes, fields and errors (see Host.GetInfo)
			// A contact or trigger began or ended for the entity (ContactKind): data7 = point, normal (away from other), speed
			void (*Contact)(uint64_t entity, int32_t kind, uint64_t other, const float* data7);
			// A named event of the entity: kind 0, an animation event (name; detail: the clip); kind 1, a cutscene's
			// event (detail: the cutscene); 2 a cutscene started (name), 3 it ended (detail "skipped" if it was).
			// Kind 4: the game is in another scene now (name), for the scripts that came along or waited in it.
			// Kind 5: its behaviour tree reached an Event node (name; detail: the node's detail).
			// entity 0: every script hears it
			void (*Event)(uint64_t entity, int32_t kind, const char* name, const char* detail);
		};
	}
}
