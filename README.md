<img src="Design/export/Facet-icon-1024.png" width="128" alt="">

# Facet

A native Mac previewer for 3D files.

- Opens in 3D: STEP, IGES, BREP, Plasticity, STL, 3MF, OBJ, PLY, glTF/GLB, FBX, USD/USDZ, Collada (DAE), Alembic, SceneKit, and Blender files when Blender is installed.
- Shows the saved picture: Fusion (F3D) and Cinema 4D (C4D).
- Looks: Original, Shaded, Normals.
- Sidebar (⌘I): layers, file data and Cut, which opens the model along X, Y or Z.
- Space in Finder: shows STEP, IGES, BREP, Plasticity, 3MF, glTF/GLB and FBX. Apple's own preview shows STL, OBJ, PLY, USD, Collada and Alembic.
- Default app: Facet asks one time, after the first model opens. Later: Facet menu > Make Facet the Default, or Settings.

## Build

Needs a Mac with Apple silicon and macOS 15 or later.

- `./build.sh` builds `build/dd/Build/Products/Release/Facet.app` (needs Xcode and `brew install xcodegen`).
- `./release.sh` makes the signed and notarized DMG in `build/release` (needs a "Developer ID Application" certificate, and `xcrun notarytool store-credentials facet` once). `./release.sh --test` signs it for your own Macs only.
- `App/` is the Mac app (AppKit, SceneKit).
- `Preview/` is the Space preview (a Quick Look extension). It runs the same loader as a sandboxed service, because previews may not start processes. Copy the app to Applications, so Finder finds it.
- `Helper/` is `meshc`, a small C++ tool that reads files in its own process, so a damaged file can't crash the app.
- STL, OBJ and PLY load on all cores (`Parallel.h`, `FastOBJ.cpp`). Formats that are not cached come to the app as shared memory, without a temporary file.
- `Helper/NCollection_BaseAllocator.cpp` replaces one Open CASCADE file, so CAD files load on all cores without waiting.
- `Vendor/` holds the prebuilt libraries: Open CASCADE 8.0.2 (CAD), Draco, meshoptimizer, ufbx, cgltf, miniz, pugixml.
- `Tests/render-all.sh <out folder> file...` draws files in every look.
- `Facet --render <out folder> file... --cut` draws them cut open.
- `Facet --gestures file` checks rotate, pan, zoom, Cut and reload.
- `Facet --toolbar file 660 1200 20` checks that a resting window does no work, at each of these widths.
- `Design/icon-source/` draws the cylinder of the app icon.

The libraries in `Vendor/` keep their own licenses, see `Vendor/licenses/`.
