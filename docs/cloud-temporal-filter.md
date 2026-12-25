# Screen clouds: temporal filter and sparse-march reconstruction

`shaders/numos/passes/cloud_render.comp.slang`, 2026-10-11. Replaces the 2026-10-05 filter (a fixed
exponential history clipped to the fresh neighbourhood every frame) and the 2026-10-05 / 10-10 cell-march
fill.

## What was wrong

In-game evidence (sunset, fine bright cloud rims, written without a GPU run):

- With the clouds completely still the image still shimmered. `cloudTemporalHistoryWeight` 0 gave much
  more, finer shimmer; 0.98 helped but did not cure it. The prev-projection jitter fix in the host changed
  nothing.
- At DLSS Ultra Performance the clouds showed hard staircase edges a couple of render pixels wide. Turning
  the quarter march off fixed it; the sixteenth march was worse.

Causes, from the code:

1. **A fixed exponential history never converges.** With weight w the history keeps a residual of the
   input noise of sqrt((1 - w) / (1 + w)) (0.16 sigma at 0.95, 0.10 at 0.98), and every frame moves a pixel
   by (1 - w) of its fresh sample's deviation. Under a grazing sun the light lottery is strongly
   right-skewed (rare bright samples carry much of the mean), so that per-frame move is large exactly on
   rims.
2. **Per-frame clipping to raw samples re-injects noise.** The history was clipped every frame to
   mean +- 1.25 sigma (transmittance) / 4 sigma (radiance) of the fresh 3x3 neighbourhood of raw jittered
   samples, and since the rim fix also to the range of their radiance per opacity. The box moves with the
   samples' noise, so at high-contrast detail the clip moved the history every frame.
3. **The cell march aliased with the host's camera jitter.** Cloud rays used the jittered camera. A pixel
   of a 2x2 (4x4) cell is marched every 4th (16th) frame, and the host's base-2 Halton jitter read at
   stride 4 (16) stays inside one quarter (sixteenth) of the pixel, a different one for each position in
   the cell. Each pixel's history converged to the value at a fixed sub-pixel spot, with a 2-pixel
   (4-pixel) periodic pattern of spots: stairs along every edge, which an upscaler at 3x per axis turns
   into blocks.
4. **The cell fill was not a reconstruction.** Non-marched pixels took a Gaussian of the cells' samples
   and leaned on the history with phase-dependent weights (1.5 / 0.83, 2.5 / 0.9), and the clip box was
   shared by a whole cell: whenever history was rejected or clipped (wind, edges, the rim clamp) the cell
   structure showed, every frame, and the host's upscaler is told to trust the current frame on cloud
   pixels (its bias mask), so nothing hid it.

The march's own jitter (`fastJitter`: blue-noise slice `frameIdx & 63`) was also read at the frame index,
so a quarter-march pixel saw only 16 of the 64 slices; it now walks them by its own sample count.

## Design

Per pixel the pass keeps three things (state texture, bindings 28 / 29, RGBA16F, ping-ponged like the
colour and depth histories):

- **History** (premultiplied radiance, transmittance): the running mean of the values the pixel was given.
  A new value with weight c enters as `(H * N + F * c) / (N + c)`.
- **N**, the history's length in samples. A pixel's own march counts 1. A value interpolated from
  neighbouring marches counts `kCloudInterpolatedMovingWeight` (0.25) while the history is being
  resampled, 0 in a still view, and fully while N < 1 (a reset history fills from it at once).
  N is capped by how the history was reprojected:
  - texel-exact (camera and clouds still: `stillness` 1) at `cloudTemporalStillSamples` (default 64), so a
    still view converges to the mean of each pixel's own marches; the per-frame change falls as 1 / N;
  - resampled (camera or wind moving: the reprojection lands off texel centres, every bilinear resample
    blurs) at about `1 / (1 - cloudTemporalHistoryWeight)` frames, converted to samples by the
    effective samples a frame (`(1 + (A - 1) * 0.25) / A` for cell area A), the old filter's time constant;
  - inside the deck also by the motion-ambiguity lag cap, a length in frames `1 + lag / ambiguity`
    with `lag = 0.02 / gradient` pixels from the history's local gradient. Inside the deck the history
    is itself short, so a raw gradient's noise would shorten it further and the cap collapsed to one or
    two samples at speed (blotchy noise while moving through cloud or ground fog). With
    `cloudTemporalSmoothLagGradient` (default on, screen pass bit 26) each gradient tap averages three
    texels across its axis and the lag may reach 64 pixels instead of 16; `cloudTemporalInCloudMinFrames`
    (default 6, 0 = off) floors the cap in frames.
