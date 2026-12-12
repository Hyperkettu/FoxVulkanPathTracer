using System;
using System.Numerics;
using Fox;

// For debugging: the reach of every Interactable drawn on the ground as a ring of dots (the dev menu shows it).
// The dots are kept ready in the scene: "Area ring N" holders, each with its dots.
public class InteractionAreas : Script
{
    /// <summary>Drawn or not (the dev menu's button)</summary>
    public static bool Shown;

    private Entity[][] rings;
    private Vector3[][] points;
    private Interactable[] owners;
    private bool wasShown;

    public override void OnStart()
    {
        Entity[] holders = Entity.Children;
        Array.Sort(holders, (a, b) => string.CompareOrdinal(a.Name, b.Name));
        rings = new Entity[holders.Length][];
        points = new Vector3[holders.Length][];
        owners = new Interactable[holders.Length];
        for (int i = 0; i < holders.Length; i++) { rings[i] = holders[i].Children; holders[i].Active = true; }
        SetAll(false);
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Shown != wasShown) { wasShown = Shown; SetAll(Shown); }
        if (!Shown) return;

        var all = Interactable.All;
        for (int r = 0; r < rings.Length; r++)
        {
            Interactable owner = r < all.Count ? all[r] : null;
            if (owner != owners[r]) { owners[r] = owner; points[r] = owner == null ? null : Circle(owner, rings[r].Length); }
            for (int d = 0; d < rings[r].Length; d++)
            {
                Entity dot = rings[r][d];
                Vector2 at = Vector2.Zero;
                bool on = owner != null && Screen.FromWorld(points[r][d], out at, out float depth);
                if (on) UI.SetPosition(dot, at);
                if (dot.Active != on) dot.Active = on;
            }
        }
    }

    // Points round it on the ground (each set onto the ground below it)
    private Vector3[] Circle(Interactable owner, int count)
    {
        var result = new Vector3[count];
        for (int i = 0; i < count; i++)
        {
            float a = i * MathF.PI * 2.0f / count;
            Vector3 p = owner.Ground + new Vector3(MathF.Cos(a) * owner.radius, 0.0f, MathF.Sin(a) * owner.radius);
            if (Physics.Raycast(p + new Vector3(0.0f, 5.0f, 0.0f), -Vector3.UnitY, 20.0f, out RaycastHit hit, Layers.All, owner.Entity))
                p = hit.Point;
            result[i] = p + new Vector3(0.0f, 0.05f, 0.0f);
        }
        return result;
    }

    private void SetAll(bool on)
    {
        if (on) return; // Each dot is turned on when it is placed
        foreach (Entity[] ring in rings) foreach (Entity dot in ring) dot.Active = false;
        Array.Clear(owners, 0, owners.Length);
    }
}
