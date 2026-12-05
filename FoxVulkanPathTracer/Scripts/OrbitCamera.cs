using System;
using System.Numerics;
using Fox;

// On an entity with a Camera component: circles a point, looking at it. The mouse turns it around and up and down
// (while the game has the pointer); A / D (or the arrow keys) turn it too, W / S come closer and go back.
public class OrbitCamera : Script
{
    public float targetX = 0.0f, targetY = 1.2f, targetZ = 0.0f;
    public float degreesPerSecond = 60.0f;
    public float mouseDegreesPerPixel = 0.15f;

    private float yaw, pitch, distance;

    public override void OnStart()
    {
        // From where it was put in the scene
        Vector3 from = Entity.Position - Target;
        distance = MathF.Max(2.0f, from.Length());
        yaw = MathF.Atan2(from.X, from.Z) * 180.0f / MathF.PI;
        pitch = MathF.Asin(Math.Clamp(from.Y / distance, -1.0f, 1.0f)) * 180.0f / MathF.PI;
    }

    private Vector3 Target => new Vector3(targetX, targetY, targetZ);

    public override void OnUpdate(float deltaTime)
    {
        Vector2 mouse = Input.MouseDelta;
        yaw += mouse.X * mouseDegreesPerPixel;
        pitch = Math.Clamp(pitch + mouse.Y * mouseDegreesPerPixel, 3.0f, 75.0f);
        if (Input.GetKey(Key.A) || Input.GetKey(Key.Left)) yaw -= degreesPerSecond * deltaTime;
        if (Input.GetKey(Key.D) || Input.GetKey(Key.Right)) yaw += degreesPerSecond * deltaTime;
        if (Input.GetKey(Key.W) || Input.GetKey(Key.Up)) distance = MathF.Max(3.0f, distance - 8.0f * deltaTime);
        if (Input.GetKey(Key.S) || Input.GetKey(Key.Down)) distance = MathF.Min(60.0f, distance + 8.0f * deltaTime);

        float y = yaw * MathF.PI / 180.0f, p = pitch * MathF.PI / 180.0f;
        Entity.Position = Target + new Vector3(MathF.Sin(y) * MathF.Cos(p), MathF.Sin(p), MathF.Cos(y) * MathF.Cos(p)) * distance;
        Entity.AimAt(Target);
    }
}
