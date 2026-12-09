using System;
using System.Collections.Generic;
using System.Globalization;
using System.Numerics;
using Fox;

// Walks a route of points on the ground ("x,z;x,z;..."), playing its Walk clip and facing the way it goes (a rigged
// model faces +Z). At the end it turns round and walks back, for ever. The labyrinth demo's player: the culling
// grid's Player's cell mode keeps only the walls round it.
public class MazeWalker : Script
{
    public string path = "";
    public float speed = 1.6f;      // m/s
    public float turnSpeed = 8.0f;  // How quickly it turns to face the way (per second)
    public string clip = "Walk";

    private readonly List<Vector2> points = new List<Vector2>();
    private int next;               // The point it walks to
    private int step = 1;           // +1 forward along the route, -1 back
    private float heading;          // Radians round Y

    public override void OnStart()
    {
        points.Clear();
        foreach (string pair in path.Split(';', StringSplitOptions.RemoveEmptyEntries))
        {
            string[] xz = pair.Split(',');
            if (xz.Length == 2 && float.TryParse(xz[0], NumberStyles.Float, CultureInfo.InvariantCulture, out float x)
                && float.TryParse(xz[1], NumberStyles.Float, CultureInfo.InvariantCulture, out float z))
                points.Add(new Vector2(x, z));
        }
        if (points.Count < 2)
        {
            Debug.Warn($"MazeWalker on {Entity.Name}: the path needs two points or more");
            return;
        }
        Vector3 start = Entity.Position;
        Entity.Position = new Vector3(points[0].X, start.Y, points[0].Y);
        next = 1;
        step = 1;
        Vector2 first = points[1] - points[0];
        heading = MathF.Atan2(first.X, first.Y);
        Entity.Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, heading);
        if (Entity.Animator.Exists) Entity.Animator.PlayLoop(clip, 0.0f);
    }

    public override void OnUpdate(float deltaTime)
    {
        if (points.Count < 2) return;
        Vector3 position = Entity.Position;
        Vector2 at = new Vector2(position.X, position.Z);
        float left = speed * deltaTime;
        // Along the route, past as many points as this frame's distance reaches
        while (left > 0.0f)
        {
            Vector2 to = points[next] - at;
            float distance = to.Length();
            if (distance > left)
            {
                at += to / distance * left;
                break;
            }
            at = points[next];
            left -= distance;
            if (next + step < 0 || next + step >= points.Count) step = -step; // The end: back the other way
            next += step;
        }
        Entity.Position = new Vector3(at.X, position.Y, at.Y);

        // Facing the way it goes, turning smoothly at the corners
        Vector2 ahead = points[next] - at;
        if (ahead.LengthSquared() > 1e-6f)
        {
            float target = MathF.Atan2(ahead.X, ahead.Y);
            float difference = MathF.IEEERemainder(target - heading, MathF.PI * 2.0f);
            heading += difference * MathF.Min(1.0f, turnSpeed * deltaTime);
            Entity.Rotation = Quaternion.CreateFromAxisAngle(Vector3.UnitY, heading);
        }
    }
}
