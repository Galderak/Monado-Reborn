"""Reproduce the review list from the original normalized-coordinate audit CSV."""
import csv
import sys


def suspect(r):
    # Mean channel error in source texels, plus peak error averaged over a
    # 12x12 grid. Local testing catches a missing atlas cell on a large sheet.
    return (bool(r['note']) or bool(r['collapsed']) or
            max(float(r[c]) for c in ('red', 'green', 'blue', 'alpha')) >= 8 or
            float(r['local']) >= 70 or float(r['rgb_delta']) >= 12)


if __name__ == '__main__':
    with open(sys.argv[1], newline='') as f:
        for key in sorted({r['key'] for r in csv.DictReader(f) if suspect(r)}):
            print(key)
