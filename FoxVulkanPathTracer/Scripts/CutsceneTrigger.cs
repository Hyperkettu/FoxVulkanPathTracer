using System;
using System.Numerics;
using Fox;

// Plays a cutscene (Window > Cutscenes) when the entity named trigger comes within radius of this one (once, unless
// repeat), or when the key is pressed. Logs what the cutscene tells the scripts: its start, its script events and
// its end (played through or skipped).
public class CutsceneTrigger : Script
{
    public string cutscene = "Meet Jelly";
    public string trigger = "HyperFox";   // Who sets it off by coming near ("" : only the key)
    public float radius = 1.2f;
    public string key = "C";           // A key name (Fox.Key): it plays when pressed ("" : none)
    public bool repeat = false;

    private Entity who;
    private bool played;
    private Key? pressKey;

    public override void OnStart()
    {
        who = string.IsNullOrEmpty(trigger) ? default : Entity.Find(trigger);
        played = false;
        pressKey = Enum.TryParse(key, true, out Key parsed) ? parsed : null;
        if (!Cutscenes.Exists(cutscene)) Debug.Warn($"CutsceneTrigger on {Entity.Name}: no cutscene named \"{cutscene}\"");
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Cutscenes.IsPlaying()) return;
        bool near = who.IsValid && (!played || repeat) && Vector3.Distance(who.Position, Entity.Position) < radius;
        if (near || (pressKey.HasValue && Input.GetKeyDown(pressKey.Value)))
        {
            played = Cutscenes.Play(cutscene) || played;
        }
    }

    public override void OnCutsceneStart(string name) => Debug.Log($"Cutscene started: {name}");
    public override void OnCutsceneEvent(string name, string from) => Debug.Log($"Cutscene event: {name} ({from})");
    public override void OnCutsceneEnd(string name, bool skipped) => Debug.Log($"Cutscene {(skipped ? "skipped" : "ended")}: {name}");
}
