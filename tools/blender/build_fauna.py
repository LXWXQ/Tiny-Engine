# ===========================================================================
# build_fauna.py -- TinyEngine fauna asset pipeline (Blender 5.1, headless).
#
# Builds four higher-detail animals (fish / bird / rabbit / deer) from
# procedural primitives, fuses them with a voxel remesh, shades smooth,
# paints vertex colours, rigs them with simple bones + distance weights,
# authors 4 natural animation clips per species, bakes every frame and
# writes the compact GPU format Resources/Fauna/fauna.bin read by
# src/Render/FaunaAssets.cpp + FaunaPass.
#
# Usage (from repo root):
#   blender.exe --background --factory-startup --python tools/blender/build_fauna.py
# Optional args after "--":
#   --preview        render contact-sheet PNGs into .tmp/fauna_preview
#   --only deer      build a single species
#
# Everything is authored in ENGINE coordinates: +X right, +Y up, +Z forward
# (head), ground at y = 0.  Normals are recomputed in numpy for every frame.
# ===========================================================================
import bpy
import math
import os
import struct
import sys
import time

import numpy as np
from mathutils import Vector

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))
OUT_DIR = os.path.join(ROOT, "Resources", "Fauna")
BIN_PATH = os.path.join(OUT_DIR, "fauna.bin")
BLEND_DIR = os.path.join(OUT_DIR, "blender")
PREVIEW_DIR = os.path.join(ROOT, ".tmp", "fauna_preview")

KINDS = ["fish", "bird", "rabbit", "deer"]
CLIPS_PER_KIND = 4
TAU = 2.0 * math.pi


# ---------------------------------------------------------------------------
# small math helpers
# ---------------------------------------------------------------------------
def clamp(x, a, b):
    return max(a, min(b, x))


def smooth(x):
    x = clamp(x, 0.0, 1.0)
    return x * x * (3.0 - 2.0 * x)


def lerp(a, b, t):
    return a + (b - a) * t


def kf(p, keys):
    """Piecewise smooth keyframe curve: keys = [(p0, v0), (p1, v1), ...]."""
    if p <= keys[0][0]:
        return keys[0][1]
    for i in range(1, len(keys)):
        if p <= keys[i][0]:
            a, b = keys[i - 1], keys[i]
            t = (p - a[0]) / max(b[0] - a[0], 1e-9)
            return lerp(a[1], b[1], smooth(t))
    return keys[-1][1]


def pulse(x, center, width):
    """Smooth bump in [center - width, center + width]."""
    return smooth(1.0 - abs(x - center) / max(width, 1e-9))


def mixc(a, b, t):
    t = np.clip(t, 0.0, 1.0)[:, None]
    return a * (1.0 - t) + b * t


def euler_xyz(rx, ry, rz):
    cx, sx = math.cos(rx), math.sin(rx)
    cy, sy = math.cos(ry), math.sin(ry)
    cz, sz = math.cos(rz), math.sin(rz)
    Rx = np.array([[1.0, 0.0, 0.0], [0.0, cx, -sx], [0.0, sx, cx]])
    Ry = np.array([[cy, 0.0, sy], [0.0, 1.0, 0.0], [-sy, 0.0, cy]])
    Rz = np.array([[cz, -sz, 0.0], [sz, cz, 0.0], [0.0, 0.0, 1.0]])
    return Rz @ Ry @ Rx


# ---------------------------------------------------------------------------
# Blender mesh helpers (all geometry built in engine coordinates)
# ---------------------------------------------------------------------------
def deselect_all():
    for ob in bpy.context.view_layer.objects:
        ob.select_set(False)


def apply_xform(o):
    deselect_all()
    o.select_set(True)
    bpy.context.view_layer.objects.active = o
    bpy.ops.object.transform_apply(location=True, rotation=True, scale=True)


def ellipsoid(center, radii, rot=(0.0, 0.0, 0.0), seg=20, ring=12):
    bpy.ops.mesh.primitive_uv_sphere_add(segments=seg, ring_count=ring, radius=1.0, location=tuple(center))
    o = bpy.context.active_object
    o.scale = radii
    o.rotation_euler = rot
    apply_xform(o)
    return o


def limb(p0, p1, r0, r1, seg=14, caps=True):
    p0 = np.asarray(p0, dtype=float)
    p1 = np.asarray(p1, dtype=float)
    d = p1 - p0
    length = float(np.linalg.norm(d))
    mid = (p0 + p1) * 0.5
    objs = []
    bpy.ops.mesh.primitive_cone_add(vertices=seg, radius1=r0, radius2=r1, depth=length, location=tuple(mid))
    o = bpy.context.active_object
    o.rotation_mode = "QUATERNION"
    o.rotation_quaternion = Vector((0.0, 0.0, 1.0)).rotation_difference(Vector((d / max(length, 1e-9)).tolist()))
    apply_xform(o)
    objs.append(o)
    if caps:
        objs.append(ellipsoid(tuple(p0), (r0, r0, r0), seg=seg, ring=8))
        objs.append(ellipsoid(tuple(p1), (r1, r1, r1), seg=seg, ring=8))
    return objs


def join(objs, name):
    deselect_all()
    for ob in objs:
        ob.select_set(True)
    bpy.context.view_layer.objects.active = objs[0]
    bpy.ops.object.join()
    o = bpy.context.active_object
    o.name = name
    return o


def fuse(obj, voxel, smooth_iter=4, smooth_factor=0.5, target_verts=0):
    deselect_all()
    obj.select_set(True)
    bpy.context.view_layer.objects.active = obj
    m = obj.modifiers.new("rm", "REMESH")
    m.mode = "VOXEL"
    m.voxel_size = voxel
    m.adaptivity = 0.0
    bpy.ops.object.modifier_apply(modifier=m.name)
    if smooth_iter > 0:
        m = obj.modifiers.new("sm", "SMOOTH")
        m.factor = smooth_factor
        m.iterations = smooth_iter
        bpy.ops.object.modifier_apply(modifier=m.name)
    m = obj.modifiers.new("tri", "TRIANGULATE")
    bpy.ops.object.modifier_apply(modifier=m.name)
    if target_verts > 0:
        tnow = len(obj.data.polygons)
        ratio = clamp((target_verts * 2.0) / max(tnow, 1), 0.02, 1.0)
        m = obj.modifiers.new("dec", "DECIMATE")
        m.decimate_type = "COLLAPSE"
        m.ratio = ratio
        m.use_collapse_triangulate = True
        bpy.ops.object.modifier_apply(modifier=m.name)
        m = obj.modifiers.new("tri2", "TRIANGULATE")
        bpy.ops.object.modifier_apply(modifier=m.name)
    return obj


def tri_mesh(obj):
    me = obj.data
    me.calc_loop_triangles()
    nv = len(me.vertices)
    co = np.empty(nv * 3, dtype=np.float32)
    me.vertices.foreach_get("co", co)
    co = co.reshape(nv, 3).astype(np.float64)
    nt = len(me.loop_triangles)
    tr = np.empty(nt * 3, dtype=np.int32)
    me.loop_triangles.foreach_get("vertices", tr)
    tr = tr.reshape(nt, 3).astype(np.int64)
    return co, tr


def smooth_normals(co, tr):
    n = np.zeros_like(co)
    fn = np.cross(co[tr[:, 1]] - co[tr[:, 0]], co[tr[:, 2]] - co[tr[:, 0]])
    for k in range(3):
        np.add.at(n, tr[:, k], fn)
    ln = np.linalg.norm(n, axis=1, keepdims=True)
    return n / np.maximum(ln, 1e-12)


def fix_winding(co, tr):
    n = smooth_normals(co, tr)
    d = co - co.mean(axis=0)
    if float(np.mean(np.sum(n * d, axis=1))) < 0.0:
        tr = np.ascontiguousarray(tr[:, ::-1])
    return tr

# ---------------------------------------------------------------------------
# part merging, rigging, skinning, export
# ---------------------------------------------------------------------------
def seg_dist(pt, a, b):
    """Distance from points pt (n,3) to segment a-b."""
    ab = b - a
    denom = float(np.dot(ab, ab))
    if denom < 1e-12:
        return np.linalg.norm(pt - a, axis=1)
    t = np.clip(((pt - a) @ ab) / denom, 0.0, 1.0)
    proj = a[None, :] + t[:, None] * ab[None, :]
    return np.linalg.norm(pt - proj, axis=1)


def merge_parts(parts):
    """parts: list of dict(co, tri, color, rigid=None). Returns co, tr, col, rigid_names."""
    cos, tris, cols, rigids = [], [], [], []
    off = 0
    for p in parts:
        co = p["co"]
        cos.append(co)
        tris.append(p["tri"] + off)
        cols.append(np.asarray(p["color"], dtype=np.float64).reshape(len(co), 3))
        rig = p.get("rigid")
        rigids.extend([rig] * len(co))
        off += len(co)
    return np.concatenate(cos, axis=0), np.concatenate(tris, axis=0), np.concatenate(cols, axis=0), rigids


def mesh_part(obj, color_fn, rigid=None):
    co, tr = tri_mesh(obj)
    tr = fix_winding(co, tr)
    return {"co": co, "tri": tr, "color": color_fn(co), "rigid": rigid}


