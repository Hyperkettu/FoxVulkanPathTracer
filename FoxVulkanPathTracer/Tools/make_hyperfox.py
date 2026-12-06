"""Builds HyperFox, the fox adventurer, in Blender and exports it for the engine:

    blender --background --python Tools/make_hyperfox.py

Run from the project folder (FoxVulkanPathTracer/). Writes Models/hyperfox.glb (the rig and its skinned mesh, no
animations), Models/Blender/HyperFox.blend and the clips Animations/HyperFox/{Idle,Walk}.foxanim (exported from the
actions through a temporary .glb and Tools/glb_to_foxanim.py). It also runs inside an open Blender (exec the file
with __file__ set): the scene is emptied, not reset, so add-ons stay as they are.

Everything is generated:
- the body from a skin modifier skeleton, the head sculpted from a sphere, ears, eyes and nose as parts of it;
- fur as clumps of small curved cones (the tail, cheek ruffs, chest, ear tufts, wrist and ankle fluff);
- clothes as shells over the body (the vest cut from the body's own surface, so its armholes follow the arms),
  with embroidered trims, belt, pouches, strap and bracers; their textures are drawn here with numpy;
- an armature with the Mannequin's bone names (plus tail and ears), weighted by bone heat for the body and by the
  nearest body surface for everything over it;
- the clips posed procedurally: the legs by two bone IK, so a planted foot stays where it is while the walk
  carries the body over it at WALK_SPEED.

Blender: Z up, the fox faces -Y (glTF: Y up, facing +Z).
"""

import bisect
import itertools
import math
import os
import random
import sys

import bpy
import bmesh
import numpy as np
from mathutils import Matrix, Quaternion, Vector, noise
from mathutils.bvhtree import BVHTree


def _root():
    path = globals().get('__file__')
    if path:
        return os.path.dirname(os.path.dirname(os.path.abspath(path)))
    return os.path.abspath(os.getcwd())


ROOT = _root()
sys.path.insert(0, os.path.join(ROOT, 'Tools'))

FPS = 30
WALK_CYCLE = 1.0     # Seconds for two steps
WALK_SPEED = 1.1     # m/s the walk covers (its stance foot moves back this fast): ClickToMove's walkSpeed
X, Y, Z = Vector((1, 0, 0)), Vector((0, 1, 0)), Vector((0, 0, 1))


# --- Scene, materials and textures ---

def clear():
    if bpy.app.background:
        bpy.ops.wm.read_factory_settings(use_empty=True)
    else:
        for o in list(bpy.data.objects):
            bpy.data.objects.remove(o, do_unlink=True)
        for collection in (bpy.data.meshes, bpy.data.armatures, bpy.data.materials, bpy.data.images, bpy.data.actions,
                           bpy.data.cameras, bpy.data.lights, bpy.data.curves):
            for block in list(collection):
                collection.remove(block)
    scene = bpy.context.scene
    scene.render.fps = FPS
    scene.render.fps_base = 1.0
    scene.frame_start = 0


def srgb(hex_color):
    return np.array([int(hex_color[i:i + 2], 16) / 255.0 for i in (1, 3, 5)])


def linear(hex_color):
    c = srgb(hex_color)
    return tuple(float(((x + 0.055) / 1.055) ** 2.4 if x > 0.04045 else x / 12.92) for x in c)


def value_noise(width, height, cells_x, cells_y, seed):
    """Smooth tileable noise in 0..1, (height, width)"""
    grid = np.random.default_rng(seed).random((cells_y, cells_x))
    xs = np.arange(width) * cells_x / width
    ys = np.arange(height) * cells_y / height
    x0 = np.floor(xs).astype(int)
    y0 = np.floor(ys).astype(int)
    fx = xs - x0
    fy = ys - y0
    fx = fx * fx * (3 - 2 * fx)
    fy = fy * fy * (3 - 2 * fy)
    x1 = (x0 + 1) % cells_x
    y1 = (y0 + 1) % cells_y
    x0 %= cells_x
    y0 %= cells_y
    a = grid[np.ix_(y0, x0)]
    b = grid[np.ix_(y0, x1)]
    c = grid[np.ix_(y1, x0)]
    d = grid[np.ix_(y1, x1)]
    fx = fx[None, :]
    fy = fy[:, None]
    return (a * (1 - fx) + b * fx) * (1 - fy) + (c * (1 - fx) + d * fx) * fy


def fbm(width, height, cells_x, cells_y, octaves, seed):
    total = np.zeros((height, width))
    amplitude, weight = 1.0, 0.0
    for o in range(octaves):
        total += amplitude * value_noise(width, height, cells_x * 2 ** o, cells_y * 2 ** o, seed + o)
        weight += amplitude
        amplitude *= 0.5
    return total / weight


def image(name, rgb):
    """rgb: (height, width, 3) sRGB 0..1; packed into the .blend (and so into the .glb)"""
    height, width = rgb.shape[:2]
    img = bpy.data.images.new(name, width, height, alpha=False)
    rgba = np.ones((height, width, 4), dtype=np.float32)
    rgba[:, :, :3] = np.clip(rgb, 0.0, 1.0)
    img.pixels.foreach_set(rgba.ravel())
    img.file_format = 'PNG'
    img.pack()
    return img


def tex_leather(name, hex_color, seed, size=512):
    base = srgb(hex_color)
    mottle = fbm(size, size, 5, 5, 5, seed)
    grain = value_noise(size, size, 160, 160, seed + 11)
    creases = value_noise(size, size, 18, 18, seed + 23)
    crease = np.clip(np.abs(creases - 0.5) / 0.025, 0.0, 1.0) * 0.25 + 0.75
    shade = (0.78 + 0.42 * mottle) * (0.94 + 0.12 * grain) * crease
    return image(name, base[None, None, :] * shade[:, :, None])


def tex_fabric(name, hex_color, seed, size=256, threads=64):
    base = srgb(hex_color)
    u = np.arange(size)[None, :] / size
    v = np.arange(size)[:, None] / size
    weave = 0.9 + 0.1 * np.abs(np.sin(math.pi * threads * u) * np.sin(math.pi * threads * v)) ** 0.5
    mottle = fbm(size, size, 4, 4, 4, seed)
    shade = weave * (0.85 + 0.3 * mottle)
    return image(name, base[None, None, :] * shade[:, :, None])


def tex_wraps(name, hex_color, seed, size=256):
    base = srgb(hex_color)
    u = np.arange(size)[None, :] / size
    v = np.arange(size)[:, None] / size
    band = ((v * 10.0 + u * 2.0) % 1.0)
    edge = 0.65 + 0.35 * np.clip(np.minimum(band, 1.0 - band) / 0.08, 0.0, 1.0)
    shade = edge * (0.85 + 0.3 * fbm(size, size, 4, 4, 3, seed))
    return image(name, base[None, None, :] * shade[:, :, None])


def tex_fur(name, hex_color, seed, size=512, contrast=0.35):
    base = srgb(hex_color)
    streaks = fbm(size, size, 48, 5, 4, seed)          # Thin along u, long along v: strands
    fine = value_noise(size, size, 200, 12, seed + 5)
    shade = (1.0 - contrast * 0.5) + contrast * (0.7 * streaks + 0.3 * fine)
    return image(name, base[None, None, :] * shade[:, :, None])


def tex_embroidery(name, size=(512, 128)):
    """Gold thread on dark leather: stitched borders and two interlaced ribbons with knots between them. u runs along
    the trim (tiles), v across it."""
    width, height = size
    u = np.arange(width)[None, :] / width
    v = np.arange(height)[:, None] / height
    leather = srgb('#3a2315') * (0.8 + 0.35 * fbm(width, height, 8, 2, 4, 7))[:, :, None]
    gold = srgb('#c9a75a')
    repeats = 2
    y1 = 0.5 + 0.2 * np.sin(2 * math.pi * repeats * u)
    y2 = 0.5 - 0.2 * np.sin(2 * math.pi * repeats * u)
    ribbon = (np.abs(v - y1) < 0.05) | (np.abs(v - y2) < 0.05)
    # The ribbon that passes under at each crossing is broken there (interlace)
    phase = (u * repeats * 2) % 1.0
    under = (np.abs(phase - 0.5) < 0.06) & (np.abs(v - 0.5) < 0.09)
    ribbon = ribbon & ~(under & (np.abs(v - y2) < 0.05) & (np.floor(u * repeats * 2) % 2 == 0))
    ribbon = ribbon & ~(under & (np.abs(v - y1) < 0.05) & (np.floor(u * repeats * 2) % 2 == 1))
    knots = (((((u * repeats * 2) + 0.5) % 1.0) - 0.5) ** 2 * 60 + (v - 0.5) ** 2 * 260) < 1.0
    border = (np.abs(v - 0.14) < 0.035) | (np.abs(v - 0.86) < 0.035)
    stitches = ((np.abs(v - 0.05) < 0.015) | (np.abs(v - 0.95) < 0.015)) & (((u * 96) % 1.0) < 0.55)
    thread = 0.82 + 0.18 * np.abs(np.sin(math.pi * u * 300 + v * 40))
    mask = (ribbon | knots | border | stitches)[:, :, None]
    rgb = np.where(mask, gold[None, None, :] * thread[:, :, None], leather)
    return image(name, rgb)


def material(name, hex_color, roughness=0.6, metallic=0.0, texture=None):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    tree = m.node_tree
    bsdf = tree.nodes['Principled BSDF']
    bsdf.inputs['Base Color'].default_value = (*linear(hex_color), 1.0)
    bsdf.inputs['Roughness'].default_value = roughness
    bsdf.inputs['Metallic'].default_value = metallic
    if texture is not None:
        node = tree.nodes.new('ShaderNodeTexImage')
        node.image = texture
        tree.links.new(node.outputs['Color'], bsdf.inputs['Base Color'])
    return m


def make_materials():
    return {
        'FurOrange': material('FurOrange', '#c2531c', 0.85, texture=tex_fur('FurOrangeTex', '#c4561e', 1)),
        'FurWhite': material('FurWhite', '#ece7e0', 0.85, texture=tex_fur('FurWhiteTex', '#efebe5', 2, contrast=0.18)),
        'FurDark': material('FurDark', '#2b1a12', 0.8),
        'Nose': material('Nose', '#121010', 0.25),
        'Eye': material('Eye', '#c8901f', 0.08),
        'Pupil': material('Pupil', '#070606', 0.05),
        'EyeRim': material('EyeRim', '#16100c', 0.5),
        'Shirt': material('Shirt', '#2d5856', 0.85, texture=tex_fabric('ShirtTex', '#2f5b59', 3)),
        'Leather': material('Leather', '#5e3d27', 0.55, texture=tex_leather('LeatherTex', '#5f3d26', 4)),
        'LeatherDark': material('LeatherDark', '#3e2718', 0.6, texture=tex_leather('LeatherDarkTex', '#3f2817', 5)),
        'LeatherLight': material('LeatherLight', '#6b4a32', 0.55, texture=tex_leather('LeatherLightTex', '#6e4a30', 6)),
        'Trim': material('Trim', '#8a7140', 0.5, texture=tex_embroidery('TrimTex')),
        'Pants': material('Pants', '#34302b', 0.9, texture=tex_fabric('PantsTex', '#37322c', 8, threads=48)),
        'Wraps': material('Wraps', '#1c1a18', 0.85, texture=tex_wraps('WrapsTex', '#24201c', 9)),
        'Metal': material('Metal', '#8d8b86', 0.3, 1.0),
        'Brass': material('Brass', '#9c7f45', 0.35, 1.0),
        'Claw': material('Claw', '#2a2420', 0.35),
    }


