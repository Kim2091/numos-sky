# Aerial perspective v2: froxel near field + Hillaire far field

Status: implemented. Replaces the aerial perspective
(AP) volume that NUMOS inherited from its Remix integration, and is meant to be able to replace Remix's own
RTX volumetrics (the froxel radiance cache) as a game's fog and air system.

## 1. What is being replaced

The old NUMOS AP (`aerial_perspective_lut.comp.slang`, six variants) is a Hillaire-style
camera-frustum volume pushed far past what that construction is good at:

| | Old NUMOS AP |
| --- | --- |
| Grid | 192 x 192 screen texels (square, so ~10 x 5.6 px at 1080p) x 32 slices |
| Depth | exponential from the volumetrics handoff (>= 1 m) to 32 km: each slice ~38 % deeper than the last |
| Work | rebuilt from scratch every frame: 6 march steps per slice, each with a transmittance and a multiscattering LUT tap; up to 6 sun rays + 6 sky-probe rays per froxel, one ray per cluster light per slice |
| Temporal | none (only an optional visibility re-trace period) |
| Far field | surfaces past 32 km get the last slice; clouds read the volume at their mean depth |
| Artifact control | a per-pixel near fade (50-250 m) that hides the coarse grid's shadow halos, so the volume contributes nothing in the first 50 m |

At 192 x 192 x 32 that is 1.18 M froxels, ~7 M medium evaluations and up to ~14 M rays per frame
with scene shadows on, for a volume that still cannot represent anything nearer than 50 m or
smaller than a 10 px column. That is "heavy and too low res".

## 2. What Remix's RTX volumetrics do

(`rtx_global_volumetrics.cpp`, `shaders/rtx/pass/volumetrics/*`, the volumetrics headers in the
RTXDI submodule. Numbers are Remix defaults.)

* **Grid.** Render resolution / `froxelGridResolutionScale` (8) in X and Y, `froxelDepthSlices`
  (64) in Z: 240 x 135 x 64 = 2.07 M froxels at a 1080p render resolution (presets go from 32 px to
  3 px). Depth is quadratic, `viewZ = near + (slice/N)^2 * froxelMaxDistance`, and the grid ends at
  **20 m** by default; NUMOS AP starts where it stops.
* **Storage.** Luminance as L1 SH (RGBA16F) + chroma CoCg (RG16F) + age (R8), each double
  buffered: ~54 MB at the default grid. ReSTIR reservoirs on a coarser grid (XY / 4, 128 slices,
  RGBA32UI, double buffered).
* **Passes.** Volume ReSTIR initial (RIS over ~32 light candidates, optional visibility ray),
  optional visibility reuse, temporal reuse (M <= 2), spatial reuse (8 neighbors), then the
  integrate pass: per main froxel one reservoir, **one NEE shadow ray**, radiance added to the SH.
  About 2.1 M + 0.26 M rays per frame at the default grid. Lights are the whole Remix light list
  (sun and moons included, cloud shadow folded onto the sun), each scaled by its
  `volumetricRadianceScale`; shadow rays use `OBJECT_MASK_OPAQUE | OBJECT_MASK_ALPHA_BLEND`.
* **Temporal.** Each froxel center is reprojected into the previous grid with the previous camera,
  history is read trilinearly, weight `1/(age+5)`, age capped at 128 frames. Out-of-frustum
  reprojection or a camera cut resets. Sample positions are jittered by +-0.5 froxel; no
  neighborhood clamping.
* **Medium.** Homogeneous: `transmittanceColor` at `transmittanceMeasurementDistance` gives
  sigma_t, `singleScatteringAlbedo`, HG `anisotropy`. Optional fBm density noise applied only in
  the composite; optional "atmosphere" clip sphere as a crude height fog.
* **Consumers.** The composite ray-marches the cache per pixel (N/4 steps, dithered), evaluates
  HG from the SH, then applies analytic Beer-Lambert past the grid. Secondary/indirect path
  tracer rays get **extinction only** (`calcVolumetricAttenuation`); particles and a few
  approximations read irradiance from the SH (`evalVolumetricNEE`).

So Remix has the near-field machinery (resolution near the camera, temporal accumulation, many
lights with visibility) but only over 20 m, with a homogeneous medium and no multiple
scattering; NUMOS had the physically based atmosphere but none of the near-field machinery.

## 3. What Hillaire 2020 prescribes

"A Scalable and Production Ready Sky and Atmosphere Rendering Technique", EGSR 2020:

* **Transmittance LUT** (paper: 256 x 64), Bruneton parameterization by altitude and view zenith.
* **Multiple-scattering LUT** Psi_ms (32 x 32) by altitude and sun zenith: second-order
  scattering from a uniform sphere of directions, summed to infinite order as 1/(1 - f_ms),
  applied with an isotropic phase. Lets every later integrand get all scattering orders from one
  tap, which is what makes the rest cheap.
* **Sky-view LUT** (192 x 108) by azimuth and a non-linear latitude that concentrates texels at
  the horizon, rendered once per frame from the camera.
* **Aerial perspective volume** (32 x 32 x 32) fitted to the camera frustum, 32 slices over 32 km,
  storing in-scatter RGB and mean transmittance; each pixel reads it once.
* Planet shadowing in every integrand, sun shadowing of the volume via shadow maps.

NUMOS already has the first three (transmittance 512 x 128, multiscattering 32 x 32, sky-view
512 x 256). The fourth is what gets rebuilt. Hillaire's own AP volume is a *distant haze* tool:
32 linear 1 km slices cannot hold a 3 m lamp glow or a shadow shaft through a doorway, and the
paper never asks it to.

## 4. Design

Two volumes, split by distance, sharing one medium and one composite rule.

```
camera ---------- near field (froxel grid) ---------- R ---------- far field (Hillaire LUT) ----------> 400 km
         scene-shadowed sun, sky visibility, local lights,          atmosphere only, planet + cloud
         height fog, temporal accumulation                           shadow, all directions, no history
```

### 4.1 Medium

One participating medium, evaluated identically by both volumes:

* **Atmosphere**: Rayleigh + Mie + ozone at altitude (existing `sampleAtmosphereMedium`), distances
  in haze km (`numosWorldToAirKm`; DESIGN.md "Units and scale").
* **Height fog** (new): exponential, `sigma_t(h) = sigma0 * exp(-(h - h0) / H)` with sigma0 from a
  meteorological visibility (`fogVisibilityMeters`, Koschmieder: sigma0 = 3.912 / V, 0 = off),
  scale height `fogHeightFalloffMeters`, base `fogBaseHeightMeters`, gray albedo `fogAlbedo`, HG
  `fogAnisotropy`. Distances in the same haze km. This is what Remix's homogeneous fog presets map
  onto (a very large H is homogeneous fog).
* **Clear zone** (`fogNearFadeMeters`, default 40 m): the fog's density is multiplied by a
  smoothstep from 0 at the camera to 1 at that distance, so the player's surroundings stay
  readable in thick fog. The in-scatter (every medium sample) and the closed-form transmittance the
  composite applies use the same ramp; the transmittance integrates it with three Gauss-Legendre
  taps inside the zone and in closed form past it.
