using Fox;

// Shows and hides the letters (the UI elements under this entity) with the L key. They are hidden when the game starts.
// The mouse pointer is free while they show, so the player can drag them; they stay where they were dragged to.
public class LetterToggle : Script
{
    private bool shown;
    private bool pointerWasFree;

    public override void OnStart() => Show(false);

    public override void OnUpdate(float deltaTime)
    {
        if (!Input.GetKeyDown(Key.L)) return;
        Shown = !shown;
    }

    /// <summary>Whether the letters show</summary>
    public bool Shown
    {
        get => shown;
        set
        {
            if (value != shown) Set(value);
        }
    }

    private void Set(bool show)
    {
        shown = show;
        if (shown)
        {
            pointerWasFree = Input.PointerFree;
            Input.PointerFree = true;
        }
        else
        {
            Input.PointerFree = pointerWasFree;
        }
        Show(shown);
    }

    private void Show(bool show)
    {
        foreach (Entity letter in Entity.Children) letter.Active = show;
    }
}
