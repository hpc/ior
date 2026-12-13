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


def check_rank_statistics(rows, log, count):
    creation, = (row for row in rows if row["operation"] == "File creation")
    with open(log, encoding="utf-8") as stream:
        lines = stream.read().splitlines()
    for name in ("rate", "time"):
        start = lines.index(f"Per process result ({name}):") + 1
        values = []
        for line in lines[start:]:
            if line.startswith("Per process result "):
                break
            if line.startswith("Test File creation "):
                values.extend(map(float, line.split()[-1].split(",")))
        if len(values) != count:
            raise ValueError(f"expected {count} {name} samples, got {values}")
        stats = creation[name]["per_rank"]
        expected = {"min": min(values), "max": max(values), "mean": sum(values) / count}
        for key, value in expected.items():
            # The log uses %e, with six digits after the decimal point.
            if not math.isclose(stats[key], value, rel_tol=1e-6):
                raise ValueError((name, key, stats[key], value))


def main():
    rank_log = len(sys.argv) == 6 and sys.argv[4] == "--rank-log"
    if len(sys.argv) not in (4, 5) and not rank_log:
        raise SystemExit("usage: test-mdtest-summary.py SUMMARY.json ITERATIONS TASKS "
                         "[FILE_CREATES | --rank-log LOG]")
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
            if ("per_rank" in metric) != rank_log:
                raise ValueError(f"unexpected per_rank presence for {row['operation']} {name}")
            if rank_log and set(metric["per_rank"]) != {"max", "min", "mean"}:
                raise ValueError(metric["per_rank"])
            if expected_iterations == 1:
                assert metric["stddev"] == 0, (row["operation"], metric)
    if rank_log:
        check_rank_statistics(data["summary"], sys.argv[5], expected_tasks * expected_iterations)
    if len(sys.argv) == 5:
        creates, = (row for row in data["summary"] if row["operation"] == "File creation")
        observed = creates["time"]["mean"] * creates["rate"]["mean"]
        if expected_iterations != 1 or expected_tasks != 1 or not math.isclose(observed, int(sys.argv[4])):
            raise ValueError(f"unexpected file creation count {observed}")
    print("mdtest summary JSON regression cases passed")


if __name__ == "__main__":
    main()