- **Reprojection depth.** The history is reprojected through the fresh transmittance-weighted mean
  depth. Inside the deck that is the mean of a few jittered marches and wobbles by tens of percent
  from frame to frame, so the reprojection point wobbled with it. With `cloudTemporalStableDepth`
  (default on, screen pass bit 27) a volumetric pixel reprojects at the history's own mean depth
  (read where the fresh depth reprojects, blended with it in log depth by how volumetric the ray is),
  and the resolve writes the mean depth filtered with the history (log depth, weight
  `volumetric * N / (N + c)`), so the history's depth is itself smooth. Cloud depth.y is that filtered
  depth on volumetric pixels; seen from outside (volumetric 0) it is unchanged.
- **A fast history** (`kCloudTemporalFastSamples` = 4) of luminance and transmittance, fed the same values
  with the same weights.

**Change test instead of a per-frame clip.** The long and the fast history average the same inputs, so
they differ only by noise unless the content changed (a lighting change, cloud evolving, history from
another surface the depth tests let through). The expected noise of their difference is the fresh
neighbourhood's spread times `sqrt(1 / N_fast + 1 / N)`; with a tolerance of 4 of those plus 2 %
luminance / 0.01 transmittance, an excess e > 1 shrinks N by e^2 and clips the history toward the fresh
neighbourhood in proportion (`saturate(e - 1)`). The clip (`cloudTemporalClip`) is the rim-fix clip
unchanged: transmittance to the box, radiance rescaled by the opacity ratio, then kept inside the fresh
samples' radiance-per-opacity range, so it never extrapolates a brightness. It just no longer runs on an
unchanged view. This is the ReLAX-style anti-lag (slow vs fast history) rather than SVGF moments: it needs
no per-pixel variance history, and the neighbourhood spread is a conservative noise estimate (it includes
signal at edges, which only makes the test less eager there).

**Fill for a short history.** The new value is `lerp(wide, best, saturate(N / 4))`: a Gaussian of the
fresh samples (sigma one lattice spacing) while the history is short, the pixel's own march (or the
lattice interpolation, below) once it has a few samples. The spatial denoise pass still works where N is
below 8 (the fraction of `depth.w`, as before).

**Reconstruction of the sparse lattice.** The quarter / sixteenth march samples form a lattice of spacing
2 / 4 shifted by the frame's phase. Each pixel gathers the samples of the 3x3 cells around its own that
see its surface (`cloudSameSurface`, unchanged) into a `CloudNeighbourhood`: its own march if it is the
cell's pixel this frame, the bilinear interpolation of the lattice at the pixel (tent weights over the
samples' actual offsets, radius one spacing: the four lattice points around the pixel, never the nearest
copied), the wide Gaussian, and the moments for the change test. The full-rate path is the same with
spacing 1. No weights depend on the phase, and no box is shared by a cell.

**Rays.** Every march of a pixel goes through it at its own sub-pixel offset, R2 over the pixel's own
sample count, rotated per pixel by blue noise (Cranley-Patterson), along the **unjittered** camera, and the
history is reprojected with the unjittered matrices (`prevWorldToProjection`). The offsets cover the pixel
evenly whatever the host's jitter does, so each pixel converges to its box-filtered value and the layer
carries no per-frame jitter. A still camera reprojects texel-exactly, which is what `stillness` measures.
The march's view and light jitter (`fastJitter`) take the same own sample count.

