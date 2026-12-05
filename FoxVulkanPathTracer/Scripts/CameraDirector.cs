using System;
using System.Numerics;
using Fox;

// Camera control from a script:
//   C        plays the camera path named in path as a cutscene (C again pauses it, X stops it); while it plays it is
//            what the game looks through, and the game's camera takes over again when it ends
//   Click    picks what is under the mouse (a ray from the camera through the screen point), and knocks it up a little
//   V        picks what is at the centre of the screen (a crosshair: when the mouse is captured)
//   Tab      switches to the camera named in otherCamera and back (camera priorities)
public class CameraDirector : Script
{
    public string path = "Flyover";
    public string otherCamera = "Overview camera";
    public string lookAt = "Player";        // The other camera is aimed at it when the game starts
    public float pickDistance = 200.0f;
    public float knock = 4.0f;              // m/s up given to a picked body

    private Entity other;

    public override void OnStart()
    {
        other = Entity.Find(otherCamera);
        if (other.IsValid && other.Camera.Exists)
        {
            other.Camera.Enabled = false;
            Entity target = Entity.Find(lookAt);
            if (target.IsValid) other.AimAt(target.Position); // Cameras look along -Forward: AimAt turns them to look at it
        }
        if (!CameraPaths.Exists(path)) Debug.Warn($"CameraDirector: no camera path called \"{path}\" ({CameraPaths.Count} in the scene)");
    }

    public override void OnUpdate(float deltaTime)
    {
        // The cutscene
        if (Input.GetKeyDown(Key.C))
        {
            if (CameraPaths.IsPlaying)
            {
                CameraPaths.Pause();
                Debug.Log($"CameraDirector: paused at {CameraPaths.Time:F1} s");
            }
            else if (CameraPaths.Play(path))
            {
                Debug.Log($"CameraDirector: playing \"{path}\" ({CameraPaths.Duration(path):F1} s) from {CameraPaths.Time:F1} s");
            }
        }
        if (Input.GetKeyDown(Key.X))
        {
            CameraPaths.Stop();
            Debug.Log("CameraDirector: cutscene stopped");
        }

        // Picking: under the mouse, or at the screen's centre
        if (Input.GetMouseButtonDown(0)) Pick(Input.MousePosition, "the mouse");
        if (Input.GetKeyDown(Key.V)) Pick(Screen.Size * 0.5f, "the screen's centre");

        // Another camera
        if (Input.GetKeyDown(Key.Tab) && other.IsValid && other.Camera.Exists)
        {
            other.Camera.Enabled = !other.Camera.Enabled;
            other.Camera.Priority = 10;
            Debug.Log($"CameraDirector: looking through {(other.Camera.Enabled ? other.Name : "the game's camera")}");
        }
    }

    private void Pick(Vector2 point, string where)
    {
        if (!Screen.Raycast(point, pickDistance, out RaycastHit hit))
        {
            Debug.Log($"CameraDirector: nothing under {where}");
            return;
        }
        string what = hit.Entity.IsValid ? hit.Entity.Name : "the ground";
        Debug.Log($"CameraDirector: picked {what} under {where} at ({hit.Point.X:F1}, {hit.Point.Y:F1}, {hit.Point.Z:F1}), {hit.Distance:F1} m away");
        // Where it is on the screen (the other way round)
        if (Screen.FromWorld(hit.Point, out Vector2 onScreen, out float depth))
            Debug.Log($"CameraDirector: that point is at ({onScreen.X:F0}, {onScreen.Y:F0}) on the screen, {depth:F1} m in front");
        if (hit.Entity.IsValid)
        {
            var body = hit.Entity.Physics;
            if (body.Exists && body.Mass > 0.0f) body.Velocity += Vector3.UnitY * knock;
        }
    }
}
