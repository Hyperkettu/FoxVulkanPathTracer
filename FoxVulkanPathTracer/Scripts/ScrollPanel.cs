using System;
using System.Collections.Generic;
using Fox;

// The scroll that unrolls on the screen when one of the book titles is pressed, and rolls up again at the next press.
// The animation (its width and alpha) is the UI state machine on this entity: Closed and Open.
public class ScrollPanel : Script
{
    public string titles = "Title Quest Log, Title Scrolls";   // The UI elements that open it, comma separated

    private readonly List<Entity> buttons = new List<Entity>();
    private bool open;

    public override void OnStart()
    {
        foreach (string name in titles.Split(',', StringSplitOptions.RemoveEmptyEntries))
        {
            Entity button = Entity.Find(name.Trim());
            if (button.IsValid) buttons.Add(button);
            else Debug.Log($"ScrollPanel: no '{name.Trim()}' in the scene");
        }
        // The scroll is off in the editor; in the game its state machine keeps it hidden until it opens
        foreach (Entity part in Entity.Children) part.Active = true;
        UI.SetState(Entity, "Closed"); // Come to from another scene, it has not started by itself
    }

    public override void OnUpdate(float deltaTime)
    {
        if (!Input.GetMouseButtonDown(0)) return;
        foreach (Entity button in buttons)
        {
            if (!UI.Contains(button, Input.MousePosition)) continue;
            open = !open;
            UI.SetState(Entity, open ? "Open" : "Closed");
            break;
        }
    }
}
