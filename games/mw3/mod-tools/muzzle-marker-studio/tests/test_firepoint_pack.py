import copy
from pathlib import Path
import sys
import unittest

import numpy as np

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from build_firepoint_pack import AXIS, local_frame, update_positions


def node(name, parents, children, transform, model_index=-1):
    return {"name": name, "parent_indices": parents, "child_indices": children,
            "model_index": model_index, "data": {"Object3d": {"transform": transform}}}


class FirepointTests(unittest.TestCase):
    def setUp(self):
        translated = {"RotateTranslateScale": {
            "translate": {"x": 1.5, "y": -2, "z": 0},
            "scale": {"x": 2, "y": 1, "z": 1},
            "rotate": {"x": 0, "y": 0, "z": 0.5},
            "original": None,
        }}
        self.model = {"nodes": [node("Torso", [], [1], "Initial", 0),
                                node("arm_parent", [0], [2, 3], translated, 1),
                                node("firepoint01", [1], [], copy.deepcopy(translated)),
                                node("firepoint02", [1], [], "Initial")], "models": [{"id": 1}]}
        self.refs = {"torso": np.array([[1, 0, 0, 4], [0, 3, 0, 6], [0, 0, 1, -1], [0, 0, 0, 1]])}

    def test_transform_and_preserve_unrelated_fields(self):
        original = copy.deepcopy(self.model)
        target = [0.25, 1.1, -4, 1]
        matrix = self.refs["torso"] @ AXIS @ local_frame(self.model["nodes"][1])
        updated, mounts = update_positions(self.model, {"firepoint01": (matrix @ target)[:3].tolist()}, self.refs)
        result = updated["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]
        np.testing.assert_allclose([result["translate"][axis] for axis in "xyz"], target[:3])
        self.assertEqual(mounts, {"firepoint01": ("arm_parent", "torso")})
        self.assertEqual(self.model, original)
        self.assertEqual(updated["nodes"][3], original["nodes"][3])
        self.assertEqual(updated["models"], original["models"])
        self.assertEqual(result["rotate"], original["nodes"][2]["data"]["Object3d"]["transform"]["RotateTranslateScale"]["rotate"])

    def test_reject_duplicate_or_unowned_point(self):
        self.model["nodes"].append(copy.deepcopy(self.model["nodes"][2]))
        with self.assertRaisesRegex(ValueError, "exactly one"):
            update_positions(self.model, {"firepoint01": [1, 2, 3]}, self.refs)
        with self.assertRaisesRegex(ValueError, "matching donor control"):
            update_positions(self.model, {"firepoint02": [1, 2, 3]}, {})


if __name__ == "__main__":
    unittest.main()
