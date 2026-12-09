"""Retargets a Fox animation clip (.foxanim) made for one rig onto another rig with other bone names and another rest
pose: a Mixamo clip onto a Fox rig (the Mannequin, HyperFox), for instance.

    python Tools/retarget_foxanim.py Clip.foxanim SourceRig.glb TargetModel.glb Out.foxanim
        [--map mixamo] [--name Run] [--in-place] [--hips-scale auto|1.0]

Clip.foxanim:   the clip as glb_to_foxanim.py wrote it, keyed on the source rig's bones
SourceRig.glb:  a .glb with the source rig's bones in their rest pose (the one the clip came from will do: its nodes
                hold the rest pose even when it has no mesh)
TargetModel.glb: the rigged model the clip is for (its skin's joints, as the engine reads them)

How: each mapped bone's motion is taken in world space, as a turn away from its source rest pose, and given to the
target bone on top of the target's rest pose. Before that, each target bone is turned so it points the way its source
bone points at rest (a T-pose arm onto an A-pose arm, say), so poses match even when the rest poses differ. Bones of
the target that are not mapped (ears, a tail) keep their rest pose; bones of the source that are not mapped (fingers,
toes, extra spine bones) are dropped, their turn carried by the mapped bones below them. Only the hips move: their
travel is scaled by the ratio of the rigs' hip heights, so a smaller character takes smaller steps. Both rigs must
face the same way (glTF: +Z forward, +Y up, as Mixamo through Blender and the Fox rigs do).

--map: built-in bone maps: mixamo (mixamorig:* onto Fox names), or a JSON file {"SourceBone": "TargetBone", ...}
--in-place: take the steady forward travel out of the hips (for clips downloaded without "In Place")
Only the Python standard library is needed.
"""

import argparse
import json
import math
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glb_to_foxanim import read_glb  # noqa: E402

MIXAMO = {
    'Hips': 'Hips', 'Spine': 'Spine', 'Spine2': 'Chest', 'Neck': 'Neck', 'Head': 'Head',
    'LeftShoulder': 'Shoulder.L', 'LeftArm': 'UpperArm.L', 'LeftForeArm': 'LowerArm.L', 'LeftHand': 'Hand.L',
    'RightShoulder': 'Shoulder.R', 'RightArm': 'UpperArm.R', 'RightForeArm': 'LowerArm.R', 'RightHand': 'Hand.R',
    'LeftUpLeg': 'UpperLeg.L', 'LeftLeg': 'LowerLeg.L', 'LeftFoot': 'Foot.L',
    'RightUpLeg': 'UpperLeg.R', 'RightLeg': 'LowerLeg.R', 'RightFoot': 'Foot.R',
}


# --- Quaternions (x, y, z, w) and vectors ---

def qmul(a, b):
    ax, ay, az, aw = a
    bx, by, bz, bw = b
    return (aw * bx + ax * bw + ay * bz - az * by,
            aw * by - ax * bz + ay * bw + az * bx,
            aw * bz + ax * by - ay * bx + az * bw,
            aw * bw - ax * bx - ay * by - az * bz)


def qinv(q):
    return (-q[0], -q[1], -q[2], q[3])


def qnorm(q):
    n = math.sqrt(sum(c * c for c in q)) or 1.0
    return tuple(c / n for c in q)


def qrot(q, v):
    p = qmul(qmul(q, (v[0], v[1], v[2], 0.0)), qinv(q))
    return (p[0], p[1], p[2])


def sub(a, b):
    return tuple(x - y for x, y in zip(a, b))


def add(a, b):
    return tuple(x + y for x, y in zip(a, b))


def scale(a, s):
    return tuple(x * s for x in a)


def unit(v):
    n = math.sqrt(sum(c * c for c in v))
    return tuple(c / n for c in v) if n > 1e-9 else None


