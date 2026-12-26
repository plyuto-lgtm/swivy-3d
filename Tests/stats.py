#!/usr/bin/env python3
"""Reads what meshc wrote: size, triangles, volume and colors. Usage: stats.py <file.mesh>..."""
import json, struct, sys
for path in sys.argv[1:]:
    d = open(path, 'rb').read()
    at, size = struct.unpack_from('<2Q', d, 8)
    h = json.loads(d[at:at + size])
    lo, hi, vol, colors = [9e9] * 3, [-9e9] * 3, 0, {}
    for m in h['meshes']:
        s, v = m['stride'], m['vertices']
        P = [struct.unpack_from('<3f', d, v + i * s) for i in range(m['vertexCount'])]
        I = struct.unpack_from(f"<{m['indexCount']}I", d, m['idx']) if m['idx'] else range(m['indexCount'])
        base = h['materials'][m['material']]['base']
        C = [struct.unpack_from('<3e' if m.get('half') else '<3f', d, v + i * s + m['col']) for i in range(m['vertexCount'])] if m.get('col') else None
        for i in I:
            c = tuple(round(255 * (12.92 * q if q <= .0031308 else 1.055 * q ** (1 / 2.4) - .055)) for q in (C[i] if C else base[:3]))
            colors[c] = colors.get(c, 0) + 1
        for i in set(I): lo = [min(a, b) for a, b in zip(lo, P[i])]; hi = [max(a, b) for a, b in zip(hi, P[i])]
        if not m['points']:
            for k in range(0, len(I), 3):
                a, b, c = (P[i] for i in I[k:k + 3])
                vol += (a[0] * (b[1] * c[2] - b[2] * c[1]) + a[1] * (b[2] * c[0] - b[0] * c[2]) + a[2] * (b[0] * c[1] - b[1] * c[0])) / 6
    r = lambda v: [round(x, 3) for x in v]
    print(f"{path.split('/')[-1]:16} {h['up']}-up tris {h['triangles']} points {h['points']} size {r(lo)}..{r(hi)} volume {vol:.3f} colors {dict(sorted(colors.items(), key=lambda c: -c[1])[:3])} layers {[l['name'] for l in h['layers']][:4]} {'original' if h['original'] else 'plain'} {h['notice']}")
