<div align="center">

<img src="Design/export/Swivy-icon-1024.png" width="160" alt="Swivy app icon: a colorful cylinder behind a magnifier">

# Swivy

**Like Preview, but for 3D files.**<br>
A quick look at 3D and CAD models, also in formats that macOS doesn't open by itself.

<br>

<picture>
  <source media="(prefers-color-scheme: dark)" srcset="Design/page/hero-dark.webp">
  <img src="Design/page/hero-light.webp" width="100%" alt="Swivy window with a colorful planetary gear and the list of its parts">
</picture>

</div>

## Why I made it

I work with a lot of versions of 3D models, both visual 3D and CAD. To check one file, I had to open a big 3D app and wait. macOS has Preview for pictures and PDFs, but it doesn't open many 3D formats.

So I made Swivy to solve my own problem. Open a file, turn it around, look inside, close it, open the next one.

It is only a preview. It doesn't edit or convert your models. For that, one click opens the file in your 3D app.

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
- **Make it the default** and 3D files open in Swivy with a double-click. Blender and other project files stay with their own apps.
- **Open In** sends the model to Blender, Plasticity, Fusion or another 3D app on your Mac.

## Formats

| For | Files |
|---|---|
| **CAD** | STEP, IGES, BREP, Plasticity |
| **3D print** | STL, 3MF |
| **3D and games** | OBJ, FBX, glTF, GLB, PLY, Collada, Alembic |
| **Apple** | USD, USDZ, SceneKit |
| **Blender** | BLEND, when Blender is installed |
| **Saved picture only** | Fusion (F3D), Cinema 4D (C4D) |

The Space preview shows STEP, IGES, BREP, Plasticity, 3MF, glTF, GLB and FBX. Apple's own preview shows STL, OBJ, PLY, USD, Collada and Alembic.

## Build it

You need a Mac with Apple silicon, macOS 15 or later, and Xcode.

```bash
brew install xcodegen
git clone https://github.com/plyuto-lgtm/swivy.git
cd swivy
./build.sh
```

The app is then in `build/dd/Build/Products/Release/Swivy.app`. Copy it to Applications, so the Space preview works.

<details>
<summary>Notes for developers</summary>

<br>

- `./release.sh` makes the signed and notarized DMG in `build/release` (needs a "Developer ID Application" certificate, and `xcrun notarytool store-credentials facet` once). `./release.sh --test` signs it for your own Macs only.
- `App/` is the Mac app (AppKit, SceneKit).
- `Preview/` is the Space preview (a Quick Look extension). It runs the same loader as a sandboxed service, because previews may not start processes.
- `Helper/` is `meshc`, a small C++ tool that reads files in its own process, so a damaged file can't crash the app.
- STL, OBJ and PLY load on all cores (`Parallel.h`, `FastOBJ.cpp`). Formats that are not cached come to the app as shared memory, without a temporary file.
- `Helper/NCollection_BaseAllocator.cpp` replaces one Open CASCADE file, so CAD files load on all cores without waiting.
- `Vendor/` holds the prebuilt libraries, with Open CASCADE 8.0.2 for CAD.
- `Tests/render-all.sh <out folder> file...` draws files in every look.
- `Swivy --render <out folder> file... --cut` draws them cut open.
- `Swivy --gestures file` checks rotate, pan, zoom, Cut and reload.
- `Swivy --toolbar file 660 1200 20` checks that a resting window does no work, at each of these widths.
- `Design/icon-source/` draws the cylinder of the app icon. `Design/page/` has the pictures of this page.

</details>

Swivy uses Open CASCADE, Draco, meshoptimizer, ufbx, cgltf, miniz and pugixml. They keep their own licenses, see [`Vendor/licenses`](Vendor/licenses).