# --- Mesh helpers ---

def link(o):
    bpy.context.scene.collection.objects.link(o)
    return o


def from_bmesh(name, bm):
    mesh = bpy.data.meshes.new(name)
    for _ in range(max((f.material_index for f in bm.faces), default=0) + 1):
        mesh.materials.append(None)     # Or the faces' material indices are lost
    bm.to_mesh(mesh)
    bm.free()
    return link(bpy.data.objects.new(name, mesh))


def apply_modifiers(o):
    depsgraph = bpy.context.evaluated_depsgraph_get()
    evaluated = o.evaluated_get(depsgraph)
    mesh = bpy.data.meshes.new_from_object(evaluated)
    o.modifiers.clear()
    old = o.data
    o.data = mesh
    bpy.data.meshes.remove(old)
    mesh.name = o.name
    return o


def set_materials(o, names, M):
    indices = [p.material_index for p in o.data.polygons]
    o.data.materials.clear()
    for n in names:
        o.data.materials.append(M[n])
    for p, i in zip(o.data.polygons, indices):
        p.material_index = min(i, len(names) - 1)


def smooth(o, value=True):
    for p in o.data.polygons:
        p.use_smooth = value


def bake_transform(o):
    bpy.context.view_layer.update()
    o.data.transform(o.matrix_world)
    o.matrix_world = Matrix.Identity(4)


def box_uv(o, scale):
    """Projects each face along its main axis: seamless enough for the noise textures"""
    mesh = o.data
    layer = mesh.uv_layers.get('UVMap') or mesh.uv_layers.new(name='UVMap')
    for poly in mesh.polygons:
        n = poly.normal
        axis = max(range(3), key=lambda i: abs(n[i]))
        for li in poly.loop_indices:
            co = mesh.vertices[mesh.loops[li].vertex_index].co
            if axis == 0:
                uv = (co.y, co.z)
            elif axis == 1:
                uv = (co.x, co.z)
            else:
                uv = (co.x, co.y)
            layer.data[li].uv = (uv[0] * scale, uv[1] * scale)


def skin_mesh(name, nodes, edges, root, levels=2, branch=0.3):
    """nodes: (position, radius_x, radius_y)"""
    mesh = bpy.data.meshes.new(name)
    mesh.from_pydata([n[0] for n in nodes], edges, [])
    o = link(bpy.data.objects.new(name, mesh))
    skin = o.modifiers.new('Skin', 'SKIN')
    skin.use_smooth_shade = True
    skin.branch_smoothing = branch
    data = mesh.skin_vertices[0].data
    for i, n in enumerate(nodes):
        data[i].radius = (n[1], n[2])
        data[i].use_root = (i == root)
    sub = o.modifiers.new('Subdivision', 'SUBSURF')
    sub.levels = levels
    sub.render_levels = levels
    apply_modifiers(o)
    smooth(o)
    return o


def solidify(o, thickness, offset=1.0):
    mod = o.modifiers.new('Solidify', 'SOLIDIFY')
    mod.thickness = thickness
    mod.offset = offset
    mod.use_even_offset = False
    apply_modifiers(o)


def subdivide(o, levels=1):
    mod = o.modifiers.new('Subdivision', 'SUBSURF')
    mod.levels = levels
    mod.render_levels = levels
    apply_modifiers(o)


def bevel(o, width, segments=3):
    mod = o.modifiers.new('Bevel', 'BEVEL')
    mod.width = width
    mod.segments = segments
    mod.limit_method = 'NONE'
    apply_modifiers(o)


def box(name, center, size, rotation=Matrix.Identity(3)):
    bm = bmesh.new()
    bmesh.ops.create_cube(bm, size=1.0)
    for v in bm.verts:
        v.co = Vector((v.co.x * size[0], v.co.y * size[1], v.co.z * size[2]))
        v.co = rotation @ v.co + Vector(center)
    return from_bmesh(name, bm)


def torus(name, center, rotation, major, minor, segments=24, sides=8, scale=(1, 1)):
    bm = bmesh.new()
    rings = []
    for i in range(segments):
        a = 2 * math.pi * i / segments
        ring = []
        for j in range(sides):
            b = 2 * math.pi * j / sides
            r = major + minor * math.cos(b)
            p = Vector((r * math.cos(a) * scale[0], r * math.sin(a) * scale[1], minor * math.sin(b)))
            ring.append(bm.verts.new(rotation @ p + Vector(center)))
        rings.append(ring)
    for i in range(segments):
        for j in range(sides):
            bm.faces.new((rings[i][j], rings[(i + 1) % segments][j], rings[(i + 1) % segments][(j + 1) % sides], rings[i][(j + 1) % sides]))
    return from_bmesh(name, bm)


def ellipsoid(name, center, radii, rotation=Matrix.Identity(3), u=24, v=12):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=u, v_segments=v, radius=1.0)
    for vert in bm.verts:
        vert.co = rotation @ Vector((vert.co.x * radii[0], vert.co.y * radii[1], vert.co.z * radii[2])) + Vector(center)
    return from_bmesh(name, bm)


def frame_from(direction, up_hint=Z):
    """Rotation whose Z is direction"""
    d = direction.normalized()
    side = up_hint.cross(d)
    if side.length < 1e-6:
        side = X.cross(d)
    side.normalize()
    up = d.cross(side)
    return Matrix((side, up, d)).transposed()


class Surface:
    """Ray casts and nearest points against a mesh object (in its own space: the parts are at the origin)"""

    def __init__(self, o):
        self.object = o
        bm = bmesh.new()
        bm.from_mesh(o.data)
        self.bvh = BVHTree.FromBMesh(bm)
        bm.free()

    def towards_axis(self, origin, target):
        d = (Vector(target) - Vector(origin))
        hit = self.bvh.ray_cast(Vector(origin), d.normalized(), d.length + 1.0)
        return hit[0], hit[1]

    def nearest(self, p):
        return self.bvh.find_nearest(Vector(p))


def ring_section(surface, center, axis, radius_out, count, extra=0.0, axis_up=None, outward=False):
    """Points around an axis where its surface is: rays from radius_out towards the axis (or, outward, from the
    axis out: the first surface, for a limb next to another). Returns [(point, normal)]"""
    axis = Vector(axis).normalized()
    up = Vector(axis_up) if axis_up is not None else (Y if abs(axis.dot(Z)) > 0.9 else Z)
    side = up.cross(axis).normalized()
    up = axis.cross(side).normalized()
    points = []
    for i in range(count):
        a = 2 * math.pi * i / count
        direction = side * math.cos(a) + up * math.sin(a)
        if outward:
            loc, normal, _, _ = surface.bvh.ray_cast(Vector(center), direction, radius_out)
        else:
            origin = Vector(center) + direction * radius_out
            loc, normal = surface.towards_axis(origin, center)
        if loc is None:
            loc, normal = Vector(center) + direction * 0.05, direction
        points.append((loc + direction * extra, direction))
    return points


def loft(name, rings, closed=True, uv_scale=None):
    """rings: lists of points (same count), joined into a band; uv: u around (index), v along (ring index)"""
    bm = bmesh.new()
    vert_rings = [[bm.verts.new(p) for p in ring] for ring in rings]
    uv = bm.loops.layers.uv.new('UVMap')
    count = len(rings[0])
    span = count if closed else count - 1
    lengths = [0.0]
    for r in range(1, len(rings)):
        lengths.append(lengths[-1] + (Vector(rings[r][0]) - Vector(rings[r - 1][0])).length)
    for r in range(len(rings) - 1):
        for i in range(span):
            j = (i + 1) % count
            f = bm.faces.new((vert_rings[r][i], vert_rings[r][j], vert_rings[r + 1][j], vert_rings[r + 1][i]))
            coords = ((i, r), (i + 1, r), (i + 1, r + 1), (i, r + 1))
            for loop, (ci, cr) in zip(f.loops, coords):
                u = ci / count
                v = lengths[cr] * (uv_scale or 1.0)
                loop[uv].uv = (u * (uv_scale and 4.0 or 1.0), v)
    return from_bmesh(name, bm)


def ribbon(name, points, normals, width, lift=0.004, tile=None, closed=False):
    """A strip along a polyline (on a surface whose normals are given): u along it, v across, for the trim texture"""
    tile = tile or width * 4.0
    n = len(points)
    bm = bmesh.new()
    uv = bm.loops.layers.uv.new('UVMap')
    left, right, us = [], [], []
    distance = 0.0
    for i in range(n):
        p = Vector(points[i])
        normal = Vector(normals[i]).normalized()
        a = Vector(points[(i - 1) % n] if (closed or i > 0) else points[i])
        b = Vector(points[(i + 1) % n] if (closed or i < n - 1) else points[i])
        tangent = (b - a)
        if tangent.length < 1e-9:
            tangent = X
        tangent.normalize()
        across = normal.cross(tangent).normalized()
        q = p + normal * lift
        left.append(bm.verts.new(q - across * width * 0.5))
        right.append(bm.verts.new(q + across * width * 0.5))
        if i > 0:
            distance += (p - Vector(points[i - 1])).length
        us.append(distance / tile)
    segments = n if closed else n - 1
    for i in range(segments):
        j = (i + 1) % n
        f = bm.faces.new((left[i], left[j], right[j], right[i]))
        uj = us[j] if j > i else us[i] + (Vector(points[j]) - Vector(points[i])).length / tile
        for loop, coord in zip(f.loops, ((us[i], 0.0), (uj, 0.0), (uj, 1.0), (us[i], 1.0))):
            loop[uv].uv = coord
    o = from_bmesh(name, bm)
    solidify(o, 0.003, 1.0)
    smooth(o)
    return o


def resample(points, spacing, closed):
    pts = [Vector(p) for p in points]
    if closed:
        pts.append(pts[0])
    out = [pts[0]]
    carry = 0.0
    for a, b in zip(pts, pts[1:]):
        seg = (b - a).length
        t = spacing - carry
        while t <= seg:
            out.append(a.lerp(b, t / seg))
            t += spacing
        carry = seg - (t - spacing)
    if closed and len(out) > 2 and (out[-1] - out[0]).length < spacing * 0.5:
        out.pop()
    elif not closed:
        out.append(pts[-1])
    return out


