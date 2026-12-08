# Copyright 2026 Kim2091 (Sparkles)
# SPDX-License-Identifier: Apache-2.0
"""Writes shaders/numos/lib/sky_extras_table.slangh: the rainbow's dispersion table and the aurora's
line colours (lib/sky_extras.slangh, docs/night-sky.md "Aurora" and "Rainbow").

Usage: python tools/build_sky_extras.py [--check]

Rainbow: geometric optics of a water sphere (Descartes; the intensity and Fresnel factors as in
Nussenzveig, "The Theory of the Rainbow", Sci. Am. 1977, and Lee, "Rainbow Bridge" (Lee and Fraser
2001), ch. 4). For each wavelength from 380 to 780 nm (5 nm) the refractive index of water at
20 C (Daimon and Masumura 2007, Appl. Opt. 46, 3811, the four-term Sellmeier fit), and for one
(primary) and two (secondary) internal reflections the light leaving at each angle from the
antisolar point, binned at 0.05 degrees over 400 000 impact parameters, unpolarised (the s and p
Fresnel factors apart). The result is per steradian, normalised to the drop's extinction cross
section (twice its geometric one), then blurred by the sun's disc (0.266 degree radius) and a
0.3 degree Gaussian for the spread of drop sizes, which the geometric bow leaves out (no
supernumerary bows). It is weighted by a 5778 K black body, turned to CIE XYZ with the
multi-lobe fit to the 1931 colour matching functions (Wyman, Sloan and Shirley 2013, JCGT 2(2))
and to linear Rec.709, and divided by the black body's own colour, so the shader multiplies it by
the sun's light as it reaches the camera. Negative components (the violet edge is outside
Rec.709) are clipped. Table: 0 to 64 degrees from the antisolar point in 0.25 degree steps, which
the shader evaluates as a fit (rainbow_fit: nine split Gaussians per channel, in
sky_extras_table.slangh as straight-line code).

Aurora: the CIE colour of the 557.7 nm and 630.0 nm oxygen lines and of the lower border (the
N2+ 427.8 nm band and the N2 first positive bands, taken as 670 nm, in equal kilorayleighs), as
linear Rec.709 at unit luminance (brought into gamut by adding white), and the luminance of one
kilorayleigh of each in S10 (1 R = 1e6 / 4 pi photons s^-1 cm^-2 sr^-1, Hunten, Roach and
Chamberlain 1956; 1 S10 = 8.34e-7 cd m^-2, the night sky's unit, docs/night-sky.md).
Needs numpy.
"""
import os
import sys

import numpy as np

repo = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
check = '--check' in sys.argv[1:]
OUT = os.path.join(repo, 'shaders', 'numos', 'lib', 'sky_extras_table.slangh')


def lobe(x, mu, s1, s2):
    s = np.where(x < mu, s1, s2)
    return np.exp(-0.5 * ((x - mu) / s) ** 2)


def cmf(lam):
    x = 1.056 * lobe(lam, 599.8, 37.9, 31.0) + 0.362 * lobe(lam, 442.0, 16.0, 26.7) - 0.065 * lobe(lam, 501.1, 20.4, 26.2)
    y = 0.821 * lobe(lam, 568.8, 46.9, 40.5) + 0.286 * lobe(lam, 530.9, 16.3, 31.1)
    z = 1.217 * lobe(lam, 437.0, 11.8, 36.0) + 0.681 * lobe(lam, 459.0, 26.0, 13.8)
    return np.stack([x, y, z], -1)


XYZ_TO_709 = np.array([[3.2406, -1.5372, -0.4986], [-0.9689, 1.8758, 0.0415], [0.0557, -0.2040, 1.0570]])
LUM_709 = np.array([0.2126, 0.7152, 0.0722])


def n_water(lam_nm):
    l2 = (lam_nm / 1000.0) ** 2
    a = (5.684027565e-1, 1.726177391e-1, 2.086189578e-2, 1.130748688e-1)
    b = (5.101829712e-3, 1.821153936e-2, 2.620722293e-2, 1.069792721e1)
    return np.sqrt(1.0 + sum(ai * l2 / (l2 - bi) for ai, bi in zip(a, b)))


