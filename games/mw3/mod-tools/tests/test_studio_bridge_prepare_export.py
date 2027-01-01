"""The guarded dispatcher reaches preparation with machine-owned paths only."""

import importlib.util
import sys
import tempfile
import types
import unittest
from pathlib import Path
from unittest.mock import patch

TOOLS = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(TOOLS), str(TOOLS.parents[2]/'tools/packs')]
import studio_bridge_donor as bridge


class PrepareBridgeTests(unittest.TestCase):
    def test_guard_refuses_before_loading_preparation(self):
        with patch.object(bridge, 'ENABLED', False), patch.object(bridge, '_load_fixed_sibling') as load:
            result = bridge.dispatch(types.SimpleNamespace(command='prepare-export', request=Path('absent')))
        self.assertFalse(result['ok'])
        load.assert_not_called()

    def test_dispatch_uses_explicit_machine_paths(self):
        with tempfile.TemporaryDirectory() as temporary:
            root = Path(temporary)
            arguments = types.SimpleNamespace(command='prepare-export', request=root/'prepare.json',
                runtime=root/'runtime.exe', install=root/'stock', blender=None)
            handler = types.SimpleNamespace(run_prepare_export=lambda *args, **kwargs: dict(ok=True, received=args))
            with patch.object(bridge, 'ENABLED', True), patch.object(bridge, '_load_fixed_sibling', return_value=handler):
                result = bridge.dispatch(arguments)
            self.assertEqual(result['received'], (arguments.request, arguments.runtime, arguments.install))


if __name__ == '__main__':
    unittest.main()