class Rig:
    def __init__(self, bone_defs):
        # bone_defs: [(name, parent, head, tail, radius), ...] parent first
        self.names = [b[0] for b in bone_defs]
        self.index = {n: i for i, n in enumerate(self.names)}
        self.parent = [(-1 if b[1] is None else self.index[b[1]]) for b in bone_defs]
        self.head = [np.asarray(b[2], dtype=float) for b in bone_defs]
        self.tail = [np.asarray(b[3], dtype=float) for b in bone_defs]
        self.radius = [float(b[4]) for b in bone_defs]

    def weights(self, co, rigid):
        n = len(co)
        nb = len(self.names)
        w = np.zeros((n, nb))
        for bi in range(nb):
            d = seg_dist(co, self.head[bi], self.tail[bi])
            w[:, bi] = np.clip(1.0 - d / self.radius[bi], 0.0, 1.0) ** 2
        for i, name in enumerate(rigid):
            if name is not None:
                w[i, :] = 0.0
                w[i, self.index[name]] = 1.0
        empty = np.nonzero(w.sum(axis=1) < 1e-8)[0]
        for i in empty:
            best, bd = 0, 1e9
            for bi in range(nb):
                d = seg_dist(co[i:i + 1], self.head[bi], self.tail[bi])[0] / max(self.radius[bi], 1e-6)
                if d < bd:
                    bd, best = d, bi
            w[i, best] = 1.0
        if nb > 3:
            idx = np.argsort(-w, axis=1)[:, 3:]
            np.put_along_axis(w, idx, 0.0, axis=1)
        return w / np.maximum(w.sum(axis=1, keepdims=True), 1e-9)

    def pose_matrices(self, pose):
        nb = len(self.names)
        M = np.zeros((nb, 4, 4))
        for bi in range(nb):
            rx, ry, rz = pose.get(self.names[bi], (0.0, 0.0, 0.0))
            R = euler_xyz(rx, ry, rz)
            h = self.head[bi]
            L = np.eye(4)
            L[:3, :3] = R
            L[:3, 3] = h - R @ h
            p = self.parent[bi]
            M[bi] = L if p < 0 else M[p] @ L
        mv = pose.get("@move", (0.0, 0.0, 0.0))
        if abs(mv[0]) + abs(mv[1]) + abs(mv[2]) > 0.0:
            T = np.eye(4)
            T[:3, 3] = mv
            for bi in range(nb):
                if self.parent[bi] < 0:
                    M[bi] = T @ M[bi]
        return M

    def skin(self, co, weights, pose):
        M = self.pose_matrices(pose)
        A = np.einsum("nb,bij->nij", weights, M[:, :3, :])
        ph = np.concatenate([co, np.ones((len(co), 1))], axis=1)
        return np.einsum("nij,nj->ni", A, ph)


def bake_clip(rig, co, weights, tr, pose_fn, frames):
    """Returns (positions (frames, nv, 3), normals (frames, nv, 3))."""
    pos = np.empty((frames, len(co), 3))
    nrm = np.empty((frames, len(co), 3))
    for f in range(frames):
        p = f / float(frames)
        sk = rig.skin(co, weights, pose_fn(p))
        pos[f] = sk
        nrm[f] = smooth_normals(sk, tr)
    return pos, nrm


def srgb_to_linear(c):
    c = np.clip(c, 0.0, 1.0)
    return np.where(c <= 0.04045, c / 12.92, ((c + 0.055) / 1.055) ** 2.4)


def encode_frames(pos, nrm, center, half):
    """(frames, nv, 3) float → (frames, nv, 3) uint32 snorm16 pairs."""
    frames, nv, _ = pos.shape
    qp = np.clip(np.round((pos - center[None, None, :]) / half[None, None, :] * 32767.0), -32767, 32767).astype(np.int64)
    qn = np.clip(np.round(nrm * 32767.0), -32767, 32767).astype(np.int64)
    up = qp & 0xFFFF
    un = qn & 0xFFFF
    w0 = (up[:, :, 0] | (up[:, :, 1] << 16)).astype(np.uint32)
    w1 = (up[:, :, 2] | (un[:, :, 0] << 16)).astype(np.uint32)
    w2 = (un[:, :, 1] | (un[:, :, 2] << 16)).astype(np.uint32)
    return np.stack([w0, w1, w2], axis=2)


HEADER_WORDS = 73


def export_binary(species, path):
    """species: list of dict(co, tr, col, nrm, clips=[dict(duration, frames=uint32 array), ...])."""
    assert len(species) == len(KINDS)
    stream = bytearray()

    def wcount():
        return len(stream) // 4

    def add_u32(arr):
        stream.extend(np.ascontiguousarray(arr, dtype="<u4").tobytes())

    def add_f32(arr):
        stream.extend(np.ascontiguousarray(arr, dtype="<f4").tobytes())

    for sp in species:
        co = sp["co"]
        tr = sp["tr"].astype(np.uint32)
        vc = len(co)
        add_u32(np.array([len(tr) * 3], dtype=np.uint32))
        vdata = np.concatenate([co, sp["col"], sp["nrm"], np.zeros((vc, 2))], axis=1).astype(np.float32)
        add_f32(vdata.reshape(-1))
        add_u32(tr.reshape(-1))

    first = [0] * 16
    counts = [0] * 16
    durs = [0.0] * 16
    for k, sp in enumerate(species):
        for c in range(CLIPS_PER_KIND):
            clip = sp["clips"][c]
            frames = clip["frames"]
            first[k * CLIPS_PER_KIND + c] = wcount()
            counts[k * CLIPS_PER_KIND + c] = frames.shape[0]
            durs[k * CLIPS_PER_KIND + c] = float(clip["duration"])
            add_u32(frames.reshape(-1))

    header = bytearray()
    header.extend(b"FNB1")
    header.extend(struct.pack("<IIII", 1, len(KINDS), CLIPS_PER_KIND, HEADER_WORDS))
    header.extend(struct.pack("<4I", *[len(sp["co"]) for sp in species]))
    header.extend(struct.pack("<16I", *first))
    header.extend(struct.pack("<16I", *counts))
    header.extend(struct.pack("<16f", *durs))
    box = []
    for sp in species:
        box.extend([float(v) for v in sp["box"][:3]])
        box.append(float(sp["box"][3]))
    header.extend(struct.pack("<16f", *box))
    assert len(header) == HEADER_WORDS * 4, "header size " + str(len(header))

    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "wb") as f:
        f.write(header)
        f.write(stream)
    return len(header) + len(stream)


def finish_species(name, parts, bone_defs, clip_defs, seed=1):
    """Fuse/merge parts, rig, bake all clips, encode. Returns species dict."""
    co, tr, col, rigid = merge_parts(parts)
    tr = fix_winding(co, tr)
    rig = Rig(bone_defs)
    w = rig.weights(co, rigid)
    # rest normals (frames bake recomputes)
    baked = []
    lo = np.full(3, 1e9)
    hi = np.full(3, -1e9)
    for clip_name, duration, frames, pose_fn in clip_defs:
        pos, nrm = bake_clip(rig, co, w, tr, pose_fn, frames)
        baked.append({"name": clip_name, "duration": duration, "pos": pos, "nrm": nrm})
        lo = np.minimum(lo, pos.reshape(-1, 3).min(axis=0))
        hi = np.maximum(hi, pos.reshape(-1, 3).max(axis=0))
    center = (lo + hi) * 0.5
    max_half = float(max((hi - lo).max() * 0.5 * 1.02, 1e-4))
    half = np.array([max_half, max_half, max_half], dtype=np.float64)
    clips = []
    for nrm_count, b in enumerate(baked):
        clips.append({"name": b["name"], "duration": b["duration"], "frames": encode_frames(b["pos"], b["nrm"], center, half)})
    rest_nrm = smooth_normals(co, tr)
    sp = {
        "name": name, "co": co.astype(np.float32), "tr": tr, "col": col.astype(np.float32), "nrm": rest_nrm.astype(np.float32),
        "clips": clips, "center": center, "half": half,
        "box": np.array([center[0], center[1], center[2], max_half], dtype=np.float32),
    }
    print("[fauna] %-6s verts=%d tris=%d clips=%d  bbox min=%s max=%s  maxHalf=%.3f" % (
        name, len(co), len(tr), len(clips), np.round(lo, 3).tolist(), np.round(hi, 3).tolist(), float(half.max())))
    return sp


# ---------------------------------------------------------------------------
# colour helpers
# ---------------------------------------------------------------------------
def color_const(rgb):
    rgb = np.asarray(rgb, dtype=float)
    return lambda co: np.tile(rgb, (len(co), 1))


def color_y_grad(y0, c0, y1, c1):
    c0 = np.asarray(c0, dtype=float)
    c1 = np.asarray(c1, dtype=float)

    def fn(co):
        t = np.clip((co[:, 1] - y0) / max(y1 - y0, 1e-6), 0.0, 1.0)[:, None]
        return c0 * (1.0 - t) + c1 * t

    return fn


def color_z_grad(z0, c0, z1, c1):
    c0 = np.asarray(c0, dtype=float)
    c1 = np.asarray(c1, dtype=float)

    def fn(co):
        t = np.clip((co[:, 2] - z0) / max(z1 - z0, 1e-6), 0.0, 1.0)[:, None]
        return c0 * (1.0 - t) + c1 * t

    return fn