def smooth_polyline(points, iterations, closed):
    pts = [Vector(p) for p in points]
    n = len(pts)
    for _ in range(iterations):
        new = []
        for i in range(n):
            if not closed and (i == 0 or i == n - 1):
                new.append(pts[i])
                continue
            new.append((pts[(i - 1) % n] + pts[i] * 2 + pts[(i + 1) % n]) / 4)
        pts = new
    return pts


def boundary_loops(o):
    """The open edges of a mesh chained into loops (lists of vertex positions)"""
    bm = bmesh.new()
    bm.from_mesh(o.data)
    edges = [e for e in bm.edges if e.is_boundary]
    neighbours = {}
    for e in edges:
        a, b = e.verts
        neighbours.setdefault(a.index, []).append(b.index)
        neighbours.setdefault(b.index, []).append(a.index)
    positions = {v.index: v.co.copy() for v in bm.verts}
    bm.free()
    seen = set()
    loops = []
    for start in neighbours:
        if start in seen:
            continue
        loop = [start]
        seen.add(start)
        prev, current = None, start
        while True:
            options = [n for n in neighbours[current] if n != prev and n not in seen]
            if not options:
                break
            prev, current = current, options[0]
            loop.append(current)
            seen.add(current)
        if len(loop) > 4:
            loops.append([positions[i] for i in loop])
    return loops


# --- Fur ---

def clumps(name, surface_object, count, seed, place, direction, length, radius, material_index, sides=5):
    """Clumps of fur: thin curved cones on a surface. place(point, normal) -> weight (0: none there);
    direction(point, normal, rnd) -> where it points; length(point, rnd) -> metres; material_index(point) -> slot"""
    rnd = random.Random(seed)
    mesh = surface_object.data
    mesh.calc_loop_triangles()
    tris, weights = [], []
    for t in mesh.loop_triangles:
        w = place(Vector(t.center), Vector(t.normal)) * t.area
        if w > 0:
            tris.append(t)
            weights.append(w)
    if not tris:
        return None
    cumulative = list(itertools.accumulate(weights))
    total = cumulative[-1]
    bm = bmesh.new()
    for _ in range(count):
        t = tris[min(bisect.bisect(cumulative, rnd.random() * total), len(tris) - 1)]
        a, b = rnd.random(), rnd.random()
        if a + b > 1:
            a, b = 1 - a, 1 - b
        v0, v1, v2 = (mesh.vertices[i].co for i in t.vertices)
        p = v0 + (v1 - v0) * a + (v2 - v0) * b
        n = Vector(t.normal)
        d = direction(p, n, rnd).normalized()
        L = length(p, rnd)
        R = radius * (0.7 + 0.6 * rnd.random())
        frame = frame_from(d, n if abs(n.dot(d)) < 0.95 else X)
        side, up = frame.col[0], frame.col[1]
        curl = (n - d * n.dot(d))
        curl = (curl.normalized() if curl.length > 1e-6 else up) * (-0.12 * L) + side * ((rnd.random() - 0.5) * 0.15 * L)
        twist = rnd.random() * 2 * math.pi
        base = p - n * R * 0.6
        ring0, ring1, ring2 = [], [], []
        for s in range(sides):
            angle = twist + 2 * math.pi * s / sides
            off = side * math.cos(angle) + up * math.sin(angle)
            ring0.append(bm.verts.new(base + off * R))
            ring1.append(bm.verts.new(base + d * L * 0.4 + off * R * 0.75 + curl * 0.3))
            ring2.append(bm.verts.new(base + d * L * 0.75 + off * R * 0.38 + curl * 0.75))
        tip = bm.verts.new(base + d * L + curl * 1.2)
        index = material_index(p)
        faces = []
        for s in range(sides):
            k = (s + 1) % sides
            faces.append(bm.faces.new((ring0[s], ring0[k], ring1[k], ring1[s])))
            faces.append(bm.faces.new((ring1[s], ring1[k], ring2[k], ring2[s])))
            faces.append(bm.faces.new((ring2[s], ring2[k], tip)))
        for f in faces:
            f.material_index = index
            f.smooth = True
    return from_bmesh(name, bm)


# --- The body ---

ARM_Z = 1.28
HIP = (0.105, 0.0, 0.82)
KNEE = (0.125, -0.012, 0.47)
ANKLE = (0.145, 0.01, 0.11)


def make_body():
    nodes, edges = [], []

    def node(p, rx, ry=None):
        nodes.append((p, rx, ry if ry is not None else rx))
        return len(nodes) - 1

    def chain(*ids):
        for a, b in zip(ids, ids[1:]):
            edges.append((a, b))

    K = 1.18  # The skin's radii shrink under the subdivision
    pelvis = node((0, 0.01, 0.86), 0.17 * K, 0.135 * K)
    waist = node((0, 0.0, 1.00), 0.155 * K, 0.115 * K)
    chest = node((0, 0.0, 1.14), 0.18 * K, 0.13 * K)
    upper = node((0, 0.0, 1.24), 0.185 * K, 0.125 * K)
    base = node((0, 0.0, 1.31), 0.15 * K, 0.105 * K)
    neck = node((0, -0.005, 1.40), 0.07 * K, 0.07 * K)
    neck_top = node((0, -0.01, 1.49), 0.065 * K, 0.065 * K)
    chain(pelvis, waist, chest, upper, base, neck, neck_top)
    for s in (1, -1):
        shoulder = node((s * 0.16, 0, ARM_Z + 0.01), 0.07 * K, 0.066 * K)
        edges.append((upper, shoulder))
        upper_arm = node((s * 0.24, 0, ARM_Z), 0.064 * K)
        mid = node((s * 0.34, 0, ARM_Z), 0.058 * K)
        elbow = node((s * 0.45, 0, ARM_Z), 0.05 * K)
        forearm = node((s * 0.57, 0, ARM_Z), 0.047 * K)
        wrist = node((s * 0.685, 0, ARM_Z), 0.036 * K)
        palm = node((s * 0.76, -0.005, ARM_Z), 0.05 * K, 0.026 * K)
        knuckles = node((s * 0.825, -0.005, ARM_Z), 0.055 * K, 0.024 * K)
        chain(shoulder, upper_arm, mid, elbow, forearm, wrist, palm, knuckles)
        for fy, fl in ((-0.036, 0.075), (-0.012, 0.09), (0.012, 0.088), (0.036, 0.072)):
            f1 = node((s * (0.845 + fl * 0.45), fy * 1.08, ARM_Z - 0.003), 0.017 * K, 0.014 * K)
            f2 = node((s * (0.845 + fl), fy * 1.15, ARM_Z - 0.012), 0.012 * K, 0.010 * K)
            chain(knuckles, f1, f2)
        t1 = node((s * 0.79, -0.055, ARM_Z - 0.008), 0.017 * K, 0.015 * K)
        t2 = node((s * 0.835, -0.088, ARM_Z - 0.014), 0.012 * K)
        chain(palm, t1, t2)
        hip = node((s * HIP[0], HIP[1], HIP[2]), 0.1 * K, 0.098 * K)
        edges.append((pelvis, hip))
        thigh = node((s * 0.115, -0.006, 0.65), 0.088 * K)
        knee = node((s * KNEE[0], KNEE[1], KNEE[2]), 0.064 * K)
        calf = node((s * 0.135, 0.0, 0.32), 0.056 * K)
        ankle = node((s * ANKLE[0], ANKLE[1], ANKLE[2]), 0.042 * K)
        heel = node((s * 0.145, 0.03, 0.05), 0.046 * K)
        ball = node((s * 0.145, -0.075, 0.04), 0.058 * K, 0.034 * K)
        chain(hip, thigh, knee, calf, ankle, heel, ball)
        for tx in (-0.032, -0.011, 0.011, 0.032):
            t1 = node((s * 0.145 + tx, -0.13, 0.032), 0.02 * K, 0.019 * K)
            t2 = node((s * 0.145 + tx * 1.08, -0.162, 0.024), 0.014 * K, 0.012 * K)
            chain(ball, t1, t2)
    return skin_mesh('Body', nodes, edges, pelvis)


TAIL = [((0.0, 0.10, 0.80), 0.055), ((-0.05, 0.25, 0.70), 0.11), ((-0.18, 0.36, 0.58), 0.17), ((-0.38, 0.41, 0.53), 0.2),
        ((-0.60, 0.39, 0.59), 0.195), ((-0.80, 0.33, 0.72), 0.165), ((-0.95, 0.27, 0.87), 0.12), ((-1.04, 0.23, 0.98), 0.06),
        ((-1.08, 0.21, 1.03), 0.015)]


def tail_param(p):
    """Where a point is along the tail (0 base .. 1 tip) and the tail's direction there"""
    best = (1e9, 0.0, Y)
    chain = [Vector(c) for c, _ in TAIL]
    for i in range(len(chain) - 1):
        a, b = chain[i], chain[i + 1]
        ab = b - a
        s = max(0.0, min(1.0, (p - a).dot(ab) / ab.length_squared))
        d = (a + ab * s - p).length
        if d < best[0]:
            best = (d, (i + s) / (len(chain) - 1), ab.normalized())
    return best[1], best[2]


def make_tail():
    nodes = [(c, r * 1.12, r * 1.04) for c, r in TAIL]
    tail = skin_mesh('Tail', nodes, [(i, i + 1) for i in range(len(nodes) - 1)], 0, levels=3, branch=0.0)
    for v in tail.data.vertices:
        t, axis = tail_param(v.co)
        q = v.co * 20.0
        q = q - axis * axis.dot(q) * 0.85
        v.co += v.normal * (0.02 * noise.noise(q)) * min(1.0, t * 5)
    return tail


# --- The head ---

HEAD_CENTER = Vector((0.0, -0.015, 1.60))
HEAD_SCALE = Vector((0.112, 0.122, 0.112))


def head_local(p):
    return Vector(((p.x - HEAD_CENTER.x) / HEAD_SCALE.x, (p.y - HEAD_CENTER.y) / HEAD_SCALE.y, (p.z - HEAD_CENTER.z) / HEAD_SCALE.z))


