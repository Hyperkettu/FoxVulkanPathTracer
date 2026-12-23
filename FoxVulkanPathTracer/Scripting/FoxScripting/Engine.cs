// The API C# scripts see: Script (derive from it), Entity and its components, Scene, Input, Time, Debug.
// Vectors and rotations are System.Numerics (Vector3, Quaternion). Metres, seconds, degrees where it says so.

using System;
using System.Collections.Generic;
using System.Numerics;
using Fox.Interop;

namespace Fox
{
    /// <summary>
    /// A script: derive from it, put the file in Scripts/, and add it to an entity (Inspector > Add Component >
    /// Script). While the game plays (F5) it gets OnStart once, then OnUpdate every frame of game time. Its public
    /// fields (float, int, bool, string, Vector3) show in the Inspector and are saved with the scene. Saving the file
    /// reloads it, also while playing: fields keep their values and OnReload is called.
    /// </summary>
    public abstract class Script
    {
        /// <summary>The entity it is on (a field, so Entity.Position = ... works)</summary>
        public Entity Entity;

        /// <summary>Before its first update (when play starts, or when it is added while playing)</summary>
        public virtual void OnStart() { }

        /// <summary>Every frame of game time (not while paused); deltaTime in seconds, scaled by the game speed</summary>
        public virtual void OnUpdate(float deltaTime) { }

        /// <summary>Play stopped, or its entity or script was removed</summary>
        public virtual void OnStop() { }

        /// <summary>Its file was saved and reloaded while playing (fields were carried over)</summary>
        public virtual void OnReload() { }

        /// <summary>Its body started touching another (or the ground: Other is None). Needs a Physics component.</summary>
        public virtual void OnCollisionEnter(Collision collision) { }
        /// <summary>It stopped touching it (only Other is set)</summary>
        public virtual void OnCollisionExit(Collision collision) { }
        /// <summary>Something entered its trigger, or it entered a trigger (either one is a trigger body)</summary>
        public virtual void OnTriggerEnter(Entity other) { }
        public virtual void OnTriggerExit(Entity other) { }
        /// <summary>Its Destructible component lost pieces (hit, damaged, blown up or broken by a script)</summary>
        public virtual void OnBreak(BreakInfo info) { }
        /// <summary>Its Animator's clip passed one of its events (a footstep): the event's name and the clip's</summary>
        public virtual void OnAnimationEvent(string name, string clip) { }
        /// <summary>A cutscene reached one of its script events (sent to this entity, or to every script): the event's name and the cutscene's</summary>
        public virtual void OnCutsceneEvent(string name, string cutscene) { }
        /// <summary>Its behaviour tree reached an Event node: the node's text and detail ("caught", "alarm")</summary>
        public virtual void OnBehaviorEvent(string name, string detail) { }
        /// <summary>A cutscene started playing (every script hears it)</summary>
        public virtual void OnCutsceneStart(string cutscene) { }
        /// <summary>A cutscene ended: played to its end, stopped, or skipped by the player</summary>
        public virtual void OnCutsceneEnd(string cutscene, bool skipped) { }
        /// <summary>
        /// The game is in another scene now (Scene.Load), and this script was running before: its entity came along
        /// (Scene.Keep), or waited in the scene the game is back in (Scene.Load with keep). scene: "Scenes/name.json".
        /// </summary>
        public virtual void OnSceneChanged(string scene) { }

        // Shortcuts to its entity
        public Vector3 Position { get => Entity.Position; set => Entity.Position = value; }
        public Quaternion Rotation { get => Entity.Rotation; set => Entity.Rotation = value; }
    }

    public enum ComponentType
    {
        Mesh = 0,
        Light = 1,
        Physics = 2,
        NavAgent = 3,
        Volume = 4,
        Camera = 5,
        Script = 6,
        Water = 7,
        Sound = 8,
        Destructible = 9,
        Animator = 10,
        IK = 11,
        Morph = 12,
        Face = 13,
    }

    /// <summary>SDL scancodes: where the key is on a US layout</summary>
    public enum Key
    {
        A = 4, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
        D1 = 30, D2, D3, D4, D5, D6, D7, D8, D9, D0,
        Return = 40, Escape = 41, Backspace = 42, Tab = 43, Space = 44,
        Right = 79, Left = 80, Down = 81, Up = 82,
        LeftControl = 224, LeftShift = 225, LeftAlt = 226, RightControl = 228, RightShift = 229, RightAlt = 230,
    }

    /// <summary>A contact: what it touched, where, which way it is pushed (away from Other) and how hard they met</summary>
    public struct Collision
    {
        public Entity Other;
        public Vector3 Point;
        public Vector3 Normal;
        public float Speed;     // m/s along the normal
    }

    /// <summary>Pieces broke off a destructible: how many, and where the damage was</summary>
    public struct BreakInfo
    {
        public Vector3 Point;
        public int Pieces;
    }

    public struct RaycastHit
    {
        public Entity Entity;   // What it hit (None for the ground)
        public Vector3 Point;
        public Vector3 Normal;
        public float Distance;
    }

