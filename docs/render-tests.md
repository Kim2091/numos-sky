# Render tests

`tools/render_tests.py` checks rendering changes with a script instead of by eye in a game. It renders
every case of `tests/render/cases.toml` in the headless viewer with a reference build and a candidate
build, compares the two, and writes a report. There are no stored golden images: the reference is
always rendered from a commit (or a worktree) on the same machine, with the same compiler and slangc.

## Running

Requirements: Windows with Visual Studio's C++ tools and the Vulkan SDK (as for `tools/build.cmd`), a
discrete GPU, Python 3.11 or newer with Pillow and NumPy, and slangc for commit builds. The harness
finds slangc from `--slangc`, then `NUMOS_SLANGC`, then `git config numos.slangc`; use the slangc
the pass tables were generated with, or the reference and candidate differ by compiler.

Pillow and NumPy may live in the user site-packages, so run the harness with plain `python` (or
`python -P`), not `python -I`, which hides them.

```
python tools/render_tests.py                                   # origin/main against this worktree
python tools/render_tests.py --ref 41842c6 --cand 4e4c16e      # two commits
python tools/render_tests.py --ref-path ../numos-a --cand-path ../numos-b   # two worktrees as they are
python tools/render_tests.py --cases "fog-*" "scene-*"         # some cases
python tools/render_tests.py --full                            # the full suite at 768x432
python tools/render_tests.py --list                            # the selected cases, no rendering
```

- **Reference and candidate.** `--ref` (default `origin/main`, else `main`) and `--cand` take any commit-ish. `--ref-path`
  and `--cand-path` take a worktree that is already built (`tools/regen.py`, then `tools/build.cmd`);
  `--build` rebuilds them first. Without `--cand` or `--cand-path` the candidate is this worktree,
  built as it is: build it before running.
- **Commit builds.** A commit is checked out as a detached git worktree under
  `build/render_tests/trees/<commit>-<patch>` (gitignored), its shaders are generated with the slangc
  above and `numos_viewer` is built there with tests and the UI off. The tree is kept and reused for
  the same commit, patch and slangc version (without slangc, a tree built earlier is reused as it
  is); `--rebuild` builds it again. To remove one:
  `git worktree remove --force build/render_tests/trees/<name>`.
- **The test viewer.** The test options of the viewer (below) are newer than most commits, so a commit
  build gets the committed viewer changes of this branch since its merge base with the commit
  (`viewer/` and `CMakeLists.txt`, three-way applied). Both sides then render with the same test
  viewer. The patch does not change the image without the new options: main patched and unpatched
  render bit-identically on every case. `--no-viewer-patch` builds commits with their own viewer; a
  commit older than the host API the viewer calls (before d392bd3) needs it, or the shader build fails.
  A worktree given by path is used as it is: cases that need options its viewer lacks are skipped,
  and without `--hdr-raw` the finite check reads a one-frame accumulation, which drops NaN and Inf.
- **The GPU.** Before rendering, the harness lists the Vulkan devices and refuses to run without a
  discrete GPU, and refuses when `nvidia-smi` shows the GPU over 40 % busy (`--allow-busy` overrides;
  it never waits). Every viewer run gets `--require-discrete` and must report the same discrete GPU,
  or the whole run stops. The integrated GPU is never used.
- **Time.** The default suite (36 cases at 384x216, about 160 viewer runs) takes about 2 to 3 minutes
  once the pipeline caches are warm; the first run of a new build compiles its pipelines (about 30 s).
  Runs are sequential, one viewer at a time.

The exit code is 0 when nothing failed, 1 when a check failed and 2 when the harness could not run
(no discrete GPU, a busy GPU, a failed build).

## Reading the report

Everything goes to `build/render_tests/<timestamp>/` (or `--out`):

- `report.md`: one table row per case, then notes and failures, then each case with its viewer
  arguments, where the change is and its contact sheet. Statuses: pass, fail, known (a failure the
  catalog explains with `known_issue`, which does not fail the run) and skip.
- `summary.json`: every number in the report, per case and check, plus the builds, the GPU and the
  slangc version.
- `sheets/<case>.png`: contact sheets. The first row is reference | candidate | diff heat map (black,
  red, yellow, white; white is 16 steps of 8 bits). Further rows show the flicker per pixel of both
  sides, the moving and still candidate renders with their difference, and a toggle's off | on | diff.
- `runs/<case>/`: every image (PNG), HDR and depth file (PFM) and the viewer log with its command line.

