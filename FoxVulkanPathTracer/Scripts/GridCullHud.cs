using System;
using Fox;

// Shows what the culling grid (Environment window > Culling grid) does while the game plays, on a UI text: the cells in
// use, the instances left in the acceleration structure, and how long the structure takes to build. Keys change it:
// 1-6 the cell size (the sizes below), 0 off and on, 9 and 8 more and fewer cells of margin. H hides the text.
// Switching is undone when the game stops.
public class GridCullHud : Script
{
    public string text = "Grid stats";              // The UI text's entity
    public string sizes = "2 4 8 16 32 64";         // Cell sizes of the keys 1-6, metres
    public float refresh = 0.25f;                   // Seconds between updates of the text

    private Entity label;
    private float[] cells;
    private float wait;
    private float frame = 0.016f;
    private bool shown = true;

    public override void OnStart()
    {
        label = Entity.Find(text);
        string[] parts = sizes.Split(' ', StringSplitOptions.RemoveEmptyEntries);
        cells = Array.ConvertAll(parts, p => float.Parse(p, System.Globalization.CultureInfo.InvariantCulture));
    }

    public override void OnUpdate(float deltaTime)
    {
        for (int i = 0; i < cells.Length && i < 6; i++)
        {
            if (!Input.GetKeyDown((Key)((int)Key.D1 + i))) continue;
            CullingGrid.Enabled = true;
            CullingGrid.CellSize = cells[i];
        }
        if (Input.GetKeyDown(Key.D0)) CullingGrid.Enabled = !CullingGrid.Enabled;
        if (Input.GetKeyDown(Key.D9)) CullingGrid.Margin = CullingGrid.Margin + 1;
        if (Input.GetKeyDown(Key.D8)) CullingGrid.Margin = Math.Max(CullingGrid.Margin - 1, 0);
        if (Input.GetKeyDown(Key.H)) shown = !shown;

        frame += (deltaTime - frame) * 0.05f;
        wait -= deltaTime;
        if (wait > 0.0f || !label.IsValid) return;
        wait = refresh;
        if (!shown)
        {
            UI.SetText(label, "");
            return;
        }
        // The structure: the trees' shapes in the wind (clusters), one structure per tree, then the one over them all
        float shapes = Profiler.GpuMilliseconds("clusters"), trees = Profiler.GpuMilliseconds("instances"), top = Profiler.GpuMilliseconds("tlas");
        string grid = CullingGrid.Enabled
            ? $"Grid culling: {CullingGrid.CellSize:0.#} m cells, margin {CullingGrid.Margin}\n"
                + $"{CullingGrid.CellsInUse} of {CullingGrid.Cells} cells, {CullingGrid.InstancesKept} instances in, {CullingGrid.InstancesCulled} out ({CullingGrid.Milliseconds:0.00} ms CPU)\n"
            : $"Grid culling: off\n{CullingGrid.InstancesKept} instances in\n";
        UI.SetText(label, grid
            + $"Structure builds: {shapes + trees + top:0.0} ms (tree shapes {shapes:0.0}, trees {trees:0.0}, top level {top:0.0})\n"
            + $"GPU frame: {Profiler.GpuMilliseconds():0.0} ms, {1.0f / MathF.Max(frame, 0.001f):0} fps\n"
            + "Keys 1-6: cell size  0: off/on  8 9: margin  H: hide");
    }
}
