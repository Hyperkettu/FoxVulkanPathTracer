using System;
using System.Collections.Generic;
using System.IO;
using System.Numerics;
using System.Text.Json;
using Fox;

// The menu during the game: the home button in the corner of the screen opens it. Its moves are the UI state machine on
// this entity (Closed and Open); each button has its own: Normal, Hover (in see-through flames) and Pressed (darker).
// The buttons are the UI elements "Button <name>". While the menu is open the HUD is off, with its scripts and their keys.
public class GameMenu : Script
{
    public string mainMenuScene = "Scenes/main_menu.json";
    public string pauses = "HUD Bottom border, Mystery bar, Mana bar, Scroll panel, Hello letters, Spell duel"; // Off while the menu is open
    public float flameRate = 16.0f;    // Flame pictures a second

    private class MenuButton
    {
        public string Name;
        public Entity Entity;
        public Entity[] Flames = Array.Empty<Entity>();
        public string State = "Normal";
        public float Burn;             // Seconds its flames go on (they fade out after the mouse leaves)
        public int Frame = -1;         // The flame picture showing (-1: none)
    }

    private const float CloseTime = 0.35f; // The Closed transition, after which the menu is off

    private readonly List<MenuButton> buttons = new List<MenuButton>();
    private readonly List<Entity> paused = new List<Entity>();
    private Entity panel, home, savedText;
    private float clock;
    private float seen = -1.0f;        // Seconds the screen's UI has been drawn (a cutscene hides it)
    private bool warm;                 // The flames have been drawn once, so their pictures are loaded
    private bool open, leaving;
    private float sinceChange = 10.0f; // Seconds since it opened or closed
    private float savedLeft;
    private SavedGame loading;         // To put back, after loading
    private int updates;

    public override void OnStart()
    {
        FindParts();
        // Come to by Load Game: what was saved is put back once the other scripts have started
        if (GameData.Get(LoadRequest, false)) loading = ReadSave();
        GameData.Remove(LoadRequest);
    }

    public override void OnReload()
    {
        FindParts();
        panel.Active = false;
        home.Active = true;
    }

    private void FindParts()
    {
        panel = Entity.Find("Game menu panel");
        home = Entity.Find("Button Home");
        savedText = Entity.Find("Game saved");
        buttons.Clear();
        Add(home);
        foreach (Entity child in panel.Children) Add(child);
        UI.SetState(Entity, "Closed");
    }

    private void Add(Entity entity)
    {
        if (!entity.IsValid || !entity.Name.StartsWith("Button ")) return;
        var button = new MenuButton { Entity = entity, Name = entity.Name.Substring("Button ".Length) };
        foreach (Entity part in entity.Children)
        {
            if (part.Name == "Flame " + button.Name)
            {
                button.Flames = part.Children;
                Array.Sort(button.Flames, (a, b) => string.CompareOrdinal(a.Name, b.Name));
            }
            if (part.Name == "Shade " + button.Name) part.Active = true;
        }
        UI.SetState(entity, "Normal");
        buttons.Add(button);
    }

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        sinceChange += deltaTime;
        if (++updates >= 2 && loading != null) Restore();
        if (!warm && !WarmUp(deltaTime)) return;

        // Shut: the menu itself off. Open: what it pauses off, once it is in the way
        if (!open && panel.Active && sinceChange > CloseTime) panel.Active = false;
        if (open && home.Active && sinceChange > 0.3f) Pause();

        if (savedLeft > 0.0f && (savedLeft -= deltaTime) <= 0.0f) savedText.Active = false;