def arc(a, b):
    """The shortest turn taking direction a onto direction b"""
    a, b = unit(a), unit(b)
    if a is None or b is None:
        return (0.0, 0.0, 0.0, 1.0)
    d = sum(x * y for x, y in zip(a, b))
    if d < -0.999999:  # Opposite: half a turn round any axis across them
        axis = unit((0.0, -a[2], a[1])) or unit((-a[2], 0.0, a[0]))
        return (axis[0], axis[1], axis[2], 0.0)
    c = (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
    return qnorm((c[0], c[1], c[2], 1.0 + d))


# --- Rigs ---

class Rig:
    """A glTF file's nodes: parents, rest transforms and world transforms (uniform scale assumed per node)"""

    def __init__(self, path):
        gltf, _ = read_glb(path)
        self.nodes = gltf['nodes']
        self.parent = {}
        for i, node in enumerate(self.nodes):
            for c in node.get('children', []):
                self.parent[c] = i
        self.index = {n.get('name'): i for i, n in enumerate(self.nodes)}
        skins = gltf.get('skins', [])
        self.joints = [self.nodes[j]['name'] for j in skins[0]['joints']] if skins else None

    def rest(self, i):
        node = self.nodes[i]
        t = tuple(node.get('translation', (0.0, 0.0, 0.0)))
        r = qnorm(tuple(node.get('rotation', (0.0, 0.0, 0.0, 1.0))))
        s = node.get('scale', (1.0, 1.0, 1.0))[0]
        return t, r, s

    def chain(self, i):
        out = []
        while i is not None:
            out.append(i)
            i = self.parent.get(i)
        return out[::-1]

    def world(self, i, local=None):
        """World (position, rotation, scale) of node i, with local overriding nodes' rest (name -> (t, r))"""
        p, q, s = (0.0, 0.0, 0.0), (0.0, 0.0, 0.0, 1.0), 1.0
        for n in self.chain(i):
            t, r, sc = self.rest(n)
            name = self.nodes[n].get('name')
            if local and name in local:
                t, r = local[name]
            p = add(p, qrot(q, scale(t, s)))
            q = qnorm(qmul(q, r))
            s *= sc
        return p, q, s


def sample(channel, frame, fps, width, rest):
    """A channel's value at a frame (keys at fps unless it has times; one key: constant)"""
    if channel is None:
        return rest
    values = channel['values']
    count = len(values) // width
    times = channel.get('times')
    t = frame / fps
    if count == 1:
        return tuple(values[:width])
    if times is None:
        k = min(int(round(t * fps)), count - 1)
        return tuple(values[k * width:(k + 1) * width])
    k = 0
    while k + 1 < count and times[k + 1] <= t + 1e-6:
        k += 1
    return tuple(values[k * width:(k + 1) * width])


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('clip')
    ap.add_argument('source_rig')
    ap.add_argument('target_model')
    ap.add_argument('out')
    ap.add_argument('--map', default='mixamo')
    ap.add_argument('--name')
    ap.add_argument('--in-place', action='store_true')
    ap.add_argument('--hips-scale', default='auto')
    args = ap.parse_args()

    clip = json.load(open(args.clip))
    source, target = Rig(args.source_rig), Rig(args.target_model)
    if args.map == 'mixamo':
        prefix = 'mixamorig:'
        bone_map = {prefix + k: v for k, v in MIXAMO.items()}
    else:
        bone_map = json.load(open(args.map))
    # Only bones both rigs have
    bone_map = {s: t for s, t in bone_map.items() if s in source.index and t in target.index}
    to_source = {t: s for s, t in bone_map.items()}
    if not bone_map:
        sys.exit('No bone of the map is in both rigs')
    target_joints = target.joints or [n.get('name') for n in target.nodes]
    hips_source = next((s for s, t in bone_map.items() if t == target_joints[0]), None) or next(iter(bone_map))
    hips_target = bone_map[hips_source]

    # Rest poses in world space
    s_rest = {name: source.world(source.index[name]) for name in bone_map}
    t_rest = {name: target.world(target.index[name]) for name in target_joints}

    # Facing: the left leg is on the same side in both
    def side(rig_rest, name):
        return rig_rest[name][0][0] if name in rig_rest else 0.0
    left_s = next((s for s, t in bone_map.items() if t.endswith('.L') and 'Leg' in t), None)
    if left_s and side(s_rest, left_s) * side(t_rest, bone_map[left_s]) < 0:
        print('Warning: the rigs face opposite ways (their left legs are on opposite sides)')

    # Each target bone turned to point as its source bone points at rest: along the bone, to its first mapped child
    def first_mapped_child(rig, name, mapped):
        node = rig.nodes[rig.index[name]]
        for c in node.get('children', []):
            child = rig.nodes[c].get('name')
            if child in mapped:
                return child
        return None
    align = {}
    for t_name in target_joints:  # Parents before children
        if t_name not in to_source:
            continue
        s_name = to_source[t_name]
        t_child = first_mapped_child(target, t_name, to_source)
        parent = target.parent.get(target.index[t_name])
        parent_name = target.nodes[parent].get('name') if parent is not None else None
        if t_name == hips_target or t_child is None:
            # The hips keep their facing; an end bone (hand, foot, head) turns as its parent was turned
            align[t_name] = align.get(parent_name, (0.0, 0.0, 0.0, 1.0)) if t_name != hips_target else (0.0, 0.0, 0.0, 1.0)
            continue
        s_child = to_source[t_child]
        d_t = sub(t_rest[t_child][0], t_rest[t_name][0])
        d_s = sub(s_rest[s_child][0], s_rest[s_name][0])
        align[t_name] = arc(d_t, d_s)

    # Hip travel scaled by the hips' heights over the ground (the lowest foot at rest)
    if args.hips_scale == 'auto':
        def height(rest, hips, feet):
            ground = min((rest[f][0][1] for f in feet if f in rest), default=0.0)
            return rest[hips][0][1] - ground
        s_feet = [s for s, t in bone_map.items() if t.startswith('Foot')]
        t_feet = [t for t in bone_map.values() if t.startswith('Foot')]
        hips_scale = height(t_rest, hips_target, t_feet) / max(height(s_rest, hips_source, s_feet), 1e-6)
    else:
        hips_scale = float(args.hips_scale)

    tracks = {t['joint']: t for t in clip['tracks']}
    fps = clip.get('fps', 30.0)
    frames = int(round(clip['duration'] * fps)) + 1

    out_rot = {t: [] for t in target_joints if t in to_source}
    out_hips = []
    for f in range(frames):
        # The source's local transforms at this frame
        local = {}
        for name in source.index:
            if name is None or name not in tracks and name not in s_rest:
                continue
            i = source.index[name]
            t_rest_local, r_rest_local, _ = source.rest(i)
            track = tracks.get(name, {})
            local[name] = (sample(track.get('translation'), f, fps, 3, t_rest_local),
                           qnorm(sample(track.get('rotation'), f, fps, 4, r_rest_local)))
        s_world = {name: source.world(source.index[name], local) for name in bone_map}

        # The target's world rotations, parents first
        t_world = {}
        for t_name in target_joints:
            i = target.index[t_name]
            parent = target.parent.get(i)
            parent_name = target.nodes[parent].get('name') if parent is not None else None
            if parent_name in t_world:
                parent_q = t_world[parent_name]
            else:
                parent_q = target.world(parent)[1] if parent is not None else (0.0, 0.0, 0.0, 1.0)
            if t_name in to_source:
                s_name = to_source[t_name]
                turn = qmul(s_world[s_name][1], qinv(s_rest[s_name][1]))
                q = qnorm(qmul(qmul(turn, align[t_name]), t_rest[t_name][1]))
                local_q = qnorm(qmul(qinv(parent_q), q))
                # Keep each track's keys on one side (no sign flips between frames)
                previous = out_rot[t_name][-1] if out_rot[t_name] else None
                if previous and sum(a * b for a, b in zip(previous, local_q)) < 0:
                    local_q = tuple(-c for c in local_q)
                out_rot[t_name].append(local_q)
                t_world[t_name] = q
            else:
                t_world[t_name] = qnorm(qmul(parent_q, target.rest(i)[1]))

        # The hips: their travel from rest, scaled, in their parent's space
        moved = scale(sub(s_world[hips_source][0], s_rest[hips_source][0]), hips_scale)
        world_p = add(t_rest[hips_target][0], moved)
        i = target.index[hips_target]
        parent = target.parent.get(i)
        if parent is not None:
            pp, pq, ps = target.world(parent)
            world_p = scale(qrot(qinv(pq), sub(world_p, pp)), 1.0 / ps)
        out_hips.append(world_p)

    if args.in_place and len(out_hips) > 1:
        # The steady travel (first to last frame) along the ground taken out
        first, last = out_hips[0], out_hips[-1]
        drift = (last[0] - first[0], 0.0, last[2] - first[2])
        out_hips = [sub(p, scale(drift, k / (len(out_hips) - 1))) for k, p in enumerate(out_hips)]

    def flat(values):
        return [round(c, 6) for v in values for c in v]
    out_tracks = []
    for t_name in target_joints:
        if t_name not in to_source:
            continue
        track = {'joint': t_name, 'rotation': {'values': flat(out_rot[t_name])}}
        if t_name == hips_target:
            track['translation'] = {'values': flat(out_hips)}
        out_tracks.append(track)
    result = {
        'format': 'FoxAnimation', 'version': 1,
        'name': args.name or clip.get('name', os.path.splitext(os.path.basename(args.out))[0]),
        'duration': round((frames - 1) / fps, 6), 'loop': clip.get('loop', True), 'fps': fps,
        'rig': target_joints, 'tracks': out_tracks,
    }
    if clip.get('events'):
        result['events'] = clip['events']
    os.makedirs(os.path.dirname(os.path.abspath(args.out)), exist_ok=True)
    with open(args.out, 'w') as f:
        json.dump(result, f, separators=(',', ':'))
    print(f'Wrote {args.out}: {len(out_tracks)} of {len(target_joints)} joints, {frames} frames, hips scaled {hips_scale:.3f}')


if __name__ == '__main__':
    main()