def rainbow_table():
    lam = np.arange(380.0, 781.0, 5.0)
    h, c, k = 6.626e-34, 2.998e8, 1.381e-23
    sun = 1.0 / ((lam * 1e-9) ** 5 * (np.exp(h * c / (lam * 1e-9 * k * 5778.0)) - 1.0))
    sun /= sun.max()
    fine = 0.05
    theta = np.radians(np.arange(0.0, 72.0 + 1e-9, fine))
    half = np.radians(fine / 2)
    count = 400000
    inc = (np.arange(count) + 0.5) * (np.pi / 2 / count)
    dinc = np.pi / 2 / count
    spec = np.zeros((len(lam), len(theta)))
    for li, l in enumerate(lam):
        n = n_water(l)
        r = np.arcsin(np.sin(inc) / n)
        ci, cr = np.cos(inc), np.cos(r)
        rs = ((ci - n * cr) / (ci + n * cr)) ** 2
        rp = ((n * ci - cr) / (n * ci + cr)) ** 2
        for reflections in (1, 2):
            f = 0.5 * ((1 - rs) ** 2 * rs ** reflections + (1 - rp) ** 2 * rp ** reflections)
            th = 4 * r - 2 * inc if reflections == 1 else np.pi + 2 * inc - 6 * r
            # Share of the light on the geometric cross section through this annulus of impact parameters.
            w = 2 * np.sin(inc) * np.cos(inc) * dinc * f
            hist, _ = np.histogram(th, bins=len(theta), range=(theta[0] - half, theta[-1] + half), weights=w)
            spec[li] += hist
    dth = np.radians(fine)
    solid = 2 * np.pi * np.maximum(np.sin(theta), np.sin(half)) * dth
    spec = spec / solid * 0.5
    kx = np.arange(-1.5, 1.5 + 1e-9, fine)
    kernel = np.sqrt(np.maximum(0.266 ** 2 - kx ** 2, 0.0))
    kernel = np.convolve(kernel, np.exp(-0.5 * (kx / 0.3) ** 2), 'same')
    kernel /= kernel.sum()
    pad = len(kx)
    spec = np.array([np.convolve(np.pad(s, (pad, pad), mode='reflect'), kernel, 'same')[pad:-pad] for s in spec])
    bar = cmf(lam)
    xyz = np.einsum('lt,lc,l->tc', spec, bar, sun)
    white = XYZ_TO_709 @ np.einsum('lc,l->c', bar, sun)
    rgb = np.maximum(xyz @ XYZ_TO_709.T / white, 0.0)
    step = int(round(0.25 / fine))
    count_out = int(round(64.0 / 0.25)) + 1
    return rgb[::step][:count_out]


# The shader evaluates the table as a sum of split Gaussians per channel (a different width on each
# side of the centre) rather than reading a constant array: NVIDIA's compilers put a runtime-indexed
# constant array in per-thread local memory, which made every pass that includes the rainbow pay
# for it (docs/night-sky.md "Rainbow"). Fitted to the table, linearly interpolated as the shader
# used to, by Levenberg-Marquardt from a greedy start.
LOBES = 9
FIT_STEP = 0.05


def lobes_eval(p, x):
    y = np.zeros_like(x)
    for a, mu, s1, s2 in p.reshape(-1, 4):
        s = np.where(x < mu, s1, s2)
        y += a * np.exp(-((x - mu) / s) ** 2)
    return y


def lobes_jacobian(p, x):
    p = p.reshape(-1, 4)
    jac = np.zeros((len(x), p.size))
    for k, (a, mu, s1, s2) in enumerate(p):
        left = x < mu
        s = np.where(left, s1, s2)
        d = (x - mu) / s
        e = np.exp(-d * d)
        jac[:, 4 * k] = e
        jac[:, 4 * k + 1] = a * e * 2 * d / s
        jac[:, 4 * k + 2] = np.where(left, a * e * 2 * d * d / s, 0.0)
        jac[:, 4 * k + 3] = np.where(left, 0.0, a * e * 2 * d * d / s)
    return jac


def lobes_refine(p, x, y, iterations):
    lam = 1e-3
    r = y - lobes_eval(p, x)
    cost = (r * r).sum()
    for _ in range(iterations):
        jac = lobes_jacobian(p, x)
        a, g = jac.T @ jac, jac.T @ r
        while True:
            q = p + np.linalg.solve(a + lam * np.diag(np.diag(a) + 1e-12), g)
            q.reshape(-1, 4)[:, 2:] = np.maximum(np.abs(q.reshape(-1, 4)[:, 2:]), 0.05)
            rn = y - lobes_eval(q, x)
            cn = (rn * rn).sum()
            if cn < cost:
                p, r, cost = q, rn, cn
                lam = max(lam / 3, 1e-9)
                break
            lam *= 4
            if lam > 1e9:
                return p
    return p


def rainbow_fit(table):
    x = np.arange(0.0, 64.0 + 1e-9, FIT_STEP)
    grid = np.arange(len(table)) * 0.25
    fits = []
    for c in range(3):
        y = np.interp(x, grid, table[:, c])
        p = np.zeros(0)
        for _ in range(LOBES):
            r = y - lobes_eval(p, x) if p.size else y.copy()
            i = int(np.argmax(r))
            p = lobes_refine(np.concatenate([p, [r[i], x[i], 1.0, 1.0]]), x, y, 300)
        p = lobes_refine(p, x, y, 3000).reshape(-1, 4)
        fits.append(p[np.argsort(p[:, 1])])
    fit = np.array(fits)  # channel, lobe, (amplitude, centre, inner width, outer width)
    got = np.stack([np.maximum(lobes_eval(fit[c].ravel(), x), 0.0) for c in range(3)], -1)
    want = np.stack([np.interp(x, grid, table[:, c]) for c in range(3)], -1)
    return fit, np.abs(got - want).max(0), want.max(0)


