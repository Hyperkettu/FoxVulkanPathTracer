"""Builds Jelly, a little slime with morph targets (shape keys), in Blender and exports it for the engine:

    blender --background --python Tools/make_slime.py

Run from the project folder (FoxVulkanPathTracer/). Writes Models/slime.glb and Models/Blender/Slime.blend. It also
runs inside an open Blender (exec the file with __file__ set).

One mesh, no armature: the engine places a model with morph targets and no skin as a rigged model with one still
joint, and blends its targets on the GPU (MorphComponent). The shape keys:
- Squash   wider and lower (a negative weight stretches it taller and thinner): bouncing, breathing
- Blink    the eyes close
- Smile    the mouth curls up into a grin and opens a little
- Puff     the cheeks puff out

Blender: Z up, the slime faces -Y (glTF: Y up, facing +Z).
"""

import math
import os

import bpy
import bmesh
from mathutils import Vector
from mathutils.bvhtree import BVHTree


def _root():
    path = globals().get('__file__')
    if path:
        return os.path.dirname(os.path.dirname(os.path.abspath(path)))
    return os.path.abspath(os.getcwd())


ROOT = _root()
CENTER = Vector((0.0, 0.0, 0.26))   # The body's middle
RADIUS = 0.3


def clear():
    if bpy.app.background:
        bpy.ops.wm.read_factory_settings(use_empty=True)
    else:
        if bpy.context.object and bpy.context.object.mode != 'OBJECT':
            bpy.ops.object.mode_set(mode='OBJECT')
        for o in list(bpy.data.objects):
            bpy.data.objects.remove(o, do_unlink=True)
    for collection in (bpy.data.meshes, bpy.data.materials, bpy.data.armatures, bpy.data.actions):
        for block in list(collection):
            if block.users == 0:
                collection.remove(block)


def material(name, color, roughness, emission=None, coat=0.0):
    m = bpy.data.materials.new(name)
    m.use_nodes = True
    bsdf = m.node_tree.nodes['Principled BSDF']
    bsdf.inputs['Base Color'].default_value = (*color, 1.0)
    bsdf.inputs['Roughness'].default_value = roughness
    if coat and 'Coat Weight' in bsdf.inputs:
        bsdf.inputs['Coat Weight'].default_value = coat
    if emission and 'Emission Color' in bsdf.inputs:
        bsdf.inputs['Emission Color'].default_value = (*emission, 1.0)
        bsdf.inputs['Emission Strength'].default_value = 1.0
    return m


def body_shape(p):
    """A sphere made into a drop: a soft point on top, a wide flat bottom it sits on."""
    d = p - CENTER
    up = d.z / RADIUS
    if up > 0:
        d.z *= 1.0 + 0.18 * up               # Taller, a little pointed
        d.x *= 1.0 - 0.12 * up * up
        d.y *= 1.0 - 0.12 * up * up
    else:
        d.x *= 1.0 + 0.12 * -up              # Wider low down: it sags
        d.y *= 1.0 + 0.12 * -up
        d.z *= 0.8
    q = CENTER + d
    q.z = max(q.z, 0.03)                      # Flat where it sits
    return q


