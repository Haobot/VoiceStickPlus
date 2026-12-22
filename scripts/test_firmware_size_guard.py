#!/usr/bin/env python3
"""scripts/firmware_size_guard.py 的单元测试（纯逻辑，不联网）。

运行：python3 scripts/test_firmware_size_guard.py
"""
import importlib.util
import json
import sys
import unittest
from pathlib import Path

SCRIPT = Path(__file__).with_name("firmware_size_guard.py")


def load_module():
    spec = importlib.util.spec_from_file_location("firmware_size_guard", SCRIPT)
    mod = importlib.util.module_from_spec(spec)
    sys.modules[spec.name] = mod
    spec.loader.exec_module(mod)
    return mod


guard = load_module()


class TestFirmwareSizeGuard(unittest.TestCase):
    def setUp(self):
        self.sizes = {"total_size": 100, "flash_code": 50, "used_diram_ratio": 0.5}
        self.budget = {
            "metrics": {
                "total_size": {"max": 200, "baseline": 100},
                "flash_code": {"max": 100, "baseline": 50},
                "used_diram_ratio": {"max": 0.6, "baseline": 0.5},
            }
        }

    def test_pass_at_baseline(self):
        self.assertEqual(guard.check(self.sizes, self.budget), [])

    def test_over_limit_is_error(self):
        self.sizes["total_size"] = 201
        errs = guard.check(self.sizes, self.budget)
        self.assertEqual(len(errs), 1)
        self.assertIn("total_size", errs[0])
        self.assertIn("201", errs[0])

    def test_equal_to_limit_is_ok(self):
        self.sizes["total_size"] = 200
        self.assertEqual(guard.check(self.sizes, self.budget), [])

    def test_missing_metric_is_error(self):
        del self.sizes["flash_code"]
        errs = guard.check(self.sizes, self.budget)
        self.assertTrue(any("flash_code" in e and "missing" in e for e in errs))

    def test_empty_budget_is_error(self):
        self.assertTrue(guard.check(self.sizes, {"metrics": {}}))

    def test_report_marks_over(self):
        self.sizes["total_size"] = 999
        report = guard.format_report(self.sizes, self.budget)
        self.assertIn("OVER", report)
        self.assertIn("total_size", report)

    def test_repo_budget_has_expected_metrics(self):
        budget = json.loads(guard.DEFAULT_BUDGET.read_text(encoding="utf-8"))
        metrics = budget["metrics"]
        for key in ("total_size", "flash_code", "flash_rodata", "used_diram", "used_diram_ratio"):
            self.assertIn(key, metrics)
            self.assertGreater(metrics[key]["max"], 0)
            self.assertGreater(metrics[key]["max"], metrics[key]["baseline"])


if __name__ == "__main__":
    unittest.main(verbosity=2)