using System;
using Fox;

// The mana bar of the HUD: the mana fills it from the bottom. The fill is cut into thin strips (the UI elements under
// "Mana fill", "Mana strip 000" the lowest) of which as many show as there is mana. M fills it: from empty to full.
// While there is mana left, magic swirls round the bar: pictures shown in turn, behind it and before it, faded in and
// out by the UI state machine on this entity (Empty, Low and Full).
public class ManaBar : Script
{
    public float maxMana = 100.0f;
    public float startMana = 100.0f;
    public float fillSpeed = 50.0f;   // Mana a second
    public float lowMana = 0.3f;      // Below this part of it the magic is faint
    public float magicRate = 15.0f;   // Magic pictures a second

    /// <summary>The mana now, 0 to maxMana: set it and the bar follows</summary>
    public float Mana
    {
        get => mana;
        set => mana = Math.Clamp(value, 0.0f, Math.Max(maxMana, 0.0f));
    }

    private float mana;
    private bool filling;
    private Entity[] strips, back, front;
    private int showing = -1;         // Strips showing (-1: not set yet)
    private string state = "";
    private float clock, seen;
    private bool warm;                // The magic's pictures have all been drawn once, so they are loaded
    private float magicLeft;          // Seconds the magic is still seen, fading out
    private int frame = -1;

    public override void OnStart()
    {
        strips = Parts("Mana fill");
        back = Parts("Mana magic back");
        front = Parts("Mana magic front");
        Mana = startMana;
        UI.SetState(Entity, "Empty"); // Come to from another scene, it has not started by itself
        Draw();
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Input.GetKeyDown(Key.M))
        {
            Mana = 0.0f;
            filling = true;
        }
        else if (filling)
        {
            Mana += fillSpeed * deltaTime;
            if (Mana >= maxMana) filling = false;
        }
        Draw();
        if (warm || WarmUp(deltaTime)) Magic(deltaTime);
    }

    private Entity[] Parts(string name)
    {
        Entity[] parts = Entity.Find(name).Children;
        Array.Sort(parts, (a, b) => string.CompareOrdinal(a.Name, b.Name));
        return parts;
    }

    private void Draw()
    {
        float fraction = maxMana > 0.0f ? mana / maxMana : 0.0f;
        int count = (int)MathF.Round(fraction * strips.Length);
        if (count == 0 && mana > 0.0f) count = Math.Min(1, strips.Length);
        if (count == showing) return;
        for (int i = 0; i < strips.Length; i++)
        {
            bool show = i < count;
            if (showing < 0 || show != (i < showing)) strips[i].Active = show;
        }
        showing = count;
    }

    // Unseen (Empty), all the pictures at once, as soon as the HUD is on the screen (a cutscene hides it)
    private bool WarmUp(float deltaTime)
    {
        if (UI.GetSize(Entity).Y <= 0.0f) return false;
        if (seen == 0.0f) ShowAll(true);
        seen += deltaTime;
        if (seen < 0.2f) return false;
        ShowAll(false);
        return warm = true;
    }

    private void ShowAll(bool show)
    {
        foreach (Entity picture in back) picture.Active = show;
        foreach (Entity picture in front) picture.Active = show;
    }

    private void Magic(float deltaTime)
    {
        clock += deltaTime;
        string wanted = mana <= 0.0f ? "Empty" : mana < maxMana * lowMana ? "Low" : "Full";
        if (wanted != state)
        {
            state = wanted;
            UI.SetState(Entity, state);
        }
        magicLeft = mana > 0.0f ? 0.7f : magicLeft - deltaTime; // As long as the fade takes
        int count = Math.Min(back.Length, front.Length);
        int next = magicLeft > 0.0f && count > 0 ? (int)(clock * magicRate) % count : -1;
        if (next == frame) return;
        if (frame >= 0) back[frame].Active = front[frame].Active = false;
        if (next >= 0) back[next].Active = front[next].Active = true;
        frame = next;
    }
}
