using System;
using System.Collections.Generic;
using System.Numerics;
using Fox;

// Destruction from a script (Destructible components, after Unreal's Chaos). It aims through the middle of the screen
// (the crosshair; while the game plays the mouse turns the camera), or at the mouse pointer when aimAtMouse is set.
//   Left click   fires a cannonball from the camera (hits break what they strike)
//   Right click  an explosion where it aims: damage to destructibles around it, and everything near thrown away
//   B            breaks the destructible it aims at apart at once (BreakAll)
//   R            repairs every destructible (whole again)
// Cannonballs are a pool of hidden entities (Cannonball 1, 2, ...) shown and thrown in turn: no spawning, no rebuild.
// An entity with a point light (blastLight) flashes where an explosion goes off.
public class Demolisher : Script
{
    public string ballPrefix = "Cannonball";
    public float ballSpeed = 30.0f;
    public float blastRadius = 3.0f;
    public float blastDamage = 3000.0f;
    public float blastSpeed = 9.0f;
    public string blastLight = "Blast light";
    public string targets = "Brick wall,Back wall,Pillar left,Pillar right,Crate 1,Crate 2,Crate 3,Glass pane";
    public bool aimAtMouse = false;

    private readonly List<Entity> balls = new List<Entity>();
    private int next;
    private Entity launching;
    private Vector3 launchVelocity;
    private Entity flash;
    private float flashLeft;
    private float flashIntensity;

    public override void OnStart()
    {
        for (int i = 1; ; i++)
        {
            Entity ball = Entity.Find($"{ballPrefix} {i}");
            if (!ball.IsValid) break;
            ball.Active = false;
            balls.Add(ball);
        }
        flash = Entity.Find(blastLight);
        if (flash.IsValid && flash.Light.Exists)
        {
            flashIntensity = flash.Light.Intensity;
            flash.Light.Enabled = false;
        }
        Debug.Log($"Demolisher: {balls.Count} cannonballs. Left click: fire, right click: explosion, B: break apart, R: repair all");
    }

    public override void OnUpdate(float deltaTime)
    {
        // A ball shown last frame has its body now: off it goes
        if (launching.IsValid)
        {
            launching.Physics.Velocity = launchVelocity;
            launching.Physics.AngularVelocity = Vector3.Zero;
            launching = default;
        }

        Ray ray = Screen.PointToRay(aimAtMouse ? Input.MousePosition : Screen.Size * 0.5f);
        if (Input.GetMouseButtonDown(0) && balls.Count > 0)
        {
            Entity ball = balls[next];
            next = (next + 1) % balls.Count;
            ball.Position = ray.Origin + ray.Direction * 1.5f;
            ball.Active = true;
            launching = ball;
            launchVelocity = ray.Direction * ballSpeed;
        }
        if (Input.GetMouseButtonDown(2) && Physics.Raycast(ray.Origin, ray.Direction, 300.0f, out RaycastHit hit))
        {
            int broken = Destruction.Explode(hit.Point, blastRadius, blastDamage, blastSpeed);
            Debug.Log($"Demolisher: boom at ({hit.Point.X:F1}, {hit.Point.Y:F1}, {hit.Point.Z:F1}), {broken} pieces broke off");
            if (flash.IsValid && flash.Light.Exists)
            {
                flash.Position = hit.Point + hit.Normal * 0.5f;
                flash.Light.Enabled = true;
                flash.Light.Intensity = flashIntensity;
                flashLeft = 0.25f;
            }
        }
        if (Input.GetKeyDown(Key.B) && Physics.Raycast(ray.Origin, ray.Direction, 300.0f, out RaycastHit aimed)
            && aimed.Entity.IsValid && aimed.Entity.Destructible.Exists)
        {
            int broken = aimed.Entity.Destructible.BreakAll();
            Debug.Log($"Demolisher: {aimed.Entity.Name} broken apart ({broken} pieces)");
        }
        if (Input.GetKeyDown(Key.R))
        {
            foreach (string name in targets.Split(','))
            {
                Entity target = Entity.Find(name.Trim());
                if (target.IsValid && target.Destructible.Exists) target.Destructible.Repair();
            }
            Debug.Log("Demolisher: everything repaired");
        }

        // The flash fades
        if (flashLeft > 0.0f)
        {
            flashLeft -= deltaTime;
            if (flash.IsValid)
            {
                flash.Light.Intensity = flashIntensity * MathF.Max(0.0f, flashLeft / 0.25f);
                if (flashLeft <= 0.0f) flash.Light.Enabled = false;
            }
        }
    }
}
