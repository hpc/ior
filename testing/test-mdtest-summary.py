#!/usr/bin/env python3
import json
import math
import sys


def reject_constant(value):
    raise ValueError(f"non-standard JSON constant: {value}")


def check_metric(metric, label, unit):
    assert isinstance(metric, dict), label
    if metric["unit"] != unit:
        raise ValueError(f"{label}: expected {unit}, got {metric['unit']}")
    for key in ("max", "min", "mean", "stddev"):
        value = metric[key]
        assert value is None or (isinstance(value, (int, float)) and math.isfinite(value)), (label, key, value)


def main():
    if len(sys.argv) not in (4, 5):
        raise SystemExit("usage: test-mdtest-summary.py SUMMARY.json ITERATIONS TASKS [FILE_CREATES]")
    path, expected_iterations, expected_tasks = sys.argv[1:4]
    expected_iterations = int(expected_iterations)
    expected_tasks = int(expected_tasks)
    with open(path, encoding="utf-8") as stream:
        data = json.load(stream, parse_constant=reject_constant)

    assert isinstance(data, dict) and isinstance(data["summary"], list), "summary must be an array"
    assert data["summary"], "summary must contain at least one operation"
    for row in data["summary"]:
        assert row["tasks"] == expected_tasks, row
        assert row["iterations"] == expected_iterations, row
        assert isinstance(row["operation"], str) and row["operation"], row
        metrics = {key: value for key, value in row.items() if key in ("rate", "time")}
        assert metrics, row
        for name, metric in metrics.items():
            check_metric(metric, row["operation"], "s" if name == "time" else "ops/sec")
            if expected_iterations == 1:
                assert metric["stddev"] == 0, (row["operation"], metric)
    if len(sys.argv) == 5:
        creates, = (row for row in data["summary"] if row["operation"] == "File creation")
        observed = creates["time"]["mean"] * creates["rate"]["mean"]
        if expected_iterations != 1 or expected_tasks != 1 or not math.isclose(observed, int(sys.argv[4])):
            raise ValueError(f"unexpected file creation count {observed}")
    print("mdtest summary JSON regression cases passed")


if __name__ == "__main__":
    main()