* **Night sky light** (`aerialPerspectiveNightSkyLight`, default on). Besides the key light (the sun,
  or the moon at night) and its Psi_ms, both fields, the analytic fog and `numosAirSegment` scatter
  the night sky's glow (airglow, zodiacal light, starlight): `args.nightGlowInScatter` through about
  two air masses, the source the sky bake gives its own air, so the miss branch still finds in the sky
  exactly the air it takes out of it. It is isotropic, gated like Psi_ms (sky visibility, cloud deck),
  follows the night gains and is 0 until the sky is dark enough for starlight (`nightSkyFlags` bit 3).
  Physically it is tiny: on a moonless night thick fog comes to about 1.4e-4 cd/m^2, the sky's own
  level at the horizon and twice an unlit ground's. The fog then hides what is behind it in the sky's
  color instead of in black; seeing it takes an exposure that shows the night sky itself (about 8
  stops over one that puts 1 cd/m^2 at display white, for a few percent of white).
* **Twilight and the sky's other lights** (`aerialPerspectiveTwilightSkyLight`, default on). Psi_ms of
  the sun below the horizon keeps the haze within about 15 % of what the sky above would light it with
  down to a sun 6 degrees under, but it belongs to the key light, and the key passes to a risen moon
  while the sky is still bright: at a sun 6 degrees down the fog was then 30x darker, and at the
  hand-over (about 4 degrees down under a full moon) it dropped over 200x in a frame. So the sun's Psi_ms stays under a moon's key light, and every other moon that lights the
  sky bake adds its own, both as in that bake (`apOtherSkyLight`). In deeper twilight Psi_ms falls
  short of the sky (2x at 12 degrees under, 10x at 15), whose light comes from high air that is
  still lit. Through twilight (`args.apSkyAmbientWeight`: fading in from a sun 3.5 to 6 degrees under,
  out from 15 to 18, where the night sky's glow is all there is) the height fog's isotropic light is
  therefore floored at half the mean radiance of the baked sky's upper hemisphere
  (`apSkyAmbient`, 4 sky-view taps per column, and per far-fog evaluation), the light the clouds'
  ambient is built from. With it the fog holds 0.7-0.9 of what that sky would light it with (its albedo
  and the deck overhead are the rest). A floor,
  not a sum: nothing is counted twice. The atmosphere's own share takes no floor, because it must stay
  the sky bake's for the miss branch.
* Local-light glow also uses haze km. The haze, the fog and the glow share one scale,
  `rtx.atmosphere.hazeWorldScale` (default 1, the game's measured size); the clouds use
  `rtx.atmosphere.worldScale`. With the haze on World Scale, a World Scale below 1 hazed the game's
  terrain as if it were 1 / World Scale times as far away while the clouds over it were not.

### 4.2 Near field: froxel grid

* **Resolution.** X = ceil(renderWidth / `aerialPerspectiveFroxelSizePixels`), Y likewise; default
  8 px, i.e. 240 x 135 at a 1080p render resolution, the same XY as Remix's default grid.
  Z = `aerialPerspectiveFroxelDepthSlices`, default 96.
* **Range.** `aerialPerspectiveFroxelRangeMeters`, default 1000 m (Remix: 20 m). That is where scene
  shadows and local lights live; past it the far field takes over.
* **Slice distribution.** Linear near the camera, exponential far:
  `z(w) = d0 * ((1 + R / d0)^w - 1)`, `d0 = R / 500` (2 m at the default range), z = forward view
  distance. At the defaults each slice is ~6.5 % deeper than the previous: 0.13 m thick at the
  camera, 0.8 m at 10 m, 6.6 m at 100 m, 65 m at 1 km. Inside its 20 m Remix's quadratic grid is
  still finer (0.44 m at 10 m); matching it there takes ~128 slices. Past 20 m Remix has nothing,
  which is the trade: 1.5x Remix's froxel count for 50x its range.
* **Lighting pass** (`aerial_perspective_froxel_lighting`, one thread per froxel, 8x8x1 groups so a group shares one light cluster).
  The sample point is jittered inside the froxel each frame (R2 sequence over frames, hashed per
  froxel), then pulled in front of the visible surface its ray meets (4.2.2). It runs in
  `dispatchPostDepth`, with the integration, because that needs the frame's linear view Z. Per
  froxel per frame:
  * **one environment ray**: on even (froxel phase + frame) a sun visibility ray, on odd a sky
    visibility ray. The phase is one bit of a per-froxel hash (`aerialPerspectiveHashedTurnPhase`,
    default on); a checkerboard over x + y + z would lock air that moves an odd whole number of
    froxels a frame to one kind of turn, since its history always comes from a froxel whose turn
    was the same. The sky ray takes a cosine-distributed upper-hemisphere direction. Both rays are traced against the host TLAS,
    `OBJECT_MASK_OPAQUE`, `FORCE_OPAQUE`, first hit (the old AP's policy). Both terms are
    accumulated temporally, so each converges at half rate but each froxel costs one ray, not twelve.
    The sun ray is skipped while the sun is below -0.1 (it lights nothing then); with
    `aerialPerspectiveSkyEveryFrameWithoutSun` (default on) every frame is then a sky turn, blended at
    the single rate (`max(1 / (age + 1), 1 / aerialPerspectiveSkyHistoryFrames)`), so dark scenes get
    one sky ray a frame instead of one every two. A term whose history lies in a penumbra
    (between 0.05 and 0.95, where a 0/1 estimate's variance v (1 - v) is largest) is traced every
    frame as well, at the single rate (`aerialPerspectivePenumbraEveryFrame`, default on): only
    shaft edges, doorways and canopies pay the second ray. Outside that band the history is
    saturated (fully lit or fully shadowed), and a contradicting ray is either a change (an occluder
    moving through a shaft, a door, a time-of-day jump) or a rare true hit. Two more rays (the sun
    from other jittered points of the froxel, each with its own depth clamp and guard; the sky in
    other rotations of its R2 sequence) must agree with it; then the term blends with
    `aerialPerspectiveDisagreementWeight` (default 0.25) instead of its slow history weight. A rare
    hit at visibility v passes with probability v^3, so the boost adds no visible bias; a plain
    "contradiction raises the weight" would lift a froxel at v = 0.03 several-fold on average.
    The sky directions follow a per-froxel rotation of the R2 low-discrepancy sequence over the
    froxel's sky turns, not independent random directions: in shaded air (a room beside a doorway)
    the sky visibility is a few percent made of rare hits, and independent directions clump, which
    showed as blotches in dark hazy areas. The sky term also has its own, longer history floor,
    `aerialPerspectiveSkyHistoryFrames` (default 128), since the sky seen from a point changes only
    when the geometry does.
  * **local lights**: weighted reservoir sampling over the froxel's light cluster (up to 16 lights
    per cluster, target = unshadowed phase-weighted luminance), one shadow ray to the chosen light
    (stops at the emitter surface), estimate `f / p`. Clusters with no lights cost nothing.
    The pick inverts the cluster's luminance CDF with the froxel's own golden-ratio sequence over
    frames instead of an independent random number, so successive frames pick each light in close to
    its exact share. The lamp glow reads its shadowing (Aux.B) from a filtered copy: the
    `aerial_perspective_froxel_filter` pass writes the aux volume into the spare history volume,
    whose history this frame's lighting pass has already read, with B averaged under a tent of
    `aerialPerspectiveLocalLightFilterRadius` froxels (default 1) over the same slice. The lighting
    pass's history stays unfiltered, so the filter never feeds back. It runs only with local-light
    shadows on and lights in view.
  * **host injection** (optional): a host volume with the same layout adds its own local-light
    in-scatter (section 4.6).
  * **temporal**: reproject the froxel center with the previous camera, trilinear history read,
    weight `max(1 / (age + 1), 1 / aerialPerspectiveHistoryFrames)` (default 32 frames). A center that
    reprojects outside the previous grid's sides by at most `aerialPerspectiveEdgeHistoryMargin`
    (default 0.15 of the screen) is clamped onto the grid and takes that edge history as a prior, its
    age capped at `aerialPerspectiveRevealHistoryFrames` (default 4), so it re-converges in a few
    frames instead of starting fresh. A froxel whose history center lay behind every surface of its
    tile last frame (past the previous tile depth's sample limit, 4.2.2) holds the air in front of
    that surface; once it is in front of this frame's tile limit again it takes the same capped age
    (`aerialPerspectiveFastReveal`, default on), so a door, a corner or a vehicle leaves no ghost in
    the haze. While it stays hidden its age is untouched: only the filtered reads of neighboring
    columns see it, and a low age would add noise there. The tile depth is double-buffered with the
    history for this. Reset on out-of-frustum (past that margin, or in depth), camera cut, a change of Scene Shadows or any setting that moves the grid. The
    fog settings do not reset it: the history holds lighting only. (The local light it stores is
    weighted with the medium's phase mixture at the sample, so a fog change re-weights it over the
    history length.)
  * **Fresh froxels** (no history: just entered the frustum, or reset). Until 2026-10-15 a fresh
    froxel started from sun and sky visibility 1 ("unoccluded") and traced only the term its
    alternation turn asked for, so the other term stayed at 1 until its next turn and then decayed
    through the history. Indoors, where the true visibilities are ~0 and the exposure is high,
    that showed as a bright haze veil along whichever screen edge the camera turned toward
    (reported in game interiors); a shorter history only shortened it. Now a fresh froxel
    traces both terms in its first frame and takes them outright (weight 1), the sky with 4
    azimuth-stratified rays so a partial sky starts at a quarter-step value rather than 0 or 1.
    Only the revealed froxels pay the extra rays (a pan reveals a few grid columns per frame).
    Without scene shadows (`aerialPerspectiveSceneShadow` off, or no TLAS) visibility is 1
    everywhere, so there is nothing to fix there. Until 2026-10-16 "off" kept whatever the history
    held instead of writing 1, so switching scene shadows off in a room traced as dark changed
    nothing; it now writes 1, and the flag is part of the history key, so a toggle resets the grid.
  * What is stored is lighting only, never the medium: sun visibility (scene only), sky
    visibility, and local-light in-scatter per unit scattering coefficient. Cloud shadow, sun
    transmittance, phase and density are smooth and analytic, so they are recomputed every frame
    in the integration and never lag.
* **Integration pass** (`aerial_perspective_froxel_integrate`, one thread per column, serial over
  slices, 8x8 groups). Per slice: medium at the slice midpoint, sun = sunIlluminance x transmittance
  LUT x planet shadow x cloud shadow x scene visibility x phase, multiple scattering = Psi_ms x
  sigma_s x sky visibility (Hillaire Eq. 10 with the visibility the paper drops, because indoors it
  is not negligible), fog lit the same way with its own phase, local lights x sigma_s; integrated
  with the energy-conserving form (Hillaire 2015, Eq. 17). Writes cumulative in-scatter (RGB, and
  the mean transmittance in A) at the far edge of every slice. Slices past the deepest visible
  surface of the column's screen tile take the visibility of the last slice in front of it (4.2.2).
  Before the integration uses the sky visibility it averages it over the neighboring columns of the
  same slice (`aerialPerspectiveSkyFilterRadius`, default 1: 3x3), counting a neighbor's froxel only
  in front of its own tile's surface. Sky light in the air varies slowly across the screen; the sun
  visibility is not filtered, so shafts keep their edges.
* **Transmittance is not stored.** Both media are exponential in height, so the optical depth of
  any segment inside the near range has a closed form (flat-earth: at 20 km the curvature drop is
  31 m, far below a scale height). The composite evaluates the RGB transmittance per pixel, exactly,
  instead of reading a filtered texture.
* **Formats.** Lighting: RGBA16F (local RGB, sun visibility) + RGBA16F aux (sky visibility, age,
  local-light visibility, and a copy of the sun visibility for the debug view), double-buffered;
  integrated: RGBA16F; the host injection volume: RGBA16F, allocated with the grid. 3.11 M froxels
  -> 2 x 49.8 MB + 24.9 MB + 24.9 MB = **~150 MB**, plus the far field's 6.3 MB and the tile depth
  textures' 0.4 MB: **~156 MB** in all (Remix's default grid: ~54 MB plus its reservoirs). Until
  2026-10-16 aux was RGBA8 (25 MB less): an 8-bit value v
  blended toward 0 with weight w rounds back to itself while 255 v w < 0.5, so at 32 history frames
  a visibility up to ~0.06 never decayed, and single froxels stayed lit for good in a dark room
  (scattered bright squares in debug view 7). In 16-bit float the blend reaches 0.

### 4.2.2 Samples stay in front of the visible surface

The froxel that holds a wall extends past it, and the jittered sample covers the whole froxel. Behind
a one-sided shell (a cave, an interior cell: the outside of the mesh is open void) a sample past the
wall sees the sun and the sky, and through the filtered reads, the history and the integration up
to the wall that light reached the air in front of every surface: a glow sitting exactly on the
walls of a sealed room (seen in a game interior, 2026-10-16: debug view 1 white on the near walls with blocky
froxel steps, view 2 at 0.4-0.6 on every wall, views 6 and 7 black in the air of the room).

* **Lighting pass.** Each sample's jittered screen position picks its pixel in the host's linear
  view Z (`dispatchPostDepth`'s `linearViewZ`, the depth the cloud pass already reads). A sample
  deeper than that surface minus an offset (2 % of the surface depth, at least a hundredth of the
  grid's linear region: 2 cm at the default range) is moved back to that limit along its own ray,
  and all three of its rays (sun, sky, local light) start there. So a froxel that holds the
  surface, or lies wholly behind it on this frame's ray, measures the air just in front of the
  surface, and no history ever holds light from behind a wall. (Keeping the old history for the
  froxels behind it was tried on paper and rejected: their stale values would still reach the
  neighbors through the filtered history read whenever the camera moves.)
* **Silhouettes** (`aerialPerspectiveSilhouetteFix`, default on). A sample whose pixel lands on a
  surface nearer than its froxel is moved out of the froxel, in front of that surface. Where other
  pixels of the tile see into or past the froxel (an object against the sky or a farther wall), the
  froxel also stands for that open air, and a point hugging the surface sees less sky and often less
  sun: blended in, those samples darkened the froxels along every silhouette, and the composite's
  bilinear column reads spread the dark rim onto the fog beside the object (reported in a game's
  fog preset; Scene Shadows off removed it). Now such a sample (its final forward distance in front
  of the froxel's near face, the froxel in front of its tile's sample limit) leaves the froxel's
  sun and sky visibility and its age unchanged and traces no visibility ray. A froxel the whole tile
  hides still takes every sample in front of the surface. Air behind dense foliage cards, where
  most samples land on the cards, updates more slowly.
* **Camera-ray guard** (added the same day, after the first in-game test). The host's depth can lie
  behind the geometry the visibility rays see. RTX Remix writes a displaced surface's depth at the
  relief point (`rtx.displacement.enableDepthOffset`, default on: up to the full displacement depth
  behind the mesh), and PSR and glass write the virtual distance through them. Near the camera that
  is more than the 2 % offset, so the clamped sample sat behind the mesh again. In the same interior that
  left view 1 white on the near walls, in froxel steps, and 2 lit on most walls, with 6 and 7 black.
  So every sample that ends up deeper than 75 % of its surface's depth (`kApSurfaceGuardFraction`)
  also traces its own camera ray to the sample point, against the same opaque TLAS and flags as its
  visibility rays. A hit moves the sample to the same offset in front of the hit. Views 9 and 10
  (4.9) show the clamp and the guard at work.
* **Tile depth** (`aerial_perspective_tile_depth`, one thread per column). Per column, the deepest
  valid depth over the column's screen tile (every pixel; any sky pixel, or no host depth, means no
  limit: `kApNoSurface`), written to an R32F texture the size of the grid's XY (130 KB at 1080p).
  The integration, its sky filter and the composite read one texel per column from it.
* **Hidden froxels** (`aerialPerspectiveSkipHiddenFroxels`, default on). The `_dilate` variant of
  the same pass writes the tile depth's maximum over the columns within 1 + the local-light filter
  radius (when that filter runs) of each column. A froxel whose near face lies past it is read by
  nothing: the integration and its sky filter stop at each column's own tile surface, the
  composite's bilinear aux reads reach one column and stop at the slice holding the pixel's surface
  (whose near face is never past the tile's deepest depth), and the local-light filter reaches its
  radius further. Such a froxel traces no rays and runs no light pick: it copies the history at its
  clamped sample point (the air in front of the surface, which the froxels in front of it keep
  current), with the age capped at the reveal age, so it starts from that air when it comes into
  view (and the reveal test above caps it again on that frame). Indoors that is most of the grid
  past the first walls. `numosAirSegment` reads these froxels too; they hold what they held before,
  the air in front of other rays' surfaces.
* **Integration.** Per column, the tile depth. Slices that start past it (minus the same offset) carry the
  visibility of the last slice in front of it, so the cumulative volume stays continuous for the
  neighboring columns' filtered reads. The integration up to a pixel never read past the slice
  holding the pixel's depth (`apCumulativeSliceCoord` blends slice k-1 with k); that is unchanged.
* **Depth-aware upsample** (`aerialPerspectiveUpsampleDepthTolerance`, default 0.1). The composite
  reads the integrated volume at the pixel's depth through the 8 px columns. Plain bilinear lets a
  column on a near wall, which carries its last visible slice past the wall, lend that value to the
  sky or far pixels beside the silhouette: a halo about one froxel wide (in the silhouette case
  above, a dark rim). The `numosApplyAerialPerspective` overload that takes `apTileDepth`
  (`FrameOutputs::apTileDepth`) weights each of the four bilinear column taps by how well the
  column's tile depth covers the pixel: 1 while the column's deepest surface lies at or past the
  pixel's depth, falling to 0 once it lies the tolerance (relative) in front of it. The pixel's own
  column always covers it. No jitter. The old overload stays plain bilinear.
* **Reads that stop at a surface.** The per-pixel lamp glow's local-light visibility and debug views
  1, 2, 6 and 7 read the aux volume with `apFroxelSliceCoordBefore`: the filtered read may blend
  toward the slice in front of the one holding the pixel's surface, never the one behind it.
* **Without depth** (`linearViewZ` 0) everything runs unclamped, as before, and there is no guard ray.
* **Thin foreground objects** (a pole in front of open sky). The clamp is per sample, not per tile:
  a sample whose jittered pixel lands on the pole is moved in front of the pole; one landing on the
  sky beside it is not. The pole's own pixels integrate only up to the pole, from froxels whose
  samples were in front of it. The sky pixels beside it integrate the whole column, and the froxels
  behind the pole in their tile take only the samples from sky pixels: those moved in front of the
  pole leave their visibility alone (Silhouettes, above), so they update at the share of the 8 px
  tile the pole leaves free. With the Silhouette Fix off they hold a mix of both kinds, and the
  moved ones, hugging the pole, darken them. The integration's tile limit does nothing there (a sky pixel in the
  tile means no limit). A first-person weapon model behaves the same way. Cloud shadows are
  analytic in the integration and are not affected at all.
* **Not covered.** `numosAirSegment` (secondary rays) reads the lighting volume anywhere, including
  froxels behind surfaces, which now hold the air in front of other rays' surfaces rather than the
  air at their own position. A surface the primary rays see through (glass, water with PSR) limits
  the samples only if the host's linear view Z stops there.
* **Spatial filters.** Two, both over neighboring columns of the same slice: the integration's box
  filter on the sky visibility (`aerialPerspectiveSkyFilterRadius`, counting a neighbor only in front
  of its own tile's surface) and the froxel filter's tent on the local-light visibility the lamp glow
  reads (`aerialPerspectiveLocalLightFilterRadius`). The sun visibility is not filtered: a filter
  would widen every shaft and shadow edge by a froxel (8 px).
* **Cost.** The lighting pass reads one depth texel per froxel (3.1 M) and traces one
  short first-hit guard ray for each sample near or behind a surface: the froxels holding a surface
  and those just behind it (the froxels past every nearby tile's surface are skipped and trace
  nothing); outdoors, the ground and objects in the lower part of the view. The tile depth pass reads every
  pixel once (the render resolution, 2.1 M at 1080p); the integration and its sky filter read one
  texel per column and neighbor instead of the neighbors' whole tiles.
  The tile depth, lighting, filter and integration passes run in `dispatchPostDepth`; the far LUT and the light cull stay
  in `beginFrame`. Between the two calls `FrameOutputs` still names the previous frame's near-field
  textures.

### 4.2.1 Local-light glow is per pixel

A lamp's glow falls off as 1/d^2, far faster than a froxel is wide, so through the grid it showed
the 8 px cells. The glow is therefore not integrated into the grid. The composite evaluates it per
pixel (`apLocalLightAirlight`) for every light in the pixel's 8x8-froxel screen tile (the cull pass
writes one extra per-tile list over the whole range, of up to `aerialPerspectiveLocalLightTileMaxCount`
lights, default and most 64, the brightest kept; a per-slice cluster holds 16): equiangular quadrature along the pixel's ray
(Kulla & Fajardo 2012), 8 fixed midpoint taps in angle around the ray's closest approach, each with
the real medium, phase, spot shaping, closed-form transmittance from the camera and the froxel
grid's local-light visibility. In angle the 1/d^2 cancels the Jacobian, so 8 taps are near exact
however close the ray passes the lamp, with no banding and no noise. The grid supplies only the
shadowing, as a luminance-weighted visibility in Aux.B: the pick follows unshadowed luminance, so
the picked light's 0/1 visibility is an unbiased sample of it. The lighting pass still stores the
shadowed RGB estimate for `numosAirSegment`.

Cost: per pixel, (lights in its tile) x 8 taps, each about one medium evaluation, one light
evaluation, one closed-form transmittance and one trilinear tap. Pixels whose tile holds no light
pay one buffer read. At 1080p with, say, 4 lights covering a third of the screen, that is ~22 M
tap evaluations, ALU-bound with no rays.

**Lamps in a cloud layer** (`aerialPerspectiveLocalLightClouds`, default on; nothing while Local
Lights is off). The cloud render holds no lamp light, and the haze's glow scattered in the air and the
height fog alone, so a lamp in a fog bank (layer 2) was dimmed by it and lit none of it. The same 8
taps now also light the layer (`apCloudMediumAlongRay`): layer 2 wherever the pixel's ray meets its
slab in the near range, else layer 1 around a camera inside it. Without the noise volumes the
composite takes the layer's mean field (density with height, the top ramp, the view's clear zone) and
scales it along each ray by one factor, so its optical depth is the one the cloud render found there
(`cloudOverPixel.a`, which is all the host has to pass, and already does), at most the full body's.
Each tap adds the layer's single scattering with the clouds' phase (the forward lobe averaged over the
tap's cell in angle in closed form: it is narrower than a cell) and dims the whole glow by the
layer from the lamp and toward the camera. The composite lays the glow over the cloud without dimming
it, so nothing is attenuated twice. Left out: the holes and erosion's place along the ray, the
halo of multiple scattering around a lamp in dense fog, and lamp light in `numosAirSegment` and in the
cloud dome LUT. Cost: 12 mean-field evaluations once per pixel that has a lamp in its tile, and per
tap two exponentials, two phases and one more evaluation; no textures and no rays. At 853x533 with 4
lamps over a third of the screen that is ~150 K setups and ~4.8 M taps of ALU.

The composite must now run after the cloud composite, since the near field's air and glow lie in
front of the clouds.

### 4.3 Far field: camera-centered Hillaire LUT

`aerial_perspective_far` bakes a 3D LUT indexed like the sky-view LUT (absolute azimuth, sqrt
latitude) x distance: **128 x 64 x 48**, RGBA16F in-scatter + RGBA16F transmittance (6.3 MB),
distances `t(w) = d * ((1 + D/d)^w - 1)` with d = 0.5 km, D = 400 km (~15 % per slice). It
covers every direction, not just the frustum, so reflections, secondary rays and clouds out of
view can use it. One thread per direction marching all 48 slices (two sub-steps each), 8192
threads; atmosphere only, planet shadow, sun transmittance, Psi_ms, and the cloud shadow hook.
It depends on sun, altitude and clouds, so it is rebuilt every frame; at ~0.8 M medium evaluations
it costs a small fraction of the old volume.

Only the host's composite reads it: for pixels that miss or lie past the froxel range, and at the
depth of a cloud inside the range (4.4), where a LUT a few frames old makes no difference. The
integration pass counts the froxel columns whose screen tile holds such a pixel (tile depth
beyond `apFroxelRange`) and the count comes back through a three-slot readback ring. After 30 read-back
frames without one (an interior, or a view at the ground) the LUT is rebuilt only every 8th frame, and
every frame again as soon as a count is non-zero. The view that next needs it therefore starts from a
LUT at most 8 frames old, for the two or three frames the readback takes, which the far field's
kilometer scales do not show.

Height fog is not in this LUT. Its density is exponential in height, so optical depth along any
ray has a closed form and its in-scatter, lit by the sun and Psi_ms at the fog base, is
`J * (1 - T)`; it is evaluated per lookup. That keeps sky pixels fogged out to the horizon without
the LUT having to know what the sky behind it contains.

### 4.4 Composite rule

For a pixel at distance t along view direction v, with (S_n, T_n) the near volume at min(t, R),
(S_f, T_f) the far LUT, (S_g, T_g) the analytic fog over [R, t]:

```
t <= R : L = S_n(t) + T_n(t) * L_surface
t >  R : L = S_n(R) + T_n(R) * ( S_g + T_g * ( S_atm + T_atm * L_surface ) )
         S_atm = (S_f(t) - S_f(R)) / T_f(R),  T_atm = T_f(t) / T_f(R)
miss   : L = S_n(R) + T_n(R) * ( S_g(R..inf) + T_g * (L_sky - S_f(R)) / T_f(R) )
```

The miss line is what lets near-field shadows and lamp glow continue across a silhouette into the
sky: the sky already holds the unshadowed column, so the near volume replaces its first R of it.
In clear air with nothing shadowed, S_n(R) = S_f(R) and the sky is unchanged. Transmittance is
RGB everywhere (wavelength-dependent), including between the two fields.

**Clouds** (`aerialPerspectiveCloudDepth`, default on). The cloud composite runs first, so the pixel
comes in as (1 - a) x (surface or sky) + C, with a the cloud's opacity and C its premultiplied light
(`cloudOverPixel`). C already holds the atmosphere out to the cloud, and past the range the fog
(S_g, T_g) over [R, d], with d the cloud's mean depth (`cloudDepth`'s y). With d' = min(d, R, t):

```
S_n(R or t)  becomes  (1 - a) * S_n(R or t) + a * S_n(d')       the cloud covers the air behind it
cloud inside the range  : T_n(d') * (C - a * S_f(d')) / T_f(d')
cloud past the range    : T_n(R) * ( (C - a * (S_g + T_g * S_f(R))) / T_f(R) + a * S_g )
```

The share (1 - a) of the surface or the sky keeps the rule above. So each stretch of air and fog dims
the cloud once, and the cloud hides what is behind it. In a medium with one constant source this is
the exact integral, and it is continuous across the range and from hit to miss. The lamp glow is not
split: it carries the cloud layer's extinction itself (4.2.1).

The whole cloud stands at its mean depth. exp is convex, so a deep cloud keeps less light than the
integral over its depth: a thin or distant cloud loses nothing, an opaque bank around the camera in
fog of the same order (the Fog preset) keeps about 60 % of what the integral gives it. Two layers on
one ray share one mean. Where the render has no depth under a filtered sliver of opacity (mean 0) and where
the host passes none, C is dimmed over the whole near span and covers none of its in-scatter.

**Clouds over surfaces** (`aerialPerspectiveCloudSurfaceAir`, default on). The march's air light is a
share of the sky-view LUT along the ray: the open sky's, which the scene does not shadow and which
holds the whole Mie peak (`mieAnisotropy`, uncapped). A fog bank in front of a surface therefore drew
the sky's glow around the sun on whatever hid the sun: at `mieAnisotropy` 0.97 and a sun at 1 degree,
on a surface 300 m away, 880 cd/m^2 toward it against 4 cd/m^2 15 degrees beside it, in a bank of
230 cd/m^2. On a ray that ends on a surface (`cloudAirFromKm`) the march:

* holds no air light for cloud inside the range R: that air is the haze's, scene shadowed and with the
  capped lobe;
* for cloud at t past R holds S(t) - (1 - s) S(R), with S the march's air light and
  s = saturate(t / R - 1) (`cloudNearAirShare`). The composite's a * S_f(R) above takes the same factor
  s at the mean depth, and from 2 R on both are the sky pixels' rule, so a far cloud does not change
  where a silhouette crosses it;
* scales what it holds by the ratio of the air's light with the capped lobe to the one without
  (`cloudAirLightKeep`), 1 away from the sun and at a `mieAnisotropy` up to
  `aerialPerspectiveMieAnisotropyMax`.

Sky pixels, the dome LUT and the cloud's transmittance and depths are unchanged. Without the depth the
composite cannot know s and keeps taking a * S_f(R) out of cloud over a surface past the range.

**Clouds in the scene's shadow** (`aerialPerspectiveCloudSceneShadow`, default on). The march lights
each cloud sample by the key light through the cloud shadow maps and its own cloud, and by the sky,
the ground and the horizon by diffusion. None of that knows the host's walls and roofs, so a layer
around the camera (the Fog preset turns layer 2 into a ground fog bank: base -20 m, 220 m deep) was
sunlit inside a sealed room (the viewer's box room: up to 5/255 by day, HDR 2.8e-4 against 0.70
outside) and behind a building that hides the sun. Inside the range R the march now takes the haze's
own visibility, the one the integration lights the air and the height fog with, so a wall shadows the
fog bank and the height fog alike:

* the key light's term (all its octaves) is scaled by the sun visibility (lighting volume, A), and the
  diffuse streams (sky, ground, horizon) by the sky visibility (aux volume, R), both at the sample's
  point in the grid. A ray from the camera projects to one screen point, so the march finds the ray's
  UV and its forward distance per km once (`cloudSceneVisibilityBeginRay`), and each lit sample reads
  one tap of each volume (`cloudSceneVisibility`). The sun visibility is read at the ray's own column,
  interpolated in depth only, as the integration reads it (shafts keep their edges); the sky visibility
  bilinearly across columns, the counterpart of the integration's box filter;
* the volumes are this frame's: `dispatchPostDepth` runs `dispatchAerialPerspectiveNear` (tile depth,
  lighting, its barrier, filter, integration) and then, after its own barrier, the cloud pass, which
  binds the latest lighting and aux volumes (`m_apHistoryIndex`) at its slots 3 and 4. The filter's
  copy of the aux volume differs only in B, which the march does not read. No reprojection is needed;
* past R, without a TLAS, with Scene Shadows off, with the near field off or not run this frame, and in
  the secondary-ray cloud LUT and the reference path tracer, nothing changes: the renderer leaves
  `AP_CLOUD_SCENE_SHADOW` off the cloud pass's arguments and binds a 1x1x1 stand-in (all 1). Past R the
  haze is unshadowed too, so the two agree on both sides of the range;
* the lighting LOD reuses the last lit sample's light only on the same side of R; a sample across it
  is lit anew, so shadow inside the range never carries past it or the open light back in;
* the transmittance, the entry and the mean depth never depend on it (the extinction test).

Approximations: the samples the LOD reuses take the last lit sample's visibility, so a shadow edge
along the ray moves by up to one lit step in the dim part of the march; the multiply scattered octaves
are cut by the same visibility as the single scattering, so in thick fog a wall's shadow is a little
too sharp and dark at its edge (light scattered in from the sunlit fog beside it is not counted); the
sky visibility is per froxel, not per sample; and the lamp glow in clouds, the lightning flash and the
disk aureole (sky rays only) are not scene shadowed by it. The host needs no new bindings.

**Camera in another medium.** Every line above assumes the camera ray starts in air. With the
camera under water the first part of every ray is water: its extinction and in-scatter belong to
the host's medium, and the scene-visibility rays (`OBJECT_MASK_OPAQUE`) pass through the water
surface, so the froxels see the open sky and the composite would add a full, bright air column in
front of a dark underwater view (reported in a game: the whole view washed blue-white).
The host must skip `numosApplyAerialPerspective` while its camera is submerged. Clipping the air to
the part past the water surface is not done: the composite knows neither where the ray leaves the
water nor its refracted direction, and anything seen through the surface from below is already
attenuated by the water column in front of it.

### 4.5 Cloud-shadow hook

`apCloudSunTransmittance(worldPos)` is the only place either volume asks about clouds. Today it
reads the camera-centered D_sun grid (`sampleCloudGroundShadow_OptionB_explicit`) inside the grid's
valid half extent and fades to a coverage-based mean past it, because the grid wraps every 12 km
while the de-tiled cloud field does not. A proper sun-space cloud shadow map (a 2D optical-depth
map covering ~100 km) would drop in here unchanged.

### 4.6 Local lights: host interface

* **Built in.** `FrameInputs::localLights` (unchanged struct). The CPU ranks and frustum-culls
  them, a cull pass bins them into clusters of 8 x 8 froxels x 1 slice, the lighting pass samples
  one per froxel per frame by RIS with one shadow ray. This is Remix's structure (RIS + one NEE
  ray per froxel + temporal accumulation) without its reservoir passes: the froxel history is the
  temporal reuse, and the cluster bound replaces the 32 global candidates. Per-light
  `volumetricRadianceScale` is the host's to apply to `LocalLight::radiance`, as before.
* **Host injection.** With `FrameInputs::hostLocalLightInjection`, NUMOS publishes
  `FrameOutputs::aerialPerspectiveLightInjection`, a 3D RGBA16F texture laid out exactly like the
  froxel grid. The host writes, at any point in frame N, the phase-weighted incident local-light
  radiance per unit scattering coefficient at froxel centers (`numosFroxelCenterWorld` gives the
  position, `numosFroxelViewDirection` the direction to weight the phase for), e.g. from Remix's
  own Volume ReSTIR passes. NUMOS reads it in frame N+1 through its reprojection, so it takes the
  same temporal path as the built-in samples. Remix can therefore keep its light sampling and
  visibility exactly as is and hand NUMOS the result.

### 4.7 Path tracer API (`numos_host.slangh`)

* `numosApplyAerialPerspective(...)`: the composite rule above, for primary hits and misses. It is
  `numosEvaluateAir` (everything that depends only on the pixel's ray, distance and cloud: near field,
  lamp glow, fog, far field, returned as a `NumosAirComposite`) followed by `numosApplyAir` (laying
  that over a radiance, with the host's throughput, volumetrics attenuation and cloud layer), then the
  debug view. A host that composites several layers of one pixel evaluates once and applies per
  layer. For the cloud rule both take the cloud's mean depth as an optional last argument
  (`cloudMeanDepthKm = cloudDepth.Load(int3(pixel, 0)).y`, beside `cloudOpacity` in `numosEvaluateAir`).
* `numosAerialPerspectiveAlongRay(dirWorld, distanceWorld, ...)`: far LUT + fog for any direction
  from the camera, returning in-scatter and RGB transmittance. For reflections and other secondary
  rays whose origin is near the camera, and for clouds.
* `numosAirSegment(originWorld, dirWorld, length, ...)`: in-scatter and transmittance of an
  arbitrary segment, marched through the near lighting volume where the segment is inside the
  frustum (scene-shadowed sun, sky visibility, local lights) and analytically unshadowed outside it.
  This is what makes the air a participating medium for secondary rays; Remix currently gives
  those rays extinction only.
* `numosAirMedium(worldPos)`: sigma_s / sigma_t at a point, for hosts with their own integrator.

The passes get the key light (the sun, or at night the moon that lights the clouds) in the sun's slot
of their arguments; `FrameOutputs::args`, which a host passes here, has the real sun. So whatever the
host evaluates of the haze's lighting (`numosFarFogRadiance`, hence the fog beyond the range, in front
of clouds and in `numosAerialPerspectiveAlongRay`; `numosAirSegment`, whose sun visibility and cloud
shadow map belong to the key light) makes the same substitution first (`apKeyLightArgs`,
`aerialPerspectiveHostKeyLight`, default on). The lamp glow's phase follows the direction to each
lamp and the debug views read what is already lit, so neither needs it.

### 4.8 Cloud march integration point

`evalAerialPerspectiveFar(dirYUp, tKm, args, farScatter, farTransmittance, sampler, out T)` in
`lib/aerial_perspective.slangh` returns the air in-scatter and RGB transmittance between the eye
and a point `tKm` (km) along a Y-up view ray, cloud-shadowed. The march in the main checkout
(`cloudAerialPerspective` in `cloud_march_common.slangh`) currently builds the same pair from a
transmittance-LUT ratio and a share of the sky-view radiance with its in-scatter held at zero; it
should instead call this once per sample (one trilinear tap on each of the two far textures), with
the two textures bound to the cloud pass. That gives clouds wavelength-correct, cloud-shadowed AP
out to 400 km.

### 4.9 Debug view

`rtx.atmosphere.aerialPerspectiveDebugView` (Haze Debug View) replaces each pixel in
the composite with one quantity of the air in front of it. It is a measuring tool for the case
where the haze glows in a sealed, unlit interior (reported in game interiors): turning the haze off removes
the glow, a sun below -10 degrees removes it, Scene Shadows, a 50 km froxel range and the history
length change nothing.

**Reading it.** The composite runs before the host's exposure and tonemap, so the debug color is
written as physical radiance and the host still exposes it. Every view therefore draws its scale as a
strip along the bottom 4 % of the screen, under the same exposure and tonemap: read a pixel by
matching it to the strip, never by how bright it looks. Auto exposure may stay on.

| Value | View | Shows |
| --- | --- | --- |
| 0 | Off | |
| 1 | Sun Visibility | Sun visibility (scene only) of the froxel at the pixel's own forward depth, clamped to the near range; sky pixels show the grid's last slice. Gray, white = sees the sun. |
| 2 | Sky Visibility | Sky visibility, same place. |
| 3 | Haze Brightness | Luminance the composite adds at the pixel (`airInScatter`: near-field in-scatter including the per-pixel lamp glow, and past the near range the fog and far field; on a sky pixel the near field and the fog only, since the sky carries the far air), in absolute cd/m^2: pre-exposure removed, times `FrameOutputs::luxPerUnit`. False color, one color per power of ten: 1e-4 dark blue, 1e-3 blue, 1e-2 cyan, 0.1 green, 1 yellow, 10 orange, 100 red, 1e3 magenta, 1e4 white; a dark line at every power of ten; black below 1e-4. |
| 4 | No Sun or Sky Light | The normal image, with the near field integrated as if every froxel's sun and sky visibility were 0. Local lights, host injection, the per-pixel glow and everything past the near range are untouched. Only the near-field integration changes (`numosAirSegment` for secondary rays does not). |
| 5 | Haze Transmittance | RGB transmittance the composite applies to the surface (or to the sky beyond the near field). White = clear. |
| 6, 7 | Sun / Sky Visibility (2 m) | As 1 and 2, at a fixed 2 NUMOS meters from the camera: `rtx.atmosphere.unitsPerMeter` x `worldScale` x 2 world units, so where the configured units per meter is below the game's own it is nearer than 2 real meters. |
| 8 | Haze Brightness, No Sun or Sky | 3 and 4 together: the false color of what is left once sun and sky are cut. |
| 9 | Surface Clamp | At the pixel's depth: the share of the froxel's samples that the depth clamp moved in front of the surface (4.2.2), a temporal average. White = all of them. Expected: gray to white on every surface, black in open air. Black on a wall means the clamp never fires there: the host's depth is missing or deeper than the grid. |
| 10 | Surface Guard | The same for the camera-ray guard: the share that geometry in front of the depth limit pulled further forward, i.e. the host's depth lay behind the mesh (a displaced surface's relief point, PSR, glass). Nonzero on displaced walls is expected and harmless; it shows the guard doing its job. |

