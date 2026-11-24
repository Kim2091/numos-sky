# Copyright 2026 Kim2091 (Sparkles)
# SPDX-License-Identifier: Apache-2.0

"""Render regression tests for NUMOS in the headless numos_viewer (docs/render-tests.md).

Renders every case of tests/render/cases.toml with a reference build and a candidate build and
compares them: no stored golden images. Writes build/render_tests/<timestamp>/ (summary.json,
report.md, sheets/*.png) and exits nonzero on any failure.

Usage:
  python tools/render_tests.py                          # origin/main (built in build/) against this worktree
  python tools/render_tests.py --ref 41842c6 --cand 4e4c16e
  python tools/render_tests.py --ref-path ../numos-a --cand-path ../numos-b
  python tools/render_tests.py --cases "fog-*" --full

Needs Pillow and NumPy, which may live in the user site-packages: run it with plain `python` (or
`python -P`), not `python -I`. Commit builds need slangc: --slangc, NUMOS_SLANGC or git config numos.slangc.
"""
import argparse
import ctypes
import datetime
import fnmatch
import hashlib
import json
import math
import os
import pathlib
import re
import shutil
import subprocess
import sys
import time
import tomllib

import numpy as np
from PIL import Image, ImageDraw

ROOT = pathlib.Path(__file__).resolve().parent.parent
CATALOG = ROOT / 'tests' / 'render' / 'cases.toml'
TREES = ROOT / 'build' / 'render_tests' / 'trees'
# The paths whose committed changes are applied to commit builds, so both sides render with the
# same test viewer. The generated pass table is rebuilt by regen.py instead.
VIEWER_PATCH_PATHS = ['viewer', 'CMakeLists.txt', ':(exclude)viewer/generated']
# Viewer options that only a viewer with the test additions understands, by capability name.
CAPABILITY_FLAGS = {
    'hdr-raw': '"--hdr-raw"', 'depth-out': '"--depth-out"', 'fly-offset': '"--fly-offset"',
    'require-discrete': '"--require-discrete"', 'scene': '"--scene"', 'weather-switch-frame': '"--weather-switch-frame"',
}


class HarnessError(Exception):
    """Stops the whole run (no discrete GPU, a busy GPU, a failed build)."""


class Skip(Exception):
    """Skips one check, with the reason."""


def log(msg):
    print(msg, flush=True)


def git(*args, cwd=ROOT, check=True):
    r = subprocess.run(['git', *args], cwd=cwd, capture_output=True, text=True)
    if check and r.returncode != 0:
        raise HarnessError(f'git {" ".join(args)} failed: {r.stderr.strip()}')
    return r.stdout.strip()


# ---------------------------------------------------------------------------------------------
# GPU preflight

def vulkan_devices():
    """(name, type) of every Vulkan physical device, via the loader, without creating a device."""
    try:
        vk = ctypes.WinDLL('vulkan-1') if os.name == 'nt' else ctypes.CDLL('libvulkan.so.1')
    except OSError as e:
        raise HarnessError(f'no Vulkan loader: {e}')

    class AppInfo(ctypes.Structure):
        _fields_ = [('sType', ctypes.c_uint32), ('pNext', ctypes.c_void_p), ('pApplicationName', ctypes.c_char_p),
                    ('applicationVersion', ctypes.c_uint32), ('pEngineName', ctypes.c_char_p),
                    ('engineVersion', ctypes.c_uint32), ('apiVersion', ctypes.c_uint32)]

    class InstanceInfo(ctypes.Structure):
        _fields_ = [('sType', ctypes.c_uint32), ('pNext', ctypes.c_void_p), ('flags', ctypes.c_uint32),
                    ('pApplicationInfo', ctypes.POINTER(AppInfo)), ('enabledLayerCount', ctypes.c_uint32),
                    ('ppEnabledLayerNames', ctypes.c_void_p), ('enabledExtensionCount', ctypes.c_uint32),
                    ('ppEnabledExtensionNames', ctypes.c_void_p)]

    app = AppInfo(0, None, b'render_tests', 0, None, 0, (1 << 22) | (3 << 12))
    info = InstanceInfo(1, None, 0, ctypes.pointer(app), 0, None, 0, None)
    instance = ctypes.c_void_p()
    if vk.vkCreateInstance(ctypes.byref(info), None, ctypes.byref(instance)) != 0:
        raise HarnessError('vkCreateInstance failed')
    try:
        count = ctypes.c_uint32()
        vk.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), None)
        devices = (ctypes.c_void_p * count.value)()
        vk.vkEnumeratePhysicalDevices(instance, ctypes.byref(count), devices)
        out = []
        types = {0: 'other', 1: 'integrated', 2: 'discrete', 3: 'virtual', 4: 'cpu'}
        for d in devices:
            props = ctypes.create_string_buffer(4096)  # VkPhysicalDeviceProperties is 824 bytes
            vk.vkGetPhysicalDeviceProperties(ctypes.c_void_p(d), props)
            device_type = int.from_bytes(props.raw[16:20], 'little')
            name = props.raw[20:276].split(b'\0', 1)[0].decode(errors='replace')
            out.append((name, types.get(device_type, str(device_type))))
        return out
    finally:
        vk.vkDestroyInstance(instance, None)


def gpu_preflight(allow_busy):
    devices = vulkan_devices()
    discrete = [n for n, t in devices if t == 'discrete']
    log('Vulkan devices: ' + ', '.join(f'{n} ({t})' for n, t in devices))
    if not discrete:
        raise HarnessError('no discrete GPU: the viewer would fall back to another device, so nothing runs')
    busy = None
    if shutil.which('nvidia-smi'):
        samples = []
        for _ in range(3):
            r = subprocess.run(['nvidia-smi', '--query-gpu=utilization.gpu', '--format=csv,noheader,nounits'],
                               capture_output=True, text=True)
            try:
                samples.append(min(int(x) for x in r.stdout.split()))
            except ValueError:
                break
            time.sleep(0.3)
        if samples:
            busy = min(samples)
            log(f'GPU utilization before the run: {samples} %')
            if busy > 40 and not allow_busy:
                raise HarnessError(f'the GPU is busy ({busy} % utilization): not waiting; run again when it is free '
                                   '(or pass --allow-busy, and ignore any timing)')
    return {'devices': devices, 'discrete': discrete[0], 'utilization_percent': busy}


# ---------------------------------------------------------------------------------------------
# Builds

def find_slangc(arg):
    for c in (arg, os.environ.get('NUMOS_SLANGC'), git('config', '--get', 'numos.slangc', check=False)):
        if c and pathlib.Path(c).is_file():
            return str(pathlib.Path(c))
    return None


def slangc_version(slangc):
    r = subprocess.run([slangc, '-version'], capture_output=True, text=True)
    return (r.stdout + r.stderr).strip().splitlines()[0] if (r.stdout + r.stderr).strip() else '?'


def viewer_patch(sha):
    """The test viewer's committed changes since this side's merge base with HEAD."""
    base = git('merge-base', 'HEAD', sha)
    patch = subprocess.run(['git', 'diff', '--binary', base, 'HEAD', '--', *VIEWER_PATCH_PATHS], cwd=ROOT,
                           capture_output=True).stdout
    dirty = git('status', '--porcelain', '--', 'viewer', 'CMakeLists.txt')
    if dirty:
        log('note: uncommitted viewer changes are not applied to commit builds:\n  ' + dirty.replace('\n', '\n  '))
    return patch, base