def make_head(M):
    bm = bmesh.new()
    bmesh.ops.create_uvsphere(bm, u_segments=128, v_segments=80, radius=1.0)
    bm.verts.ensure_lookup_table()
    original = [v.co.copy() for v in bm.verts]
    snout_weight = []
    for v in bm.verts:
        p = original[v.index]
        front = max(0.0, -p.y)
        # The muzzle: drawn forward from the lower front, narrowing to the nose
        w = (front ** 2.4) * math.exp(-((p.z + 0.32) / 0.5) ** 2) * math.exp(-(p.x / 0.72) ** 2)
        snout_weight.append(w)
        x = p.x * (1 - 0.42 * w)
        z = p.z * (1 - 0.5 * w) - 0.3 * w
        y = p.y - 0.75 * w
        # The muzzle's top (the bridge) slopes up to the brow
        bridge = max(0.0, front - 0.3) * max(0.0, p.z + 0.2) * math.exp(-(p.x / 0.5) ** 2)
        y -= 0.25 * bridge
        # Cheeks: full and low on the sides; the jaw tucked in under them
        cheek = max(0.0, abs(p.x) - 0.45) * max(0.0, 0.25 - p.z) * max(0.0, 0.8 - abs(p.y + 0.15))
        x += math.copysign(1.0, p.x) * 1.1 * cheek
        z -= 0.5 * cheek
        # A broad skull: flatter on top, longer at the back, the brow over the eyes
        if p.z > 0:
            z *= 0.9
            x *= 1.04
        y += 0.15 * max(0.0, p.y)
        brow = max(0.0, front - 0.45) * math.exp(-((p.z - 0.32) / 0.18) ** 2) * math.exp(-((abs(p.x) - 0.42) / 0.22) ** 2)
        y -= 0.12 * brow
        v.co = Vector((x, y, z))
    regions = []
    for f in bm.faces:
        c = sum((original[v.index] for v in f.verts), Vector()) / len(f.verts)
        w = sum(snout_weight[v.index] for v in f.verts) / len(f.verts)
        front = -c.y
        r = 'FurOrange'
        if c.z < -0.3 and front > -0.35:
            r = 'FurWhite'                                   # Chin and throat
        if abs(c.x) > 0.42 and c.z < 0.02 and c.y < 0.3:
            r = 'FurWhite'                                   # Cheeks, from just under the eyes
        if w > 0.12 and not (c.z > -0.14 + 0.25 * max(0.0, 0.5 - w) and abs(c.x) < 0.26):
            r = 'FurWhite'                                   # The muzzle's sides and underside
        if w > 0.85 and c.z > -0.2 and abs(c.x) < 0.3:
            r = 'FurDark'                                    # Darker towards the nose
        regions.append(r)
    head = from_bmesh('Head', bm)
    names = ['FurOrange', 'FurWhite', 'FurDark']
    set_materials(head, names, M)
    for poly, r in zip(head.data.polygons, regions):
        poly.material_index = names.index(r)
    smooth(head)
    head.location = HEAD_CENTER
    head.scale = HEAD_SCALE
    bake_transform(head)
    return head


def head_surface_point(surface, direction_local):
    """Where a direction from the head's centre (in its unit sphere's terms) meets the head"""
    d = Vector((direction_local[0] * HEAD_SCALE.x, direction_local[1] * HEAD_SCALE.y, direction_local[2] * HEAD_SCALE.z)).normalized()
    origin = HEAD_CENTER + d * 0.6
    loc, normal = surface.towards_axis(origin, HEAD_CENTER)
    return loc, normal


def make_face(head, M):
    """Nose, eyes (with their dark rims), mouth line, ears"""
    surface = Surface(head)
    parts = []
    # Nose: the frontmost point of the muzzle
    tip = min((v.co for v in head.data.vertices), key=lambda c: c.y)
    nose = ellipsoid('Nose', tip + Vector((0, 0.004, 0.006)), (0.024, 0.02, 0.017), u=24, v=12)
    set_materials(nose, ['Nose'], M)
    smooth(nose)
    parts.append(nose)
    for s, side in ((1, 'L'), (-1, 'R')):
        loc, normal = head_surface_point(surface, (s * 0.46, -0.84, 0.28))
        forward = (normal + Vector((0, -1.3, 0.1))).normalized()
        frame = frame_from(forward, Z)
        tilt = Matrix.Rotation(math.radians(-s * 18), 3, frame.col[2])
        rot = tilt @ frame
        rim = ellipsoid('EyeRim.' + side, loc - normal * 0.003, (0.027, 0.0155, 0.012), rot, 24, 12)
        set_materials(rim, ['EyeRim'], M)
        eye = ellipsoid('Eye.' + side, loc + forward * 0.0015, (0.022, 0.0125, 0.011), rot, 24, 12)
        set_materials(eye, ['Eye'], M)
        pupil = ellipsoid('Pupil.' + side, loc + forward * 0.0085 + frame.col[0] * (-s * 0.002), (0.0075, 0.0095, 0.004), rot, 16, 8)
        set_materials(pupil, ['Pupil'], M)
        for o in (rim, eye, pupil):
            smooth(o)
        parts += [rim, eye, pupil]
        # Mouth: a dark line from under the nose back along the muzzle's lower side
        points = []
        for k in range(9):
            t = k / 8.0
            local = (s * (0.06 + 0.34 * t), -1.6 + 1.05 * t, -0.62 + 0.05 * t)
            loc_m, n_m = head_surface_point(surface, local)
            if loc_m is not None:
                points.append((loc_m, n_m))
        if len(points) > 3:
            mouth = ribbon('Mouth.' + side, [p for p, _ in points], [n for _, n in points], 0.004, lift=0.001)
            set_materials(mouth, ['Nose'], M)
            parts.append(mouth)
    return parts


def make_ear(side, s, M):
    """A tall cupped ear: orange outside with a dark rim and tip, white inside; returns (ear, inner)"""
    height, half_width, depth = 0.25, 0.09, 0.045
    bm = bmesh.new()
    rings = []
    steps, around = 14, 16
    for i in range(steps + 1):
        t = i / steps
        w = half_width * (1 - t) ** 0.85 * (1 + 0.25 * math.sin(math.pi * t))
        dpt = depth * (1 - t) ** 0.7
        ring = []
        for j in range(around):
            a = 2 * math.pi * j / around
            x = w * math.cos(a)
            y = dpt * math.sin(a)
            if y < 0:
                y *= 0.25       # The front is cupped: nearly flat, the hollow is the inner part's
            ring.append(bm.verts.new((x, y, t * height)))
        rings.append(ring)
    tip = bm.verts.new((0, 0.002, height * 1.03))
    for i in range(steps):
        for j in range(around):
            k = (j + 1) % around
            bm.faces.new((rings[i][j], rings[i][k], rings[i + 1][k], rings[i + 1][j]))
    for j in range(around):
        bm.faces.new((rings[steps][j], rings[steps][(j + 1) % around], tip))
    bm.faces.new(list(reversed(rings[0])))
    ear = from_bmesh('Ear.' + side, bm)
    names = ['FurOrange', 'FurDark']
    set_materials(ear, names, M)
    for poly in ear.data.polygons:
        c = poly.center
        edge = abs(c.x) / max(half_width * max(0.0, 1 - c.z / height) ** 0.85, 1e-4)
        dark = c.z > height * 0.72 or (edge > 0.82 and c.y < 0.004) or (c.y > 0.0 and c.z > height * 0.55)
        poly.material_index = 1 if dark else 0
    smooth(ear)
    inner = ellipsoid('EarInner.' + side, (0, -0.006, height * 0.38), (half_width * 0.7, 0.008, height * 0.4), u=16, v=10)
    set_materials(inner, ['FurWhite'], M)
    smooth(inner)
    # Placed on the skull: splayed out, tipped back a little
    base = HEAD_CENTER + Vector((s * 0.085, 0.015, 0.075))
    rotation = Matrix.Rotation(math.radians(s * 30), 3, 'Y') @ Matrix.Rotation(math.radians(-10), 3, 'X') @ Matrix.Rotation(math.radians(s * 12), 3, 'Z')
    for o in (ear, inner):
        o.data.transform(rotation.to_4x4())
        o.data.transform(Matrix.Translation(base))
    return ear, inner, base, rotation


def make_head_fur(head, ears, M):
    """Cheek ruffs, chin and throat fluff, a few tufts on the crown, tufts inside the ears"""
    names = ['FurOrange', 'FurWhite']
    pieces = []

    def cheek_place(p, n):
        l = head_local(p)
        if abs(l.x) > 0.5 and -0.85 < l.z < 0.05 and -0.6 < l.y < 0.55:
            return 1.0
        if l.z < -0.55 and l.y > -0.9 and abs(l.x) < 0.7:
            return 0.6
        return 0.0

    def cheek_direction(p, n, rnd):
        l = head_local(p)
        out = Vector((math.copysign(1.0, l.x), 0.15, -0.55)) if abs(l.x) > 0.45 else Vector((0, 0.35, -1.0))
        return (out.normalized() * 0.8 + n * 0.4 + Vector((rnd.uniform(-0.2, 0.2), rnd.uniform(-0.1, 0.2), rnd.uniform(-0.2, 0.1)))).normalized()

    def cheek_length(p, rnd):
        l = head_local(p)
        return (0.04 + 0.045 * max(0.0, -l.z)) * rnd.uniform(0.7, 1.2)

    ruff = clumps('CheekRuff', head, 520, 11, cheek_place, cheek_direction, cheek_length, 0.016, lambda p: 1)
    if ruff:
        set_materials(ruff, names, M)
        pieces.append(ruff)

    def crown_place(p, n):
        l = head_local(p)
        return 1.0 if (l.y > 0.45 and -0.6 < l.z < 0.5) else 0.0

    crown = clumps('CrownFur', head, 120, 12, crown_place,
                   lambda p, n, rnd: (Vector((0, 0.5, -1.0)) + n * 0.5 + Vector((rnd.uniform(-0.3, 0.3), 0, 0))).normalized(),
                   lambda p, rnd: rnd.uniform(0.015, 0.03), 0.01, lambda p: 0)
    if crown:
        set_materials(crown, names, M)
        pieces.append(crown)
    for side, (ear, inner, base, rotation) in ears.items():
        up = rotation @ Z
        front = rotation @ Vector((0, -1, 0))

        def ear_place(p, n, base=base, up=up):
            h = (p - base).dot(up)
            return 1.0 if 0.0 < h < 0.14 and n.dot(front) > 0.2 else 0.0

        tufts = clumps('EarTufts.' + side, inner, 60, 13 if side == 'L' else 14, ear_place,
                       lambda p, n, rnd, up=up, front=front: (up + front * 0.25 + Vector((rnd.uniform(-0.15, 0.15), 0, 0))).normalized(),
                       lambda p, rnd: rnd.uniform(0.02, 0.04), 0.006, lambda p: 1)
        if tufts:
            set_materials(tufts, names, M)
            pieces.append(tufts)
    return pieces


# --- The armature ---