        foreach (MenuButton button in buttons)
        {
            bool mine = !leaving && (button.Entity == home) != open; // The home button while shut, the others while open
            bool over = mine && UI.Contains(button.Entity, Input.MousePosition);
            string state = !over ? "Normal" : Input.GetMouseButton(0) ? "Pressed" : "Hover";
            if (state != button.State)
            {
                button.State = state;
                UI.SetState(button.Entity, state);
            }
            Burn(button, deltaTime);
            if (mine && UI.Clicked(button.Entity))
            {
                Choose(button.Name);
                break;
            }
        }
    }

    // Unseen (the menu is shut), everything is drawn once, so that opening it does not wait for the pictures
    private bool WarmUp(float deltaTime)
    {
        if (UI.GetSize(home).Y <= 0.0f) return false;
        bool before = seen < 0.6f;
        seen = Math.Max(seen, 0.0f) + deltaTime;
        if (seen < 0.6f) return false;
        if (before) panel.Active = true;
        warm = seen > 0.8f;
        foreach (MenuButton button in buttons)
            foreach (Entity flame in button.Flames) flame.Active = !warm;
        if (warm) panel.Active = false;
        return warm;
    }

    private void Choose(string name)
    {
        switch (name)
        {
            case "Home":
                Open(true);
                break;
            case "Resume":
                Open(false);
                break;
            case "Save":
                bool saved = Save();
                UI.SetText(savedText, saved ? "Saved!" : "Not saved");
                savedText.Active = true;
                savedLeft = 2.0f;
                break;
            case "Main":
                leaving = Scene.Load(mainMenuScene, null, false, 0.4f);
                if (!leaving) Debug.Log($"GameMenu: no scene '{mainMenuScene}'");
                break;
            case "Exit":
                MainMenu.QuitGame();
                break;
            default:
                Debug.Log($"GameMenu: {name} has no screen yet");
                break;
        }
    }

    private void Open(bool show)
    {
        open = show;
        sinceChange = 0.0f;
        if (show)
        {
            panel.Active = true;
        }
        else
        {
            savedText.Active = false;
            savedLeft = 0.0f;
            home.Active = true;
            foreach (Entity entity in paused) if (entity.IsValid) entity.Active = true;
            paused.Clear();
        }
        UI.SetState(Entity, show ? "Open" : "Closed");
    }

    private void Pause()
    {
        home.Active = false;
        foreach (string name in pauses.Split(',', StringSplitOptions.RemoveEmptyEntries))
        {
            Entity entity = Entity.Find(name.Trim());
            if (!entity.IsValid || !entity.Active) continue;
            entity.Active = false;
            paused.Add(entity);
        }
    }

    private void Burn(MenuButton button, float deltaTime)
    {
        button.Burn = button.State != "Normal" ? 0.3f : button.Burn - deltaTime;
        int count = button.Flames.Length;
        int frame = button.Burn > 0.0f && count > 0 ? (int)(clock * flameRate) % count : -1;
        if (frame == button.Frame) return;
        if (button.Frame >= 0) button.Flames[button.Frame].Active = false;
        if (frame >= 0) button.Flames[frame].Active = true;
        button.Frame = frame;
    }

    // --- Saving: what the player has changed, in the player's own application data folder ---

    public class SavedLetter { public string Name { get; set; } public float X { get; set; } public float Y { get; set; } }

    public class SavedGame
    {
        public int Version { get; set; } = 1;
        public string Scene { get; set; }
        public DateTime Saved { get; set; }
        public float Health { get; set; }
        public float Mana { get; set; } = -1.0f;   // -1: saved before there was any
        public bool LettersShown { get; set; }
        public List<SavedLetter> Letters { get; set; } = new List<SavedLetter>();
    }

    public static string SaveFile => Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData),
        "Hyperfox The Word Maniac", "save.json");

    /// <summary>In GameData: the scene being loaded is to start as it was saved</summary>
    public const string LoadRequest = "LoadGame";

    /// <summary>The saved game (null: none, or it cannot be read)</summary>
    public static SavedGame ReadSave()
    {
        try
        {
            return File.Exists(SaveFile) ? JsonSerializer.Deserialize<SavedGame>(File.ReadAllText(SaveFile)) : null;
        }
        catch (Exception e)
        {
            Debug.Error("GameMenu: cannot read the saved game: " + e.Message);
            return null;
        }
    }

    private void Restore()
    {
        SavedGame game = loading;
        loading = null;
        if (Cutscenes.IsPlaying()) Cutscenes.Skip(); // The intro has been seen
        MysteryBar bar = Entity.Find("Mystery bar").GetScript<MysteryBar>();
        if (bar != null) bar.Health = game.Health;
        ManaBar mana = Entity.Find("Mana bar").GetScript<ManaBar>();
        if (mana != null && game.Mana >= 0.0f) mana.Mana = game.Mana;
        foreach (SavedLetter saved in game.Letters ?? new List<SavedLetter>())
        {
            Entity letter = Entity.Find(saved.Name);
            if (letter.IsValid) UI.SetOffset(letter, new Vector2(saved.X, saved.Y));
        }
        LetterToggle letters = Entity.Find("Hello letters").GetScript<LetterToggle>();
        if (letters != null) letters.Shown = game.LettersShown;
        Debug.Log("GameMenu: loaded the saved game");
    }

    private bool Save()
    {
        try
        {
            var game = new SavedGame { Scene = Scene.Current, Saved = DateTime.UtcNow };
            MysteryBar bar = Entity.Find("Mystery bar").GetScript<MysteryBar>();
            if (bar != null) game.Health = bar.Health;
            ManaBar mana = Entity.Find("Mana bar").GetScript<ManaBar>();
            if (mana != null) game.Mana = mana.Mana;
            Entity letters = Entity.Find("Hello letters");
            if (letters.IsValid)
            {
                foreach (Entity letter in letters.Children)
                {
                    Vector2 offset = UI.GetOffset(letter);
                    game.Letters.Add(new SavedLetter { Name = letter.Name, X = offset.X, Y = offset.Y });
                    game.LettersShown = letter.Active;
                }
            }
            Directory.CreateDirectory(Path.GetDirectoryName(SaveFile));
            // Whole or not at all: an interrupted save leaves the one before it
            string temporary = SaveFile + ".new";
            File.WriteAllText(temporary, JsonSerializer.Serialize(game, new JsonSerializerOptions { WriteIndented = true }));
            File.Move(temporary, SaveFile, true);
            Debug.Log("GameMenu: saved to " + SaveFile);
            return true;
        }
        catch (Exception e)
        {
            Debug.Error("GameMenu: cannot save: " + e.Message);
            return false;
        }
    }
}
