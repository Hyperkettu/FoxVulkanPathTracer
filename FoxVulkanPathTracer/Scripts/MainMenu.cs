using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using Fox;

// The main menu. The moves and fades are UI state machines: on this entity Out (off the screen), In and "Exit <button>";
// on each button Normal, Hover (in see-through flames), Pressed (darker) and, on Load, Off; on the backdrop Out, In and Exit. The buttons are the UI
// elements "Button <name>" under this entity. The flames are pictures shown in turn ("Flame <name>", those under it),
// and so is the see-through fire that rises over the screen on entering and leaving ("Menu fire flames").
public class MainMenu : Script
{
    public string playScene = "Scenes/hyperfox.json";  // Where Play goes
    public float enterDelay = 0.3f;    // Seconds before the buttons fly in
    public float exitTime = 0.95f;     // Seconds the exit effect plays before the scene changes or the game ends
    public float enterFire = 0.8f;     // Seconds the see-through fire burns on entering, before it dies down
    public float flameRate = 16.0f;    // Flame pictures a second

    private class MenuButton
    {
        public string Name;
        public Entity Entity;
        public Entity[] Flames;
        public string State = "Normal";
        public float Burn;             // Seconds its flames go on (they fade out after the mouse leaves)
        public int Frame = -1;         // The flame picture showing (-1: none)
    }

    private readonly List<MenuButton> buttons = new List<MenuButton>();
    private Entity backdrop;
    private Entity fire;               // The see-through fire's state machine: Out and Burn
    private Entity[] fireFrames = Array.Empty<Entity>();
    private int fireFrame = -1;
    private float fireLeft;            // Seconds the fire is still seen, dying down included
    private bool burning;
    private float clock;
    private bool entered;
    private string leaving;            // The button chosen, while the exit effect plays
    private float leavingTime;
    private bool done;
    private bool hasSave;              // There is a saved game to load; without, Load Game is dark and does nothing

    public override void OnStart()
    {
        backdrop = Entity.Find("Menu backdrop");
        fire = Entity.Find("Menu fire");
        Entity flames = Entity.Find("Menu fire flames");
        if (flames.IsValid)
        {
            fireFrames = flames.Children;
            Array.Sort(fireFrames, (a, b) => string.CompareOrdinal(a.Name, b.Name));
            foreach (Entity frame in fireFrames) frame.Active = true; // Loaded, unseen (Out)
        }
        if (fire.IsValid) UI.SetState(fire, "Out");
        foreach (Entity child in Entity.Children)
        {
            if (!child.Name.StartsWith("Button ")) continue;
            var button = new MenuButton { Entity = child, Name = child.Name.Substring("Button ".Length) };
            foreach (Entity part in child.Children)
            {
                if (part.Name == "Flame " + button.Name)
                {
                    button.Flames = part.Children;
                    Array.Sort(button.Flames, (a, b) => string.CompareOrdinal(a.Name, b.Name));
                    // All on for the first frame (unseen: the button's state is Normal), so the pictures are loaded
                    foreach (Entity flame in button.Flames) flame.Active = true;
                }
                if (part.Name == "Shade " + button.Name) part.Active = true;
            }
            UI.SetState(child, "Normal");
            buttons.Add(button);
        }
        hasSave = GameMenu.ReadSave() != null;
        UI.SetState(Entity, "Out");
        if (backdrop.IsValid) UI.SetState(backdrop, "Out");
        Input.PointerFree = true;
    }