Pixel numbers are 8-bit display values after the viewer's tone map ("steps"). HDR numbers are the
linear radiance times the exposure, from `--hdr-raw`.

## Checks

Each check runs when the case asks for it; `[defaults].checks` adds finite, determinism and validate
to every case.

| Check | What it measures | Fails when |
| --- | --- | --- |
| render | the viewer exits 0 and writes an image, on both sides | it does not |
| A/B | the candidate against the reference: changed-pixel share (a channel off by more than `pixel_tolerance`), mean and max error, p99, PSNR, mean luminance change, the changed region's bounding box and its share per third of the frame; HDR luminance ratio and relative error | `expect = "unchanged"` and any pixel changed (`changed_share_limit`, default 0) or the HDR relative error's p99 is over `hdr_rel_tolerance` (1e-4). A `changed` case never fails here; one that shows no change gets a note. |
| finite | NaN, Inf and negative pixels in the last frame's unfiltered HDR (`--hdr-raw`) | any |
| determinism | the same arguments twice (the second run with the validation layer) | any 8-bit difference (`determinism_tolerance`, default 0) |
| validate | Vulkan validation messages in that second run | any |
| temporal | a still camera over `--sequence-dir` frames after `warmup`: flicker = mean of the second difference \|L(t+1) - 2L(t) + L(t-1)\| / 2 in 8-bit luminance, which a steady drift (wind) leaves alone; also the plain frame step, the p99 per pixel and the worst frame; optionally only pixels nearer than `mask_max_z` | the candidate's flicker exceeds the reference's x `max_ratio` (1.5) + `floor` (0.05 steps), or `max_flicker` |
| motion | the last frame of a moving camera (`kind = "fly"`, `--fly-speed`) or sun (`kind = "sun"`, `--sun-speed`) against a still render that ends in the same state and has the same frame count (so the wind matches): mean error ("lag") and, with `band_px`, the error in a band of that many pixels around near objects ("trail") against the rest | the candidate's lag (or trail) exceeds the reference's x `max_ratio` (1.25) + `floor` (0.1 steps), or `max` |
| toggle | the candidate with a setting on against off, and off against the reference | `expect = "differs"` and they match, `expect = "same"` and they differ, or `off_matches_reference` and off differs from the reference. Skipped when the candidate has no such setting. |
| metric | a scene measurement on the candidate and the reference: `halo`, `sun_glow` or `dark` (below) | outside `min` / `max` (and `max_hdr` for `dark`) |
| reference | the cloud march against NUMOS's reference path tracer (`rtx.atmosphere.cloudProfilingMode = 9`) on each build: both accumulated over `frames` (256) with the wind, evolution and boil frozen, compared in HDR luminance on sky pixels more than `sun_exclude_deg` (2) from the sun: mean and p95 relative error, mean ratio | the candidate's mean relative error exceeds the reference build's x `max_ratio` (1.5) + `floor` (0.01), or `max_rel_mean` |
| timings | GPU zone times of the last frame (`--timings`), both sides, in summary.json | never: they are recorded and labeled unreliable |

Why these thresholds: two runs of the same build are bit-identical (8-bit and HDR, also with the
validation layer on), and so are two builds of the same source, so the noise floor of A/B and
determinism is exactly zero and any difference is real. Temporal and motion numbers are not zero on
a still image (the renderer's own temporal noise and the history's lag), so they are compared with
the reference's, with a ratio and a small absolute floor that keep a tiny absolute change on a near
zero value from failing.

Measured on main 41842c6 at 384x216 (RTX 5080 Laptop): flicker 0.029 steps in fog by day, 0.41 in haze
at sunset, 0.24 after a weather jump, 0.007 in the doorway room; motion lag 0.08 flying through the
fog bank, 0.20 through the deck, 0.018 over haze, 2.6 with the sun sinking at 3 degrees per second;
pillar trail 0.68.

### The path-tracer reference

The path tracer replaces the march of cloud layer 1 only. Layer 2 (the Fog preset's ground bank and
the grey sheets of Overcast, Storm, Drizzle and Altostratus), the height fog, the near-field haze, the
air in front of a cloud and the composite stay real time in both renders. So a reference case must
not have layer 2: a weather preset that turns it on cannot be switched off with `--set`, so such a
case spells the preset out as settings (`reference-fog-deck` does this for Fog). At 256 frames the
traced image still has firefly noise near the horizon, which the relative error includes; compare the
two builds' numbers rather than reading either as an absolute error.

### Scene metrics

