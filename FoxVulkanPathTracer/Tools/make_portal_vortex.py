"""Builds the enchanted forest portal's living vortex (pure Python, standard library only):

    python Tools/make_portal_vortex.py

Run from the project folder (FoxVulkanPathTracer/). Reads Models/EnchantedForest/portal.glb and writes:
- Models/EnchantedForest/portal.glb            its flat Swirl node taken out of the scene (the mesh, material and
                                               texture stay in the file, so running this again is harmless)
- Models/EnchantedForest/portal_vortex.glb     the vortex: a rigged model with morph targets and a looping clip
- Animations/Portal/VortexSpin.foxanim         the clip (through Tools/glb_to_foxanim.py)

Both models share the portal's origin, so they go on the same transform.

The vortex has three layers, each on a joint of its own that the clip turns (12 s, looping):
- Swirl    the portal's swirl texture on a fine disc, turning clockwise (seen from the front) so that its arms
           flow into the centre (4 turns a loop)
- Counter  five cyan spiral ribbons floating in front, wound the other way and turning the other way (6 turns), so
           their arms also flow into the centre, crossing the swirl's (ribbons, not a textured disc: the engine has
           no alpha cutout, and a disc would hide the swirl behind it)
- Orbit    twelve crystals circling in front of the rim (1 turn)

Its morph targets reshape it (weights from -1 to 1 make sense; MorphComponent waves play them):
- Funnel            the vortex sinks into a deep funnel (negative: bulges out towards the viewer)
- RippleA, RippleB  rings over the disc, a quarter wave apart: two sine waves a quarter cycle apart make them travel
- StarA, StarB      the rim pulled into a five-pointed star, a tenth of a turn apart: the star turns the same way
- Twist             the middle wound tighter than the rim
- Flare             the crystals thrown outwards and forwards
"""

import json
import math
import os
import struct
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from glb_to_foxanim import read_glb  # noqa: E402

CENTRE_Y = 4.1          # The swirl's centre above the portal's origin (glTF: Y up, the portal faces +Z)
RADIUS = 2.72           # The swirl's radius (the ring's opening)
INNER_RADIUS = 2.05     # The counter layer's
INNER_Z = 0.09          # How far in front of the swirl the counter layer floats
CRYSTALS = 12
CRYSTAL_RING = 2.45     # Where the crystals circle (in front of the swirl's rim)
CRYSTAL_Z = 0.95
CRYSTAL_SIZE = 0.11
LOOP = 12.0             # Seconds; every layer makes whole turns in it
TURNS = {'Swirl': -4, 'Counter': 6, 'Orbit': 1}
TARGETS = ['Funnel', 'RippleA', 'RippleB', 'StarA', 'StarB', 'Twist', 'Flare']


# --- The shapes: offsets of a disc point (x, y in the disc's plane, centred) for each target ---

def disc_offsets(x, y, z, radius):
    r = math.hypot(x, y)
    t = min(r / RADIUS, 1.0)            # Shapes follow the swirl's radius, so the layers stay apart
    theta = math.atan2(y, x)
    out = {}
    # Funnel: deepest in the middle, still at the rim
    out['Funnel'] = (0.0, 0.0, -1.5 * (1.0 - t * t) ** 1.6)
    # Ripples: rings 0.75 m apart, none at the middle or the rim
    envelope = math.sin(math.pi * t) ** 1.5
    k = 2.0 * math.pi / 0.75
    out['RippleA'] = (0.0, 0.0, 0.16 * envelope * math.sin(k * r))
    out['RippleB'] = (0.0, 0.0, 0.16 * envelope * math.cos(k * r))
    # Star: five points, growing towards the rim
    for name, phase in (('StarA', 0.0), ('StarB', math.pi / 2.0)):
        dr = 0.22 * t ** 2 * math.cos(5.0 * theta + phase) * radius / RADIUS
        out[name] = (dr * math.cos(theta), dr * math.sin(theta), 0.0)
    # Twist: the middle turned further than the rim (clockwise, with the flow)
    angle = -0.75 * (1.0 - t) ** 1.5
    c, s = math.cos(angle), math.sin(angle)
    out['Twist'] = (x * c - y * s - x, x * s + y * c - y, 0.0)
    out['Flare'] = (0.0, 0.0, 0.0)
    return out


