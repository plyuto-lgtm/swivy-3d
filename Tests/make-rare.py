#!/usr/bin/env python3
"""Writes one small file for every rare format: a letter F with an orange front, blue sides and a known size.
Usage: make-rare.py <out dir>"""
import gzip, io, math, os, struct, sys, zipfile
out = sys.argv[1]; os.makedirs(out, exist_ok=True)
def put(name, data):
    with open(os.path.join(out, name), 'wb') as f: f.write(data.encode() if isinstance(data, str) else data)

# The F stands up. Width 3, height 5, thickness 1. Volume 8.
F = [(0, 0), (1, 0), (1, 2), (2, 2), (2, 3), (1, 3), (1, 4), (3, 4), (3, 5), (0, 5)]
N = len(F)
ORANGE, BLUE = (1.0, 0.5, 0.0), (0.0, 0.25, 1.0)
def solid(up):  # points, and polygons that turn left when seen from outside; the front looks at the viewer
    p = [(x, y, 1) for x, y in F] + [(x, y, 0) for x, y in F]
    if up == 'z': p = [(x, -z, y) for x, y, z in p]
    faces = [(list(range(N)), ORANGE), (list(range(2 * N - 1, N - 1, -1)), BLUE)]
    faces += [([(i + 1) % N, i, i + N, (i + 1) % N + N], BLUE) for i in range(N)]
    return p, faces
def tris(faces):  # simple cuts of the F, so formats with triangles only don't need a cutter
    cut = [(0, 1, 2), (0, 2, 5), (2, 3, 4), (2, 4, 5), (0, 5, 6), (0, 6, 9), (6, 7, 8), (6, 8, 9)]
    for f, c in faces:
        if len(f) == 4: yield (f[0], f[1], f[2]), c; yield (f[0], f[2], f[3]), c
        elif f[0] == 0: yield from ((t, c) for t in cut)
        else: yield from (((a + N, c2 + N, b + N), c) for a, b, c2 in cut)
Z, ZF = solid('z'); Y, YF = solid('y')
ZT, YT = list(tris(ZF)), list(tris(YF))
nums = lambda rows, sep=', ': sep.join(' '.join(f'{v:g}' for v in r) for r in rows)
b255 = lambda c: [round(v * 255) for v in c]

# OFF, with polygons
put('f.off', f'OFF\n# test\n{len(Z)} {len(ZF)} 0\n' + ''.join(f'{x} {y} {z}\n' for x, y, z in Z) +
    ''.join(f'{len(f)} {" ".join(map(str, f))} {" ".join(map(str, b255(c)))}\n' for f, c in ZF))

# 3DS
def chunk(i, data): return struct.pack('<HI', i, len(data) + 6) + data
def mat3ds(name, c): return chunk(0xAFFF, chunk(0xA000, name + b'\0') + chunk(0xA020, chunk(0x0011, bytes(b255(c)))))
face = struct.pack('<H', len(ZT)) + b''.join(struct.pack('<4H', *t, 7) for t, _ in ZT)
for name, c in ((b'orange', ORANGE), (b'blue', BLUE)):
    use = [i for i, (_, k) in enumerate(ZT) if k == c]
    face += chunk(0x4130, name + b'\0' + struct.pack(f'<H{len(use)}H', len(use), *use))
mesh = chunk(0x4100, chunk(0x4110, struct.pack('<H', len(Z)) + b''.join(struct.pack('<3f', *p) for p in Z)) + chunk(0x4120, face))
put('f.3ds', chunk(0x4D4D, chunk(2, struct.pack('<I', 3)) + chunk(0x3D3D, mat3ds(b'orange', ORANGE) + mat3ds(b'blue', BLUE) + chunk(0x4000, b'Letter\0' + mesh))))