## Choosing the march rate (2026-10-11)

`rtx.atmosphere.cloudMarchRate`: 0 Auto (default), 1 Full, 2 Quarter, 3 Sixteenth, 4 Half (below). It replaces the
`cloudQuarterMarch` / `cloudSixteenthMarch` switches. An explicit old switch migrates once to the fixed rate it
asked for (`cloudSixteenthMarch = True` -> 3, `cloudQuarterMarch = True / False` -> 2 / 1; a lone
`cloudSixteenthMarch = False` asked for nothing and leaves Auto). The performance preset no longer forces the
sixteenth march. `FrameOutputs::cloudMarchStride` reports the stride in use (1, 2, 4); while the half march runs it
reports 1 and `FrameOutputs::cloudMarchHalf` is true.

In-game evidence after the filter rewrite: the quarter march is fine at native and DLSS Quality, noisy and "not
worth using" at Balanced and below, and the full-rate layer scales cleanly even at Ultra Performance. Auto
encodes why, with two tests on the stride k (a pixel's own march every k^2 frames):

1. **Motion.** While the history is resampled it keeps about `F = 1 / (1 - cloudTemporalHistoryWeight)` frames
   (20 at 0.95). The change test compares the long history with a 4-sample fast history; to tell noise from
   change, the window must hold at least that many of the pixel's own marches: `F / k^2 >= 4`. So k <= 2 at the
   default weight, and the sixteenth march (16 frames per own sample, 1.25 in the window) never qualifies at any
   allowed weight (max 0.98, F = 50): it stays a manual choice.

2. **Magnification.** The layer reaches the screen at the upscaler's ratio `s = outputHeight / renderHeight`, and
   the upscaler is told to trust it, so its noise and its reconstruction show at s output pixels per render pixel.
   A stride-k march costs what a full-rate march at 1/k of the resolution costs, and in motion it is about as
   noisy: k^2 fewer own samples at the same pixel area, against k^2 larger pixels with the full count (the noise
   energy per unit of screen, `sigma^2 * area / samples`, is the same). In a still view it converges to the full
   resolution, which the coarse full-rate march never does. So the sparse march is acceptable exactly where that
   equal-cost full-rate march would be:
   - no coarser than the coarsest upscale the full-rate layer holds up at. That is the host's own limit, DLSS
     Ultra Performance, 3x (and in game the full-rate layer scaled cleanly there): `k * s <= 3`;
   - no fewer lines than that ratio leaves at the lowest output the renderer targets (1080p / 3):
     `renderHeight / k >= 360`.

Auto takes the largest k passing both. Results at the defaults:

| Output | Mode | s | Stride |
|---|---|---|---|
| any >= 720 lines | native / DLAA | 1 | 2 (quarter) |
| 1080p, 1440p, 4K | DLSS Quality | 1.5 | 2 |
| any | Balanced | 1.72 | 1 (full) |
| any | Performance | 2 | 1 |
| any | Ultra Performance | 3 | 1 |
| < 720 lines | native | 1 | 1 |

This matches the visual verdict without being fitted to it: the anchor is the host's upscale range and the
filter's own fast-history length.

`rtx.atmosphere.qualityLevel` Medium and Low (1 and 2) keep only the motion test, so Auto takes the quarter march
at every resolution and upscale. That is the cost level for GPUs that cannot afford the full-rate march at
Balanced and below: it trades the softer, noisier motion described above for about a quarter of the march. A
fixed rate (1 to 3) is kept at every quality level.

The host reports the output size in `FrameInputs::outputWidth / outputHeight` (0 = no upscaling). Remix passes
its final output extent.

**Ray budget** (`rtx.atmosphere.cloudMarchRayBudgetMillions`, default 0 = off). With Auto, a march whose
rays (render pixels / k^2) exceed the budget takes the next sparser stride, past the motion and
magnification tests, so the cost stops growing with the render resolution. At 2560x1600 a budget of
0.6M turns the quarter march into the sixteenth, which smears cloud edges in fast flight; that is
why it is off by default.

**Half march** (2026-12-21, `cloudMarchRate` 4; Auto takes it only with `rtx.atmosphere.cloudMarchHalfAuto`,
default off). Every frame marches every other pixel in a checkerboard, so each pixel gets its own march every 2nd
frame. It sits between the full rate and the quarter march for the case Auto gives the full rate today because the
quarter march fails the magnification tests (DLSS Balanced and Performance). With `cloudMarchHalfAuto` on and Auto's
stride still 1 after all of the above, Auto takes the half march when the two tests hold with k^2 = 2 (k = sqrt 2):
motion `F / 2 >= 4` (F = 10 at the default weight), magnification `sqrt 2 * s <= 3` (s <= 2.12) and
`renderHeight / sqrt 2 >= 360` (at least 510 lines). Not inside a cloud layer while moving (the full-rate rule below
wins), not with an explicit rate, not when the ray budget already moved the stride. Results with the switch on:

| Output | Mode | s | Choice |
|---|---|---|---|
| any >= 720 lines | native / DLAA, DLSS Quality | 1-1.5 | quarter (unchanged) |
| any | Balanced | 1.72 | half |
| any | Performance | 2 | half |
| any | Ultra Performance | 3 | full (sqrt 2 * 3 > 3) |
| 510-719 lines | native | 1 | half |

Off (the default), Auto's choice is exactly the old one. The half march only adds passes: every existing pass is
compiled from the same code (`CLOUD_SCREEN_HALF` 0), byte-identical SPIR-V.

Measured in the viewer (RTX 5080, 1280x720 and 960x540 renders, PartlyCloudy, Overcast, Storm, a sunset and a
ground fog flight; 2026-12-21 cloud-cost notes): the screen pass costs 46-54 % of the full rate's (Overcast at
1280x720: 3.87 -> 1.80 ms; the quarter march 1.10 ms). No checkerboard, column or row pattern rises above the noise
in its error, still or moving. A still view converges like the full rate. In motion it differs from the full rate
by 74-95 % of what the quarter march does: a slightly coarser grain while turning. The viewer has no upscaler, so the
verdict at DLSS Balanced and Performance is the in-game look's.

