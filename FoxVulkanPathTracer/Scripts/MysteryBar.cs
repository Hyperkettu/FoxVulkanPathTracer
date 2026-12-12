using System;
using Fox;

// The mystery bar of the HUD: shows the player's health as energy filling the bar from the left. The energy is cut into
// thin strips (the UI elements under this entity, "Energy 000" the leftmost) of which as many show as there is health.
// H heals: the health starts from 0 and rises to the maximum at healSpeed.
public class MysteryBar : Script
{
    public float maxHealth = 100.0f;
    public float startHealth = 100.0f;
    public float healSpeed = 50.0f;  // Health a second

    /// <summary>The health now, 0 to maxHealth: set it and the bar follows</summary>
    public float Health
    {
        get => health;
        set => health = Math.Clamp(value, 0.0f, Math.Max(maxHealth, 0.0f));
    }

    private float health;
    private bool healing;
    private Entity[] strips;
    private int showing = -1; // Strips showing (-1: not set yet)

    public override void OnStart()
    {
        strips = Entity.Children;
        Array.Sort(strips, (a, b) => string.CompareOrdinal(a.Name, b.Name)); // Left to right
        Health = startHealth;
        Draw();
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Input.GetKeyDown(Key.H))
        {
            Health = 0.0f;
            healing = true;
        }
        else if (healing)
        {
            Health += healSpeed * deltaTime;
            if (Health >= maxHealth) healing = false;
        }
        Draw();
    }

    private void Draw()
    {
        float fraction = maxHealth > 0.0f ? health / maxHealth : 0.0f;
        int count = (int)MathF.Round(fraction * strips.Length);
        if (count == 0 && health > 0.0f) count = Math.Min(1, strips.Length); // Alive: something shows
        if (count == showing) return;
        for (int i = 0; i < strips.Length; i++)
        {
            bool show = i < count;
            if (showing < 0 || show != (i < showing)) strips[i].Active = show;
        }
        showing = count;
    }
}