- `halo`: background pixels (linear view Z over `background_min_z`, default 300) at 1..`rim_px` pixels
  from a near object (under `object_max_z`, default 100), against those 2..4 x `rim_px` away: the
  ratio of the median HDR luminances. Below 1 is a dark halo, above 1 a bright one. Pixels within
  `sun_exclude_deg` (8) of the sun are left out.
- `sun_glow`: surface pixels (nearer than `surface_max_z`, above the horizon) within `near_deg` (6) of
  the sun, against those 15..30 degrees away: the ratio of mean HDR luminances. A sun hidden behind a
  surface should leave it near 1.
- `dark`: the brightest 8-bit value (and the brightest HDR luminance) of pixels nearer than `max_z`.

## The test viewer

The options the harness relies on, all in `viewer/main.cpp`'s header:

- `--scene NAME`: boxes on the ground plane (`viewer/viewer_scene.cpp`): `room` (closed, 6 x 3 m around
  the camera), `doorway` (the same with a door in its +Z wall), `pillars` (a row across +Z at 25 m),
  `window` (a wall at 15 m with a window), `farwall` (a wall at 300 m) and `branches` (thin bars at
  12 m). The depth pass and the composite intersect them analytically, the composite shades them with
  flat albedo, box shadows for the sun and moon and a 16-ray sky visibility, and the same boxes and
  the ground go into a BLAS and TLAS passed as `FrameInputs::opaqueTlas`, so the haze's depth clamp,
  surface limit and shadow rays act on them. It needs ray queries; without them the viewer exits
  with code 3 and the case is skipped.
- `--hdr-raw FILE`, `--depth-out FILE`: the last frame's unfiltered radiance and linear view Z as PFM.
- `--fly-offset M`: start M metres ahead, so a still render ends where a `--fly-speed` run ends.
- `--weather-switch-frame N`: start the `--weather-to` blend at frame N, with a history in place.
- `--require-discrete`: fail instead of using another GPU.

## Adding a case

Add a `[[case]]` to `tests/render/cases.toml`:

```toml
[[case]]
name = "fog-lamp-dusk"                 # file names and --cases patterns use it
description = "What it guards and why."
args = ["--weather", "Fog", "--sun-elevation", "-4", "--exposure", "500",
        "--light", "0,4,25,2000,1500,900,0.3"]
expect = "unchanged"                   # against the reference; the default
needs = ["scene"]                      # viewer options it needs: scene, hdr-raw, depth-out, fly-offset, weather-switch-frame
frames = 48                            # also width, height, pixel_tolerance, ... override [defaults]
temporal = { frames = 64, warmup = 24 }
motion = { kind = "fly", speed = 20.0 }
toggle = { key = "rtx.atmosphere.aerialPerspectiveLocalLights", expect = "differs" }
metric = { type = "halo", rim_px = 2, min = 0.9, max = 1.1 }
reference = { frames = 256 }          # the march against the path tracer (cloud layer 1 only)
known_issue = "Why it fails today."   # its metric failures are reported as known, not failed
suite = "full"                         # only with --full
```

Pick an exposure that shows the effect in 8 bits (night cases need 1e4 to 1e6); the HDR comparison
catches what the 8-bit image hides. Run the case against itself first
(`--ref-path . --cand-path . --cases <name>`): every check should pass with zero differences.

A branch that changes the image on purpose says which cases it changes in an expectations file and
passes it with `--expect`, as `tests/render/expect/haze-review-fixes.toml` does: `[changed]` and then
`[unchanged]` name patterns, the last match winning. `--expect-changed PATTERN...` does the same from
the command line.

## Blind spots

- The viewer is not a game: a flat ground, boxes, one sun, no materials, no host volumetrics, no
  reflections and no denoiser of the host's. The haze and clouds are tested as the viewer composites
  them (`numos_host.slangh`), not through any game integration.
- Exposure and tone mapping hide changes in very dark or very bright areas from the 8-bit checks; the
  HDR comparison covers A/B, but flicker, motion and the scene metrics other than `dark` use 8 bits
  or HDR as listed above.
- Motion is only the camera flying straight along its view and the sun moving in elevation: no
  rotation, no camera cuts, no objects moving.
- A sun hidden behind a surface: neither the flat-ground `fog-sun-glow` case nor `scene-sun-glow-wall`
  reproduces the open-sky sun glow that d374896 fixed (the toggle of that fix changes under 3 % of
  pixels by 1 step).
- Timings are never checked.