def bones_spec():
    spec = [
        ('Hips', (0, 0, 0.86), (0, 0, 0.98), None),
        ('Spine', (0, 0, 0.98), (0, 0, 1.13), 'Hips'),
        ('Chest', (0, 0, 1.13), (0, 0, 1.32), 'Spine'),
        ('Neck', (0, 0, 1.36), (0, -0.01, 1.47), 'Chest'),
        ('Head', (0, -0.01, 1.47), (0, -0.02, 1.72), 'Neck'),
    ]
    for side, s in (('L', 1), ('R', -1)):
        spec += [
            (f'Shoulder.{side}', (0.04 * s, 0, ARM_Z + 0.02), (0.17 * s, 0, ARM_Z), 'Chest'),
            (f'UpperArm.{side}', (0.17 * s, 0, ARM_Z), (0.45 * s, 0, ARM_Z), f'Shoulder.{side}'),
            (f'LowerArm.{side}', (0.45 * s, 0, ARM_Z), (0.685 * s, 0, ARM_Z), f'UpperArm.{side}'),
            (f'Hand.{side}', (0.685 * s, 0, ARM_Z), (0.94 * s, 0, ARM_Z), f'LowerArm.{side}'),
            (f'UpperLeg.{side}', (HIP[0] * s, HIP[1], HIP[2]), (KNEE[0] * s, KNEE[1], KNEE[2]), 'Hips'),
            (f'LowerLeg.{side}', (KNEE[0] * s, KNEE[1], KNEE[2]), (ANKLE[0] * s, ANKLE[1], ANKLE[2]), f'UpperLeg.{side}'),
            (f'Foot.{side}', (ANKLE[0] * s, ANKLE[1], ANKLE[2]), (0.145 * s, -0.15, 0.035), f'LowerLeg.{side}'),
            (f'Ear.{side}', tuple(HEAD_CENTER + Vector((s * 0.085, 0.015, 0.075))), tuple(HEAD_CENTER + Vector((s * 0.2, 0.05, 0.25))), 'Head'),
        ]
    # The tail: six bones along its chain
    points = [Vector(c) for c, _ in TAIL]
    lengths = [0.0]
    for a, b in zip(points, points[1:]):
        lengths.append(lengths[-1] + (b - a).length)

    def at(distance):
        for i in range(len(points) - 1):
            if lengths[i + 1] >= distance:
                return points[i].lerp(points[i + 1], (distance - lengths[i]) / (lengths[i + 1] - lengths[i]))
        return points[-1]

    parent = 'Hips'
    for i in range(6):
        spec.append((f'Tail.{i + 1}', tuple(at(lengths[-1] * i / 6)), tuple(at(lengths[-1] * (i + 1) / 6)), parent))
        parent = f'Tail.{i + 1}'
    return spec


def make_armature():
    data = bpy.data.armatures.new('HyperFoxRig')
    rig = link(bpy.data.objects.new('HyperFox', data))
    bpy.context.view_layer.objects.active = rig
    for o in bpy.context.view_layer.objects:
        o.select_set(False)
    rig.select_set(True)
    bpy.ops.object.mode_set(mode='EDIT')
    for name, head, tail, parent in bones_spec():
        b = data.edit_bones.new(name)
        b.head = head
        b.tail = tail
        if parent:
            b.parent = data.edit_bones[parent]
            b.use_connect = (Vector(head) - data.edit_bones[parent].tail).length < 1e-4
    bpy.ops.object.mode_set(mode='OBJECT')
    return rig


def auto_weights(rig, o):
    for other in bpy.context.view_layer.objects:
        other.select_set(False)
    o.select_set(True)
    rig.select_set(True)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.object.parent_set(type='ARMATURE_AUTO')
    for name in ('Ear.L', 'Ear.R'):
        g = o.vertex_groups.get(name)
        if g:
            o.vertex_groups.remove(g)
    normalize_weights(o)


def normalize_weights(o):
    for v in o.data.vertices:
        total = sum(g.weight for g in v.groups)
        if total > 0:
            for g in v.groups:
                g.weight /= total


class WeightSource:
    """The body's bone weights at any point: those of its nearest surface"""

    def __init__(self, o):
        self.bm = bmesh.new()
        self.bm.from_mesh(o.data)
        self.bm.faces.ensure_lookup_table()
        self.bvh = BVHTree.FromBMesh(self.bm)
        names = [g.name for g in o.vertex_groups]
        self.weights = [{names[g.group]: g.weight for g in v.groups} for v in o.data.vertices]

    def sample(self, p):
        loc, _, index, _ = self.bvh.find_nearest(Vector(p))
        face = self.bm.faces[index]
        acc, total = {}, 0.0
        for v in face.verts:
            w = 1.0 / ((v.co - loc).length + 1e-5)
            total += w
            for k, x in self.weights[v.index].items():
                acc[k] = acc.get(k, 0.0) + x * w
        return {k: x / total for k, x in acc.items()}


def assign_weights(o, weights_of):
    o.vertex_groups.clear()
    groups = {}
    for v in o.data.vertices:
        for name, w in weights_of(v.co).items():
            if w < 0.01:
                continue
            g = groups.get(name) or o.vertex_groups.new(name=name)
            groups[name] = g
            g.add([v.index], w, 'REPLACE')


def dominant_bones(o):
    names = [g.name for g in o.vertex_groups]
    out = []
    for v in o.data.vertices:
        best = max(v.groups, key=lambda g: g.weight, default=None)
        out.append(names[best.group] if best else '')
    return out


# --- Clothes ---

def vneck_half_width(z):
    return 0.015 + max(0.0, z - 1.16) * 0.5


def body_regions(body, M):
    """Materials of the body under the clothes: fur where it shows, the shirt's sleeves, trousers"""
    names = ['FurOrange', 'FurWhite', 'Shirt', 'Pants']
    set_materials(body, names, M)
    bones = dominant_bones(body)
    for poly in body.data.polygons:
        c = poly.center
        verts = [bones[i] for i in poly.vertices]
        tail = any(b.startswith('Tail') for b in verts) and c.y > 0.12
        arm = any(b.startswith(('UpperArm', 'LowerArm', 'Hand', 'Shoulder')) for b in verts) and abs(c.x) > 0.2
        if tail:
            t, _ = tail_param(c)
            r = 'FurWhite' if t > 0.74 else 'FurOrange'
        elif arm:
            r = 'FurWhite' if abs(c.x) > 0.675 else 'Shirt'
        elif c.z > 1.36:
            r = 'FurWhite' if c.y < -0.02 else 'FurOrange'
        elif c.z > 0.8:
            r = 'FurWhite' if (c.y < 0 and c.z > 1.18 and abs(c.x) < vneck_half_width(c.z) + 0.01) else 'Shirt'
        elif c.z > 0.285:
            r = 'Pants'
        else:
            r = 'FurWhite'
        poly.material_index = names.index(r)


def make_vest(body, M):
    """The vest's upper part, cut from the body's own surface (torso, not the arms, not the V of the neck nor the
    laced slit), moved out a little and given thickness; its edges get embroidered trims"""
    bones = dominant_bones(body)
    bm = bmesh.new()
    bm.from_mesh(body.data)
    bm.verts.ensure_lookup_table()
    remove = []
    for f in bm.faces:
        c = f.calc_center_median()
        armhole = 0.3 if c.z < 1.15 else 0.185 - 0.3 * (c.z - 1.15)
        torso = 0.86 <= c.z <= 1.37 and abs(c.x) < armhole and (c.y < 0.17 or c.z > 1.0)
        if torso and c.y < 0:
            if c.z > 1.16 and abs(c.x) < vneck_half_width(c.z) + 0.02:
                torso = False
            elif abs(c.x) < 0.014:
                torso = False
        if not torso:
            remove.append(f)
    bmesh.ops.delete(bm, geom=remove, context='FACES')
    bm.normal_update()
    for v in bm.verts:
        v.co += v.normal * 0.012
    vest = from_bmesh('Vest', bm)
    trims = []
    for loop in boundary_loops(vest):
        pts = smooth_polyline(loop, 6, True)
        if min(p.z for p in pts) > 0.83 and max(p.z for p in pts) < 0.93:
            continue  # Its bottom edge: under the belt
        pts = resample(pts, 0.008, True)
        # Leave out the stretches under the belt
        keep = [p for p in pts if not (0.84 < p.z < 0.95)]
        runs, run = [], []
        for p in pts:
            if 0.84 < p.z < 0.95:
                if len(run) > 3:
                    runs.append(run)
                run = []
            else:
                run.append(p)
        if len(run) > 3:
            runs.append(run)
        closed = len(keep) == len(pts)
        if closed:
            runs = [pts]
        surface = Surface(vest)
        for k, run in enumerate(runs):
            normals = []
            for p in run:
                loc, normal, _, _ = surface.bvh.find_nearest(p)
                normals.append(normal)
            trims.append(ribbon(f'VestTrim.{len(trims)}', run, normals, 0.028, lift=0.005, closed=closed))
    solidify(vest, 0.006, 1.0)
    box_uv(vest, 2.0)
    set_materials(vest, ['Leather'], M)
    smooth(vest)
    for t in trims:
        set_materials(t, ['Trim'], M)
    return vest, trims


def torso_point(surface, z, a, extra):
    """The body's surface at height z and angle a (0: the front, -Y; pi/2: +X), moved out by extra"""
    direction = Vector((math.sin(a), -math.cos(a), 0.0))
    loc, _ = surface.towards_axis(Vector((0, 0, z)) + direction * 0.6, (0, 0, z))
    if loc is None:
        loc = Vector((0, 0, z)) + direction * 0.15
    return loc + direction * extra


def section(surface, z, count, extra):
    return ring_section(surface, (0, 0, z), Z, 0.6, count, extra, axis_up=Vector((0, -1, 0)))


def make_skirt(body_surface, M):
    """The vest's skirt below the belt: three panels (front left, front right, back) with slits between them,
    flaring towards the hem; trims round each panel's edges but the top"""
    count = 96
    levels = [0.93, 0.89, 0.84, 0.78, 0.72, 0.67, 0.63]
    # Angles from the front (-Y), going round through +X: panels with slits at the front and the sides
    def angle_of(i):
        return 2 * math.pi * i / count
    panels = [(math.radians(3), math.radians(86)), (math.radians(94), math.radians(266)), (math.radians(274), math.radians(357))]
    pieces = []
    for p_index, (a0, a1) in enumerate(panels):
        steps = max(4, int((a1 - a0) / (2 * math.pi) * count))
        rings = []
        for z in levels:
            ring = []
            for k in range(steps + 1):
                a = a0 + (a1 - a0) * k / steps
                base = torso_point(body_surface, 0.93, a, 0.012)
                direction = Vector((math.sin(a), -math.cos(a), 0.0))
                drop = 0.93 - z
                fold = 0.006 * math.sin(a * 9 + p_index) * drop / 0.32
                flare = 0.004 + drop * 0.5 + fold
                ring.append(Vector((base.x, base.y, z)) + direction * flare)
            rings.append(ring)
        panel = loft(f'Skirt.{p_index}', rings, closed=False)
        # Trims: the hem and both sides
        hem = rings[-1]
        sides = [[ring[0] for ring in rings], [ring[-1] for ring in rings]]
        for k, run in enumerate([hem] + sides):
            if k > 0:
                run = [p for p in run if p.z < 0.89]
            run = resample(run, 0.008, False)
            normals = []
            for p in run:
                a = math.atan2(p.x, -p.y)
                normals.append(Vector((math.sin(a), -math.cos(a), 0.15)).normalized())
            trim = ribbon(f'SkirtTrim.{p_index}.{k}', run, normals, 0.03, lift=0.006)
            set_materials(trim, ['Trim'], M)
            pieces.append(trim)
        solidify(panel, 0.006, 1.0)
        box_uv(panel, 2.0)
        set_materials(panel, ['Leather'], M)
        smooth(panel)
        pieces.append(panel)
    return pieces