# AMF, plain and zipped, with a constellation that turns and moves
amf = '<?xml version="1.0"?><amf unit="millimeter"><material id="1"><color><r>1</r><g>0.5</g><b>0</b></color></material><material id="2"><color><r>0</r><g>0.25</g><b>1</b></color></material>'
amf += '<object id="0"><metadata type="name">Letter</metadata><mesh><vertices>' + ''.join(f'<vertex><coordinates><x>{x}</x><y>{y}</y><z>{z}</z></coordinates></vertex>' for x, y, z in Z) + '</vertices>'
for i, c in ((1, ORANGE), (2, BLUE)): amf += f'<volume materialid="{i}">' + ''.join(f'<triangle><v1>{a}</v1><v2>{b}</v2><v3>{d}</v3></triangle>' for (a, b, d), k in ZT if k == c) + '</volume>'
amf += '</mesh></object>'
put('f.amf', amf + '</amf>')
zipped = io.BytesIO()
with zipfile.ZipFile(zipped, 'w', zipfile.ZIP_DEFLATED) as z: z.writestr('f.amf', amf + '<constellation id="9"><instance objectid="0"><deltax>10</deltax><rz>90</rz></instance></constellation></amf>')
put('turned.amf', zipped.getvalue())

# LightWave: left-handed, so Z is turned and polygons are clockwise
def iff(tag, d): return tag + struct.pack('>I', len(d)) + d + b'\0' * (len(d) % 2)
def even(s): s += b'\0'; return s + b'\0' * (len(s) % 2)
def sub(tag, d): return tag + struct.pack('>H', len(d)) + d
surf = lambda n, c: iff(b'SURF', even(n) + even(b'') + sub(b'COLR', struct.pack('>3fH', *c, 0)))
put('f.lwo', iff(b'FORM', b'LWO2' + iff(b'TAGS', even(b'orange') + even(b'blue')) + iff(b'LAYR', struct.pack('>HH3f', 0, 0, 0, 0, 0) + even(b'Letter')) +
    iff(b'PNTS', b''.join(struct.pack('>3f', x, y, -z) for x, y, z in Y)) +
    iff(b'POLS', b'FACE' + b''.join(struct.pack(f'>{len(f) + 1}H', len(f), *reversed(f)) for f, _ in YF)) +
    iff(b'PTAG', b'SURF' + b''.join(struct.pack('>HH', i, 0 if c == ORANGE else 1) for i, (_, c) in enumerate(YF))) + surf(b'orange', ORANGE) + surf(b'blue', BLUE)))

# MagicaVoxel: 3 x 1 x 5 blocks, and the same one again, moved and turned
def vox(tag, d, kids=b''): return tag + struct.pack('<II', len(d), len(kids)) + d + kids
cells = [(0, 0, z) for z in range(5)] + [(1, 0, 2), (1, 0, 4), (2, 0, 4)]
body = vox(b'SIZE', struct.pack('<3I', 3, 1, 5)) + vox(b'XYZI', struct.pack('<I', len(cells)) + b''.join(bytes((*c, 1 if c[2] < 4 else 2)) for c in cells))
pal = vox(b'RGBA', bytes((255, 128, 0, 255, 0, 64, 255, 255)) + bytes(254 * 4))
put('f.vox', b'VOX ' + struct.pack('<I', 150) + vox(b'MAIN', b'', body + pal))
txt = lambda s: struct.pack('<I', len(s)) + s
dic = lambda **k: struct.pack('<I', len(k)) + b''.join(txt(a.encode()) + txt(b.encode()) for a, b in k.items())
trn = lambda i, kid, name, frame: vox(b'nTRN', struct.pack('<I', i) + dic(**({'_name': name} if name else {})) + struct.pack('<iiII', kid, -1, 0, 1) + frame)
# _r = 0b0010001: row 0 takes column 1, row 1 takes column 0 with a minus, so it turns around Z
nodes = trn(0, 1, '', dic()) + vox(b'nGRP', struct.pack('<I', 1) + dic() + struct.pack('<III', 2, 2, 4)) + trn(2, 3, 'First', dic(_t='0 0 2')) + vox(b'nSHP', struct.pack('<I', 3) + dic() + struct.pack('<II', 1, 0) + dic())
nodes += trn(4, 5, 'Turned', dic(_t='10 0 2', _r=str(0b0100001 | 0b0000000))) + vox(b'nSHP', struct.pack('<I', 5) + dic() + struct.pack('<II', 1, 0) + dic())
put('scene.vox', b'VOX ' + struct.pack('<I', 200) + vox(b'MAIN', b'', body + nodes + pal))

