// The engine's functions that scripts call, and the scripting entry points the engine calls. Mirrors
// Scripting/ScriptApi.h field by field: the order of the fields is the contract.

using System.Runtime.InteropServices;

namespace Fox.Interop
{
    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct NativeApi
    {
        public delegate* unmanaged<int, byte*, void> Log;

        public delegate* unmanaged<byte*, ulong> FindEntity;
        public delegate* unmanaged<ulong, int> IsValid;
        public delegate* unmanaged<ulong, byte*, int, int> GetName;
        public delegate* unmanaged<ulong, byte*, void> SetName;
        public delegate* unmanaged<ulong, int> GetActive;
        public delegate* unmanaged<ulong, int, void> SetActive;
        public delegate* unmanaged<ulong, ulong> GetParent;
        public delegate* unmanaged<ulong, ulong, void> SetParent;
        public delegate* unmanaged<ulong, ulong*, int, int> GetChildren;
        public delegate* unmanaged<ulong, int, float*, void> GetTransform;
        public delegate* unmanaged<ulong, int, float*, void> SetTransform;

        public delegate* unmanaged<byte*, ulong, ulong> CreateEntity;
        public delegate* unmanaged<byte*, float*, ulong> Spawn;
        public delegate* unmanaged<ulong, ulong> Duplicate;
        public delegate* unmanaged<ulong, void> Destroy;

        public delegate* unmanaged<ulong, int, int> HasComponent;
        public delegate* unmanaged<ulong, int, int> AddComponent;
        public delegate* unmanaged<ulong, int, void> RemoveComponent;
        public delegate* unmanaged<ulong, int, float*, int> GetProperty;
        public delegate* unmanaged<ulong, int, float*, int> SetProperty;
        public delegate* unmanaged<ulong, float*, float*, void> AddImpulse;
        public delegate* unmanaged<ulong, byte*, int> AddScript;
        public delegate* unmanaged<ulong, float*, void> SetNavTarget;

        public delegate* unmanaged<float*, float*, float, ulong, ulong*, float*, int> Raycast;

        public delegate* unmanaged<int, int, int> GetKey;
        public delegate* unmanaged<int, int, int> GetMouseButton;
        public delegate* unmanaged<float*, void> GetMouse;
        public delegate* unmanaged<double*, void> GetTime;
        public delegate* unmanaged<ulong> GetGameCamera;

        public delegate* unmanaged<float*, float*, float, uint, ulong, int, ulong*, float*, int, int> RaycastAll;
        public delegate* unmanaged<int, float*, float*, float*, float*, float, uint, ulong, int, ulong*, float*, int> ShapeCast;
        public delegate* unmanaged<int, float*, float*, float*, uint, ulong, int, ulong*, int, int> Overlap;
        public delegate* unmanaged<int, byte*, int, int> GetLayerName;
        public delegate* unmanaged<byte*, int> LayerFromName;

        public delegate* unmanaged<byte*, int, int> GetAction;
        public delegate* unmanaged<byte*, float> GetAxis;

        public delegate* unmanaged<byte*, int, float*, float, float, int, float, float, long> PlaySound;
        public delegate* unmanaged<long, float, void> StopSound;
        public delegate* unmanaged<long, int> SoundIsPlaying;
        public delegate* unmanaged<long, int, float*, void> SetSoundParameter;
        public delegate* unmanaged<byte*, int, float, float, long> PlayMusic;
        public delegate* unmanaged<float, void> StopMusic;
        public delegate* unmanaged<int, float> GetBusVolume;
        public delegate* unmanaged<int, float, void> SetBusVolume;
        public delegate* unmanaged<ulong, int, int> EntitySound;
        public delegate* unmanaged<ulong, byte*, void> SetSoundFile;
        public delegate* unmanaged<ulong, byte*, void> SetText;
        public delegate* unmanaged<ulong, int, void> PlayUIAnimation;
        public delegate* unmanaged<ulong, int> UIClicked;
        public delegate* unmanaged<ulong, byte*, void> SetUIState;
        public delegate* unmanaged<ulong, byte*, int, int> GetUIState;
        public delegate* unmanaged<int, byte*, float, float> CameraPathControl;
        public delegate* unmanaged<float*, float*, void> ScreenToRay;
        public delegate* unmanaged<float*, float*, int> WorldToScreen;
        public delegate* unmanaged<float*, void> GetScreenSize;
        public delegate* unmanaged<ulong, float*, float, float, int> DamageDestructible;
        public delegate* unmanaged<float*, float, float, float, int> Explode;
        public delegate* unmanaged<ulong, int, float, float> DestructibleControl;
        public delegate* unmanaged<ulong, int, byte*, float, float> AnimatorControl;
        public delegate* unmanaged<ulong, int, int, byte*, int, int> GetAnimatorName;
        public delegate* unmanaged<ulong, byte*, float*, int> GetJointTransform;
        public delegate* unmanaged<int> PointerOverUI;
        public delegate* unmanaged<int, int> PointerFree;
        public delegate* unmanaged<ulong, int, byte*, float*, ulong, float, float> IKControl;
        public delegate* unmanaged<ulong, int, byte*, float, float> MorphControl;
        public delegate* unmanaged<int, byte*, float, float> CutsceneControl;
        public delegate* unmanaged<byte*, int, int> GetPlayingCutscene;
        public delegate* unmanaged<int, byte*, int, int, int> CursorControl;
        public delegate* unmanaged<ulong, int, byte*, byte*, float*, int, float> MaterialControl;
        public delegate* unmanaged<ulong, int, byte*, int, int> GetMaterialFile;
        public delegate* unmanaged<ulong, int, byte*, byte*, float, byte*, int, float> ParticleControl;
        public delegate* unmanaged<byte*, float*, ulong, ulong> SpawnEffect;
        public delegate* unmanaged<byte*, int, int> ListEffects;
        public delegate* unmanaged<int, int, float, float> TimeOfDayControl;
        public delegate* unmanaged<ulong, byte*, byte*, int, int> TextFont;
        public delegate* unmanaged<byte*, int, int> ListFonts;
        public delegate* unmanaged<ulong, int, float*, float> UIControl;
        public delegate* unmanaged<int, ulong, float*, ulong> UIElement;
        public delegate* unmanaged<byte*, byte*, int, float, byte*, byte*, int> LoadScene;
        public delegate* unmanaged<int, ulong, byte*, int> SceneControl;
        public delegate* unmanaged<byte*, int, int> GetSceneFile;
        public delegate* unmanaged<int, int, float, float> GridCullControl;
        public delegate* unmanaged<byte*, float> GpuTime;
        public delegate* unmanaged<int, float, float, float> ZoomBlurControl;
        public delegate* unmanaged<ulong, int, byte*, float, float> BehaviorControl;
        public delegate* unmanaged<ulong, byte*, int, int> GetBehaviorActive;
        public delegate* unmanaged<ulong, float*, float, float, int> SetOutline;
        public delegate* unmanaged<int, float, float> GraphicsControl;
        public delegate* unmanaged<byte*, int, int, int, float> SceneMemory;
    }

