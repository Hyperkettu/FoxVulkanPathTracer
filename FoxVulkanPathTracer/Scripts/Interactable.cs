using System;
using System.Collections.Generic;
using System.Numerics;
using Fox;

// Something Hyperfox can do something with when near it: within radius metres (measured along the ground) its action
// ("Collect Scroll") is offered in the circle menu around him. For now the one action done is collecting: the item is
// taken (it shrinks away) and kept in Interactable.Collected.
// A collectable glows more as he comes near and pulses while within reach (its material's parameters: Tint, its colour
// and glow, and Amount, how strongly it glows).
public class Interactable : Script
{
    public string action = "Collect";
    public string item = "Scroll";
    public float radius = 2.5f;
    public float hover = 0.75f;   // Metres above the ground it floats at (collectables)
    public string player = "Fox";
    public Vector3 color = new Vector3(1.0f, 0.62f, 0.18f); // Its colour and glow

    /// <summary>All there are in the scene, not yet used up</summary>
    public static readonly List<Interactable> All = new List<Interactable>();
    /// <summary>The names of the items collected</summary>
    public static readonly List<string> Collected = new List<string>();

    /// <summary>What the menu says: "Collect Scroll"</summary>
    public string Label => action + " " + item;
    /// <summary>The ground point it is measured from</summary>
    public Vector3 Ground { get; private set; }
    public bool InReach { get; private set; }
    public bool Done { get; private set; }

    private Entity fox;
    private Vector3 home;
    private Vector3 size;
    private float clock, glow = 0.15f, taken = -1.0f;
    private readonly float phase = (float)new Random().NextDouble() * 6.0f;

    public override void OnStart()
    {
        fox = Entity.Find(player);
        Entity.Material.SetColor("Tint", color);
        size = Entity.Scale;
        Vector3 p = Entity.Position;
        Ground = new Vector3(p.X, p.Y - hover, p.Z);
        if (Physics.Raycast(new Vector3(p.X, p.Y + 40.0f, p.Z), -Vector3.UnitY, 120.0f, out RaycastHit hit, Layers.All, Entity))
            Ground = hit.Point;
        home = Ground + new Vector3(0.0f, hover, 0.0f);
        Entity.Position = home;
        if (!All.Contains(this)) All.Add(this);
    }

    public override void OnStop() => All.Remove(this);

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        if (taken >= 0.0f) { Vanish(deltaTime); return; }

        float distance = float.MaxValue;
        if (fox.IsValid)
        {
            Vector3 d = fox.Position - Ground;
            distance = MathF.Sqrt(d.X * d.X + d.Z * d.Z);
        }
        InReach = distance <= radius;

        // Faint far away, brighter coming near, pulsing within reach
        float near = Math.Clamp(1.0f - (distance - radius) / (radius * 1.5f), 0.0f, 1.0f);
        float want = InReach ? 2.6f + 1.4f * MathF.Sin(clock * 6.0f) : 0.15f + 0.9f * near;
        glow += (want - glow) * Math.Min(deltaTime * 8.0f, 1.0f);
        Entity.Material.SetScalar("Amount", glow);

        Entity.Position = home + new Vector3(0.0f, 0.08f * MathF.Sin(clock * 2.0f + phase), 0.0f);
    }

    /// <summary>Does its action (collects it)</summary>
    public void Do()
    {
        if (Done) return;
        Done = true;
        InReach = false;
        All.Remove(this);
        Collected.Add(item);
        Debug.Log("Collected " + item);
        taken = 0.0f;
    }

    // Taken: flares up, rises and shrinks away
    private void Vanish(float deltaTime)
    {
        taken += deltaTime;
        float t = Math.Min(taken / 0.6f, 1.0f);
        Entity.Material.SetScalar("Amount", 6.0f * (1.0f - t) + 0.5f);
        Entity.Scale = size * MathF.Max(1.0f + 0.4f * MathF.Sin(t * MathF.PI) - t, 0.01f);
        Entity.Position = home + new Vector3(0.0f, 0.9f * t * t, 0.0f);
        if (t >= 1.0f) Entity.Active = false;
    }
}
