"""Summarize the synchronized read window from one validated probe CSV."""
import argparse
import csv
import math
import statistics
from collections import defaultdict
from pathlib import Path


def summarize(path, readers):
    rounds = defaultdict(dict)
    with path.open(newline="") as src:
        for record in csv.DictReader(src):
            r, slot, begin, end = (int(record[key]) for key in ("round", "slot", "start_tick", "end_tick"))
            if slot in rounds[r] or end <= begin:
                raise ValueError(f"invalid slot or interval in round {r}")
            rounds[r][slot] = begin, end
    slots = {slot for slot in range(96) if 3 * (2 * ((slot // 3) % 16) + (slot // 3) // 16) + slot % 3 < readers}
    if set(rounds) != set(range(41)) or any(set(row) != slots for row in rounds.values()):
        raise ValueError("incomplete rounds or unexpected active readers")
    windows, skews, local = [], [], []
    for r in range(1, 41):
        starts, ends = zip(*rounds[r].values())
        windows.append(max(ends) - min(starts))
        skews.append(max(starts) - min(starts))
        local.extend(end - start for start, end in rounds[r].values())
    return (statistics.median(windows), sorted(windows)[math.ceil(0.95 * len(windows)) - 1],
            statistics.median(skews), statistics.median(local))


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("csv", type=Path)
    parser.add_argument("readers", type=int, choices=(16, 32, 48, 96))
    args = parser.parse_args()
    metrics = summarize(args.csv, args.readers)
    print("wave_p50_us,wave_p95_us,start_skew_p50_us,core_p50_us")
    print(",".join(f"{ticks / 1000:.4f}" for ticks in metrics))
