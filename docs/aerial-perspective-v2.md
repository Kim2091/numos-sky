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
  scale height `fogHeightFalloffMeters`, base `fogBaseHeightMeters`, albedo `fogAlbedo` times the
  per-channel `fogTint` (gray extinction, colored scattering), HG `fogAnisotropy`.
  `fogMultipleScattering` adds the fog's higher scattering orders as a gain g on its isotropic sun and
  sky light (Renderer::getAtmosphereArgs): deep in the fog the total leaves like the diffuse reflectance of
  a semi-infinite isotropic medium of albedo w, R = (1 - s) / (1 + s) with s = sqrt(1 - w), so
  g = 4 R / w - 1 (about 1.1 at w = 0.85, 1.65 at 0.95), times 1 - exp(-tau) for a layer of vertical
  optical depth tau. It is energy-bounded: a thick layer never glows brighter than that reflectance. Distances in the same haze km. This is what Remix's homogeneous fog presets map
  onto (a very large H is homogeneous fog).
* **Clear zone** (`fogNearFadeMeters`, default 40 m): the fog's density is multiplied by a
  smoothstep from 0 at the camera to 1 at that distance, so the player's surroundings stay
  readable in thick fog. The in-scatter (every medium sample) and the closed-form transmittance the
  composite applies use the same ramp; the transmittance integrates it with three Gauss-Legendre
  taps inside the zone and in closed form past it.
