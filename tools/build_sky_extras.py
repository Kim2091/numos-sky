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
Rec.709) are clipped. Table: 0 to 64 degrees from the antisolar point in 0.25 degree steps.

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
    lines.append('// Light scattered by rain drops toward an angle from the antisolar point, 0 to 64 degrees in')
    lines.append('// 0.25 degree steps: per steradian, per unit of the rain\'s extinction, relative to the colour of')
    lines.append('// the light that falls on it. Primary bow near 42, secondary near 51, Alexander\'s band between.')
    lines.append('static const uint kRainbowTableSize = %du;' % len(table))
    lines.append('static const float kRainbowTableStepDeg = 0.25f;')
    lines.append('static const vec3 kRainbowTable[%d] = {' % len(table))
    for i, v in enumerate(table):
        sep = ',' if i + 1 < len(table) else ''
        lines.append('  vec3(%sf, %sf, %sf)%s  // %.2f' % (fmt(v[0]), fmt(v[1]), fmt(v[2]), sep, i * 0.25))
    lines.append('};')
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
