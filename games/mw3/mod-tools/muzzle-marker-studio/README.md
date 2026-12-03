# Muzzle Marker Studio preview

Open `index.html` in Google Chrome. The tool runs locally and needs WebGL.
No game installation or account is required. The package contains no game assets.

1. Choose **Open model** and select one GLB 2.0 or STL.
   In Blender, choose glTF Binary (.glb) and leave mesh compression off.
2. Choose **Add marker** and click a weapon muzzle. Use **Move on model** to
   pick a new position, or enter XYZ directly. Drag to orbit, scroll to zoom,
   and right-drag to pan. Use **Front**, **Right**, and **Left** to check placement.
3. Choose **Save markers**. To resume, load the identical model file and use
   **Open markers**. Keep the model and JSON together.

The JSON records each XYZ in the imported scene coordinate system. For GLB
this is the default scene with node transforms applied. Up, forward, and
meters per unit describe that coordinate system. Changing these settings
preserves XYZ. STL has no standard unit, so set the unit scale from your
export settings. Mesh paths are optional surface-pick hints. Editing XYZ
directly clears the hint.

The file digest identifies the model bytes. A fresh export, even with the
same name, may have a different digest.

## Build a gameplay pack

Open the prepared BWMESH4 donor mesh used for the target chassis. For each
marker you plan to export, enter the existing firepoint ID used by that
weapon in the chassis definition. Save your editable marker file, then use
**Export MW3 bindings**.

From this directory, run the builder with Python and NumPy. Pass a locally
decoded MW3 mechlib ZIP from Mech3AX that contains
the matching close and distance gameplay models.

```text
python build_firepoint_pack.py --bindings chassis.mw3-firepoints.json --mesh close.bwmesh --gameplay mechlib-decoded.zip --model chassis --id example-firepoints --name "Example Firepoints" --version 1.0.0 --output build
```

Install the resulting `.mw3pack` through the launcher and enable it for
the game entry under test. The pack updates existing firepoint positions.
Variants that reference the same firepoint keep sharing it. Check the
positions in-game while moving and aiming, especially if a donor's visible
arm does not move in exactly the same way as its gameplay controller.

GLB imports need embedded buffers and textures and support for the default
scene in the bundled Three.js r128 loader. Use uncompressed geometry and
standard embedded PNG or JPEG textures.

Three.js r128, OrbitControls, GLTFLoader, and STLLoader are MIT-licensed.
See [the Three.js license](../editor/web/static/js/THREE-LICENSE.txt).
