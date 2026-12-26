# Makes the same model with 1 million triangles as FBX, USDZ and 3MF, for the speed test in the README.
#   /Applications/Blender.app/Contents/MacOS/Blender -b --factory-startup --python Tests/make-waves.py -- <out dir>
import bpy, sys, zipfile
import numpy as np
out = sys.argv[-1]
bpy.ops.wm.read_factory_settings(use_empty=True)
# A torus with waves: 1000 x 500 quads = 1 million triangles
W,H=1000,500
u,v=np.meshgrid(np.arange(W)*2*np.pi/W,np.arange(H)*2*np.pi/H)
r=.35+.05*np.sin(9*u)*np.sin(6*v)+.02*np.sin(40*u+12*v)
P=np.stack([(1+r*np.cos(v))*np.cos(u),(1+r*np.cos(v))*np.sin(u),r*np.sin(v)],-1).reshape(-1,3)
a=(np.arange(H)[:,None]*W+np.arange(W)[None]).ravel(); b=(np.arange(H)[:,None]*W+(np.arange(W)[None]+1)%W).ravel()
up=lambda k:(k+W)%(W*H)
T=np.concatenate([np.stack([a,b,up(b)],-1),np.stack([a,up(b),up(a)],-1)])
m=bpy.data.meshes.new("Waves"); m.from_pydata(P.tolist(),[],T.tolist()); m.update()
mat=bpy.data.materials.new("Coral"); mat.diffuse_color=(.9,.3,.25,1); m.materials.append(mat)
ob=bpy.data.objects.new("Waves",m); bpy.context.scene.collection.objects.link(ob); ob.select_set(True); bpy.context.view_layer.objects.active=ob

bpy.ops.export_scene.fbx(filepath=out + "/Waves.fbx")
bpy.ops.wm.usd_export(filepath=out + "/Waves.usdz")
x='<?xml version="1.0" encoding="UTF-8"?>\n<model unit="millimeter" xml:lang="en-US" xmlns="http://schemas.microsoft.com/3dmanufacturing/core/2015/02"><resources><object id="1" type="model"><mesh><vertices>'
x+="".join('<vertex x="%.5f" y="%.5f" z="%.5f"/>'%tuple(p) for p in P*50)+"</vertices><triangles>"+"".join('<triangle v1="%d" v2="%d" v3="%d"/>'%tuple(t) for t in T)+'</triangles></mesh></object></resources><build><item objectid="1"/></build></model>'
z=zipfile.ZipFile(out + "/Waves.3mf","w",zipfile.ZIP_DEFLATED); z.writestr("[Content_Types].xml",'<?xml version="1.0" encoding="UTF-8"?><Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types"><Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/><Default Extension="model" ContentType="application/vnd.ms-package.3dmanufacturing-3dmodel+xml"/></Types>')
z.writestr("_rels/.rels",'<?xml version="1.0" encoding="UTF-8"?><Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships"><Relationship Target="/3D/3dmodel.model" Id="rel0" Type="http://schemas.microsoft.com/3dmanufacturing/2013/01/3dmodel"/></Relationships>'); z.writestr("3D/3dmodel.model",x); z.close()