# VRML 2, X3D (XML, text, packed), VRML 1, Inventor
idx = ' '.join(' '.join(map(str, f)) + ' -1' for f, _ in YF)
fc = ' '.join('0' if c == ORANGE else '1' for _, c in YF)
v2 = f'''#VRML V2.0 utf8
PROTO Extra [ field SFFloat size 1 ] {{ Group {{ children [ ] }} }}
DEF Letter Transform {{ translation 1 0 0 scale 2 2 2 children [ Shape {{
  appearance Appearance {{ material DEF M Material {{ diffuseColor .5 .5 .5 }} }}
  geometry IndexedFaceSet {{ coord DEF C Coordinate {{ point [ {nums(Y)} ] }} coordIndex [ {idx} ]
    color Color {{ color [ 1 .5 0, 0 .25 1 ] }} colorIndex [ {fc} ] colorPerVertex FALSE convex FALSE solid TRUE }} }} ] }}
'''
put('f.wrl', v2); put('f.wrz', gzip.compress(v2.encode()))
prim = '''#VRML V2.0 utf8
Shape { appearance DEF A Appearance { material Material { diffuseColor 1 .5 0 } } geometry Box { size 2 2 2 } }
Transform { translation 4 0 0 rotation 0 0 1 1.5708 children Shape { appearance USE A geometry Cylinder { radius 1 height 3 } } }
Transform { translation 8 0 0 children [ Shape { appearance Appearance { material Material { diffuseColor 0 .25 1 transparency .5 } } geometry Sphere { radius 1.5 } } ] }
Transform { translation 12 0 0 children [ Shape { geometry Cone { bottomRadius 1 height 2 } } ] }
Transform { translation 14 0 0 children [ Shape { appearance USE A geometry ElevationGrid { xDimension 3 zDimension 3 height [ 0 0 0 0 1 0 0 0 0 ] } } ] }
Switch { choice [ Shape { geometry Box { size 100 100 100 } } ] whichChoice -1 }
'''
put('shapes.wrl', prim)
x3 = f'''<?xml version="1.0"?><X3D version="3.3"><head><meta name="a" content="b"/></head><Scene><Transform DEF="Letter" translation="1 0 0"><Shape><Appearance><Material diffuseColor="1 1 1"/></Appearance>
<IndexedFaceSet coordIndex="{idx}" colorIndex="{fc}" colorPerVertex="false" convex="false"><Coordinate point="{nums(Y)}"/><Color color="1 .5 0, 0 .25 1"/></IndexedFaceSet></Shape></Transform></Scene></X3D>'''
put('f.x3d', x3); put('f.x3dz', gzip.compress(x3.encode()))
tri = ' '.join(str(i) for t, _ in YT for i in t)
put('f.x3dv', f'#X3D V3.3 utf8\nPROFILE Interchange\nMETA "a" "b"\nDEF Letter Shape {{ appearance Appearance {{ material Material {{ diffuseColor 1 .5 0 }} }} geometry IndexedTriangleSet {{ index [ {tri} ] coord Coordinate {{ point [ {nums(Y)} ] }} }} }}\n')
old = f'''Separator {{ Material {{ diffuseColor [ 1 .5 0, 0 .25 1 ] }} MaterialBinding {{ value PER_FACE_INDEXED }} Coordinate3 {{ point [ {nums(Y)} ] }}
  Transform {{ translation 1 0 0 }} DEF Letter IndexedFaceSet {{ coordIndex [ {idx.replace(' ', ', ')} ] materialIndex [ {fc} ] }} }}
Separator {{ Material {{ diffuseColor 0 .25 1 }} Translation {{ translation 8 1 0 }} Cube {{ width 2 }} }}
'''
put('old.wrl', '#VRML V1.0 ascii\n' + old); put('f.iv', '#Inventor V2.1 ascii\n' + old)