In the visibility views a value above 0 but below 0.1 is drawn in red, stretched ten times (0.1 +
9 v), so "almost none" cannot pass for none; the strip's first cell is that red ramp.

**Which depth.** Views 1 and 2 sample at the pixel's own depth because that works at any depth and
is where a leak would sit if froxel samples near a surface reached behind it. That was the sealed
room glow (4.2.2, fixed 2026-10-16); since then those samples stay in front of the surface and the
read stops at the slice holding it. Views 6 and 7 sample the air 2 m in front of the camera, away
from any surface (on a pixel whose surface is nearer than 2 m, the slice holding that surface).
Black in 6 and 7 with light in 1 and 2 points at the surfaces; light in both points at the air of
the room itself.

**Precision.** The aux volume is RGBA16F since 2026-10-16 (it was RGBA8), so the sun visibility copy
in views 1 and 6 and the sky visibility in views 2 and 7 are what the integration uses, down to
about 1e-4 (16-bit float, values below 6e-5 are denormal). The near-field in-scatter is RGBA16F; at
a radiance scale of 1, values below a few thousandths of a cd/m^2 may be quantized away.

**A dark sealed room.** The expected reading is black in 1, 2, 6, 7 and 3, white in 5. Before
2026-10-16, in a game interior: 1 white on the near walls in froxel-shaped steps, 2 at 0.4-0.6 on every
wall, 3 at 1e-2 to 0.1 cd/m^2 on the walls, 7 with scattered single red or white squares (the 8-bit
history stuck above 0). After the surface clamp and the 16-bit aux: 1 and 2 black on the walls, the
squares in 7 gone, 3 black on the walls (or only what the local lights add). A wall that still
shows light in 1 or 2 means the visibility rays from just in front of it escape: geometry missing
from `OBJECT_MASK_OPAQUE` in the TLAS, or a gap. The first in-game test of the clamp alone
still showed 1 white on the near walls and 2 lit on most walls: the relief depth case that the
camera-ray guard handles (4.2.2). Check 9 (gray to white on every wall: the clamp acts) and 10
(lit on displaced walls: the depth lay behind the mesh).

