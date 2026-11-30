#!/usr/bin/env python3
"""Study the translucent sort offline: python3 trans_order.py trans01.bin [more.bin]

The PowerVR sorts translucent pixels by exact depth (1/w, bigger nearer), layers at one depth in the order sent.
This reads a frame dumped by rd_gx_dump_trans (mvc2.cfg "snapshots = on", the snapshot chord), builds that exact
per-pixel order on a grid, and counts the pixels where each candidate drawing order differs from it.
"""
import struct, sys
import numpy as np

STEP = 2          # grid pixels
TIE = 2e-6        # relative: depths this close are one layer (sent order)

def load(path):
    d = open(path, 'rb').read()
    assert d[:4] == b'TRD1'
    n, ns, ng = struct.unpack('>III', d[4:16])
    o = 16
    states = []
    for _ in range(ns):
        b = d[o:o + 24]; o += 24
        states.append(dict(depth=b[0], zwrite=b[1], src=b[2], dst=b[3], shading=b[4], use_alpha=b[5], tex_alpha=b[6], cull=b[7],
                           flat=b[8], origin=b[9], bilinear=b[10], offset=b[11], tw=b[12] << 8 | b[13], th=b[14] << 8 | b[15], fmt=b[16]))
    tris = []
    for _ in range(n):
        st, grp = struct.unpack('>HH', d[o:o + 4])
        v = [struct.unpack('>5f2I', d[o + 4 + k * 28:o + 4 + (k + 1) * 28]) for k in range(3)]
        o += 88
        tris.append(dict(state=st, group=grp, v=v))
    groups = []
    for _ in range(ng):
        groups.append(struct.unpack('>II', d[o:o + 8])); o += 8
    return states, tris, groups

def plane(t):
    (x0, y0, z0, *_), (x1, y1, z1, *_), (x2, y2, z2, *_) = t['v']
    area = (x1 - x0) * (y2 - y0) - (x2 - x0) * (y1 - y0)
    if area == 0:
        return None
    zx = ((z1 - z0) * (y2 - y0) - (z2 - z0) * (y1 - y0)) / area
    zy = ((z2 - z0) * (x1 - x0) - (z1 - z0) * (x2 - x0)) / area
    return zx, zy, z0 - zx * x0 - zy * y0, area

def raster(t, pl):
    """grid pixels (xs, ys, z) covered by the triangle"""
    (x0, y0, *_), (x1, y1, *_), (x2, y2, *_) = t['v']
    xmin, xmax = max(0, int(min(x0, x1, x2))), min(639, int(max(x0, x1, x2)) + 1)
    ymin, ymax = max(0, int(min(y0, y1, y2))), min(479, int(max(y0, y1, y2)) + 1)
    if xmin > xmax or ymin > ymax:
        return None
    xs, ys = np.meshgrid(np.arange(xmin - xmin % STEP, xmax + 1, STEP) + 0.5, np.arange(ymin - ymin % STEP, ymax + 1, STEP) + 0.5)
    e0 = (x1 - x0) * (ys - y0) - (y1 - y0) * (xs - x0)
    e1 = (x2 - x1) * (ys - y1) - (y2 - y1) * (xs - x1)
    e2 = (x0 - x2) * (ys - y2) - (y0 - y2) * (xs - x2)
    inside = ((e0 >= 0) & (e1 >= 0) & (e2 >= 0)) | ((e0 <= 0) & (e1 <= 0) & (e2 <= 0))
    xs, ys = xs[inside], ys[inside]
    if xs.size == 0:
        return None
    zx, zy, c, _ = pl
    return xs.astype(int), ys.astype(int), zx * xs + zy * ys + c

def candidate_orders(states, tris, groups):
    n = len(tris)
    mean = [sum(v[2] for v in t['v']) / 3 for t in tris]
    org = [states[t['state']]['origin'] if t['state'] < len(states) else 2 for t in tris]
    out = {}
    out['sent'] = list(range(n))
    out['mean z (exact)'] = sorted(range(n), key=lambda i: (mean[i], i))
    # the rule in rd_gx.c now: runs by origin, sprites 4e-6, menu models 0.5%, far scene models the range step
    def runs(tol_of):
        idx = sorted(range(n), key=lambda i: (mean[i], i))
        grp, anchor, a_org, g = {}, mean[idx[0]], org[idx[0]], 0
        for i in idx:
            if mean[i] > anchor + tol_of(anchor, org[i], a_org):
                anchor, a_org, g = mean[i], org[i], g + 1
            grp[i] = g
        return sorted(range(n), key=lambda i: (grp[i], i))
    zr = max(mean) - min(mean) if mean else 0
    def rd_gx_now(anchor, o, ao):
        step = anchor * 4e-6
        if o == ao == 1:
            step = anchor * 5e-3
        elif o == ao == 0 and anchor < 4e-3:
            step = max(step, zr * 5e-4)
        return step
    out['rd_gx now'] = runs(rd_gx_now)
    return out

def main():
    for path in sys.argv[1:]:
        states, tris, groups = load(path)
        n = len(tris)
        print(f'{path}: {n} translucent triangles, {len(states)} states, {len(groups)} groups')
        planes = [plane(t) for t in tris]
        pix = {}
        for i, t in enumerate(tris):
            if planes[i] is None:
                continue
            r = raster(t, planes[i])
            if r is None:
                continue
            for x, y, z in zip(*r):
                pix.setdefault((x, y), []).append((i, z))
        cands = candidate_orders(states, tris, groups)
        pos = {k: {t: p for p, t in enumerate(v)} for k, v in cands.items()}
        bad = {k: 0 for k in cands}
        worst = {k: {} for k in cands}
        total = 0
        for (x, y), lst in pix.items():
            if len(lst) < 2:
                continue
            total += 1
            # truth: far to near by z; within TIE of the layer's first, the order sent
            lst.sort(key=lambda e: e[1])
            truth, anchor = [], None
            layers = []
            for i, z in lst:
                if anchor is None or z > anchor * (1 + TIE) + 1e-12:
                    layers.append([]); anchor = z
                layers[-1].append(i)
            truth = [i for layer in layers for i in sorted(layer)]
            for k in cands:
                p = [pos[k][i] for i in truth]
                for a in range(len(p) - 1):
                    if p[a] > p[a + 1]:
                        bad[k] += 1
                        key = (truth[a], truth[a + 1])
                        worst[k][key] = worst[k].get(key, 0) + 1
                        break
        print(f'  {total} grid pixels with two or more layers')
        for k in cands:
            top = sorted(worst[k].items(), key=lambda kv: -kv[1])[:4]
            desc = ', '.join(f'tri {a}(g{tris[a]["group"]}) before {b}(g{tris[b]["group"]}): {c}px' for (a, b), c in top)
            print(f'  {k:16s} misordered pixels: {bad[k]:6d}   {desc}')

if __name__ == '__main__':
    main()