# DXF: single faces, a polyface mesh inside a block, a grid and a MESH
def dxf(*pairs): return ''.join(f'{a:>3}\n{b}\n' for a, b in pairs)
def pt(i, p): return [(10 + i, p[0]), (20 + i, p[1]), (30 + i, p[2])]
head = dxf((0, 'SECTION'), (2, 'HEADER'), (9, '$INSUNITS'), (70, 4), (0, 'ENDSEC'), (0, 'SECTION'), (2, 'TABLES'), (0, 'TABLE'), (2, 'LAYER'), (0, 'LAYER'), (2, 'Orange'), (62, 30), (0, 'LAYER'), (2, 'Blue'), (62, 5), (420, 0x0040FF), (0, 'ENDTAB'), (0, 'ENDSEC'))
layer = lambda c: 'Orange' if c == ORANGE else 'Blue'
faces = ''.join(dxf((0, '3DFACE'), (8, layer(c)), *pt(0, Z[a]), *pt(1, Z[b]), *pt(2, Z[d]), *pt(3, Z[d])) for (a, b, d), c in ZT)
put('f.dxf', head + dxf((0, 'SECTION'), (2, 'ENTITIES')) + faces + dxf((0, 'ENDSEC'), (0, 'EOF')))
poly = dxf((0, 'POLYLINE'), (8, '0'), (62, 0), (70, 64), (71, len(Z)), (72, len(ZT))) + ''.join(dxf((0, 'VERTEX'), (8, '0'), *pt(0, p), (70, 192)) for p in Z)
poly += ''.join(dxf((0, 'VERTEX'), (8, '0'), (10, 0), (20, 0), (30, 0), (70, 128), (71, t[0] + 1), (72, -(t[1] + 1)), (73, t[2] + 1)) for t, _ in ZT) + dxf((0, 'SEQEND'))
mesh = dxf((0, 'MESH'), (8, 'Orange'), (71, 2), (72, 0), (91, 0), (92, len(Z)), *[q for p in Z for q in pt(0, p)], (93, sum(len(f) + 1 for f, _ in ZF)), *[(90, v) for f, _ in ZF for v in (len(f), *f)], (94, 0), (95, 0), (90, 0))
put('blocks.dxf', head + dxf((0, 'SECTION'), (2, 'BLOCKS'), (0, 'BLOCK'), (2, 'LETTER'), (10, 0), (20, 0), (30, 0)) + poly + dxf((0, 'ENDBLK'), (0, 'ENDSEC'), (0, 'SECTION'), (2, 'ENTITIES'), (0, 'INSERT'), (8, 'Blue'), (2, 'LETTER'), *pt(0, (10, 0, 0)), (50, 90)) + mesh + dxf((0, 'ENDSEC'), (0, 'EOF')))
put('flat.dxf', head + dxf((0, 'SECTION'), (2, 'ENTITIES'), (0, 'LINE'), (8, '0'), *pt(0, (0, 0, 0)), *pt(1, (1, 1, 0)), (0, 'ENDSEC'), (0, 'EOF')))