    public override void OnUpdate(float deltaTime)
    {
        clock += deltaTime;
        if (!entered)
        {
            if (clock < enterDelay) return;
            entered = true;
            foreach (MenuButton button in buttons)
                foreach (Entity flame in button.Flames) flame.Active = false;
            foreach (Entity frame in fireFrames) frame.Active = false;
            SetFire(true);
            UI.SetState(Entity, "In");
            if (backdrop.IsValid) UI.SetState(backdrop, "In");
        }

        if (burning && leaving == null && clock >= enterDelay + enterFire) SetFire(false);
        AnimateFire(deltaTime);

        foreach (MenuButton button in buttons)
        {
            bool over = leaving == null && UI.Contains(button.Entity, Input.MousePosition);
            string state = button.Name == "Load" && !hasSave ? "Off" : leaving == button.Name ? "Hover" : !over ? "Normal" : Input.GetMouseButton(0) ? "Pressed" : "Hover";
            if (state != button.State)
            {
                button.State = state;
                UI.SetState(button.Entity, state);
            }
            Burn(button, deltaTime);
            if (leaving == null && UI.Clicked(button.Entity)) Choose(button);
        }

        if (leaving == null || done) return;
        leavingTime += deltaTime;
        if (leavingTime >= exitTime)
        {
            done = true;
            if (leaving == "Play")
            {
                if (!Scene.Load(playScene, null, false, 0.4f)) Return();
            }
            else if (leaving == "Load")
            {
                // The game menu of the scene puts the rest back, when it starts
                var save = GameMenu.ReadSave();
                string scene = string.IsNullOrEmpty(save?.Scene) ? playScene : save.Scene;
                GameData.Set(GameMenu.LoadRequest, save != null);
                if (save == null || !Scene.Load(scene, null, false, 0.4f)) Return();
            }
            else
            {
                Quit();
            }
        }
    }

    private void Choose(MenuButton button)
    {
        if (button.Name == "Load" && !hasSave) return;
        if (button.Name != "Play" && button.Name != "Load" && button.Name != "Exit")
        {
            Debug.Log($"MainMenu: {button.Name} has no screen yet");
            return;
        }
        leaving = button.Name;
        leavingTime = 0.0f;
        done = false;
        GameData.Remove(GameMenu.LoadRequest);
        Entity.Find("Menu music").GetScript<MenuPlaylist>()?.Stop();
        Audio.StopMusic(exitTime); // It would play on in the next scene
        Entity.Find("Music label").GetScript<MusicLabel>()?.Hide();
        SetFire(true);
        UI.SetState(Entity, "Exit " + button.Name);
        if (backdrop.IsValid) UI.SetState(backdrop, "Exit");
    }

    // The menu again, when leaving it came to nothing
    private void Return()
    {
        leaving = null;
        Entity.Find("Menu music").GetScript<MenuPlaylist>()?.Resume();
        GameData.Remove(GameMenu.LoadRequest);
        hasSave = GameMenu.ReadSave() != null;
        UI.SetState(Entity, "In");
        if (backdrop.IsValid) UI.SetState(backdrop, "In");
    }

    private void SetFire(bool burn)
    {
        burning = burn;
        fireLeft = 1.0f; // As long as the Out transition takes
        if (fire.IsValid) UI.SetState(fire, burn ? "Burn" : "Out");
    }

    private void AnimateFire(float deltaTime)
    {
        if (!burning) fireLeft -= deltaTime;
        int count = fireFrames.Length;
        int frame = count > 0 && (burning || fireLeft > 0.0f) ? (int)(clock * flameRate) % count : -1;
        if (frame == fireFrame) return;
        if (fireFrame >= 0) fireFrames[fireFrame].Active = false;
        if (frame >= 0) fireFrames[frame].Active = true;
        fireFrame = frame;
    }

    private void Burn(MenuButton button, float deltaTime)
    {
        button.Burn = button.State != "Normal" && button.State != "Off" ? 0.3f : button.Burn - deltaTime;
        int count = button.Flames.Length;
        int frame = button.Burn > 0.0f && count > 0 ? (int)(clock * flameRate) % count : -1;
        if (frame == button.Frame) return;
        if (button.Frame >= 0) button.Flames[button.Frame].Active = false;
        if (frame >= 0) button.Flames[frame].Active = true;
        button.Frame = frame;
    }

    // --- Ending the game: the window's own quit event, as closing it does (the editor asks about unsaved changes) ---

    [DllImport("SDL2", CallingConvention = CallingConvention.Cdecl)]
    private static extern int SDL_PushEvent(byte[] sdlEvent);

    private void Quit()
    {
        QuitGame();
        Return(); // Seen only if the game goes on: the editor's question was answered with Cancel
    }

    internal static void QuitGame()
    {
        try
        {
            byte[] quit = new byte[64];
            BitConverter.GetBytes(0x100u).CopyTo(quit, 0); // SDL_QUIT
            if (SDL_PushEvent(quit) <= 0) Debug.Error("MainMenu: cannot quit");
        }
        catch (Exception e)
        {
            Debug.Error("MainMenu: cannot quit: " + e.Message);
        }
    }
}
