# Fox skinned models and animations

A character is two kinds of file:

- **The rig and its skinned mesh: a `.glb`**, as Blender's glTF exporter writes it (an armature with a mesh
  parented to it, *Skinning* on). The engine reads its skin: the joints (the armature's bones, with their names,
  hierarchy and rest pose), each joint's inverse bind matrix and each vertex's four joints and weights
  (`JOINTS_0`, `WEIGHTS_0`). Meshes of the file that are not skinned but are children of a bone (a sword in a hand)
  follow that bone rigidly; others stay where they are. Animations inside the `.glb` are ignored.
- **Each animation (clip): a `.foxanim` file** (JSON, UTF-8), described below. A clip moves joints by name, so one
  clip plays on every rig whose bones have those names.

## `.foxanim`

```json
{
  "format": "FoxAnimation",
  "version": 1,
  "name": "Walk",
  "duration": 1.0,
  "loop": true,
  "fps": 30,
  "rig": ["Hips", "Spine", "Chest", "Neck", "Head"],
  "tracks": [
    {
      "joint": "Hips",
      "translation": { "values": [0, 0.95, 0,  0, 0.97, 0,  ...] },
      "rotation":    { "values": [0, 0, 0, 1,  0.02, 0, 0, 0.9998, ...] }
    },
    {
      "joint": "Head",
      "rotation": { "times": [0, 0.5, 1], "values": [0, 0, 0, 1,  0, 0.2, 0, 0.98,  0, 0, 0, 1], "interpolation": "linear" }
    }
  ],
  "events": [
    { "time": 0.0, "name": "FootLeft" },
    { "time": 0.5, "name": "FootRight" }
  ]
}
```

| Field | | |
|---|---|---|
| `format` | required | `"FoxAnimation"` |
| `version` | required | `1` |
| `name` | optional | The clip's name (scripts play clips by it). Default: the file name without `.foxanim`. |
| `duration` | optional | Seconds. Default: the last key time of any track. |
| `loop` | optional | Whether it repeats when played without saying (default `true`). |
| `fps` | optional | Keys per second of tracks that have no `times`: key *i* is at *i* / `fps` s. Default 30. |
| `rig` | optional | The names of the joints of the rig it was made for. Informative: the engine reports a rig it does not match. |
| `tracks` | required | One per joint it moves. Joints without a track keep their rest pose. |
| `events` | optional | Named moments, sent to the entity's scripts as `OnAnimationEvent(name)` when the clip plays past them. |

A track: `joint` (the bone's name) and any of `translation`, `rotation` and `scale`. Each of those is a channel:

| Channel field | | |
|---|---|---|
| `values` | required | Flat array: 3 numbers per key for translation (metres) and scale, 4 for rotation (a unit quaternion **x, y, z, w**). |
| `times` | optional | Seconds, ascending, one per key. Without it the keys are evenly spaced at `fps` (baked animation: the compact form). |
| `interpolation` | optional | `"linear"` (default; rotations are spherically interpolated) or `"step"`. |

**The values are the joint's local transform**: relative to its parent joint, exactly as the glTF node of that bone
in the rig's `.glb` (Y up, metres, right handed: what Blender's glTF exporter writes for the pose bone, with its
+Y up conversion). A channel with one key holds that value. A clip whose keys stop before `duration` holds the last
key. Before the first key, the first key holds.

### Why local TRS keys rather than matrices

Matrices cannot be interpolated (a blend of two rotations' matrices is not a rotation: limbs shrink between keys),
take 12 to 16 numbers instead of 3 or 4, and lose what is animated: a translation track on the hips but rotations
only on the arms. Translation, rotation and scale channels per joint are what glTF, Blender's actions and every
engine's runtime keep, and what can be blended between clips (cross fades).

### Making them from Blender

`Tools/glb_to_foxanim.py` turns the animations of a `.glb` (Blender: export with *Animation* on, one glTF animation
per action) into `.foxanim` files, one per animation:

```
python Tools/glb_to_foxanim.py Models/Character.glb Animations/
```

Cubic spline channels are converted keeping their key values (their tangents are dropped).