def run_logged(cmd, logfile, cwd=None, env=None):
    with open(logfile, 'ab') as f:
        f.write(('\n$ ' + ' '.join(str(c) for c in cmd) + '\n').encode())
        f.flush()
        r = subprocess.run(cmd, cwd=cwd, env=env, stdout=f, stderr=subprocess.STDOUT)
    return r.returncode


def cmake_build(tree, logfile):
    """Configures and builds numos_viewer in <tree>/build/cmake with the Visual Studio toolchain."""
    script = tree / 'build' / 'render_tests_build.cmd'
    script.parent.mkdir(parents=True, exist_ok=True)
    script.write_text('\r\n'.join([
        '@echo off',
        'setlocal',
        'set "VSWHERE=%ProgramFiles(x86)%\\Microsoft Visual Studio\\Installer\\vswhere.exe"',
        'for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires '
        'Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VSINSTALL=%%i"',
        'if not defined VSINSTALL (echo No Visual Studio with the C++ tools & exit /b 1)',
        'call "%VSINSTALL%\\VC\\Auxiliary\\Build\\vcvarsall.bat" x64 >nul || exit /b 1',
        'cd /d "%~dp0.."',
        'if not exist build\\cmake\\build.ninja (',
        '  cmake -S . -B build\\cmake -G Ninja -DCMAKE_BUILD_TYPE=Release -DNUMOS_BUILD_TESTS=OFF '
        '-DNUMOS_BUILD_VIEWER_UI=OFF || exit /b 1',
        ')',
        'cmake --build build\\cmake --target numos_viewer -j 4 || exit /b 1',
        '']))
    if os.name != 'nt':
        raise HarnessError('commit builds are written for Windows (Visual Studio); build the trees yourself and '
                           'use --ref-path/--cand-path')
    return run_logged(['cmd', '/c', str(script)], logfile)


def build_commit(rev, use_patch, slangc, rebuild):
    """A worktree of `rev` under build/render_tests/trees, with the test viewer applied, built once."""
    sha = git('rev-parse', '--verify', rev + '^{commit}')
    patch, base = viewer_patch(sha) if use_patch else (b'', None)
    tag = hashlib.sha1(patch).hexdigest()[:8] if patch else 'plain'
    tree = TREES / f'{sha[:12]}-{tag}'
    stamp = tree / 'build' / 'render_tests_stamp.json'
    if not slangc:
        # Without slangc a tree built earlier is used as it is.
        if stamp.is_file() and not rebuild:
            return tree, json.loads(stamp.read_text())
        raise HarnessError(f'building {rev} needs slangc: --slangc, NUMOS_SLANGC or git config numos.slangc')
    info = {'rev': rev, 'commit': sha, 'viewer_patch': tag, 'patch_base': base, 'slangc': slangc_version(slangc)}
    if stamp.is_file() and not rebuild:
        old = json.loads(stamp.read_text())
        if old.get('slangc') == info['slangc']:
            return tree, info
    if tree.exists():
        git('worktree', 'remove', '--force', str(tree), check=False)
        shutil.rmtree(tree, ignore_errors=True)
        git('worktree', 'prune')
    TREES.mkdir(parents=True, exist_ok=True)
    log(f'building {rev} ({sha[:12]}, viewer patch {tag}) in {tree}')
    git('worktree', 'add', '--detach', str(tree), sha)
    logfile = TREES / f'{tree.name}.log'
    logfile.write_text('')
    if patch:
        pfile = TREES / f'{tree.name}.patch'
        pfile.write_bytes(patch)
        if run_logged(['git', 'apply', '--3way', '--whitespace=nowarn', str(pfile)], logfile, cwd=tree) != 0:
            raise HarnessError(f'the test viewer patch does not apply to {rev}: see {logfile}; '
                               'use --no-viewer-patch or a path side')
    env = dict(os.environ, NUMOS_SLANGC=slangc)
    if run_logged([sys.executable, str(tree / 'tools' / 'regen.py')], logfile, cwd=tree, env=env) != 0:
        raise HarnessError(f'regen.py failed for {rev}: see {logfile}')
    if cmake_build(tree, logfile) != 0:
        raise HarnessError(f'the build failed for {rev}: see {logfile}')
    stamp.write_text(json.dumps(info, indent=2))
    return tree, info


def build_path(tree, slangc, logfile):
    env = dict(os.environ, NUMOS_SLANGC=slangc)
    if run_logged([sys.executable, str(tree / 'tools' / 'regen.py')], logfile, cwd=tree, env=env) != 0:
        raise HarnessError(f'regen.py failed in {tree}: see {logfile}')
    if run_logged(['cmd', '/c', str(tree / 'tools' / 'build.cmd')], logfile, cwd=tree) != 0:
        raise HarnessError(f'the build failed in {tree}: see {logfile}')


class Side:
    def __init__(self, label, root, info):
        self.label = label
        self.root = pathlib.Path(root).resolve()
        self.exe = self.root / 'build' / 'cmake' / ('numos_viewer.exe' if os.name == 'nt' else 'numos_viewer')
        if not self.exe.is_file():
            raise HarnessError(f'{label}: no viewer at {self.exe}: build it (tools/build.cmd) or pass --build')
        if not (self.root / 'build' / 'spirv').is_dir():
            raise HarnessError(f'{label}: no {self.root / "build" / "spirv"}: run tools/regen.py there')
        src = (self.root / 'viewer' / 'viewer_shared.cpp').read_text(errors='replace')
        self.caps = {c for c, flag in CAPABILITY_FLAGS.items() if flag in src}
        settings = self.root / 'include' / 'numos' / 'settings_fields.inl'
        self.settings_text = settings.read_text(errors='replace') if settings.is_file() else ''
        self.info = dict(info)
        self.info['root'] = str(self.root)
        self.info['capabilities'] = sorted(self.caps)
        if 'commit' not in self.info:
            self.info['commit'] = git('rev-parse', 'HEAD', cwd=self.root, check=False)
            self.info['dirty'] = bool(git('status', '--porcelain', '--untracked-files=no', cwd=self.root, check=False))

    def knows_setting(self, key):
        return f'"{key}"' in self.settings_text or bool(re.match(r'rtx\.atmosphere\.moon\d\.', key))


def prepare_side(label, rev, path, args, slangc):
    if path:
        root = pathlib.Path(path).resolve()
        if args.build:
            if not slangc:
                raise HarnessError('--build needs slangc (--slangc, NUMOS_SLANGC or git config numos.slangc)')
            log(f'building {label} in {root}')
            build_path(root, slangc, root / 'build' / 'render_tests_build.log')
        return Side(label, root, {'path': str(root)})
    tree, info = build_commit(rev, not args.no_viewer_patch, slangc, args.rebuild)
    return Side(label, tree, info)


# ---------------------------------------------------------------------------------------------
# Images

def read_ppm(path):
    return np.asarray(Image.open(path).convert('RGB'), dtype=np.float32)


def read_pfm(path):
    with open(path, 'rb') as f:
        kind = f.readline().strip()
        w, h = (int(x) for x in f.readline().split())
        scale = float(f.readline())
        data = np.frombuffer(f.read(), dtype='<f4' if scale < 0 else '>f4')
    channels = 3 if kind == b'PF' else 1
    img = data[:w * h * channels].reshape(h, w, channels)
    return np.flipud(img).astype(np.float32)


def luminance(img):
    return img[..., 0] * 0.2126 + img[..., 1] * 0.7152 + img[..., 2] * 0.0722


def heat(values, scale):
    """Black, red, yellow, white for 0 .. scale."""
    v = np.clip(values / max(scale, 1e-9), 0.0, 1.0)
    rgb = np.stack([np.clip(3 * v, 0, 1), np.clip(3 * v - 1, 0, 1), np.clip(3 * v - 2, 0, 1)], axis=-1)
    return (rgb * 255).astype(np.uint8)