# Points: the F as a grid of dots, orange below and blue on top
dots = [(x / 10, 0.0, y / 10, *(b255(BLUE) if y >= 40 else b255(ORANGE))) for x in range(31) for y in range(51) if x <= 10 or y >= 40 or (20 <= y <= 30 and x <= 20)]
n = len(dots)
top = lambda kind, t='U': f'# .PCD v0.7\nVERSION 0.7\nFIELDS x y z rgb\nSIZE 4 4 4 4\nTYPE F F F {t}\nCOUNT 1 1 1 1\nWIDTH {n}\nHEIGHT 1\nVIEWPOINT 0 0 0 1 0 0 0\nPOINTS {n}\nDATA {kind}\n'
rgb = [r << 16 | g << 8 | b for *_, r, g, b in dots]
as_float = lambda v: struct.unpack('<f', struct.pack('<I', v))[0]
put('ascii.pcd', top('ascii', 'F') + ''.join(f'{x} {y} {z} {as_float(c)!r}\n' for (x, y, z, *_), c in zip(dots, rgb)))
put('binary.pcd', top('binary').encode() + b''.join(struct.pack('<3fI', x, y, z, c) for (x, y, z, *_), c in zip(dots, rgb)))
raw = b''.join(struct.pack(f'<{n}f', *(d[k] for d in dots)) for k in range(3)) + struct.pack(f'<{n}I', *rgb)
def lzf(d):  # a small packer: copies of what came before, and plain bytes
    o, i, lit, seen = bytearray(), 0, bytearray(), {}
    def flush():
        while lit: part = lit[:32]; o.append(len(part) - 1); o.extend(part); del lit[:32]
    while i < len(d):
        key = bytes(d[i:i + 3]); j = seen.get(key, -1); seen[key] = i
        if len(key) == 3 and j >= 0 and i - j <= 8191:
            k = 3
            while k < 264 and i + k < len(d) and d[j + k] == d[i + k]: k += 1
            flush(); back = i - j - 1; m = k - 2
            o.extend((m << 5 | back >> 8, back & 255) if m < 7 else (7 << 5 | back >> 8, m - 7, back & 255)); i += k
        else: lit.append(d[i]); i += 1
    flush(); return bytes(o)
pack = lzf(raw)
put('packed.pcd', top('binary_compressed').encode() + struct.pack('<II', len(pack), len(raw)) + pack)
put('f.xyz', '//X Y Z R G B\n' + ''.join(f'{x},{y},{z},{r},{g},{b}\n' for x, y, z, r, g, b in dots))
put('f.pts', f'{n}\n' + ''.join(f'{x + 500000} {y} {z} {-1000} {r} {g} {b}\n' for x, y, z, r, g, b in dots))
put('f.ptx', f'{n}\n1\n0 0 0\n1 0 0\n0 1 0\n0 0 1\n0 1 0 0\n-1 0 0 0\n0 0 1 0\n5 0 0 1\n' + ''.join(f'{x} {y} {z} {0.2 if z < 4 else 0.9}\n' for x, y, z, *_ in dots))
las = bytearray(227); las[:4] = b'LASF'; las[24:26] = b'\1\2'; las[104] = 2
struct.pack_into('<HI', las, 94, 227, 227); struct.pack_into('<HI', las, 105, 26, n); struct.pack_into('<6d', las, 131, .001, .001, .001, 500000, 4000000, 0)
put('f.las', bytes(las) + b''.join(struct.pack('<3iHBBbBH3H', round(x * 1000), round(y * 1000), round(z * 1000), 9, 0, 0, 0, 0, 0, r * 257, g * 257, b * 257) for x, y, z, r, g, b in dots))
put('f.splat', b''.join(struct.pack('<6f8B', x, z, -y, .01, .01, .01, r, g, b, 255, 128, 128, 128, 128) for x, y, z, r, g, b in dots))
q24 = lambda v: struct.pack('<i', round(v * 4096))[:3]
sh = lambda c: max(0, min(255, round(((c / 255 - .5) / .28209479 * .15 + .5) * 255)))
put('f.spz', gzip.compress(struct.pack('<IIIBBBB', 0x5053474E, 2, n, 0, 12, 0, 0) + b''.join(q24(x) + q24(z) + q24(-y) for x, y, z, *_ in dots) + bytes([255]) * n + b''.join(bytes(map(sh, d[3:])) for d in dots) + bytes(6 * n)))
