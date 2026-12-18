using System;
using System.Text;
using Fox;

// Shows what the NPCs' behaviour trees are doing in a UI text (statusText), and counts the guard's catches: its tree
// sends the "caught" event (an Event node), heard here in OnBehaviorEvent. Put it on the guard.
public class BehaviorStatus : Script
{
    public string npcs = "Guard,Villager,Dancer";
    public string statusText = "Status";

    private Entity status;
    private int caught;

    public override void OnStart()
    {
        status = Entity.Find(statusText);
    }

    public override void OnBehaviorEvent(string name, string detail)
    {
        if (name == "caught")
        {
            caught++;
            Debug.Log($"BehaviorStatus: {Entity.Name} caught the player ({caught})");
        }
    }

    public override void OnUpdate(float deltaTime)
    {
        if (!status.IsValid) return;
        var text = new StringBuilder();
        foreach (string name in npcs.Split(',', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries))
        {
            Entity npc = Entity.Find(name);
            if (!npc.IsValid || !npc.Behavior.Exists) continue;
            string doing = npc.Behavior.Active;
            text.Append($"{name}: {(doing.Length > 0 ? doing : "-")}   ");
        }
        text.Append($"\nalert {Entity.Behavior.Get("alert"):0}   caught {caught}");
        UI.SetText(status, text.ToString());
    }
}
