using System;
using System.Numerics;
using Fox;

// On a rigged character with a Nav Agent and an Animator whose state machine blends by speed: a click on the ground
// sends it walking there, a double click sends it running. The agent's speed eases up and down (acceleration), and the
// Animator's state machine, reading the speed it actually moves at, goes from Idle into its Move state and blends
// Walk into Run there. The script only says where to go and how fast; the animation follows by itself.
public class ClickToRun : Script
{
    public float walkSpeed = 1.1f;          // m/s: the walk clip's stride
    public float runSpeed = 4.6f;           // m/s: the run clip's stride
    public float acceleration = 6.0f;       // m/s per second, speeding up and slowing down
    public float doubleClickTime = 0.35f;   // Seconds between the clicks of a double click
    public float doubleClickPixels = 12.0f; // How far apart on the screen they may be
    public float maxClickDistance = 500.0f;
    public string marker = "";              // An entity shown where it goes (optional)
    public string statusText = "";          // A UI text showing the state machine's state and speed (optional)

    private float desiredSpeed;
    private float currentSpeed;
    private float sinceClick = 100.0f;
    private Vector2 lastClick;
    private Entity markerEntity;
    private Entity status;

    public override void OnStart()
    {
        Input.PointerFree = true;
        if (!Entity.Agent.Exists) Debug.Warn($"ClickToRun on {Entity.Name}: it needs a Nav Agent component");
        if (!Entity.Animator.HasStateMachine) Debug.Warn($"ClickToRun on {Entity.Name}: its Animator has no state machine");
        desiredSpeed = walkSpeed;
        currentSpeed = 0.0f;
        if (!string.IsNullOrEmpty(marker)) markerEntity = Entity.Find(marker);
        if (!string.IsNullOrEmpty(statusText)) status = Entity.Find(statusText);
    }

    public override void OnUpdate(float deltaTime)
    {
        NavAgent agent = Entity.Agent;
        if (!agent.Exists) return;
        sinceClick += deltaTime;

        if (Input.GetMouseButtonDown(0) && !UI.PointerOverButton
            && Screen.Raycast(Input.MousePosition, maxClickDistance, out RaycastHit hit, Layers.All, Entity))
        {
            bool second = sinceClick < doubleClickTime && Vector2.Distance(Input.MousePosition, lastClick) < doubleClickPixels;
            desiredSpeed = second ? runSpeed : walkSpeed;
            agent.Target = hit.Point;
            lastClick = Input.MousePosition;
            sinceClick = second ? 100.0f : 0.0f; // A third click starts a new pair
            if (markerEntity.IsValid) markerEntity.Position = hit.Point;
        }

        // Easing to the speed wanted while it has somewhere to go, to a stop when it is there
        bool going = agent.HasTarget && !agent.Arrived;
        float wanted = going ? desiredSpeed : 0.0f;
        currentSpeed = currentSpeed < wanted
            ? MathF.Min(currentSpeed + acceleration * deltaTime, wanted)
            : MathF.Max(currentSpeed - acceleration * 1.5f * deltaTime, wanted);
        agent.Speed = MathF.Max(currentSpeed, 0.3f); // Never quite 0: it still reaches the target

        if (status.IsValid)
        {
            Animator animator = Entity.Animator;
            UI.SetText(status, $"{animator.State}   {animator.GetFloat("Speed"):0.0} m/s   {(desiredSpeed > walkSpeed ? "running" : "walking")} to the marker");
        }
    }
}
