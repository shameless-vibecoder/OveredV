#!/usr/bin/env python3
"""Summarise a bench_story00.sh frame log in 10-second buckets since the sortie."""
import sys


def main() -> int:
    base, tag = sys.argv[1], sys.argv[2]
    mark = int(open(f"{base}/mark_{tag}.txt").read())
    frames = [float(x) for x in open(f"{base}/frames_{tag}.log").read().split()][mark:]
    t = 0.0
    buckets: dict[int, list[float]] = {}
    for dt in frames:
        t += dt
        buckets.setdefault(int(t // 10000), []).append(dt)
    for k in sorted(buckets):
        v = sorted(buckets[k])
        n = len(v)
        print(f"{k * 10:4d}s {1000 * n / sum(v):5.1f} fps  p99 {v[int(n * 0.99)]:5.1f} ms  max {v[-1]:6.1f}  n={n}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