* 3 shows the glow's absolute luminance. Compare it with the room's own surfaces (measured with the host's luminance meter, if it has one).
  A glow far below them that still looks bright means the exposure is amplifying a small but real
  in-scatter; then the question is where that light comes from.
* 8 black while 3 is not: all of it arrives through the sun and sky terms. Then 1, 2, 6 and 7 say
  where: light at the surfaces only (1, 2) points at samples behind the walls; light in the air (6,
  7) points at the visibility rays escaping (geometry missing from `OBJECT_MASK_OPAQUE` in the TLAS,
  gaps). A faint red in 2 or 7 that never goes away was the signature of the 8-bit history stuck
  above 0 (an 8-bit value v blended toward 0 with weight w rounds back to itself while
  255 v w < 0.5); with the 16-bit aux it should no longer appear.
* 8 still lit: the light does not come through sun or sky. Turn Local Lights off; if the glow then
  goes, it is the lamp path (RIS in the froxels, the per-pixel glow, or host injection).
* 4 is the same test on the normal image, for checking that the glow itself goes.
* 5 well below white indoors would mean the medium is far denser than intended (the fog settings or
  World Scale), which raises every in-scatter term with it.
* Boiling with 1, 2, 6, 7 black everywhere cannot come from the sun and sky; with gray speckle in
  them, it is the visibility estimate's noise.

### 4.10 Tests without a GPU

With a slangc at configure time (`NUMOS_SLANGC`, or `git config numos.slangc`) and MSVC, CMake also
builds `numos_shader_math`: slangc compiles the transmittance, multiscattering and sky-view bakes and
`tests/shaders/shader_math.comp.slang` to C++, and the test runs them on the arguments the renderer
uploads for the Fog preset. It checks, among others, that extinction never depends on light: the
closed-form transmittance, the integration's, the fog bank's march (transmittance and entry, which
the early exit and the empty-pixel skip read) and the composite's three branches are the same at
noon, in twilight, on a moonless night, under a moon and with no light at all.
It composites clouds in a medium with one constant source against the closed-form integral (inside,
across and past the range, on hits and misses) and the Fog preset's bank against its march. It marches
that bank at sunset in front of surfaces around the sun's direction, where no glow may be left, and a
deck past the range, which has to look the same over a far surface as on the sky. With the scene
visibility read on, the bank in front of a surface 100 m away by day gets no light at all where the
visibility is 0 (a sealed room), less with no sun or no sky, its old light (to rounding) at visibility 1 and,
past the range, bit for bit its light with the read off; its transmittance and entry never change.
`numos_shader_math --report` prints the fog's luminance against its sky's over sun elevations, and
those comparisons.

## 5. Costs (reasoned, not measured)

At a 1920 x 1080 render resolution with the defaults (240 x 135 x 96 near, 128 x 64 x 48 far):

| Pass | Threads | Per thread | Rays / frame |
| --- | --- | --- | --- |
| light cull | 30 x 17 x 96 clusters, only with lights | light list scan | 0 |
| froxel lighting | 3.11 M | 1 depth texel + 3 tile depth texels, reprojection + 2 history taps, a luminance CDF pick over <= 16 lights; hidden froxels only the depth texel and 2 history taps | 1 environment ray per visible froxel (2 in a penumbra, up to 2 more to confirm a contradiction), + 1 per lit froxel; none for hidden froxels |
| froxel filter (lights in view, shadows on) | 3.11 M | 9 aux taps at radius 1 (25 at 2) | 0 |
| tile depth | 32.4 K columns | its tile's depth texels (64) | 0 |
| hidden depth (skip on) | 32.4 K columns | 9 tile depth texels (25 with the local-light filter at radius 1) | 0 |
| froxel integrate | 32.4 K columns | 1 + 8 tile depth texels, 96 slices x (2 LUT taps + 1 D_sun tap + fog + 9 sky taps) | 0 |
| far LUT | 8.2 K | 96 sub-steps x (2 LUT taps + 1 D_sun tap) | 0 |
| cloud march (scene shadow on) | per marched ray | one 3x3 and one 4x4 transform per ray; per lit sample inside R one log and 2 trilinear taps (lighting A at the column, aux R bilinear); at most one extra lit sample per crossing of R | 0 |
| composite | per pixel | 2 near taps (4 near and 4 tile depth taps depth-aware) + 2-4 far taps + analytic fog + 8 taps per light in the pixel's tile; under cloud inside the range once more the near taps + 2 far taps + the closed-form transmittance, under cloud past it one fog column (the cloud march: one transmittance tap per cloudy ray that ends on a surface) | 0 |

Rays per frame: at most ~3.1 M outdoors plus one per froxel that has a light in its cluster,
fewer indoors, where the froxels past the first walls are skipped, against Remix's ~2.3 M (plus its
four ReSTIR passes, which this design does not have) and the old AP's up to ~14 M. Penumbra froxels
add a second environment ray; silhouette froxels whose sample landed on a nearer object trace none.
Medium evaluations: ~3.9 M against the old AP's ~7 M. Memory ~156 MB (section 4.2, "Formats")
against Remix's ~60 MB and the old AP's ~36 MB; the difference is the history pair and the
injection volume the old AP did not have. The two knobs that scale all of it are the froxel size
(cost ~ 1/size^2) and the slice count (linear). At 64 slices the grid is exactly Remix's default
froxel count and memory drops to ~106 MB.