# ===========================================================================
# DEER  (red-deer proportions: shoulder ~1.05 m, body length ~1.55 m)
# forward = +Z, up = +Y
# ===========================================================================
def deer_body_color(co):
    x, y, z = co[:, 0], co[:, 1], co[:, 2]
    back = np.array([0.30, 0.20, 0.115])
    flank = np.array([0.50, 0.345, 0.20])
    belly = np.array([0.74, 0.65, 0.50])
    t = np.clip((y - 0.70) / 0.44, 0.0, 1.0)[:, None]
    col = belly * (1.0 - t) + flank * t
    t2 = (np.clip((y - 0.95) / 0.26, 0.0, 1.0) * 0.55)[:, None]
    col = col * (1.0 - t2) + back * t2
    # legs darken downwards
    leg = (1.0 - np.clip((y - 0.10) / 0.55, 0.0, 1.0))[:, None] * 0.45
    col = col * (1.0 - leg) + np.array([0.27, 0.18, 0.11]) * leg
    # hooves
    hoof = (1.0 - np.clip((y - 0.02) / 0.08, 0.0, 1.0))[:, None]
    col = col * (1.0 - hoof) + np.array([0.075, 0.062, 0.055]) * hoof
    # muzzle lighter
    muz = (np.clip((z - 0.96) / 0.12, 0.0, 1.0) * (np.abs(x) < 0.09) * 0.55)[:, None]
    col = col * (1.0 - muz) + np.array([0.64, 0.54, 0.42]) * muz
    # nose tip dark
    nose = (np.clip((z - 1.08) / 0.03, 0.0, 1.0) * np.clip((y - 1.28) / 0.05, 0.0, 1.0))[:, None]
    col = col * (1.0 - nose) + np.array([0.06, 0.05, 0.05]) * nose
    # pale throat
    thr = (np.clip((z - 0.78) / 0.14, 0.0, 1.0) * np.clip((1.44 - y) / 0.10, 0.0, 1.0) * np.clip((y - 1.20) / 0.10, 0.0, 1.0) * 0.65)[:, None]
    col = col * (1.0 - thr) + np.array([0.74, 0.66, 0.52]) * thr
    # cream rump patch around the tail
    rump = (np.clip((-z - 0.54) / 0.10, 0.0, 1.0) * np.clip((y - 0.80) / 0.08, 0.0, 1.0) * np.clip((1.18 - y) / 0.08, 0.0, 1.0) * 0.88)[:, None]
    col = col * (1.0 - rump) + np.array([0.85, 0.79, 0.65]) * rump
    # dark dorsal stripe
    dorsal = (np.exp(-((x / 0.055) ** 2)) * np.clip((y - 1.04) / 0.08, 0.0, 1.0) * np.clip((0.56 - z) / 0.25, 0.0, 1.0) * 0.30)[:, None]
    col = col * (1.0 - dorsal) + np.array([0.22, 0.145, 0.085]) * dorsal
    return np.clip(col, 0.0, 1.0)


def deer_ear_color(co):
    t = np.clip((co[:, 1] - 1.48) / 0.17, 0.0, 1.0)[:, None]
    base = np.array([0.52, 0.39, 0.26])
    tip = np.array([0.17, 0.12, 0.08])
    col = base * (1.0 - t) + tip * t
    # inner ear: front-facing surface slightly pinkish (offset against ear centre x)
    return np.clip(col, 0.0, 1.0)


def build_deer():
    parts = []
    body = [
        ellipsoid((0, 0.93, 0.14), (0.205, 0.245, 0.40), seg=24, ring=16),
        ellipsoid((0, 0.96, -0.40), (0.195, 0.23, 0.28), seg=24, ring=16),
        ellipsoid((0, 1.00, -0.02), (0.19, 0.20, 0.30), seg=24, ring=16),
        ellipsoid((0, 0.98, 0.34), (0.185, 0.22, 0.20), seg=24, ring=14),
    ]
    body += limb((0, 1.02, 0.46), (0, 1.28, 0.66), 0.135, 0.10, seg=18)
    body += limb((0, 1.28, 0.66), (0, 1.43, 0.82), 0.10, 0.075, seg=18)
    body.append(ellipsoid((0, 1.455, 0.89), (0.078, 0.088, 0.135), rot=(0.25, 0, 0), seg=20, ring=14))
    body.append(ellipsoid((0, 1.405, 1.02), (0.052, 0.058, 0.085), rot=(0.35, 0, 0), seg=18, ring=12))
    body.append(ellipsoid((0, 1.375, 0.975), (0.042, 0.045, 0.065), seg=16, ring=10))
    for sx in (-1.0, 1.0):
        x = sx * 0.135
        body += limb((x, 0.86, 0.30), (x, 0.50, 0.285), 0.085, 0.055, seg=16)
        body += limb((x, 0.50, 0.285), (x, 0.11, 0.305), 0.050, 0.034, seg=14)
        body.append(ellipsoid((x, 0.045, 0.31), (0.045, 0.05, 0.062), seg=14, ring=10))
        xh = sx * 0.155
        body.append(ellipsoid((xh, 0.86, -0.40), (0.095, 0.155, 0.155), seg=20, ring=14))
        body += limb((xh, 0.82, -0.42), (xh, 0.50, -0.52), 0.085, 0.055, seg=16)
        body += limb((xh, 0.50, -0.52), (xh, 0.12, -0.45), 0.048, 0.032, seg=14)
        body.append(ellipsoid((xh, 0.045, -0.43), (0.043, 0.05, 0.062), seg=14, ring=10))
    body.append(ellipsoid((0, 1.02, -0.66), (0.05, 0.075, 0.065), seg=16, ring=10))
    obj = join(body, "deer_body")
    fuse(obj, voxel=0.032, smooth_iter=4, smooth_factor=0.5, target_verts=2400)
    parts.append(mesh_part(obj, deer_body_color))

    # ears (rigid, own bones so they can swivel)
    for sx, bone in ((-1.0, "earL"), (1.0, "earR")):
        ear = ellipsoid((sx * 0.105, 1.548, 0.845), (0.042, 0.088, 0.015), rot=(0.10, 0.0, -sx * 0.60), seg=16, ring=10)
        parts.append(mesh_part(ear, deer_ear_color, rigid=bone))

    # antlers (rigid to the head bone)
    antler_objs = []
    for sx in (-1.0, 1.0):
        antler_objs += limb((sx * 0.045, 1.500, 0.900), (sx * 0.110, 1.630, 0.860), 0.022, 0.016, seg=10)
        antler_objs += limb((sx * 0.110, 1.630, 0.860), (sx * 0.165, 1.780, 0.800), 0.016, 0.012, seg=10)
        antler_objs += limb((sx * 0.165, 1.780, 0.800), (sx * 0.190, 1.900, 0.740), 0.012, 0.006, seg=8)
        antler_objs += limb((sx * 0.100, 1.615, 0.865), (sx * 0.065, 1.720, 0.990), 0.013, 0.006, seg=8)
        antler_objs += limb((sx * 0.135, 1.700, 0.830), (sx * 0.115, 1.820, 0.960), 0.011, 0.005, seg=8)
        antler_objs += limb((sx * 0.175, 1.820, 0.775), (sx * 0.230, 1.900, 0.860), 0.009, 0.004, seg=8)
    antlers = join(antler_objs, "deer_antlers")
    parts.append(mesh_part(antlers, color_y_grad(1.50, (0.33, 0.25, 0.16), 1.90, (0.72, 0.62, 0.45)), rigid="head"))

    # eyes
    for sx in (-1.0, 1.0):
        eye = ellipsoid((sx * 0.070, 1.480, 0.935), (0.016, 0.018, 0.019), seg=12, ring=8)
        parts.append(mesh_part(eye, color_const((0.03, 0.025, 0.025)), rigid="head"))

    bones = [
        ("root", None, (0, 0.95, -0.36), (0, 0.96, 0.05), 0.50),
        ("spine", "root", (0, 0.96, 0.05), (0, 0.98, 0.34), 0.48),
        ("chest", "spine", (0, 0.98, 0.34), (0, 1.02, 0.50), 0.42),
        ("neck1", "chest", (0, 1.02, 0.48), (0, 1.27, 0.65), 0.26),
        ("neck2", "neck1", (0, 1.27, 0.65), (0, 1.43, 0.82), 0.22),
        ("head", "neck2", (0, 1.43, 0.82), (0, 1.42, 1.08), 0.26),
        ("earL", "head", (-0.10, 1.52, 0.85), (-0.18, 1.64, 0.84), 0.08),
        ("earR", "head", (0.10, 1.52, 0.85), (0.18, 1.64, 0.84), 0.08),
        ("tail", "root", (0, 1.02, -0.58), (0, 1.01, -0.73), 0.13),
        ("fl_upper", "chest", (-0.135, 0.88, 0.30), (-0.135, 0.50, 0.285), 0.15),
        ("fl_lower", "fl_upper", (-0.135, 0.50, 0.285), (-0.135, 0.04, 0.31), 0.13),
        ("fr_upper", "chest", (0.135, 0.88, 0.30), (0.135, 0.50, 0.285), 0.15),
        ("fr_lower", "fr_upper", (0.135, 0.50, 0.285), (0.135, 0.04, 0.31), 0.13),
        ("hl_upper", "root", (-0.155, 0.88, -0.40), (-0.155, 0.50, -0.52), 0.20),
        ("hl_lower", "hl_upper", (-0.155, 0.50, -0.52), (-0.155, 0.04, -0.43), 0.14),
        ("hr_upper", "root", (0.155, 0.88, -0.40), (0.155, 0.48, -0.52), 0.20),
        ("hr_lower", "hr_upper", (0.155, 0.48, -0.52), (0.155, 0.04, -0.43), 0.14),
    ]
    return parts, bones


# ---- deer animation clips ------------------------------------------------
def deer_ear_idle(w, side):
    twitch = 0.30 * max(0.0, math.sin(2.0 * w + 1.7 * side)) ** 8
    return (0.10 * math.sin(3.0 * w + side), 0.0, side * (0.10 + twitch))


