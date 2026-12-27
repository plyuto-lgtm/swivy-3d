# Makes OpenVDB and MaterialX test files.
#   /Applications/Blender.app/Contents/MacOS/Blender -b --factory-startup --python Tests/make-volumes.py -- <out dir>
import openvdb as vdb, numpy as np, os, sys
out = sys.argv[-1]; os.makedirs(out, exist_ok=True)
put = lambda name, *grids: vdb.write(os.path.join(out, name), grids=list(grids))

ball = vdb.createLevelSetSphere(radius=20., center=(100., 5., 0.), voxelSize=.5); ball.name = 'ball'
put('sphere.vdb', ball)  # volume 33,510
a = np.linspace(-.6, .6, 200, dtype=np.float32); x, y, z = np.meshgrid(a, a, a, indexing='ij')
ring = vdb.FloatGrid(3.); ring.copyFromArray(np.clip((np.hypot(np.hypot(x, z) - .384, y) - .14) / (a[1] - a[0]), -3, 3)); ring.name = 'ring'; ring.gridClass = vdb.GridClass.LEVEL_SET
ring.transform = vdb.createLinearTransform([[-.01, 0, 0, 0], [0, .01, .003, 0], [0, 0, .01, 0], [1, 2, 3, 1]]); put('mirrored.vdb', ring)  # the light must come from the right side
def smoke(kind, scale, half=False):
    g = kind(0); g.copyFromArray(np.clip((.5 - np.sqrt(x * x + y * y * 2 + z * z)) * 4 + .3 * np.sin(20 * x) * np.sin(23 * y) * np.sin(17 * z), 0, 1) * np.float32(scale))
    g.name = 'density'; g.gridClass = vdb.GridClass.FOG_VOLUME; g.saveFloatAsHalf = half; return g
put('half.vdb', smoke(vdb.FloatGrid, 1, True)); put('double.vdb', smoke(vdb.DoubleGrid, 40))  # both look the same
blocks = vdb.FloatGrid(0); blocks.fill((-300, -20, -300), (300, 40, 300), 1.); blocks.fill((0, 40, 0), (130, 170, 130), .8); blocks.name = 'density'; put('blocks.vdb', blocks)
wind = vdb.Vec3SGrid(); wind.fill((0, 0, 0), (5, 5, 5), (1., 0, 0)); put('directions.vdb', wind)  # has nothing to show

def mtlx(name, body, shader='<standard_surface name="S" type="surfaceshader">%s</standard_surface>', color='<input name="base_color" type="color3" nodegraph="N" output="out"/>'):
    with open(os.path.join(out, name), 'w') as f: f.write(f'<materialx version="1.38" colorspace="lin_rec709">{body}{shader % color}<surfacematerial name="M" type="material"><input name="surfaceshader" type="surfaceshader" nodename="S"/></surfacematerial></materialx>')
mtlx('gold.mtlx', '', color='<input name="base_color" type="color3" value="0.94, 0.78, 0.37"/><input name="metalness" type="float" value="1"/>')
mtlx('marble.mtlx', '''<nodegraph name="N"><position name="p" type="vector3"/><fractal3d name="f" type="float"><input name="position" type="vector3" nodename="p"/><input name="amplitude" type="float" value="6"/></fractal3d>
<sin name="s" type="float"><input name="in" type="float" nodename="f"/></sin><mix name="m" type="color3"><input name="fg" type="color3" value="0.1, 0.1, 0.3"/><input name="bg" type="color3" value="0.8, 0.8, 0.8"/><input name="mix" type="float" nodename="s"/></mix><output name="out" type="color3" nodename="m"/></nodegraph>''')
mtlx('own-node.mtlx', '''<nodedef name="ND" node="stripes"><input name="n" type="float" value="4"/><output name="out" type="color3"/></nodedef><nodegraph name="NG" nodedef="ND"><texcoord name="t" type="vector2"/><separate2 name="u" type="multioutput"><input name="in" type="vector2" nodename="t"/></separate2>
<multiply name="m" type="float"><input name="in1" type="float" nodename="u" output="outy"/><input name="in2" type="float" interfacename="n"/></multiply><fract name="f" type="float"><input name="in" type="float" nodename="m"/></fract><ifgreater name="g" type="color3"><input name="value1" type="float" nodename="f"/><input name="value2" type="float" value="0.5"/>
<input name="in1" type="color3" value="1, 0.2, 0.05"/><input name="in2" type="color3" value="0.9, 0.9, 0.9"/></ifgreater><output name="out" type="color3" nodename="g"/></nodegraph><nodegraph name="N"><stripes name="s" type="color3"><input name="n" type="float" value="8"/></stripes><output name="out" type="color3" nodename="s"/></nodegraph>''')  # 8 stripes
mtlx('circle.mtlx', '<nodegraph name="N"><add name="a" type="color3"><input name="in1" type="color3" nodename="b"/></add><add name="b" type="color3"><input name="in1" type="color3" nodename="a"/></add><output name="out" type="color3" nodename="a"/></nodegraph>')  # must not hang
