<div align="center">

<img src="Design/export/Swivy-icon-1024.png" width="160" alt="Swivy 3D app icon: a colorful cylinder behind a magnifier">

# Swivy 3D

**Like Preview, but for 3D files.**<br>
See that it's the right file, then open it in your 3D editor with one click.

**[Download for Mac](https://github.com/plyuto-lgtm/swivy-3d/releases/latest/download/Swivy-3D.dmg)**<br>
<sub>Free. macOS 15 or later, Apple silicon.</sub>

<br>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="Design/page/hero-dark.webp">
  <img src="Design/page/hero-light.webp" width="100%" alt="Swivy 3D window with a jet fan and the list of its parts">
</picture>

</div>

## Why I made it

I work with a lot of versions of 3D models, both visual 3D and CAD. To find the right one, I had to open a heavy 3D app and wait, only to see that it was the wrong file. macOS has Preview for pictures and PDFs, but it doesn't open many 3D formats.

So I made Swivy 3D to solve my own problem:

1. **Look.** Press Space in Finder, or open the file to look inside. Wrong version? Close it and open the next one.
2. **Open it in your 3D editor.** When it's the right one, click **Open In**. Swivy 3D finds the 3D apps on your Mac that can open this file: Blender, Plasticity, Fusion and many more.

You wait for the heavy app only once, for the right file. Swivy 3D itself is only a preview. It doesn't edit or convert your models.

**About the name.** Swivy 3D is a small nod to [Swivel 3D](https://www.macintoshrepository.org/1496-swivel-3d), a 3D app for the Mac from Paracomp, from the late 1980s. This is a new app and has no connection to the old one.

## Just press Space

Select a 3D file in Finder and press **Space**, like you do with pictures and PDFs. The model opens in the normal macOS preview, and you don't have to open an app. Drag to rotate, pinch to zoom. Press Space again to close it.

macOS can't do this on its own for STEP, 3MF, FBX, GLB and [many other formats](#formats). It starts to work after you put Swivy 3D in Applications and open it once.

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

- **Make it the default** for a file type: open a file, then choose File > Always Open in Swivy 3D.
- **Open In** opens the same file in your 3D editor.

## How fast it opens

Large STL, OBJ, PLY, GLB and LAS files open in about 0.1 seconds.

<table>
<tr>
<td width="33%" valign="top"><img src="Design/page/gyroid.webp" alt="A ball made of a curved lattice"><br><b>Gyroid</b></td>
<td width="33%" valign="top"><img src="Design/page/mountains.webp" alt="Mountains made of points"><br><b>Mountains</b></td>
<td width="33%" valign="top"><img src="Design/page/folds.webp" alt="A ball with deep folds"><br><b>Folds</b></td>
</tr>
<tr>
<td width="33%" valign="top"><img src="Design/page/knot.webp" alt="A knot made of rope"><br><b>Knot</b></td>
<td width="33%" valign="top"><img src="Design/page/dahlia.webp" alt="A flower made of small petals"><br><b>Dahlia</b></td>
<td width="33%" valign="top"><img src="Design/page/gears.webp" alt="A tower of 64 gears"><br><b>Gears</b></td>
</tr>
</table>

Time from opening the file to the first picture, in version 1.1.1:

| Model | Format | What's inside | File size | Time |
|---|---|---|--:|--:|
| Gyroid | STL | 10 million triangles | 503 MB | **0.11 s** |
| Mountains | LAS | 30 million points | 780 MB | **0.12 s** |
| Folds | PLY | 8.4 million triangles | 172 MB | **0.13 s** |
| Knot | OBJ | 5.2 million triangles | 203 MB | **0.11 s** |
| Dahlia | GLB | 5.3 million triangles | 130 MB | **0.07 s** |
| Impeller | GLB | 71 thousand triangles | 1.7 MB | **0.01 s** |
| Waves | FBX | 1 million triangles | 30 MB | **0.21 s** |
| Waves | 3MF | 1 million triangles | 14 MB | **0.33 s** |
| Waves | USDZ | 1 million triangles | 42 MB | **0.97 s** |
| Gears | STEP | 64 gears | 110 MB | **1.8 s**, then 0.01 s |
| Flange | STEP | 1 part | 0.5 MB | **0.09 s**, then 0.01 s |

CAD files hold exact surfaces, so the first time takes longer. After that Swivy 3D remembers the result.

<sub>The middle result of 15 runs with `Swivy --time` on an Apple M5 Pro, or of 3 runs for the first time of a CAD file. The app was already running, the files were already in memory, and other programs were working too. The first file after the start takes a little longer.</sub>

## Compared with Apple's preview

What each one can open, on macOS 27.2:

| Files | Apple, with Space | Apple's Preview app | Swivy 3D |
|---|:-:|:-:|:-:|
| STL, OBJ, PLY, USD, USDZ, Alembic, Collada | ✓ | ✓ | ✓ |
| MaterialX | ✓ | ✓ | ✓ |
| GLB, glTF | – | ✓ | ✓ |
| OpenVDB | – | ✓ | ✓ |
| STEP, IGES, BREP, Plasticity, FreeCAD | – | – | ✓ |
| 3MF, AMF, FBX | – | – | ✓ |
| LAS, PCD, XYZ, Gaussian splats | – | – | ✓ |
| 3DS, VRML, X3D and other rare ones | – | – | ✓ |

Time to open the same files:

| Model | Format | What's inside | Apple, with Space | Swivy 3D app |
|---|---|---|--:|--:|
| Impeller | STL | 71 thousand triangles | 0.13 s | **0.01 s** |
| Waves | PLY | 1 million triangles | 0.4 s | **0.04 s** |
| Waves | STL | 1 million triangles | 0.7 s | **0.03 s** |
| Waves | OBJ | 1 million triangles | 2.3 s | **0.12 s** |
| Waves | USDZ | 1 million triangles | 4.0 s | **1.7 s** |
| Folds | PLY | 8.4 million triangles | 2.6 s | **0.2 s** |
| Knot | OBJ | 5.2 million triangles | 4.8 s | **0.3 s** |
| Gyroid | STL | 10 million triangles | 6.0 s | **0.2 s** |

<sub>The middle result of 4 or 5 runs with version 1.1.2 on an Apple M5 Pro in Low Power Mode, while other programs were working too. That is why some times differ from the table above. Apple's time ends when its preview has finished working, so the picture can appear earlier, and it includes opening the preview panel, about 0.1 s. The time of Swivy 3D ends with the first picture. The Preview app column comes from the list of formats in the app itself.</sub>

## Other tests

Results for version 1.1.1:

| Test | Result |
|---|---|
| Open 5,500 files, most of them damaged on purpose | No crash |
| Open 584 test files, compare with version 1.1 | Same result for all |
| Rotate, pan, zoom, cut and reload | 26 of 26 checks passed |
| Change the window size, do no work at rest | 57 of 57 checks passed |

## Formats

| For | Files |
|---|---|
| **CAD** | STEP, IGES, BREP, Plasticity, FreeCAD |
| **3D print** | STL, 3MF, AMF |
| **3D and games** | OBJ, FBX, glTF, GLB, PLY, Collada, Alembic |
| **Older and rare** | 3DS, VRML, X3D, Open Inventor, DXF (3D only), LightWave, OFF, MagicaVoxel, Draco, VRM |
| **Point clouds** | LAS, PCD, XYZ, PTS, PTX, PLY, Gaussian splats (SPLAT, SPZ) |
| **Volumes and materials** | OpenVDB as a solid shape, MaterialX on a ball |
| **Apple** | USD, USDZ, SceneKit |
| **Blender** | BLEND, when Blender is installed |
| **Saved picture only** | Fusion (F3D), Cinema 4D (C4D) |

With **Space** you can see all of them, except DXF, Blender, Fusion and Cinema 4D files. For STL, OBJ, PLY, USD, Collada, Alembic and MaterialX, macOS shows Apple's own preview.

## Build it

You need a Mac with Apple silicon, macOS 15 or later, and Xcode.

```bash
brew install xcodegen
git clone https://github.com/plyuto-lgtm/swivy-3d.git
cd swivy-3d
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
- `Tests/make-volumes.py` writes OpenVDB and MaterialX files with Blender.
- `Tests/make-large.cpp` writes the large models from "How fast it opens", and `Tests/make-waves.py` writes Waves with Blender. `Swivy --time file...` measures them.
- `Tests/render-all.sh <out folder> file...` draws files in every look.
- `Swivy --render <out folder> file... --cut` draws them cut open.
- `Swivy --gestures file` checks rotate, pan, zoom, Cut and reload.
- `Swivy --toolbar file 660 1200 20` checks that a resting window does no work, at each of these widths.
- `Design/icon-source/` draws the cylinder of the app icon. `Design/page/` has the pictures of this page.

</details>

## License

Swivy 3D is free and source available, under the [MIT license with the Commons Clause](LICENSE).

- **You can** use it for free, also at work, and change and share the code.
- **You can't** sell it, or sell a product that is mostly Swivy 3D.
- **The name and the icon** are not part of the license. If you share your own version, please give it another name and icon.
- **Code from others** keeps its own license: Open CASCADE (also the changed files in `Helper/OpenCASCADE/`), Draco, meshoptimizer, ufbx, cgltf, miniz, pugixml and the MaterialX noise. See [`Vendor/licenses`](Vendor/licenses).