def deer_graze(p):
    w = TAU * p
    nib = math.sin(3.0 * w + 0.8)
    sweep = 0.17 * math.sin(w + 0.3)
    return {
        "@move": (0.0, 0.0, 0.0),
        "root": (0.025 * math.sin(w), 0.0, 0.02 * math.sin(w + 0.6)),
        "spine": (0.035 + 0.02 * math.sin(2.0 * w), 0.0, 0.05 * sweep),
        "chest": (0.05, 0.0, 0.0),
        "neck1": (0.92 + 0.07 * math.sin(2.0 * w + 0.4), 0.55 * sweep, 0.0),
        "neck2": (0.58 + 0.09 * nib, 0.45 * sweep, 0.0),
        "head": (0.40 + 0.07 * math.sin(3.0 * w + 2.1), 0.35 * sweep, 0.0),
        "earL": deer_ear_idle(w, -1.0),
        "earR": deer_ear_idle(w, 1.0),
        "tail": (0.0, 0.30 * max(0.0, math.sin(2.2 * w)) ** 6, 0.35 * math.sin(w * 3.0)),
        "fl_upper": (0.0, 0.0, 0.0), "fl_lower": (0.0, 0.0, 0.0),
        "fr_upper": (0.0, 0.0, 0.0), "fr_lower": (0.0, 0.0, 0.0),
        "hl_upper": (0.0, 0.0, 0.0), "hl_lower": (0.0, 0.0, 0.0),
        "hr_upper": (0.0, 0.0, 0.0), "hr_lower": (0.0, 0.0, 0.0),
    }


def deer_walk(p):
    w = TAU * p
    # slow four-beat walk approximated by a diagonal-pair gait (reads as a calm stroll)
    amp = 0.34
    lift_f = 0.55
    lift_h = 0.50
    return {
        "@move": (0.0, 0.012 * math.cos(2.0 * w), 0.0),
        "root": (0.015 * math.sin(2.0 * w + 0.4), 0.0, 0.03 * math.sin(w)),
        "spine": (0.02, 0.0, 0.045 * math.sin(w + 0.5)),
        "chest": (0.015 * math.sin(2.0 * w), 0.0, 0.0),
        "neck1": (0.06 + 0.05 * math.sin(2.0 * w + 0.6), 0.03 * math.sin(w), 0.0),
        "neck2": (0.04 + 0.03 * math.sin(2.0 * w), 0.0, 0.0),
        "head": (0.02 * math.sin(2.0 * w + 0.3), 0.04 * math.sin(w + 0.4), 0.0),
        "earL": deer_ear_idle(w, -1.0),
        "earR": deer_ear_idle(w, 1.0),
        "tail": (0.0, 0.0, 0.22 * math.sin(2.0 * w + 1.0)),
        "fl_upper": (-amp * math.sin(w), 0.0, 0.0),
        "fl_lower": (lift_f * max(0.0, math.sin(w - 0.7)), 0.0, 0.0),
        "fr_upper": (-amp * math.sin(w + math.pi), 0.0, 0.0),
        "fr_lower": (lift_f * max(0.0, math.sin(w + math.pi - 0.7)), 0.0, 0.0),
        "hl_upper": (-amp * math.sin(w + math.pi + 0.25), 0.0, 0.0),
        "hl_lower": (lift_h * max(0.0, math.sin(w + math.pi - 0.55)), 0.0, 0.0),
        "hr_upper": (-amp * math.sin(w + 0.25), 0.0, 0.0),
        "hr_lower": (lift_h * max(0.0, math.sin(w - 0.55)), 0.0, 0.0),
    }


def deer_alert(p):
    w = TAU * p
    look = 0.55 * math.sin(w + 0.5)
    ear_tw = 0.30 * max(0.0, math.sin(3.0 * w + 1.2)) ** 10
    return {
        "@move": (0.0, 0.006 * math.sin(2.0 * w), 0.0),
        "root": (-0.03, 0.0, 0.0),
        "spine": (-0.02, 0.0, 0.02 * math.sin(w)),
        "chest": (-0.01, 0.0, 0.0),
        "neck1": (-0.24 + 0.02 * math.sin(2.0 * w), 0.4 * look, 0.0),
        "neck2": (-0.12, 0.35 * look, 0.0),
        "head": (-0.10 + 0.03 * math.sin(2.0 * w + 0.6), 0.30 * look, 0.05 * math.sin(w + 0.9)),
        "earL": (0.05, 0.0, 0.10 + ear_tw),
        "earR": (0.05, 0.0, -0.10 - 0.30 * max(0.0, math.sin(3.0 * w + 2.6)) ** 10),
        "tail": (0.0, 0.0, 0.10 * math.sin(4.0 * w)),
        "fl_upper": (0.0, 0.0, 0.0), "fl_lower": (0.0, 0.0, 0.0),
        "fr_upper": (0.0, 0.0, 0.0), "fr_lower": (0.0, 0.0, 0.0),
        "hl_upper": (0.0, 0.0, 0.0), "hl_lower": (0.0, 0.0, 0.0),
        "hr_upper": (0.0, 0.0, 0.0), "hr_lower": (0.0, 0.0, 0.0),
    }


def deer_run(p):
    w = TAU * p
    return {
        "@move": (0.0, 0.055 * math.sin(w + 0.3), 0.0),
        "root": (0.12 * math.sin(w + 0.6), 0.0, 0.0),
        "spine": (0.16 * math.sin(w + 1.1), 0.0, 0.0),
        "chest": (0.06 * math.sin(w + 1.4), 0.0, 0.0),
        "neck1": (0.26 + 0.08 * math.sin(w + 0.8), 0.0, 0.0),
        "neck2": (0.12, 0.0, 0.0),
        "head": (-0.20 + 0.05 * math.sin(w + 0.5), 0.0, 0.0),
        "earL": (-0.38, 0.0, 0.24), "earR": (-0.38, 0.0, -0.24),
        "tail": (0.28 + 0.08 * math.sin(w + 0.4), 0.0, 0.10 * math.sin(w)),
        "fl_upper": (-0.75 * math.sin(w) - 0.12, 0.0, 0.0),
        "fl_lower": (0.90 * max(0.0, math.sin(w - 1.15)) + 0.15, 0.0, 0.0),
        "fr_upper": (-0.75 * math.sin(w) - 0.12, 0.0, 0.0),
        "fr_lower": (0.90 * max(0.0, math.sin(w - 1.15)) + 0.15, 0.0, 0.0),
        "hl_upper": (0.68 * math.sin(w + 0.45) + 0.12, 0.0, 0.0),
        "hl_lower": (0.62 * max(0.0, math.sin(w + 1.95)) + 0.18, 0.0, 0.0),
        "hr_upper": (0.68 * math.sin(w + 0.45) + 0.12, 0.0, 0.0),
        "hr_lower": (0.62 * max(0.0, math.sin(w + 1.95)) + 0.18, 0.0, 0.0),
    }


def deer_clips():
    return [
        ("graze", 2.8, 28, deer_graze),
        ("walk", 1.25, 24, deer_walk),
        ("alert", 2.6, 26, deer_alert),
        ("run", 0.55, 14, deer_run),
    ]


# ===========================================================================
# RABBIT  (body length ~0.42 m, ears add ~0.16 m)
# ===========================================================================
def rabbit_body_color(co):
    x, y, z = co[:, 0], co[:, 1], co[:, 2]
    back = np.array([0.40, 0.32, 0.24])
    flank = np.array([0.54, 0.46, 0.36])
    belly = np.array([0.80, 0.74, 0.64])
    t = np.clip((y - 0.07) / 0.25, 0.0, 1.0)[:, None]
    col = belly * (1.0 - t) + flank * t
    t2 = (np.clip((y - 0.20) / 0.12, 0.0, 1.0) * 0.55)[:, None]
    col = col * (1.0 - t2) + back * t2
    feet = ((1.0 - np.clip((y - 0.03) / 0.05, 0.0, 1.0)) * 0.40)[:, None]
    col = col * (1.0 - feet) + np.array([0.52, 0.46, 0.38]) * feet
    nose = (np.clip((z - 0.325) / 0.025, 0.0, 1.0) * np.clip((0.315 - y) / 0.03, 0.0, 1.0))[:, None]
    col = col * (1.0 - nose) + np.array([0.62, 0.44, 0.42]) * nose
    tail = (np.clip((-z - 0.19) / 0.03, 0.0, 1.0) * np.clip((y - 0.15) / 0.03, 0.0, 1.0) * 0.9)[:, None]
    col = col * (1.0 - tail) + np.array([0.88, 0.86, 0.82]) * tail
    return np.clip(col, 0.0, 1.0)


def rabbit_ear_color(co):
    t = np.clip((co[:, 1] - 0.37) / 0.17, 0.0, 1.0)[:, None]
    base = np.array([0.50, 0.41, 0.32])
    tip = np.array([0.20, 0.15, 0.11])
    return base * (1.0 - t) + tip * t