**Inside a cloud layer.** While the camera is inside either layer's slab and moving (at least 1 cm
a frame, as the cloud anchor's speed average sees it), and for 60 frames after, Auto marches at full
rate (`cloudFullRateInsideCloud`, default on). There every pixel is volumetric and the lag cap keeps
the history short, so a quarter march leaves about one own sample per pixel. The cost is the
full-rate march's: about four times the quarter march's rays (the march dominates the pass; the
rebuild and fallback passes drop out), only while the condition holds. An explicit rate (1-3) is not
overridden.

**Weather jumps.** Only a camera jump, a skipped frame or a resize drops the history. A weather switch
with no or a very short ease changes the cloud field within a frame or two, and the change test then
shortens the history pixel by pixel: stale patches next to blocks of fresh fill. Each frame the
renderer compares the inputs that shape the cloud field (coverage, type, density, heights, erosion,
billow size, the layer switches) with the previous frame's; a step larger than an ease of about half a
second moves in one frame (0.03 of a 0-1 field, 5 % of a density or size) sets a soft reset for
`cloudWeatherJumpResetFrames` frames (default 4, 0 = off; screen pass bit 28): every history is capped
at half a sample, every pixel's fresh value (its own march, or the interpolated or wide fill of a pixel
not marched this frame) counts as a full sample, and the empty-pixel skip and its flags pause. A
gradual ease never trips it. The image is the soft wide fill for those frames, then sharpens as the
histories grow back. The cap used to be 2 samples with the usual weights: a pixel then kept two thirds
of the old sky per own march, and at the quarter and sixteenth rates a pixel not marched in a still
view took nothing new, so an instant Storm switch at sunset left the old clouds, and the pink patches
the layer-2 sheet shows for the one frame it fades in, as flat patches dotted with the march lattice
for a second or more (square blocks).