def make_belt(body_surface, M):
    count = 96
    pieces = []
    rings = [[p for p, _ in section(body_surface, z, count, 0.03)] for z in (0.97, 0.94, 0.91)]
    belt = loft('Belt', rings, closed=True)
    solidify(belt, 0.008, 1.0)
    box_uv(belt, 3.0)
    set_materials(belt, ['LeatherDark'], M)
    smooth(belt)
    pieces.append(belt)
    front = min(rings[1], key=lambda p: p.y)
    buckle_center = front + Vector((0, -0.012, 0))
    plate = box('BucklePlate', buckle_center + Vector((0, 0.004, 0)), (0.07, 0.008, 0.055))
    bevel(plate, 0.004, 2)
    set_materials(plate, ['LeatherDark'], M)
    frame = torus('Buckle', buckle_center + Vector((0, -0.004, 0)), Matrix.Rotation(math.radians(90), 3, 'X'), 0.026, 0.0045, 28, 8, (1.25, 1.0))
    set_materials(frame, ['Metal'], M)
    prong = box('BuckleProng', buckle_center + Vector((0.006, -0.008, 0)), (0.034, 0.004, 0.004))
    set_materials(prong, ['Metal'], M)
    pieces += [plate, frame, prong]
    # The pouches: on the front of each hip, hanging from the belt
    for s in (1, -1):
        a = math.radians(s * 42)
        anchor = torso_point(body_surface, 0.93, a, 0.024)
        out = Vector((math.sin(a), -math.cos(a), 0.0)).normalized()
        rot = frame_from(out, Z)  # Z out of the body
        width, height, depth = 0.14, 0.16, 0.065
        center = anchor + out * (depth * 0.5 + 0.05) + Vector((0, 0, -0.12))
        body = box('Pouch', Vector((0, 0, 0)), (width, height, depth))
        body.data.transform(Matrix.Translation(center) @ rot.to_4x4())
        bevel(body, 0.014, 3)
        box_uv(body, 3.0)
        set_materials(body, ['LeatherDark'], M)
        flap_center = center + out * (depth * 0.5 + 0.003) + Vector((0, 0, height * 0.22))
        flap = box('PouchFlap', Vector((0, 0, 0)), (width * 1.04, height * 0.55, 0.008))
        flap.data.transform(Matrix.Translation(flap_center) @ rot.to_4x4())
        bevel(flap, 0.003, 2)
        box_uv(flap, 3.0)
        set_materials(flap, ['Leather'], M)
        # Its trim along the flap's lower edge, a stud and a strap up to the belt
        lateral = Z.cross(out).normalized()
        lower = flap_center + Vector((0, 0, -height * 0.27)) + out * 0.006
        run = [lower + lateral * (width * 0.5 * (k / 10.0 - 0.5) * 2) for k in range(11)]
        trim = ribbon('PouchTrim', run, [out] * len(run), 0.022, lift=0.002)
        set_materials(trim, ['Trim'], M)
        stud = ellipsoid('PouchStud', lower + out * 0.006 + Vector((0, 0, 0.012)), (0.011, 0.011, 0.007), rot, 16, 8)
        set_materials(stud, ['Brass'], M)
        loop = box('PouchLoop', Vector((0, 0, 0)), (0.03, 0.07, 0.008))
        loop.data.transform(Matrix.Translation(anchor + out * 0.02 + Vector((0, 0, -0.02))) @ rot.to_4x4())
        bevel(loop, 0.002, 2)
        set_materials(loop, ['LeatherDark'], M)
        for o in (body, flap, stud, loop):
            smooth(o)
        pieces += [body, flap, trim, stud, loop]
    return pieces


def make_strap(body, M):
    """From the left shoulder across the chest to the right hip, with a ring high on it"""
    surface = Surface(body)
    start, end = Vector((0.13, -0.2, 1.36)), Vector((-0.19, -0.2, 0.93))
    points, normals = [], []
    for k in range(41):
        t = k / 40
        p = start.lerp(end, t)
        loc, normal = surface.towards_axis(Vector((p.x, -0.6, p.z)), Vector((p.x, 0.0, p.z)))
        if loc is not None:
            points.append(loc)
            normals.append(normal)
    pts = smooth_polyline(points, 3, False)
    strap = ribbon('Strap', pts, normals, 0.042, lift=0.024)
    box_uv(strap, 3.0)
    set_materials(strap, ['Leather'], M)
    pieces = [strap]
    k = int(len(pts) * 0.26)
    direction = (pts[k + 1] - pts[k - 1]).normalized()
    rot = frame_from(normals[k], direction)
    ring = torus('StrapRing', pts[k] + normals[k] * 0.034, rot, 0.026, 0.0045, 28, 8)
    set_materials(ring, ['Metal'], M)
    pieces.append(ring)
    for t in (0.55, 0.8):
        k = int(len(pts) * t)
        stud = ellipsoid('StrapStud', pts[k] + normals[k] * 0.03, (0.007, 0.007, 0.005), frame_from(normals[k]), 12, 6)
        set_materials(stud, ['Brass'], M)
        pieces.append(stud)
    return pieces


def make_collar(body_surface, M):
    rings = []
    for z, extra in ((1.34, 0.016), (1.38, 0.012), (1.42, 0.011), (1.46, 0.014)):
        ring = [p for p, _ in section(body_surface, z, 64, extra)]
        rings.append(ring)
    # Open at the front: drop the points within the gap
    gap = math.radians(32)
    keep = [i for i in range(64) if abs(math.atan2(rings[0][i].x, -rings[0][i].y)) > gap]
    order = sorted(keep, key=lambda i: math.atan2(rings[0][i].x, -rings[0][i].y) % (2 * math.pi))
    rings = [[ring[i] for i in order] for ring in rings]
    collar = loft('Collar', rings, closed=False)
    solidify(collar, 0.008, 1.0)
    box_uv(collar, 3.0)
    set_materials(collar, ['Shirt'], M)
    smooth(collar)
    return [collar]


def arm_band(surface, s, x0, x1, extra, name, mat, M, steps=4, taper=0.0):
    rings = []
    for k in range(steps + 1):
        x = (x0 + (x1 - x0) * k / steps) * s
        ring = ring_section(surface, (x, 0, ARM_Z), X, 0.3, 48, extra + taper * k / steps, axis_up=Z, outward=True)
        rings.append([p for p, _ in ring])
    band = loft(name, rings, closed=True)
    solidify(band, 0.006, 1.0)
    box_uv(band, 3.0)
    set_materials(band, [mat], M)
    smooth(band)
    return band, rings


def make_arm_gear(body_surface, M):
    pieces = []
    for s in (1, -1):
        # A trimmed band round the upper arm
        band, rings = arm_band(body_surface, s, 0.325, 0.365, 0.012, 'ArmBand', 'LeatherDark', M, 2)
        pieces.append(band)
        for ring in (rings[0], rings[-1]):
            normals = [(p - Vector((p.x, 0, ARM_Z))).normalized() for p in ring]
            trim = ribbon('ArmBandTrim', ring, normals, 0.014, lift=0.008, closed=True)
            set_materials(trim, ['Trim'], M)
            pieces.append(trim)
        # Bracers on the forearms: trims at both ends, two straps with buckles
        bracer, rings = arm_band(body_surface, s, 0.49, 0.675, 0.014, 'Bracer', 'LeatherLight', M, 6, taper=0.004)
        pieces.append(bracer)
        for ring in (rings[0], rings[-1]):
            normals = [(p - Vector((p.x, 0, ARM_Z))).normalized() for p in ring]
            trim = ribbon('BracerTrim', ring, normals, 0.022, lift=0.007, closed=True)
            set_materials(trim, ['Trim'], M)
            pieces.append(trim)
        for x in (0.54, 0.625):
            ring = [p for p, _ in ring_section(body_surface, (x * s, 0, ARM_Z), X, 0.3, 48, 0.024, axis_up=Z, outward=True)]
            normals = [(p - Vector((p.x, 0, ARM_Z))).normalized() for p in ring]
            strap = ribbon('BracerStrap', ring, normals, 0.012, lift=0.0, closed=True)
            set_materials(strap, ['LeatherDark'], M)
            top = max(ring, key=lambda p: p.z)
            buckle = torus('BracerBuckle', top + Vector((0, 0, 0.004)), Matrix.Identity(3), 0.011, 0.0025, 16, 6, (0.8, 1.2))
            set_materials(buckle, ['Metal'], M)
            pieces += [strap, buckle]
    return pieces


def make_legwear(body_surface, M):
    """Baggy trousers down to the knees and dark wraps from there to the fur of the shins"""
    pieces = []
    for s in (1, -1):
        rings = []
        for z, extra in ((0.80, 0.02), (0.72, 0.03), (0.64, 0.036), (0.56, 0.04), (0.49, 0.042), (0.44, 0.034), (0.41, 0.02)):
            t = (0.82 - z) / (0.82 - 0.47)
            center = Vector(HIP).lerp(Vector(KNEE), min(1.0, t)) if z > 0.47 else Vector(KNEE).lerp(Vector(ANKLE), (0.47 - z) / 0.36)
            center = Vector((center.x * s, center.y, z))
            ring = ring_section(body_surface, center, Z, 0.25, 48, 0.0, axis_up=Vector((0, -1, 0)), outward=True)
            points = []
            for i, (p, d) in enumerate(ring):
                fold = 0.007 * math.sin(i / 48 * 2 * math.pi * 5 + z * 40)
                points.append(p + d * (extra + fold))
            rings.append(points)
        pants = loft('Pants', rings, closed=True)
        solidify(pants, 0.005, 1.0)
        box_uv(pants, 3.0)
        set_materials(pants, ['Pants'], M)
        smooth(pants)
        pieces.append(pants)
        rings = []
        for z, extra in ((0.455, 0.016), (0.42, 0.02), (0.38, 0.019), (0.34, 0.018), (0.30, 0.016), (0.27, 0.012)):
            c = Vector(KNEE).lerp(Vector(ANKLE), (0.47 - z) / 0.36)
            ring = ring_section(body_surface, (c.x * s, c.y, z), Z, 0.25, 48, extra, axis_up=Vector((0, -1, 0)), outward=True)
            rings.append([p for p, _ in ring])
        wraps = loft('Wraps', rings, closed=True, uv_scale=1.0)
        solidify(wraps, 0.005, 1.0)
        set_materials(wraps, ['Wraps'], M)
        smooth(wraps)
        pieces.append(wraps)
    return pieces