def disc(radius, z, rings, segments):
    """A polar grid disc in the XY plane (centred, before the centre's height is added), facing +Z."""
    points, uvs, offsets, indices = [], [], [], []
    for ring in range(rings + 1):
        r = radius * ring / rings
        count = 1 if ring == 0 else segments
        for k in range(count):
            a = 2.0 * math.pi * k / segments
            x, y = r * math.cos(a), r * math.sin(a)
            points.append((x, y, z))
            # The swirl's own mapping (planar over its radius)
            uvs.append((0.5 + x / (2.0 * radius), 0.5 - y / (2.0 * radius)))
            offsets.append(disc_offsets(x, y, z, radius))
    # The centre fan, then quads between rings
    for k in range(segments):
        indices += [0, 1 + k, 1 + (k + 1) % segments]
    for ring in range(1, rings):
        a0 = 1 + (ring - 1) * segments
        b0 = 1 + ring * segments
        for k in range(segments):
            k1 = (k + 1) % segments
            indices += [a0 + k, b0 + k, b0 + k1, a0 + k, b0 + k1, a0 + k1]
    return points, uvs, offsets, indices


def ribbons(arms=5, segments=64, inner=0.18, wind=2.6, width=0.13):
    """Spiral arms in the XY plane at INNER_Z: each a strip whose angle grows with its radius (counter-clockwise
    outwards, seen from the front), widest midway and pointed at both ends."""
    points, uvs, offsets, indices = [], [], [], []
    for arm in range(arms):
        start = 2.0 * math.pi * arm / arms
        centre = []
        for k in range(segments + 1):
            s = k / segments
            r = inner + (INNER_RADIUS - inner) * s
            a = start + wind * s ** 0.8
            centre.append((r * math.cos(a), r * math.sin(a), s))
        base = len(points)
        for k, (x, y, s) in enumerate(centre):
            x0, y0, _ = centre[max(k - 1, 0)]
            x1, y1, _ = centre[min(k + 1, segments)]
            tx, ty = x1 - x0, y1 - y0
            length = math.hypot(tx, ty) or 1.0
            nx, ny = -ty / length, tx / length
            half = 0.5 * (width * math.sin(math.pi * s) ** 0.6 + 0.012)
            for side in (1.0, -1.0):
                px, py = x + side * half * nx, y + side * half * ny
                points.append((px, py, INNER_Z))
                uvs.append((s, 0.5 + 0.5 * side))
                offsets.append(disc_offsets(px, py, INNER_Z, INNER_RADIUS))
        for k in range(segments):
            a0 = base + 2 * k
            indices += [a0, a0 + 1, a0 + 3, a0, a0 + 3, a0 + 2]
    return points, uvs, offsets, indices


def crystals():
    """Twelve stretched octahedra on a ring, pointing along it."""
    points, uvs, offsets, indices = [], [], [], []
    for c in range(CRYSTALS):
        a = 2.0 * math.pi * c / CRYSTALS
        cx, cy = CRYSTAL_RING * math.cos(a), CRYSTAL_RING * math.sin(a)
        radial = (math.cos(a), math.sin(a), 0.0)
        tangent = (-math.sin(a), math.cos(a), 0.0)
        size = CRYSTAL_SIZE * (1.25 if c % 3 == 0 else 1.0)
        axes = [(tangent, 2.2 * size), (radial, size), ((0.0, 0.0, 1.0), size)]
        base = len(points)
        for axis, length in axes:
            for sign in (1.0, -1.0):
                points.append((cx + sign * length * axis[0], cy + sign * length * axis[1], CRYSTAL_Z + sign * length * axis[2]))
                uvs.append((0.5, 0.5))
                flare = (0.75 * radial[0], 0.75 * radial[1], 0.45)
                out = {name: (0.0, 0.0, 0.0) for name in TARGETS}
                out['Flare'] = flare
                offsets.append(out)
        # Faces: each of the 8 octants (vertices: 0/1 along the tangent, 2/3 radial, 4/5 forward)
        for i in (0, 1):
            for j in (2, 3):
                for k in (4, 5):
                    tri = [base + i, base + j, base + k]
                    # Outward winding
                    p = [points[v] for v in tri]
                    n = cross(sub(p[1], p[0]), sub(p[2], p[0]))
                    centre = (cx, cy, CRYSTAL_Z)
                    if dot(n, sub(p[0], centre)) < 0.0:
                        tri = [tri[0], tri[2], tri[1]]
                    indices += tri
    return points, uvs, offsets, indices


def sub(a, b):
    return (a[0] - b[0], a[1] - b[1], a[2] - b[2])


def cross(a, b):
    return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])


def dot(a, b):
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]


def flat_normals(points, indices):
    """Smooth normals (area weighted) for the crystals; the discs face +Z."""
    normals = [[0.0, 0.0, 0.0] for _ in points]
    for t in range(0, len(indices), 3):
        a, b, c = indices[t:t + 3]
        n = cross(sub(points[b], points[a]), sub(points[c], points[a]))
        for v in (a, b, c):
            for i in range(3):
                normals[v][i] += n[i]
    out = []
    for n in normals:
        length = math.sqrt(dot(n, n)) or 1.0
        out.append((n[0] / length, n[1] / length, n[2] / length))
    return out


# --- glTF writing ---

