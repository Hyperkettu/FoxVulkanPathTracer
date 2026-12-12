using System;
using System.Collections.Generic;
using Fox;

// The main menu's music: the songs played one after another, the next picked at random once one has ended. The first
// is always the first in the list. Songs are separated by "|"; finishedSongs join once the game is finished (Progress).
// On the entity with the Sound component that plays them (it is not to loop or play on start by itself).
public class MenuPlaylist : Script
{
    public string songs = "Sounds/Music/Hyperfox, Theme (No Lyrics).mp3";
    public string finishedSongs = "Sounds/Music/Hyperfox, Heaven sent (End Song With Lyrics).mp3";

    /// <summary>The song playing (or the last one)</summary>
    public string Current { get; private set; }

    private readonly Random random = new Random();
    private bool stopped, started;
    private float silence;

    public override void OnStart()
    {
        Entity.Sound.Loop = false;
        List<string> list = Songs();
        PlaySong(list.Count > 0 ? list[0] : null);
    }

    public override void OnUpdate(float deltaTime)
    {
        if (stopped || Current == null) return;
        if (Entity.Sound.IsPlaying) { started = true; silence = 0.0f; return; }
        // Ended (a moment of silence, so a song just asked to play is not taken for one that ended)
        if ((silence += deltaTime) > 0.3f && started) Next();
    }

    /// <summary>The songs to pick from now</summary>
    public List<string> Songs()
    {
        var list = new List<string>();
        Add(list, songs);
        if (Progress.Finished) Add(list, finishedSongs);
        return list;
    }

    /// <summary>A song at random, other than the one before if there are more</summary>
    public void Next()
    {
        List<string> list = Songs();
        if (list.Count > 1) list.Remove(Current);
        PlaySong(list.Count > 0 ? list[random.Next(list.Count)] : null);
    }

    /// <summary>The music off (leaving the menu)</summary>
    public void Stop()
    {
        stopped = true;
        Entity.Sound.Stop();
    }

    /// <summary>The song again, after Stop</summary>
    public void Resume() => PlaySong(Current);

    private void PlaySong(string file)
    {
        if (file == null) return;
        stopped = false;
        started = false;
        silence = 0.0f;
        Current = file;
        Entity.Sound.Stop();
        Entity.Sound.File = file;
        Entity.Sound.Play();
    }

    private static void Add(List<string> list, string files)
    {
        foreach (string file in (files ?? "").Split('|', StringSplitOptions.RemoveEmptyEntries))
            if (file.Trim().Length > 0) list.Add(file.Trim());
    }
}