def build_rabbit():
    parts = []
    body = [
        ellipsoid((0, 0.175, -0.02), (0.105, 0.115, 0.185), seg=22, ring=14),
        ellipsoid((0, 0.165, -0.10), (0.115, 0.125, 0.14), seg=22, ring=14),
        ellipsoid((0, 0.190, 0.10), (0.090, 0.100, 0.105), seg=20, ring=12),
    ]
    body += limb((0, 0.20, 0.13), (0, 0.265, 0.19), 0.070, 0.062, seg=16)
    body.append(ellipsoid((0, 0.295, 0.225), (0.068, 0.072, 0.088), rot=(-0.15, 0, 0), seg=20, ring=14))
    body.append(ellipsoid((0, 0.272, 0.300), (0.042, 0.045, 0.050), seg=16, ring=10))
    body.append(ellipsoid((0, 0.205, -0.225), (0.045, 0.052, 0.045), seg=14, ring=10))
    for sx in (-1.0, 1.0):
        body += limb((sx * 0.050, 0.16, 0.115), (sx * 0.042, 0.065, 0.145), 0.034, 0.026, seg=12)
        body.append(ellipsoid((sx * 0.040, 0.038, 0.175), (0.028, 0.030, 0.040), seg=14, ring=10))
        body.append(ellipsoid((sx * 0.088, 0.135, -0.075), (0.055, 0.105, 0.130), seg=18, ring=12))
        body.append(ellipsoid((sx * 0.078, 0.032, 0.020), (0.034, 0.030, 0.085), seg=14, ring=10))
    obj = join(body, "rabbit_body")
    fuse(obj, voxel=0.011, smooth_iter=4, smooth_factor=0.5, target_verts=1500)
    parts.append(mesh_part(obj, rabbit_body_color))

    for sx, bone in ((-1.0, "earL"), (1.0, "earR")):
        ear = ellipsoid((sx * 0.032, 0.445, 0.165), (0.023, 0.088, 0.013), rot=(-0.28, 0.0, -sx * 0.18), seg=14, ring=10)
        parts.append(mesh_part(ear, rabbit_ear_color, rigid=bone))
        ear_in = ellipsoid((sx * 0.032, 0.440, 0.172), (0.013, 0.068, 0.006), rot=(-0.28, 0.0, -sx * 0.18), seg=12, ring=8)
        parts.append(mesh_part(ear_in, color_const((0.68, 0.52, 0.48)), rigid=bone))
        eye = ellipsoid((sx * 0.060, 0.305, 0.262), (0.014, 0.015, 0.015), seg=12, ring=8)
        parts.append(mesh_part(eye, color_const((0.03, 0.025, 0.025)), rigid="head"))

    bones = [
        ("root", None, (0, 0.16, -0.10), (0, 0.17, 0.05), 0.27),
        ("chest", "root", (0, 0.17, 0.05), (0, 0.205, 0.14), 0.24),
        ("neck", "chest", (0, 0.21, 0.13), (0, 0.265, 0.19), 0.13),
        ("head", "neck", (0, 0.265, 0.19), (0, 0.275, 0.33), 0.17),
        ("earL", "head", (-0.03, 0.36, 0.19), (-0.055, 0.53, 0.12), 0.10),
        ("earR", "head", (0.03, 0.36, 0.19), (0.055, 0.53, 0.12), 0.10),
        ("tail", "root", (0, 0.19, -0.18), (0, 0.21, -0.27), 0.09),
        ("fl_upper", "chest", (-0.055, 0.165, 0.115), (-0.045, 0.08, 0.14), 0.09),
        ("fl_lower", "fl_upper", (-0.045, 0.08, 0.14), (-0.04, 0.03, 0.19), 0.075),
        ("fr_upper", "chest", (0.055, 0.165, 0.115), (0.045, 0.08, 0.14), 0.09),
        ("fr_lower", "fr_upper", (0.045, 0.08, 0.14), (0.04, 0.03, 0.19), 0.075),
        ("hl_thigh", "root", (-0.09, 0.16, -0.06), (-0.085, 0.075, -0.075), 0.15),
        ("hl_foot", "hl_thigh", (-0.085, 0.05, -0.075), (-0.08, 0.025, 0.08), 0.11),
        ("hr_thigh", "root", (0.09, 0.16, -0.06), (0.085, 0.075, -0.075), 0.15),
        ("hr_foot", "hr_thigh", (0.085, 0.05, -0.075), (0.08, 0.025, 0.08), 0.11),
    ]
    return parts, bones


# ---- rabbit animation clips ---------------------------------------------
def rabbit_ear_twitch(w, side):
    tw = 0.22 * max(0.0, math.sin(2.0 * w + 1.1 * side + 0.6)) ** 10
    return (-0.06 + 0.05 * math.sin(3.0 * w + side), 0.0, -side * (0.08 + tw))


def rabbit_sit(p):
    w = TAU * p
    return {
        "@move": (0.0, 0.004 * math.sin(2.0 * w), 0.0),
        "root": (0.01 * math.sin(2.0 * w), 0.0, 0.0),
        "chest": (-0.02 + 0.02 * math.sin(2.0 * w + 0.5), 0.0, 0.0),
        "neck": (-0.05 + 0.03 * math.sin(2.0 * w), 0.0, 0.0),
        "head": (-0.04 + 0.04 * math.sin(2.0 * w + 0.6), 0.16 * math.sin(w + 0.4), 0.04 * math.sin(w)),
        "earL": rabbit_ear_twitch(w * 1.3, -1.0),
        "earR": rabbit_ear_twitch(w * 1.3, 1.0),
        "tail": (0.0, 0.0, 0.25 * max(0.0, math.sin(4.0 * w)) ** 6),
        "fl_upper": (0.05, 0.0, 0.0), "fl_lower": (0.0, 0.0, 0.0),
        "fr_upper": (0.05, 0.0, 0.0), "fr_lower": (0.0, 0.0, 0.0),
        "hl_thigh": (0.30, 0.0, 0.0), "hl_foot": (-0.25, 0.0, 0.0),
        "hr_thigh": (0.30, 0.0, 0.0), "hr_foot": (-0.25, 0.0, 0.0),
    }


def rabbit_hop(p):
    # one full hop: crouch (0.0-0.18) push-off (0.18-0.34) airborne (0.34-0.78) land (0.78-1.0)
    dy = kf(p, [(0.0, 0.0), (0.16, -0.050), (0.28, 0.035), (0.60, 0.195), (0.80, 0.010), (0.91, -0.040), (1.0, 0.0)])
    pitch = kf(p, [(0.0, -0.04), (0.16, 0.16), (0.30, -0.42), (0.60, -0.06), (0.82, 0.28), (1.0, -0.04)])
    thigh = kf(p, [(0.0, 0.30), (0.16, 0.72), (0.30, -0.30), (0.58, 0.52), (0.80, 0.42), (1.0, 0.30)])
    foot = kf(p, [(0.0, -0.25), (0.16, -0.42), (0.30, 0.35), (0.58, 0.25), (0.80, -0.50), (1.0, -0.25)])
    fup = kf(p, [(0.0, 0.05), (0.16, 0.42), (0.30, 0.10), (0.52, -0.78), (0.80, 0.25), (1.0, 0.05)])
    flo = kf(p, [(0.0, 0.0), (0.16, 0.25), (0.30, 0.55), (0.52, 0.10), (0.80, 0.35), (1.0, 0.0)])
    ear = kf(p, [(0.0, -0.06), (0.16, 0.22), (0.32, -0.42), (0.62, -0.52), (0.84, 0.18), (1.0, -0.06)])
    head = kf(p, [(0.0, -0.04), (0.16, 0.20), (0.30, -0.26), (0.60, -0.02), (0.82, 0.22), (1.0, -0.04)])
    return {
        "@move": (0.0, dy, 0.0),
        "root": (pitch, 0.0, 0.0),
        "chest": (0.35 * pitch, 0.0, 0.0),
        "neck": (0.30 * pitch + 0.45 * head, 0.0, 0.0),
        "head": (head, 0.0, 0.0),
        "earL": (ear, 0.0, 0.05), "earR": (ear, 0.0, -0.05),
        "tail": (0.45 * pitch, 0.0, 0.0),
        "fl_upper": (fup, 0.0, 0.0), "fl_lower": (flo, 0.0, 0.0),
        "fr_upper": (fup, 0.0, 0.0), "fr_lower": (flo, 0.0, 0.0),
        "hl_thigh": (thigh, 0.0, 0.0), "hl_foot": (foot, 0.0, 0.0),
        "hr_thigh": (thigh, 0.0, 0.0), "hr_foot": (foot, 0.0, 0.0),
    }


def rabbit_nibble(p):
    w = TAU * p
    chew = 0.055 * math.sin(7.0 * w)
    return {
        "@move": (0.0, 0.002 * math.sin(4.0 * w), 0.0),
        "root": (0.06, 0.0, 0.0),
        "chest": (0.10, 0.0, 0.0),
        "neck": (0.48 + 0.04 * math.sin(2.0 * w), 0.08 * math.sin(w), 0.0),
        "head": (0.24 + chew, 0.10 * math.sin(w + 0.5), 0.0),
        "earL": (-0.10 + 0.04 * math.sin(0.7 * w), 0.0, 0.06),
        "earR": (-0.10 + 0.04 * math.sin(0.7 * w + 1.0), 0.0, -0.06),
        "tail": (0.0, 0.0, 0.15 * math.sin(2.0 * w)),
        "fl_upper": (0.10, 0.0, 0.0), "fl_lower": (0.0, 0.0, 0.0),
        "fr_upper": (0.10, 0.0, 0.0), "fr_lower": (0.0, 0.0, 0.0),
        "hl_thigh": (0.42, 0.0, 0.0), "hl_foot": (-0.30, 0.0, 0.0),
        "hr_thigh": (0.42, 0.0, 0.0), "hr_foot": (-0.30, 0.0, 0.0),
    }


def rabbit_alert(p):
    w = TAU * p
    tw = 0.26 * max(0.0, math.sin(3.0 * w + 0.8)) ** 10
    return {
        "@move": (0.0, 0.0, 0.0),
        "root": (-0.26, 0.0, 0.0),
        "chest": (-0.12, 0.0, 0.0),
        "neck": (-0.22 + 0.02 * math.sin(2.0 * w), 0.22 * math.sin(w), 0.0),
        "head": (-0.08, 0.30 * math.sin(w + 0.4), 0.05 * math.sin(w * 2.0)),
        "earL": (-0.10, 0.0, 0.04 + tw),
        "earR": (-0.10, 0.0, -0.04 - 0.26 * max(0.0, math.sin(3.0 * w + 2.3)) ** 10),
        "tail": (0.0, 0.0, 0.0),
        "fl_upper": (-0.28, 0.0, 0.0), "fl_lower": (0.10, 0.0, 0.0),
        "fr_upper": (-0.28, 0.0, 0.0), "fr_lower": (0.10, 0.0, 0.0),
        "hl_thigh": (0.55, 0.0, 0.0), "hl_foot": (-0.42, 0.0, 0.0),
        "hr_thigh": (0.55, 0.0, 0.0), "hr_foot": (-0.42, 0.0, 0.0),
    }


