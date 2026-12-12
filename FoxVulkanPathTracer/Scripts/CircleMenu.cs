using System;
using System.Collections.Generic;
using System.Numerics;
using Fox;

// The circle of actions around Hyperfox: one item for each thing he can do where he stands (Interactable), placed
// round him on an ellipse. An item flies in when its action comes within reach and burns away when it goes. Click an
// item (or press E for the first) to do it.
// The items are kept ready in the scene: "Circle slot N" (moved here), each with a UI state machine (Hidden, Shown,
// Gone) posing "Circle item N" (the plate, its text "Circle text N" and flames "Circle flames N").
public class CircleMenu : Script
{
    public string player = "Fox";
    public float height = 0.9f;        // Metres above his feet the circle is centred on
    public float radiusX = 330.0f;     // The ellipse, in pixels of the 1080 high reference screen
    public float radiusY = 200.0f;
    public float flameRate = 16.0f;

    private const float GoneTime = 0.7f;

    private class Slot
    {
        public Entity Holder, Item, Text;
        public Entity[] Flames;
        public Interactable Target;
        public float Gone = -1.0f;      // Seconds since it began to go (-1: not going)
        public float Angle;              // Where on the ellipse, radians (eased towards its place)
        public bool Fresh;               // Hidden this frame, to come in the next
        public int Frame = -1;
    }

    private readonly List<Slot> slots = new List<Slot>();
    private Entity fox, ring;
    private float clock, ringAlpha, ringShown;
    private bool warm;

    public override void OnStart()
    {
        fox = Entity.Find(player);
        ring = Entity.Find("Circle ring holder"); // Moved here; the ring in it is posed by the state machine
        for (int i = 0; ; i++)
        {
            Entity holder = Entity.Find("Circle slot " + i);
            if (!holder.IsValid) break;
            var slot = new Slot { Holder = holder, Item = Entity.Find("Circle item " + i), Text = Entity.Find("Circle text " + i) };
            slot.Flames = Entity.Find("Circle flames " + i).Children;
            Array.Sort(slot.Flames, (a, b) => string.CompareOrdinal(a.Name, b.Name));
            foreach (Entity flame in slot.Flames) flame.Active = true; // Drawn once (unseen) so they are loaded
            UI.SetState(holder, "Hidden");
            slots.Add(slot);
        }
        UI.SetState(Entity, "Off");
    }

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        if (!warm && clock > 0.4f)
        {
            warm = true;
            foreach (Slot slot in slots)
            {
                foreach (Entity flame in slot.Flames) flame.Active = false;
                if (slot.Target == null) slot.Holder.Active = false; // Free ones off, so they catch no clicks
            }
        }

        // What can be done here: new ones get a slot, ones out of reach go
        foreach (Slot slot in slots)
            if (slot.Target != null && slot.Gone < 0.0f && (!slot.Target.InReach || slot.Target.Done)) Go(slot);
        foreach (Interactable target in Interactable.All)
        {
            if (!target.InReach || slots.Exists(s => s.Target == target && s.Gone < 0.0f)) continue;
            Slot free = slots.Find(s => s.Target == null);
            if (free == null) break;
            free.Target = target;
            free.Holder.Active = true;
            free.Fresh = true;
            UI.SetText(free.Text, target.Label);
            UI.SetState(free.Holder, "Hidden");
        }

        // Places round the ellipse: the shown ones spread evenly from the top, clockwise
        List<Slot> shown = slots.FindAll(s => s.Target != null && s.Gone < 0.0f);
        for (int i = 0; i < shown.Count; i++)
        {
            float place = -MathF.PI / 2.0f + i * MathF.PI * 2.0f / shown.Count;
            Slot slot = shown[i];
            if (slot.Fresh) slot.Angle = place - 0.6f; // Comes in turning into its place
            float delta = MathF.Atan2(MathF.Sin(place - slot.Angle), MathF.Cos(place - slot.Angle));
            slot.Angle += delta * Math.Min(deltaTime * 7.0f, 1.0f);
        }

        Vector2 centre = Vector2.Zero;
        bool visible = fox.IsValid && Screen.FromWorld(fox.Position + new Vector3(0.0f, height, 0.0f), out centre, out float depth);
        float pixels = Screen.Size.Y / 1080.0f;
        foreach (Slot slot in slots)
        {
            if (slot.Target == null) continue;
            if (visible)
            {
                var at = centre + new Vector2(MathF.Cos(slot.Angle) * radiusX, MathF.Sin(slot.Angle) * radiusY) * pixels;
                UI.SetPosition(slot.Holder, at);
            }
            if (slot.Fresh) { slot.Fresh = false; continue; } // Hidden drawn once where it is, then in
            if (slot.Gone < 0.0f)
            {
                if (UI.GetState(slot.Holder) == "Hidden") UI.SetState(slot.Holder, "Shown");
                continue;
            }
            slot.Gone += deltaTime;
            Burn(slot);
            if (slot.Gone > GoneTime)
            {
                slot.Target = null;
                slot.Gone = -1.0f;
                UI.SetState(slot.Holder, "Hidden");
                slot.Holder.Active = false;
            }
        }
        if (visible && ring.IsValid) UI.SetPosition(ring, centre);

        // The ring round him while there is something to do
        string state = shown.Count > 0 ? "On" : "Off";
        if (UI.GetState(Entity) != state) UI.SetState(Entity, state);

        // Doing: a click on an item, or E for the first
        Slot chosen = null;
        foreach (Slot slot in shown) if (UI.Clicked(slot.Item)) chosen = slot;
        if (chosen == null && shown.Count > 0 && Input.GetKeyDown(Key.E)) chosen = shown[0];
        if (chosen != null)
        {
            chosen.Target.Do();
            Go(chosen);
        }
    }

    private void Go(Slot slot)
    {
        slot.Gone = 0.0f;
        UI.SetState(slot.Holder, "Gone");
    }

    private void Burn(Slot slot)
    {
        int next = slot.Gone < GoneTime && slot.Flames.Length > 0
            ? Math.Min((int)(slot.Gone * flameRate), slot.Flames.Length - 1) : -1;
        if (next == slot.Frame) return;
        if (slot.Frame >= 0) slot.Flames[slot.Frame].Active = false;
        if (next >= 0) slot.Flames[next].Active = true;
        slot.Frame = next;
    }
}
