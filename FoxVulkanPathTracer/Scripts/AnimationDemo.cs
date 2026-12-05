using System;
using System.Numerics;
using Fox;

// On a rigged character with an Animator: keys play its clips, cross faded. 1-4: the clips in order, Space: pause,
// F / G: slower / faster, R: back to the rest pose. A UI text (statusText) shows what plays.
public class AnimationDemo : Script
{
    public string statusText = "Status";
    public float fade = 0.3f;

    private Entity status;

    public override void OnStart()
    {
        status = Entity.Find(statusText);
        Animator animator = Entity.Animator;
        if (!animator.Exists || animator.JointCount == 0) Debug.Warn($"AnimationDemo: {Entity.Name} has no Animator, or its model is not rigged");
        Debug.Log($"AnimationDemo: {Entity.Name} has {animator.JointCount} joints and {animator.ClipCount} clips");
    }

    public override void OnUpdate(float deltaTime)
    {
        Animator animator = Entity.Animator;
        Key[] keys = { Key.D1, Key.D2, Key.D3, Key.D4, Key.D5, Key.D6 };
        for (int i = 0; i < keys.Length && i < animator.ClipCount; i++)
        {
            if (Input.GetKeyDown(keys[i])) animator.Play(animator.ClipName(i), fade);
        }
        if (Input.GetKeyDown(Key.Space))
        {
            if (animator.IsPaused) animator.Resume(); else animator.Pause();
        }
        if (Input.GetKeyDown(Key.F)) animator.Speed = MathF.Max(0.25f, animator.Speed - 0.25f);
        if (Input.GetKeyDown(Key.G)) animator.Speed = MathF.Min(3.0f, animator.Speed + 0.25f);
        if (Input.GetKeyDown(Key.R)) animator.Stop(fade);

        if (status.IsValid)
        {
            string clip = animator.Clip.Length > 0 ? animator.Clip : "rest pose";
            string clips = "";
            for (int i = 0; i < animator.ClipCount; i++) clips += $"{i + 1}: {animator.ClipName(i)}   ";
            UI.SetText(status, $"{clip}  {animator.Time:0.00} / {animator.Duration:0.00} s  x{animator.Speed:0.00}{(animator.IsPaused ? "  (paused)" : "")}\n{clips}");
        }
    }

    public override void OnAnimationEvent(string name, string clip)
    {
        Debug.Log($"AnimationDemo: {Entity.Name}: {name} ({clip})");
    }
}