def line_colour(lams, weights):
    xyz = sum(w * cmf(np.array([l]))[0] for l, w in zip(lams, weights))
    rgb = XYZ_TO_709 @ xyz
    rgb = rgb - min(rgb.min(), 0.0)
    return rgb / (rgb @ LUM_709)


def kr_to_s10(lams, weights):
    # Luminance of 1 kR, spread over the given lines in these shares of the photons.
    photons = 1e9 / (4 * np.pi) * 1e4  # per m^2 s sr
    total = 0.0
    for l, w in zip(lams, weights):
        energy = 6.626e-34 * 2.998e8 / (l * 1e-9)
        total += w * photons * energy * 683.0 * cmf(np.array([l]))[0][1]
    return total / 8.34e-7


def fmt(v):
    return ('%.5g' % v) if '.' in ('%.5g' % v) or 'e' in ('%.5g' % v) else ('%.5g' % v) + '.0'


def render():
    table = rainbow_table()
    lines = []
    lines.append('// Copyright 2026 Kim2091 (Sparkles)')
    lines.append('// SPDX-License-Identifier: Apache-2.0')
    lines.append('// GENERATED by tools/build_sky_extras.py. Do not edit.')
    lines.append('')
    lines.append('#pragma once')
    lines.append('')
    fit, err, peak = rainbow_fit(table)
    k = np.sqrt(np.log2(np.e))
    lines.append('// Light scattered by rain drops toward an angle from the antisolar point (degrees, 0 to 64): per')
    lines.append('// steradian, per unit of the rain\'s extinction, relative to the colour of the light that falls')
    lines.append('// on it. Primary bow near 42, secondary near 51, Alexander\'s band between. A sum of %d split' % LOBES)
    lines.append('// Gaussians per channel fitted to the traced table (no constant array: a runtime-indexed one')
    lines.append('// costs per-thread local memory on NVIDIA). Largest error against the table, linearly')
    lines.append('// interpolated in 0.25 degree steps: %s.' % ', '.join(
        '%s %.2g (%.1f%% of its peak)' % (n, e, 100 * e / m) for n, e, m in zip('RGB', err, peak)))
    lines.append('static const float kRainbowMaxDeg = 64.0f;')
    lines.append('vec3 rainbowDispersion(float x) {')
    lines.append('  vec3 r = vec3(0.0f);')
    lines.append('  vec3 d;')
    for j in range(LOBES):
        a, mu, s1, s2 = (fit[:, j, i] for i in range(4))
        v = lambda w: 'vec3(%sf, %sf, %sf)' % tuple(fmt(t) for t in w)
        lines.append('  d = (x - %s) * select(vec3(x) < %s, %s, %s);' % (v(mu), v(mu), v(k / s1), v(k / s2)))
        lines.append('  r += %s * exp2(-d * d);' % v(a))
    lines.append('  return max(r, vec3(0.0f));')
    lines.append('}')
    lines.append('')
    lines.append('// The aurora\'s emissions as linear sRGB at unit luminance, and the luminance of one kR in S10.')
    green, red = line_colour([557.7], [1.0]), line_colour([630.0], [1.0])
    border = line_colour([427.8, 670.0], [1.0, 1.0])
    lines.append('static const vec3 kAuroraGreen = vec3(%sf, %sf, %sf);  // O 557.7 nm' % tuple(fmt(x) for x in green))
    lines.append('static const vec3 kAuroraRed = vec3(%sf, %sf, %sf);    // O 630.0 nm' % tuple(fmt(x) for x in red))
    lines.append('static const vec3 kAuroraBorder = vec3(%sf, %sf, %sf); // N2+ 427.8 nm and N2 1PG' % tuple(fmt(x) for x in border))
    lines.append('static const float kAuroraGreenS10PerKR = %sf;' % fmt(kr_to_s10([557.7], [1.0])))
    lines.append('static const float kAuroraRedS10PerKR = %sf;' % fmt(kr_to_s10([630.0], [1.0])))
    lines.append('static const float kAuroraBorderS10PerKR = %sf;' % fmt(kr_to_s10([427.8, 670.0], [0.5, 0.5])))
    return '\n'.join(lines) + '\n'


text = render()
if check:
    old = open(OUT, encoding='utf-8').read() if os.path.exists(OUT) else ''
    if old != text:
        print('build_sky_extras: %s is out of date' % OUT)
        sys.exit(1)
    print('build_sky_extras: up to date')
else:
    with open(OUT, 'w', encoding='utf-8', newline='\n') as f:
        f.write(text)
    print('wrote', OUT)
    print('rainbow fit, largest error against the table:', ', '.join('%.3g (%.2f%% of peak)' % (e, 100 * e / m) for e, m in zip(*rainbow_fit(rainbow_table())[1:])))