def make_body_fur(body, M):
    """Fluff where fur meets clothes: chest, wrists, the tops of the white shins; claws on fingers and toes"""
    names = ['FurOrange', 'FurWhite', 'Claw']
    pieces = []

    def chest_place(p, n):
        return 1.0 if (p.y < -0.02 and 1.2 < p.z < 1.45 and abs(p.x) < vneck_half_width(p.z) * 0.9) else 0.0

    chest = clumps('ChestFur', body, 160, 21, chest_place,
                   lambda p, n, rnd: (Vector((0, -0.3, -1.0)) + n * 0.6 + Vector((rnd.uniform(-0.3, 0.3), 0, 0))).normalized(),
                   lambda p, rnd: rnd.uniform(0.03, 0.05), 0.009, lambda p: 1)

    def wrist_place(p, n):
        return 1.0 if 0.672 < abs(p.x) < 0.705 else 0.0

    wrists = clumps('WristFur', body, 180, 22, wrist_place,
                    lambda p, n, rnd: (Vector((math.copysign(1.0, p.x), 0, 0)) * 0.7 + n * 0.6 + Vector((0, rnd.uniform(-0.2, 0.2), rnd.uniform(-0.2, 0.2)))).normalized(),
                    lambda p, rnd: rnd.uniform(0.025, 0.04), 0.008, lambda p: 1)

    def shin_place(p, n):
        return 1.0 if 0.2 < p.z < 0.285 and abs(p.x) > 0.05 else 0.0

    shins = clumps('ShinFur', body, 240, 23, shin_place,
                   lambda p, n, rnd: (Vector((0, 0, -1.0)) * 0.6 + n * 0.7 + Vector((rnd.uniform(-0.2, 0.2), rnd.uniform(-0.2, 0.2), 0))).normalized(),
                   lambda p, rnd: rnd.uniform(0.03, 0.05), 0.01, lambda p: 1)

    def tip_place(p, n):
        return 0.0

    for o in (chest, wrists, shins):
        if o:
            set_materials(o, names, M)
            pieces.append(o)
    # Claws: at the ends of the fingers and toes (the extreme points of their skin tubes)
    bm = bmesh.new()
    tips = []
    for s in (1, -1):
        for fy in (-0.036, -0.012, 0.012, 0.036):
            tips.append((Vector((s * 0.935, fy * 1.15, ARM_Z - 0.012)), Vector((s, 0, -0.35)).normalized(), 0.022))
        tips.append((Vector((s * 0.835, -0.095, ARM_Z - 0.014)), Vector((s * 0.4, -1, -0.3)).normalized(), 0.018))
        for tx in (-0.032, -0.011, 0.011, 0.032):
            tips.append((Vector((s * 0.145 + tx * 1.08, -0.172, 0.02)), Vector((0, -1, -0.5)).normalized(), 0.02))
    surface = Surface(body)
    for p, d, L in tips:
        loc, normal, _, _ = surface.bvh.find_nearest(p + d * 0.03)
        base = loc - d * 0.004
        frame = frame_from(d)
        ring = []
        for k in range(6):
            a = 2 * math.pi * k / 6
            ring.append(bm.verts.new(base + (frame.col[0] * math.cos(a) + frame.col[1] * math.sin(a)) * 0.0045))
        tip = bm.verts.new(base + d * L + frame.col[1] * -0.004)
        for k in range(6):
            f = bm.faces.new((ring[k], ring[(k + 1) % 6], tip))
            f.material_index = 2
            f.smooth = True
    claws = from_bmesh('Claws', bm)
    set_materials(claws, names, M)
    pieces.append(claws)
    return pieces


def make_tail_fur(tail, M):
    names = ['FurOrange', 'FurWhite']

    def place(p, n):
        t, _ = tail_param(p)
        return 0.0 if t < 0.06 else 1.0

    def direction(p, n, rnd):
        t, axis = tail_param(p)
        lean = 0.7 + 0.25 * t
        return (axis * lean + n * (1.0 - lean) + Vector((rnd.uniform(-0.15, 0.15), rnd.uniform(-0.15, 0.15), rnd.uniform(-0.15, 0.15)))).normalized()

    def length(p, rnd):
        t, _ = tail_param(p)
        return (0.07 + 0.08 * math.sin(math.pi * min(1.0, t * 1.1))) * rnd.uniform(0.75, 1.25)

    fur = clumps('TailFur', tail, 2400, 31, place, direction, length, 0.032, lambda p: 1 if tail_param(p)[0] > 0.72 else 0)
    set_materials(fur, names, M)
    return fur


# --- Poses and clips ---

class Poser:
    """Armature space poses from rotations and IK targets; keyframes them as each bone's local (basis) transform"""

    def __init__(self, rig):
        self.rig = rig
        self.bones = []

        def visit(b):
            self.bones.append(b)
            for c in b.children:
                visit(c)

        for b in rig.data.bones:
            if b.parent is None:
                visit(b)
        self.rest = {b.name: b.matrix_local.copy() for b in rig.data.bones}
        self.thigh = (Vector(KNEE) - Vector(HIP)).length
        self.shin = (Vector(ANKLE) - Vector(KNEE)).length

    def turn(self, name, rotations):
        """Rotations about the armature's axes (as the bone is at rest), in the bone's own terms"""
        rest = self.rest[name].to_3x3()
        q = Quaternion()
        for axis, degrees in rotations:
            q = (rest.inverted() @ Matrix.Rotation(math.radians(degrees), 3, Vector(axis)) @ rest).to_quaternion() @ q
        return q

    @staticmethod
    def aim(matrix, head, direction):
        """matrix turned (least rotation) so its Y points along direction, moved to head"""
        rotation = matrix.to_3x3()
        q = rotation.col[1].normalized().rotation_difference(direction.normalized())
        return Matrix.Translation(head) @ (q.to_matrix() @ rotation).to_4x4()

    def solve(self, spec):
        """spec: 'hips': (offset, yaw, roll, pitch) degrees; bone name -> [(axis, degrees)]; 'legs': side ->
        (ankle target, foot pitch in degrees (toe up), pole). Returns armature space matrices."""
        pose = {}
        offset, yaw, roll, pitch = spec.get('hips', (Vector(), 0.0, 0.0, 0.0))
        for b in self.bones:
            rest = self.rest[b.name]
            if b.parent:
                relative = self.rest[b.parent.name].inverted() @ rest
                parent = pose[b.parent.name]
            else:
                relative = rest
                parent = Matrix.Identity(4)
            if b.name == 'Hips':
                turn = (Matrix.Rotation(math.radians(yaw), 3, 'Z') @ Matrix.Rotation(math.radians(roll), 3, 'Y')
                        @ Matrix.Rotation(math.radians(pitch), 3, 'X'))
                pose[b.name] = Matrix.Translation(rest.translation + offset) @ (turn @ rest.to_3x3()).to_4x4()
                continue
            basis = self.turn(b.name, spec.get(b.name, [])).to_matrix().to_4x4()
            matrix = parent @ relative @ basis
            side = b.name[-1]
            legs = spec.get('legs', {})
            if side in legs and b.name.startswith(('UpperLeg', 'LowerLeg', 'Foot')):
                target, foot_pitch, pole = legs[side]
                if b.name.startswith('UpperLeg'):
                    hip = (parent @ relative).translation
                    to = target - hip
                    d = min(max(to.length, 1e-3), self.thigh + self.shin - 1e-4)
                    u = to.normalized()
                    cos_a = (self.thigh ** 2 + d * d - self.shin ** 2) / (2 * self.thigh * d)
                    sin_a = math.sqrt(max(0.0, 1 - cos_a * cos_a))
                    w = (pole - u * pole.dot(u)).normalized()
                    knee = hip + u * self.thigh * cos_a + w * self.thigh * sin_a
                    matrix = self.aim(parent @ relative, hip, knee - hip)
                    pose['_knee' + side] = knee
                    pose['_ankle' + side] = hip + u * d
                elif b.name.startswith('LowerLeg'):
                    head = (parent @ relative).translation
                    matrix = self.aim(parent @ relative, head, pose['_ankle' + side] - head)
                else:
                    head = (parent @ relative).translation
                    hips_yaw = Matrix.Rotation(math.radians(yaw), 3, 'Z')
                    rotation = hips_yaw @ Matrix.Rotation(math.radians(-foot_pitch), 3, 'X') @ rest.to_3x3()
                    matrix = Matrix.Translation(head) @ rotation.to_4x4()
            pose[b.name] = matrix
        return pose

    def key(self, pose, frame):
        for b in self.bones:
            pb = self.rig.pose.bones[b.name]
            if b.parent:
                relative = self.rest[b.parent.name].inverted() @ self.rest[b.name]
                basis = relative.inverted() @ pose[b.parent.name].inverted() @ pose[b.name]
            else:
                basis = self.rest[b.name].inverted() @ pose[b.name]
            loc, rot, _ = basis.decompose()
            pb.rotation_mode = 'QUATERNION'
            pb.location = loc
            pb.rotation_quaternion = rot
            pb.keyframe_insert('location', frame=frame)
            pb.keyframe_insert('rotation_quaternion', frame=frame)


def smoothstep(x):
    x = max(0.0, min(1.0, x))
    return x * x * (3 - 2 * x)


def bump(t, center, width):
    """0 outside center +- width, a smooth hill inside (for twitches)"""
    x = (t - center) / width
    return 0.0 if abs(x) >= 1 else (1 - x * x) ** 3


def arms(swing_l, swing_r, bend_l, bend_r, down=74.0, out=0.0):
    """Arms down from the T pose (about the forward axis), then swung (about the side axis: + backwards); elbows
    bent forwards"""
    return {
        'UpperArm.L': [(Y, down - out), (X, swing_l)],
        'UpperArm.R': [(Y, -(down - out)), (X, swing_r)],
        'LowerArm.L': [(Z, -bend_l)],
        'LowerArm.R': [(Z, bend_r)],
        'Hand.L': [(Z, -6.0), (X, 4.0)],
        'Hand.R': [(Z, 6.0), (X, 4.0)],
    }


def tail_wave(t, side_degrees, lift_degrees, lag=0.07, base_yaw=-28.0, base_lift=8.0):
    spec = {}
    for i in range(1, 7):
        swing = side_degrees * (0.45 + 0.18 * i) * math.sin(2 * math.pi * (t - lag * i))
        bob = lift_degrees * math.sin(2 * math.pi * (2 * t - lag * i))
        rotations = [(Z, swing), (X, -bob)]
        if i == 1:
            rotations = [(Z, base_yaw), (X, -base_lift)] + rotations
        spec[f'Tail.{i}'] = rotations
    return spec


def foot_place(x, y, roll):
    """The ankle for a foot whose flat sole would sit at (x, y) on the ground, rolled by roll degrees: toe up (+,
    about the heel) or heel up (-, about the ball)"""
    ankle = Vector((x, y + ANKLE[1], ANKLE[2]))
    if roll > 0:
        pivot = Vector((x, y + 0.035, 0.0))
        angle = -math.radians(roll)
    else:
        pivot = Vector((x, y - 0.085, 0.0))
        angle = -math.radians(roll)
    return pivot + Matrix.Rotation(angle, 3, 'X') @ (ankle - pivot)


