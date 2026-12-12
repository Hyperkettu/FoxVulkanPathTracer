using System.Numerics;
using Fox;

// The titles of the books along the bottom of the HUD (the UI elements under this entity). They fade in while the mouse
// is over the lower part of the HUD and out again when it leaves; the one under the mouse glows. The fades are UI state
// machines: Hidden and Shown on this entity, Normal and Hover on each title.
public class BookTitles : Script
{
    public float showArea = 0.68f;    // How much of this picture's height, from the bottom, shows the titles
    public bool freePointer = true;   // Keeps the mouse pointer free while playing, to point with

    private Entity[] titles;
    private Entity hovered;
    private bool shown;

    public override void OnStart()
    {
        titles = Entity.Children;
        // The glows are off in the editor; in the game their state machines keep them hidden until hovered
        foreach (Entity title in titles)
            foreach (Entity part in title.Children) part.Active = true;
        // Come to from another scene, the state machines have not started by themselves
        UI.SetState(Entity, "Hidden");
        foreach (Entity title in titles) UI.SetState(title, "Normal");
        if (freePointer) Input.PointerFree = true;
    }

    public override void OnUpdate(float deltaTime)
    {
        Vector2 mouse = Input.MousePosition;
        // The pivot is the middle of the bottom edge
        Vector2 bottom = UI.GetPosition(Entity), size = UI.GetSize(Entity);
        bool show = size.Y > 0.0f && mouse.Y >= bottom.Y - size.Y * showArea;
        if (show != shown)
        {
            shown = show;
            UI.SetState(Entity, show ? "Shown" : "Hidden");
        }

        Entity over = Entity.None;
        if (shown)
        {
            foreach (Entity title in titles)
                if (UI.Contains(title, mouse)) over = title;
        }
        if (over.Id == hovered.Id) return;
        if (hovered.IsValid) UI.SetState(hovered, "Normal");
        if (over.IsValid) UI.SetState(over, "Hover");
        hovered = over;
    }
}
