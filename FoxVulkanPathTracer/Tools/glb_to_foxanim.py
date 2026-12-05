"""Turns the animations of a glTF binary (.glb) into Fox animation clips (.foxanim, Animation/FoxAnimationFormat.md).

    python Tools/glb_to_foxanim.py Character.glb Animations/Character/ [--events events.json] [--fps 30]

One .foxanim per glTF animation (Blender: one per action, exported with Animation on), named after it. Channels of
nodes that are bones (joints of the file's first skin) become tracks of that joint; others are skipped. Evenly spaced
keys (what Blender writes when it samples) are written without times, at the rate they were sampled. Cubic spline
channels keep their key values (their tangents are dropped).

--events: a JSON file of events to add, by clip name: {"Walk": [{"time": 0.0, "name": "FootLeft"}, ...]}.
Only the Python standard library is needed (Blender's own Python runs it too).
"""

import json
import os
import re
import struct
import sys

COMPONENT = {5120: ('b', 1), 5121: ('B', 1), 5122: ('h', 2), 5123: ('H', 2), 5125: ('I', 4), 5126: ('f', 4)}
WIDTH = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}
NORMALIZE = {5120: 127.0, 5121: 255.0, 5122: 32767.0, 5123: 65535.0}


def read_glb(path):
    with open(path, 'rb') as f:
        data = f.read()
    magic, version, length = struct.unpack_from('<III', data, 0)
    if magic != 0x46546C67:
        raise ValueError(f'{path} is not a glTF binary (.glb)')
    offset, gltf, binary = 12, None, b''
    while offset < length:
        chunk_length, chunk_type = struct.unpack_from('<II', data, offset)
        chunk = data[offset + 8: offset + 8 + chunk_length]
        if chunk_type == 0x4E4F534A:
            gltf = json.loads(chunk.decode('utf-8'))
        elif chunk_type == 0x004E4942:
            binary = chunk
        offset += 8 + chunk_length
    return gltf, binary


def read_accessor(gltf, binary, index):
    accessor = gltf['accessors'][index]
    view = gltf['bufferViews'][accessor['bufferView']]
    code, size = COMPONENT[accessor['componentType']]
    width = WIDTH[accessor['type']]
    stride = view.get('byteStride', size * width)
    start = view.get('byteOffset', 0) + accessor.get('byteOffset', 0)
    values = []
    for i in range(accessor['count']):
        values.extend(struct.unpack_from('<' + code * width, binary, start + i * stride))
    if accessor.get('normalized') and accessor['componentType'] in NORMALIZE:
        scale = NORMALIZE[accessor['componentType']]
        values = [max(v / scale, -1.0) for v in values]
    return values, width


def evenly_spaced(times, tolerance=1e-4):
    if len(times) < 2:
        return None
    step = (times[-1] - times[0]) / (len(times) - 1)
    if step <= 0:
        return None
    if all(abs(times[i] - (times[0] + i * step)) <= tolerance for i in range(len(times))):
        return 1.0 / step
    return None


def rounded(values, digits=6):
    return [round(v, digits) for v in values]


def convert(glb_path, out_dir, events=None, fps=None):
    gltf, binary = read_glb(glb_path)
    nodes = gltf.get('nodes', [])
    skins = gltf.get('skins', [])
    joints = skins[0]['joints'] if skins else list(range(len(nodes)))
    joint_names = [nodes[j].get('name', f'Joint {j}') for j in joints]
    os.makedirs(out_dir, exist_ok=True)
    written = []

    for number, animation in enumerate(gltf.get('animations', [])):
        name = animation.get('name') or f'Animation {number}'
        tracks = {}
        start, end = None, 0.0
        clip_fps = None
        for channel in animation['channels']:
            target = channel['target']
            node, path = target.get('node'), target['path']
            if node is None or node not in joints or path not in ('translation', 'rotation', 'scale'):
                continue
            sampler = animation['samplers'][channel['sampler']]
            times, _ = read_accessor(gltf, binary, sampler['input'])
            values, width = read_accessor(gltf, binary, sampler['output'])
            interpolation = sampler.get('interpolation', 'LINEAR')
            if interpolation == 'CUBICSPLINE':  # in-tangent, value, out-tangent per key: keep the values
                values = [v for k in range(len(times)) for v in values[(3 * k + 1) * width:(3 * k + 2) * width]]
            if not times:
                continue
            start = times[0] if start is None else min(start, times[0])
            end = max(end, times[-1])
            track = tracks.setdefault(node, {'joint': nodes[node].get('name', f'Joint {node}')})
            track[path] = {'times': times, 'values': values, 'step': interpolation == 'STEP'}

        if not tracks:
            continue
        start = start or 0.0
        for track in tracks.values():
            for path in ('translation', 'rotation', 'scale'):
                if path in track:
                    channel = track[path]
                    channel['times'] = [t - start for t in channel['times']]
                    rate = evenly_spaced(channel['times'])
                    if rate and len(channel['times']) > 1:
                        clip_fps = clip_fps or rate
        clip_fps = fps or (round(clip_fps, 4) if clip_fps else 30.0)

        out_tracks = []
        for node in sorted(tracks, key=lambda n: joints.index(n)):
            track = tracks[node]
            out = {'joint': track['joint']}
            for path in ('translation', 'rotation', 'scale'):
                if path not in track:
                    continue
                channel = track[path]
                entry = {}
                width = 4 if path == 'rotation' else 3
                values = channel['values']
                # A channel that stays the same: one key
                if all(abs(values[i] - values[i % width]) < 1e-6 for i in range(len(values))):
                    channel['values'] = values[:width]
                    channel['times'] = [0.0]
                times = channel['times']
                rate = evenly_spaced(times)
                # Keys evenly spaced from 0 at the clip's rate: no times needed
                if not (rate and abs(rate - clip_fps) < 1e-3 and abs(times[0]) < 1e-4) and len(times) > 1:
                    entry['times'] = rounded(times)
                elif len(times) == 1 and abs(times[0]) > 1e-4:
                    entry['times'] = rounded(times)
                entry['values'] = rounded(channel['values'])
                if channel['step']:
                    entry['interpolation'] = 'step'
                out[path] = entry
            out_tracks.append(out)

        clip = {
            'format': 'FoxAnimation',
            'version': 1,
            'name': name,
            'duration': round(end - start, 6),
            'loop': True,
            'fps': clip_fps,
            'rig': joint_names,
            'tracks': out_tracks,
        }
        if events and name in events:
            clip['events'] = sorted(events[name], key=lambda e: e['time'])
        file = os.path.join(out_dir, re.sub(r'[^\w\- .]', '_', name) + '.foxanim')
        with open(file, 'w', encoding='utf-8') as f:
            json.dump(clip, f, separators=(',', ':'))
        written.append(file)
    return written


def main(argv):
    args, events, fps = [], None, None
    i = 0
    while i < len(argv):
        if argv[i] == '--events':
            with open(argv[i + 1], encoding='utf-8') as f:
                events = json.load(f)
            i += 2
        elif argv[i] == '--fps':
            fps = float(argv[i + 1])
            i += 2
        else:
            args.append(argv[i])
            i += 1
    if len(args) != 2:
        print(__doc__)
        return 1
    for file in convert(args[0], args[1], events, fps):
        print('Wrote', file)
    return 0


if __name__ == '__main__':
    sys.exit(main(sys.argv[1:]))