def build():
    clear()
    bm = bmesh.new()
    parts = {}

    # --- The body ---
    made = bmesh.ops.create_uvsphere(bm, u_segments=64, v_segments=32, radius=RADIUS)
    for v in made['verts']:
        v.co = body_shape(v.co + CENTER)
    body_faces = {f for v in made['verts'] for f in v.link_faces}
    for f in body_faces:
        f.material_index = 0
    parts['body'] = list(made['verts'])

    # Where the face sits on it: rays from the front onto the body
    bm.verts.ensure_lookup_table()
    tree = BVHTree.FromBMesh(bm)

    def on_body(x, z, inset=0.0):
        hit, normal, _, _ = tree.ray_cast(Vector((x, -2.0, z)), Vector((0, 1, 0)))
        return hit + normal * -inset, normal

    def blob(center, normal, size, squash, mat, segments=(24, 12)):
        """An ellipsoid lying on the surface (flattened along the normal)."""
        made = bmesh.ops.create_uvsphere(bm, u_segments=segments[0], v_segments=segments[1], radius=1.0)
        n = normal.normalized()
        side = Vector((0, 0, 1)).cross(n).normalized()
        up = n.cross(side)
        verts = made['verts']
        for v in verts:
            c = v.co.copy()
            v.co = center + side * c.x * size[0] + up * c.y * size[1] + n * c.z * size[2] * squash
        for f in {f for v in verts for f in v.link_faces}:
            f.material_index = mat
            f.smooth = True
        return verts, side, up, n

    eyes = []
    for s in (-1, 1):
        point, normal = on_body(s * 0.105, 0.36)
        white, side, up, n = blob(point + normal * 0.005, normal, (0.07, 0.085, 0.05), 1.0, 1)
        pupil, _, _, _ = blob(point + normal * 0.04 + up * -0.012 + side * s * -0.008, normal, (0.04, 0.05, 0.02), 1.0, 2,
                              (16, 8))
        shine, _, _, _ = blob(point + normal * 0.058 + up * 0.012 + side * 0.012, normal, (0.012, 0.014, 0.006), 1.0, 3,
                              (8, 4))
        eyes.append((white + pupil + shine, point, up, n))

    mouth_point, normal = on_body(0.0, 0.215)
    point = mouth_point
    mouth, mouth_side, mouth_up, mouth_n = blob(point + normal * 0.004, normal, (0.07, 0.018, 0.02), 1.0, 2, (24, 8))
    tongue, _, _, _ = blob(point + normal * 0.006 + mouth_up * -0.006, normal, (0.03, 0.008, 0.012), 1.0, 4, (12, 6))
    cheeks = []
    for s in (-1, 1):
        cp, cn = on_body(s * 0.19, 0.25)
        blush, _, _, _ = blob(cp + cn * 0.002, cn, (0.045, 0.026, 0.006), 1.0, 4, (12, 6))
        cheeks.append((blush, cp, cn))

    for f in body_faces:
        f.smooth = True

    mesh = bpy.data.meshes.new('Slime')
    for m in (material('SlimeBody', (0.18, 0.72, 0.55), 0.18, coat=1.0),
              material('SlimeEyeWhite', (0.95, 0.95, 0.92), 0.3),
              material('SlimeDark', (0.03, 0.03, 0.05), 0.25),
              material('SlimeShine', (1.0, 1.0, 1.0), 0.1, emission=(1.0, 1.0, 1.0)),
              material('SlimePink', (0.95, 0.42, 0.5), 0.5)):
        mesh.materials.append(m)
    # Vertex indices of the face parts, as they will be in the mesh
    bm.verts.index_update()
    eye_sets = [([v.index for v in verts], point, up, n) for verts, point, up, n in eyes]
    mouth_ids = [v.index for v in mouth + tongue]
    cheek_sets = [([v.index for v in verts], cp, cn) for verts, cp, cn in cheeks]
    bm.to_mesh(mesh)
    bm.free()
    mesh.uv_layers.new(name='UVMap')
    obj = bpy.data.objects.new('Slime', mesh)
    bpy.context.scene.collection.objects.link(obj)

    # --- Shape keys ---
    basis = obj.shape_key_add(name='Basis')
    rest = [v.co.copy() for v in mesh.vertices]

    squash = obj.shape_key_add(name='Squash', from_mix=False)
    for i, p in enumerate(rest):
        h = max(p.z - 0.03, 0.0)
        squash.data[i].co = Vector((p.x * 1.18, p.y * 1.18, 0.03 + h * 0.78))

    blink = obj.shape_key_add(name='Blink', from_mix=False)
    for ids, eye, up, n in eye_sets:
        lid = eye + up * 0.02             # The eye closes onto a line a little below its top
        for i in ids:
            p = rest[i]
            along_up = (p - lid).dot(up)
            closed = p - up * along_up * 0.9 - n * max((p - eye).dot(n), 0.0) * 0.5
            blink.data[i].co = closed

    smile = obj.shape_key_add(name='Smile', from_mix=False)
    for i in mouth_ids:
        p = rest[i]
        d = p - mouth_point
        x = d.dot(mouth_side)
        y = d.dot(mouth_up)
        wide = 1.25
        curve = 9.0 * x * x                 # Corners up
        opened = (y * 2.4) if y < 0 else y  # The lower lip drops: open
        q = mouth_point + mouth_side * x * wide + mouth_up * (opened + curve - 0.004) + mouth_n * d.dot(mouth_n)
        smile.data[i].co = q

    puff = obj.shape_key_add(name='Puff', from_mix=False)
    for i, p in enumerate(rest):
        d = p - CENTER
        side = abs(d.x) / RADIUS
        low = math.exp(-((p.z - 0.24) / 0.12) ** 2)
        front = max(-d.y / RADIUS, 0.0) * 0.5 + 0.5
        amount = 0.05 * side * low * front
        puff.data[i].co = p + Vector((math.copysign(amount, d.x), -amount * 0.3, 0))
    for ids, cp, cn in cheek_sets:       # The blush rides on the puffed cheek
        for i in ids:
            p = rest[i]
            puff.data[i].co = p + cn * 0.035

    for key in (squash, blink, smile, puff):
        key.slider_min = -1.0
        key.slider_max = 1.0
        key.value = 0.0
    return obj


def export(path, obj):
    for o in bpy.data.objects:
        if o.name in bpy.context.view_layer.objects:
            o.select_set(False)
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    bpy.ops.export_scene.gltf(
        filepath=path, export_format='GLB', use_selection=True, export_yup=True, export_apply=False,
        export_morph=True, export_morph_normal=True, export_animations=False, export_materials='EXPORT',
        export_texcoords=True, export_normals=True, export_tangents=False, export_cameras=False, export_lights=False)


def main(write=True):
    obj = build()
    if write:
        os.makedirs(os.path.join(ROOT, 'Models', 'Blender'), exist_ok=True)
        export(os.path.join(ROOT, 'Models', 'slime.glb'), obj)
        bpy.ops.wm.save_as_mainfile(filepath=os.path.join(ROOT, 'Models', 'Blender', 'Slime.blend'), copy=True)
    return obj


if __name__ == '__main__':
    main()
