# Copyright 2026 Kim2091 (Sparkles)
# SPDX-License-Identifier: Apache-2.0

"""Render check of the disk aureole (docs/night-sky.md, "Disk aureole"). Needs the built viewer, a GPU and numpy.

Usage: python tools/check_aureole.py [--viewer PATH]

Each view is rendered with rtx.atmosphere.cloudDiskAureole on and off. The difference is the glow:
  * 60 degrees from the sun it must stay a small part of the cloud's own light at the same pixel (patches of
    sun-coloured light on thin seams mean the light's path is ignored);
  * through a thin veil in front of the sun it must be there.
"""
import argparse
import pathlib
import subprocess
import sys
import tempfile

import numpy as np

ROOT = pathlib.Path(__file__).resolve().parent.parent
LUM = np.array([0.2126, 0.7152, 0.0722])

# name, sun elevation, view yaw from the sun, settings, lowest and highest allowed (glow / cloud light) peak
VIEWS = [
    ('overcast, 60 deg from the sun', 30, 60, {'cloudCoverageMean': 0.9}, 0.0, 0.3),
    ('broken cloud, low sun, 60 deg from it', 8, 60, {'cloudCoverageMean': 0.5}, 0.0, 0.5),
    ('thin veil over the sun', 30, 0, {'cloudCoverageMean': 0.7, 'cloudDensity': 1}, 30.0, 100.0),
]


def read_pfm(path):
    magic, size, scale, data = path.read_bytes().split(b'\n', 3)
    w, h = map(int, size.split())
    return np.frombuffer(data, '<f4').reshape(h, w, 3)[::-1]


def render(viewer, out, elevation, yaw, settings, aureole):
    cmd = [viewer, '--root', ROOT, '--sun-elevation', elevation, '--sun-azimuth', 0, '--yaw', yaw, '--pitch', 30,
           '--fov-y', 60, '--width', 960, '--height', 540, '--frames', 120, '--accumulate', 8]
    for key, value in {**settings, 'groundLevelAuto': False, 'cloudDiskAureole': aureole}.items():
        cmd += ['--set', f'rtx.atmosphere.{key}={value}']
    cmd += ['--out', out.with_suffix('.ppm'), '--hdr-out', out]
    subprocess.run([str(c) for c in cmd], check=True, capture_output=True, timeout=300)
    return read_pfm(out)[:432] @ LUM  # the sky part


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--viewer', default=ROOT / 'build' / 'cmake' / 'numos_viewer')
    args = parser.parse_args()
    failed = False
    with tempfile.TemporaryDirectory() as tmp:
        for name, elevation, yaw, settings, low, high in VIEWS:
            on = render(args.viewer, pathlib.Path(tmp) / 'on.pfm', elevation, yaw, settings, True)
            off = render(args.viewer, pathlib.Path(tmp) / 'off.pfm', elevation, yaw, settings, False)
            peak = float(((on - off) / np.maximum(off, 1e-9)).max())
            ok = low <= peak <= high
            failed |= not ok
            print(f'{"ok  " if ok else "FAIL"} {name}: peak glow {peak:.2f}x the cloud, allowed {low:g} to {high:g}')
    sys.exit(1 if failed else 0)


if __name__ == '__main__':
    main()
