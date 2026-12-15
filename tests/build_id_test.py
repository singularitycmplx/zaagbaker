#!/usr/bin/env python3
"""Checks commit IDs for checkouts and source archives."""

import importlib.util
from pathlib import Path
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parent.parent
spec = importlib.util.spec_from_file_location("build_id", ROOT / "cmake" / "build_id.py")
build_id = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build_id)


class BuildIdTest(unittest.TestCase):
    def test_checkout_and_archive(self):
        with tempfile.TemporaryDirectory() as directory:
            root = Path(directory)
            subprocess.run(["git", "init", "-q", str(root)], check=True)
            subprocess.run(["git", "-C", str(root), "-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                            "commit", "-q", "--allow-empty", "-m", "test"], check=True)
            commit = subprocess.check_output(["git", "-C", str(root), "rev-parse", "HEAD"], text=True).strip()
            self.assertEqual(build_id.source_commit(root), commit[:12])
            archive = root / "source"
            (archive / "cmake").mkdir(parents=True)
            marker = archive / "cmake" / "git_commit.txt"
            marker.write_text("$Format:%H$\n", encoding="utf-8")
            self.assertEqual(build_id.source_commit(archive), "unknown")
            marker.write_text(commit + "\n", encoding="utf-8")
            self.assertEqual(build_id.source_commit(archive), commit[:12])


if __name__ == "__main__":
    unittest.main()
