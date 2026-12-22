using System;
using Fox;

// Writes the frame's times on a UI text while the game plays: the GPU's and the CPU's milliseconds, whole and by section,
// and what the culling grid (Environment window > Culling grid) keeps. Keys: G the grid off and on, 8 and 9 fewer and
// more cells of margin, H hides the text. What the keys change is undone when the game stops.
public class PerformanceHud : Script
{
    public string text = "Measurements";            // The UI text's entity
    public string panel = "";                       // A sprite behind it, hidden with it ("": none)
    public float refresh = 0.25f;                   // Seconds between updates of the text

    private Entity label, backing;
    private float wait;
    private bool shown = true;

    public override void OnStart()
    {
        label = Entity.Find(text);
        if (panel != "") backing = Entity.Find(panel);
        if (backing.IsValid) backing.Active = true; // (Out of the way in the editor)
        if (!label.IsValid) Debug.Warn($"PerformanceHud: no entity called \"{text}\"");
    }

    public override void OnUpdate(float deltaTime)
    {
        if (Input.GetKeyDown(Key.G)) CullingGrid.Enabled = !CullingGrid.Enabled;
        if (Input.GetKeyDown(Key.D9)) CullingGrid.Margin = CullingGrid.Margin + 1;
        if (Input.GetKeyDown(Key.D8)) CullingGrid.Margin = Math.Max(CullingGrid.Margin - 1, 0);
        if (Input.GetKeyDown(Key.H))
        {
            shown = !shown;
            wait = 0.0f;
            if (backing.IsValid) backing.Active = shown;
        }

        wait -= deltaTime;
        if (wait > 0.0f || !label.IsValid) return;
        wait = refresh;
        if (!shown)
        {
            UI.SetText(label, "");
            return;
        }

        float gpu = Profiler.GpuMilliseconds(), frame = Profiler.CpuMilliseconds("frame");
        float trace = Profiler.GpuMilliseconds("trace"), denoise = Profiler.GpuMilliseconds("denoise");
        // The acceleration structures: the trees' shapes for this view (clusters), one structure per tree, the one over all
        float builds = Profiler.GpuMilliseconds("clusters") + Profiler.GpuMilliseconds("instances") + Profiler.GpuMilliseconds("tlas");
        string grid = CullingGrid.Enabled
            ? $"Grid   on   {CullingGrid.CellsInUse} of {CullingGrid.Cells} cells   {CullingGrid.InstancesKept} instances in, {CullingGrid.InstancesCulled} out"
            : $"Grid   off  {CullingGrid.InstancesKept} instances in";
        UI.SetText(label,
            $"GPU    {gpu,5:0.0} ms   trace {trace:0.0}   denoise {denoise:0.0}   structures {builds:0.0}   other {MathF.Max(gpu - trace - denoise - builds, 0.0f):0.0}\n"
            + $"CPU    {Profiler.CpuMilliseconds(),5:0.0} ms   scene {Profiler.CpuMilliseconds("scene update"):0.0}   record {Profiler.CpuMilliseconds("record"):0.0}   grid culling {CullingGrid.Milliseconds:0.00}\n"
            + $"Frame  {frame,5:0.0} ms   {1000.0f / MathF.Max(frame, 0.001f):0} fps\n"
            + grid + "\n"
            + "G: grid off/on   8 9: margin   H: hide");
    }
}