**Switching.** A DLSS mode change changes the render resolution, which reallocates the cloud targets and starts
a fresh history (the history is per render pixel; there is nothing valid to keep). A rate change at the same
resolution (an option change) keeps the history: the resolve handles any lattice spacing, and N counts samples,
not frames, so it stays meaningful; only the cap's conversion (samples per frame) changes with the stride.

## Pass structure of the sparse marches

The march holds most of the pass's registers, so any kernel that contains it runs at the march's low
occupancy, even on lanes that never march. The sparse schedules therefore keep the march out of the
kernel that rebuilds every pixel:

- **Sixteenth march**, three dispatches:
  1. march pass (`cloud_render_march`, one lane per 4x4 cell, only the march compiled in): marches one pixel per cell into the
     fresh-sample textures (bindings 25 to 27, RGBA16F / RGBA32F / RG16F, one texel per cell);
  2. rebuild pass (`cloud_render_rebuild`, one lane per pixel, no march): gathers the 3x3 cells' fresh
     samples and resolves against the history. A pixel no fresh sample sees (a silhouette) is marked
     with state `.w = 2` instead, and its 16x16-pixel tile flagged (a clear sky writes every flag 0);
  3. fallback pass (`cloud_render_fallback`, one lane per pixel): a group whose 16x16-pixel tile the
     rebuild marked nothing in exits after one read of the tile flags (binding 31, R32Uint, written once
     per rebuild group); a group with no marked pixel of its own exits after reading the state; marked pixels are marched and resolved, and their state `.w` is reset
     to 0. A marked pixel's neighborhood is its own march alone, so the result equals a march inside
     the rebuild.
- **Quarter march**, by `rtx.atmosphere.cloudQuarterMarchSchedule`:
  - 0, one pass (`cloud_render`): one lane per 2x2 cell, the cells shared in groupshared memory, the
    group grid shifted each frame;
  - 1, split: the same three passes as the sixteenth march with 2x2 cells and half-precision fresh
    textures. The rebuild gathers the 3x3 cells around each pixel across group boundaries, so fewer
    pixels at group corners fall back to their own march;
  - 2, split exact (default): full-precision fresh textures (`cloud_render_march_full`,
    `cloud_render_rebuild_full`, matching the groupshared values), and the rebuild gathers only cells
    from its pixel's tile of the one-pass schedule's shifted group grid. It gives exactly the one-pass
    image. A pixel whose history is short takes the wide fill, and inside one tile that fill is one
    flat blur per 16x16-pixel tile: square blocks after a reset (seen after an instant weather switch).
    With `cloudCrossTileFillShortHistory` (default on, screen pass bit 29) a pixel without a history,
    during a weather jump, or whose last length at that pixel is under `kCloudTemporalFillSamples` (4)
    gathers across tiles like schedule 1;
  - 3, diagnostic: schedule 1's cross-tile gather with schedule 2's full-precision textures, to tell
    the two differences between 1 and 2 apart.
- **Half march** (`cloudMarchRate` 4), the split exact schedule's three passes with 2x1 cells and full-precision
  fresh textures (`cloud_render_march_half`, `cloud_render_rebuild_half`, `cloud_render_fallback_half`, `_fast`
  variants for the march and fallback; `CLOUD_SCREEN_HALF`). On frame f the cell at (x, y) marches pixel
  (2x + ((y + f) & 1), y): a checkerboard that flips every frame. The samples of a frame form a square lattice of
  spacing sqrt 2 turned by 45 degrees; the reconstruction is the same tent interpolation along that lattice's axes
  (x + y, x - y), so a pixel not marched this frame takes its four edge neighbours a quarter each (each through
  `cloudSameSurface`, as before), and a marched pixel its own march. The wide fill's sigma and the moving cap's
  samples a frame use the lattice's spacing sqrt 2 (cell area 2: 0.625 samples a frame). A pixel's own count is
  `frame >> 1`; its sub-pixel offsets (R2) and blue-noise slices walk that count, and its rays use the unjittered
  camera, so the 2-frame phase cannot alias with the host's Halton jitter (the cause of the old stairs). The
  rebuild gathers across tiles (there is no one-pass half schedule to match).