* Local-light glow also uses haze km. The haze, the fog and the glow share one scale,
  `rtx.atmosphere.hazeWorldScale` (default 1, the game's measured size); the clouds use
  `rtx.atmosphere.worldScale`. With the haze on World Scale, a World Scale below 1 hazed the game's
  terrain as if it were 1 / World Scale times as far away while the clouds over it were not.

### 4.2 Near field: froxel grid

* **Resolution.** X = ceil(renderWidth / `aerialPerspectiveFroxelSizePixels`), Y likewise (with
  `aerialPerspectiveFroxelMaxColumns`, the size grows until X fits under the cap); default
  8 px, i.e. 240 x 135 at a 1080p render resolution, the same XY as Remix's default grid.
  Z = `aerialPerspectiveFroxelDepthSlices`, default 96.
* **Range.** `aerialPerspectiveFroxelRangeMeters`, default 1000 m (Remix: 20 m). That is where scene
  shadows and local lights live; past it the far field takes over.
* **Slice distribution.** Linear near the camera, exponential far:
  `z(w) = d0 * ((1 + R / d0)^w - 1)`, `d0 = R / 500` (2 m at the default range; or
  `aerialPerspectiveFroxelLinearDepthMeters`), z = forward view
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
  * **Haze v3** (`hazeMode` 1 and 2) runs this pass too while Scene Shadows is on and the host has a
    TLAS (`ApLightingArgs::sunOnly`): the tile depth (and the hidden depth), then the lighting pass
    with the sun ray every frame, the sky ray on alternate frames (`ApLightingArgs::skyWithSun`, below)
    and no local lights unless Local Light Shadows traces them (below). The v3 lit medium
    (`haze_v3_lit_medium`, binding `HAZE_LIT_SUN_VISIBILITY`) multiplies the sun's beam and its
    diffused light by the froxel's sun visibility, the top percent stretched to 1 so open air stays
    exactly unshadowed. The integration and the composite are v3's own. The history key
    holds the haze mode, so legacy never inherits v3's untraced sky visibility. Until 2026-12-10 v3's
    near field ignored the scene entirely: a low sun behind trees or a cliff lit the air in front of
    them like open air (a sun glow over shadowed foliage, no shafts).
    Past the froxel range v3 also traces the sun for its far field (`haze_v3_far_sun`, after the v3
    passes): per froxel column, 16 sun rays from points spread evenly in log forward distance between
    the range and 32 times it, along the ray of the column's deepest pixel and kept in front of its
    surface, so every point is air the camera sees. A column whose deepest surface lies within the
    range traces nothing. The volume (`FrameOutputs::hazeFarSun`, `AtmosphereArgs::hazeFarSunShadow`)
    holds each sample's visibility and the running mean before it; the composite
    (`hazeFarSunVisibility`) takes the mean between the range and a surface pixel's depth from the
    3x3 columns around it whose deepest surface lies within 25 % of that depth (the column nearest
    in depth when none does), so a ridge's pixels never take the sunlit air above it from the sky's
    columns. It scales the far fog's sun beam and diffused light (`hazeFarFog`'s `sceneSun`) and
    the sun's share of the far air (`apFarAirVisibility`); sky pixels, clouds and a visibility of 1
    are unchanged. Until 2026-12-10 a low sun behind a ridge more than the range away lit the air in
    front of its shaded face at full strength, and v3's uncapped forward lobe drew it as a glow over
    the mountain. Legacy keeps its own answer for that air (`aerialPerspectiveFarCarryVisibility`,
    and its forward lobe capped at `aerialPerspectiveMieAnisotropyMax`).
    With Local Light Shadows (`aerialPerspectiveLocalLightShadows`, on by default), local lights in the
    view (`apLocalLightCount` > 0) and a TLAS, v3 runs the same tile depth and lighting pass for its lamps
    too, with or without Scene Shadows: one light of the froxel's cluster picked by its unshadowed
    luminance and one shadow ray toward it, exactly as legacy, into aux B (the luminance-weighted share
    of the cluster's light that reaches the froxel). The local-light visibility filter
    (`aerialPerspectiveLocalLightFilterRadius`) then runs as for legacy. The v3 lit medium (binding
    `HAZE_LIT_LOCAL_VISIBILITY`) multiplies the cluster's closed-form local in-scatter by the filtered
    B, and the composite's per-pixel glow (`hazeGlow`) multiplies each light's glow by B where the ray
    passes closest to the light (legacy's `apLocalLightAirlight` reads B per tap; one read per light
    keeps `composite_sky_provider_haze_check` from compiling 16 s longer) (`FrameOutputs::apFroxelAux`, flag `AtmosphereArgs::hazeLocalShadow`;
    `numosApplyHaze` takes the aux volume in its full overload). The RGB local in-scatter that the
    lighting pass still writes is legacy's and v3 never reads it. The host's light injection stays off
    under v3. One visibility per froxel for the whole cluster is exact when the lights' shares in v3's
    closed form match the luminance weights of the pick; legacy makes the same approximation. Until
    2026-12-11 v3 lit the haze with its lamps unshadowed: a lamp behind a wall glowed in the air on the
    other side, and doorways cast no light shafts. Without the option, without lamps or without a TLAS
    v3's local light is unshadowed, as before.
    **Sky visibility under v3** (2026-12-11). With Scene Shadows and a TLAS, and unless the host says the
    space is sealed, v3 traces the sky ray too (`skyWithSun`: on the frames the sun's parity leaves free,
    4 stratified rays for a fresh froxel, as legacy) into aux R. The lit medium scales the whole sky term of
    the froxel (`hazeScaleSky`: the sky's up and down radiance and the top and ground flux that light the
    fog) by R, the top percent stretched to 1 so open air is bit-identical to an untraced frame
    (`AtmosphereArgs::hazeSkyShadow`). Until then v3 lit the air of a room, a cave or a street canyon with
    the full sky dome, which read as a fog-coloured veil indoors. Estimated cost: half a ray per froxel per
    frame on top of the sun's, plus 4 for each fresh froxel.
    **Edge-aware visibility filter.** The froxel filter (`aerial_perspective_froxel_filter`) blurs aux R
    (radius `aerialPerspectiveSkyFilterRadius`) and B (radius `aerialPerspectiveLocalLightFilterRadius`)
    with separate tents. With `aerialPerspectiveEdgeAwareFilter` (on by default) a neighbour column is
    dropped when its nearest surface, or the nearest surface of the column halfway to it, lies in front
    of the froxel's slice: a wall between a lit and an unlit space no longer blurs the lit side's
    visibility into the dark side (fog showing through thin geometry). The tile depth pass therefore
    writes two channels (`apTileSurfaceRange`: x the deepest surface of the tile, y the nearest), and the
    filter reads y. Every other reader takes x as before.
    **Interiors.** `FrameInputs::interior` picks the indoor medium only: an even fog
    (`hazeInteriorFogVisibilityMeters`, or the host's fog), no atmosphere, no far field, no fog diffusion
    and no rolling fog (`AtmosphereArgs::hazeInterior`). It no longer takes the sun and the sky away: both
    FO4 and FNV show the sky through windows in interior cells, and the traced sun and sky visibility keep
    their light where it comes in. Light columns toward the sun and the sky cross no interior fog. The
    sun and the sky leave the haze only with `FrameInputs::sealed` (a host that verified the space has
    no openings), or when nothing can measure their visibility (no TLAS, or Scene Shadows off), which
    keeps the old interior answer (`AtmosphereArgs::hazeSealed`). The far field stays off indoors: it
    holds the exterior air, and an even interior fog out to infinity would turn the window sky into
    fog colour. `hazeInteriorAmbient` stays an opt-in.
    **Host fog.** `FrameInputs::hostFogVisibilityWorldUnits` and `hostFogColor` carry a fog the host's
    game draws (Remix: the D3D9 fixed-function fog, `rtx.numos.gameFogInHaze`). v3's fog at its base is
    the denser of the configured fog and this one (`applyHostFog`), outdoors and indoors, and the tint
    follows the host's colour in proportion to its share. The distance converts with the haze's scale.
    **Reflections.** A PSR reflection's reflected segment (`numosHazeSegment` with a visibility pair)
    lights its fog with the sun and sky visibility of the froxel at the reflecting surface
    (`numosHazeSurfaceVisibility`, aux A and R), so a reflection indoors does not glow with daylight
    the room does not get.
    **Near-half rule** (`hazeNearLookup`). A surface's slice is read bilinearly from four columns, and a
    neighbour column past the edge of a wall or a window frame carries the lit air behind the surface
    into that slice: a rim of fog along edges next to openings. Where the surface lies in the first
    quarter of its slice the lookup takes the previous slice's source over the partial slice instead
    (one more fetch), blended back to the slice's own over the middle half. A 1-D model with a 20 times
    brighter space behind the opening (deploy notes, `near_half_model.py`) puts the rim at +6 to +31 %
    of the true in-scatter without the rule, 0 % for surfaces in the slice's first quarter with it, and
    unchanged (+1 to +25 %) for surfaces in its second half. Removing that rest needs the neighbour
    columns' own depths (more fetches) and is not done.
    The stretch is limited to `kHazeExtendLimit` (4) times the two lengths' ratio. In a clear gap of the
    rolling fog the previous slice's optical depth is only rounding, in one channel before the others, and
    the ratio ran up to 1e4: one-frame red, green and blue blobs on walls. Past the limit all channels fall
    back together to the slice's own source.
    **Gaps and local volumes** (2026-12-16). Moving in and out of rolling-fog gaps and local fog volumes
    (`HazeFogVolume`) showed three faults, now fixed:
    * The integration stored the optical-depth residual before its clamp. Where a gap or a clearing volume
      took more than the mean profile holds (the excess is read at one point, the profile integrated
      exactly), the deficit stayed in the residual. The fog bank behind the gap then lost its front, and the
      composite's lookup found tau below 0: a transmittance above 1 that brightened the scene behind the
      gap. The residual now stops where tauEnd stops, at the smallest amount any channel needs (that slice's
      tauEnd is unchanged), and `hazeNearLookup` and the glow clamp tau at 0.
    * The lit medium took the volumes at one point, the slice's middle, so a volume's edge flipped a whole
      slice in one frame as walking carried the slices through it. It now averages them over the slice's
      depth, up to the surface when it lies inside (`hazeVolumeMixMean`, 4 samples, taken together for each
      volume). It visits only the volumes the block's mask names (docs/DESIGN.md, Local fog volumes). (The
      rolling fog already took its mean over the depth, `hazeRollFroxelFactor`.)
    * The per-pixel lamp glow ignored the volumes, so a lamp inside a clearing volume kept a halo the
      froxels around it lacked. It now takes them at the glow's closest approach to the lamp (`hazeGlowWith`,
      `IHazeVolumes`) where the host binds `FrameOutputs::hazeVolumes` and `FrameOutputs::hazeVolumeMask` (the
      `numosApplyHaze` overload that takes them): the mask of the block that point lies in says which volumes to
      ask, as in the lit medium. The overloads without them leave the glow as it was.
    **Cost and outlines** (2026-12-16).
    * The composite runs `numosApplyHaze` once per haze layer: the main one, the PSR primary and secondary,
      the alpha-blended surface, and a second copy of each for the sky layer when the host tracks it. The
      per-pixel glow depends only on the pixel's ray and where it ends. So a layer of the same pixel that ends
      at the same distance reuses the last glow (`s_numosGlow*`): the sky layer always, and the PSR layers
      that end at the reflecting surface. The result is identical, and the glow work per pixel falls to
      about half with the sky layer, and to a third or less at reflections.
    * The sky layer no longer runs `numosApplyHaze` at all (2026-12-25). Only the last, cheap step depends on the
      radiance, so the host lays the haze of the layer it belongs to over it (`numosApplySameHaze`). The cloud
      composite is split the same way: `numosEvaluateCloud` once, `numosLayCloud` for each radiance;
      `numosApplyCloudComposite` still does both for one. A host whose reflected path ends at the reflecting surface
      can add it to the main layer with its throughput instead of giving it a layer of its own: laying the haze is
      linear in both. The haze is then evaluated once per pixel on land instead of twice, and twice on water
      instead of four to six times.
    * Hidden froxels (`aerialPerspectiveSkipHiddenFroxels`, on by default) now skip the lit medium too
      (`AtmosphereArgs::hazeSkipHidden`, with the hidden depth bound to the lit medium and the integration).
      A froxel past the hidden depth is not lit. The integration carries the last visible slice's source and
      excess past it, so a read past a surface still finds the air in front of that surface, not black or
      the bare mean profile. No pixel's own read, aux read or filter tap reaches those froxels.
    * Under v3 the froxel lighting pass computes only the local lights' visibility (aux B), not their RGB
      in-scatter, which nothing reads under v3 (`localVisibilityOnly`). The picked light's radiance is not
      evaluated twice, and without Local Light Shadows the local lights are skipped there altogether.
      Switching modes resets the history (the history key holds the mode).
    * `hazeSunRaysEveryFrame` (on by default) keeps v3's sun ray every frame. Off, with the sky traced, sun and
      sky alternate as in legacy, for about a third fewer rays. Sun shafts then converge half as fast outside
      their penumbra.
    * `hazeFarSunHalfRays` (off by default): `haze_v3_far_sun` traces one sun ray per pair of samples, from
      the pair's middle in log distance. That halves the pass's rays and gives coarser shadow steps in the
      far air. The pass still scans the tile for its deepest pixel: that pixel's own ray keeps every point in
      air the camera sees, and the column's centre ray at that depth could start behind nearer geometry.
    * Depth-aware columns (`hazeColumnTaps`). With the columns' deepest surfaces (the full `numosApplyHaze`
      overload takes `FrameOutputs::apTileDepth`), the lookup leaves out a column whose surfaces all lie
      more than `aerialPerspectiveUpsampleDepthTolerance` in front of the pixel, as the legacy near field
      does. Such a column's froxels at the pixel's depth took their sun and sky visibility from samples moved
      in front of its surfaces, so the air in front of posts and roof edges bled one column onto shafts and
      sky. Where every column covers the pixel, the read stays one bilinear tap. With the nearest surfaces too
      (`FrameOutputs::apTileDepth` as `Texture2D<float2>`), a column that lies wholly behind the pixel is left
      out as well, so the light behind a post does not bleed onto it. Both tests end at the froxel range, as the
      pixel's own distance does (2026-12-24). Before, a sky pixel counted the sky's own columns as behind it: next
      to an outline it kept the outline's column alone, a flat band one froxel wide along the horizon.
    * `hazeNearJitter` (0 by default, up to 0.5 froxel): dithers the lookup's screen position per pixel and
      frame (interleaved gradient noise) before the column weights. The upscaler then resolves the large
      froxels' bilinear steps along shafts and outlines. The depth-aware weights still apply, so the dither
      does not read across a nearer outline.
    * `aerialPerspectiveSunFilterRadius` (0 by default): the froxel filter also averages the sun visibility
      (aux A), edge-aware like the sky's, and the lit medium then reads it from that copy. This takes the
      stair steps off shaft edges with large froxels, and the shafts get softer. The hidden depth's reach
      grows with it.
    **Fewer and cheaper froxels** (2026-12-20). Picture identical at the defaults (checked bit for bit in the
    viewer with `--occluders`, a TLAS test scene that runs the traced passes):
    * Rolling fog. `hazeRollWisps` tests its fade (the finest octave's `hazeOctaveKeep` at the footprint)
      before the three noise octaves and returns 0 where it is 0; the caller adds fade x turbulence x that to
      1, which is 1 for +0 and -0 alike. `hazeRollFactor` returns 1 there without banks before it touches the
      noise cells, and `hazeRollFroxelFactor` skips the per-tap medium and noise for the whole slice when
      every tap would be 1 (no banks, footprint at least 0.25025 features: 0.1 % past the fade's end, so the
      test holds whatever rounding the two places compile to), adding 1 per tap so the sum and division are
      unchanged. With 4 px froxels the wisps are gone past about 125 m (about a third of the slices), with 8 px
      on nearly half. `hazeRollSkipThinFog` (off by default, not bit-identical) also gives the even fog to a
      slice whose fog extinction at its middle is under 2^-11 (a half float's step next to 1) of the whole
      medium's: there the rolling fog only ever changed the 16-bit volumes by rounding. In the viewer it is
      identical in the Clear, Haze and Fog presets and only acts where the fog is all but gone.
    * Volume layout. Under v3 (outside debug views 9 and 10) the lighting pass keeps the sun's visibility
      history in aux A, which always held the same value as the lighting volume's A, and writes no lighting
      volume (`ApLightingArgs::packedVisibility`). So v3 allocates neither the lighting pair nor legacy's near
      scatter (v3's composite reads its own integrated volume) nor the host light injection (v3 forces
      `apHostLightInjection` to 0): `FrameOutputs::apFroxelLighting` and `apLightInjection` are 0 under v3.
      Sun, sky, age and local-light visibility stay in one RGBA16F pair (8-bit never converges, "Formats").
      The lit medium reads the sun from aux A (filtered or as traced). Debug views 9 and 10 put the surface
      clamp's share in aux A, so they keep the lighting pair; the history key holds the layout, so a switch
      between layouts or modes resets the history, and the volumes of the other layout are released.
      Near-field volumes per froxel under v3: 64 bytes before (near scatter, lighting pair, aux pair,
      injection, lit medium, integrated, RGBA16F each), 32 after (aux pair, lit medium, integrated): at a
      1080p render 4 px / 256 slices (33.2 M froxels) 2.0 GiB -> 1.0 GiB, at 6 px / 160 (9.2 M) 0.55 ->
      0.27 GiB. Legacy keeps its layout.
    * Grid options. `aerialPerspectiveFroxelLinearDepthMeters` (0 by default: range / 500, 2 m at 1 km) sets
      d0 of the slice mapping, `z(w) = d0 ((1 + R / d0)^w - 1)`. A larger d0 puts fewer slices right at the
      camera (at 256 slices and d0 = 2 m, 28 lie within 2 m) and spaces the rest more evenly: at 8 m, 160
      slices step 3.0 % per slice past 10 m against 2.46 % with 256 at 2 m. `aerialPerspectiveFroxelMaxColumns`
      (0 by default: no cap) caps the grid's columns: past it the froxels grow on screen in both directions, so
      the grid keeps its angular cell size at any render resolution (a 1440p render at 4 px is 640 x 360 x 256,
      59 M froxels, without a cap). The glow window follows the grown froxel size.

    **The sun's phase per pixel** (`hazeSunPhasePerPixel`, off by default, 2026-12-20). The lit medium takes
    one view direction per froxel column, so the sun's sharp single-scattering lobes (the air's Mie lobe, up to
    anisotropy 0.97, and the fog's droplet or HG lobe) were sampled once per column: looking at the sun the
    halo carried a pattern of concentric froxel squares, which shrank only with smaller froxels. With the option
    (and a host that sets `FrameInputs::hostReadsSunLobe`) the lit medium and the integrated volume are twice as
    deep (`args.hazeSunLobe`). Slices [0, n) hold everything but those two lobes. Slices [n, 2n) hold the two
    lobes' light without their phase (`hazeSunLobeSource`: the Mie part through the fog column, the fog part
    through the delta-scaled column with Fog Diffusion or its first scattering order without), and in A the Mie
    part's grey, integrated with the same optical depths. The lookup (`hazeNearLookupWith`, and
    `hazeIntegratedRead` for single-slice readers) multiplies them by the phase of the pixel's own ray: the Mie
    share's HG plus the rest's fog phase. Exact for each lobe alone; for a mix, exact where the two carry light of
    the same colour (both are the sun's beam times a grey-ish coefficient). A holds the Mie share, not the fog's:
    in fog the Mie lobe carries a few 1e-4 of the light, under a half float's step next to 1, while at the sun
    its phase is about 17000 times the fog's (a first version kept the fog's share and its rounding brightened
    the halo's core by 6 %). Rayleigh, the local volumes' lobe, the fog's higher orders and its diffused light
    keep the column's direction (broad phases); sky and local light are unchanged.
    Every read of the v3 integrated volume goes through `hazeIntegratedZ` / `hazeIntegratedLobeZ`
    (`hazeNearLookupWith`, `hazeGlowWith`, the reference pass). A host that samples `apNearScatter` itself
    (the Remix runtime's raster particles) must switch to `hazeIntegratedRead` before it sets the flag;
    without the flag the setting does nothing and the picture is bit-identical to before.
    Cost per froxel: two more RGBA16F texels (16 bytes more per froxel). In the NUMOS viewer
    (1080p, Haze, sun at 35 degrees, rolling fog, shared GPU, medians of five runs) the lit medium stays within
    noise (6/160: 8.0 ms either way) and the integration adds 0.08 ms (0.12 -> 0.20); the composite reads two
    or three more texels per tap. Measured against a 2 px reference, the halo's error near the sun at 6/160 and
    8/128 with the option is at most 0.08 % in clear air with Mie 0.97 (4/256 without: 0.34 %, 8/128
    without: 1.6 %) and 0.3-0.5 % in haze (4/256 without: 0.8 %, 8/128 without: 2.1 %); in the Fog preset the
    froxel error is the rolling fog's and the option changes little.
    The viewer's `--haze-composite` reads the near field as Remix does (`numosEvaluateHaze`) and sets the host
    flag. Halo checks also need `--occluders`. Fixed (2026-12-20, older than this change): on a frame that
    traces neither Scene Shadows nor Local Light Shadows (no TLAS, or both off), `dispatchPostDepth` returns
    before it writes the hidden depth, yet the lit medium and the integration still skipped by it
    (`aerialPerspectiveSkipHiddenFroxels`, on by default), and the near field stayed almost empty. Such a frame
    now sets `hazeSkipHidden` 0, so nothing is skipped by a hidden depth that was not written that frame (the
    same picture as with the option off).
    **Fewer froxel rays** (2026-12-20; every option off by default, so
    the default picture and passes are unchanged).
    * `hazeFarSunInterval` (1 by default, up to 4): `haze_v3_far_sun_interval` spreads the far-sun rays over
      interval x interval frames. Each frame the columns of one phase of the pattern trace (column x mod n +
      n (y mod n) = frame mod n^2); the others keep what they wrote last frame, and the volume and its readers
      (`hazeFarSunVisibility`) are unchanged. Every column traces when the volume holds nothing usable (new
      volume, history reset, camera cut, or a frame without the pass), and a column traces out of turn when its
      deepest surface moved by more than the readers' depth tolerance (`kHazeFarSunDepthTolerance`): new air
      in the column. At 2 the pass traces a quarter of its rays; the far-air shadows follow a moving sun or
      camera up to n^2 - 1 frames late. At 1 the pass is today's `haze_v3_far_sun`, byte for byte.
    * `hazeSkyVisibilityCellPixels` and `hazeSkyVisibilitySlices` (0 by default): the sky's visibility is
      traced on its own cell grid, max(froxel size, cell pixels) pixels wide over the render resolution and
      min(froxel slices, slices) deep (at least 16; 0 keeps the froxel grid's), over the same slice
      distribution. `haze_v3_sky_visibility` is the sky part of the froxel lighting pass on that grid: its
      AtmosphereArgs are the frame's with the cell grid in `apFroxelSizeX/Y` and `apFroxelSlices`, so the
      froxel helpers work on cells. Per cell: the jittered sample in front of the surface with its guard ray,
      reprojected history (its own RG16F pair, visibility and age, with its own reset), the sky ray on the
      cell's turns (every other frame by the hashed phase, every frame in a penumbra, 4 strata when fresh),
      the contradiction check, the silhouette hold and the hidden-cell skip (past the deepest surface of the
      3x3 cell columns around it). The cell tile depth is the tile depth pass run a second time with the cell
      grid. The lighting pass then traces no sky (`sunOnly` 1, `skyWithSun` 0: the sun every frame) and
      leaves aux R as it was, and the froxel filter's `aerial_perspective_froxel_filter_sky_upsample` variant,
      which then runs every frame, writes R from the cells: trilinear at the froxel's centre, leaving out cell
      columns whose deepest surface lies in front of the froxel (the one-sided rule of `hazeColumnTaps`; all
      columns when every one is in front). The sky filter radius does not apply to the cells. Switching
      between the grids resets the froxel history once; the cell volumes (RG16F pair plus an RG32F tile depth
      pair, ~11 MB at 1080p with 12 px cells and 96 slices) exist only while the option is on. Today's
      sky visibility at 4 px froxels is filtered over 3 froxels, about 12 px; 12 px cells read with the
      trilinear taps cover about the same. Above 16 px a cell straddling an edge-on wall mixes indoor and
      outdoor air over a wider band (check doorways and windows before using it). Rays: at 1080p, 4 px / 256
      slices, 16.6 M sky rays a frame become about 0.7 M with 12 px / 96 slices.
    * `hazeSkyVisibilityCellFilter` (off by default; 2026-12-21): with the sky on cells, `haze_v3_sky_cell_filter`
      runs after `haze_v3_sky_visibility` and before the upsample: a 1 2 1 x 1 2 1 tent over the 3x3 cells of the
      same slice into its own RG16F volume of the cells' size ("Haze v3 Sky Visibility Filtered"), which the
      upsample then reads in place of the cells. The rule is the upsample's: a neighbour cell whose column's deepest
      surface (cell tile depth R) lies in front of this cell's centre depth is left out (all neighbours are kept
      with `aerialPerspectiveEdgeAwareFilter` off); the cell itself is always kept, and its age (G) is copied. The
      cell pass keeps the unfiltered cells as its history. It evens out the coarse blotches 12 px cells leave in
      shaded air (the sky visibility debug view under roofs and in doorways). The volume exists only while the
      option and the cells are on. With the option off every pass and the picture are unchanged byte for byte.
      Viewer, 1920x1080, 12 px / 96 cells (160x90x96), RTX 5080: the filter pass costs 0.029 ms.
    * `hazeSkyVisibilityPinholes` (0.15; 0 = off; 2026-12-27): the last step of `aerial_perspective_froxel_filter`, for
      both sky grids: a filtered sky visibility under it is multiplied by a smoothstep from 0. In closed caves and rooms
      one ray in thousands finds a crack between two meshes and leaves a few percent in one cell; in a picture exposed
      for the cave, the daylight sky made each of them a pale square. The history keeps the unfiltered value. With the
      sky traced, the filter pass runs even when every filter radius is 0.
    * `hazeSunShadowMap` (0 by default): the sun's visibility from a ray-traced depth map along the sun instead
      of one sun ray per froxel. 1 uses it, 2 only for grids of 2 M froxels or more, 3 compares (the rays decide,
      `[Haze sun map] compare` log lines every 60 frames count where the map disagrees, and debug views 1 and 6
      show the disagreement). `haze_v3_sun_map` traces 4 camera-centred cascades (half-widths 1/64, 1/16, 1/4 and
      1.05 of the froxels' farthest distance, the range times the frustum's corner factor; the outer one grows by
      the camera's travel), `hazeSunShadowMapResolution` texels a side (512, 1024 by default, 2048), R32F, over
      `hazeSunShadowMapFrames` frames (1-16, 8 by default; one interleave phase a frame) into the back map, then
      swaps it to the front. A build freezes the sun direction, the plane's axes and the cascade centres (ahead
      by the camera's travel, snapped to whole texels, so texels stay on world lines while the sun is still).
      When the host moves its world origin (`FrameInputs::worldOrigin`), both maps keep their place in the world.
      Each texel traces two rays from a plane 1.05 reaches toward the sun: an any-hit ray toward the sun (a hit
      stores -1: the column is shadowed), else a closest-hit ray down the column over 2.2 reaches (its distance,
      or no hit). Both origins stay within a few kilometres of the camera: one closest-hit ray from far upstream
      cost about 370 ns a texel on an RTX 5080, the pair 1-2.5 ns. The map pass runs at the top of the near
      field, before the tile depth, in its own zone "Haze v3 Sun Map". The lighting pass's third variant,
      `aerial_perspective_froxel_lighting_traced_sunmap`, reads the front map (lib/haze_v3_sun_map.slangh):
      the finest cascade holding the sample with a 1.5-texel margin (dithered hand-over in the outer 10 %), a
      bilinear 2x2 depth compare with a 0.05-texel tolerance and no bias, so walls never leak and air within
      about a texel of a sunlit surface can read partly shadowed. Where the map answers, the sun is sampled
      every frame at the single rate, and the contradiction check confirms with lookups. Samples the map does
      not cover, samples within `hazeSunShadowMapRayMeters` (0 by default) of the camera, and every froxel while
      no complete map is valid (first build, after a camera cut, history reset or frame gap, or once the sun
      moved 0.25 degrees from the front map's) trace their ray as before; the other two variants are
      unchanged byte for byte. `hazeSunShadowMapSamples` (1-4) adds lookups at more jittered points of the
      froxel (depth clamp only, no guard ray). Memory: 2 x 16 MiB at 1024 (2 x 64 MiB at 2048), only while on.
      Viewer, 1920x1080, `--occluders-town` (190 k triangles, cheap rays), RTX 5080: the map costs 0.055 ms a
      frame at 1024 / 8 frames, 0.14 ms at 2048 / 16, 0.02 ms at 512; the froxel lighting pass at 4 px / 256
      slices 2.58 -> 1.96 ms (1.63 -> 1.45 ms with 12 px sky cells), at 6 / 160 0.73 -> 0.58 ms. In game the
      froxel sun rays cost far more (0.5-0.9 ns each on a 6.6 M-triangle town, 33 M of them at 1080p 4 px).
      Compare mode, 1024: 0.2 % of samples disagree (half lit by the map where the ray is shadowed, half the
      other way, nearly all within a texel of a shadow edge; 0.1 % at 2048, 0.4 % at 512); leaks with all four
      texels lit (an occluder no texel's ray met: poles, rails thinner than a texel) 0.0001 % of samples.
      Picture against the rays: mean difference 0.025 % (fog) and 0.005 % (haze), about the change of sky
      filter radius 1 -> 2, the same with `hazeSunPhasePerPixel` on or off.
    * `hazeFogLightTable` (off by default): the fog light table. The sky and diffusion part of the fog's light
      (`hazeSkyLightAt`'s rings and hemispheres, `hazeAddGroundLight`, the two-stream responses
      `hazeSkyDiffuseResponse`, `hazeSunDiffuse`'s mean and first moment, `hazeFogDiffusionGain`,
      `hazeGroundBounce`) depends only on the fog columns above and below a point, the frame's constants and the
      rolling banks' column scale. `haze_v3_fog_light_table` (zone "Haze v3 Fog Light Table", at the end of
      `computeLuts`, after the cloud sky LUT) writes it once a frame into an RGBA32F texture
      (lib/haze_v3_fog_light_table.h): 383 columns, 128 above the ground level at Chebyshev nodes of the column
      fraction p = exp(-h/H) and 256 below it even in log(1 + tau / 0.01) of the optical depth down to 8 (deeper
      points take the full model), 6 rows per layer (sky up and its lobe, cloud-lit sky up and the ground lobe,
      sky down with the ground keep and 2 E2 of the down column, the top and ground responses as mean and g x
      first moment before the clamp, sun-diffuse moments, gain and bounce), 1 layer for even fog and 193 for
      rolling fog (column scales 2^-3 to 2^3 on a log grid; outside
      it the reader takes the full model), plus a header row (the flux tops, the ground flux, and
      `hazeGroundLevelFog`'s 16-azimuth mean phases). The cloud share and deck keep at the point's altitude,
      the sun's transmittance, cloud shadow, `hazeSunFogTau`, the visibilities and the phase functions stay
      analytic and enter at read time. `hazeSource` / `hazeFogSourcePerExtinction` read it behind a uniform
      branch (`args.hazeFogLightTable`, the layer count; 0 off) through an `IHazeFogLightTable` generic, in the
      lit medium, the far fog, the ground-level fog and `hazeSegmentToEnd`; a shader without the host binding
      (`ATMOSPHERE_FOG_LIGHT_TABLE_AVAILABLE`) gets `HazeNoFogLightTable` and the full model. No table (and
      the full model everywhere) in legacy haze, the test media, with the far field off, under a host sky
      override and when the fog's base is over 10 scale heights above the ground. Memory: 383 x 7 x 16 bytes
      (43 KB) for even fog, 383 x 1159 x 16 (7.1 MB) for rolling fog.
      What falls steeply with the column is stored smooth and finished at the read: the sky light from above and
      below over exp(-tau) of its own column, the diffused light from the top over exp(-lambda tau) (the
      two-stream's eigenvalue), the ground's bounce as its log. Linear in the column, thick rolling banks read
      the sky light several times too bright, and a thin fog (15 m high) the diffusion gain 15 % off. `hazeFogLightTableCheck` (a test)
      compares the readers with the full model at 32768 points around the camera every frame (along rays, as
      fog source per extinction, far fog, segments and ground-level fog) and logs the largest relative error
      per kind in `[Haze fog light table] check` lines. Measured in the viewer (2026-12-21): the table's lit
      fog and fog source stay within 0.48 % of the full model for Clear, Haze, Fog, rolling fog, Rad Storm and
      Glowing Sea, sun -5 to 60 degrees, camera -50 m to 2 km; ground-level fog within 0.02 %; far fog and
      segments within 0.15 % (0.142 % and 0.129 %, every preset, sun and camera height of the gate, since the column fix below); pictures
      with the option off and on differ by at most 0.1 % per pixel. At 1080p on an RTX 5080 the table pass takes
      0.02 ms, the lit medium drops from 5.7-5.9 ms to 1.8-2.3 ms (grid 4/256) and from 1.6-1.75 ms to
      0.53-0.60 ms (grid 6/160), and the far fog in the composite from 1.4-1.8 ms to 0.94 ms in fog.
      With the table on, a cloud seen through fog whose layer ends well below it (less than 1e-4 of the fog's
      optical depth past the range lies beyond the cloud, `numosHazeFogCloudTakesSkyFog`) takes the sky's fog
      (`numosHazeSkyFog`, cached per pixel) in `numosHazeFogCloud` instead of its own far fog up to the cloud, so a
      sky pixel computes the fog past the range once instead of twice. The cloud composite then differs from the
      exact fog by less than 0.01 % (at most 1 step of 8 bits on single pixels, 11 scenes); with the table off the
      composite is unchanged (the table-free shaders do not contain the test). In the viewer (1080p, RTX 5080,
      `--haze-composite`) the composite drops by 0.11-0.12 ms in Fog (sky, horizon and ground views, about 12 %);
      Haze (800 m fog scale height) and Clear keep their cost, their fog reaches the clouds.
      The viewer's `--composite-repeat n` runs the composite n times inside its GPU zone (for timing only:
      with accumulation the repeats add up), which makes the zone time stable enough to compare per-pixel changes.
      Until the column fix of 2026-12-21 (`lib/exponential_column.h`, "Transmittance is not stored" below) the
      full model itself overflowed for a straight-down column from more than about 87 fog scale heights above
      the ground (2 km in Fog, 1.3 km in a 15 m fog), so far fog and segments from such heights were wrong with
      the table on or off; the check no longer leaves any points out for it.
    * `hazeRollNoiseTexture` (off by default): the rolling fog's noise from a baked volume. The banks' and wisps'
      gradient noise (`hazeNoise3`, eight lattice hashes per octave) was 75-85 % of rolling fog's cost in the lit
      medium: up to 6 depth taps x 3 octaves per froxel, ~238 M noise calls a frame at 4 px / 256 slices.
      `haze_v3_roll_noise_bake` (zone "Haze v3 Rolling Fog Noise Bake") writes the same noise with a period of 32
      lattice cells instead of 256 (`hazeNoise3Period`) once, when the setting turns on, into a 256^3 R8 volume
      (lib/haze_v3_roll_noise.h: 8 texels per lattice cell, stored as n x 1.0266 / 2.6 + 0.5; 16 MiB), and the lit
      medium's `_roll` / `_table_roll` variants read it with one trilinear fetch per octave (`HAZE_ROLL_NOISE3`,
      `hazeRollNoiseFetch`; a linear repeating sampler). The wind only moves the lookup, so the volume never changes
      while it lives; 32 divides the lattice's period, so the offset's wrap still never shows. The gain gives back
      the 2.6 % of spread the trilinear read loses between texels, so the noise keeps the hashed one's mean and
      spread (0.377) and the wisps the same share of gaps (49.7 %). Same octaves, taps, threshold, band limit and
      fade. It is not the same pattern: the wisps look alike but are other wisps, and they repeat every 32 feature
      sizes (192 m at 6 m). With 16 cells (96 m, 4 MiB) the repeat showed as a weak peak in the autocorrelation of
      a far band of the town view; with 32 it does not stand out of the hashed noise's own. Facets: against the
      same-period noise worked out exactly, the final picture differs by at most one 8-bit level (mean 0.05-0.12 %,
      at most 0.8 % per pixel) near and far, still and walking; the froxels' depth taps and the integration along
      the ray smooth the texels' kinks away. Not in reference mode (the reference march keeps the hashed noise, so
      both draw the same wisps). The per-pixel lamp glow (`numosApplyHaze`) reads the volume where the host defines
      `ATMOSPHERE_HAZE_ROLL_NOISE_AVAILABLE` and binds `AtmosphereHazeRollNoise` (`FrameOutputs::hazeRollNoise`,
      `args.hazeRollNoise` 1 while published); without it the glow keeps the hashed noise, which has the same look
      but not the same wisps as the lit medium. Measured in the viewer at 1080p on an RTX 5080 (an open world's rolling fog:
      turbulence 1, wisp gaps 1, 6 m, wind 1 m/s; an open world's haze options; median of 9 interleaved rounds,
      2026-12-21), the lit medium with rolling fog, hashed -> volume (no rolling fog):
      town, Fog, 4 px / 256: 9.79 -> 7.65 ms (6.57); 6 px / 160: 2.83 -> 1.80 ms (1.73; the fastest runs 2.26 ->
      1.79); open view, Haze, 4 / 256: 12.65 -> 10.47 ms (9.10); 6 / 160: 3.83 -> 3.03 ms (2.14). So the volume
      takes away two thirds of rolling fog's cost at 4 / 256 (about 2.1 ms) and 0.5-1 ms at 6 / 160. The integration
      does not change; the bake takes 0.2 ms once. Of what is left, about 0.8 ms (4 / 256, town) is the three fetches
      and 0.35 ms the taps and the threshold (a probe with no noise at all). 128^3 R16F with a 16-cell period ran as
      fast; 256^3 R16F a little slower than R8.
    * `hazeSkipEmptyInterior` (off by default): an interior whose medium holds nothing (no interior or host fog,
      no fog volume, no test medium, reference mode or debug view) keeps the integrated volume one such frame wrote,
      and leaves the lit medium and the integration out until something changes. With the sky's visibility on its own
      cells it also leaves out the sun map, the hidden depth and the froxel lighting pass, whose sun and lamp
      visibility only the fog reads. The tile depth, the sky cells and the froxel filter keep running, since the host's
      particles read aux R, except in a sealed interior, which has no sky visibility. When the fog comes back the
      lighting pass restarts its history (the sky cells keep theirs). In every interior, with fog or without, the far
      LUT is idle from the first frame and the far sun shadow is left out: the v3 composite reads neither there. The
      picture is the same bit for bit, except that the far air's light behind a particle is up to 8 frames old.
    * `hazeLitMediumInterval` (1 by default, 2 at most): every other slice of the lit medium reuses last
      frame's result. The lit medium is half or more of the near field's cost at such options
      (rolling fog taps, the fog light table, the sun term); a probe that skipped half its froxels by slice
      parity saved 0.41-0.61 ms at 6 px / 160 and 1.5-2.0 ms at 4 / 256 (a checkerboard half saved nothing: both
      halves still ran in every warp). At 2 the `_interval` variants of `haze_v3_lit_medium` compute the slices of
      this frame's parity (z + frame) fresh and, for the others, reproject the froxel's centre into last frame's
      grid (`apWorldToFroxelUvwUnbounded` with the previous matrices) and blend the two nearest slices that were
      computed fresh last frame, so a reused value never comes from a reused one (no chained resampling). The
      reused lit medium and lobe are brought into this frame's exposure (`radianceScaleHistoryRatio`); excess
      extinction is not a radiance and is kept as is. A froxel computes fresh anyway when: the visible surface
      moved into it this frame, it lies in a sun penumbra (scene visibility 0.05-0.95), its sun or sky visibility
      differs from what last frame stored for that spot by more than 1/64, it is on the grid's edge, its cluster
      holds local lights, a fog volume may touch its block (the volume mask) or it lies in the clear zone around the
      camera (`hazeNearFadeMeters`; both move with the camera or with the host's volumes, not with the air), its
      reprojection leaves the grid, or one of the two source slices was hidden or moved last frame, or lay in such a
      volume or in the clear zone (a per-froxel RGBA8 flags volume, ping-ponged: sun and sky visibility, fresh flag). The whole
      frame computes fresh after a history reset or camera cut, a skipped frame, a sun or moon colour change of
      more than 1 %, a lightning flash this frame or last, or a step of more than 0.5 m in the camera's height
      above the fog's ground (`apCameraAltitudeKm`: Ground Level: Auto's first measurement or a new level moves
      the whole medium, which the reprojection does not follow; without this check the viewer showed a one-frame
      flash, brighter than both the old and the new picture, when the first measurement arrived). Reference mode and the legacy haze never use it.
      Memory: a second lit medium volume (last frame's, RGBA16F, twice the slices with the sun lobe) and two RGBA8
      grid volumes: 147 + 74 MB at 6 px / 160 (1080p, 9.2 M froxels), 531 + 266 MB at 4 / 256. The wisps move with the wind, so a reused
      slice lags them by one frame: the picture is not the same as at 1. At 1 the lit medium, its passes and
      the picture are unchanged, byte for byte. Measured in the viewer at 1080p on an RTX 5080 (an open world's
      options, still camera, median of 7 interleaved rounds, 2026-12-21), the lit medium 1 -> 2: town, Fog,
      6 px / 160: 0.874 -> 0.744 ms; open view, Haze, 6 / 160: 1.258 -> 0.978 ms; town 4 / 256: 3.094 -> 2.495 ms;
      open 4 / 256: 4.312 -> 3.295 ms. The integration and the froxel lighting do not change. That is less than
      half the pass: a reused froxel still reads its visibility, reprojects and reads two to four texels, and
      penumbra, edge and hidden-neighbour froxels compute fresh.
    * `hazeCloudFogShortcut` (off by default): the cloud fog shortcut of the table form (below, `hazeFogLightTable`)
      with the table off. In a host shader built with `ATMOSPHERE_HAZE_CLOUD_FOG_SHORTCUT`
      (`FrameOutputs::hazeCloudFogShortcut`, true while the option is on, haze v3 runs and no test medium is set), a
      climbing ray's cloud whose fog past it is under 1e-4 of the fog's optical depth past the range
      (`numosHazeFogCloudTakesSkyFog`) takes the sky's fog (`numosHazeSkyFog`, cached per pixel) instead of its own far
      fog up to the cloud. Without the define the composite compiles exactly as before (SPIR-V byte-identical, the
      viewer's 10-scene A/B identical plain and with `--haze-composite`). Measured with `hazeSkyFogLutCheck` (below) on
      a 320 x 180 grid of the screen's rays at 6 depths of the cloud layer, 8 presets (Clear, Clear with a 15 m fog, Haze,
      Fog, a second fog preset, rolling fog, two coloured storm presets), sun -5 to 60 degrees, camera -50 m to 2 km and 5 / 10 km,
      5 views each (2026-12-21): with the clouds' voxel shadows off the pixel (the fog plus its transmittance over the
      clear sky behind) changes by at most 0.045 %, the transmittance by 5e-5 (absolute). With live cloud shadows the
      two far fogs differ by up to 30 % of the frame's largest fog in places (Fog, 2 m, sun 15), but that is the full
      model's own spread, not the shortcut's: past the cloud there is no fog, yet `hazeFarFog`'s cloud shadow over a
      stretch (`hazeFarCloudSpan`) is the difference of two running means read from the far LUT in 16 bits, divided by
      the stretch's weight, and it changes with the end distance where the stretch weighs little. The table form
      ships with the same behaviour. Pictures (15 scenes, 960 x 540, fog light table off): at most 0.09 % per pixel,
      one 8-bit step on single pixels.
    * `hazeSkyFogLut` (off by default) and `hazeSkyFogLutSize` (512): the sky fog LUT. `haze_v3_sky_fog_lut` (zone
      "Haze v3 Sky Fog LUT", at the end of `computeLuts`) writes `numosHazeSkyFog` (the full model, table off) for
      this frame's camera once per direction of a grid into an RGBA32F texture (lib/haze_v3_sky_fog_lut.h): H
      elevations (`hazeSkyFogLutSize`) by H / 2 azimuths, 4 blocks; 258 x 2048 texels (8.5 MB) at the default. The
      composite's sky pixels (`numosEvaluateHaze`) and the clouds' fog (`numosHazeFogCloud`, where the near field
      ends at the range) read it in a host shader built with `ATMOSPHERE_HAZE_SKY_FOG_LUT_AVAILABLE`
      (`AtmosphereHazeSkyFogLut`, `FrameOutputs::hazeSkyFogLut`; a texture under 3 x 6 texels is a stand-in and the
      reader works the fog out as before). Each texel starts its fog where the composite does: the froxel range over
      the direction's cosine to the camera's axis, or the ground level where it comes first. What it keeps, and why:
      - The far fog (to the ground level or the end of the fog) and the fog along the ground level apart, each over
        its own opacity; the reader takes both transmittances in closed form and multiplies the phase toward the sun
        (and the level direction's) back in per pixel, so the sun's glow stays exact. Over the total opacity instead,
        the far fog's share changes faster across directions than a LUT holds where the near field's end cuts a thin
        fog layer.
      - Where the near field reaches the ground level the far fog has no length; the texel keeps its limit (the far
        fog over the last 1 % before the ground level) so a read beside it does not lose half the light.
      - The upper half's rows go from the horizon up with power-2 spacing, the lower half's evenly in the log of the
        descent (the distance to the ground level), from where a ray first comes down to the ground level within
        `kHazeInfiniteKm`. Between that and the horizon (0.06 degrees from 2 km up) a ray dives into the fog without
        reaching the ground level and the full model steps; those pixels keep the per-pixel path.
      - log2 of the values: across directions they change mostly exponentially (the light with the height where the
        fog starts, the air's transmittance with the distance).
      - The error is in elevation: 256 x 512 is as close as 1024 x 512; 128 azimuths start to show.
      Not built (the full path everywhere) in legacy haze, the test media, interiors, without the far field or the
      AP, under a host sky override, and for several scattering orders without diffusion. NUMOS publishes it only
      when the frame's args match the ones the LUT pass used (`cloudScreenInterleave`, which settles after the first
      frame and never feeds the fog, aside).
      Measured against the per-pixel full path with `hazeSkyFogLutCheck` (a test: the same grid and sweep as the
      shortcut; the error over the pixel, the fog plus its transmittance over the clear sky behind), clouds' voxel
      shadows off, 2026-12-21: at most 0.49 % everywhere except one case, 828 of 55 M samples: Rad Storm and Glowing
      Sea, camera 2 km up, sun -5 and 0 degrees, up to 5.2 % of a very dark pixel (0.1 % of the frame's brightest
      fog), on a band about 0.9 degrees under the horizon (131 km to the ground level). The error there does not fall
      steadily with the LUT's size (3.5 % at 256, 5.2 % at 512, 2.2 % at 1024, 0.9 % at 2048), so it is a step in
      the full model the LUT blurs over a row, most likely where the far fog's points leave the planet's shadow at
      twilight. 5 and 10 km: at most 0.49 %. With live cloud shadows the full model's own spread (above) dominates:
      up to 400 % of a dark pixel and 9 % of the frame's largest fog (Fog / Glowing Sea, 2 km up, sun 5); the LUT
      cannot follow a quantity that changes from one direction to the next, and the pictures show it as speckles
      where the reference is noisy. Pictures (15 scenes, cloud shadows live): at most 0.09 % per pixel and one
      8-bit step in most scenes; Haze (sun 8, and 20 without ground) up to 2.4 % on 0.2 % of the pixels (a grainy
      pattern of the reference's cloud shadow in the sky around the sun, 2 steps); Fog from 2 km up 19 % on 0.04 %
      of the pixels (speckles at the far edges of the cloud deck, up to 16 steps). Before these changes (W x W/2,
      3 blocks over the total opacity, linear values, power-2 rows on both halves) it missed by up to 42 % (a 15 m
      fog, 2 km) and 5 % (Fog, -50 m) with shadows off.
      Timing, viewer, 1920 x 1080, RTX 5080, `--occluders-town --haze-composite --composite-repeat 16`, an open world's
      haze options, median of 5 interleaved rounds (2026-12-21; the GPU was busy with other work throughout, so the
      numbers are rough), composite ms per run, off -> shortcut / LUT / both:
      Fog, sky view, table off 4.93 -> 4.20 / 2.58 / 1.88; table on 2.96 -> 2.97 / 1.99 / 1.88;
      Fog, ground view, table off 4.12 -> 3.21 / 2.52 / 1.92; table on 2.66 -> 2.52 / 1.96 / 1.81;
      Haze, sky view, table off 5.26 -> 5.04 / 2.53 / 2.51; table on 3.48 -> 3.52 / 2.09 / 2.08;
      Haze, ground view, table off 3.90 -> 4.10 / 2.30 / 2.30; table on 2.98 -> 2.92 / 2.01 / 2.02;
      Clear (no fog): 1.57-1.80 either way, within the noise (+0.2 to -0.14). The LUT pass takes 0.09-0.10 ms at 512
      (0.016 ms in Clear, whose fog is empty). The shortcut does nothing with the table on (the table form has it).
    **Logging.** `[Haze]` lines report the mode, the interior and sealed flags, the fog's extinction,
    the host and interior fog, and how many host lamps reach the haze (dark, out of view, reach range),
    whenever that state changes and every 600 frames indoors.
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
  The closed form and its inverse (the distance at which a segment reaches a given optical depth)
  live in `lib/exponential_column.h`, shared with the unit tests. Until 2026-12-21 the column was
  `L e^(-h0/H) (1 - e^-a) / a` (`a = mu L / H`) in every case: for a segment going down through more
  than about 87 scale heights (a camera 2 km above a 23 m fog, 1.3 km above FO4 Clear's 15 m one)
  `e^(-h0/H)` flushed to 0 and `e^-a` overflowed, so the column came out 0, inf or NaN and the far
  fog and the fog light table's segments were wrong from high cameras. The column now factors out
  the density at the segment's denser end: `L e^(-h0/H) (1 - e^-a) / a` going up (unchanged),
  `L e^(-h1/H) (1 - e^-|a|) / |a|` with `h1 = h0 + mu L` going down, so no exponential is larger than
  that density. A segment ending more than 60 scale heights inside the profile is capped there (a
  column of at least `H e^60`, opaque at any extinction). The inverse takes the length at the
  start's density from logs when that density is under 1e-12. Both are exact for the profile up to
  float rounding of the inputs (`numos_tests`: `testExponentialColumn` against a double reference).
* **Formats.** Lighting: RGBA16F (local RGB, sun visibility) + RGBA16F aux (sky visibility, age,
  local-light visibility, and a copy of the sun visibility for the debug view), double-buffered (under
  haze v3 the aux pair alone, its A the sun's history; "Fewer and cheaper froxels" above);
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

Only the host's composite reads it, and only for pixels that miss or lie past the froxel range. The
integration pass counts the froxel columns whose screen tile holds such a pixel (tile depth
beyond `apFroxelRange`) and the count comes back through a three-slot readback ring. After 30 read-back
frames without one (an interior, or a view at the ground) the LUT is rebuilt only every 8th frame, and
every frame again as soon as a count is non-zero. The view that next needs it therefore starts from a
LUT at most 8 frames old, for the two or three frames the readback takes, which the far field's
kilometer scales do not show.

`aerialPerspectiveFarLutInterval` (1 by default, up to 4) spreads the rebuild over frames:
`aerial_perspective_far_interval` rebuilds every n-th row of directions (latitude rows; one row phase per
frame), the others keep last frame's values. The whole LUT is rebuilt when it holds nothing usable (new,
history reset, camera cut, a frame without the pass, or the idle case above). The far field then follows a
moving sun, camera altitude or cloud cover up to n - 1 frames late in the rows not rebuilt, which at its
kilometer scales shows only while those change fast. At 1 the pass is today's `aerial_perspective_far`,
byte for byte. The LUT costs 0.22 ms a frame at 1080p on an RTX 5080; at 2 0.12 ms, at 4 0.066 ms
(viewer, median of 7 rounds, 2026-12-21).
The turns stop, and the whole LUT is rebuilt, on every frame in which an input moves too fast for them
(`src/bake_turns.h`): more than a visible step within one round (0.1 degrees of sun or moon, 1 % of an air,
light or cloud value, 50 m of the camera's height), a setting that changed, a world change or a jump of the
cloud anchor. So a weather command or a new time of day reaches every direction in the same frame, and the
rows never stand more than one step apart.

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

**Shadow past the near field** (`aerialPerspectiveFarCarryVisibility`, off by default). S_g and
S_atm are unshadowed, so where the near field ends in shadow (a valley, a fog bank with the sun
behind terrain) the in-scatter per unit length jumps at R: a hard line across the fog, and a low sun
hidden by terrain still tints the distant haze. With the option on, the composite reads the near
field's sun and sky visibility in the grid's last slice where the pixel's ray leaves it (Aux.A and
Aux.R), averaged over a tent 2.5 froxel columns wide. Columns whose deepest surface (the tile depth)
lies in front of R are left out: their last froxels are hidden air copied from in front of their
surfaces, and reading them made the far fog patchy in dense fog. Only the depth-aware composite
(`numosApplyAerialPerspective` with the tile depth) carries the visibility. It lights the fog beyond R
with them, the sun term by the sun visibility and the Psi_ms term by the sky
visibility. The far-field air S_atm is scaled per channel by the same two visibilities, weighed by
the sun's single scattering against the sky's multiple scattering at the camera's altitude
(`apFarAirVisibility`), because the far LUT keeps the two together. The visibility is held to the
surface or the horizon: shadow that ends beyond R is not seen, which errs toward dark haze.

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
  `numosEvaluateAir` (everything that depends only on the pixel's ray and distance: near field, lamp
  glow, fog, far field, returned as a `NumosAirComposite`) followed by `numosApplyAir` (laying that
  over a radiance, with the host's throughput, volumetrics attenuation and cloud layer), then the
  debug view. `numosApplyEvaluatedAir(...)` is the second half alone, `numosApplyAir` and the debug
  view, for a host that keeps an evaluated composite. A host that composites several layers of one pixel evaluates once and applies per
  layer.
* `numosAerialPerspectiveAlongRay(dirWorld, distanceWorld, ...)`: far LUT + fog for any direction
  from the camera, returning in-scatter and RGB transmittance. For reflections and other secondary
  rays whose origin is near the camera, and for clouds.
* `numosAirSegment(originWorld, dirWorld, length, ...)`: in-scatter and transmittance of an
  arbitrary segment, marched through the near lighting volume where the segment is inside the
  frustum (scene-shadowed sun, sky visibility, local lights) and analytically unshadowed outside it.
  This is what makes the air a participating medium for secondary rays; Remix currently gives
  those rays extinction only.
* `numosAirMedium(worldPos)`: sigma_s / sigma_t at a point, for hosts with their own integrator.
* Local fog volumes (`FrameInputs::fogVolumes`): the `numosApplyHaze` overloads for them take
  `FrameOutputs::hazeVolumes` as `ConstantBuffer<HazeFogVolumeList>` and `FrameOutputs::hazeVolumeMask` as
  `StructuredBuffer<uint2>`; both are read only while `args.hazeVolumeCount` is not 0, so a zeroed stand-in of each
  does while a handle is 0. They only serve the per-pixel lamp glow; the volumes' fog itself is in the integrated volume.
* Rolling fog noise volume (`hazeRollNoiseTexture`): a host that binds `FrameOutputs::hazeRollNoise` as
  `Texture3D<float> AtmosphereHazeRollNoise` and defines `ATMOSPHERE_HAZE_ROLL_NOISE_AVAILABLE` (with
  `ATMOSPHERE_AVAILABLE` and the repeating `AtmosphereCloudNoise3DSampler`) gets the same wisps in the per-pixel lamp
  glow as in the froxels while `args.hazeRollNoise` is 1; without the define the helpers compile exactly as before.
* Cloud fog shortcut (`hazeCloudFogShortcut`): a host that defines `ATMOSPHERE_HAZE_CLOUD_FOG_SHORTCUT` in a second
  build of its cloud composite and runs that build while `FrameOutputs::hazeCloudFogShortcut` is true gets the
  shortcut with the fog light table off.
* Sky fog LUT (`hazeSkyFogLut`): a host that binds `FrameOutputs::hazeSkyFogLut` as `Texture2D<float4>
  AtmosphereHazeSkyFogLut` and defines `ATMOSPHERE_HAZE_SKY_FOG_LUT_AVAILABLE` (with `ATMOSPHERE_AVAILABLE`) in the
  shaders that call `numosEvaluateHaze` / `numosApplyHaze` or `numosApplyCloudComposite` reads the sky's fog from it;
  while the handle is 0 bind a 1 x 1 stand-in (the readers then work it out as before) or run a build without the
  define. It is read with the AP sampler (linear, clamped).
* `numosHazeFogLightTableActive(args)`: true when the v3 haze helpers (`numosHazeSegment`, `numosHazeFarFog`,
  `numosHazeSkyFog`) read the fog light table this frame (the host bound `AtmosphereFogLightTable` and defined
  `ATMOSPHERE_FOG_LIGHT_TABLE_AVAILABLE`, and `hazeFogLightTable` is on). A host that thins the haze on secondary
  rays to save time (the runtime's `rtx.skyProvider.indirectHaze` mode 1) can keep it full then.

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
| 2 | Sky Visibility | Sky visibility, same place. Views 1, 2, 6 and 7 also work under v3: with v3's sky trace on they show the traced values; otherwise white, or black when the haze takes the sun and sky away (`hazeSealed`). |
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
| composite | per pixel | 2 near taps (4 near and 4 tile depth taps depth-aware) + 2-4 far taps + analytic fog + 8 taps per light in the pixel's tile | 0 |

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
