using System;
using System.Numerics;
using Fox;

// On a rigged character with a Nav Agent and an Animator: a left click on the ground sends it there (the Nav Agent
// finds the way round obstacles), playing its walk clip while it goes and its idle clip when it stands. The mouse
// pointer stays free while the game plays, so the world can be clicked; clicks on UI buttons are left to them.
public class ClickToMove : Script
{
    public string idleClip = "Idle";
    public string walkClip = "Walk";
    public float walkSpeed = 1.1f;      // m/s the walk clip's stride covers at speed 1: the clip plays faster or slower to match the agent
    public float fade = 0.25f;          // Seconds of cross fade between standing and walking
    public float maxClickDistance = 500.0f;

    private bool walking;
    private Vector3 lastPosition;

    public override void OnStart()
    {
        Input.PointerFree = true;
        if (!Entity.Agent.Exists) Debug.Warn($"ClickToMove on {Entity.Name}: it needs a Nav Agent component");
        if (!Entity.Animator.Exists) Debug.Warn($"ClickToMove on {Entity.Name}: it needs an Animator component");
        walking = false;
        lastPosition = Entity.Position;
        Entity.Animator.PlayLoop(idleClip, 0.0f);
    }

    public override void OnUpdate(float deltaTime)
    {
        NavAgent agent = Entity.Agent;
        if (!agent.Exists) return;

        if (Input.GetMouseButtonDown(0) && !UI.PointerOverButton)
        {
            if (Screen.Raycast(Input.MousePosition, maxClickDistance, out RaycastHit hit, Layers.All, Entity))
            {
                agent.Target = hit.Point;
            }
        }

        // Walking while it has somewhere to go and is actually moving (not stuck against something)
        Vector3 position = Entity.Position;
        float moved = deltaTime > 0.0f ? Vector2.Distance(new Vector2(position.X, position.Z), new Vector2(lastPosition.X, lastPosition.Z)) / deltaTime : 0.0f;
        lastPosition = position;
        bool shouldWalk = agent.HasTarget && !agent.Arrived && moved > 0.05f;
        // Keep the walk through a frame or two of no movement (a turn on the spot, a replan)
        if (!shouldWalk && walking && agent.HasTarget && !agent.Arrived) shouldWalk = true;

        Animator animator = Entity.Animator;
        if (shouldWalk != walking)
        {
            walking = shouldWalk;
            animator.PlayLoop(walking ? walkClip : idleClip, fade);
        }
        animator.Speed = walking ? Math.Clamp(agent.Speed / MathF.Max(walkSpeed, 0.01f), 0.25f, 3.0f) : 1.0f;
    }
}