def walk_pose(t):
    """t in 0..1 of the cycle; the left foot strikes at 0, the right at 0.5"""
    duty = 0.62
    stride = WALK_SPEED * WALK_CYCLE * duty  # How far the body passes over a planted foot
    front, back = -0.26, -0.26 + stride
    legs = {}
    for side, s, phase in (('L', 1, 0.0), ('R', -1, 0.5)):
        p = (t - phase) % 1.0
        x = s * 0.118
        if p < duty:
            k = p / duty
            y = front + (back - front) * k
            if k < 0.12:
                roll = 14.0 * (1 - smoothstep(k / 0.12))
            elif k > 0.62:
                roll = -38.0 * smoothstep((k - 0.62) / 0.38)
            else:
                roll = 0.0
            ankle = foot_place(x, y, roll)
        else:
            k = (p - duty) / (1 - duty)
            e = 0.5 - 0.5 * math.cos(math.pi * k)
            y = back + (front - back) * e
            if k < 0.35:
                roll = -38.0 + 38.0 * smoothstep(k / 0.35) - 10.0 * math.sin(math.pi * k / 0.35)
            else:
                roll = 14.0 * smoothstep((k - 0.35) / 0.65)
            ankle = foot_place(x, y, roll)
            ankle.z += 0.085 * math.sin(math.pi * min(1.0, k * 1.15)) ** 1.2
        legs[side] = (ankle, roll, Vector((0, -1, 0.05)))
    cos2 = math.cos(4 * math.pi * t)
    hips_yaw = -6.0 * math.cos(2 * math.pi * t)
    offset = Vector((0.018 * math.sin(2 * math.pi * t), 0.0, -0.032 - 0.014 * cos2))
    spec = {
        'hips': (offset, hips_yaw, -2.5 * math.sin(2 * math.pi * t), 3.0),
        'legs': legs,
        'Spine': [(X, 3.0), (Z, 5.0 * math.cos(2 * math.pi * t))],
        'Chest': [(X, 2.0 + 1.0 * cos2), (Z, 6.0 * math.cos(2 * math.pi * t)), (Y, 1.5 * math.sin(2 * math.pi * t))],
        'Neck': [(Z, -2.5 * math.cos(2 * math.pi * t)), (X, -3.0)],
        'Head': [(Z, -2.5 * math.cos(2 * math.pi * t)), (X, -2.0 - 1.5 * cos2)],
        'Ear.L': [(X, 3.0 * math.sin(4 * math.pi * t - 0.6))],
        'Ear.R': [(X, 3.0 * math.sin(4 * math.pi * t - 0.6))],
    }
    swing = 22.0 * math.cos(2 * math.pi * t)  # + : the left arm back (when the left leg is forward)
    spec.update(arms(swing, -swing, 18.0 + 12.0 * max(0.0, -math.cos(2 * math.pi * t)),
                     18.0 + 12.0 * max(0.0, math.cos(2 * math.pi * t)), down=76.0))
    spec.update(tail_wave(t, 7.0, 3.0))
    return spec


IDLE_SECONDS = 4.0


def idle_pose(t):
    """t in 0..1 of four seconds: breathing twice, a slow weight shift, a look about, ear twitches"""
    breath = math.sin(2 * math.pi * 2 * t)
    shift = math.sin(2 * math.pi * t)
    legs = {
        'L': (foot_place(0.13, -0.035, 0.0), 0.0, Vector((0.15, -1, 0))),
        'R': (foot_place(-0.13, 0.03, 0.0), 0.0, Vector((-0.15, -1, 0))),
    }
    offset = Vector((0.022 * shift, 0.0, -0.022 + 0.004 * breath - 0.006 * abs(shift)))
    look = math.sin(2 * math.pi * t + 0.6)
    spec = {
        'hips': (offset, 3.0 * shift, -2.2 * shift, 1.0),
        'legs': legs,
        'Spine': [(Y, 1.8 * shift), (X, 1.0)],
        'Chest': [(X, 1.5 * breath), (Y, 0.8 * shift)],
        'Neck': [(Z, 6.0 * look), (X, -1.0 * breath)],
        'Head': [(Z, 6.0 * look), (X, 2.0 * math.sin(2 * math.pi * t + 1.4)), (Y, -3.0 * look)],
        'Ear.L': [(X, -16.0 * bump(t, 0.3, 0.035)), (Z, 10.0 * bump(t, 0.3, 0.035))],
        'Ear.R': [(X, -14.0 * bump(t, 0.72, 0.03)), (Z, -8.0 * bump(t, 0.72, 0.03))],
    }
    spec.update(arms(-4.0 + 1.5 * breath, -4.0 + 1.5 * breath, 14.0 + 2.0 * breath, 14.0 + 2.0 * breath, down=77.0))
    spec['UpperArm.L'].append((Y, 1.2 * breath))
    spec['UpperArm.R'].append((Y, -1.2 * breath))
    spec.update(tail_wave(t, 11.0, 2.0, lag=0.06))
    return spec


def make_action(rig, poser, name, frames, pose_at):
    action = bpy.data.actions.new(name)
    action.use_fake_user = True
    rig.animation_data_create()
    rig.animation_data.action = action
    for frame in range(frames + 1):
        poser.key(poser.solve(pose_at(frame / frames)), frame)
    rig.animation_data.action = None
    return action


# --- Build ---

def build():
    clear()
    M = make_materials()
    body = make_body()
    tail = make_tail()
    head = make_head(M)
    face = make_face(head, M)
    ears = {}
    for s, side in ((1, 'L'), (-1, 'R')):
        ears[side] = make_ear(side, s, M)
    head_fur = make_head_fur(head, ears, M)
    tail_fur = make_tail_fur(tail, M)

    # The body and tail are one skin: weighted by bone heat
    rig = make_armature()
    for o in bpy.context.view_layer.objects:
        o.select_set(False)
    body.select_set(True)
    tail.select_set(True)
    bpy.context.view_layer.objects.active = body
    bpy.ops.object.join()
    body = bpy.context.view_layer.objects.active
    body.name = 'Body'
    auto_weights(rig, body)
    body_regions(body, M)

    surface = Surface(body)
    vest, vest_trims = make_vest(body, M)
    clothes = [vest] + vest_trims
    clothes += make_skirt(surface, M)
    belt = make_belt(surface, M)
    clothes += make_strap(body, M)
    clothes += make_collar(surface, M)
    clothes += make_arm_gear(surface, M)
    clothes += make_legwear(surface, M)
    body_fur = make_body_fur(body, M)

    # Weights of everything else
    source = WeightSource(body)
    for o in clothes + body_fur + [tail_fur]:
        assign_weights(o, source.sample)
    for o in [o for o in clothes if o.name.startswith(('Skirt', 'SkirtTrim'))]:
        # The skirt follows the hips mostly, the thighs a little: it does not tear between the legs
        def skirt_weights(p):
            w = source.sample(Vector((p.x * 0.85, p.y * 0.85, max(p.z, 0.9))))
            legs = source.sample(Vector((p.x, p.y * 0.7, p.z)))
            drop = max(0.0, min(1.0, (0.92 - p.z) / 0.3)) * 0.35
            out = {k: v * (1 - drop) for k, v in w.items()}
            for k, v in legs.items():
                if k.startswith('UpperLeg'):
                    out[k] = out.get(k, 0.0) + v * drop
            total = sum(out.values()) or 1.0
            return {k: v / total for k, v in out.items()}
        assign_weights(o, skirt_weights)
    for o in belt:
        if o.name.startswith(('Pouch', 'Buckle')):
            assign_weights(o, lambda p: {'Hips': 1.0})
        else:
            assign_weights(o, source.sample)
    for o in [head] + face + head_fur:
        if o.name.startswith('EarTufts'):
            assign_weights(o, lambda p, n='Ear.' + o.name[-1]: {n: 1.0})
        else:
            assign_weights(o, lambda p: {'Head': 1.0})
    for side, (ear, inner, _, _) in ears.items():
        for o in (ear, inner):
            assign_weights(o, lambda p, n='Ear.' + side: {n: 1.0})

    # Fur and skin textures need coordinates too
    for o in [body, head, tail_fur] + head_fur + body_fur + [e for pair in ears.values() for e in pair[:2]]:
        box_uv(o, 4.0)

    # One mesh
    parts = [body, head, tail_fur] + face + head_fur + body_fur + clothes + belt + [e for pair in ears.values() for e in pair[:2]]
    for o in bpy.context.view_layer.objects:
        o.select_set(False)
    for o in parts:
        o.select_set(True)
        for slot_material in o.data.materials:
            pass
    bpy.context.view_layer.objects.active = body
    bpy.ops.object.join()
    mesh = bpy.context.view_layer.objects.active
    mesh.name = 'HyperFoxMesh'
    mesh.data.name = 'HyperFoxMesh'
    merge_material_slots(mesh)
    normalize_weights(mesh)
    mesh.parent = rig
    mesh.modifiers.clear()
    mod = mesh.modifiers.new('Armature', 'ARMATURE')
    mod.object = rig

    poser = Poser(rig)
    make_action(rig, poser, 'Idle', int(IDLE_SECONDS * FPS), idle_pose)
    make_action(rig, poser, 'Walk', int(WALK_CYCLE * FPS), walk_pose)
    for pb in rig.pose.bones:
        pb.matrix_basis = Matrix.Identity(4)
    return rig, mesh


def merge_material_slots(o):
    """Joining keeps a slot per object's material: one per material instead"""
    mesh = o.data
    unique = []
    remap = []
    for m in mesh.materials:
        if m not in unique:
            unique.append(m)
        remap.append(unique.index(m))
    indices = [remap[p.material_index] for p in mesh.polygons]
    mesh.materials.clear()
    for m in unique:
        mesh.materials.append(m)
    for p, i in zip(mesh.polygons, indices):
        p.material_index = i


def export(path, rig, mesh, animations):
    for o in bpy.context.view_layer.objects:
        o.select_set(False)
    rig.select_set(True)
    mesh.select_set(True)
    bpy.context.view_layer.objects.active = rig
    bpy.ops.export_scene.gltf(
        filepath=path, export_format='GLB', use_selection=True, export_yup=True, export_apply=False,
        export_skins=True, export_animations=animations, export_animation_mode='ACTIONS',
        export_force_sampling=True, export_frame_step=1, export_materials='EXPORT', export_texcoords=True,
        export_normals=True, export_tangents=False, export_cameras=False, export_lights=False)


def main(write=True):
    rig, mesh = build()
    if not write:
        return rig, mesh
    import glb_to_foxanim
    os.makedirs(os.path.join(ROOT, 'Models', 'Blender'), exist_ok=True)
    bpy.ops.wm.save_as_mainfile(filepath=os.path.join(ROOT, 'Models', 'Blender', 'HyperFox.blend'), copy=True)
    export(os.path.join(ROOT, 'Models', 'hyperfox.glb'), rig, mesh, False)
    temp = os.path.join(ROOT, 'Models', 'Blender', 'HyperFox-actions.glb')
    export(temp, rig, mesh, True)
    events = {'Walk': [{'time': 0.0, 'name': 'FootLeft'}, {'time': 0.5, 'name': 'FootRight'}]}
    for file in glb_to_foxanim.convert(temp, os.path.join(ROOT, 'Animations', 'HyperFox'), events):
        print('Wrote', file)
    os.remove(temp)
    return rig, mesh


if __name__ == '__main__':
    main(globals().get('WRITE', True))