def diff_stats(a, b, tol):
    """Display-image (8-bit) difference of b against a: where and how much."""
    d = np.abs(a - b)
    per_pixel = d.max(axis=2)
    changed = per_pixel > tol
    h, w = per_pixel.shape
    s = {
        'mean_abs': round(float(d.mean()), 4),
        'max_abs': int(per_pixel.max()),
        'changed_share': round(float(changed.mean()), 6),
        'p99_abs': round(float(np.percentile(per_pixel, 99)), 2),
        'mean_signed_luma': round(float((luminance(b) - luminance(a)).mean()), 4),
    }
    mse = float((d ** 2).mean())
    s['psnr_db'] = round(10 * math.log10(255.0 ** 2 / mse), 2) if mse > 0 else None
    if changed.any():
        ys, xs = np.nonzero(changed)
        s['changed_bbox'] = [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]
        # The changed share in a 3 x 3 grid of the frame, rows top to bottom.
        s['changed_grid'] = [[round(float(changed[h * r // 3:h * (r + 1) // 3, w * c // 3:w * (c + 1) // 3].mean()), 4)
                              for c in range(3)] for r in range(3)]
    return s, per_pixel


def hdr_stats(a, b):
    """Linear (HDR) difference of b against a, in luminance."""
    la, lb = luminance(a), luminance(b)
    finite = np.isfinite(la) & np.isfinite(lb)
    la, lb = la[finite], lb[finite]
    if la.size == 0:
        return {}
    scale = max(float(np.percentile(np.abs(la), 99)), 1e-12)
    rel = np.abs(lb - la) / (np.abs(la) + scale * 1e-3)
    return {
        'mean_luma_ref': float(la.mean()), 'mean_luma_cand': float(lb.mean()),
        'mean_ratio': round(float(lb.mean() / la.mean()), 5) if la.mean() != 0 else None,
        'rel_mean': round(float(rel.mean()), 6), 'rel_p99': round(float(np.percentile(rel, 99)), 6),
        'rel_max': round(float(rel.max()), 6), 'identical': bool(np.array_equal(a, b)),
    }


def finite_stats(hdr):
    return {
        'nan': int(np.isnan(hdr).any(axis=2).sum()),
        'inf': int(np.isinf(hdr).any(axis=2).sum()),
        'negative': int((hdr < 0).any(axis=2).sum()),
        'min': float(np.nanmin(np.where(np.isinf(hdr), np.nan, hdr))) if np.isfinite(hdr).any() else None,
        'max': float(np.nanmax(np.where(np.isinf(hdr), np.nan, hdr))) if np.isfinite(hdr).any() else None,
    }


def dilate(mask, steps):
    out = mask.copy()
    for _ in range(steps):
        grown = out.copy()
        grown[1:, :] |= out[:-1, :]
        grown[:-1, :] |= out[1:, :]
        grown[:, 1:] |= out[:, :-1]
        grown[:, :-1] |= out[:, 1:]
        out = grown
    return out


def distance_from(mask, max_steps):
    """Steps (4-neighbor) from each pixel to `mask`, up to max_steps + 1."""
    dist = np.full(mask.shape, max_steps + 1, dtype=np.int32)
    cur = mask.copy()
    dist[cur] = 0
    for step in range(1, max_steps + 1):
        cur = dilate(cur, 1)
        dist[cur & (dist > step)] = step
    return dist


# ---------------------------------------------------------------------------------------------
# Viewer runs

class Run:
    pass


def set_arg(args, flag, value):
    """Replaces flag's value in args, or appends flag value."""
    out = list(args)
    if flag in out:
        out[out.index(flag) + 1] = str(value)
    else:
        out += [flag, str(value)]
    return out


def get_arg(args, flag, default):
    return float(args[args.index(flag) + 1]) if flag in args else default


class Runner:
    def __init__(self, outdir, defaults, gpu_name):
        self.outdir = outdir
        self.defaults = defaults
        self.gpu_name = gpu_name
        self.count = 0
        self.seconds = 0.0

    def run(self, side, case, tag, args, hdr=True, depth=False, validate=False, sequence=None, timings=False):
        """One viewer run; returns a Run with the image and whatever else was asked for."""
        missing = [c for c in case.get('needs', []) if c not in side.caps]
        if missing:
            raise Skip(f'{side.label} viewer lacks {", ".join(missing)}')
        d = self.outdir / 'runs' / case['name']
        d.mkdir(parents=True, exist_ok=True)
        stem = d / f'{side.label}-{tag}'
        ppm = stem.with_suffix('.ppm')
        cmd = [str(side.exe), '--root', str(side.root), '--out', str(ppm),
               '--width', str(case['width']), '--height', str(case['height']), '--frames', str(case['frames']),
               *case['args'], *args]
        if 'require-discrete' in side.caps:
            cmd.append('--require-discrete')
        hdr_mode = None
        if hdr:
            if '--accumulate' in cmd:
                # An accumulating run (the reference check) writes its average.
                cmd += ['--hdr-out', str(stem) + '.pfm']
                hdr_mode = 'accumulate'
            elif 'hdr-raw' in side.caps:
                cmd += ['--hdr-raw', str(stem) + '.pfm']
                hdr_mode = 'raw'
            else:
                # Without --hdr-raw the PFM is a one-frame accumulation, which drops non-finite values.
                cmd += ['--accumulate', '1', '--hdr-out', str(stem) + '.pfm']
                hdr_mode = 'accumulate'
        if depth:
            if 'depth-out' not in side.caps:
                raise Skip(f'{side.label} viewer lacks --depth-out')
            cmd += ['--depth-out', str(stem) + '_z.pfm']
        if validate:
            cmd.append('--validate')
        if timings:
            cmd.append('--timings')
        if sequence:
            seq = pathlib.Path(str(stem) + '_seq')
            shutil.rmtree(seq, ignore_errors=True)
            seq.mkdir(parents=True)
            cmd += ['--sequence-dir', str(seq), '--sequence-every', '1']
        t0 = time.perf_counter()
        r = subprocess.run(cmd, capture_output=True, text=True, timeout=600)
        elapsed = time.perf_counter() - t0
        self.count += 1
        self.seconds += elapsed
        out = r.stdout + r.stderr
        pathlib.Path(str(stem) + '.log').write_text('$ ' + subprocess.list2cmdline(cmd) + '\n' + out)
        m = re.search(r'^GPU: (.+)$', r.stdout, re.M)
        if r.returncode == 3 and '--scene unsupported' in out:
            raise Skip(out.strip().splitlines()[-1])
        if not m and r.returncode == 0:
            raise HarnessError(f'{side.label} {case["name"]}: the viewer rendered without reporting a discrete GPU; '
                               f'stopping. Log: {stem}.log')
        if m and m.group(1).strip() != self.gpu_name:
            raise HarnessError(f'the viewer used {m.group(1)!r}, not the discrete {self.gpu_name!r}; stopping')
        run = Run()
        run.cmd = cmd
        run.log = str(stem) + '.log'
        run.returncode = r.returncode
        run.seconds = elapsed
        run.ok = r.returncode == 0 and ppm.is_file()
        run.error = None if run.ok else (out.strip().splitlines() or ['?'])[-1]
        if not run.ok:
            return run
        run.image = read_ppm(ppm)
        run.png = stem.with_suffix('.png')
        Image.fromarray(run.image.astype(np.uint8)).save(run.png)
        ppm.unlink()
        run.hdr = read_pfm(str(stem) + '.pfm') if hdr_mode else None
        run.hdr_mode = hdr_mode
        run.depth = read_pfm(str(stem) + '_z.pfm')[..., 0] if depth else None
        mv = re.search(r'validation messages: (\d+)', out)
        run.validation = int(mv.group(1)) if mv else None
        run.validation_text = re.findall(r'^\[validation\] (.*)$', out, re.M)[:5]
        ms = re.search(r'^sun direction (\S+) (\S+) (\S+)$', out, re.M)
        run.sun_direction = [float(x) for x in ms.groups()] if ms else None
        run.timings = {z.strip(): float(ms_) for z, ms_ in re.findall(r'^gpu (.+?)\s+([\d.]+) ms$', out, re.M)}
        if sequence:
            frames = sorted(seq.glob('f*.ppm'))
            run.sequence = [read_ppm(f) for f in frames]
            shutil.rmtree(seq, ignore_errors=True)
        return run


# ---------------------------------------------------------------------------------------------
# Checks

def temporal_metrics(frames, warmup, mask=None):
    """Flicker of a still camera after warm-up, in 8-bit luminance steps.

    flicker: mean |L(t+1) - 2 L(t) + L(t-1)| / 2, the second difference, which a steady drift (wind
    moving the clouds) leaves alone. step: mean |L(t) - L(t-1)|, drift included."""
    lum = np.stack([luminance(f) for f in frames[warmup:]])
    if lum.shape[0] < 3:
        raise Skip('too few frames after warm-up')
    second = np.abs(lum[2:] - 2 * lum[1:-1] + lum[:-2]) / 2
    first = np.abs(lum[1:] - lum[:-1])
    per_pixel = second.mean(axis=0)
    sel = mask if mask is not None else np.ones(per_pixel.shape, bool)
    if not sel.any():
        raise Skip('the flicker mask selects no pixels')
    return {
        'flicker': round(float(per_pixel[sel].mean()), 4),
        'flicker_p99': round(float(np.percentile(per_pixel[sel], 99)), 3),
        'step': round(float(first.mean(axis=0)[sel].mean()), 4),
        'worst_frame': int(warmup + 1 + int(second.mean(axis=(1, 2)).argmax())),
        'frames': int(lum.shape[0]),
        'pixels': int(sel.sum()),
    }, per_pixel


def camera_rays(case, args):
    """World directions of every pixel center, matching the viewer's camera (viewer_shared.cpp)."""
    w, h = case['width'], case['height']
    yaw = math.radians(get_arg(args, '--yaw', 135.0))
    pitch = math.radians(get_arg(args, '--pitch', 8.0))
    fov = math.radians(get_arg(args, '--fov-y', 70.0))
    f = np.array([math.cos(pitch) * math.sin(yaw), math.sin(pitch), math.cos(pitch) * math.cos(yaw)])
    x = np.cross([0.0, 1.0, 0.0], f)
    x /= np.linalg.norm(x)
    y = np.cross(f, x)
    th = math.tan(fov / 2)
    u = ((np.arange(w) + 0.5) / w * 2 - 1) * th * w / h
    v = (1 - (np.arange(h) + 0.5) / h * 2) * th
    d = f[None, None, :] + u[None, :, None] * x[None, None, :] + v[:, None, None] * y[None, None, :]
    return d / np.linalg.norm(d, axis=2, keepdims=True)


def metric_halo(case, run, p):
    """Silhouettes of near objects against far background: the median background luminance in a rim
    1..r px from the object over that 2r..4r px away. Below 1 is a dark halo, above 1 a bright one.
    Pixels within sun_exclude_deg of the sun are left out, so its disc and glare do not count."""
    if run.depth is None or run.hdr is None:
        raise Skip('needs depth and HDR')
    obj = run.depth < p.get('object_max_z', 100.0)
    bg = run.depth > p.get('background_min_z', 300.0)
    if run.sun_direction is not None:
        to_sun = -np.array(run.sun_direction)
        angle = np.degrees(np.arccos(np.clip(camera_rays(case, case['args']) @ to_sun, -1, 1)))
        bg &= angle > p.get('sun_exclude_deg', 8.0)
    r = int(p.get('rim_px', 2))
    dist = distance_from(obj, 4 * r)
    rim = bg & (dist >= 1) & (dist <= r)
    far = bg & (dist >= 2 * r) & (dist <= 4 * r)
    lum = luminance(run.hdr)
    if rim.sum() < 20 or far.sum() < 20:
        raise Skip('too few silhouette pixels')
    ratio = float(np.median(lum[rim]) / max(float(np.median(lum[far])), 1e-30))
    return {'rim_over_far': round(ratio, 4), 'rim_pixels': int(rim.sum())}, ratio


def metric_sun_glow(case, run, p):
    """Surface pixels near a hidden sun over those 15..30 degrees from it, in luminance."""
    if run.depth is None or run.hdr is None or run.sun_direction is None:
        raise Skip('needs depth, HDR and the sun direction')
    rays = camera_rays(case, case['args'])
    to_sun = -np.array(run.sun_direction)
    angle = np.degrees(np.arccos(np.clip(rays @ to_sun, -1, 1)))
    surface = (run.depth < p.get('surface_max_z', 100.0)) & (rays[..., 1] > p.get('min_ray_y', 0.0))
    near = surface & (angle < p.get('near_deg', 6.0))
    far = surface & (angle > 15.0) & (angle < 30.0)
    if near.sum() < 10 or far.sum() < 10:
        raise Skip(f'the sun is not behind a surface in view ({int(near.sum())} near, {int(far.sum())} far pixels)')
    lum = luminance(run.hdr)
    ratio = float(lum[near].mean() / max(lum[far].mean(), 1e-30))
    return {'near_over_far': round(ratio, 4), 'near_pixels': int(near.sum())}, ratio


def metric_dark(case, run, p):
    """The brightest display value and the HDR luminance of pixels nearer than max_z."""
    mask = run.depth < p.get('max_z', 1e30) if run.depth is not None else np.ones(run.image.shape[:2], bool)
    v = run.image.max(axis=2)[mask]
    lum = luminance(run.hdr)[mask] if run.hdr is not None else np.zeros(1)
    return {'max_8bit': int(v.max()), 'mean_8bit': round(float(v.mean()), 4),
            'max_hdr_luma': float(np.nanmax(lum)), 'pixels': int(mask.sum())}, float(v.max())


METRICS = {'halo': metric_halo, 'sun_glow': metric_sun_glow, 'dark': metric_dark}


class CaseResult:
    def __init__(self, case):
        self.case = case
        self.status = 'pass'
        self.checks = {}
        self.notes = []
        self.sheet_rows = []

    def fail(self, check, why):
        self.status = 'fail'
        self.checks.setdefault(check, {})['status'] = 'fail'
        self.notes.append(f'{check}: {why}')

    def skip(self, check, why):
        self.checks[check] = {'status': 'skip', 'reason': str(why)}


def run_case(case, ref, cand, runner, cfg):
    res = CaseResult(case)
    tol = case['pixel_tolerance']
    need_depth = bool(case.get('metric')) or 'mask_max_z' in case.get('temporal', {})

    def get(side, tag, *a, runner_case=None, **k):
        r = runner.run(side, runner_case or case, tag, *a, **k)
        if not r.ok:
            raise RuntimeError(f'{side.label} {tag}: exit {r.returncode}: {r.error} (log {r.log})')
        return r

    # Render, A/B, finite, timings.
    try:
        ca = get(cand, 'a', [], depth=need_depth and 'depth-out' in cand.caps, timings=True)
    except Skip as e:
        res.status = 'skip'
        res.notes.append(str(e))
        return res
    except RuntimeError as e:
        res.fail('render', e)
        return res
    try:
        ra = get(ref, 'a', [], depth=need_depth and 'depth-out' in ref.caps, timings=True)
    except (Skip, RuntimeError) as e:
        ra = None
        res.fail('render', f'reference: {e}') if isinstance(e, RuntimeError) else res.skip('ab', e)
    res.checks['render'] = {'status': 'pass', 'seconds': round(ca.seconds, 2)}
    res.timings = {'reference': ra.timings if ra else {}, 'candidate': ca.timings}

    if ra is not None:
        s, per_pixel = diff_stats(ra.image, ca.image, tol)
        if ra.hdr is not None and ca.hdr is not None:
            s['hdr'] = hdr_stats(ra.hdr, ca.hdr)
        hdr_rel = s.get('hdr', {}).get('rel_p99', 0.0)
        real = s['changed_share'] > case['changed_share_limit'] or hdr_rel > case['hdr_rel_tolerance']
        expect = case['expect']
        s['expect'] = expect
        s['changed'] = bool(real)
        res.checks['ab'] = s
        s['status'] = 'pass'
        if expect == 'unchanged' and real:
            res.fail('ab', f'expected unchanged; {s["changed_share"] * 100:.3f} % of pixels differ by more than '
                           f'{tol} (max {s["max_abs"]}, mean {s["mean_abs"]}), linear luminance rel_p99 {hdr_rel:.3g}')
        elif expect == 'changed' and not real:
            s['note'] = 'expected a change and saw none'
            res.notes.append('ab: expected a change and saw none')
        res.sheet_rows.append(('A/B', [(ra.png, 'reference'), (ca.png, 'candidate'),
                                       (heat(per_pixel, cfg['heat_scale']), f'|diff| (white = {cfg["heat_scale"]})')]))

    if 'finite' in case['checks']:
        if ca.hdr is None:
            res.skip('finite', 'no HDR output')
        else:
            f = finite_stats(ca.hdr)
            f['source'] = ca.hdr_mode
            f['status'] = 'pass'
            res.checks['finite'] = f
            if ca.hdr_mode != 'raw':
                f['note'] = 'one-frame accumulation: NaN and Inf are dropped before the file'
            if f['nan'] or f['inf'] or f['negative']:
                res.fail('finite', f'{f["nan"]} NaN, {f["inf"]} Inf, {f["negative"]} negative pixels')

    # Determinism and validation: the same arguments again, with the validation layer on.
    if 'determinism' in case['checks'] or 'validate' in case['checks']:
        try:
            cb = get(cand, 'b', [], validate='validate' in case['checks'])
            if 'determinism' in case['checks']:
                s, per_pixel = diff_stats(ca.image, cb.image, 0)
                if ca.hdr is not None and cb.hdr is not None:
                    s['hdr'] = hdr_stats(ca.hdr, cb.hdr)
                s['status'] = 'pass'
                res.checks['determinism'] = s
                if s['max_abs'] > case['determinism_tolerance']:
                    res.fail('determinism', f'two identical runs differ by up to {s["max_abs"]} '
                                            f'({s["changed_share"] * 100:.3f} % of pixels)')
                    res.sheet_rows.append(('determinism', [(ca.png, 'run a'), (cb.png, 'run b (validation)'),
                                                           (heat(per_pixel, 4), '|diff| (white = 4)')]))
            if 'validate' in case['checks']:
                v = {'messages': cb.validation, 'first': cb.validation_text, 'status': 'pass'}
                res.checks['validate'] = v
                if cb.validation is None:
                    res.fail('validate', 'no validation summary in the log')
                elif cb.validation:
                    res.fail('validate', f'{cb.validation} validation messages, first: {cb.validation_text[:1]}')
        except RuntimeError as e:
            res.fail('determinism', e)

    if case.get('metric'):
        check_metric(res, case, ra, ca)
    if case.get('temporal'):
        check_temporal(res, case, ref, cand, runner, get, ra, ca)
    if case.get('motion'):
        check_motion(res, case, ref, cand, runner, get)
    if case.get('toggle'):
        check_toggle(res, case, ref, cand, get, cfg, ra)
    if case.get('reference'):
        check_reference(res, case, ref, cand, get)
    return res


def check_metric(res, case, ra, ca):
    p = dict(case['metric'])
    kind = p.pop('type')
    fn = METRICS[kind]
    out = {'type': kind, 'status': 'pass'}
    try:
        out['candidate'], value = fn(case, ca, p)
    except Skip as e:
        res.skip('metric', e)
        return
    ref_value = None
    if ra is not None:
        try:
            out['reference'], ref_value = fn(case, ra, p)
        except Skip as e:
            out['reference'] = f'skipped: {e}'
    res.checks['metric'] = out
    if 'min' in p and value < p['min']:
        res.fail('metric', f'{kind} {value:.4g} below the minimum {p["min"]}')
    if 'max' in p and value > p['max']:
        res.fail('metric', f'{kind} {value:.4g} above the maximum {p["max"]}')
    hdr_value = out['candidate'].get('max_hdr_luma')
    if 'max_hdr' in p and hdr_value is not None and hdr_value > p['max_hdr']:
        res.fail('metric', f'{kind}: linear luminance up to {hdr_value:.3g}, above {p["max_hdr"]}')


def check_temporal(res, case, ref, cand, runner, get, ra, ca):
    t = case['temporal']
    frames = int(t.get('frames', case['frames']))
    warmup = int(t.get('warmup', 16))
    sub = dict(case, frames=frames)
    out = {'frames': frames, 'warmup': warmup, 'status': 'pass'}
    maps = {}
    for side, key, still in ((cand, 'candidate', ca), (ref, 'reference', ra)):
        try:
            r = runner.run(side, sub, 'seq', [], hdr=False, sequence=True)
            if not r.ok:
                raise RuntimeError(r.error)
            mask = None
            if 'mask_max_z' in t:
                if still is None or still.depth is None:
                    raise Skip('the mask needs the depth')
                mask = still.depth < t['mask_max_z']
            out[key], maps[key] = temporal_metrics(r.sequence, warmup, mask)
        except Skip as e:
            out[key] = f'skipped: {e}'
        except RuntimeError as e:
            res.fail('temporal', f'{key}: {e}')
            return
    res.checks['temporal'] = out
    c, r = out.get('candidate'), out.get('reference')
    if not isinstance(c, dict):
        res.skip('temporal', c)
        return
    if 'max_flicker' in t and c['flicker'] > t['max_flicker']:
        res.fail('temporal', f'flicker {c["flicker"]} above {t["max_flicker"]}')
    if isinstance(r, dict):
        limit = r['flicker'] * t.get('max_ratio', 1.5) + t.get('floor', 0.05)
        out['limit'] = round(limit, 4)
        if c['flicker'] > limit:
            res.fail('temporal', f'flicker {c["flicker"]} against the reference\'s {r["flicker"]} (limit {limit:.4f})')
    scale = max(1.0, max(float(np.percentile(m, 99.5)) for m in maps.values()))
    res.sheet_rows.append(('flicker per pixel', [(heat(maps[k], scale), f'{k} flicker (white = {scale:.1f})')
                                                 for k in ('reference', 'candidate') if k in maps]))


def check_motion(res, case, ref, cand, runner, get):
    """The last frame of a moving run against a still run that ends in the same state."""
    m = case['motion']
    kind = m['kind']
    n = case['frames']
    if kind == 'fly':
        moving = ['--fly-speed', str(m['speed'])]
        still = ['--fly-offset', str(m['speed'] * n / 60.0)]
        need = 'fly-offset'
    elif kind == 'sun':
        el0 = get_arg(case['args'], '--sun-elevation', 25.0)
        moving = ['--sun-speed', str(m['speed'])]
        still = ['--sun-elevation', str(el0 + m['speed'] * (n - 1) / 60.0)]
        need = None
    else:
        raise HarnessError(f'{case["name"]}: unknown motion kind {kind}')
    out = {'kind': kind, 'speed': m['speed'], 'status': 'pass'}
    want_band = m.get('band_px')
    tiles = []
    for side, key in ((cand, 'candidate'), (ref, 'reference')):
        try:
            if need and need not in side.caps:
                raise Skip(f'{side.label} viewer lacks --{need}')
            mv = get(side, 'moving', moving, hdr=False)
            st_args = still if kind == 'fly' else []
            sub = dict(case, args=set_arg(case['args'], '--sun-elevation', still[1])) if kind == 'sun' else case
            st = runner.run(side, sub, 'still', st_args, hdr=False, depth=bool(want_band))
            if not st.ok:
                raise RuntimeError(st.error)
            s, per_pixel = diff_stats(st.image, mv.image, case['pixel_tolerance'])
            entry = {'lag_mean_abs': s['mean_abs'], 'lag_changed_share': s['changed_share'], 'lag_p99': s['p99_abs']}
            if want_band:
                obj = st.depth < m.get('object_max_z', 100.0)
                dist = distance_from(obj, want_band)
                band = (dist >= 1) & (dist <= want_band)
                rest = ~dilate(obj, want_band + 4)
                lum_d = np.abs(luminance(mv.image) - luminance(st.image))
                entry['trail_band'] = round(float(lum_d[band].mean()), 4) if band.any() else None
                entry['trail_rest'] = round(float(lum_d[rest].mean()), 4) if rest.any() else None
            out[key] = entry
            if key == 'candidate':
                tiles = [(mv.png, 'candidate moving'), (st.png, 'candidate still'),
                         (heat(per_pixel, 16), '|moving - still| (white = 16)')]
        except Skip as e:
            out[key] = f'skipped: {e}'
        except RuntimeError as e:
            res.fail('motion', f'{key}: {e}')
            return
    res.checks['motion'] = out
    c, r = out.get('candidate'), out.get('reference')
    if not isinstance(c, dict):
        res.skip('motion', c)
        return
    metric = 'trail_band' if want_band else 'lag_mean_abs'
    if isinstance(r, dict) and c.get(metric) is not None and r.get(metric) is not None:
        limit = r[metric] * m.get('max_ratio', 1.25) + m.get('floor', 0.1)
        out['limit'] = round(limit, 4)
        out['metric'] = metric
        if c[metric] > limit:
            res.fail('motion', f'{metric} {c[metric]} against the reference\'s {r[metric]} (limit {limit:.4f})')
    if 'max' in m and c.get(metric) is not None and c[metric] > m['max']:
        res.fail('motion', f'{metric} {c[metric]} above {m["max"]}')
    res.sheet_rows.append((f'motion ({kind})', tiles))


# Settings that hold the clouds still, so an accumulation averages noise and not motion.
FREEZE_CLOUDS = ['--set', 'rtx.atmosphere.cloudWindSpeed=0', '--set', 'rtx.atmosphere.cloudEvolutionSpeed=0',
                 '--set', 'rtx.atmosphere.cloudBoilSpeed=0']


def check_reference(res, case, ref, cand, get):
    """The normal cloud march against NUMOS's reference path tracer (cloudProfilingMode 9), on each
    build: both accumulated over the same frames with the clouds frozen, compared in HDR luminance on
    sky pixels away from the sun.

    The path tracer covers cloud layer 1 only: layer 2, the height fog, the near-field haze and the
    air in front of a cloud stay real time in both renders (a layer-2 case compares against a frame
    that has no layer 2). Each build is compared with its own reference, so a change that moves the
    march away from the path tracer shows as a larger error than the reference build's."""
    r = case['reference']
    n = int(r.get('frames', 256))
    sub = dict(case, frames=n)
    acc = ['--accumulate', str(n), *FREEZE_CLOUDS]
    out = {'frames': n, 'status': 'pass', 'covers': 'cloud layer 1 only'}
    tiles = []
    for side, key in ((cand, 'candidate'), (ref, 'reference')):
        try:
            normal = get(side, 'normal', acc, runner_case=sub)
            traced = get(side, 'traced', acc + ['--set', 'rtx.atmosphere.cloudProfilingMode=9'], runner_case=sub)
        except Skip as e:
            out[key] = f'skipped: {e}'
            continue
        except RuntimeError as e:
            res.fail('reference', f'{key}: {e}')
            return
        if normal.sun_direction is None:
            res.skip('reference', 'the viewer does not print the sun direction')
            return
        rays = camera_rays(case, case['args'])
        angle = np.degrees(np.arccos(np.clip(rays @ -np.array(normal.sun_direction), -1, 1)))
        mask = (rays[..., 1] > 0.02) & (angle > r.get('sun_exclude_deg', 2.0))
        la, lb = luminance(traced.hdr)[mask], luminance(normal.hdr)[mask]
        rel = np.abs(lb - la) / np.maximum(la, 1e-6)
        out[key] = {'rel_mean': round(float(rel.mean()), 4), 'rel_p95': round(float(np.percentile(rel, 95)), 4),
                    'mean_ratio': round(float(lb.mean() / max(float(la.mean()), 1e-30)), 4)}
        if key == 'candidate':
            per_pixel = np.zeros(mask.shape, np.float32)
            per_pixel[mask] = rel
            tiles = [(traced.png, 'candidate path traced'), (normal.png, 'candidate march'),
                     (heat(per_pixel, 0.25), '|march - traced| / traced (white = 25 %)')]
    res.checks['reference'] = out
    c, b = out.get('candidate'), out.get('reference')
    if not isinstance(c, dict):
        res.skip('reference', c)
        return
    if 'max_rel_mean' in r and c['rel_mean'] > r['max_rel_mean']:
        res.fail('reference', f'mean relative error {c["rel_mean"]} above {r["max_rel_mean"]}')
    if isinstance(b, dict):
        limit = b['rel_mean'] * r.get('max_ratio', 1.5) + r.get('floor', 0.01)
        out['limit'] = round(limit, 4)
        if c['rel_mean'] > limit:
            res.fail('reference', f'mean relative error {c["rel_mean"]} against the reference build\'s '
                                  f'{b["rel_mean"]} (limit {limit:.4f})')
    res.sheet_rows.append(('path-traced reference (cloud layer 1)', tiles))


def check_toggle(res, case, ref, cand, get, cfg, ra):
    """The candidate with the setting on against off; also off against the reference, which is
    where a fix behind a setting usually has to land."""
    t = case['toggle']
    key = t['key']
    out = {'key': key, 'status': 'pass'}
    if not cand.knows_setting(key):
        res.skip('toggle', f'the candidate has no {key}')
        return
    try:
        on = get(cand, 'on', ['--set', f'{key}={t.get("on", "True")}'], hdr=False)
        off = get(cand, 'off', ['--set', f'{key}={t.get("off", "False")}'], hdr=False)
    except RuntimeError as e:
        res.fail('toggle', e)
        return
    s, per_pixel = diff_stats(off.image, on.image, case['pixel_tolerance'])
    out.update(s)
    res.checks['toggle'] = out
    differs = s['changed_share'] > case['changed_share_limit']
    want = t.get('expect')
    if want == 'differs' and not differs:
        res.fail('toggle', f'{key} on and off render the same')
    elif want == 'same' and differs:
        res.fail('toggle', f'{key} on and off differ ({s["changed_share"] * 100:.3f} % of pixels)')
    if ra is not None:
        o, _ = diff_stats(ra.image, off.image, case['pixel_tolerance'])
        out['off_vs_reference'] = {k: o[k] for k in ('changed_share', 'max_abs', 'mean_abs')}
        if t.get('off_matches_reference') and o['changed_share'] > case['changed_share_limit']:
            res.fail('toggle', f'{key} off differs from the reference ({o["changed_share"] * 100:.3f} % of pixels, '
                               f'max {o["max_abs"]})')
    res.sheet_rows.append((f'toggle {key}', [(off.png, 'off'), (on.png, 'on'),
                                             (heat(per_pixel, cfg['heat_scale']), f'|on - off| (white = {cfg["heat_scale"]})')]))


# ---------------------------------------------------------------------------------------------
# Report

def tile(src, label, width):
    img = Image.open(src).convert('RGB') if isinstance(src, (str, pathlib.Path)) else Image.fromarray(src)
    if img.width != width:
        img = img.resize((width, round(img.height * width / img.width)), Image.NEAREST)
    out = Image.new('RGB', (img.width, img.height + 16), (24, 24, 24))
    out.paste(img, (0, 16))
    ImageDraw.Draw(out).text((4, 2), label, fill=(235, 235, 235))
    return out


def contact_sheet(res, path, width):
    rows = []
    for title, tiles in res.sheet_rows:
        if not tiles:
            continue
        ims = [tile(src, label, width) for src, label in tiles]
        row = Image.new('RGB', (sum(i.width for i in ims) + 4 * (len(ims) - 1), max(i.height for i in ims) + 16),
                        (12, 12, 12))
        ImageDraw.Draw(row).text((4, 2), title, fill=(255, 210, 120))
        x = 0
        for i in ims:
            row.paste(i, (x, 16))
            x += i.width + 4
        rows.append(row)
    if not rows:
        return None
    sheet = Image.new('RGB', (max(r.width for r in rows), sum(r.height for r in rows)), (12, 12, 12))
    y = 0
    for r in rows:
        sheet.paste(r, (0, y))
        y += r.height
    sheet.save(path)
    return path


def fmt_check(res, name):
    c = res.checks.get(name)
    if c is None:
        return ''
    if c.get('status') == 'skip':
        return 'skip'
    flag = 'FAIL ' if c.get('status') == 'fail' else ''
    if name == 'ab':
        h = c.get('hdr', {})
        extra = f', HDR mean x{h["mean_ratio"]}' if h.get('mean_ratio') is not None else ''
        return f'{flag}{c["changed_share"] * 100:.2f} % px, max {c["max_abs"]}, mean {c["mean_abs"]}{extra}'
    if name == 'determinism':
        return f'{flag}max {c["max_abs"]}' + (' (HDR identical)' if c.get('hdr', {}).get('identical') else '')
    if name == 'finite':
        return f'{flag}{c["nan"]}/{c["inf"]}/{c["negative"]}'
    if name == 'validate':
        return f'{flag}{c["messages"]}'
    if name == 'temporal':
        def v(k):
            x = c.get(k)
            return f'{x["flicker"]}' if isinstance(x, dict) else '-'
        return f'{flag}{v("reference")} -> {v("candidate")}'
    if name == 'motion':
        def v(k):
            x = c.get(k)
            if not isinstance(x, dict):
                return '-'
            return f'{x["trail_band"]}' if x.get('trail_band') is not None else f'{x["lag_mean_abs"]}'
        return f'{flag}{v("reference")} -> {v("candidate")}'
    if name == 'toggle':
        o = c.get('off_vs_reference')
        extra = f'; off vs ref {o["changed_share"] * 100:.2f} % px, max {o["max_abs"]}' if o else ''
        return f'{flag}{c["changed_share"] * 100:.2f} % px, max {c["max_abs"]}{extra}'
    if name == 'reference':
        def v(k):
            x = c.get(k)
            return f'{x["rel_mean"]} (x{x["mean_ratio"]})' if isinstance(x, dict) else '-'
        return f'{flag}{v("reference")} -> {v("candidate")}'
    if name == 'metric':
        def v(k):
            x = c.get(k)
            return '-' if not isinstance(x, dict) else str(next(iter(x.values())))
        return f'{flag}{c["type"]} {v("reference")} -> {v("candidate")}'
    return flag.strip()


def write_report(outdir, meta, results, cfg):
    sheets = outdir / 'sheets'
    sheets.mkdir(exist_ok=True)
    for res in results:
        p = contact_sheet(res, sheets / f'{res.case["name"]}.png', cfg['tile_width'])
        res.sheet = str(p.relative_to(outdir)).replace('\\', '/') if p else None
    summary = {
        'meta': meta,
        'cases': [{'name': r.case['name'], 'status': r.status, 'expect': r.case['expect'],
                   'description': r.case.get('description', ''), 'args': r.case['args'],
                   'checks': r.checks, 'notes': r.notes, 'sheet': r.sheet,
                   'timings_unreliable': getattr(r, 'timings', {})} for r in results],
    }
    counts = {s: sum(r.status == s for r in results) for s in ('pass', 'fail', 'known', 'skip')}
    summary['counts'] = counts
    (outdir / 'summary.json').write_text(json.dumps(summary, indent=2, default=str))

    L = [f'# NUMOS render tests, {meta["started"]}', '']
    L.append(f'**{counts["fail"]} failed, {counts["pass"]} passed, {counts["known"]} known issues, {counts["skip"]} skipped** '
             f'of {len(results)} cases; {meta["runs"]} viewer runs in {meta["seconds"]:.0f} s.')
    L.append('')
    for side in ('reference', 'candidate'):
        i = meta[side]
        desc = i.get('rev') or i.get('path')
        L.append(f'- {side}: `{desc}` at `{i.get("commit", "?")[:12]}`'
                 + (f', test viewer patch `{i["viewer_patch"]}`' if i.get('viewer_patch') else '')
                 + (' (uncommitted changes)' if i.get('dirty') else '') + f', root `{i["root"]}`')
    L.append(f'- GPU: {meta["gpu"]["discrete"]}; slangc: {meta.get("slangc_version", "?")}')
    L.append(f'- suite: {meta["suite"]}; pixel values are 8-bit display steps after the viewer\'s tone map.')
    L.append('')
    L.append('| case | expect | status | A/B (changed px, max, mean) | determinism | NaN/Inf/neg | validation | '
             'flicker ref -> cand | motion ref -> cand | toggle | metric | path tracer error ref -> cand |')
    L.append('|' + '---|' * 12)
    for r in results:
        name = f'[{r.case["name"]}]({r.sheet})' if r.sheet else r.case['name']
        L.append(f'| {name} | {r.case["expect"]} | **{r.status}** | ' + ' | '.join(
            fmt_check(r, c) for c in ('ab', 'determinism', 'finite', 'validate', 'temporal', 'motion', 'toggle', 'metric',
                                      'reference'))
            + ' |')
    L.append('')
    fails = [r for r in results if r.status in ('fail', 'known') or r.notes]
    if fails:
        L.append('## Notes and failures')
        L.append('')
        for r in fails:
            for n in r.notes:
                L.append(f'- **{r.case["name"]}** ({r.status}): {n}')
        L.append('')
    L.append('## Cases')
    L.append('')
    for r in results:
        L.append(f'### {r.case["name"]}: {r.status}')
        L.append('')
        if r.case.get('description'):
            L.append(r.case['description'])
            L.append('')
        L.append(f'Viewer arguments: `{" ".join(r.case["args"])}`')
        L.append('')
        ab = r.checks.get('ab')
        if ab and ab.get('changed_bbox'):
            grid = ' / '.join(' '.join(f'{v * 100:.0f}' for v in row) for row in ab['changed_grid'])
            L.append(f'Changed region: x {ab["changed_bbox"][0]}..{ab["changed_bbox"][2]}, '
                     f'y {ab["changed_bbox"][1]}..{ab["changed_bbox"][3]}; changed % by thirds (rows top to bottom): {grid}; '
                     f'mean luminance change {ab["mean_signed_luma"]:+}; PSNR {ab["psnr_db"]} dB.')
            L.append('')
        if r.sheet:
            L.append(f'![{r.case["name"]}]({r.sheet})')
            L.append('')
        tm = getattr(r, 'timings', {})
        if tm.get('candidate'):
            top = ', '.join(f'{k} {v:.2f}' for k, v in list(tm['candidate'].items())[:4])
            L.append(f'GPU ms of the last frame, candidate (unreliable, never checked): {top}')
            L.append('')
    (outdir / 'report.md').write_text('\n'.join(L) + '\n', encoding='utf-8')
    return counts


# ---------------------------------------------------------------------------------------------
# Catalog

def load_catalog(path, full):
    data = tomllib.loads(pathlib.Path(path).read_text(encoding='utf-8'))
    defaults = data.get('defaults', {})
    cases = []
    for c in data.get('case', []):
        if c.get('suite', 'default') == 'full' and not full:
            continue
        case = dict(defaults)
        case.pop('full_width', None)
        case.pop('full_height', None)
        case.update(c)
        if full:
            case['width'] = c.get('width', defaults.get('full_width', case['width']))
            case['height'] = c.get('height', defaults.get('full_height', case['height']))
        case.setdefault('checks', [])
        case['checks'] = list(dict.fromkeys(defaults.get('checks', []) + c.get('checks', [])))
        case['args'] = [str(a) for a in case.get('args', [])]
        if case.get('expect') not in ('unchanged', 'changed'):
            raise HarnessError(f'{case.get("name")}: expect must be "unchanged" or "changed"')
        cases.append(case)
    return cases


def apply_expectations(cases, path, patterns):
    """Overrides `expect` from a file ([changed] / [unchanged] name patterns) and --expect-changed.
    The last matching rule wins: [changed], then [unchanged], then --expect-changed."""
    rules = []
    if path:
        data = tomllib.loads(pathlib.Path(path).read_text(encoding='utf-8'))
        for state in ('changed', 'unchanged'):
            rules += [(p, state) for p in data.get(state, {}).get('cases', [])]
    rules += [(p, 'changed') for p in patterns]
    for case in cases:
        for pattern, state in rules:
            if fnmatch.fnmatch(case['name'], pattern):
                case['expect'] = state


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--ref', help='reference commit-ish, built under build/render_tests/trees (default origin/main, else main)')
    ap.add_argument('--ref-path', help='reference worktree used as it is, instead of --ref')
    ap.add_argument('--cand', help='candidate commit-ish, built like the reference')
    ap.add_argument('--cand-path', help='candidate worktree used as it is (default: this worktree)')
    ap.add_argument('--catalog', default=str(CATALOG))
    ap.add_argument('--cases', nargs='*', default=[], help='case name patterns (fnmatch)')
    ap.add_argument('--full', action='store_true', help='also the full-suite cases, at the full resolution')
    ap.add_argument('--expect', help='TOML of expectations: [changed] cases = [patterns], [unchanged] ...')
    ap.add_argument('--expect-changed', nargs='*', default=[], help='case name patterns expected to change')
    ap.add_argument('--out', help='report folder (default build/render_tests/<timestamp>)')
    ap.add_argument('--slangc', help='slangc for commit builds (else NUMOS_SLANGC or git config numos.slangc)')
    ap.add_argument('--build', action='store_true', help='also rebuild path sides (regen.py and tools/build.cmd)')
    ap.add_argument('--rebuild', action='store_true', help='rebuild cached commit trees')
    ap.add_argument('--no-viewer-patch', action='store_true', help='build commits with their own viewer, unpatched')
    ap.add_argument('--allow-busy', action='store_true', help='run even if the GPU looks busy')
    ap.add_argument('--list', action='store_true', help='list the selected cases and exit')
    args = ap.parse_args()

    cases = load_catalog(args.catalog, args.full)
    if args.cases:
        cases = [c for c in cases if any(fnmatch.fnmatch(c['name'], p) for p in args.cases)]
    apply_expectations(cases, args.expect, args.expect_changed)
    if args.list:
        for c in cases:
            log(f'{c["name"]:32} {c["expect"]:10} {c.get("suite", "default"):8} {" ".join(c["args"])}')
        return 0
    if not cases:
        raise HarnessError('no cases selected')
    cfg = tomllib.loads(pathlib.Path(args.catalog).read_text(encoding='utf-8')).get('report', {})
    cfg.setdefault('heat_scale', 16)
    cfg.setdefault('tile_width', 384)

    if not args.ref and not args.ref_path:
        args.ref = 'origin/main' if git('rev-parse', '--verify', '--quiet', 'origin/main', check=False) else 'main'
    gpu = gpu_preflight(args.allow_busy)
    slangc = find_slangc(args.slangc)
    ref = prepare_side('reference', args.ref, args.ref_path, args, slangc)
    cand = prepare_side('candidate', args.cand, args.cand_path or (None if args.cand else ROOT), args, slangc)
    stamp = datetime.datetime.now().strftime('%Y%m%d-%H%M%S')
    outdir = pathlib.Path(args.out) if args.out else ROOT / 'build' / 'render_tests' / stamp
    outdir.mkdir(parents=True, exist_ok=True)
    runner = Runner(outdir, {}, gpu['discrete'])
    t0 = time.perf_counter()
    results = []
    for i, case in enumerate(cases, 1):
        log(f'[{i}/{len(cases)}] {case["name"]}')
        try:
            res = run_case(case, ref, cand, runner, cfg)
        except Skip as e:
            res = CaseResult(case)
            res.status = 'skip'
            res.notes.append(str(e))
        failing = {k for k, v in res.checks.items() if v.get('status') == 'fail'}
        if res.status == 'fail' and case.get('known_issue') and failing <= set(case.get('known_checks', ['metric'])):
            # A failure the catalog already explains: reported, but not counted against the exit code.
            res.status = 'known'
            res.notes.append(f'known issue: {case["known_issue"]}')
        log(f'    {res.status}' + ''.join(f'\n    {n}' for n in res.notes))
        results.append(res)
    meta = {
        'started': stamp, 'suite': 'full' if args.full else 'default', 'gpu': gpu,
        'reference': ref.info, 'candidate': cand.info, 'runs': runner.count,
        'seconds': time.perf_counter() - t0, 'slangc_version': slangc_version(slangc) if slangc else None,
        'harness_commit': git('rev-parse', 'HEAD', check=False),
    }
    counts = write_report(outdir, meta, results, cfg)
    log(f'\n{counts["fail"]} failed, {counts["pass"]} passed, {counts["known"]} known issues, {counts["skip"]} skipped; '
        f'report: {outdir / "report.md"}')
    return 1 if counts['fail'] else 0


if __name__ == '__main__':
    try:
        sys.exit(main())
    except HarnessError as e:
        print(f'render_tests: {e}', file=sys.stderr)
        sys.exit(2)
