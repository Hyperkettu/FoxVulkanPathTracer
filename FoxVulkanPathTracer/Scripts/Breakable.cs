using System;
using System.Numerics;
using Fox;

// On a destructible: tells what broke off it (OnBreak), and once enough of it is gone, says so once.
public class Breakable : Script
{
    public float ruinedFraction = 0.5f;   // Of its pieces broken off: it counts as destroyed

    private bool ruined;

    public override void OnStart()
    {
        ruined = false;
        if (!Entity.Destructible.Exists) Debug.Warn($"Breakable: {Entity.Name} has no Destructible component");
    }

    public override void OnBreak(BreakInfo info)
    {
        Destructible d = Entity.Destructible;
        Debug.Log($"Breakable: {info.Pieces} pieces off {Entity.Name} ({d.BrokenPieces} of {d.Pieces} broken, {d.Clusters} bodies)");
        if (!ruined && d.BrokenPieces >= ruinedFraction * d.Pieces)
        {
            ruined = true;
            Debug.Log($"Breakable: {Entity.Name} is destroyed!");
        }
    }

    public override void OnUpdate(float deltaTime)
    {
        if (ruined && Entity.Destructible.IsIntact) ruined = false; // Repaired
    }
}
