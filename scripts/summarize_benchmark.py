#!/usr/bin/env python3
import re
import statistics
import sys


def percentile(values, q):
    if not values:
        raise ValueError("percentile requires at least one value")
    if len(values) == 1:
        return values[0]

    sorted_values = sorted(values)
    position = (len(sorted_values) - 1) * q
    lower = int(position)
    upper = min(lower + 1, len(sorted_values) - 1)
    weight = position - lower
    return sorted_values[lower] * (1.0 - weight) + sorted_values[upper] * weight


def parse_thresholds(args):
    thresholds = {}
    fail_on_regression = False

    index = 0
    while index < len(args):
        arg = args[index]
        if arg == "--fail-on-regression":
            fail_on_regression = True
            index += 1
            continue
        if arg == "--threshold":
            if index + 1 >= len(args):
                raise SystemExit("--threshold requires NAME=MS")
            raw_threshold = args[index + 1]
            index += 2
        elif arg.startswith("--threshold="):
            raw_threshold = arg.split("=", 1)[1]
            index += 1
        else:
            raise SystemExit(
                "usage: summarize_benchmark.py <results_file> <warmup_samples> "
                "[--threshold NAME=MS ...] [--fail-on-regression]"
            )

        if "=" not in raw_threshold:
            raise SystemExit("--threshold requires NAME=MS")
        name, value = raw_threshold.rsplit("=", 1)
        name = name.strip()
        if not name:
            raise SystemExit("--threshold metric name cannot be empty")
        try:
            thresholds[name] = float(value)
        except ValueError as exc:
            raise SystemExit(f"invalid threshold value for {name}: {value}") from exc

    return thresholds, fail_on_regression


def main() -> int:
    if len(sys.argv) < 3:
        raise SystemExit(
            "usage: summarize_benchmark.py <results_file> <warmup_samples> "
            "[--threshold NAME=MS ...] [--fail-on-regression]"
        )

    path = sys.argv[1]
    warmup_samples = max(0, int(sys.argv[2]))
    thresholds, fail_on_regression = parse_thresholds(sys.argv[3:])
    metric_pattern = re.compile(r"^\s*(.+?)\s*:\s*([0-9]+(?:\.[0-9]+)?)\s+ms\s*$")
    samples = []
    current = {}

    with open(path, "r", encoding="utf-8") as handle:
        for raw_line in handle:
            line = raw_line.rstrip("\n")
            if line.startswith("=== SAMPLE "):
                if current:
                    samples.append(current)
                    current = {}
                continue

            match = metric_pattern.match(line)
            if match:
                current[match.group(1)] = float(match.group(2))

    if current:
        samples.append(current)

    if not samples:
        raise SystemExit("No benchmark samples were parsed.")

    exceeded = []
    metric_names = list(samples[0].keys())
    for metric in metric_names:
        values = [sample[metric] for sample in samples if metric in sample]
        effective_values = values[warmup_samples:] if warmup_samples < len(values) else values
        summary_values = effective_values if warmup_samples > 0 and effective_values else values
        median = statistics.median(values)
        mean = statistics.fmean(values)
        min_value = min(values)
        max_value = max(values)
        p90 = percentile(values, 0.90)
        summary_median = statistics.median(summary_values)

        print(f"{metric}:")
        for index, value in enumerate(values, start=1):
            print(f"  - sample {index}: {value:.3f} ms")
        print(f"  samples: {len(values)}")
        print(f"  median: {median:.3f} ms")
        print(f"  mean:   {mean:.3f} ms")
        print(f"  min:    {min_value:.3f} ms")
        print(f"  max:    {max_value:.3f} ms")
        print(f"  p90:    {p90:.3f} ms")
        if warmup_samples > 0 and effective_values:
            print(
                f"  post-warmup median ({warmup_samples} dropped): "
                f"{statistics.median(effective_values):.3f} ms"
            )
            print(
                f"  post-warmup mean   ({warmup_samples} dropped): "
                f"{statistics.fmean(effective_values):.3f} ms"
            )
            print(
                f"  post-warmup p90    ({warmup_samples} dropped): "
                f"{percentile(effective_values, 0.90):.3f} ms"
            )

        threshold = thresholds.get(metric)
        if threshold is not None:
            status = "PASS" if summary_median <= threshold else "FAIL"
            print(f"  threshold median <= {threshold:.3f} ms: {status}")
            if summary_median > threshold:
                exceeded.append((metric, summary_median, threshold))

    if exceeded:
        print("\nThreshold regressions:")
        for metric, actual, threshold in exceeded:
            print(f"  - {metric}: median {actual:.3f} ms > threshold {threshold:.3f} ms")
        if fail_on_regression:
            return 2

    return 0


if __name__ == "__main__":
    raise SystemExit(main())
