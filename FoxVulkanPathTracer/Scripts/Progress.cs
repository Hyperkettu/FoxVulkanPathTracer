using System;
using System.IO;
using System.Text.Json;
using Fox;

// What the player has achieved, kept between runs of the game (unlike a saved game, which a new game leaves behind):
// %LOCALAPPDATA%\Hyperfox The Word Maniac\progress.json
public static class Progress
{
    public class Data { public bool Finished { get; set; } }

    public static string File => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Hyperfox The Word Maniac", "progress.json");

    private static Data data;

    /// <summary>The game played through: unlocks the end song in the main menu's music</summary>
    public static bool Finished
    {
        get => Read().Finished;
        set { Read().Finished = value; Write(); }
    }

    private static Data Read()
    {
        if (data != null) return data;
        try { data = System.IO.File.Exists(File) ? JsonSerializer.Deserialize<Data>(System.IO.File.ReadAllText(File)) : null; }
        catch (Exception e) { Debug.Warn("Progress: cannot read " + File + ": " + e.Message); }
        return data ??= new Data();
    }

    private static void Write()
    {
        try
        {
            Directory.CreateDirectory(Path.GetDirectoryName(File));
            System.IO.File.WriteAllText(File, JsonSerializer.Serialize(data, new JsonSerializerOptions { WriteIndented = true }));
        }
        catch (Exception e) { Debug.Warn("Progress: cannot write " + File + ": " + e.Message); }
    }
}