    [StructLayout(LayoutKind.Sequential)]
    public unsafe struct ManagedApi
    {
        public delegate* unmanaged<NativeApi*, byte*, int> Initialize;
        public delegate* unmanaged<int> Reload;
        public delegate* unmanaged<ulong, byte*, byte*, long> CreateInstance;
        public delegate* unmanaged<long, void> DestroyInstance;
        public delegate* unmanaged<float, void> Update;
        public delegate* unmanaged<void> StopAll;
        public delegate* unmanaged<byte*, int, int> GetInfo;
        public delegate* unmanaged<ulong, int, ulong, float*, void> Contact;
        public delegate* unmanaged<ulong, int, byte*, byte*, void> Event;
    }

    // Component types and properties (ScriptApi.h)
    public enum PropertyId
    {
        PhysicsVelocity = 0,
        PhysicsAngularVelocity = 1,
        PhysicsMass = 2,
        NavTarget = 3,
        NavSpeed = 4,
        NavArrived = 5,
        NavHasTarget = 6,
        LightColor = 7,
        LightIntensity = 8,
        LightEnabled = 9,
        MeshVisible = 10,
        CameraFov = 11,
        VolumeDensity = 12,
        VolumeColor = 13,
        VolumeGlow = 14,
        PhysicsLayer = 15,
        PhysicsTrigger = 16,
        SoundVolume = 17,
        SoundPitch = 18,
        SoundLoop = 19,
        // 20: the sound's file (not a number)
        CameraEnabled = 21,
        CameraPriority = 22,
        MeshShapeSize = 23,
    }

    internal static unsafe class Native
    {
        internal static NativeApi* Api;

        internal static byte[] Utf8(string text) => System.Text.Encoding.UTF8.GetBytes((text ?? "") + "\0");

        internal static void Log(int level, string message)
        {
            if (Api == null)
            {
                System.Console.WriteLine(message);
                return;
            }
            fixed (byte* p = Utf8(message))
            {
                Api->Log(level, p);
            }
        }
    }
}
