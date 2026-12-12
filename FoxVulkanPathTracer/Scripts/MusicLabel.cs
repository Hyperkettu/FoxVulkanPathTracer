using System;
using System.IO;
using System.Text.RegularExpressions;
using Fox;

// The label that tells which music plays: each time the music starts it flies in in flames, stays a while and fades away.
// Its moves are the UI state machine on this entity: Off, then Shown, which goes on by itself to Calm and to Hidden.
// The name comes from the music's file: "Sounds/Music/Hyperfox, Theme (No Lyrics).mp3" is "Hyperfox Theme". The UI
// element "Title <name>" is its picture; a name without one is written as text.
public class MusicLabel : Script
{
    public string music = "Menu music";  // The entity whose Sound component is watched
    public string clip = "Sounds/Music/Hyperfox, Theme (No Lyrics).mp3"; // The file it plays, if it has no MenuPlaylist
    public float delay = 1.2f;           // Seconds from the music's start to the label (the menu comes in first)
    public float flameRate = 16.0f;      // Flame pictures a second

    private const float BurnTime = 4.5f; // Seconds from its start to when the flames have gone

    private Entity source, titles, text;
    private Entity[] flames;
    private bool wasPlaying, warm;
    private float clock, waiting = -1.0f, burning;
    private int frame = -1;
    private string shown;

    public override void OnStart()
    {
        source = Entity.Find(music);
        titles = Entity.Find("Music title");
        text = Entity.Find("Music title text");
        flames = Entity.Find("Music flames").Children;
        Array.Sort(flames, (a, b) => string.CompareOrdinal(a.Name, b.Name));
        // All on at first (unseen: Off), so the pictures are loaded
        foreach (Entity flame in flames) flame.Active = true;
        UI.SetState(Entity, "Off");
    }

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        if (!warm && clock > 0.3f)
        {
            warm = true;
            foreach (Entity flame in flames) flame.Active = false;
        }

        bool playing = source.IsValid && source.Sound.IsPlaying;
        string now = source.IsValid ? source.GetScript<MenuPlaylist>()?.Current ?? clip : clip;
        if (playing && (!wasPlaying || now != shown)) Show(now); // Started, or another song in its place at once
        wasPlaying = playing;

        if (waiting >= 0.0f && (waiting -= deltaTime) < 0.0f)
        {
            UI.SetState(Entity, "Shown");
            burning = BurnTime;
        }
        Burn(deltaTime);
    }

    /// <summary>Shows the label with the name of a music file</summary>
    public void Show(string file)
    {
        shown = file;
        string name = NameOf(file);
        bool picture = false;
        foreach (Entity title in titles.Children)
        {
            bool mine = title.Name == "Title " + name;
            title.Active = mine;
            picture |= mine;
        }
        if (!picture)
        {
            UI.SetText(text, name);
            text.Active = true;
        }
        UI.SetState(Entity, "Off");
        waiting = Math.Max(delay, 0.1f); // Off is to be drawn before it comes in
    }

    /// <summary>Fades it away now</summary>
    public void Hide()
    {
        waiting = -1.0f;
        UI.SetState(Entity, "Hidden");
    }

    private static string NameOf(string file)
    {
        string name = Regex.Replace(Path.GetFileNameWithoutExtension(file), @"\(.*?\)", "");
        return Regex.Replace(name.Replace(",", ""), @"\s+", " ").Trim();
    }

    private void Burn(float deltaTime)
    {
        if (!warm) return;
        burning -= deltaTime;
        int next = burning > 0.0f && flames.Length > 0 ? (int)(clock * flameRate) % flames.Length : -1;
        if (next == frame) return;
        if (frame >= 0) flames[frame].Active = false;
        if (next >= 0) flames[next].Active = true;
        frame = next;
    }
}