    /// <summary>An entity of the scene (a handle: it stops being valid when the entity is destroyed). default is None.</summary>
    public readonly unsafe struct Entity : IEquatable<Entity>
    {
        public readonly ulong Id;
        public static readonly Entity None = default;

        public Entity(ulong id) { Id = id; }

        public bool IsValid => Id != 0 && Native.Api != null && Native.Api->IsValid(Id) != 0;
        public static implicit operator bool(Entity entity) => entity.IsValid;

        public string Name
        {
            get
            {
                byte* buffer = stackalloc byte[256];
                int length = Native.Api->GetName(Id, buffer, 256);
                return System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 255));
            }
            set { fixed (byte* p = Native.Utf8(value)) Native.Api->SetName(Id, p); }
        }

        /// <summary>Whether it (and everything under it) is in the scene; inactive entities are hidden and do nothing</summary>
        public bool Active
        {
            get => Native.Api->GetActive(Id) != 0;
            set => Native.Api->SetActive(Id, value ? 1 : 0);
        }

        public Entity Parent
        {
            get => new Entity(Native.Api->GetParent(Id));
            set => Native.Api->SetParent(Id, value.Id);
        }

        public Entity[] Children
        {
            get
            {
                int count = Native.Api->GetChildren(Id, null, 0);
                var ids = new ulong[count];
                fixed (ulong* p = ids) Native.Api->GetChildren(Id, p, count);
                return Array.ConvertAll(ids, id => new Entity(id));
            }
        }

        // --- Transform ---

        private void Get(bool world, out Vector3 position, out Quaternion rotation, out Vector3 scale)
        {
            float* t = stackalloc float[10];
            Native.Api->GetTransform(Id, world ? 1 : 0, t);
            position = new Vector3(t[0], t[1], t[2]);
            rotation = new Quaternion(t[3], t[4], t[5], t[6]);
            scale = new Vector3(t[7], t[8], t[9]);
        }

        private void Set(bool world, Vector3 position, Quaternion rotation, Vector3 scale)
        {
            float* t = stackalloc float[10] { position.X, position.Y, position.Z, rotation.X, rotation.Y, rotation.Z, rotation.W, scale.X, scale.Y, scale.Z };
            Native.Api->SetTransform(Id, world ? 1 : 0, t);
        }

        /// <summary>World position</summary>
        public Vector3 Position
        {
            get { Get(true, out var p, out _, out _); return p; }
            set { Get(true, out _, out var r, out var s); Set(true, value, r, s); }
        }

        /// <summary>World rotation</summary>
        public Quaternion Rotation
        {
            get { Get(true, out _, out var r, out _); return r; }
            set { Get(true, out var p, out _, out var s); Set(true, p, value, s); }
        }

        /// <summary>Scale relative to its parent</summary>
        public Vector3 Scale
        {
            get { Get(false, out _, out _, out var s); return s; }
            set { Get(false, out var p, out var r, out _); Set(false, p, r, value); }
        }

        public Vector3 LocalPosition
        {
            get { Get(false, out var p, out _, out _); return p; }
            set { Get(false, out _, out var r, out var s); Set(false, value, r, s); }
        }

        public Quaternion LocalRotation
        {
            get { Get(false, out _, out var r, out _); return r; }
            set { Get(false, out var p, out _, out var s); Set(false, p, value, s); }
        }

        /// <summary>Its +Z axis in the world: the front of glTF models and of agents. Cameras and lights look along -Forward.</summary>
        public Vector3 Forward => Vector3.Transform(Vector3.UnitZ, Rotation);
        public Vector3 Up => Vector3.Transform(Vector3.UnitY, Rotation);
        /// <summary>Its +X axis in the world</summary>
        public Vector3 Right => Vector3.Transform(Vector3.UnitX, Rotation);

        public void Translate(Vector3 offset) => Position += offset;

        /// <summary>Turns it about a world axis</summary>
        public void Rotate(Vector3 axis, float degrees) =>
            Rotation = Quaternion.Normalize(Quaternion.CreateFromAxisAngle(Vector3.Normalize(axis), degrees * MathF.PI / 180.0f) * Rotation);

        /// <summary>Turns it so its Forward (+Z) points at a world point (staying upright)</summary>
        public void LookAt(Vector3 target)
        {
            Vector3 direction = target - Position;
            if (direction.LengthSquared() < 1e-12f) return;
            float yaw = MathF.Atan2(direction.X, direction.Z);
            float pitch = -MathF.Asin(Math.Clamp(Vector3.Normalize(direction).Y, -1.0f, 1.0f));
            Rotation = Quaternion.CreateFromYawPitchRoll(yaw, pitch, 0.0f);
        }

        /// <summary>Turns it so its -Z (where cameras and lights look) points at a world point (staying upright)</summary>
        public void AimAt(Vector3 target) => LookAt(Position - (target - Position));

        // --- Life ---

        /// <summary>Removes it and everything under it from the scene (it comes back when play stops)</summary>
        public void Destroy() => Native.Api->Destroy(Id);

        /// <summary>A copy of it and everything under it (meshes in it make the scene rebuild once: keep a few hidden and show them instead when it matters)</summary>
        public Entity Duplicate() => new Entity(Native.Api->Duplicate(Id));

        // --- Components ---

        public bool Has(ComponentType type) => Native.Api->HasComponent(Id, (int)type) != 0;
        public bool Add(ComponentType type) => Native.Api->AddComponent(Id, (int)type) != 0;
        public void Remove(ComponentType type) => Native.Api->RemoveComponent(Id, (int)type);

        public PhysicsBody Physics => new PhysicsBody(this);
        public NavAgent Agent => new NavAgent(this);
        public Light Light => new Light(this);
        public MeshView Mesh => new MeshView(this);
        public CameraView Camera => new CameraView(this);
        public VolumeView Volume => new VolumeView(this);
        public SoundEmitter Sound => new SoundEmitter(this);
        public Destructible Destructible => new Destructible(this);
        /// <summary>Its Animator: the animation clips its rigged model plays</summary>
        public Animator Animator => new Animator(this);
        /// <summary>Its behaviour tree: the blackboard values its nodes compare and set, what it is doing</summary>
        public Behavior Behavior => new Behavior(this);
        /// <summary>Its IK: feet on the ground, looking and aiming at things, goals of its own for hands and chains</summary>
        public IK IK => new IK(this);
        /// <summary>Its Morph: the weights of its model's morph targets (blend shapes)</summary>
        public Morph Morph => new Morph(this);
        /// <summary>Its Face: expressions, talking (the mouth follows a line's text) and blinking, on its morph targets</summary>
        public Face Face => new Face(this);
        /// <summary>Its Material: node materials (Materials/*.foxmat) over its model's own, and their parameters</summary>
        public EntityMaterial Material => new EntityMaterial(this);
        /// <summary>
        /// A glowing border around it (its mesh and those of the entities under it) in the image, to show the player it can
        /// be used. color: as displayed, 0..1; strength: 0 (none) to 1, to fade it in or pulse it; width: how far the glow
        /// reaches, in pixels on a 1080 pixels high display. No rebuild; back to the scene's when play stops.
        /// </summary>
        public unsafe void SetOutline(Vector3 color, float strength = 1.0f, float width = 20.0f)
        {
            float* c = stackalloc float[3] { color.X, color.Y, color.Z };
            Native.Api->SetOutline(Id, c, strength, width);
        }
        /// <summary>No glowing border any more</summary>
        public void ClearOutline() => SetOutline(Vector3.One, 0.0f);
        /// <summary>Its Particles: the effect it (and its children) give off: play, pause, restart, burst, and every setting</summary>
        public EntityParticles Particles => new EntityParticles(this);

        /// <summary>A script of this class on it (null: none)</summary>
        public T GetScript<T>() where T : Script => Host.FindScript<T>(this);

        /// <summary>Adds a script by its class name (it starts before its first update)</summary>
        public bool AddScript(string className) { fixed (byte* p = Native.Utf8(className)) return Native.Api->AddScript(Id, p) != 0; }
        public bool AddScript<T>() where T : Script => AddScript(typeof(T).Name);

        public static Entity Find(string name) { fixed (byte* p = Native.Utf8(name)) return new Entity(Native.Api->FindEntity(p)); }
        public static Entity Create(string name, Entity parent = default)
        {
            fixed (byte* p = Native.Utf8(name)) return new Entity(Native.Api->CreateEntity(p, parent.Id));
        }

        internal Vector4 GetProperty(PropertyId property)
        {
            float* v = stackalloc float[4];
            Native.Api->GetProperty(Id, (int)property, v);
            return new Vector4(v[0], v[1], v[2], v[3]);
        }

        internal void SetProperty(PropertyId property, Vector4 value)
        {
            float* v = stackalloc float[4] { value.X, value.Y, value.Z, value.W };
            Native.Api->SetProperty(Id, (int)property, v);
        }

        internal static Vector3 Xyz(Vector4 v) => new Vector3(v.X, v.Y, v.Z);
        internal static Vector4 W(Vector3 v) => new Vector4(v, 0.0f);
        internal static Vector4 W(float v) => new Vector4(v, 0.0f, 0.0f, 0.0f);

        public bool Equals(Entity other) => Id == other.Id;
        public override bool Equals(object obj) => obj is Entity other && Equals(other);
        public override int GetHashCode() => Id.GetHashCode();
        public static bool operator ==(Entity a, Entity b) => a.Id == b.Id;
        public static bool operator !=(Entity a, Entity b) => a.Id != b.Id;
        public override string ToString() => IsValid ? Name : "(none)";
    }

    /// <summary>
    /// Its Destructible component: a box fractured into pieces that break off under damage (Chaos-style). Damage and
    /// breaking work while the game plays; hits and explosions damage it by themselves.
    /// </summary>
    public sealed unsafe class Destructible
    {
        private readonly Entity entity;
        internal Destructible(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Destructible);

        private float Control(int action, float value = 0.0f) => Native.Api->DestructibleControl(entity.Id, action, value);

        /// <summary>Strain to the pieces around a world point: amount at the point, falling off to nothing at radius.
        /// A piece strained past Strength breaks off. Returns how many broke off.</summary>
        public int Damage(Vector3 point, float amount, float radius = 1.0f)
        {
            float* p = stackalloc float[3] { point.X, point.Y, point.Z };
            return Native.Api->DamageDestructible(entity.Id, p, amount, radius);
        }
        /// <summary>Every piece off at once (chunks fly together). Returns how many broke off.</summary>
        public int BreakAll() => (int)Control(0);
        /// <summary>Whole again, where it stands</summary>
        public bool Repair() => Control(1) != 0.0f;
        public int Pieces => (int)Control(2);
        /// <summary>Pieces broken off and still around (debris fades away after its lifetime)</summary>
        public int BrokenPieces => (int)Control(3);
        /// <summary>How many rigid bodies its pieces are in now (1 while whole)</summary>
        public int Clusters => (int)Control(4);
        public bool IsIntact => Control(5) != 0.0f;
        /// <summary>The damage a piece takes before it breaks off</summary>
        public float Strength { get => Control(6); set => Control(7, value); }
        /// <summary>Pieces on its bottom hold (a wall) or the whole box is dynamic (takes effect on play or Repair)</summary>
        public bool Anchored { get => Control(8) != 0.0f; set => Control(9, value ? 1.0f : 0.0f); }
    }

    /// <summary>
    /// Its BehaviorTree component: the NPC acts by a tree of nodes (patrol, chase what it sees, flee, wait, animate).
    /// Scripts read and write the blackboard its nodes compare and set, and hear its Event nodes (OnBehaviorEvent).
    /// </summary>
    public sealed unsafe class Behavior
    {
        private readonly Entity entity;
        internal Behavior(Entity entity) { this.entity = entity; }
        private float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->BehaviorControl(entity.Id, action, n, value);
        }
        /// <summary>It has a BehaviorTree component</summary>
        public bool Exists => Control(6) != 0.0f;
        /// <summary>Its tree runs (off: it stands still)</summary>
        public bool Enabled { get => Control(3) != 0.0f; set => Control(2, null, value ? 1.0f : 0.0f); }
        /// <summary>A blackboard value (what Compare nodes look at, SetValue nodes write); 0 if never set</summary>
        public float Get(string name) => Control(1, name);
        public void Set(string name, float value) => Control(0, name, value);
        public bool GetBool(string name) => Get(name) != 0.0f;
        public void Set(string name, bool value) => Set(name, value ? 1.0f : 0.0f);
        /// <summary>From the start again, with the blackboard's start values</summary>
        public void Restart() => Control(4);
        /// <summary>The action running now (a node's name, or its type: "Patrol", "Chase"); empty: none</summary>
        public string Active
        {
            get
            {
                byte* buffer = stackalloc byte[256];
                int length = Native.Api->GetBehaviorActive(entity.Id, buffer, 256);
                return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 255)) : "";
            }
        }
        /// <summary>Is the action of that name running now?</summary>
        public bool IsDoing(string action) => Control(5, action) != 0.0f;
    }

    /// <summary>
    /// Its Animator component: its rigged model (a skinned .glb) plays animation clips (.foxanim files), cross fading
    /// from one to the next. Clips are named as in their files (or by the file).
    /// </summary>
    public sealed unsafe class Animator
    {
        private readonly Entity entity;
        internal Animator(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Animator);

        private float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->AnimatorControl(entity.Id, action, n, value);
        }
        private string Name(int what, int index)
        {
            byte* buffer = stackalloc byte[256];
            int length = Native.Api->GetAnimatorName(entity.Id, what, index, buffer, 256);
            return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 255)) : "";
        }

        /// <summary>Plays a clip from its start, cross faded over fade seconds (negative: the Animator's fade); it loops
        /// if the clip says so. False: the Animator has no such clip.</summary>
        public bool Play(string clip, float fade = -1.0f) => Control(0, clip, fade) != 0.0f;
        /// <summary>Plays a clip over and over</summary>
        public bool PlayLoop(string clip, float fade = -1.0f) => Control(1, clip, fade) != 0.0f;
        /// <summary>Plays a clip once, then holds its last pose</summary>
        public bool PlayOnce(string clip, float fade = -1.0f) => Control(2, clip, fade) != 0.0f;
        /// <summary>Back to the rest pose over fade seconds</summary>
        public void Stop(float fade = -1.0f) => Control(3, null, fade);
        public void Pause() => Control(4);
        public void Resume() => Control(5);
        /// <summary>A looping clip, or one that has not reached its end (and is not paused)</summary>
        public bool IsPlaying => Control(6) != 0.0f;
        public bool IsPaused => Control(7) != 0.0f;
        /// <summary>Seconds into the clip playing</summary>
        public float Time { get => Control(8); set => Control(9, null, value); }
        /// <summary>Seconds of the clip playing</summary>
        public float Duration => Control(10);
        /// <summary>Seconds of the clip of that name</summary>
        public float DurationOf(string clip) => Control(10, clip);
        /// <summary>Playback rate: 1 as made, 2 twice as fast, negative backwards</summary>
        public float Speed { get => Control(11); set => Control(12, null, value); }
        /// <summary>The name of the clip playing (empty: the rest pose)</summary>
        public string Clip => Name(0, 0);
        public int ClipCount => (int)Control(13);
        public string ClipName(int index) => Name(1, index);
        public bool HasClip(string clip) => Control(14, clip) != 0.0f;
        /// <summary>Joints of its rig (0: its model is not rigged)</summary>
        public int JointCount => (int)Control(15);
        public string JointName(int index) => Name(2, index);

        // --- The state machine (Inspector > Animator > State machine) ---
        /// <summary>A parameter of its state machine: what its transitions and blends read</summary>
        public void SetFloat(string parameter, float value) => Control(16, parameter, value);
        public float GetFloat(string parameter) => Control(17, parameter);
        public void SetBool(string parameter, bool value) => Control(16, parameter, value ? 1.0f : 0.0f);
        public bool GetBool(string parameter) => Control(17, parameter) > 0.5f;
        /// <summary>A trigger: set until a transition that waits for it is taken</summary>
        public void SetTrigger(string parameter) => Control(18, parameter);
        /// <summary>Into a state at once, cross faded (negative: the Animator's fade). Also resumes the state machine
        /// after the script played a clip itself. False: no such state.</summary>
        public bool PlayState(string state, float fade = -1.0f) => Control(19, state, fade) != 0.0f;
        public bool HasStateMachine => Control(20) != 0.0f;
        /// <summary>The state machine's state now (empty: none, or it waits after the script played a clip)</summary>
        public string State => Name(3, 0);

        /// <summary>Where a joint (a bone, by name) is in the world as posed now: attach things to hands. False: no such joint.</summary>
        public bool GetJoint(string joint, out Vector3 position, out Quaternion rotation)
        {
            float* t = stackalloc float[10];
            int found;
            fixed (byte* n = Native.Utf8(joint ?? "")) found = Native.Api->GetJointTransform(entity.Id, n, t);
            position = new Vector3(t[0], t[1], t[2]);
            rotation = new Quaternion(t[3], t[4], t[5], t[6]);
            return found != 0;
        }
    }

    /// <summary>
    /// Its IK component: inverse kinematics on its rigged model after the Animator has posed it. Feet stand on the
    /// ground, the head looks at a target, the upper body aims a held weapon (the other hand on it), and goals set up
    /// in the editor (by name) reach for targets. Parts fade in and out; targets are followed smoothly.
    /// </summary>
    public sealed unsafe class Morph
    {
        private readonly Entity entity;
        internal Morph(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Morph);

        private float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->MorphControl(entity.Id, action, n, value);
        }

        /// <summary>A target's weight as it is now (smoothed, waves included)</summary>
        public float Get(string target) => Control(0, target);
        /// <summary>Sets a target's weight (0 none, 1 all of it); kept until cleared</summary>
        public void Set(string target, float weight) => Control(1, target, weight);
        /// <summary>Back to the model's default weight</summary>
        public void Clear(string target) => Control(2, target);
        public float this[string target] { get => Get(target); set => Set(target, value); }
        /// <summary>How many morph targets the model has</summary>
        public int Count => (int)Control(3);
        public bool Has(string target) => Control(4, target) != 0.0f;
        /// <summary>Turns the waves animating a target on or off</summary>
        public void SetWaves(string target, bool on) => Control(5, target, on ? 1.0f : 0.0f);
        public bool Enabled { get => Control(6) != 0.0f; set => Control(7, value: value ? 1.0f : 0.0f); }
    }

    /// <summary>
    /// Its face: named expressions (Neutral, Happy, Laughing, Sad, Angry, Surprised, Scared, Sleepy, Suspicious, or its
    /// own) blend in over the face's blend time, a line of text moves the mouth through its visemes, and the eyes blink
    /// by themselves. Added with the defaults for its model's morph targets when it has none.
    /// </summary>
    public sealed unsafe class Face
    {
        private readonly Entity entity;
        internal Face(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Face);

        private float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->MorphControl(entity.Id, action, n, value);
        }

        /// <summary>Shows an expression (by name, any case; empty: Neutral) at a weight. False: it has no such expression.</summary>
        public bool SetExpression(string expression, float weight = 1.0f) => Control(8, expression, weight) != 0.0f;
        /// <summary>Says a line: the mouth moves through the shapes of its letters, over seconds (0: at its speech rate)</summary>
        public bool Say(string line, float seconds = 0.0f) => Control(9, line, seconds) != 0.0f;
        public void StopTalking() => Control(10);
        public bool IsTalking => Control(11) != 0.0f;
        /// <summary>The eyes follow an entity (by name; its face's eyes if it has one), or "Camera": the view</summary>
        public void LookAt(string entityName) => Control(12, entityName);
        /// <summary>The eyes stop following anything and turn back to the gaze</summary>
        public void StopLooking() => Control(12, "");
        /// <summary>The eyes turn to yaw (+: to its left) and pitch (+: up), degrees from straight ahead</summary>
        public void Gaze(float yaw, float pitch) { Control(13, null, yaw); Control(14, null, pitch); }
    }

    public sealed unsafe class IK
    {
        private readonly Entity entity;
        internal IK(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.IK);

        private float Control(int action, string name = null, Vector3? point = null, Entity other = default, float value = 0.0f)
        {
            float* v = stackalloc float[3];
            Vector3 p = point ?? Vector3.Zero;
            v[0] = p.X; v[1] = p.Y; v[2] = p.Z;
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->IKControl(entity.Id, action, n, v, other.Id, value);
        }

        public bool Enabled { get => Control(0) != 0.0f; set => Control(1, value: value ? 1.0f : 0.0f); }
        /// <summary>All of it, 0..1</summary>
        public float Weight { get => Control(2); set => Control(3, value: value); }
        /// <summary>Feet on the ground (the hips lowered for the lower one)</summary>
        public bool Feet { get => Control(4) != 0.0f; set => Control(5, value: value ? 1.0f : 0.0f); }

        /// <summary>Looks at a point in the world</summary>
        public void LookAt(Vector3 point) => Control(6, null, point);
        /// <summary>Looks at an entity (one of its joints if given; offset in its frame)</summary>
        public void LookAt(Entity target, string joint = null, Vector3 offset = default) => Control(6, joint, offset, target);
        /// <summary>Fades the look back to the animation's</summary>
        public void StopLooking() => Control(7);
        public float LookWeight { get => Control(8); set => Control(9, value: value); }
        public bool IsLooking => Control(22) != 0.0f;

        /// <summary>Aims the held weapon (or the aiming hand) at a point</summary>
        public void AimAt(Vector3 point) => Control(10, null, point);
        public void AimAt(Entity target, string joint = null, Vector3 offset = default) => Control(10, joint, offset, target);
        /// <summary>Lowers the aim (the weapon stays in hand)</summary>
        public void StopAiming() => Control(11);
        public float AimWeight { get => Control(12); set => Control(13, value: value); }
        public bool IsAiming => Control(23) != 0.0f;
        /// <summary>The entity held in the aiming hand (moved there every frame); default: none</summary>
        public void SetWeapon(Entity weapon) => Control(14, null, null, weapon);
        /// <summary>The other hand holds the weapon too</summary>
        public bool SupportHand { set => Control(15, value: value ? 1.0f : 0.0f); }

        /// <summary>A goal (by its name in the editor) reaches for a point; false: no such goal</summary>
        public bool SetGoal(string goal, Vector3 point) => Control(16, goal, point) != 0.0f;
        /// <summary>... for an entity (one of its joints if given; offset in its frame)</summary>
        public bool SetGoal(string goal, Entity target, string joint = null, Vector3 offset = default)
            => Control(16, string.IsNullOrEmpty(joint) ? goal : goal + "|" + joint, offset, target) != 0.0f;
        /// <summary>Fades the goal out</summary>
        public void ClearGoal(string goal) => Control(17, goal);
        public float GoalWeight(string goal) => Control(18, goal);
        public void SetGoalWeight(string goal, float weight) => Control(19, goal, null, default, weight);
        public int GoalCount => (int)Control(20);
        public bool HasGoal(string goal) => Control(21, goal) != 0.0f;
    }

    /// <summary>Explosions: damage to destructibles and a push to every body around a point (while the game plays)</summary>
    public static unsafe class Destruction
    {
        /// <summary>Damage (at the centre, falling off to nothing at radius) to every destructible's pieces, and every
        /// dynamic body within radius thrown away at up to speed m/s. Returns how many pieces broke off.</summary>
        public static int Explode(Vector3 point, float radius, float damage = 1000.0f, float speed = 8.0f)
        {
            float* p = stackalloc float[3] { point.X, point.Y, point.Z };
            return Native.Api->Explode(p, radius, damage, speed);
        }
    }

    /// <summary>Its rigid body (Physics component) while the game plays</summary>
    public sealed unsafe class PhysicsBody
    {
        private readonly Entity entity;
        internal PhysicsBody(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Physics);

        public Vector3 Velocity
        {
            get => Entity.Xyz(entity.GetProperty(PropertyId.PhysicsVelocity));
            set => entity.SetProperty(PropertyId.PhysicsVelocity, Entity.W(value));
        }
        /// <summary>Radians per second about each world axis</summary>
        public Vector3 AngularVelocity
        {
            get => Entity.Xyz(entity.GetProperty(PropertyId.PhysicsAngularVelocity));
            set => entity.SetProperty(PropertyId.PhysicsAngularVelocity, Entity.W(value));
        }
        public float Mass => entity.GetProperty(PropertyId.PhysicsMass).X;

        /// <summary>Its collision layer (0..15, see Layers); can change while playing</summary>
        public int Layer
        {
            get => (int)entity.GetProperty(PropertyId.PhysicsLayer).X;
            set => entity.SetProperty(PropertyId.PhysicsLayer, Entity.W((float)value));
        }
        /// <summary>A trigger: collides with nothing, reports what enters and leaves it</summary>
        public bool IsTrigger => entity.GetProperty(PropertyId.PhysicsTrigger).X != 0.0f;

        /// <summary>A push (kg m/s) at its centre: changes its velocity by impulse / mass at once</summary>
        public void AddImpulse(Vector3 impulse)
        {
            float* linear = stackalloc float[3] { impulse.X, impulse.Y, impulse.Z };
            Native.Api->AddImpulse(entity.Id, linear, null);
        }
        public void AddAngularImpulse(Vector3 impulse)
        {
            float* angular = stackalloc float[3] { impulse.X, impulse.Y, impulse.Z };
            Native.Api->AddImpulse(entity.Id, null, angular);
        }
        /// <summary>A force (newtons) over this frame</summary>
        public void AddForce(Vector3 force) => AddImpulse(force * Time.Delta);
    }

    /// <summary>Its Nav Agent: walks over the ground to a target on a path found with A* (while the game plays)</summary>
    public sealed unsafe class NavAgent
    {
        private readonly Entity entity;
        internal NavAgent(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.NavAgent);

        /// <summary>Where it walks to; setting it plans the way there</summary>
        public Vector3 Target
        {
            get => Entity.Xyz(entity.GetProperty(PropertyId.NavTarget));
            set { float* t = stackalloc float[3] { value.X, value.Y, value.Z }; Native.Api->SetNavTarget(entity.Id, t); }
        }
        public bool HasTarget => entity.GetProperty(PropertyId.NavHasTarget).X != 0.0f;
        public bool Arrived => entity.GetProperty(PropertyId.NavArrived).X != 0.0f;
        public float Speed
        {
            get => entity.GetProperty(PropertyId.NavSpeed).X;
            set => entity.SetProperty(PropertyId.NavSpeed, Entity.W(value));
        }
        /// <summary>Stops walking (no target)</summary>
        public void Stop() => entity.SetProperty(PropertyId.NavHasTarget, Entity.W(0.0f));
    }

    public sealed unsafe class Light
    {
        private readonly Entity entity;
        internal Light(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Light);
        public Vector3 Color { get => Entity.Xyz(entity.GetProperty(PropertyId.LightColor)); set => entity.SetProperty(PropertyId.LightColor, Entity.W(value)); }
        public float Intensity { get => entity.GetProperty(PropertyId.LightIntensity).X; set => entity.SetProperty(PropertyId.LightIntensity, Entity.W(value)); }
        public bool Enabled { get => entity.GetProperty(PropertyId.LightEnabled).X != 0.0f; set => entity.SetProperty(PropertyId.LightEnabled, Entity.W(value ? 1.0f : 0.0f)); }
    }

    public sealed unsafe class MeshView
    {
        private readonly Entity entity;
        internal MeshView(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Mesh);
        /// <summary>Shown or hidden, at once (no rebuild)</summary>
        public bool Visible { get => entity.GetProperty(PropertyId.MeshVisible).X != 0.0f; set => entity.SetProperty(PropertyId.MeshVisible, Entity.W(value ? 1.0f : 0.0f)); }
        /// <summary>A shape's size in meters: a cube's (x, y, z), a plane's (x, -, z), a cylinder's or cone's (radius, height, -),
        /// a sphere's (radius, -, -). Setting it rebuilds the scene once (a short pause)</summary>
        public Vector3 ShapeSize { get => Entity.Xyz(entity.GetProperty(PropertyId.MeshShapeSize)); set => entity.SetProperty(PropertyId.MeshShapeSize, Entity.W(value)); }
    }

    public sealed unsafe class CameraView
    {
        private readonly Entity entity;
        internal CameraView(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Camera);
        /// <summary>Vertical field of view, degrees</summary>
        public float FieldOfView { get => entity.GetProperty(PropertyId.CameraFov).X; set => entity.SetProperty(PropertyId.CameraFov, Entity.W(value)); }
        /// <summary>On: of the enabled cameras, the one with the highest priority is looked through (switch cameras with these)</summary>
        public bool Enabled { get => entity.GetProperty(PropertyId.CameraEnabled).X != 0.0f; set => entity.SetProperty(PropertyId.CameraEnabled, Entity.W(value ? 1.0f : 0.0f)); }
        public int Priority { get => (int)MathF.Round(entity.GetProperty(PropertyId.CameraPriority).X); set => entity.SetProperty(PropertyId.CameraPriority, Entity.W(value)); }
    }

    /// <summary>A ray: from an origin along a direction (unit length)</summary>
    public struct Ray
    {
        public Vector3 Origin;
        public Vector3 Direction;
        public Ray(Vector3 origin, Vector3 direction) { Origin = origin; Direction = direction; }
        public Vector3 GetPoint(float distance) => Origin + Direction * distance;
    }

    /// <summary>What the screen shows (Screen.View)</summary>
    public enum ScreenView
    {
        /// <summary>The rendered image</summary>
        Image = 0,
        /// <summary>The surfaces' normals in world space: +x red, +y (up) green, +z blue</summary>
        WorldNormals = 1,
        /// <summary>The surfaces' normals in the camera's space: right red, up green, towards the camera blue</summary>
        ViewNormals = 2,
    }

    /// <summary>The tone curve from the scene's light to the screen's (Screen.ToneMapper; the Environment window's Image section)</summary>
    public enum ToneMapper
    {
        /// <summary>Troy Sobotka's AgX with a punchier look: steady hues, bright colours roll off to white (the default)</summary>
        AgX = 0,
        /// <summary>ACES filmic (Stephen Hill's fit): contrasty and saturated, film-like</summary>
        Aces = 1,
        /// <summary>John Hable's Uncharted 2 filmic curve: a soft shoulder, gentle on highlights</summary>
        Hable = 2,
        /// <summary>Extended Reinhard on luminance: simple, keeps hues, flatter</summary>
        Reinhard = 3,
        /// <summary>Khronos PBR Neutral: base colours as authored up to bright light (product shots)</summary>
        PbrNeutral = 4,
        /// <summary>Hajime Uchimura's Gran Turismo curve: a long linear middle, a smooth toe and shoulder</summary>
        GranTurismo = 5,
    }

    /// <summary>The screen and the view through it (the camera looked through, as last drawn). Points of the screen are
    /// pixels from its top left, as Input.MousePosition gives them.</summary>
    public static unsafe class Screen
    {
        /// <summary>The screen's size in pixels</summary>
        public static Vector2 Size { get { float* s = stackalloc float[2]; Native.Api->GetScreenSize(s); return new Vector2(s[0], s[1]); } }

        /// <summary>The ray from the camera through a point of the screen (e.g. the mouse)</summary>
        public static Ray PointToRay(Vector2 point)
        {
            float* p = stackalloc float[2] { point.X, point.Y };
            float* r = stackalloc float[6];
            Native.Api->ScreenToRay(p, r);
            return new Ray(new Vector3(r[0], r[1], r[2]), new Vector3(r[3], r[4], r[5]));
        }

        /// <summary>Where a world point is on the screen (pixels) and how far in front of the camera; false if it is behind it</summary>
        public static bool FromWorld(Vector3 point, out Vector2 screen, out float depth)
        {
            float* p = stackalloc float[3] { point.X, point.Y, point.Z };
            float* s = stackalloc float[3];
            bool front = Native.Api->WorldToScreen(p, s) != 0;
            screen = new Vector2(s[0], s[1]);
            depth = s[2];
            return front;
        }

        /// <summary>What is under a point of the screen (e.g. the mouse): the first physics body or the ground along the ray through it</summary>
        public static bool Raycast(Vector2 point, float maxDistance, out RaycastHit hit, uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false)
        {
            Ray ray = PointToRay(point);
            return Physics.Raycast(ray.Origin, ray.Direction, maxDistance, out hit, layerMask, ignore, hitTriggers);
        }

        /// <summary>Zoom blur: the image smeared towards ZoomBlurCenter, more the further from it (a dash, a warp, a hit).
        /// How far towards the centre: 0 none, 0.05 a hint, 0.1 a dash, 0.3 a warp, 1 all the way. Starts as the scene's
        /// (Environment window > Image); set below 0 for the scene's again. Undone when play stops.</summary>
        public static float ZoomBlur
        {
            get => Native.Api->ZoomBlurControl(2, 0.0f, 0.0f);
            set => Native.Api->ZoomBlurControl(0, value, 0.0f);
        }

        /// <summary>Where the zoom blur stays sharp: 0..1 of the screen from the top left ((0.5, 0.5) the middle). For a
        /// point of the world: Screen.FromWorld(point, out var p, out _) and p / Screen.Size.</summary>
        public static Vector2 ZoomBlurCenter
        {
            get => new Vector2(Native.Api->ZoomBlurControl(3, 0.0f, 0.0f), Native.Api->ZoomBlurControl(4, 0.0f, 0.0f));
            set => Native.Api->ZoomBlurControl(1, Math.Clamp(value.X, 0.0f, 1.0f), Math.Clamp(value.Y, 0.0f, 1.0f));
        }

        /// <summary>What the screen shows: the image, or the normals of the surfaces seen as colours (x red, y green,
        /// z blue; n * 0.5 + 0.5), in world space or the camera's (facing the camera: blue-violet). For debugging normal
        /// maps and meshes, or as an effect. Starts as the editor's (Render > View); undone when play stops.</summary>
        public static ScreenView View
        {
            get
            {
                int set = (int)Native.Api->ZoomBlurControl(6, 0.0f, 0.0f);
                return set >= 0 ? (ScreenView)set : ScreenView.Image;
            }
            set => Native.Api->ZoomBlurControl(5, (float)(int)value, 0.0f);
        }

        /// <summary>The editor's view again (Render > View)</summary>
        public static void ResetView() => Native.Api->ZoomBlurControl(5, -1.0f, 0.0f);

        /// <summary>The tone mapping: how the scene's light becomes the screen's. Starts as the scene's (Environment window >
        /// Image > Tone mapping); a game can offer it as a setting. Undone when play stops.</summary>
        public static ToneMapper ToneMapper
        {
            get => (ToneMapper)(int)Native.Api->ZoomBlurControl(8, 0.0f, 0.0f);
            set => Native.Api->ZoomBlurControl(7, (float)(int)value, 0.0f);
        }

        /// <summary>The scene's tone mapping again</summary>
        public static void ResetToneMapper() => Native.Api->ZoomBlurControl(7, -1.0f, 0.0f);

        /// <summary>The scene's zoom blur again (strength and centre)</summary>
        public static void ResetZoomBlur()
        {
            Native.Api->ZoomBlurControl(0, -1.0f, 0.0f);
            Native.Api->ZoomBlurControl(1, -1.0f, 0.0f);
        }
    }

    /// <summary>The scene's camera paths (the Camera Paths window). While one plays, it is what the game looks through
    /// (a cutscene); when it ends or stops, the game's camera again.</summary>
    /// <summary>
    /// The scene's cutscenes (made in the editor: Window > Cutscenes): timelines of camera shots and events that play
    /// while the player watches. One plays at a time; while it blocks input scripts see no keys or clicks. Scripts hear
    /// OnCutsceneStart, OnCutsceneEvent and OnCutsceneEnd.
    /// </summary>
    public static unsafe class Cutscenes
    {
        private static float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->CutsceneControl(action, n, value);
        }

        /// <summary>Plays the cutscene of that name (ending one playing). False if there is none, or the game is not playing.</summary>
        public static bool Play(string name) => Control(0, name) != 0.0f;
        /// <summary>Ends the playing one where it is</summary>
        public static void Stop() => Control(1);
        /// <summary>Skips to its end: what is left happens at once (characters are put where they were going)</summary>
        public static void Skip() => Control(2);
        public static bool Paused { get => Control(10) != 0.0f; set => Control(3, null, value ? 1.0f : 0.0f); }
        /// <summary>A cutscene plays (of that name, if given)</summary>
        public static bool IsPlaying(string name = null) => Control(4, name) != 0.0f;
        /// <summary>Seconds into the playing one</summary>
        public static float Time { get => Control(5); set => Control(9, null, value); }
        /// <summary>Seconds the cutscene of that name lasts (else the playing one)</summary>
        public static float Duration(string name = null) => Control(6, name);
        public static bool Exists(string name) => Control(7, name) != 0.0f;
        public static int Count => (int)Control(8);
        /// <summary>The name of the one playing ("" when none)</summary>
        public static string Current
        {
            get
            {
                byte* buffer = stackalloc byte[256];
                int length = Native.Api->GetPlayingCutscene(buffer, 256);
                return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, length) : "";
            }
        }
    }

    public static unsafe class CameraPaths
    {
        private static float Control(int action, string name = null, float value = 0.0f)
        {
            fixed (byte* n = Native.Utf8(name ?? "")) return Native.Api->CameraPathControl(action, n, value);
        }

        /// <summary>Plays the path of that name (else the active one) from where it is: from the start once it has ended. False if it cannot be flown.</summary>
        public static bool Play(string name = null) => Control(0, name) != 0.0f;
        /// <summary>Stops where it is: Play goes on from there</summary>
        public static void Pause() => Control(1);
        /// <summary>Stops, back at the start</summary>
        public static void Stop() => Control(2);
        /// <summary>Seconds into the active path (paused: the view is put there)</summary>
        public static void Seek(float seconds) => Control(3, null, seconds);
        public static bool IsPlaying => Control(4) != 0.0f;
        /// <summary>Seconds into the active path</summary>
        public static float Time => Control(5);
        /// <summary>Seconds of one flight of the path of that name (else the active one)</summary>
        public static float Duration(string name = null) => Control(6, name);
        public static bool Exists(string name) => Control(7, name) >= 0.0f;
        public static int Count => (int)Control(8);
    }

    public sealed unsafe class VolumeView
    {
        private readonly Entity entity;
        internal VolumeView(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Volume);
        public float Density { get => entity.GetProperty(PropertyId.VolumeDensity).X; set => entity.SetProperty(PropertyId.VolumeDensity, Entity.W(value)); }
        public Vector3 Color { get => Entity.Xyz(entity.GetProperty(PropertyId.VolumeColor)); set => entity.SetProperty(PropertyId.VolumeColor, Entity.W(value)); }
        public float Glow { get => entity.GetProperty(PropertyId.VolumeGlow).X; set => entity.SetProperty(PropertyId.VolumeGlow, Entity.W(value)); }
    }

    /// <summary>Its Sound component: the sound file it plays, from where it is (or as background music)</summary>
    public sealed unsafe class SoundEmitter
    {
        private readonly Entity entity;
        internal SoundEmitter(Entity entity) { this.entity = entity; }
        public bool Exists => entity.Has(ComponentType.Sound);

        /// <summary>Plays its sound from the start (music: as the background music)</summary>
        public bool Play() => Native.Api->EntitySound(entity.Id, 0) != 0;
        public void Stop() => Native.Api->EntitySound(entity.Id, 1);
        public bool IsPlaying => Native.Api->EntitySound(entity.Id, 2) != 0;

        /// <summary>Another sound file for it (from the next Play): "Sounds/hit.wav"</summary>
        public string File { set { fixed (byte* p = Native.Utf8(value)) Native.Api->SetSoundFile(entity.Id, p); } }
        public float Volume { get => entity.GetProperty(PropertyId.SoundVolume).X; set => entity.SetProperty(PropertyId.SoundVolume, Entity.W(value)); }
        /// <summary>1: as recorded; 2: an octave up and twice as fast</summary>
        public float Pitch { get => entity.GetProperty(PropertyId.SoundPitch).X; set => entity.SetProperty(PropertyId.SoundPitch, Entity.W(value)); }
        public bool Loop { get => entity.GetProperty(PropertyId.SoundLoop).X != 0.0f; set => entity.SetProperty(PropertyId.SoundLoop, Entity.W(value ? 1.0f : 0.0f)); }
    }

    /// <summary>A playing sound (from Audio.Play / PlayAt / PlayMusic); it stops being valid when it has finished</summary>
    public readonly unsafe struct Sound
    {
        public readonly long Handle;
        internal Sound(long handle) { Handle = handle; }
        public bool IsPlaying => Handle != 0 && Native.Api->SoundIsPlaying(Handle) != 0;
        /// <summary>Stops it, fading out over fadeSeconds</summary>
        public void Stop(float fadeSeconds = 0.0f) { if (Handle != 0) Native.Api->StopSound(Handle, fadeSeconds); }
        public float Volume { set { float* v = stackalloc float[3] { value, 0, 0 }; Native.Api->SetSoundParameter(Handle, 0, v); } }
        public float Pitch { set { float* v = stackalloc float[3] { value, 0, 0 }; Native.Api->SetSoundParameter(Handle, 1, v); } }
        /// <summary>Moves a sound played with PlayAt</summary>
        public Vector3 Position { set { float* v = stackalloc float[3] { value.X, value.Y, value.Z }; Native.Api->SetSoundParameter(Handle, 2, v); } }
    }

    /// <summary>
    /// Sound and music (mp3, wav, flac; files from the working directory, e.g. "Sounds/damn_mad_fox.mp3"). Sound effects
    /// play on the effects bus, heard the same everywhere (Play) or from a point in the world (PlayAt, quieter with
    /// distance from the camera). Background music is one track at a time on the music bus: a new one crossfades.
    /// Everything stops when play stops; pausing the game pauses it.
    /// </summary>
    /// <summary>The game's UI and texts (TextComponent)</summary>
    public static unsafe class UI
    {
        /// <summary>Changes a text: "Score: 10". Text on the screen changes at once; text in the world (geometry) with the next rebuild.</summary>
        public static void SetText(Entity entity, string text)
        {
            fixed (byte* p = Native.Utf8(text ?? "")) Native.Api->SetText(entity.Id, p);
        }

        /// <summary>Changes a text's font: a file from Fonts() ("Fonts/Name.ttf", or just "Name.ttf"), or "" for the default.
        /// Fonts are the .ttf and .otf files in the Fonts folder. Name the file in full so a published game takes it along.</summary>
        public static void SetFont(Entity entity, string font)
        {
            fixed (byte* p = Native.Utf8(font ?? "")) Native.Api->TextFont(entity.Id, p, null, 0);
        }

        /// <summary>The font file a text uses (its own, or the default one)</summary>
        public static string GetFont(Entity entity)
        {
            int length = Native.Api->TextFont(entity.Id, null, null, 0);
            byte* buffer = stackalloc byte[length + 1];
            Native.Api->TextFont(entity.Id, null, buffer, length + 1);
            return System.Text.Encoding.UTF8.GetString(buffer, length);
        }

        /// <summary>The font files there are (in the Fonts folder): "Fonts/Name.ttf"</summary>
        public static string[] Fonts()
        {
            int length = Native.Api->ListFonts(null, 0);
            byte* buffer = stackalloc byte[length + 1];
            Native.Api->ListFonts(buffer, length + 1);
            return System.Text.Encoding.UTF8.GetString(buffer, length).Split('\n', StringSplitOptions.RemoveEmptyEntries);
        }

        /// <summary>Plays the entity's UI animation from the start (UIAnimationComponent)</summary>
        public static void Play(Entity entity) => Native.Api->PlayUIAnimation(entity.Id, 1);

        /// <summary>Stops the entity's UI animation where it is</summary>
        public static void Stop(Entity entity) => Native.Api->PlayUIAnimation(entity.Id, 0);

        /// <summary>The entity's UI button (UIButtonComponent) was clicked since the last frame</summary>
        public static bool Clicked(Entity entity) => Native.Api->UIClicked(entity.Id) != 0;

        /// <summary>The mouse pointer is over a UI button: a click there is the button's (not one on the world)</summary>
        public static bool PointerOverButton => Native.Api->PointerOverUI() != 0;

        // --- Positions on the screen: pixels from its top left, as Input.MousePosition gives them ---

        private static float Control(Entity entity, int action, ref Vector2 xy)
        {
            float* v = stackalloc float[2] { xy.X, xy.Y };
            float result = Native.Api->UIControl(entity.Id, action, v);
            xy = new Vector2(v[0], v[1]);
            return result;
        }

        private static float Control(Entity entity, int action)
        {
            Vector2 none = new Vector2(-1.0f, -1.0f);
            return Control(entity, action, ref none);
        }

        /// <summary>Where a UI element's (sprite's or screen text's) pivot is, in screen pixels as last drawn</summary>
        public static Vector2 GetPosition(Entity entity) { Vector2 p = default; Control(entity, 2, ref p); return p; }

        /// <summary>Moves a UI element so its pivot is there, in screen pixels: UI.SetPosition(Entity, Input.MousePosition).
        /// False if it is not on the screen (one just created is from its first frame on: set its offset meanwhile).</summary>
        public static bool SetPosition(Entity entity, Vector2 position) => Control(entity, 3, ref position) != 0.0f;

        /// <summary>A UI element's size in screen pixels as last drawn</summary>
        public static Vector2 GetSize(Entity entity) { Vector2 s = default; Control(entity, 4, ref s); return s; }

        /// <summary>A UI element's offset from its anchor, in pixels of the reference resolution (the Inspector's Offset)</summary>
        public static Vector2 GetOffset(Entity entity) { Vector2 o = default; Control(entity, 0, ref o); return o; }
        public static void SetOffset(Entity entity, Vector2 offset) => Control(entity, 1, ref offset);

        /// <summary>Sets a UI element's size in pixels of the reference resolution (the Inspector's Size), for a bar that fills</summary>
        public static void SetSize(Entity entity, Vector2 size) => Control(entity, 10, ref size);

        /// <summary>Whether a point of the screen is on the UI element</summary>
        public static bool Contains(Entity entity, Vector2 point) => Control(entity, 5, ref point) != 0.0f;

        /// <summary>The topmost UI element at a point of the screen, leaving out one (and what is under it)</summary>
        public static Entity ElementAt(Vector2 point, Entity ignore = default)
        {
            float* v = stackalloc float[2] { point.X, point.Y };
            return new Entity(Native.Api->UIElement(0, ignore.Id, v));
        }

        /// <summary>Lets the player drag the UI element with the mouse, or not (its UIDraggableComponent, added if it has none)</summary>
        public static void SetDraggable(Entity entity, bool draggable)
        {
            Vector2 v = new Vector2(draggable ? 1.0f : 0.0f, 0.0f);
            Control(entity, 6, ref v);
        }
        public static bool IsDraggable(Entity entity) => Control(entity, 6) != 0.0f;

        /// <summary>The player is dragging the UI element now</summary>
        public static bool Dragging(Entity entity) => Control(entity, 7) != 0.0f;

        /// <summary>The player started to drag the UI element this frame</summary>
        public static bool DragStarted(Entity entity) => Control(entity, 8) != 0.0f;

        /// <summary>The player let go of the dragged UI element this frame</summary>
        public static bool Dropped(Entity entity) => Control(entity, 9) != 0.0f;

        /// <summary>The UI element it was dropped on this frame (one of its Drop on names; Entity.None: elsewhere)</summary>
        public static Entity DroppedOn(Entity entity) => new Entity(Native.Api->UIElement(1, entity.Id, null));

        /// <summary>The UI element the player is dragging (Entity.None: none)</summary>
        public static Entity Dragged => new Entity(Native.Api->UIElement(2, 0, null));

        /// <summary>Takes a UI layout state machine (UIStateMachineComponent, on the entity or above it) to a state, with
        /// its transition: "Menu", or "Machine: Menu" for the machine on the entity of that name</summary>
        public static void SetState(Entity entity, string state)
        {
            fixed (byte* p = Native.Utf8(state ?? "")) Native.Api->SetUIState(entity.Id, p);
        }

        /// <summary>The state the entity's UI layout state machine is in (or going to); empty when it drives nothing</summary>
        public static string GetState(Entity entity)
        {
            byte* buffer = stackalloc byte[256];
            int length = Native.Api->GetUIState(entity.Id, buffer, 256);
            return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 255)) : "";
        }
    }

    public static unsafe class Audio
    {
        public static Sound Play(string file, float volume = 1.0f, float pitch = 1.0f, bool loop = false)
        {
            fixed (byte* f = Native.Utf8(file)) return new Sound(Native.Api->PlaySound(f, 0, null, volume, pitch, loop ? 1 : 0, 1.0f, 50.0f));
        }

        /// <summary>From a point in the world: full volume within minDistance, quieter until maxDistance</summary>
        public static Sound PlayAt(string file, Vector3 position, float volume = 1.0f, float pitch = 1.0f, bool loop = false,
            float minDistance = 2.0f, float maxDistance = 60.0f)
        {
            float* p = stackalloc float[3] { position.X, position.Y, position.Z };
            fixed (byte* f = Native.Utf8(file)) return new Sound(Native.Api->PlaySound(f, 1, p, volume, pitch, loop ? 1 : 0, minDistance, maxDistance));
        }

        /// <summary>Background music: replaces (crossfades) the track playing. loop false: plays once.</summary>
        public static Sound PlayMusic(string file, bool loop = true, float volume = 1.0f, float fadeSeconds = 1.0f)
        {
            fixed (byte* f = Native.Utf8(file)) return new Sound(Native.Api->PlayMusic(f, loop ? 1 : 0, volume, fadeSeconds));
        }

        public static void StopMusic(float fadeSeconds = 1.0f) => Native.Api->StopMusic(fadeSeconds);

        public static float MasterVolume { get => Native.Api->GetBusVolume(0); set => Native.Api->SetBusVolume(0, value); }
        public static float MusicVolume { get => Native.Api->GetBusVolume(1); set => Native.Api->SetBusVolume(1, value); }
        public static float EffectsVolume { get => Native.Api->GetBusVolume(2); set => Native.Api->SetBusVolume(2, value); }
    }

    public static unsafe class Scene
    {
        /// <summary>
        /// A new entity at position: "ball" and "box" (with a physics body), "sphere", "cube", "plane", "cylinder", "cone"
        /// (shapes of their default size, light grey: Mesh.ShapeSize resizes them), "smoke", "glowing smoke",
        /// "agent", or a model file ("Models/cabin.glb"). Meshes make the scene rebuild once (a short pause): for
        /// things that appear often, keep hidden ones ready and show them (Mesh.Visible, Active).
        /// </summary>
        public static Entity Spawn(string what, Vector3 position)
        {
            float* p = stackalloc float[3] { position.X, position.Y, position.Z };
            fixed (byte* w = Native.Utf8(what)) return new Entity(Native.Api->Spawn(w, p));
        }

        public static Entity Find(string name) => Entity.Find(name);

        /// <summary>The first physics body (or the ground) along a ray, within maxDistance; ignore: an entity to see through (e.g. yourself). See Physics for more.</summary>
        public static bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit, Entity ignore = default) =>
            Physics.Raycast(origin, direction, maxDistance, out hit, Layers.All, ignore);

        /// <summary>The entity the game looks through (its Camera component)</summary>
        public static Entity GameCamera => new Entity(Native.Api->GetGameCamera());

        // --- Other scenes ---

        /// <summary>
        /// The game goes on in another scene, "level2" or "Scenes/level2.json": the screen fades out, it loads, and the
        /// screen fades in again (fade: seconds, each way). The scripts of the scene left stop (OnStop); entities kept
        /// with Scene.Keep come along, and what GameData holds stays.
        /// keep: the scene left waits as it is (opened doors, collected things, its scripts and their fields), and the
        /// next Scene.Load of it continues there. Otherwise it starts over from its file.
        /// at: the name of an entity of the new scene ("Entrance") the first kept entity is placed at.
        /// False when there is no such scene.
        /// picture: an image file over the whole screen while it loads, in place of the black (the game fades into it and out
        /// of it); LoadingText is then shown only if it was set.
        /// </summary>
        public static bool Load(string scene, string at = null, bool keep = false, float fade = 0.5f, string picture = null)
        {
            string text = !string.IsNullOrEmpty(picture) && LoadingText == DefaultLoadingText ? "" : LoadingText;
            fixed (byte* s = Native.Utf8(scene), a = Native.Utf8(at), t = Native.Utf8(text), p = Native.Utf8(picture))
            {
                return Native.Api->LoadScene(s, a, keep ? 1 : 0, fade, t, p) != 0;
            }
        }

        /// <summary>The scene the game is in: "Scenes/level1.json"</summary>
        public static string Current
        {
            get
            {
                byte* buffer = stackalloc byte[1024];
                int length = Native.Api->GetSceneFile(buffer, 1024);
                return System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 1023));
            }
        }

        /// <summary>Starts the scene the game is in over from its file</summary>
        public static bool Restart(float fade = 0.5f) => Load(Current, null, false, fade);

        /// <summary>The next scene was asked for and is not there yet</summary>
        public static bool Loading => Native.Api->SceneControl(3, 0, null) != 0;

        /// <summary>On the black screen while a scene loads ("" for none)</summary>
        public static string LoadingText { get; set; } = DefaultLoadingText;
        internal const string DefaultLoadingText = "Loading...";

        /// <summary>
        /// The entity and all under it come along to other scenes (the player, its camera, the score on the screen), with
        /// their scripts running on: OnStop and OnStart are not called, and handles to it stay valid. An entity of
        /// the same name in the next scene is replaced by it, and it takes that one's place.
        /// </summary>
        public static void Keep(Entity entity, bool keep = true) => Native.Api->SceneControl(keep ? 0 : 1, entity.Id, null);

        public static bool IsKept(Entity entity) => Native.Api->SceneControl(2, entity.Id, null) != 0;

        /// <summary>Whether the scene was left with keep and waits as it was left</summary>
        public static bool IsWaiting(string scene)
        {
            fixed (byte* s = Native.Utf8(scene)) return Native.Api->SceneControl(4, 0, s) != 0;
        }

        /// <summary>A scene that waits starts over the next time after all</summary>
        public static void Forget(string scene)
        {
            fixed (byte* s = Native.Utf8(scene)) Native.Api->SceneControl(5, 0, s);
        }
    }

    /// <summary>
    /// Values the game keeps from scene to scene (score, inventory, which doors are open), by name, until play stops:
    /// GameData.Set("coins", 5), GameData.Get("coins", 0), GameData.Add("coins", 1). Any type: numbers, strings,
    /// lists, the scripts' own classes.
    /// </summary>
    public static class GameData
    {
        private static readonly System.Collections.Generic.Dictionary<string, object> values = new();

        public static void Set<T>(string name, T value) => values[name] = value;

        /// <summary>The value, or fallback when there is none of that name (or it is of another type)</summary>
        public static T Get<T>(string name, T fallback = default)
        {
            if (!values.TryGetValue(name, out object value) || value == null) return fallback;
            if (value is T same) return same;
            try
            {
                if (value is IConvertible && typeof(IConvertible).IsAssignableFrom(typeof(T)))
                {
                    return (T)Convert.ChangeType(value, typeof(T), System.Globalization.CultureInfo.InvariantCulture);
                }
                // A class of the scripts' own, from before they were reloaded: its fields into the new one
                var options = new System.Text.Json.JsonSerializerOptions { IncludeFields = true };
                return System.Text.Json.JsonSerializer.Deserialize<T>(System.Text.Json.JsonSerializer.Serialize(value, value.GetType(), options), options);
            }
            catch (Exception)
            {
                return fallback;
            }
        }

        public static bool Has(string name) => values.ContainsKey(name);
        public static void Remove(string name) => values.Remove(name);
        public static void Clear() => values.Clear();

        /// <summary>Adds to a number (from 0 when there is none); the new value</summary>
        public static int Add(string name, int amount) { int value = Get(name, 0) + amount; Set(name, value); return value; }
        public static float Add(string name, float amount) { float value = Get(name, 0.0f) + amount; Set(name, value); return value; }

        /// <summary>The names there are</summary>
        public static string[] Names => System.Linq.Enumerable.ToArray(values.Keys);
    }

    /// <summary>Collision layers: 16, named in the Environment window, where a matrix says which collide</summary>
    public static unsafe class Layers
    {
        public const uint All = 0xffff;

        /// <summary>The layer of this name (-1: none)</summary>
        public static int NameToLayer(string name) { fixed (byte* p = Native.Utf8(name)) return Native.Api->LayerFromName(p); }

        public static string LayerToName(int layer)
        {
            byte* buffer = stackalloc byte[128];
            int length = Native.Api->GetLayerName(layer, buffer, 128);
            return System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 127));
        }

        /// <summary>A mask of the named layers, for queries: Layers.Mask("Ground", "Enemy")</summary>
        public static uint Mask(params string[] names)
        {
            uint mask = 0;
            foreach (string name in names)
            {
                int layer = NameToLayer(name);
                if (layer >= 0) mask |= 1u << layer;
                else Debug.Warn($"Layers.Mask: no layer called \"{name}\"");
            }
            return mask;
        }
    }

    /// <summary>
    /// Physics queries, against the bodies while the game plays (and the ground). layerMask: the layers to hit (Layers.Mask);
    /// ignore: an entity to pass through (usually yourself); hitTriggers: whether triggers count.
    /// </summary>
    public static unsafe class Physics
    {
        private const int MaxHits = 256;

        private static RaycastHit Hit(ulong entity, float* h) => new RaycastHit
        {
            Entity = new Entity(entity),
            Point = new Vector3(h[0], h[1], h[2]),
            Normal = new Vector3(h[3], h[4], h[5]),
            Distance = h[6],
        };

        public static bool Raycast(Vector3 origin, Vector3 direction, float maxDistance, out RaycastHit hit,
            uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false)
        {
            hit = default;
            if (direction.LengthSquared() < 1e-12f) return false;
            direction = Vector3.Normalize(direction);
            float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
            float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
            float* h = stackalloc float[7];
            ulong entity;
            if (Native.Api->RaycastAll(o, d, maxDistance, layerMask, ignore.Id, hitTriggers ? 1 : 0, &entity, h, 1) == 0) return false;
            hit = Hit(entity, h);
            return true;
        }

        /// <summary>Everything along the ray, nearest first (one hit per body)</summary>
        public static RaycastHit[] RaycastAll(Vector3 origin, Vector3 direction, float maxDistance,
            uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false)
        {
            if (direction.LengthSquared() < 1e-12f) return Array.Empty<RaycastHit>();
            direction = Vector3.Normalize(direction);
            float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
            float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
            var entities = new ulong[MaxHits];
            var hits = new float[MaxHits * 7];
            int count;
            fixed (ulong* e = entities)
            fixed (float* h = hits)
            {
                count = Math.Min(Native.Api->RaycastAll(o, d, maxDistance, layerMask, ignore.Id, hitTriggers ? 1 : 0, e, h, MaxHits), MaxHits);
                var result = new RaycastHit[count];
                for (int i = 0; i < count; i++) result[i] = Hit(entities[i], h + i * 7);
                return result;
            }
        }

        private static bool Cast(int shape, Vector4 size, Vector3 origin, Quaternion rotation, Vector3 direction, float maxDistance,
            out RaycastHit hit, uint layerMask, Entity ignore, bool hitTriggers)
        {
            hit = default;
            if (direction.LengthSquared() < 1e-12f) return false;
            direction = Vector3.Normalize(direction);
            float* s = stackalloc float[4] { size.X, size.Y, size.Z, size.W };
            float* o = stackalloc float[3] { origin.X, origin.Y, origin.Z };
            float* r = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
            float* d = stackalloc float[3] { direction.X, direction.Y, direction.Z };
            float* h = stackalloc float[7];
            ulong entity;
            if (Native.Api->ShapeCast(shape, s, o, r, d, maxDistance, layerMask, ignore.Id, hitTriggers ? 1 : 0, &entity, h) == 0) return false;
            hit = Hit(entity, h);
            return true;
        }

        /// <summary>A sphere swept along a direction: the first thing it touches (Distance: how far its centre got)</summary>
        public static bool SphereCast(Vector3 origin, float radius, Vector3 direction, float maxDistance, out RaycastHit hit,
            uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false) =>
            Cast(0, new Vector4(radius, 0, 0, 0), origin, Quaternion.Identity, direction, maxDistance, out hit, layerMask, ignore, hitTriggers);

        public static bool BoxCast(Vector3 center, Vector3 halfExtents, Quaternion rotation, Vector3 direction, float maxDistance, out RaycastHit hit,
            uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false) =>
            Cast(1, new Vector4(halfExtents, 0), center, rotation, direction, maxDistance, out hit, layerMask, ignore, hitTriggers);

        /// <summary>A capsule (along its y: halfHeight is half its straight part) swept along a direction</summary>
        public static bool CapsuleCast(Vector3 center, float radius, float halfHeight, Quaternion rotation, Vector3 direction, float maxDistance,
            out RaycastHit hit, uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false) =>
            Cast(2, new Vector4(radius, halfHeight, 0, 0), center, rotation, direction, maxDistance, out hit, layerMask, ignore, hitTriggers);

        private static Entity[] Overlap(int shape, Vector4 size, Vector3 center, Quaternion rotation, uint layerMask, Entity ignore, bool hitTriggers)
        {
            float* s = stackalloc float[4] { size.X, size.Y, size.Z, size.W };
            float* c = stackalloc float[3] { center.X, center.Y, center.Z };
            float* r = stackalloc float[4] { rotation.X, rotation.Y, rotation.Z, rotation.W };
            var entities = new ulong[MaxHits];
            fixed (ulong* e = entities)
            {
                int count = Math.Min(Native.Api->Overlap(shape, s, c, r, layerMask, ignore.Id, hitTriggers ? 1 : 0, e, MaxHits), MaxHits);
                var result = new Entity[count];
                for (int i = 0; i < count; i++) result[i] = new Entity(entities[i]);
                return result;
            }
        }

        /// <summary>The entities whose bodies are inside or touch the sphere (not the ground)</summary>
        public static Entity[] OverlapSphere(Vector3 center, float radius, uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false) =>
            Overlap(0, new Vector4(radius, 0, 0, 0), center, Quaternion.Identity, layerMask, ignore, hitTriggers);

        public static Entity[] OverlapBox(Vector3 center, Vector3 halfExtents, Quaternion rotation, uint layerMask = Layers.All, Entity ignore = default, bool hitTriggers = false) =>
            Overlap(1, new Vector4(halfExtents, 0), center, rotation, layerMask, ignore, hitTriggers);

        public static Entity[] OverlapCapsule(Vector3 center, float radius, float halfHeight, Quaternion rotation, uint layerMask = Layers.All,
            Entity ignore = default, bool hitTriggers = false) =>
            Overlap(2, new Vector4(radius, halfHeight, 0, 0), center, rotation, layerMask, ignore, hitTriggers);
    }

    public static unsafe class Input
    {
        // --- Named input: what the player means, mapped to keys in Window > Input Actions (Settings/Input.json) ---

        /// <summary>An action ("Jump", "Fire") is held</summary>
        public static bool GetAction(string name) { fixed (byte* p = Native.Utf8(name)) return Native.Api->GetAction(p, 0) != 0; }
        /// <summary>An action was pressed this frame</summary>
        public static bool GetActionDown(string name) { fixed (byte* p = Native.Utf8(name)) return Native.Api->GetAction(p, 1) != 0; }
        /// <summary>An action was released this frame</summary>
        public static bool GetActionUp(string name) { fixed (byte* p = Native.Utf8(name)) return Native.Api->GetAction(p, 2) != 0; }
        /// <summary>An axis ("MoveX"): +1 while a positive key is held, -1 while a negative one is, else 0</summary>
        public static float GetAxis(string name) { fixed (byte* p = Native.Utf8(name)) return Native.Api->GetAxis(p); }
        /// <summary>Two axes as a direction, no longer than 1 (diagonals are not faster)</summary>
        public static Vector2 GetVector(string xAxis, string yAxis)
        {
            var v = new Vector2(GetAxis(xAxis), GetAxis(yAxis));
            return v.LengthSquared() > 1.0f ? Vector2.Normalize(v) : v;
        }

        // --- Keys and buttons themselves ---

        public static bool GetKey(Key key) => Native.Api->GetKey((int)key, 0) != 0;
        /// <summary>Pressed this frame</summary>
        public static bool GetKeyDown(Key key) => Native.Api->GetKey((int)key, 1) != 0;
        /// <summary>Released this frame</summary>
        public static bool GetKeyUp(Key key) => Native.Api->GetKey((int)key, 2) != 0;
        /// <summary>0 left, 1 middle, 2 right</summary>
        public static bool GetMouseButton(int button) => Native.Api->GetMouseButton(button, 0) != 0;
        public static bool GetMouseButtonDown(int button) => Native.Api->GetMouseButton(button, 1) != 0;
        public static bool GetMouseButtonUp(int button) => Native.Api->GetMouseButton(button, 2) != 0;

        /// <summary>How far the mouse moved this frame, pixels (also while it is captured outside edit mode)</summary>
        public static Vector2 MouseDelta { get { float* m = stackalloc float[4]; Native.Api->GetMouse(m); return new Vector2(m[0], m[1]); } }
        /// <summary>Where the pointer is in the window, pixels</summary>
        public static Vector2 MousePosition { get { float* m = stackalloc float[4]; Native.Api->GetMouse(m); return new Vector2(m[2], m[3]); } }

        /// <summary>On: the mouse pointer stays free while the game plays (to click the world: click to move); off: it is
        /// captured and looks around, unless UI buttons are shown. Off again when play stops.</summary>
        public static bool PointerFree
        {
            get => Native.Api->PointerFree(-1) != 0;
            set => Native.Api->PointerFree(value ? 1 : 0);
        }
    }

    /// <summary>
    /// The mouse cursor while the game plays with the pointer free (UI buttons shown, or Input.PointerFree): the scene's
    /// own (Environment window > Mouse cursor) or the system's arrow, unless a script sets another. Back to the scene's
    /// when play stops.
    /// </summary>
    /// <summary>
    /// Its Material component: node materials (made in Window > Material Editor, files under Materials/) in place of
    /// its model's (or sphere's) own, one for every slot or one per slot. Parameters (the materials' Scalar / Color
    /// Parameter nodes) set here are for this entity alone; Materials.SetScalar sets them for everything using a material.
    /// Changes show the next frame without rebuilding the scene, unless the material turns to or from glass, alpha
    /// testing or emission.
    /// </summary>
    public sealed unsafe class EntityMaterial
    {
        private readonly Entity entity;
        internal EntityMaterial(Entity entity) { this.entity = entity; }

        private float Control(int action, string file = null, string name = null, float* value = null, int slot = -1)
        {
            fixed (byte* f = Native.Utf8(file ?? ""))
            fixed (byte* n = Native.Utf8(name ?? ""))
                return Native.Api->MaterialControl(entity.Id, action, f, n, value, slot);
        }

        public bool Exists => Control(0) != 0.0f;
        /// <summary>Material slots of its model (1 for a sphere, 0 if it takes no materials)</summary>
        public int SlotCount => (int)Control(9);
        /// <summary>Gives it a material file ("Materials/Glass.foxmat", or just "Glass") on a slot, or on every slot (-1);
        /// "" puts the model's own back. Adds the component when it has none.</summary>
        public bool Assign(string material, int slot = -1) => Control(1, material ?? "", null, null, slot) != 0.0f;
        /// <summary>Removes the component: the model's own materials again</summary>
        public void Remove() => Control(2);
        public bool Enabled
        {
            get => Control(8, null, null, null, -1) != 0.0f;
            set => Control(8, null, null, null, value ? 1 : 0);
        }
        /// <summary>The material file of a slot (-1: the one for every slot)</summary>
        public string File(int slot = -1)
        {
            byte* buffer = stackalloc byte[512];
            int length = Native.Api->GetMaterialFile(entity.Id, slot, buffer, 512);
            return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 511)) : "";
        }

        /// <summary>A Scalar Parameter of its materials, for this entity alone</summary>
        public void SetScalar(string name, float value) { float* v = stackalloc float[4] { value, value, value, value }; Control(3, null, name, v); }
        /// <summary>A Color Parameter of its materials, for this entity alone</summary>
        public void SetColor(string name, Vector3 color) { float* v = stackalloc float[4] { color.X, color.Y, color.Z, 1.0f }; Control(3, null, name, v); }
        public float GetScalar(string name) { float* v = stackalloc float[4]; Control(4, null, name, v); return v[0]; }
        public Vector3 GetColor(string name) { float* v = stackalloc float[4]; Control(4, null, name, v); return new Vector3(v[0], v[1], v[2]); }
        /// <summary>Whether its materials have the parameter</summary>
        public bool HasParameter(string name) { float* v = stackalloc float[4]; return Control(4, null, name, v) != 0.0f; }
        /// <summary>Back to the material's value</summary>
        public void ResetParameter(string name) => Control(5, null, name);
    }

    /// <summary>Node material files (Materials/*.foxmat): parameters for everything using a material</summary>
    public static unsafe class Materials
    {
        private static float Control(int action, string file, string name = null, float* value = null)
        {
            fixed (byte* f = Native.Utf8(file ?? ""))
            fixed (byte* n = Native.Utf8(name ?? ""))
                return Native.Api->MaterialControl(0, action, f, n, value, -1);
        }

        /// <summary>Whether the file ("Materials/Water.foxmat", or just "Water") is a material that can be read</summary>
        public static bool Exists(string material) => Control(10, material) != 0.0f;
        /// <summary>A Scalar Parameter for every entity using the material (values an entity sets itself win)</summary>
        public static void SetScalar(string material, string name, float value) { float* v = stackalloc float[4] { value, value, value, value }; Control(6, material, name, v); }
        public static void SetColor(string material, string name, Vector3 color) { float* v = stackalloc float[4] { color.X, color.Y, color.Z, 1.0f }; Control(6, material, name, v); }
        public static float GetScalar(string material, string name) { float* v = stackalloc float[4]; Control(7, material, name, v); return v[0]; }
        public static Vector3 GetColor(string material, string name) { float* v = stackalloc float[4]; Control(7, material, name, v); return new Vector3(v[0], v[1], v[2]); }
    }

    /// <summary>The particles an entity gives off (its ParticleComponent; a composite effect's emitters under it play as
    /// one). Settings are named as in effect files (Effects/*.foxfx): "rate", "lifetime", "size", "speed", "gravity",
    /// "drag", "turbulence", "color", "brightness", "colors", "sizes", "look", ...</summary>
    public sealed unsafe class EntityParticles
    {
        private readonly Entity entity;
        internal EntityParticles(Entity entity) { this.entity = entity; }

        private float Control(int action, string name = null, string text = null, float value = -1.0f, byte* buffer = null, int capacity = 0)
        {
            fixed (byte* n = Native.Utf8(name ?? ""))
            fixed (byte* t = Native.Utf8(text ?? ""))
                return Native.Api->ParticleControl(entity.Id, action, n, t, value, buffer, capacity);
        }

        /// <summary>Whether it (or anything under it) gives off particles</summary>
        public bool Exists => Control(0) != 0.0f;
        public bool Enabled { get => Control(1) != 0.0f; set => Control(1, null, null, value ? 1.0f : 0.0f); }
        /// <summary>Every particle gone and every emitter's cycle from the start (an explosion goes off again)</summary>
        public void Restart() => Control(2);
        public bool Paused { get => Control(3) != 0.0f; set => Control(3, null, null, value ? 1.0f : 0.0f); }
        /// <summary>Gives off this many at once (from each emitter)</summary>
        public void Burst(int count) => Control(4, null, null, count);
        /// <summary>How many particles are alive now</summary>
        public int Alive => (int)Control(5);
        /// <summary>Its simulation's speed (1: normal, 0.25: slow motion)</summary>
        public float Speed { get => Control(8); set => Control(8, null, null, Math.Max(value, 0.0f)); }

        /// <summary>Sets a setting from its JSON ("2.5", "[1, 0.5, 0]", "\"lit\""). False if it has no such setting.</summary>
        public bool SetJson(string setting, string json) => Control(6, setting, json) != 0.0f;
        public bool Set(string setting, float value) => SetJson(setting, value.ToString(System.Globalization.CultureInfo.InvariantCulture));
        public bool Set(string setting, bool value) => SetJson(setting, value ? "true" : "false");
        public bool Set(string setting, Vector3 value) => SetJson(setting, string.Format(System.Globalization.CultureInfo.InvariantCulture, "[{0},{1},{2}]", value.X, value.Y, value.Z));
        /// <summary>A text setting ("look": "glow", "lit", "heat", "liquid"; "sprite": an image; "shape": "sphere", ...)</summary>
        public bool Set(string setting, string value) => SetJson(setting, "\"" + (value ?? "").Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"");
        /// <summary>A setting's JSON ("" if there is no such setting)</summary>
        public string GetJson(string setting)
        {
            byte* buffer = stackalloc byte[4096];
            int length = (int)Control(7, setting, null, -1.0f, buffer, 4096);
            return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 4095)) : "";
        }
        public float GetFloat(string setting)
        {
            float.TryParse(GetJson(setting), System.Globalization.NumberStyles.Float, System.Globalization.CultureInfo.InvariantCulture, out float value);
            return value;
        }
        public Vector3 GetVector(string setting)
        {
            string[] parts = GetJson(setting).Trim('[', ']').Split(',');
            if (parts.Length < 3) return Vector3.Zero;
            var c = System.Globalization.CultureInfo.InvariantCulture;
            return new Vector3(float.Parse(parts[0], c), float.Parse(parts[1], c), float.Parse(parts[2], c));
        }
        /// <summary>Takes the settings of an effect ("Smoke", "Embers", or an effect file) for this emitter (adds one if it has none)</summary>
        public bool Use(string effect) => Control(9, null, effect) != 0.0f;
    }

    /// <summary>Particle effects: the built-in ones ("Campfire", "Torch", "Candle", "Explosion", "Smoke", "Steam", "Snow",
    /// "Fireworks", "Portal", ...) and effect files (Effects/*.foxfx, or a path)</summary>
    public static unsafe class Effects
    {
        /// <summary>Places an effect at position (under parent if given: it follows it). Its root entity; an invalid one if
        /// there is no such effect.</summary>
        public static Entity Spawn(string effect, Vector3 position, Entity parent = default)
        {
            float* p = stackalloc float[3] { position.X, position.Y, position.Z };
            fixed (byte* n = Native.Utf8(effect ?? "")) return new Entity(Native.Api->SpawnEffect(n, p, parent.Id));
        }

        /// <summary>The effects there are: the built-in ones by name, then the effect files</summary>
        public static string[] List()
        {
            int length = Native.Api->ListEffects(null, 0);
            byte* buffer = stackalloc byte[length + 1];
            Native.Api->ListEffects(buffer, length + 1);
            return System.Text.Encoding.UTF8.GetString(buffer, length).Split('\n', StringSplitOptions.RemoveEmptyEntries);
        }
    }

    /// <summary>The time of day (Environment window > Time of day): the hour moves the sun, and the sky darkens at night</summary>
    public static unsafe class Sky
    {
        static float Get(int action) => Native.Api->TimeOfDayControl(action, 0, 0.0f);
        static void Set(int action, float value) => Native.Api->TimeOfDayControl(action, 1, value);

        /// <summary>Whether the time of day lights the scene</summary>
        public static bool TimeOfDay { get => Get(0) != 0.0f; set => Set(0, value ? 1.0f : 0.0f); }
        /// <summary>The hour, 0..24 (12: noon)</summary>
        public static float Hour { get => Get(1); set => Set(1, value); }
        /// <summary>Seconds of game time a whole day takes (0: the hour stays)</summary>
        public static float DayLength { get => Get(2); set => Set(2, value); }
        /// <summary>Degrees of the sun above the horizon (negative: below)</summary>
        public static float SunElevation => Get(3);
        /// <summary>0 at night .. 1 by day</summary>
        public static float Daylight => Get(4);
        /// <summary>The sun is down and dusk is over</summary>
        public static bool IsNight => Get(4) < 0.05f;
        /// <summary>Degrees of the sun from north towards east</summary>
        public static float SunAzimuth => Get(5);
    }

    /// <summary>The scene's culling grid (Environment window > Culling grid): what the game sets is undone when it stops</summary>
    public static unsafe class CullingGrid
    {
        static float Get(int action) => Native.Api->GridCullControl(action, 0, 0.0f);
        static void Set(int action, float value) => Native.Api->GridCullControl(action, 1, value);

        /// <summary>Cull by grid</summary>
        public static bool Enabled { get => Get(0) != 0.0f; set => Set(0, value ? 1.0f : 0.0f); }
        /// <summary>Metres: the sides of a cell. The grid keeps covering the same ground.</summary>
        public static float CellSize { get => Get(1); set => Set(1, value); }
        /// <summary>Cells round those seen (or round the player's) that stay in too</summary>
        public static int Margin { get => (int)Get(2); set => Set(2, value); }
        /// <summary>Metres along the view that count as seen</summary>
        public static float ViewDistance { get => Get(3); set => Set(3, value); }
        public static int CellsInUse => (int)Get(4);
        public static int Cells => (int)Get(5);
        /// <summary>Instances in the acceleration structure</summary>
        public static int InstancesKept => (int)Get(6);
        public static int InstancesCulled => (int)Get(7);
        /// <summary>CPU milliseconds the culling took this frame</summary>
        public static float Milliseconds => Get(8);
    }

    /// <summary>How large the textures of models and materials may be: 512, 1024, 2048 or 4096 texels across, or as they are</summary>
    public enum TextureQuality { Low, Medium, High, VeryHigh, UltraHigh }

    /// <summary>How many pixels are traced, of the display's: a ninth, a quarter, a third, not quite half, or all of them. DLSS
    /// makes the full image of them (without it they are stretched)</summary>
    public enum RenderResolution { UltraPerformance, Performance, Balanced, Quality, Native }

    /// <summary>Why the image is lighter than the settings ask for, for now</summary>
    public enum LighterReason { None, Battery, Heat }

    /// <summary>Settings of the renderer a game's settings menu can offer. They are kept (Settings/Render.json), not undone when
    /// play stops. Setting Resolution, LightBounces, FrameLimit or DetailedWater makes all four the game's own: from then on it
    /// plays with them instead of the engine's render preset (the editor keeps its preset for editing).</summary>
    public static unsafe class Graphics
    {
        /// <summary>Lower: less video memory. Pictures of the screen's UI stay sharp. In a scene with a world a higher one takes as
        /// long as loading its textures; in a menu without one, the next scene loads with it.</summary>
        public static TextureQuality TextureQuality
        {
            get => (TextureQuality)(int)Native.Api->GraphicsControl(0, 0.0f);
            set => Native.Api->GraphicsControl(1, (float)value);
        }
        /// <summary>Megabytes of video memory the textures loaded now take</summary>
        public static int TextureMegabytes => (int)Native.Api->GraphicsControl(2, 0.0f);
        /// <summary>Megabytes of video memory the GPU has</summary>
        public static int VideoMegabytes => (int)Native.Api->GraphicsControl(3, 0.0f);
        /// <summary>Megabytes of video memory the game uses now, textures included</summary>
        public static int UsedMegabytes => (int)Native.Api->GraphicsControl(4, 0.0f);

        /// <summary>Megabytes of video memory the game takes in a scene ("Scenes/....json") at a texture quality, for a settings
        /// menu while that scene is not loaded: as measured a few seconds into it when it was last played, once a script has asked
        /// (Settings/VideoMemory.json; a published game brings the editor's along). -1: not known yet.</summary>
        public static int SceneMegabytes(string scene, TextureQuality quality)
        {
            fixed (byte* p = Native.Utf8(scene ?? "")) return (int)Native.Api->SceneMemory(p, (int)quality, -1, 0);
        }
        /// <summary>The same at another render resolution</summary>
        public static int SceneMegabytes(string scene, TextureQuality quality, RenderResolution resolution)
        {
            fixed (byte* p = Native.Utf8(scene ?? "")) return (int)Native.Api->SceneMemory(p, (int)quality, (int)resolution, 0);
        }
        /// <summary>Whether the scene fits in the video memory there is for the game with these, nothing lowered for it and a
        /// little left free. True while it is not known (SceneMegabytes -1)</summary>
        public static bool Fits(string scene, TextureQuality quality, RenderResolution resolution)
        {
            fixed (byte* p = Native.Utf8(scene ?? "")) return Native.Api->SceneMemory(p, (int)quality, (int)resolution, 2) != 0.0f;
        }
        /// <summary>The part of SceneMegabytes that is textures</summary>
        public static int SceneTextureMegabytes(string scene, TextureQuality quality)
        {
            fixed (byte* p = Native.Utf8(scene ?? "")) return (int)Native.Api->SceneMemory(p, (int)quality, -1, 1);
        }

        /// <summary>How many pixels are traced</summary>
        public static RenderResolution Resolution
        {
            get => (RenderResolution)(int)Native.Api->GraphicsControl(5, 0.0f);
            set => Native.Api->GraphicsControl(6, (float)value);
        }
        /// <summary>How many times light goes on from a surface to the next, 1 to 8: more light in shaded places, more work</summary>
        public static int LightBounces
        {
            get => (int)Native.Api->GraphicsControl(7, 0.0f);
            set => Native.Api->GraphicsControl(8, value);
        }
        /// <summary>Frames per second at most (0: as many as the display shows)</summary>
        public static int FrameLimit
        {
            get => (int)Native.Api->GraphicsControl(9, 0.0f);
            set => Native.Api->GraphicsControl(10, value);
        }
        /// <summary>Water's reflection and what is seen through it both in every frame, and its ripples in every ray</summary>
        public static bool DetailedWater
        {
            get => Native.Api->GraphicsControl(11, 0.0f) != 0.0f;
            set => Native.Api->GraphicsControl(12, value ? 1.0f : 0.0f);
        }
        /// <summary>The game has set its own quality (now or in an earlier run). False: a first start, to choose a fitting one</summary>
        public static bool HasOwnQuality => Native.Api->GraphicsControl(13, 0.0f) != 0.0f;
        /// <summary>Megabytes of video memory the system lets the game use now: less than VideoMegabytes, as other programs need some</summary>
        public static int AvailableMegabytes => (int)Native.Api->GraphicsControl(14, 0.0f);
        /// <summary>The resolution rendered at now: lower than Resolution on battery, when hot or short of video memory</summary>
        public static RenderResolution RenderedResolution => (RenderResolution)(int)Native.Api->GraphicsControl(15, 0.0f);
        /// <summary>Why the image is lighter than the settings ask for now</summary>
        public static LighterReason Lighter => (LighterReason)(int)Native.Api->GraphicsControl(16, 0.0f);
        /// <summary>Textures were made smaller, because video memory was short, since ForgetLowered (kept from run to run)</summary>
        public static bool TexturesWereLowered => ((int)Native.Api->GraphicsControl(17, 0.0f) & 1) != 0;
        /// <summary>Resolution was lowered (it is now what fitted), because video memory was short, since ForgetLowered</summary>
        public static bool ResolutionWasLowered => ((int)Native.Api->GraphicsControl(17, 0.0f) & 2) != 0;
        public static void ForgetLowered() => Native.Api->GraphicsControl(18, 0.0f);
        /// <summary>A laptop's or a mid-range GPU</summary>
        public static bool ModestGpu => Native.Api->GraphicsControl(19, 0.0f) != 0.0f;
        /// <summary>DLSS denoises and enlarges the image; otherwise a simpler filter does, and lower resolutions look softer</summary>
        public static bool UsesDlss => Native.Api->GraphicsControl(20, 0.0f) != 0.0f;
    }

    public static unsafe class Profiler
    {
        /// <summary>The GPU's milliseconds in a section of the frame, averaged ("trace", "denoise", "clusters", "instances",
        /// "tlas"... as the window's title and the GPU Profiler name them), or in all of it</summary>
        public static float GpuMilliseconds(string section = "")
        {
            fixed (byte* p = Native.Utf8(section)) return Native.Api->GpuTime(p);
        }

        /// <summary>The CPU's milliseconds in a section of the frame, averaged ("scene update", "record", "ui"...), in its
        /// work without the waits for the GPU and the display (""), or in all of it ("frame")</summary>
        public static float CpuMilliseconds(string section = "")
        {
            fixed (byte* p = Native.Utf8("cpu:" + section)) return Native.Api->GpuTime(p);
        }
    }

    public static unsafe class Cursor
    {
        /// <summary>An image (png, ...; from the working directory, e.g. "Textures/cursors/hand.png") as the cursor, at the
        /// scene's cursor size; hotspot: the pixel of the image that points, from its top left corner. "" for the system's arrow.</summary>
        public static void Set(string image, int hotspotX = 0, int hotspotY = 0)
        {
            fixed (byte* p = Native.Utf8(image ?? "")) Native.Api->CursorControl(0, p, hotspotX, hotspotY);
        }

        /// <summary>The scene's own cursor again</summary>
        public static void Reset() => Native.Api->CursorControl(1, null, 0, 0);

        /// <summary>Off: no pointer shows while it is free (e.g. a sprite drawn in its place); it still points and clicks</summary>
        public static bool Visible
        {
            get => Native.Api->CursorControl(2, null, -1, 0) != 0;
            set => Native.Api->CursorControl(2, null, value ? 1 : 0, 0);
        }

        /// <summary>The image in use now ("": the system's arrow)</summary>
        public static string Image
        {
            get
            {
                byte* buffer = stackalloc byte[512];
                int length = Native.Api->CursorControl(3, buffer, 512, 0);
                return length > 0 ? System.Text.Encoding.UTF8.GetString(buffer, Math.Min(length, 511)) : "";
            }
        }
    }

    public static unsafe class Time
    {
        private static double Get(int i) { double* t = stackalloc double[4]; Native.Api->GetTime(t); return t[i]; }
        /// <summary>Game seconds since play started</summary>
        public static double Elapsed => Get(0);
        /// <summary>This frame's step of game time, seconds</summary>
        public static float Delta => (float)Get(1);
        /// <summary>The game's speed (1: real time)</summary>
        public static float Scale => (float)Get(2);
        public static long Frame => (long)Get(3);
    }

    public static class Debug
    {
        public static void Log(object message) => Native.Log(0, message?.ToString() ?? "null");
        public static void Warn(object message) => Native.Log(1, message?.ToString() ?? "null");
        public static void Error(object message) => Native.Log(2, message?.ToString() ?? "null");
    }
}
