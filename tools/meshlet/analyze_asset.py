import struct, sys, math

def read_header(buf):
    return struct.unpack_from("<8I", buf, 0)

def main(argv):
    if len(argv) < 2:
        print("usage: analyze_asset.py <file.idx>")
        return 2
    path = argv[1]
    buf = open(path, "rb").read()
    magic, version, ncluster, nvertex, nindex, lod, src_tris, flags = read_header(buf)
    if magic != 0x4C43534D:
        print("bad magic %08x" % magic)
        return 1
    coff = 32
    voff = coff + ncluster * 48
    ioff = voff + nvertex * 12
    attrs = (flags & 1) != 0
    print("file      : %s" % path)
    print("header    : version=%d clusters=%d vertices=%d indices=%d lod=%d srcTris=%d flags=0x%x"
          % (version, ncluster, nvertex, nindex, lod, src_tris, flags))
    verts = [struct.unpack_from("<3f", buf, voff + i * 12) for i in range(nvertex)]

    levels = {}
    for ci in range(ncluster):
        w0, w1, vo, ix = struct.unpack_from("<4I", buf, coff + ci * 48)
        tc = w1 & 0xFF
        lvl = (w1 >> 12) & 0xF
        area = 0.0
        signed = [0.0, 0.0, 0.0]
        edges = {}
        keys = set()
        for k in range(tc):
            o = ioff + ix + k * 3
            a = verts[vo + buf[o]]
            b = verts[vo + buf[o + 1]]
            c = verts[vo + buf[o + 2]]
            keys.add(tuple(sorted((a, b, c))))
            ux, uy, uz = b[0] - a[0], b[1] - a[1], b[2] - a[2]
            vx, vy, vz = c[0] - a[0], c[1] - a[1], c[2] - a[2]
            cx = uy * vz - uz * vy
            cy = uz * vx - ux * vz
            cz = ux * vy - uy * vx
            area += 0.5 * math.sqrt(cx * cx + cy * cy + cz * cz)
            signed[0] += 0.5 * cx
            signed[1] += 0.5 * cy
            signed[2] += 0.5 * cz
            for t in range(3):
                p = (a, b, c)[t]
                q = (a, b, c)[(t + 1) % 3]
                key = (p, q) if p < q else (q, p)
                edges[key] = edges.get(key, 0) + 1
        boundary = sum(1 for v in edges.values() if v == 1)
        nonmanifold = sum(1 for v in edges.values() if v > 2)
        st = levels.setdefault(lvl, {"n": 0, "tris": 0, "area": 0.0, "signed": [0.0, 0.0, 0.0],
                                     "boundary": 0, "nonmanifold": 0, "dup": 0, "maxv": 0, "maxt": 0})
        st["n"] += 1
        st["tris"] += tc
        st["area"] += area
        for i in range(3):
            st["signed"][i] += signed[i]
        st["boundary"] += boundary
        st["nonmanifold"] += nonmanifold
        st["dup"] += tc - len(keys)
        st["maxv"] = max(st["maxv"], w0 & 0x3FFF)
        st["maxt"] = max(st["maxt"], tc)

    base_area = levels.get(0, {}).get("area", 0.0)
    axis = 1
    if levels:
        best = max(levels.values(), key=lambda s: abs(s["signed"][1]))
        axis = max(range(3), key=lambda i: abs(best["signed"][i]))
    print("axis      : signed area measured along axis %d" % axis)
    print()
    print("level | clusters |      tris |     |area| | area/ref | signed/|area| | boundary | nonManifold | dupTris | maxVerts | maxTris")
    for lvl in sorted(levels):
        s = levels[lvl]
        ratio = (s["area"] / base_area) if base_area > 0 else 0.0
        signed = s["signed"][axis]
        fold = (signed / s["area"]) if s["area"] > 0 else 0.0
        print("%5d | %8d | %9d | %10.1f | %8.3f | %14.3f | %8d | %11d | %7d | %8d | %7d"
              % (lvl, s["n"], s["tris"], s["area"], ratio, fold, s["boundary"],
                 s["nonmanifold"], s["dup"], s["maxv"], s["maxt"]))
    print()
    warn = 0
    for lvl in sorted(levels):
        if lvl == 0:
            continue
        s = levels[lvl]
        ratio = (s["area"] / base_area) if base_area > 0 else 0.0
        signed = s["signed"][axis]
        fold = (signed / s["area"]) if s["area"] > 0 else 0.0
        if ratio < 0.95 or ratio > 1.05:
            print("WARN level %d: area is %.3fx the reference level (should be ~1.0)" % (lvl, ratio))
            warn += 1
        if fold < 0.5:
            print("WARN level %d: signed/|area| = %.3f, the patch is folded over itself" % (lvl, fold))
            warn += 1
        if s["nonmanifold"] > 0:
            print("WARN level %d: %d non-manifold edges" % (lvl, s["nonmanifold"]))
            warn += 1
        if s["dup"] > 0:
            print("WARN level %d: %d duplicate triangles by position" % (lvl, s["dup"]))
            warn += 1
    print("result    : %s (%d warning(s))" % ("ok" if warn == 0 else "suspicious", warn))
    return 0

if __name__ == "__main__":
    sys.exit(main(sys.argv))
