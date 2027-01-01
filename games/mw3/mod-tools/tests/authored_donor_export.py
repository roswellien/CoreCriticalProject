"""Create a no-source donor project and prepared authored inputs for desktop checks.

Native admission and missing parallel components are injected only in this test
helper. The product preparer still refuses their absence.
"""

import json
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
from test_donor_prepare_export import PreparationTests, fixture


def main():
    root = Path(sys.argv[1]).resolve()
    root.mkdir(parents=True)
    case = PreparationTests()
    case.root = root
    case.request, case.runtime, case.stock = fixture(root)
    case.order = []
    result = case.run_prepare()
    print(json.dumps(result))


if __name__ == '__main__':
    main()
