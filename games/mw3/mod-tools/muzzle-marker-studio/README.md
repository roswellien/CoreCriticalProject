# Muzzle Marker Studio preview

Open `index.html` in Google Chrome. The tool runs locally and needs WebGL.
No game installation or account is required. The package contains no game assets.

1. Choose **Open model** and select one GLB 2.0 or STL.
   In Blender, choose glTF Binary (.glb) and leave mesh compression off.
2. Choose **Add firepoint marker** and click a weapon muzzle. Use **Move on model** to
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

## Place and aim headlights

Choose **Add headlight** and click the model. New headlights point along the
model's configured forward axis. Select a headlight and use **Move on model**
or XYZ to reposition it. Drag the tip of the yellow arrow to aim into open
space. Orbit for a better angle and press Esc during the drag to restore the
previous direction. You can also use **Aim on model** to pick a second surface
point. To enter a direction numerically, fill in Direction X, Y, and Z and
choose **Apply aim**. Studio normalizes the vector to unit length.

**Save markers** keeps headlights and firepoints together in the editable
draft. **Export headlights** saves a separate `.mw3-headlights.json` with up
to eight positions and unit directions in model coordinates. This file
records placement for authoring. The game does not load it.

## Build a gameplay pack

Open the prepared BWMESH4 donor mesh used for the target chassis. For each
marker you plan to export, enter the existing firepoint ID used by that
weapon in the chassis definition. Save your editable marker file, then use
**Export MW3 bindings**.

From this directory, run the builder with Python and NumPy. Pass a locally
decoded MW3 mechlib ZIP from Mech3AX that contains
the matching close and distance gameplay models.

```text
python build_firepoint_pack.py --bindings chassis.mw3-firepoints.json
  --mesh close.bwmesh --gameplay mechlib-decoded.zip --model chassis
  --id example-firepoints --name "Example Firepoints" --version 1.0.0 --output build
```

Join the command above onto one line in your shell. Model files are limited to
64 MiB before reading; bindings to 2 MB; the gameplay ZIP to 512 MiB; and each
decoded gameplay model JSON to 32 MiB. Names match after trimming whitespace and
converting to lowercase; model IDs follow contract 4's 32-character bound.

The authored fixtures run through the root CTest suite (`python tools/check.py`).
They require Python with NumPy and Node.js. For CI's Python 3.11 dependency pin,
run `python -m pip install --require-hashes -r tests/requirements.txt` here.
To run only the studio fixtures from the repository root:

```text
python -B -m unittest discover -s games/mw3/mod-tools/muzzle-marker-studio/tests -v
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
