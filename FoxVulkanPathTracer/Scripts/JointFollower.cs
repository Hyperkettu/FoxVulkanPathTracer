using System;
using System.Numerics;
using Fox;

// Follows a joint (bone) of a rigged character as it is posed: holds something in its hand.
public class JointFollower : Script
{
    public string target = "Mannequin";
    public string joint = "Hand.R";
    public float offsetX = 0.0f, offsetY = 0.08f, offsetZ = 0.0f; // In the joint's frame (a bone runs along its +Y)

    private Entity character;

    public override void OnStart()
    {
        character = Entity.Find(target);
        if (!character.IsValid) Debug.Warn($"JointFollower: no entity \"{target}\"");
    }

    public override void OnUpdate(float deltaTime)
    {
        if (!character.IsValid) return;
        if (character.Animator.GetJoint(joint, out Vector3 position, out Quaternion rotation))
        {
            Entity.Position = position + Vector3.Transform(new Vector3(offsetX, offsetY, offsetZ), rotation);
            Entity.Rotation = rotation;
        }
    }
}
