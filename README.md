<div align="center">

<img src="Design/export/Swivy-icon-1024.png" width="160" alt="Swivy 3D app icon: a colorful cylinder behind a magnifier">

# Swivy 3D

**Like Preview, but for 3D files.**<br>
See that it's the right file, then open it in your 3D editor with one click.

**[Download for Mac](https://github.com/plyuto-lgtm/swivy/releases/latest/download/Swivy-3D.dmg)**<br>
<sub>Free. macOS 15 or later, Apple silicon.</sub>

<br>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="Design/page/hero-dark.webp">
  <img src="Design/page/hero-light.webp" width="100%" alt="Swivy 3D window with a colorful planetary gear and the list of its parts">
</picture>

</div>

## Why I made it

I work with a lot of versions of 3D models, both visual 3D and CAD. To find the right one, I had to open a heavy 3D app and wait, only to see that it was the wrong file. macOS has Preview for pictures and PDFs, but it doesn't open many 3D formats.

So I made Swivy 3D to solve my own problem:

1. **Look.** Open a file, turn it around, look inside. Wrong version? Close it and open the next one.
2. **Open it in your 3D editor.** When it's the right one, click **Open In**. Swivy 3D finds the 3D apps on your Mac that can open this file: Blender, Plasticity, Fusion and many more.

You wait for the heavy app only once, for the right file. Swivy 3D itself is only a preview. It doesn't edit or convert your models.

**About the name.** Swivy 3D is a small nod to [Swivel 3D](https://www.macintoshrepository.org/1496-swivel-3d), a 3D app for the Mac from Paracomp, from the late 1980s. This is a new app and has no connection to the old one.

## What it does

<table>
<tr>
<td width="50%" valign="top"><img src="Design/page/cad.webp" alt="A CAD flange from a STEP file"><br><b>Opens CAD files</b><br>STEP, IGES and BREP, without a CAD app.</td>
<td width="50%" valign="top"><img src="Design/page/cut.webp" alt="A camera lens cut open, with every glass element visible"><br><b>Looks inside</b><br>Cut a model open along X, Y or Z. Hide the parts you don't need.</td>
</tr>
<tr>
<td width="50%" valign="top"><img src="Design/page/look.webp" alt="An impeller in its own colors"><br><b>Keeps the colors</b><br>See the original materials, or plain shading.</td>
<td width="50%" valign="top"><img src="Design/page/normals.webp" alt="The same impeller in the Normals look"><br><b>Shows the surface</b><br>The Normals look makes bad faces easy to find.</td>
</tr>
</table>

- **Press Space in Finder** to see a model without opening it.
- **Make it the default** for a file type: open a file, then choose File > Always Open in Swivy 3D.
- **Open In** opens the same file in your 3D editor.

## How fast it opens

Time from opening the file to the first picture:

<table>
<tr>
<td width="33%" valign="top"><img src="Design/page/gyroid.webp" alt="A ball made of a curved lattice"><br><b>0.09 s</b><br>STL, 10 million triangles, 503 MB</td>
<td width="33%" valign="top"><img src="Design/page/mountains.webp" alt="Colorful mountains made of points"><br><b>0.11 s</b><br>LAS, 30 million points, 780 MB</td>
<td width="33%" valign="top"><img src="Design/page/folds.webp" alt="A ball with deep folds"><br><b>0.13 s</b><br>PLY, 8.4 million triangles, 172 MB</td>
</tr>
<tr>
<td width="33%" valign="top"><img src="Design/page/knot.webp" alt="A knot made of rope"><br><b>0.10 s</b><br>OBJ, 5.2 million triangles, 203 MB</td>
<td width="33%" valign="top"><img src="Design/page/dahlia.webp" alt="A flower made of small petals"><br><b>0.07 s</b><br>GLB, 5.3 million triangles, 130 MB</td>
<td width="33%" valign="top"><img src="Design/page/gears.webp" alt="A tower of 64 gears"><br><b>1.6 s, then 0.01 s</b><br>STEP, 64 gears, 110 MB</td>
</tr>
</table>

CAD files hold exact surfaces, so the first time takes longer. After that Swivy 3D remembers the result.

<sub>Measured with `Swivy --time` on an Apple M5 Pro. The app was already running and the files were already in memory. The first file after the start takes a little longer.</sub>

## Formats

| For | Files |
|---|---|
| **CAD** | STEP, IGES, BREP, Plasticity, FreeCAD |
| **3D print** | STL, 3MF, AMF |
| **3D and games** | OBJ, FBX, glTF, GLB, PLY, Collada, Alembic |
| **Older and rare** | 3DS, VRML, X3D, Open Inventor, DXF (3D only), LightWave, OFF, MagicaVoxel, Draco, VRM |
| **Point clouds** | LAS, PCD, XYZ, PTS, PTX, PLY, Gaussian splats (SPLAT, SPZ) |
| **Apple** | USD, USDZ, SceneKit |
| **Blender** | BLEND, when Blender is installed |
| **Saved picture only** | Fusion (F3D), Cinema 4D (C4D) |

The Space preview shows all of them, except DXF, Blender, Fusion and Cinema 4D files. Apple's own preview shows STL, OBJ, PLY, USD, Collada and Alembic.

## Build it

You need a Mac with Apple silicon, macOS 15 or later, and Xcode.

```bash
brew install xcodegen
git clone https://github.com/plyuto-lgtm/swivy.git
cd swivy
./build.sh
```

The app is then in `build/dd/Build/Products/Release/Swivy 3D.app`. Copy it to Applications, so the Space preview works.

<details>
<summary>Notes for developers</summary>

<br>

- `./release.sh` makes the signed and notarized DMG in `build/release` (needs a "Developer ID Application" certificate, and `xcrun notarytool store-credentials facet` once). `./release.sh --test` signs it for your own Macs only.
- `App/` is the Mac app (AppKit, SceneKit).
- `Preview/` is the Space preview (a Quick Look extension). It runs the same loader as a sandboxed service, because previews may not start processes.
- `Helper/` is `meshc`, a small C++ tool that reads files in its own process, so a damaged file can't crash the app.
- STL, OBJ and PLY load on all cores (`Parallel.h`, `FastOBJ.cpp`). Formats that are not cached come to the app as shared memory, without a temporary file.
- `Helper/OpenCASCADE/` has changed copies of some Open CASCADE files, so CAD files load on all cores. Each one says what it replaces.
- `Vendor/` holds the prebuilt libraries, with Open CASCADE 8.0.2 for CAD. Only the headers that Swivy 3D uses are here. The rest is in [the Open CASCADE source](https://github.com/Open-Cascade-SAS/OCCT).
- `Tests/make-rare.py <out folder>` writes a small, exact test file for each of the rare formats, and `Tests/stats.py` checks what the loader made of them.
- `Tests/make-large.cpp` writes the large models from "How fast it opens" (not the gears), and `Swivy --time file...` measures them.
- `Tests/render-all.sh <out folder> file...` draws files in every look.
- `Swivy --render <out folder> file... --cut` draws them cut open.
- `Swivy --gestures file` checks rotate, pan, zoom, Cut and reload.
- `Swivy --toolbar file 660 1200 20` checks that a resting window does no work, at each of these widths.
- `Design/icon-source/` draws the cylinder of the app icon. `Design/page/` has the pictures of this page.

</details>

Swivy 3D uses Open CASCADE, Draco, meshoptimizer, ufbx, cgltf, miniz and pugixml. They keep their own licenses, see [`Vendor/licenses`](Vendor/licenses).
