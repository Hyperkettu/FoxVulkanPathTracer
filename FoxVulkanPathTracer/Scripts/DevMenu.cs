using System;
using Fox;

// A menu for development, opened and shut with Ctrl+Shift+D: marks the game finished (or not), and in the main menu
// skips to the next song. In the game it shows the interaction areas (InteractionAreas).
public class DevMenu : Script
{
    private Entity panel, status, finish, finishText, next, areas, areasText;

    public override void OnStart()
    {
        panel = Entity.Find("Dev menu panel");
        status = Entity.Find("Dev status");
        finish = Entity.Find("Dev finish");
        finishText = Entity.Find("Dev finish text");
        next = Entity.Find("Dev next song");
        areas = Entity.Find("Dev areas");
        areasText = Entity.Find("Dev areas text");
        panel.Active = false;
    }

    public override void OnUpdate(float deltaTime)
    {
        bool control = Input.GetKey(Key.LeftControl) || Input.GetKey(Key.RightControl);
        bool shift = Input.GetKey(Key.LeftShift) || Input.GetKey(Key.RightShift);
        if (control && shift && Input.GetKeyDown(Key.D))
        {
            panel.Active = !panel.Active;
            if (panel.Active) Refresh();
        }
        if (!panel.Active) return;

        if (UI.Clicked(finish))
        {
            Progress.Finished = !Progress.Finished;
            Debug.Log("DevMenu: game finished " + Progress.Finished);
            Refresh();
        }
        if (next.Active && UI.Clicked(next)) Playlist()?.Next();
        if (areas.Active && UI.Clicked(areas))
        {
            InteractionAreas.Shown = !InteractionAreas.Shown;
            Refresh();
        }
    }

    private MenuPlaylist Playlist()
    {
        Entity music = Entity.Find("Menu music");
        return music.IsValid ? music.GetScript<MenuPlaylist>() : null;
    }

    private void Refresh()
    {
        bool finished = Progress.Finished;
        UI.SetText(status, "Game finished: " + (finished ? "YES" : "no"));
        UI.SetText(finishText, finished ? "Mark game unfinished" : "Mark game finished");
        next.Active = Playlist() != null;
        areas.Active = Entity.Find("Interaction areas").IsValid;
        UI.SetText(areasText, InteractionAreas.Shown ? "Hide interaction areas" : "Show interaction areas");
    }
}