## 6. Migration

Deleted: `aerial_perspective_lut.comp.slang` and its six variants, `aerial_perspective_camera.slangh`,
`aerial_perspective_lut_binding_indices.h`, the march interfaces and slice helpers at the end of
`atmosphere_common.slangh`, the near fade, the visibility interleave/scan machinery, and these
settings (kept as deprecated keys, migrated where a replacement exists):

| Old key | New |
| --- | --- |
| `aerialPerspectiveLocalLightUnitsPerMeter` | `aerialPerspectiveFroxelUnitsPerMeter` (value moved); since 2026-10-11 both `worldScale` |
| `aerialPerspectiveDepthRangeMeters`, `aerialPerspectiveLutResolution`, `aerialPerspectiveLutDepthSlices` | `aerialPerspectiveFroxelRangeMeters`, `...FroxelSizePixels`, `...FroxelDepthSlices` (different meaning; ignored with a notice) |
| `aerialPerspectiveNearFadeStartMeters`, `...NearFadeEndMeters` | none: the near grid has no halo to hide |
| `aerialPerspectiveSceneShadowRangeMeters`, `aerialPerspectiveLocalLightShadowRangeMeters` | the froxel range |
| `aerialPerspectiveSeparateVisibility`, `...VisibilityUpdatePeriod`, `...VisibilityPerSlice`, `...IntegrateScan` | none |
| `aerialPerspectiveSceneShadowDebug` | `aerialPerspectiveDebugView` (section 4.9; different values, not migrated) |