class Writer:
    def __init__(self):
        self.data = bytearray()
        self.views = []
        self.accessors = []

    def view(self, raw, target=None):
        while len(self.data) % 4:
            self.data.append(0)
        view = {'buffer': 0, 'byteOffset': len(self.data), 'byteLength': len(raw)}
        if target:
            view['target'] = target
        self.data += raw
        self.views.append(view)
        return len(self.views) - 1

    def floats(self, rows, kind, bounds=False, target=34962):
        width = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3, 'VEC4': 4, 'MAT4': 16}[kind]
        flat = [float(v) for row in rows for v in (row if width > 1 else (row,))]
        accessor = {'bufferView': self.view(struct.pack('<%df' % len(flat), *flat), target), 'componentType': 5126,
                    'count': len(rows), 'type': kind}
        if bounds and width == 1:
            accessor['min'], accessor['max'] = [min(rows)], [max(rows)]
        elif bounds:
            accessor['min'] = [min(row[i] for row in rows) for i in range(width)]
            accessor['max'] = [max(row[i] for row in rows) for i in range(width)]
        self.accessors.append(accessor)
        return len(self.accessors) - 1

    def ints(self, values, kind='SCALAR', component=5125, target=34963):
        fmt = {5125: 'I', 5121: 'B', 5123: 'H'}[component]
        flat = [int(v) for row in values for v in (row if kind != 'SCALAR' else (row,))]
        accessor = {'bufferView': self.view(struct.pack('<%d%s' % (len(flat), fmt), *flat), target),
                    'componentType': component, 'count': len(values), 'type': kind}
        self.accessors.append(accessor)
        return len(self.accessors) - 1


def write_glb(path, gltf, data):
    text = json.dumps(gltf, separators=(',', ':')).encode('utf-8')
    text += b' ' * ((4 - len(text) % 4) % 4)
    data = bytes(data) + b'\0' * ((4 - len(data) % 4) % 4)
    total = 12 + 8 + len(text) + 8 + len(data)
    with open(path, 'wb') as f:
        f.write(struct.pack('<III', 0x46546C67, 2, total))
        f.write(struct.pack('<II', len(text), 0x4E4F534A))
        f.write(text)
        f.write(struct.pack('<II', len(data), 0x004E4942))
        f.write(data)


def image_bytes(gltf, data, index):
    view = gltf['bufferViews'][gltf['images'][index]['bufferView']]
    start = view.get('byteOffset', 0)
    return bytes(data[start:start + view['byteLength']]), gltf['images'][index].get('mimeType', 'image/png')


def frame_without_swirl(source, out):
    """The portal as it is, but its Swirl node left out of the scene (the vortex takes its place)."""
    gltf, data = read_glb(source)
    swirl = [i for i, n in enumerate(gltf['nodes']) if n.get('name') == 'Swirl']
    for scene in gltf['scenes']:
        scene['nodes'] = [n for n in scene['nodes'] if n not in swirl]
    write_glb(out, gltf, data)