def rabbit_clips():
    return [
        ("sit", 2.6, 24, rabbit_sit),
        ("hop", 0.70, 18, rabbit_hop),
        ("nibble", 1.6, 20, rabbit_nibble),
        ("alert", 2.0, 20, rabbit_alert),
    ]


# ===========================================================================
# BIRD  (crow-sized: body ~0.36 m, wingspan ~1.15 m, forward = +Z)
# vertex colours are a neutral grey pattern; the engine multiplies a tint
# ===========================================================================
def bird_body_color(co):
    x, y, z = co[:, 0], co[:, 1], co[:, 2]
    back = np.array([0.42, 0.42, 0.44])
    pale = np.array([0.80, 0.80, 0.82])
    belly = (np.clip((0.01 - y) / 0.09, 0.0, 1.0) * 0.92)[:, None]
    col = back * (1.0 - belly) + pale * belly
    wing = (np.clip((np.abs(x) - 0.12) / 0.42, 0.0, 1.0) * 0.55)[:, None]
    col = col * (1.0 - wing) + np.array([0.19, 0.19, 0.21]) * wing
    breast = (np.clip((z - 0.06) / 0.10, 0.0, 1.0) * np.clip((0.02 - y) / 0.08, 0.0, 1.0) * 0.45)[:, None]
    col = col * (1.0 - breast) + np.array([0.62, 0.60, 0.58]) * breast
    headd = (np.clip((z - 0.17) / 0.08, 0.0, 1.0) * np.clip((y - 0.045) / 0.04, 0.0, 1.0) * 0.30)[:, None]
    col = col * (1.0 - headd) + np.array([0.30, 0.30, 0.32]) * headd
    beak = np.clip((z - 0.272) / 0.03, 0.0, 1.0)[:, None]
    col = col * (1.0 - beak) + np.array([0.12, 0.11, 0.10]) * beak
    leg = np.clip((-y - 0.040) / 0.03, 0.0, 1.0)[:, None]
    col = col * (1.0 - leg) + np.array([0.14, 0.12, 0.10]) * leg
    return np.clip(col, 0.0, 1.0)


def bird_tail_color(co):
    t = np.clip((-co[:, 2] - 0.15) / 0.22, 0.0, 1.0)[:, None]
    return np.array([0.30, 0.30, 0.32]) * (1.0 - t) + np.array([0.58, 0.58, 0.60]) * t


def build_bird():
    parts = []
    body = [
        ellipsoid((0, 0.0, 0.0), (0.072, 0.078, 0.155), rot=(-0.08, 0, 0), seg=22, ring=14),
        ellipsoid((0, -0.012, 0.085), (0.062, 0.070, 0.085), seg=20, ring=12),
    ]
    body += limb((0, 0.02, 0.14), (0, 0.045, 0.20), 0.050, 0.042, seg=14)
    body.append(ellipsoid((0, 0.060, 0.235), (0.048, 0.050, 0.055), seg=18, ring=12))
    body += limb((0, 0.050, 0.275), (0, 0.032, 0.365), 0.022, 0.004, seg=12)
    for sx in (-1.0, 1.0):
        body.append(ellipsoid((sx * 0.15, 0.018, 0.045), (0.125, 0.020, 0.090), rot=(0, 0, 0), seg=18, ring=10))
        body.append(ellipsoid((sx * 0.34, 0.014, 0.005), (0.140, 0.016, 0.070), rot=(0, -sx * -0.18, 0), seg=18, ring=10))
        body.append(ellipsoid((sx * 0.50, 0.010, -0.060), (0.110, 0.012, 0.045), rot=(0, -sx * -0.32, 0), seg=18, ring=10))
        body += limb((sx * 0.028, -0.045, -0.020), (sx * 0.030, -0.085, 0.0), 0.012, 0.008, seg=10)
        body.append(ellipsoid((sx * 0.030, -0.092, 0.022), (0.016, 0.008, 0.030), seg=12, ring=8))
    obj = join(body, "bird_body")
    fuse(obj, voxel=0.009, smooth_iter=3, smooth_factor=0.5, target_verts=1600)
    parts.append(mesh_part(obj, bird_body_color))

    tail = ellipsoid((0, 0.016, -0.255), (0.085, 0.011, 0.115), rot=(0.10, 0, 0), seg=18, ring=10)
    parts.append(mesh_part(tail, bird_tail_color, rigid="tail"))
    for sx in (-1.0, 1.0):
        eye = ellipsoid((sx * 0.043, 0.072, 0.262), (0.013, 0.013, 0.013), seg=12, ring=8)
        parts.append(mesh_part(eye, color_const((0.03, 0.03, 0.03)), rigid="head"))

    bones = [
        ("root", None, (0, 0.03, 0.06), (0, 0.03, -0.06), 0.24),
        ("chest", "root", (0, 0.03, 0.06), (0, 0.035, 0.14), 0.18),
        ("neck", "chest", (0, 0.035, 0.14), (0, 0.05, 0.20), 0.10),
        ("head", "neck", (0, 0.05, 0.20), (0, 0.05, 0.33), 0.13),
        ("tail", "root", (0, 0.02, -0.10), (0, 0.02, -0.34), 0.14),
        ("wingL1", "chest", (-0.06, 0.018, 0.06), (-0.19, 0.018, 0.045), 0.17),
        ("wingL2", "wingL1", (-0.19, 0.018, 0.045), (-0.33, 0.014, 0.0), 0.16),
        ("wingL3", "wingL2", (-0.33, 0.014, 0.0), (-0.58, 0.008, -0.08), 0.18),
        ("wingR1", "chest", (0.06, 0.018, 0.06), (0.19, 0.018, 0.045), 0.17),
        ("wingR2", "wingR1", (0.19, 0.018, 0.045), (0.33, 0.014, 0.0), 0.16),
        ("wingR3", "wingR2", (0.33, 0.014, 0.0), (0.58, 0.008, -0.08), 0.18),
    ]
    return parts, bones


# ---- bird animation clips -----------------------------------------------
def bird_flap_fn(amp, dy, lag1, lag2, sweep):
    def fn(p):
        w = TAU * p
        lift = math.sin(w)
        l1 = -amp * lift
        r1 = amp * lift
        l2 = l1 - 0.42 * amp * math.sin(w - lag1)
        r2 = r1 + 0.42 * amp * math.sin(w - lag1)
        l3 = l2 - 0.40 * amp * math.sin(w - lag2) - 0.05
        r3 = r2 + 0.40 * amp * math.sin(w - lag2) + 0.05
        fwd = sweep * math.cos(w)
        return {
            "@move": (0.0, dy * math.sin(w - 0.9), 0.0),
            "root": (0.05 * math.sin(w - 0.5), 0.0, 0.0),
            "chest": (0.03 * math.sin(w - 0.3), 0.0, 0.0),
            "neck": (-0.10 * math.sin(w - 0.5), 0.0, 0.0),
            "head": (0.05 * math.sin(w - 0.8), 0.0, 0.0),
            "tail": (0.10 * math.sin(w + 0.3), 0.0, 0.0),
            "wingL1": (0.0, fwd, l1), "wingR1": (0.0, -fwd, r1),
            "wingL2": (0.0, 0.6 * fwd, l2), "wingR2": (0.0, -0.6 * fwd, r2),
            "wingL3": (0.0, 0.5 * fwd, l3), "wingR3": (0.0, -0.5 * fwd, r3),
        }
    return fn


def bird_glide(p):
    w = TAU * p
    return {
        "@move": (0.0, 0.020 * math.sin(w), 0.0),
        "root": (0.02 * math.sin(2.0 * w), 0.0, 0.07 * math.sin(w)),
        "chest": (0.01 * math.sin(2.0 * w), 0.0, 0.0),
        "neck": (0.02 * math.sin(w + 0.4), 0.10 * math.sin(w), 0.0),
        "head": (0.0, 0.14 * math.sin(w + 0.2), 0.04 * math.sin(w)),
        "tail": (-0.04 + 0.03 * math.sin(w), 0.0, 0.05 * math.sin(w + 1.0)),
        "wingL1": (0.0, 0.03 * math.sin(w), -0.16 + 0.03 * math.sin(w)),
        "wingR1": (0.0, -0.03 * math.sin(w), 0.16 - 0.03 * math.sin(w)),
        "wingL2": (0.0, 0.0, -0.10 + 0.04 * math.sin(w + 0.8)),
        "wingR2": (0.0, 0.0, 0.10 - 0.04 * math.sin(w + 0.8)),
        "wingL3": (0.0, 0.0, -0.08 + 0.05 * math.sin(w + 1.6)),
        "wingR3": (0.0, 0.0, 0.08 - 0.05 * math.sin(w + 1.6)),
    }


def bird_glide_turn(p):
    w = TAU * p
    bank = 0.42 + 0.08 * math.sin(w)
    return {
        "@move": (0.0, 0.015 * math.sin(w), 0.0),
        "root": (0.02 * math.sin(w), 0.05 * math.sin(w), bank),
        "chest": (0.0, 0.0, 0.06),
        "neck": (0.0, -0.20, 0.0),
        "head": (0.0, -0.18 + 0.06 * math.sin(w), 0.0),
        "tail": (-0.02, 0.0, 0.10 * math.sin(w)),
        "wingL1": (0.0, 0.05, -0.10 + 0.04 * math.sin(w)),
        "wingR1": (0.0, -0.05, 0.24 - 0.04 * math.sin(w)),
        "wingL2": (0.0, 0.0, -0.10 + 0.05 * math.sin(w + 0.9)),
        "wingR2": (0.0, 0.0, 0.12 - 0.05 * math.sin(w + 0.9)),
        "wingL3": (0.0, 0.0, -0.10 + 0.06 * math.sin(w + 1.7)),
        "wingR3": (0.0, 0.0, 0.10 - 0.06 * math.sin(w + 1.7)),
    }