- **Full rate** marches every pixel in one pass.

The fallback pass gives bit-identical output to a march inside the rebuild. The `_fast` variants of
the march and fallback passes serve `cloudPerformancePreset` 1.

**Empty-pixel skip** (`rtx.atmosphere.cloudEmptyPixelSkip`, default on). A pixel whose resolve ends
empty (no cloud entry, transmittance at least 0.999) while every fresh sample in reach was empty is
flagged in state `.w = 1`. On the next frame, a pixel whose fresh samples are all empty reads its own
state texel once; if it is flagged, the pass writes the empty constants without the history
reprojection (12 fetches) and the resolve. The history length carries over, and depth.w carries no
short-history share (an empty pixel has nothing to denoise), so the spatial denoise's group early-out
still holds over clear sky. Clear sky and terrain under the deck
pay only the gather. A cloud that has just left a pixel can clear a frame sooner than through the
filter.

**Clear sky** (2026-12-21, always on, picture-identical). With no cloud to draw (clouds off, both layers'
mean coverage under 0.01, or no view samples: the shaders' own clear-sky test) every schedule writes the
same "no cloud" constants to every texel of the colour, depth and state targets. The renderer evaluates
the same test on the same args (`cloudArgsClearSky`) and, from the third clear frame in a row on the
same targets (both ping-pong copies then hold the constants), dispatches none of the screen passes; the
history bookkeeping runs as if it had, so the first cloudy frame is the same as without the skip. The
spatial denoise is skipped with it once its output was last written from a clear input (the output is a
function of the two inputs alone). The dome bake (`cloud_secondary_lut`), without cirrus and altocumulus, writes its
rows clear without a blend; once every row phase (mod 4) was written so since the last other write and
the mip chain was built from it, it is skipped too, and the cloud sky-light LUT
(`cloud_sky_transmittance_lut`, a function of the dome's mip 0 alone) with it. A resize, a new LUT, any
cloud, cirrus or altocumulus brings every pass back on its first frame. In clear weather on an RTX 5080 (viewer, FO4
options) the cloud passes went from 0.33 to 0.00 ms at 1080p and from 0.54 to 0.00 ms at 1440p; cloudy frames are
unchanged (`testCloudClearSkip`; the byte-identity checks are in the 2026-12-21 cloud-cost notes).

**Tiles without cloud** (`rtx.atmosphere.cloudSkipUnseenTiles`, off by default, for the cell schedules: half, split
quarter and sixteenth march). In a room, and over the ground outdoors, every pixel shows a surface in front of the
clouds. The march and rebuild groups notice that on their own (`cloudReachable`) but still write their empty values,
and the fallback, the denoise and the sheet composite still run over them. With the option a small pass before the
march (`cloud_render_tiles`, one group per 16x16 pixels) finds those tiles in this frame's depth and counts for how
many frames in a row that has been so (`lib/cloud_screen_tiles.slangh`). A tile is open, count 0, as soon as one pixel
shows the sky, one surface can have a cloud in front of it, the eye is above a cloud sheet, or the image's edge cuts
the tile. Most closed tiles are settled by one comparison: the farthest surface of the tile lies nearer than the
nearest point of any cloud layer.

From the third frame in a row on, both ping-pong copies of the color, depth and state targets hold the tile's empty
values, and so do the fresh samples, the denoised image and the sheet composite. The march, rebuild, denoise and
composite groups that touch only such tiles then return at once (the denoise and the composite look 3 pixels further,
as far as the denoise reads). Two would not do: in the second frame the other copy still holds what
was there before. A random model of the passes that turns tiles, the denoise and the composite on and off gives the same image
as writing everything with a count of 3, and not with 2.

- The depth is this frame's, so a tile the sky comes back to is marched in that same frame. Its history says "surface",
  as it would without the option, so the filter starts over there and no old cloud shows.
- What a skipped tile leaves behind is the surface distance of its last written frame. The gather does not care: two
  surfaces without cloud always stand in for each other, and a surface never stands in for the sky. The history test
  can only confuse surfaces of nearly the same distance.
- The counts start over with new targets, another schedule, dropped history (a cut) and after a frame without the tile
  pass. The denoise and the composite use them only when they wrote their own output last frame.
- The reflection dome, the cloud shadow maps and the sky's light are other passes and never skipped.

(`testCloudScreenTiles`. Not measured yet: the GPU zone is "Cloud Screen Tiles", inside the cloud render's.)

**The dome's row turns** (`rtx.atmosphere.cloudSecondaryLutInterleaveMode`, a quarter of the rows a frame by
default). Any change of the clouds' cache key bakes the whole dome in that frame. The key holds the cloud and air
values as they are, so a weather transition or a moving moon changes it on every frame and the turns never come to
work. `rtx.atmosphere.cloudSecondaryLutDriftInterleave` (off by default) judges the change by its size instead
(`src/bake_turns.h`, `testBakeTurns`). Each frame's args are compared with the last frame's: the values a game and its
weather move (sun, moons, light, air, the cloud layers and sheets) in steps of about the smallest visible change, and
everything else, by the cache key with those values held, as a setting. The dome keeps its turns while its lag, four
blends of four turns, holds less than two steps: 2 % of a cloud value or 0.2 degrees of sun, so a full change of
weather over 10 seconds at 80 fps. Anything faster, a setting, or the wind's and the camera's own key steps bake it
whole and blended as before. A jump of five steps in one frame or a switched layer starts the dome over in that frame,
like a camera cut, and bakes it whole for eight more so that the march's noise averages out. Without the option a jump
fades in over about ten frames.

## What it costs and what to check in game

- One more RGBA16F pair at the cloud render resolution; per pixel a few more ALU in the resolve.
- In game (not run; no GPU was available when this was written):
  - a still view at sunset on bright rims: should settle within about a second (full rate) or four
    (quarter march, an own sample every 4 frames) and stop shimmering;
  - DLSS Ultra Performance with the quarter and the sixteenth march: no stairs or blocks; edges as soft as
    the full-rate path's;
  - wind on: no ghosting behind moving cloud edges (the change test and the moving cap), detail no softer
    than before;
  - flying through cloud: no worse smearing (lag cap unchanged);
  - lightning: flashes still follow (history and fast history scaled);
  - camera turning: no trails at the screen edge (reprojection out of view drops the history).
- Knobs: `cloudTemporalStillSamples` (still-view length), `cloudTemporalHistoryWeight` (moving length),
  and the constants at the top of the temporal section (`kCloudTemporalChangeSigmas`,
  `kCloudInterpolatedMovingWeight`, `kCloudTemporalStillTexels`).

## Risks

- The change test uses the neighbourhood's spread as its noise estimate. Where the march noise is far
  more skewed than that spread suggests, a rare bright sample can still trip it and shorten one pixel's
  history (a brief local return to the old filter's behaviour, not a pop).
- A slow lighting change in a still view is followed only as fast as the test detects it: with N = 64 a
  drift smaller than the tolerance lags by up to 64 own samples (about a second at full rate, four with
  the quarter march). Lower `cloudTemporalStillSamples` if sunsets lag.
- The cloud layer is now pixel-centred and box-filtered, not jittered with the host's primary rays. At a
  geometry silhouette the cloud ray and the primary ray can see different sides within a pixel; the
  surface-distance tests treat it as before.
