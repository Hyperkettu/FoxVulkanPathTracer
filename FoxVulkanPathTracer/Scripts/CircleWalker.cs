using System;
using System.Numerics;
using Fox;

// Walks round a circle playing its Walk clip, facing the way it goes (a rigged model faces +Z). The clip's foot
// events count its steps.
public class CircleWalker : Script
{
    public float centerX = 0.0f, centerZ = 0.0f;
    public float radius = 3.5f;
    public float speed = 1.5f;      // m/s: what the walk's stride covers
    public string clip = "Walk";

    private float angle;
    private int steps;

    public override void OnStart()
    {
        Vector3 from = Entity.Position - new Vector3(centerX, 0.0f, centerZ);
        angle = MathF.Atan2(from.X, from.Z);
        steps = 0;
        Entity.Animator.PlayLoop(clip, 0.0f);
    }

    public override void OnUpdate(float deltaTime)
    {
        angle += speed / MathF.Max(radius, 0.1f) * deltaTime;
        Vector3 position = new Vector3(centerX + radius * MathF.Sin(angle), Entity.Position.Y, centerZ + radius * MathF.Cos(angle));
        Vector3 direction = new Vector3(MathF.Cos(angle), 0.0f, -MathF.Sin(angle));
        Entity.Position = position;
        Entity.Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, MathF.Atan2(direction.X, direction.Z));
    }

    public override void OnAnimationEvent(string name, string clip)
    {
        if (name.StartsWith("Foot") && ++steps % 10 == 0) Debug.Log($"CircleWalker: {Entity.Name} took {steps} steps");
    }
}