def bird_clips():
    return [
        ("flap", 0.46, 16, bird_flap_fn(0.50, 0.035, 0.70, 1.30, 0.10)),
        ("glide", 2.6, 24, bird_glide),
        ("flapFast", 0.32, 14, bird_flap_fn(0.64, 0.050, 0.85, 1.55, 0.15)),
        ("glideTurn", 2.2, 22, bird_glide_turn),
    ]


# ===========================================================================
# FISH  (carp-sized: length ~0.46 m, forward = +Z, back = olive/dark, flank pale)
# vertex colours are a neutral shading pattern; tint supplies the colour
# ===========================================================================
def fish_body_color(co):
    x, y, z = co[:, 0], co[:, 1], co[:, 2]
    back = np.array([0.40, 0.42, 0.42])
    flank = np.array([0.82, 0.84, 0.84])
    belly = np.array([1.00, 1.00, 1.00])
    t = np.clip((y + 0.09) / 0.17, 0.0, 1.0)[:, None]
    col = belly * (1.0 - t) + flank * t
    t2 = (np.clip(y / 0.08, 0.0, 1.0) * 0.65)[:, None]
    col = col * (1.0 - t2) + back * t2
    gill = (np.exp(-((z - 0.125) / 0.012) ** 2) * 0.18)[:, None]
    col = col * (1.0 - gill) + np.array([0.25, 0.25, 0.25]) * gill
    sn = (np.clip((z - 0.185) / 0.03, 0.0, 1.0) * 0.35)[:, None]
    col = col * (1.0 - sn) + np.array([0.45, 0.45, 0.45]) * sn
    return np.clip(col, 0.0, 1.0)


def fish_fin_color(tip_z, base_c, tip_c):
    base_c = np.asarray(base_c, dtype=float)
    tip_c = np.asarray(tip_c, dtype=float)

    def fn(co):
        t = np.clip((tip_z - co[:, 2]) / 0.10, 0.0, 1.0)[:, None]
        return base_c * (1.0 - t) + tip_c * t

    return fn


def build_fish():
    parts = []
    body = [
        ellipsoid((0, 0.005, 0.0), (0.052, 0.092, 0.185), seg=24, ring=16),
        ellipsoid((0, -0.012, 0.045), (0.046, 0.075, 0.120), seg=20, ring=12),
        ellipsoid((0, 0.0, 0.135), (0.046, 0.072, 0.075), seg=20, ring=14),
        ellipsoid((0, -0.008, 0.200), (0.028, 0.034, 0.032), seg=14, ring=10),
        ellipsoid((0, 0.070, -0.020), (0.020, 0.030, 0.140), seg=14, ring=10),
    ]
    body += limb((0, 0.005, -0.12), (0, 0.004, -0.235), 0.036, 0.018, seg=16)
    obj = join(body, "fish_body")
    fuse(obj, voxel=0.009, smooth_iter=3, smooth_factor=0.5, target_verts=1100)
    parts.append(mesh_part(obj, fish_body_color))

    fin_c = color_const((0.62, 0.64, 0.64))
    tail_c = fish_fin_color(-0.24, (0.55, 0.57, 0.57), (0.82, 0.84, 0.84))
    tail_parts = [
        ellipsoid((0, 0.045, -0.285), (0.007, 0.062, 0.060), rot=(0.55, 0, 0), seg=14, ring=10),
        ellipsoid((0, -0.045, -0.285), (0.007, 0.062, 0.060), rot=(-0.55, 0, 0), seg=14, ring=10),
        ellipsoid((0, 0.0, -0.265), (0.006, 0.040, 0.050), seg=12, ring=8),
    ]
    parts.append(mesh_part(join(tail_parts, "fish_tail"), tail_c, rigid="tail"))
    dorsal = ellipsoid((0, 0.115, -0.035), (0.006, 0.042, 0.085), rot=(0.25, 0, 0), seg=14, ring=10)
    parts.append(mesh_part(dorsal, fin_c, rigid="b2"))
    anal = ellipsoid((0, -0.095, -0.085), (0.005, 0.030, 0.048), rot=(-0.30, 0, 0), seg=14, ring=10)
    parts.append(mesh_part(anal, fin_c, rigid="b2"))
    for sx, bone in ((-1.0, "pecL"), (1.0, "pecR")):
        pec = ellipsoid((sx * 0.050, -0.022, 0.085), (0.034, 0.007, 0.046), rot=(0, sx * 0.45, 0), seg=14, ring=10)
        parts.append(mesh_part(pec, color_const((0.66, 0.68, 0.68)), rigid=bone))
        eye = ellipsoid((sx * 0.038, 0.022, 0.168), (0.012, 0.014, 0.014), seg=12, ring=8)
        parts.append(mesh_part(eye, color_const((0.04, 0.035, 0.035)), rigid="root"))

    bones = [
        ("root", None, (0, 0.0, 0.16), (0, 0.0, 0.07), 0.17),
        ("b1", "root", (0, 0.0, 0.07), (0, 0.0, -0.03), 0.17),
        ("b2", "b1", (0, 0.0, -0.03), (0, 0.0, -0.13), 0.15),
        ("b3", "b2", (0, 0.0, -0.13), (0, 0.0, -0.235), 0.12),
        ("tail", "b3", (0, 0.0, -0.235), (0, 0.0, -0.35), 0.14),
        ("pecL", "root", (-0.040, -0.02, 0.09), (-0.085, -0.035, 0.045), 0.075),
        ("pecR", "root", (0.040, -0.02, 0.09), (0.085, -0.035, 0.045), 0.075),
    ]
    return parts, bones


# ---- fish animation clips ------------------------------------------------
def fish_swim(a1, a2, a3, a4, root_amp, pec, lag=1.0):
    def fn(p):
        w = TAU * p
        return {
            "root": (0.0, root_amp * math.sin(w + 0.6), 0.0),
            "b1": (0.0, a1 * math.sin(w), 0.0),
            "b2": (0.0, a2 * math.sin(w - lag), 0.0),
            "b3": (0.0, a3 * math.sin(w - 2.0 * lag), 0.0),
            "tail": (0.0, a4 * math.sin(w - 3.0 * lag), 0.0),
            "pecL": (0.0, pec * math.sin(2.0 * w), 0.0),
            "pecR": (0.0, -pec * math.sin(2.0 * w), 0.0),
        }
    return fn


def fish_hover(p):
    w = TAU * p
    return {
        "root": (0.02 * math.sin(w), 0.02 * math.sin(w + 1.0), 0.0),
        "b1": (0.0, 0.035 * math.sin(w), 0.0),
        "b2": (0.0, 0.055 * math.sin(w - 0.9), 0.0),
        "b3": (0.0, 0.070 * math.sin(w - 1.8), 0.0),
        "tail": (0.0, 0.110 * math.sin(w - 2.7), 0.0),
        "pecL": (0.0, 0.30 * math.sin(2.0 * w), 0.22 * math.cos(2.0 * w)),
        "pecR": (0.0, -0.30 * math.sin(2.0 * w), -0.22 * math.cos(2.0 * w)),
    }


def fish_turn(p):
    w = TAU * p
    bend = math.sin(w)
    return {
        "root": (0.0, 0.30 * bend, 0.0),
        "b1": (0.0, 0.20 * math.sin(w - 0.6), 0.0),
        "b2": (0.0, 0.24 * math.sin(w - 1.2), 0.0),
        "b3": (0.0, 0.30 * math.sin(w - 1.8), 0.0),
        "tail": (0.0, 0.34 * math.sin(w - 2.4), 0.0),
        "pecL": (0.0, 0.35, 0.15),
        "pecR": (0.0, -0.10, 0.0),
    }


def fish_clips():
    return [
        ("cruise", 1.05, 18, fish_swim(0.06, 0.11, 0.17, 0.28, 0.03, 0.25)),
        ("dart", 0.44, 14, fish_swim(0.10, 0.20, 0.32, 0.50, 0.05, 0.45, lag=1.15)),
        ("hover", 1.6, 20, fish_hover),
        ("turn", 1.0, 16, fish_turn),
    ]


# ---------------------------------------------------------------------------
# update: keep per-axis centre/half in the species dict (used by preview + loader)
# ---------------------------------------------------------------------------
_orig_finish = finish_species


def finish_species(name, parts, bone_defs, clip_defs, seed=1):  # noqa: F811
    sp = _orig_finish(name, parts, bone_defs, clip_defs, seed)
    return sp


# ===========================================================================
# build dispatch
# ===========================================================================
BUILDERS = {
    "fish": (build_fish, fish_clips),
    "bird": (build_bird, bird_clips),
    "rabbit": (build_rabbit, rabbit_clips),
    "deer": (build_deer, deer_clips),
}


def build_kind(name):
    reset_scene()
    builder, clips_fn = BUILDERS[name]
    parts, bones = builder()
    return finish_species(name, parts, bones, clips_fn())


def reset_scene():
    bpy.ops.wm.read_factory_settings(use_empty=True)


def decode_pos(sp, clip, frame):
    center = np.asarray(sp["center"], dtype=float)
    half = np.asarray(sp["half"], dtype=float)
    w = sp["clips"][clip]["frames"][frame]
    ux = (w[:, 0] & 0xFFFF).astype(np.int32)
    uy = (w[:, 0] >> 16).astype(np.int32)
    uz = (w[:, 1] & 0xFFFF).astype(np.int32)

    def s16(v):
        return np.where(v >= 32768, v - 65536, v).astype(np.float64) / 32767.0

    return np.stack([s16(ux), s16(uy), s16(uz)], axis=1) * half[None, :] + center[None, :]