def build_vortex(source, out):
    portal, portal_data = read_glb(source)
    swirl_material = next(m for m in portal['materials'] if m.get('name') == 'Swirl')
    texture = portal['textures'][swirl_material['emissiveTexture']['index']]
    png, mime = image_bytes(portal, portal_data, texture['source'])

    w = Writer()
    layers = [('Swirl', disc(RADIUS, 0.0, 44, 176), 0),
              ('Counter', ribbons(), 1),
              ('Orbit', crystals(), 2)]
    joints = ['Swirl', 'Counter', 'Orbit']
    primitives = []
    for name, (points, uvs, offsets, indices), material in layers:
        joint = joints.index(name)
        placed = [(x, y + CENTRE_Y, z) for x, y, z in points]
        normals = flat_normals(placed, indices) if name == 'Orbit' else [(0.0, 0.0, 1.0)] * len(points)
        attributes = {
            'POSITION': w.floats(placed, 'VEC3', bounds=True),
            'NORMAL': w.floats(normals, 'VEC3'),
            'TEXCOORD_0': w.floats(uvs, 'VEC2'),
            'JOINTS_0': w.ints([(joint, 0, 0, 0)] * len(points), 'VEC4', 5121, 34962),
            'WEIGHTS_0': w.floats([(1.0, 0.0, 0.0, 0.0)] * len(points), 'VEC4'),
        }
        targets = [{'POSITION': w.floats([o[t] for o in offsets], 'VEC3', bounds=True)} for t in TARGETS]
        primitives.append({'attributes': attributes, 'indices': w.ints(indices), 'material': material, 'targets': targets})

    # The joints: at the swirl's centre, under a root at the portal's origin
    centre = [0.0, CENTRE_Y, 0.0]
    inverse_bind = [1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, -CENTRE_Y, 0, 1]
    nodes = [{'name': 'Vortex', 'mesh': 0, 'skin': 0},
             {'name': 'VortexRig', 'children': [2, 3, 4]}]
    for joint in joints:
        nodes.append({'name': joint, 'translation': centre})
    skin = {'joints': [2, 3, 4], 'skeleton': 1, 'inverseBindMatrices': w.floats([inverse_bind] * 3, 'MAT4', target=None)}

    # The clip: each joint turning round Z, whole turns in the loop (sampled finely enough for linear keys)
    fps = 30
    frames = int(LOOP * fps)
    times = [f / fps for f in range(frames + 1)]
    time_accessor = w.floats(times, 'SCALAR', bounds=True, target=None)
    channels, samplers = [], []
    for i, joint in enumerate(joints):
        keys = []
        for t in times:
            a = 2.0 * math.pi * TURNS[joint] * t / LOOP
            keys.append((0.0, 0.0, math.sin(a / 2.0), math.cos(a / 2.0)))
        samplers.append({'input': time_accessor, 'output': w.floats(keys, 'VEC4', target=None), 'interpolation': 'LINEAR'})
        channels.append({'sampler': i, 'target': {'node': 2 + i, 'path': 'rotation'}})

    image_view = w.view(png)
    gltf = {
        'asset': {'version': '2.0', 'generator': 'Fox Tools/make_portal_vortex.py'},
        'extensionsUsed': ['KHR_materials_transmission', 'KHR_materials_emissive_strength', 'KHR_materials_ior'],
        'scene': 0,
        'scenes': [{'nodes': [0, 1]}],
        'nodes': nodes,
        'meshes': [{'name': 'Vortex', 'primitives': primitives, 'weights': [0.0] * len(TARGETS),
                    'extras': {'targetNames': TARGETS}}],
        'skins': [skin],
        'animations': [{'name': 'VortexSpin', 'channels': channels, 'samplers': samplers}],
        'materials': [
            # The portal's own swirl: pure glow (black, so the portal light in front does not wash it out; a rigged
            # model's glass is drawn opaque, so its transmission only matters if that ever changes)
            {'name': 'VortexSwirl', 'doubleSided': True, 'emissiveFactor': [1.0, 1.0, 1.0], 'emissiveTexture': {'index': 0},
             'pbrMetallicRoughness': {'baseColorFactor': [0.0, 0.0, 0.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
             'extensions': {'KHR_materials_transmission': {'transmissionFactor': 1.0},
                            'KHR_materials_emissive_strength': {'emissiveStrength': 3.0},
                            'KHR_materials_ior': {'ior': 1.05}}},
            # The counter ribbons: cyan glow
            {'name': 'VortexCounter', 'doubleSided': True, 'emissiveFactor': [0.35, 0.95, 1.0],
             'pbrMetallicRoughness': {'baseColorFactor': [0.0, 0.0, 0.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 1.0},
             'extensions': {'KHR_materials_emissive_strength': {'emissiveStrength': 3.0}}},
            # The crystals
            {'name': 'VortexCrystal', 'doubleSided': True, 'emissiveFactor': [0.75, 0.9, 1.0],
             'pbrMetallicRoughness': {'baseColorFactor': [0.8, 0.9, 1.0, 1.0], 'metallicFactor': 0.0, 'roughnessFactor': 0.08},
             'extensions': {'KHR_materials_emissive_strength': {'emissiveStrength': 5.0}}},
        ],
        'textures': [{'sampler': 0, 'source': 0}],
        'samplers': [{'magFilter': 9729, 'minFilter': 9987}],
        'images': [{'name': 'portal_swirl', 'mimeType': mime, 'bufferView': image_view}],
        'buffers': [{'byteLength': len(w.data)}],
        'bufferViews': w.views,
        'accessors': w.accessors,
    }
    gltf['buffers'][0]['byteLength'] = len(w.data) + ((4 - len(w.data) % 4) % 4)
    write_glb(out, gltf, w.data)


def main():
    root = os.getcwd()
    source = os.path.join(root, 'Models', 'EnchantedForest', 'portal.glb')
    if not os.path.exists(source):
        sys.exit('Run from the project folder (FoxVulkanPathTracer/): Models/EnchantedForest/portal.glb not found')
    vortex = os.path.join(root, 'Models', 'EnchantedForest', 'portal_vortex.glb')
    build_vortex(source, vortex)
    frame_without_swirl(source, source)
    print('Wrote', source, '(without its flat swirl)')
    print('Wrote', vortex)
    clips = os.path.join(root, 'Animations', 'Portal')
    os.makedirs(clips, exist_ok=True)
    subprocess.check_call([sys.executable, os.path.join(root, 'Tools', 'glb_to_foxanim.py'), vortex, clips + os.sep])


if __name__ == '__main__':
    main()
