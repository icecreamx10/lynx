# Copyright 2026 The Lynx Authors. All rights reserved.
# Licensed under the Apache License Version 2.0 that can be found in the
# LICENSE file in the root directory of this source tree.

import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import types
import unittest
from unittest import mock


class CoreJsBuildTest(unittest.TestCase):
    def setUp(self):
        helper = types.ModuleType("pnpm_helper")
        helper.get_pnpm_env = lambda: {}
        helper.run_pnpm_command = mock.Mock()
        spec = importlib.util.spec_from_file_location(
            "core_js_build", Path(__file__).with_name("build.py")
        )
        self.module = importlib.util.module_from_spec(spec)
        with mock.patch.dict(sys.modules, {"pnpm_helper": helper}):
            spec.loader.exec_module(self.module)
        self.run = helper.run_pnpm_command
        self.temp = tempfile.TemporaryDirectory()
        self.addCleanup(self.temp.cleanup)
        previous_cwd = os.getcwd()
        self.addCleanup(os.chdir, previous_cwd)
        self.root = Path(self.temp.name)
        self.module.rootPath = str(self.root)
        self.module.outputPath = str(self.root / "output")
        (self.root / "output").mkdir()

    def build(self):
        self.module.build("ios", str(self.root / "dist/core.js"),
                          str(self.root / "dist/core-dev.js"), None)

    def test_child_build_failure_is_nonzero_and_does_not_copy(self):
        self.run.side_effect = subprocess.CalledProcessError(2, ["pnpm", "build"])
        with self.assertRaises(SystemExit) as error:
            self.build()
        self.assertEqual(error.exception.code, 1)
        self.assertEqual(self.run.call_count, 1)
        self.assertFalse((self.root / "dist/core.js").exists())

    def test_missing_artifact_is_a_build_failure(self):
        with self.assertRaises(SystemExit) as error:
            self.build()
        self.assertEqual(error.exception.code, 1)
        self.assertFalse((self.root / "dist/core.js").exists())

    def test_success_copies_both_artifacts(self):
        (self.root / "output/lynx_core.js").write_text("release")
        (self.root / "output/lynx_core_dev.js").write_text("development")
        self.build()
        self.assertEqual((self.root / "dist/core.js").read_text(), "release")
        self.assertEqual((self.root / "dist/core-dev.js").read_text(), "development")


if __name__ == "__main__":
    unittest.main()