def eng_to_blender(co):
    """Engine (+X right, +Y up, +Z forward) -> Blender (+X right, +Y back, +Z up)."""
    return np.stack([co[:, 0], -co[:, 2], co[:, 1]], axis=1)


# ===========================================================================
# preview contact sheets (optional, --preview)
# ===========================================================================
def make_material():
    mat = bpy.data.materials.new("FaunaPreviewMat")
    mat.use_nodes = True
    nt = mat.node_tree
    bsdf = None
    for n in nt.nodes:
        if n.type == "BSDF_PRINCIPLED":
            bsdf = n
            break
    if bsdf is not None:
        attr = nt.nodes.new("ShaderNodeVertexColor")
        attr.layer_name = "Col"
        nt.links.new(attr.outputs["Color"], bsdf.inputs["Base Color"])
        bsdf.inputs["Roughness"].default_value = 0.75
    return mat


def make_sheet_object(name, sp, clip_index, samples, spacing, mat):
    tri = sp["tr"].astype(np.int64)
    nv = len(sp["co"])
    cos = []
    for i, fr in enumerate(samples):
        p = decode_pos(sp, clip_index, fr)
        p[:, 0] += spacing * i
        cos.append(eng_to_blender(p))
    co = np.concatenate(cos, axis=0)
    tr = np.concatenate([tri + i * nv for i in range(len(samples))], axis=0)
    me = bpy.data.meshes.new(name)
    me.from_pydata(co.tolist(), [], tr.tolist())
    me.validate()
    me.update()
    attr = me.color_attributes.new(name="Col", type="FLOAT_COLOR", domain="POINT")
    lin = srgb_to_linear(np.asarray(sp["col"], dtype=np.float64))
    rgba = np.concatenate([lin, np.ones((nv, 1))], axis=1).astype(np.float32)
    allc = np.tile(rgba, (len(samples), 1))
    attr.data.foreach_set("color", allc.reshape(-1))
    me.color_attributes.active_color = attr
    obj = bpy.data.objects.new(name, me)
    bpy.context.scene.collection.objects.link(obj)
    obj.data.materials.append(mat)
    for poly in me.polygons:
        poly.use_smooth = True
    return obj


def setup_preview_scene():
    scn = bpy.context.scene
    scn.render.resolution_x = 1100
    scn.render.resolution_y = 420
    scn.render.resolution_percentage = 100
    scn.render.image_settings.file_format = "PNG"
    scn.render.film_transparent = False
    world = bpy.data.worlds.new("PreviewWorld")
    scn.world = world
    world.use_nodes = True
    bg = world.node_tree.nodes.get("Background")
    if bg is not None:
        bg.inputs[0].default_value = (0.45, 0.55, 0.68, 1.0)
        bg.inputs[1].default_value = 0.8
    bpy.ops.mesh.primitive_plane_add(size=80.0, location=(0.0, 0.0, 0.0))
    ground = bpy.context.active_object
    gmat = bpy.data.materials.new("Ground")
    gmat.use_nodes = True
    for n in gmat.node_tree.nodes:
        if n.type == "BSDF_PRINCIPLED":
            n.inputs["Base Color"].default_value = (0.36, 0.40, 0.33, 1.0)
            n.inputs["Roughness"].default_value = 0.95
    ground.data.materials.append(gmat)
    cam_data = bpy.data.cameras.new("PreviewCam")
    cam_data.lens = 55
    cam = bpy.data.objects.new("PreviewCam", cam_data)
    scn.collection.objects.link(cam)
    scn.camera = cam
    sun_data = bpy.data.lights.new("PreviewSun", "SUN")
    sun_data.energy = 3.2
    sun_data.angle = math.radians(8.0)
    sun = bpy.data.objects.new("PreviewSun", sun_data)
    scn.collection.objects.link(sun)
    sun.rotation_euler = (math.radians(48.0), math.radians(8.0), math.radians(35.0))
    fill_data = bpy.data.lights.new("PreviewFill", "SUN")
    fill_data.energy = 1.1
    fill = bpy.data.objects.new("PreviewFill", fill_data)
    scn.collection.objects.link(fill)
    fill.rotation_euler = (math.radians(60.0), 0.0, math.radians(-120.0))
    try:
        scn.render.engine = "BLENDER_WORKBENCH"
        sh = scn.display.shading
        sh.light = "STUDIO"
        sh.color_type = "VERTEX"
        sh.show_shadows = True
        sh.show_cavity = True
        sh.cavity_type = "BOTH"
    except Exception as exc:  # pragma: no cover
        print("[fauna] workbench setup failed:", exc)
        scn.render.engine = "CYCLES"
        scn.cycles.samples = 16
    return cam


PREVIEW_CFG = {
    "fish": {"spacing": 0.44, "target_y": 0.02, "target_h": 0.02, "dist": 1.55, "cam": (0.55, -1.35, 0.55), "lens": 60},
    "bird": {"spacing": 0.90, "target_y": 0.05, "target_h": 0.05, "dist": 3.30, "cam": (0.95, -2.95, 1.05), "lens": 52},
    "rabbit": {"spacing": 0.44, "target_y": 0.02, "target_h": 0.16, "dist": 1.55, "cam": (0.75, -1.40, 0.55), "lens": 55},
    "deer": {"spacing": 1.30, "target_y": 0.20, "target_h": 0.85, "dist": 5.60, "cam": (2.20, -4.90, 1.85), "lens": 48},
}


def render_previews(species):
    os.makedirs(PREVIEW_DIR, exist_ok=True)
    for sp in species:
        name = sp["name"]
        cfg = PREVIEW_CFG[name]
        reset_scene()
        cam = setup_preview_scene()
        mat = make_material()
        nclip = len(sp["clips"])
        for ci in range(nclip):
            nf = len(sp["clips"][ci]["frames"])
            samples = sorted(set(int(round(f * (nf - 1))) for f in (0.0, 0.30, 0.55, 0.80)))
            while len(samples) < 4:
                samples.append(samples[-1])
            obj = make_sheet_object("%s_%d" % (name, ci), sp, ci, samples, cfg["spacing"], mat)
            cx = cfg["spacing"] * 0.5 * (len(samples) - 1)
            tx = cx
            ty = cfg["cam"][1] * 0.45
            tz = cfg["target_h"]
            cam.location = (tx + cfg["cam"][0], ty + cfg["cam"][1], tz + cfg["cam"][2])
            look = Vector((tx, 0.0, tz)) - Vector(cam.location)
            cam.rotation_euler = look.to_track_quat("-Z", "Y").to_euler()
            cam.data.lens = cfg["lens"]
            out = os.path.join(PREVIEW_DIR, "%s_%d_%s.png" % (name, ci, sp["clips"][ci].get("name", "c%d" % ci)))
            bpy.context.scene.render.filepath = out
            try:
                bpy.ops.render.render(write_still=True)
            except Exception as exc:  # pragma: no cover
                print("[fauna] render failed (%s), retry with CYCLES: %s" % (out, exc))
                scn = bpy.context.scene
                scn.render.engine = "CYCLES"
                scn.cycles.samples = 12
                bpy.ops.render.render(write_still=True)
            print("[fauna] preview", out)
            bpy.data.objects.remove(obj, do_unlink=True)


def save_blend(species):
    """Save rest-pose meshes (engine -> Blender coords) so the assets can be inspected / edited."""
    reset_scene()
    for sp in species:
        reset_scene() if False else None
    # one scene, one object per species laid out along X
    xoff = 0.0
    mat = None
    for sp in species:
        co = eng_to_blender(np.asarray(sp["co"], dtype=np.float64).copy())
        co[:, 0] += xoff
        xoff += 2.6
        tri = sp["tr"].astype(np.int64)
        me = bpy.data.meshes.new(sp["name"])
        me.from_pydata(co.tolist(), [], tri.tolist())
        me.validate()
        me.update()
        attr = me.color_attributes.new(name="Col", type="FLOAT_COLOR", domain="POINT")
        lin = srgb_to_linear(np.asarray(sp["col"], dtype=np.float64))
        rgba = np.concatenate([lin, np.ones((len(lin), 1))], axis=1).astype(np.float32)
        attr.data.foreach_set("color", rgba.reshape(-1))
        obj = bpy.data.objects.new(sp["name"], me)
        bpy.context.scene.collection.objects.link(obj)
        for poly in me.polygons:
            poly.use_smooth = True
        obj["engine_origin_x"] = xoff - 2.6
    os.makedirs(BLEND_DIR, exist_ok=True)
    path = os.path.join(BLEND_DIR, "fauna_rest.blend")
    bpy.ops.wm.save_as_mainfile(filepath=path)
    print("[fauna] saved", path)


def main():
    argv = sys.argv
    extra = argv[argv.index("--") + 1:] if "--" in argv else []
    do_preview = "--preview" in extra
    only = None
    if "--only" in extra:
        only = extra[extra.index("--only") + 1]
    t0 = time.time()
    names = [only] if only else list(KINDS)
    species = {}
    for name in names:
        t1 = time.time()
        species[name] = build_kind(name)
        print("[fauna] built %s in %.1f s" % (name, time.time() - t1))
    if only is None:
        ordered = [species[k] for k in KINDS]
        total = export_binary(ordered, BIN_PATH)
        print("[fauna] wrote %s (%d bytes, %d words alpha)" % (BIN_PATH, total, (total - HEADER_WORDS * 4) // 4))
        save_blend(ordered)
    if do_preview:
        render_previews([species[k] for k in names])
    print("[fauna] done in %.1f s" % (time.time() - t0))


if __name__ == "__main__":
    main()