Kept: `aerialPerspective`, `aerialPerspectiveMieAnisotropyMax` (and, until 2026-10-11,
`aerialPerspectiveWorldCompression` and `aerialPerspectiveFroxelUnitsPerMeter`, now `worldScale`),
`aerialPerspectiveSceneShadow`, the local-light switches (`...LocalLights`, `...LocalLightIntensity`,
`...LocalLightShadows`, `...LocalLightWindow`, `...LocalLightMaxCount`, `...LocalLightCutoff`),
`cloudAerialInScatterStrength`. New: `aerialPerspectiveFroxelSizePixels`,
`aerialPerspectiveFroxelDepthSlices`, `aerialPerspectiveFroxelRangeMeters`,
`aerialPerspectiveHistoryFrames`, `fogVisibilityMeters`,
`fogHeightFalloffMeters`, `fogBaseHeightMeters`, `fogAlbedo`, `fogAnisotropy`.

Host changes: `FrameOutputs::aerialPerspectiveLut/LocalLut` become `apNearScatter`,
`apNearTransmittance`, `apFarScatter`, `apFarTransmittance`, plus `apFroxelLighting` (radiance
cache) and `aerialPerspectiveLightInjection`; `numosApplyAerialPerspective` takes those. Remix
should turn `rtx.volumetrics.enable` off when NUMOS AP is on (or pass its froxel range as
`volumetricsHandoffWorldUnits`, which is still honoured: the near volume then starts there).

## 7. Open questions

* Cloud shadows in the far field are only exact within the D_sun grid (~6 km); a sun-space cloud
  shadow map is the real fix and belongs with the cloud work.
* Remix's `volumetricRadianceScale` and fog presets need a mapping in the Remix adapter.
* Local lights in the radiance cache are phase-weighted for the camera's view direction; secondary
  consumers get that value, which is exact only for nearly isotropic fog.
* Moonlight is not in either volume (as before).
