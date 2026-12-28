// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// NUMOS settings. One entry per setting; the library owns this list.
// Descriptions are user-facing: hosts show them as tooltips and in their option documentation.
//
// NUMOS_SETTING(type, name, default, "conf key", min, max, flags, "description")
// NUMOS_MOON_SETTING(...) is the same, with the key relative to rtx.atmosphere.moon<N>.
// Deprecated settings carry NUMOS_SETTING_NO_SAVE and are migrated by migrateDeprecated().

#ifndef NUMOS_MOON_SETTING
#define NUMOS_MOON_SETTING(type, name, def, key, mn, mx, flags, desc)
#endif
#ifndef NUMOS_SETTING
#define NUMOS_SETTING(type, name, def, key, mn, mx, flags, desc)
#endif

NUMOS_SETTING(float, sunSize, 0.545f, "rtx.atmosphere.sunSize", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The angular diameter of the sun's disc, in degrees. 0.545 is close to the real sun. The sun's shadow softness follows it unless Sun Shadow Softness is set.")
NUMOS_SETTING(bool, aerialPerspective, true, "rtx.atmosphere.aerialPerspective", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws the air between the camera and every surface: haze, fog, sun shafts and the glow around lamps. Near the camera it uses a scene-shadowed froxel grid, and beyond that an unshadowed far-field table. This is the strongest distance cue in an outdoor scene. With fog and local lights on, it can replace the renderer's own volumetric fog.")
NUMOS_SETTING(float, aerialPerspectiveScale, 0.0f, "rtx.atmosphere.aerialPerspectiveScale", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.unitsPerMeter. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudScale, 0.0f, "rtx.atmosphere.cloudScale", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.unitsPerMeter and rtx.atmosphere.worldScale. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, unitsPerMeter, 0.0f, "rtx.atmosphere.unitsPerMeter", 0.0f, NUMOS_NO_MAX, 0,
  "How many game units make one real meter. This measures the game and is not a look setting: for example 100 for an engine that works in centimeters, or 39.37 for one that works in inches. 0 takes the value from rtx.sceneScale. The clouds, sky, haze, fog, local-light glow and lightning all convert with it. To make the sky smaller than the game's real scale, change World Scale and leave this at the true value.")
NUMOS_SETTING(float, worldScale, 1.0f, "rtx.atmosphere.worldScale", 0.001f, 1000.0f, 0,
  "The size of the sky's world relative to the game's. The planet, atmosphere, clouds, wind and lightning are all scaled by it together, so a scaled sky looks like the full-size one, only smaller. The haze, fog and local-light glow follow Haze World Scale instead. 1 is real size. Lower it for a map built much smaller than the place it depicts, where real-size clouds look too high and too large (0.1 makes the sky a tenth of the size).\nSettings given in meters or kilometers (cloud heights and depths, the lightning range) scale with it. Settings in world units (Ground Level, Cloud Vertical Offset, Camera World Override) are the game's own units and do not.")
NUMOS_SETTING(float, hazeWorldScale, 1.0f, "rtx.atmosphere.hazeWorldScale", 0.001f, 1000.0f, 0,
  "The size of the haze's world relative to the game's: World Scale for the haze, height fog, sun shafts and local-light glow alone. 1 is real size, so the game's terrain is hazed at its true distance. With World Scale below 1 and this left at 1, the clouds shrink but distant land is not hazed as if it were farther away. Settings in meters that belong to the haze (fog distances and heights, the froxel range) scale with it.")
NUMOS_SETTING(float, cloudWorldCompression, 1.0f, "rtx.atmosphere.cloudWorldCompression", 0.1f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.worldScale (1 divided by this value). An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudUnitsPerMeter, 0.0f, "rtx.atmosphere.cloudUnitsPerMeter", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: a second, clouds-only units-per-meter. Its ratio to rtx.atmosphere.unitsPerMeter is migrated into rtx.atmosphere.worldScale, which keeps the clouds where they were. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveWorldCompression, 1.0f, "rtx.atmosphere.aerialPerspectiveWorldCompression", 0.1f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: the haze now shares rtx.atmosphere.worldScale with the clouds. A value that disagrees with the clouds' scale is reported, and the clouds' scale is kept. Save the config again to stop the notice.")
NUMOS_SETTING(float, groundLevelWorldUnits, 0.0f, "rtx.atmosphere.groundLevelWorldUnits", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The height, in the game's world units along its up axis, that counts as ground level (altitude zero) while Ground Level: Auto is off, or before Auto has measured anything. At 0, Auto starts from the ground under the camera instead until it has measured. Cloud heights, the height fog and the sky's altitude are measured from it. The easiest way to set it is the Set to Here button, used while standing on ground the game treats as sea level.")
NUMOS_SETTING(bool, groundLevelAuto, true, "rtx.atmosphere.groundLevelAuto", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Measures the ground level from the scene instead of using Ground Level. Rays cast straight down onto the ground the camera can see (or ground points the game supplies) build a map of the ground height that is remembered for the session, and the ground level is the level of the low ground of the region around the player. Cloud bases, the height fog and layer 2 then keep their heights above the land as the player travels, while a jump, a roof or a hill the player climbs changes nothing: from up there the fog lies below. Needs ray-traced scene geometry or ground points from the game. Without either, Ground Level is used.")
NUMOS_SETTING(float, groundSmoothingMeters, 4000.0f, "rtx.atmosphere.groundSmoothingMeters", 100.0f, NUMOS_NO_MAX, 0,
  "The size, in meters, of the region whose low ground Ground Level: Auto takes as the ground level. Larger values follow only the broad shape of the land, so the fog and the cloud deck stay put on hills that are small against it. Smaller values follow hills and valleys more closely. Changing it starts a fresh measurement.")
NUMOS_SETTING(float, cloudVerticalOffsetWorldUnits, 0.0f, "rtx.atmosphere.cloudVerticalOffsetWorldUnits", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Moves the whole cloud field up or down, in game world units along the up axis. It changes where the clouds sit without changing their size, the ground level or the haze. Center Layer at Player sets it once to place the main layer around the player. Center again after changing World Scale or the layer depth.")
NUMOS_SETTING(float, cloudBaseHeightMeters, 1300.0f, "rtx.atmosphere.cloudBaseHeightMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The height of the main cloud deck's underside above the ground level, in meters.")
NUMOS_SETTING(float, cloudDepthMeters, 2000.0f, "rtx.atmosphere.cloudDepthMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The vertical depth of the main cloud deck, in meters, measured up from its base.")
NUMOS_SETTING(float, cloudLayer2BaseHeightMeters, 5500.0f, "rtx.atmosphere.cloudLayer2BaseHeightMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The height of cloud layer 2's base above the ground level, in meters. 0 or slightly below puts a fog bank on the ground. Ignored while Layer 2 Follows Camera is on.")
NUMOS_SETTING(float, cloudLayer2DepthMeters, 2000.0f, "rtx.atmosphere.cloudLayer2DepthMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The vertical depth of cloud layer 2, in meters. Use 50-500 for ground fog or a dust layer, and a few hundred to 2000 for stratus or a high deck.")
NUMOS_SETTING(bool, useCameraWorldOverride, false, "rtx.atmosphere.useCameraWorldOverride", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Anchors the clouds to rtx.atmosphere.cameraWorldOverride instead of the camera position the renderer sees. Turn it on for games that render relative to the camera, where the camera always appears to sit at the origin and the clouds would otherwise move with the view. The game integration then has to send the real camera position every frame.")
NUMOS_SETTING(Vector3, cameraWorldOverride, Vector3(0.0f, 0.0f, 0.0f), "rtx.atmosphere.cameraWorldOverride", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The camera's world position in the game's own units and axis convention, used as the cloud anchor while Use Camera World Override is on. A game integration normally sends it every frame.")
NUMOS_SETTING(float, cloudAnchorCutKm, 0.5f, "rtx.atmosphere.cloudAnchorCutKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far, in kilometers, the cloud anchor has to jump in one frame to count as a camera cut, which rebuilds the cloud reflection dome at once. Teleports and loading into a new area move it further than a player can travel in one frame. 0 turns the check off.")
NUMOS_SETTING(int32_t, aerialPerspectiveFroxelSizePixels, 8, "rtx.atmosphere.aerialPerspectiveFroxelSizePixels", 2, 64, 0,
  "The screen size of one froxel of the near-field haze, in render-resolution pixels. 8 gives a 240x135 grid at 1080p. Smaller froxels sharpen sun shafts and lamp glow. GPU cost and memory grow with 1 / size squared.")
NUMOS_SETTING(int32_t, aerialPerspectiveFroxelDepthSlices, 96, "rtx.atmosphere.aerialPerspectiveFroxelDepthSlices", 16, 256, 0,
  "The number of depth slices in the near-field haze, spread from the camera to Froxel Range. More slices give finer detail in depth. GPU cost and memory grow linearly with it.")
NUMOS_SETTING(float, aerialPerspectiveFroxelRangeMeters, 1000.0f, "rtx.atmosphere.aerialPerspectiveFroxelRangeMeters", 10.0f, 50000.0f, 0,
  "How far the near-field haze reaches from the camera, in meters. Inside it the air is shadowed by the scene (sun shafts, dark interiors), lit by local lights and carries the height fog. Beyond it, an unshadowed far field carries the atmosphere to the horizon. Raising it spreads the same slices over a longer distance.")
NUMOS_SETTING(float, aerialPerspectiveFroxelLinearDepthMeters, 0.0f, "rtx.atmosphere.aerialPerspectiveFroxelLinearDepthMeters", 0.0f, 1000.0f, 0,
  "How the near-field haze's depth slices are spread: up to about this distance from the camera they are evenly thin, past it each is a fixed share deeper than the one before. 0 (the default) is a 500th of Froxel Range, 2 m at 1 km. A larger value puts fewer slices right in front of the camera and more further out, so fewer slices can give the same detail past a few meters.")
NUMOS_SETTING(int32_t, aerialPerspectiveFroxelMaxColumns, 0, "rtx.atmosphere.aerialPerspectiveFroxelMaxColumns", 0, 4096, 0,
  "The most columns the near-field haze grid may have across the screen. Past it the froxels grow on screen in both directions, so at high render resolutions the grid keeps its detail per degree of view instead of growing with the resolution, and its GPU cost and memory stop growing. 0 (the default) sets no limit.")
NUMOS_SETTING(int32_t, aerialPerspectiveHistoryFrames, 32, "rtx.atmosphere.aerialPerspectiveHistoryFrames", 1, 255, 0,
  "How many frames of history each near-field froxel averages. Each frame a froxel traces one sun-or-sky visibility ray and one local-light ray, and the history smooths them into stable shadowing. More frames look smoother, but a moving light or occluder takes longer to settle. Camera cuts reset the history.")
NUMOS_SETTING(int32_t, aerialPerspectiveSkyHistoryFrames, 128, "rtx.atmosphere.aerialPerspectiveSkyHistoryFrames", 1, 255, 0,
  "How many frames of history the near-field haze averages for how much sky each froxel sees. The sky light reaching shaded air through a doorway or a gap is a small share of rare ray hits, so it needs a longer average than the sun to stop blotches in dark, hazy areas. More frames look smoother, but opening a door or moving a large occluder takes longer to show in the haze.")
NUMOS_SETTING(bool, aerialPerspectiveSkyEveryFrameWithoutSun, true, "rtx.atmosphere.aerialPerspectiveSkyEveryFrameWithoutSun", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "While the sun is below the horizon, each near-field froxel traces its sky ray every frame instead of every other frame (the skipped sun ray's turn goes to the sky). The sky light in dark, hazy scenes then settles twice as fast and is less noisy, for no extra rays. Off keeps one sky ray every two frames.")
NUMOS_SETTING(bool, aerialPerspectivePenumbraEveryFrame, true, "rtx.atmosphere.aerialPerspectivePenumbraEveryFrame", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Near-field froxels that are partly shadowed from the sun, or see part of the sky (between 5% and 95%), trace that ray every frame instead of every other frame. That is where a shadow estimate is noisiest, so shaft edges, doorways and canopies settle about twice as fast and grain less. It costs extra rays only in those froxels. Off keeps strict alternation.")
NUMOS_SETTING(float, aerialPerspectiveDisagreementWeight, 0.25f, "rtx.atmosphere.aerialPerspectiveDisagreementWeight", 0.0f, 1.0f, 0,
  "How fast the near-field haze lets go of a fully lit or fully shadowed history once the scene says otherwise: an occluder moving through a sun shaft, a door, or a jump in the time of day. When a froxel's ray contradicts such a history and two more rays confirm it, the new value gets this blend weight instead of the slow history one. Higher reacts faster but lets a rare stray ray show as a flicker. 0 turns it off.")
NUMOS_SETTING(float, aerialPerspectiveEdgeHistoryMargin, 0.15f, "rtx.atmosphere.aerialPerspectiveEdgeHistoryMargin", 0.0f, 0.5f, 0,
  "When the camera turns, the near-field froxels that come into view at the screen edge have no history. Those whose last-frame position lies within this share of the screen outside the old view start from the nearest edge froxels' history instead of from scratch, and settle within a few frames (Reveal History Frames). 0.15 is 15% of the screen. Higher covers faster turns, but the borrowed values are less likely to match. 0 makes them start fresh.")
NUMOS_SETTING(int32_t, aerialPerspectiveRevealHistoryFrames, 4, "rtx.atmosphere.aerialPerspectiveRevealHistoryFrames", 0, 255, 0,
  "The history length, in frames, given to near-field froxels whose history is only an approximation: froxels that came into view at the screen edge, and air that a wall or object hid last frame (Fast Reveal). They re-converge within about this many frames instead of over the full history. Lower adapts faster but is noisier for those frames. 0 gives them their full history age.")
NUMOS_SETTING(bool, aerialPerspectiveFastReveal, true, "rtx.atmosphere.aerialPerspectiveFastReveal", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Air that a wall or object hid last frame and that is in view now (a door opening, the camera stepping past a corner, a vehicle driving off) re-converges within Reveal History Frames. While hidden, such air only holds a copy of the air in front of the surface, and without this it fades out over the full history, which shows as a lingering ghost of the object in the haze. Off keeps the full history age.")
NUMOS_SETTING(bool, aerialPerspectiveSilhouetteFix, true, "rtx.atmosphere.aerialPerspectiveSilhouetteFix", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Stops dark halos in the haze around objects seen against the sky or a farther background. A froxel sample that lands on a nearer object is moved in front of it, where the object blocks part of the sky and sun, and blended into froxels that also stand for the open air beside and behind the object. With this on, such samples leave those froxels alone and only samples that see past the object update them. Air behind dense foliage cards updates a little more slowly. Off blends every sample.")
NUMOS_SETTING(bool, aerialPerspectiveSkipHiddenFroxels, true, "rtx.atmosphere.aerialPerspectiveSkipHiddenFroxels", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Near-field froxels that lie behind the visible surfaces of every nearby screen tile trace no rays: nothing on screen can see them, so they copy the air in front of those surfaces from the history. Indoors this is most of the grid past the first walls, so it saves most of the haze's rays there. When such air comes into view, it re-converges within Reveal History Frames. Off traces every froxel.")
NUMOS_SETTING(float, aerialPerspectiveUpsampleDepthTolerance, 0.1f, "rtx.atmosphere.aerialPerspectiveUpsampleDepthTolerance", 0.0f, 1.0f, 0,
  "Stops the near-field haze of a nearby wall or object from bleeding about 8 pixels onto the sky or distant scenery beside its outline. When the haze grid is stretched to the screen, a grid column whose deepest surface lies more than this share of the pixel's depth in front of the pixel no longer counts for that pixel. 0.1 is 10%. Smaller is sharper along outlines but can show the grid's steps on steep ground. 0 turns it off. Needs a host that passes the tile depth to the haze composite.")
NUMOS_SETTING(bool, aerialPerspectiveHashedTurnPhase, true, "rtx.atmosphere.aerialPerspectiveHashedTurnPhase", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Each near-field froxel alternates its ray between the sun and the sky. With this on, every froxel starts the alternation on its own scrambled frame instead of a fixed checkerboard. While the camera moves, air that shifts an odd whole number of froxels a frame no longer gets stuck seeing only the sun or only the sky, which showed as blotches in the haze in motion. Off keeps the checkerboard.")
NUMOS_SETTING(int32_t, aerialPerspectiveSkyFilterRadius, 1, "rtx.atmosphere.aerialPerspectiveSkyFilterRadius", 0, 2, 0,
  "Averages each froxel's sky visibility with its neighbors on screen, this many froxels to each side, before the haze is integrated. Sky light in the air changes slowly across the screen, so this removes blotches in shaded haze without softening sun shafts, which are not filtered. 0 turns it off.")
NUMOS_SETTING(int32_t, aerialPerspectiveSunFilterRadius, 0, "rtx.atmosphere.aerialPerspectiveSunFilterRadius", 0, 2, 0,
  "v3 haze: averages how much each spot of the haze sees of the sun with its neighbors on screen, this many grid cells to each side, before the haze is lit. Sun shafts then lose the stair steps of large haze cells along their edges, but get softer and a little wider. Spots behind a nearer wall are left out, so light does not leak through walls. 0 keeps the shafts sharp.")
NUMOS_SETTING(bool, aerialPerspectiveEdgeAwareFilter, true, "rtx.atmosphere.aerialPerspectiveEdgeAwareFilter", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Keeps the haze's sky and lamp shadowing from smearing across the edges of walls, door frames and windows. When the haze averages how much each spot sees of the sky or a lamp with the spots beside it on screen, it leaves out the ones that lie behind a nearer wall, which belong to the air on the other side. Without it a lit doorway bleeds into the dark room beside it, and a sunlit street can show as a faint haze through a thin wall. Turn it off only to compare.")
NUMOS_SETTING(int32_t, aerialPerspectiveLocalLightFilterRadius, 1, "rtx.atmosphere.aerialPerspectiveLocalLightFilterRadius", 0, 2, 0,
  "Averages how much each froxel sees of its local lights with its neighbors on screen, this many froxels to each side, before lamps glow through it. Each froxel tests one light per frame, so in dark scenes lit by lamps the shadowing of the glow is grainy without it. Larger values are smoother but soften the shadows that objects cast into a lamp's glow. 0 turns it off.")
NUMOS_SETTING(float, aerialPerspectiveFroxelUnitsPerMeter, 0.0f, "rtx.atmosphere.aerialPerspectiveFroxelUnitsPerMeter", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: the fog, local-light glow and froxel range now share rtx.atmosphere.worldScale with the clouds. A value that disagrees with the clouds' scale is reported, and the clouds' scale is kept. Save the config again to stop the notice.")
NUMOS_SETTING(bool, aerialPerspectiveLocalLights, true, "rtx.atmosphere.aerialPerspectiveLocalLights", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Lets scene lights such as lamps, torches, muzzle flashes and headlights glow in the near-field haze, alongside the sun and sky. The cost follows how many lights are near each other on screen, not the total light count. With this on, the renderer's own volumetric lighting can be turned off.")
NUMOS_SETTING(bool, aerialPerspectiveLocalLightWindow, false, "rtx.atmosphere.aerialPerspectiveLocalLightWindow", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Fades each local light's glow smoothly to zero at its cull radius, instead of letting it fall off with distance and stop abruptly at that radius. Turn it on for games whose lights are authored with such a falloff window. Local Light Cutoff then sets the reach.")
NUMOS_SETTING(float, aerialPerspectiveLocalLightIntensity, 1.0f, "rtx.atmosphere.aerialPerspectiveLocalLightIntensity", 0.0f, 100.0f, 0,
  "A gain on the glow of local lights in the haze. 1 is physical. Raise it when a game's lights are authored dimmer than the haze that looks right at a distance.")
NUMOS_SETTING(bool, aerialPerspectiveLocalLightShadows, true, "rtx.atmosphere.aerialPerspectiveLocalLightShadows", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Traces a shadow ray from each froxel toward the local light it sampled. Without it, a lamp lights the fog on both sides of the wall it stands behind. With it, light through a doorway casts a real shaft. Needs ray-traced scene geometry. Also applies to the v3 haze (rtx.atmosphere.hazeMode 1 and 2): walls, floors and furniture block a lamp's light in the haze and in the glow around it, as in Legacy. Costs one ray a frame for each froxel a lamp reaches.")
NUMOS_SETTING(int32_t, aerialPerspectiveLocalLightMaxCount, 256, "rtx.atmosphere.aerialPerspectiveLocalLightMaxCount", 0, 4096, 0,
  "The maximum number of scene lights the near-field haze uses per frame. The lights that can glow brightest in view are kept. Lower it to save GPU time in scenes with very many lights.")
NUMOS_SETTING(int32_t, aerialPerspectiveLocalLightTileMaxCount, 64, "rtx.atmosphere.aerialPerspectiveLocalLightTileMaxCount", 1, 64, 0,
  "The most lights whose glow any 64x64-pixel screen tile draws (8x8 froxels at the default froxel size). The brightest lights are kept. When more lights than this reach a tile, the dimmer ones are left out there and pop at the tile's border. Each light in a tile costs every pixel of the tile a few taps, so lower it only to save GPU time in scenes packed with lamps.")
NUMOS_SETTING(float, aerialPerspectiveLocalLightCutoff, 0.002f, "rtx.atmosphere.aerialPerspectiveLocalLightCutoff", 0.0f, NUMOS_NO_MAX, 0,
  "The glow brightness below which a light counts as not reaching a point. Each light's reach is sized from its own power, so a torch stops after a few meters and a floodlight reaches much further. Lower it if bright lights visibly stop lighting the fog at a fixed distance. Raise it to save GPU time.")
NUMOS_SETTING(bool, aerialPerspectiveFarCarryVisibility, false, "rtx.atmosphere.aerialPerspectiveFarCarryVisibility", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Lets the haze and fog beyond Froxel Range keep the scene shadowing the near field found at its far end, along each pixel's ray. Without it, the far field is lit by the full sun and sky, so in shadowed or foggy views its brightness steps up at Froxel Range, which shows as a hard horizontal line, and a low sun hidden behind terrain still tints the distant haze. With it, the far field continues the near field's sun and sky visibility, so the boundary is continuous and blocked-sun haze stays dark. Needs Scene Shadow.")
NUMOS_SETTING(bool, aerialPerspectiveSceneShadow, true, "rtx.atmosphere.aerialPerspectiveSceneShadow", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Traces the scene to find how much of the sun and the sky each near-field froxel sees. This gives sun shafts through doorways and foliage, and keeps interiors from filling with sunlit haze. Needs ray-traced scene geometry. Without it the near field is unshadowed. Also applies to the v3 haze (rtx.atmosphere.hazeMode 1 and 2): trees, cliffs and roofs block the sun's light in the near-field haze, so a low sun behind them no longer glows in the air in front of them, and roofs, walls and caves block the sky's light, so the haze inside a building or under a bridge is not lit like the open air. Daylight still comes in through windows and doorways, also in interior cells. Past the near field it also keeps the sun out of the haze in front of distant hills and mountains that hide it, kilometers away. Without it (or without ray-traced geometry), the haze in an interior cell takes no sun or sky light at all.")
NUMOS_SETTING(int32_t, aerialPerspectiveDebugView, 0, "rtx.atmosphere.aerialPerspectiveDebugView", 0, 11, 0,
  "Haze debug view: replaces each pixel with one measurement of the haze, to find where its light comes from. Under the v3 haze views 1, 2, 6 and 7 work (with Scene Shadows on), the others need Legacy. A strip along the bottom of the screen shows the scale, so compare a pixel with the strip rather than with how bright it looks. 0: Off. 1: Sun Visibility at the pixel's depth (gray, white = sees the sun; small values below 0.1 show in red, stretched ten times, so a small leak is not mistaken for none). 2: Sky Visibility at the pixel's depth. 3: Haze Brightness, the brightness the haze adds at the pixel in cd/m^2, in false color from 0.0001 (dark blue) to 10000 (white) with a dark line at every power of ten. 4: No Sun or Sky Light, the normal image with the near-field haze lit as if nothing saw the sun or the sky. 5: Haze Transmittance (white = clear). 6: Sun Visibility 2 m from the camera. 7: Sky Visibility 2 m from the camera. 8: Haze Brightness with no sun or sky light (3 and 4 together). 9: Surface Clamp, the share of the haze samples moved in front of the surface the game's depth shows (white = all). 10: Surface Guard, the share moved further in front because the game's depth lay behind the visible geometry, as with displaced surfaces, mirrors and glass. 11: Far Carry, the sun visibility the haze past Froxel Range takes with Shadow Beyond Froxel Range on (gray, black where the surface lies inside the range).")
NUMOS_SETTING(float, aerialPerspectiveMieAnisotropyMax, 0.8f, "rtx.atmosphere.aerialPerspectiveMieAnisotropyMax", -1.0f, 1.0f, 0,
  "The upper limit on how strongly the haze scatters light forward, used by the haze in front of surfaces but not by the sky. A strongly forward-scattering haze is brightest looking toward the sun, where the far field cannot know that the air is in shadow. Lower it if the haze glows too much toward a sun hidden behind scenery. Values at or above Mie Anisotropy have no effect.")
NUMOS_SETTING(int32_t, hazeMode, 0, "rtx.atmosphere.hazeMode", 0, 2, 0,
  "Which haze renders the air in front of surfaces and the sky. 0: Legacy, the v2 haze. 1: v3, the redesigned haze: lit every frame from world-space sources with no history on its light, one composite for the sky and surfaces, and the renderer's own volumetrics and depth fog switched off. 2: Reference, v3 with a slow per-pixel march (shadow rays, multiple scattering) accumulated while the camera stands still, the target v3 is graded against.")
NUMOS_SETTING(float, hazeEyeHeightWorldUnits, 120.0f, "rtx.atmosphere.hazeEyeHeightWorldUnits", 0.0f, NUMOS_NO_MAX, 0,
  "v3 haze: with Haze Ground From Camera, and while Ground Level: Auto has nothing to measure and Ground Level is 0, the ground the height fog stands on is this far below the camera, in game world units along the up axis: the player's eye height.")
NUMOS_SETTING(bool, hazeGroundFromCamera, false, "rtx.atmosphere.hazeGroundFromCamera", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: the height fog's ground is the camera's height less Haze Eye Height, instead of the ground level. The fog then follows the player up hills and onto roofs, so there is no climbing out of it. Off, the fog stands on the ground level (Ground Level: Auto, or Ground Level with Auto off) and lies below a player who climbs. While Auto has nothing measured the fog follows the camera either way.")
NUMOS_SETTING(bool, hazeReferenceShadows, true, "rtx.atmosphere.hazeReferenceShadows", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Reference haze: trace shadow rays against the scene for the sun, the sky and the scattered light. Off grades the unshadowed v3 haze.")
NUMOS_SETTING(int32_t, hazeReferenceMaxBounces, 16, "rtx.atmosphere.hazeReferenceMaxBounces", 1, 64, 0,
  "Reference haze: the most scattering events along one light path in the fog. 1 is single scattering. Above 4 the path continues with Russian roulette.")
NUMOS_SETTING(int32_t, hazeReferenceLights, 0, "rtx.atmosphere.hazeReferenceLights", 0, 2, 0,
  "Reference haze: which lights reach the haze in Reference mode, in the reference and in the v3 haze it is graded against, to grade them one at a time. 0: All, 1: Sun Only, 2: Sky Only. Local lights and ambient light are unaffected.")
NUMOS_SETTING(int32_t, hazeReferenceSteps, 32, "rtx.atmosphere.hazeReferenceSteps", 4, 256, 0,
  "Reference haze: march steps per pixel per frame along the view ray, jittered every frame.")
NUMOS_SETTING(int32_t, hazeGlowTileMaxCount, 8, "rtx.atmosphere.hazeGlowTileMaxCount", 0, 64, 0,
  "v3 haze: the most local lights one screen tile (8 x 8 froxels) renders per pixel near the lamps, where the froxels are too coarse for the bright core around an emitter. Lights past the count stay in the froxels. 0 turns the per-pixel glow off.")
NUMOS_SETTING(float, hazeGlowWindowFroxels, 5.0f, "rtx.atmosphere.hazeGlowWindowFroxels", 1.5f, 8.0f, 0,
  "v3 haze: how far from a lamp, in froxel widths at the lamp's distance, its per-pixel glow reaches. Within one width the pixel glow carries all of the lamp's haze; it hands over to the froxels smoothly out to this distance. Froxels smaller than 8 pixels count as 8 here, so the glow keeps its size on screen. Raise it if a ring shows around lamps; the cost grows with the area it covers.")
NUMOS_SETTING(bool, hazeSunRaysEveryFrame, true, "rtx.atmosphere.hazeSunRaysEveryFrame", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze with Scene Shadows: each spot of the haze checks whether it sees the sun every frame, and the sky every other frame. Off, it checks the sun and the sky in turns, as the older haze does, for about a third fewer rays. Sun shafts then settle and follow moving shadows about half as fast, except at their edges, which still check every frame.")
NUMOS_SETTING(float, hazeNearJitter, 0.0f, "rtx.atmosphere.hazeNearJitter", 0.0f, 0.5f, 0,
  "v3 haze: shifts where each pixel reads the haze grid by up to this share of a grid cell, differently every frame, so the upscaler blends the cells' steps along sun shafts and outlines into smooth edges. The shift never reads across the outline of a nearer object. 0 turns it off. Try 0.35 with large haze cells; it adds fine grain that the upscaler has to smooth.")
NUMOS_SETTING(bool, hazeFarSunHalfRays, false, "rtx.atmosphere.hazeFarSunHalfRays", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze with Scene Shadows: past the haze grid's range, checks the sun at half as many points along each column of the screen (8 instead of 16). The shadows that distant ridges and buildings cast into the far haze then have coarser steps along the view, for half the rays of that pass.")
NUMOS_SETTING(int32_t, hazeFarSunInterval, 1, "rtx.atmosphere.hazeFarSunInterval", 1, 4, 0,
  "v3 haze with Scene Shadows: past the haze grid's range, spreads the sun checks over several frames. At 2 each column of the screen checks the sun every 4th frame, at 3 every 9th, at 4 every 16th, and keeps its last answer in between. A column whose distant surface changed checks at once. The shadows distant ridges cast into the far haze then follow a moving camera or sun a few frames late, for a quarter to a sixteenth of that pass's rays. 1 checks every column every frame.")
NUMOS_SETTING(int32_t, hazeSkyVisibilityCellPixels, 0, "rtx.atmosphere.hazeSkyVisibilityCellPixels", 0, 64, 0,
  "v3 haze with Scene Shadows: how much each spot of the haze sees of the sky is checked on its own coarser grid, with cells this many pixels wide, and spread over the finer haze grid. Sky light in the air changes slowly, so 12 looks like the finer grid's filtered sky light for a fraction of its rays. Cells are never smaller than the haze grid's. Above 16 the sky light can reach a little past the edges of doorways and windows. 0 checks the sky on the haze grid itself.")
NUMOS_SETTING(int32_t, hazeSkyVisibilitySlices, 0, "rtx.atmosphere.hazeSkyVisibilitySlices", 0, 256, 0,
  "v3 haze with Sky Visibility Cell Pixels on: how many depth slices the sky visibility grid has. Never more than the haze grid's slices. 0 uses the haze grid's slices.")
NUMOS_SETTING(bool, hazeSkyVisibilityCellFilter, false, "rtx.atmosphere.hazeSkyVisibilityCellFilter", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze with Sky Visibility Cell Pixels on: smooths the sky light in the air over each cell's neighbours before it is spread over the finer haze grid, so shaded air under roofs and in doorways shows no coarse blotches. Never mixes in cells behind a nearer wall or door frame. Costs a small pass on the coarse grid.")
NUMOS_SETTING(float, hazeSkyVisibilityPinholes, 0.15f, "rtx.atmosphere.hazeSkyVisibilityPinholes", 0.0f, 0.5f, 0,
  "v3 haze with Scene Shadows: air that sees less of the sky than this share fades to seeing none. In a closed room or cave a single ray in thousands finds a crack between two walls, and the bright day outside makes that one spot of the haze a pale square. 0.15 hides them; air under trees, in doorways and by windows sees more sky than that. 0 keeps every ray.")
NUMOS_SETTING(int32_t, hazeSunShadowMap, 0, "rtx.atmosphere.hazeSunShadowMap", 0, 3, 0,
  "v3 haze with Scene Shadows: how each spot of the haze checks whether it sees the sun. 0: one ray per spot every frame. 1: a shadow map traced from the sun over a few frames, read by every spot; its cost no longer grows with the haze grid. The shadows of things moving in the sun reach the haze a few frames later, and objects thinner than a map texel (poles, thin branches) can lose their shadow in the haze far from the camera. Spots the map does not cover still use their ray. 2: the map only for haze grids of 2 million cells or more. 3: compare, for testing: the rays decide, and the log counts where the map disagrees (the sun visibility debug views show where).")
NUMOS_SETTING(int32_t, hazeSunShadowMapResolution, 1024, "rtx.atmosphere.hazeSunShadowMapResolution", 512, 2048, 0,
  "v3 haze sun shadow map: texels per side of each of its four nested squares around the camera (512, 1024 or 2048). Higher keeps sharper shafts and the shadows of thinner objects, at four times the rays per step up.")
NUMOS_SETTING(int32_t, hazeSunShadowMapFrames, 8, "rtx.atmosphere.hazeSunShadowMapFrames", 1, 16, 0,
  "v3 haze sun shadow map: over how many frames it is traced before the haze switches to it (1, 2, 4, 8 or 16). More frames cost less each frame, and the haze shadows of moving things and of the moving sun then update less often.")
NUMOS_SETTING(float, hazeSunShadowMapRayMeters, 0.0f, "rtx.atmosphere.hazeSunShadowMapRayMeters", 0.0f, 1000.0f, 0,
  "v3 haze sun shadow map: haze within this many meters of the camera keeps checking the sun with its own ray, so thin objects near the camera (poles, rails, branches thinner than a map texel) keep their shadows in the haze. The cost grows with the distance. 0 uses the map everywhere it reaches.")
NUMOS_SETTING(int32_t, hazeSunShadowMapSamples, 1, "rtx.atmosphere.hazeSunShadowMapSamples", 1, 4, 0,
  "v3 haze sun shadow map: how many points of each haze spot read the map every frame. More points settle shafts faster and with less grain; each costs a few texture reads, no rays.")
NUMOS_SETTING(int32_t, hazeTestMedium, 0, "rtx.atmosphere.hazeTestMedium", 0, 3, NUMOS_SETTING_NO_SEED,
  "Test medium for the v3 and reference haze, replacing the atmosphere and the fog: 0: Off. 1: a homogeneous fog slab from Fog Base Height up Fog Height Falloff, lit by the sun alone (closed-form single scattering). 2: the same slab a thousand times denser. 3: emission only, no extinction.")
NUMOS_SETTING(float, hazeTestEmission, 0.01f, "rtx.atmosphere.hazeTestEmission", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "Test medium 3: the emitted radiance per kilometer, in the haze's own radiance scale.")
NUMOS_SETTING(int32_t, hazeFogOctaves, 3, "rtx.atmosphere.hazeFogOctaves", 1, 4, 0,
  "v3 haze: how many orders of scattering the fog lights itself with from the sun and lamps. Thick fog is lit mostly by light it has already scattered: each order scatters less, sees less of the fog toward the light and spreads it more evenly. 1 is single scattering. Sky light already holds its higher orders.")
NUMOS_SETTING(float, hazeFogOctaveScatter, 0.5f, "rtx.atmosphere.hazeFogOctaveScatter", 0.0f, 1.0f, 0,
  "v3 haze: each scattering order's strength relative to the order before (Fog Scattering Orders).")
NUMOS_SETTING(float, hazeFogOctaveExtinction, 0.5f, "rtx.atmosphere.hazeFogOctaveExtinction", 0.0f, 1.0f, 0,
  "v3 haze: how much of the fog between a point and the light each scattering order sees, relative to the order before. Lower values let the higher orders reach deeper into thick fog.")
NUMOS_SETTING(float, hazeFogOctaveAnisotropy, 0.5f, "rtx.atmosphere.hazeFogOctaveAnisotropy", 0.0f, 1.0f, 0,
  "v3 haze: each scattering order's forward scattering relative to the order before. Light scattered many times loses its direction.")
NUMOS_SETTING(float, hazeFogDiffusion, 0.95f, "rtx.atmosphere.hazeFogDiffusion", 0.0f, 4.0f, 0,
  "v3 haze: light diffusing through thick fog. Sun and sky light the fog scatters many times is not lost but spreads down through the layer, so deep fog stays bright under a bright sky. 1 is the two-stream estimate, and the default 0.95 matches the reference best in deep fog seen from the ground; 0 leaves the sun to the scattering orders and loses the scattered sky light. Needs more than one Fog Scattering Order. Local lights keep the orders.")
NUMOS_SETTING(float, hazeNearFadeMeters, 0.0f, "rtx.atmosphere.hazeNearFadeMeters", 0.0f, 1000.0f, 0,
  "v3 haze: a clear zone around the camera. Fog and haze fade in from nothing at the camera to full density at this distance in meters, so the player's surroundings stay readable in thick fog. It is a readability aid, not physical. It ends at the near field's range at the latest. Local fog volumes and the fog in reflections are not affected. 0 turns it off.")
NUMOS_SETTING(float, fogDropletSizeMicrons, 0.0f, "rtx.atmosphere.fogDropletSizeMicrons", 0.0f, 50.0f, 0,
  "v3 haze: the fog's droplet diameter in micrometers, from 5 to 50, which sets how it scatters light: small droplets give a soft glow, large ones a strong forward glow and a halo around the sun and lamps. 0 uses Fog Anisotropy instead.")
NUMOS_SETTING(float, hazeInteriorFogVisibilityMeters, 0.0f, "rtx.atmosphere.hazeInteriorFogVisibilityMeters", 0.0f, NUMOS_NO_MAX, 0,
  "v3 haze: inside an interior cell, the fog's visibility in meters: an even fog through the room in place of the outdoor weather's fog. It is lit by the room's lamps, by daylight that comes in through windows and doorways (with Scene Shadows), and by Interior Fog Light. If the game draws its own fog and Game Fog in Haze is on, the denser of the two is used. 0: no fog indoors other than the game's.")
NUMOS_SETTING(float, hazeInteriorAmbient, 0.0f, "rtx.atmosphere.hazeInteriorAmbient", 0.0f, 1.0f, 0,
  "v3 haze: inside an interior cell, light the fog with an even glow in the fog's color, standing in for the light bounced around the room. 0 lets only the lamps light it.")
NUMOS_SETTING(float, hazeRollTurbulence, 0.0f, "rtx.atmosphere.hazeRollTurbulence", 0.0f, 1.0f, 0,
  "v3 haze: rolling fog. How strongly the fog breaks into wisps that drift with the wind. The fog's mean density stays the same. 0 is an even fog. Rolling Fog Wisp Gaps sets whether the wisps are separate, with clear air between them, or only an unevenness in the fog. For small wisps with small gaps all around the camera, use this with Rolling Fog Patchiness at 0 and set the size with Rolling Fog Feature Meters.")
NUMOS_SETTING(float, hazeRollWispGaps, 1.0f, "rtx.atmosphere.hazeRollWispGaps", 0.0f, 1.0f, 0,
  "v3 haze: rolling fog. How far the wisps break apart into separate wisps with clear air between them. At 1 (with Rolling Fog Turbulence at 1) the gaps are clear and the wisps twice the fog's density; at 0 the wisps are only a gentle unevenness in an unbroken fog. The fog's mean density stays the same. Does nothing while Rolling Fog Turbulence is 0.")
NUMOS_SETTING(bool, hazeSunPhasePerPixel, false, "rtx.atmosphere.hazeSunPhasePerPixel", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: draws the bright glow around the sun in fog and haze per pixel instead of per froxel, so it stays a smooth round glow with large froxels instead of breaking into rings of squares. Doubles the memory of two haze volumes and adds a few reads per pixel. Needs a host with support for it, such as the Remix runtime.")
NUMOS_SETTING(bool, hazeFogLightTable, false, "rtx.atmosphere.hazeFogLightTable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: works out the light the fog gets from the sky, and the light it passes around inside itself, once a frame for every height and then looks it up, instead of working it out again for every spot of the haze and the distant fog. Faster in fog. The haze looks the same to within about half a percent. What else reads the table is up to the host: in the Remix runtime, reflection and bounce rays and raster particles keep the full calculation.")
NUMOS_SETTING(bool, hazeFogLightTableCheck, false, "rtx.atmosphere.hazeFogLightTableCheck", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "For testing v3 haze with Fog Light Table on: compares the looked-up fog light with the full calculation at a fixed set of points around the camera every frame and writes the largest differences to the log.")
NUMOS_SETTING(bool, hazeCloudFogShortcut, false, "rtx.atmosphere.hazeCloudFogShortcut", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: where a cloud sits far above the fog, the fog in front of the cloud is taken from the open sky beside it instead of being worked out a second time for the cloud. Faster in fog under clouds. The fog over the clouds changes by far less than a rounding step. With Fog Light Table on this already happens. Needs a host with support for it, such as the Remix runtime.")
NUMOS_SETTING(bool, hazeSkyFogLut, false, "rtx.atmosphere.hazeSkyFogLut", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: works out the distant fog in front of the sky once a frame for a grid of directions and looks it up per pixel, instead of working it out again for every sky pixel and cloud. Faster in fog and haze wherever the sky shows. The glow around the sun stays exact; the rest of the fog over the sky looks the same to within about half a percent. Needs a host with support for it, such as the Remix runtime.")
NUMOS_SETTING(int32_t, hazeSkyFogLutSize, 512, "rtx.atmosphere.hazeSkyFogLutSize", 16, 2048, 0,
  "v3 haze with Sky Fog Lookup on: how many directions from straight up to straight down the lookup holds (half as many around the horizon). More is closer to the full calculation and takes more memory and time; 512 keeps the fog within about half a percent of it.")
NUMOS_SETTING(bool, hazeSkyFogLutCheck, false, "rtx.atmosphere.hazeSkyFogLutCheck", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "For testing v3 haze: compares the Sky Fog Lookup and the Cloud Fog Shortcut with the full calculation over the screen every frame and writes the largest differences to the log.")
NUMOS_SETTING(bool, hazeRollSkipThinFog, false, "rtx.atmosphere.hazeRollSkipThinFog", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog. Skips the rolling fog's noise in near-field froxels where the fog is so thin that its wisps could only change the haze by less than the haze volumes can store. Saves a little GPU time in thin haze. The haze can change by a rounding step there, so it is off by default.")
NUMOS_SETTING(bool, hazeRollNoiseTexture, false, "rtx.atmosphere.hazeRollNoiseTexture", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog. Draws the rolling fog's wisps and banks from a small noise pattern made once at the start (16 MB of video memory) instead of working the noise out again for every spot of the near haze every frame. Faster with rolling fog on. The wisps look the same, but they are not the same wisps: they repeat every 32 times the Rolling Fog Feature Size (192 m at 6 m).")
NUMOS_SETTING(float, hazeRollPatchiness, 0.0f, "rtx.atmosphere.hazeRollPatchiness", 0.0f, 1.0f, 0,
  "v3 haze: rolling fog. How far the fog breaks into banks with clear air between them, and how much the banks' tops rise and fall. At 1 the gaps are clear and the banks twice as dense, so the fog's mean density at the ground stays the same while the view inside a bank is half the fog's visibility. The banks are eight times the wisps' size.")
NUMOS_SETTING(float, hazeRollFeatureMeters, 0.0f, "rtx.atmosphere.hazeRollFeatureMeters", 0.0f, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog. The size of the largest wisps, in meters. 0 (the default) sizes them from the fog: a twelfth of its visibility, so a bank spans a third to two thirds of the visible range, and at most a twelfth of the haze grid's range. Any other value overrides that. Detail smaller than the haze grid resolves near the camera fades out with distance instead of flickering. A wisp shows by how much fog it holds: wisps of a few meters are plain in a dense fog and faint in a thin one.")
NUMOS_SETTING(float, hazeRollWindSpeed, 2.0f, "rtx.atmosphere.hazeRollWindSpeed", 0.0f, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog. How fast the wisps drift, in meters per second.")
NUMOS_SETTING(float, hazeRollWindDirection, 45.0f, "rtx.atmosphere.hazeRollWindDirection", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog. The direction the wisps drift toward, in degrees.")
NUMOS_SETTING(bool, hazeRollFollowCloudWind, false, "rtx.atmosphere.hazeRollFollowCloudWind", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: rolling fog drifts in the clouds' wind direction instead of Rolling Fog Wind Direction.")
NUMOS_SETTING(int32_t, hazeTestVolume, 0, "rtx.atmosphere.hazeTestVolume", 0, 2, NUMOS_SETTING_NO_SEED,
  "A test fog volume for the v3 haze, placed relative to the camera: 0: off. 1: an ellipsoid. 2: a box.")
NUMOS_SETTING(Vector3, hazeTestVolumeOffset, Vector3(0.0f, 0.0f, 0.0f), "rtx.atmosphere.hazeTestVolumeOffset", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "The test fog volume's centre relative to the camera, in game world units along the world axes. Placed when the test volume is turned on or this offset changes, then fixed in the world.")
NUMOS_SETTING(Vector3, hazeTestVolumeSize, Vector3(300.0f, 300.0f, 300.0f), "rtx.atmosphere.hazeTestVolumeSize", 1.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "The test fog volume's half size along the world axes, in game world units.")
NUMOS_SETTING(int32_t, hazeTestVolumeBlend, 0, "rtx.atmosphere.hazeTestVolumeBlend", 0, 2, NUMOS_SETTING_NO_SEED,
  "How the test fog volume combines with the fog: 0: adds its own fog. 1: removes the fog inside it. 2: replaces the fog inside it.")
NUMOS_SETTING(float, hazeTestVolumeVisibilityMeters, 20.0f, "rtx.atmosphere.hazeTestVolumeVisibilityMeters", 0.1f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SEED,
  "The test fog volume's own visibility in meters (adds and replaces).")
NUMOS_SETTING(float, hazeTestVolumeSoftness, 0.3f, "rtx.atmosphere.hazeTestVolumeSoftness", 0.0f, 1.0f, NUMOS_SETTING_NO_SEED,
  "The width of the test fog volume's soft edge, as a share of its half size.")
NUMOS_SETTING(float, fogVisibilityMeters, 0.0f, "rtx.atmosphere.fogVisibilityMeters", 0.0f, NUMOS_NO_MAX, 0,
  "Height fog: the visibility at the fog's base height, in meters, which is the distance at which contrast falls to 2%. 0 means no fog. 50 is thick fog, 1000 mist and 10000 light haze.")
NUMOS_SETTING(float, fogHeightFalloffMeters, 100.0f, "rtx.atmosphere.fogHeightFalloffMeters", 1.0f, NUMOS_NO_MAX, 0,
  "How quickly the height fog thins with height: its density falls by a factor of e every this many meters above the base. Large values give an even fog.")
NUMOS_SETTING(float, fogBaseHeightMeters, 0.0f, "rtx.atmosphere.fogBaseHeightMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The height fog's base, in meters above the ground level. The fog has its full visibility here and thins above it.")
NUMOS_SETTING(float, fogAlbedo, 0.9f, "rtx.atmosphere.fogAlbedo", 0.0f, 1.0f, 0,
  "The share of the height fog's dimming that is scattered light rather than absorbed light. Lower values give a darker, smokier fog.")
NUMOS_SETTING(Vector3, fogTint, Vector3(1.0f, 1.0f, 1.0f), "rtx.atmosphere.fogTint", 0.0f, 1.0f, 0,
  "The height fog's color, as a tint on Fog Albedo per channel: the share of each color the fog scatters rather than absorbs. White is neutral fog. A tint toward a color keeps the fog's density and lets it scatter more of that color, for dust, smog or tinted mist. Each channel is from 0 to 1.")
NUMOS_SETTING(bool, fogMultipleScattering, false, "rtx.atmosphere.fogMultipleScattering", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Lets the height fog scatter light more than once. Thick, pale fog is lit mostly by light it has already scattered, which makes it glow about as brightly as a white surface under the same sky. Without it, dense fog looks grey and darker than the ground it hides. The extra light grows with the fog's albedo and with how thick the fog layer is, and stays within what a deep layer of that albedo can reflect.")
NUMOS_SETTING(float, fogAnisotropy, 0.3f, "rtx.atmosphere.fogAnisotropy", -0.95f, 0.95f, 0,
  "How strongly the height fog scatters light forward, from -0.95 to 0.95. Positive values brighten the fog toward the sun and around lamps. Water-droplet fog scatters strongly forward, smoke much less.")
NUMOS_SETTING(float, aerialPerspectiveDepthRangeMeters, 32000.0f, "rtx.atmosphere.aerialPerspectiveDepthRangeMeters", 100.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: the far field always reaches the horizon, and the near field's reach is rtx.atmosphere.aerialPerspectiveFroxelRangeMeters. Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveNearFadeStartMeters, 50.0f, "rtx.atmosphere.aerialPerspectiveNearFadeStartMeters", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: the near-field haze needs no near fade. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveNearFadeEndMeters, 250.0f, "rtx.atmosphere.aerialPerspectiveNearFadeEndMeters", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: the near-field haze needs no near fade. Save the config again to stop the notice.")
NUMOS_SETTING(int32_t, aerialPerspectiveLutResolution, 192, "rtx.atmosphere.aerialPerspectiveLutResolution", 8, 256, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.aerialPerspectiveFroxelSizePixels. Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(int32_t, aerialPerspectiveLutDepthSlices, 32, "rtx.atmosphere.aerialPerspectiveLutDepthSlices", 4, 128, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.aerialPerspectiveFroxelDepthSlices. Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveLocalLightUnitsPerMeter, 0.0f, "rtx.atmosphere.aerialPerspectiveLocalLightUnitsPerMeter", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.worldScale, which scales the local-light glow with everything else. A value that disagrees with the clouds' scale is reported, and the clouds' scale is kept. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveLocalLightShadowRangeMeters, 300.0f, "rtx.atmosphere.aerialPerspectiveLocalLightShadowRangeMeters", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: local lights are shadowed throughout the near field (rtx.atmosphere.aerialPerspectiveFroxelRangeMeters). Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(bool, aerialPerspectiveSeparateVisibility, true, "rtx.atmosphere.aerialPerspectiveSeparateVisibility", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored. Save the config again to stop the notice.")
NUMOS_SETTING(int32_t, aerialPerspectiveVisibilityUpdatePeriod, 1, "rtx.atmosphere.aerialPerspectiveVisibilityUpdatePeriod", 1, 8, NUMOS_SETTING_NO_SAVE,
  "Deprecated: the near field spreads its rays over its history (rtx.atmosphere.aerialPerspectiveHistoryFrames). Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(bool, aerialPerspectiveVisibilityPerSlice, true, "rtx.atmosphere.aerialPerspectiveVisibilityPerSlice", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored. Save the config again to stop the notice.")
NUMOS_SETTING(bool, aerialPerspectiveIntegrateScan, true, "rtx.atmosphere.aerialPerspectiveIntegrateScan", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored. Save the config again to stop the notice.")
NUMOS_SETTING(int32_t, aerialPerspectiveSceneShadowDebug, 0, "rtx.atmosphere.aerialPerspectiveSceneShadowDebug", 0, 2, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.aerialPerspectiveDebugView. Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, aerialPerspectiveSceneShadowRangeMeters, 4600.0f, "rtx.atmosphere.aerialPerspectiveSceneShadowRangeMeters", 0.0f, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: the near field is shadowed throughout its range (rtx.atmosphere.aerialPerspectiveFroxelRangeMeters). Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, sunShadowSoftnessDeg, 0.0f, "rtx.atmosphere.sunShadowSoftnessDeg", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Sun shadow softness, as the sun light's angular radius in degrees. 0 is physical and follows Sun Size. A value above 0 softens or sharpens shadows without changing the visible sun disc, for soft shadows under a small sun.")
NUMOS_SETTING(float, sunIntensity, 1.09f, "rtx.atmosphere.sunIntensity", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The strength of the sun. The night sky (moons, stars, airglow) keeps its physical light.")
NUMOS_SETTING(float, sunElevation, 15.0f, "rtx.atmosphere.sunElevation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The sun's height above the horizon, in degrees. A game integration can set it every frame, which overrides the saved value.")
NUMOS_SETTING(float, sunRotation, 0.0f, "rtx.atmosphere.sunRotation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The sun's compass direction (azimuth), in degrees. A game integration can set it every frame, which overrides the saved value.")
NUMOS_SETTING(bool, flipUpAxis, false, "rtx.atmosphere.flipUpAxis", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Flips the world's up axis for the sky. Turn it on when the sky renders upside down, with the bright zenith below you and the dark ground half overhead.\nA sky that looks rotated 90 degrees is a different problem: rtx.zUp does not match the game. To tell them apart, stop the time cycle and set a mid-height sun: a zenith off to one side means rtx.zUp, a zenith under your feet means this setting.\nFlipping the axis also reverses the direction the sun travels across the sky. Sun Rotation and North Offset cannot undo that, so the sun's arc has to be placed again afterwards.")
NUMOS_SETTING(bool, timeCycleEnable, false, "rtx.atmosphere.timeCycleEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Moves the sun with a built-in clock instead of Sun Elevation and Sun Rotation. Use it for games without a day and night cycle of their own. While on, the clock controls the sun, and those two settings (and any values a game sends for them) are ignored.")
NUMOS_SETTING(float, timeOfDayHours, 12.0f, "rtx.atmosphere.timeOfDayHours", 0.0f, 24.0f, 0,
  "The time of day in hours, from 0 to 24. 12 is solar noon. Around an equinox, 6 is about sunrise and 18 about sunset. While the time cycle runs, this is the start time, and editing it moves the clock. While the cycle is off it still places the sun, so it works as a manual time-of-day control.")
NUMOS_SETTING(float, dayLengthMinutes, 24.0f, "rtx.atmosphere.dayLengthMinutes", 0.01f, NUMOS_NO_MAX, 0,
  "How many real minutes one full 24-hour day lasts while the time cycle runs. 24 gives one minute per in-game hour. Raise it for a slower day.")
NUMOS_SETTING(float, latitudeDegrees, 45.0f, "rtx.atmosphere.latitudeDegrees", -90.0f, 90.0f, 0,
  "The observer's latitude in degrees, positive north. It sets how high the sun climbs and how tilted its path is. At 0 (the equator) the sun passes almost straight overhead. High latitudes keep it low, with long, shallow sunrises and sunsets.")
NUMOS_SETTING(int32_t, dayOfYear, 80, "rtx.atmosphere.dayOfYear", 1, 365, 0,
  "The day of the year, from 1 to 365, which sets the season. 80 is the March equinox (sunrise due east, sunset due west, a 12-hour day), 172 the June solstice and 355 the December solstice.")
NUMOS_SETTING(float, northOffsetDegrees, 0.0f, "rtx.atmosphere.northOffsetDegrees", -360.0f, 360.0f, 0,
  "Rotates the sun's whole path so that north in the sky lines up with north in the game world. Adjust it until the sun rises in the direction the game treats as east.")
NUMOS_SETTING(float, seaLevelWorldKm, 0.0f, "rtx.atmosphere.seaLevelWorldKm", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.groundLevelWorldUnits. An existing value is converted automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, altitudeScale, 1.0f, "rtx.atmosphere.altitudeScale", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: a vertical-only scale is no longer supported. Set rtx.atmosphere.unitsPerMeter to the game's true scale instead. A value other than 1 is reported and ignored.")
NUMOS_SETTING(float, viewAltitudeKm, 0.0f, "rtx.atmosphere.viewAltitudeKm", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: folded into rtx.atmosphere.groundLevelWorldUnits. An existing value is converted automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, airDensity, 1.0f, "rtx.atmosphere.airDensity", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A multiplier on the density of air molecules. 1 is a clear Earth sky. Higher values give a deeper blue sky and redder sunsets.")
NUMOS_SETTING(float, aerosolDensity, 1.1f, "rtx.atmosphere.aerosolDensity", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A multiplier on the density of dust and haze particles. 1 is typical. Higher values give a hazier, whiter sky and a larger glow around the sun.")
NUMOS_SETTING(float, ozoneDensity, 1.0f, "rtx.atmosphere.ozoneDensity", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A multiplier on the density of the ozone layer. 1 is typical. Ozone gives the twilight sky its blue color.")
NUMOS_SETTING(float, planetRadius, 6371.0f, "rtx.atmosphere.planetRadius", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The planet's radius, in kilometers. 6371 is Earth.")
NUMOS_SETTING(float, atmosphereThickness, 100.0f, "rtx.atmosphere.atmosphereThickness", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The thickness of the atmosphere, in kilometers. 100 is Earth.")
NUMOS_SETTING(float, mieAnisotropy, 0.8f, "rtx.atmosphere.mieAnisotropy", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How strongly the haze scatters light forward, from -1 to 1. It sets the size and brightness of the glow around the sun. 0.8 is typical of Earth's haze. The sun's disc itself is drawn separately, at Sun Size.")
NUMOS_SETTING(Vector3, rayleighScattering, Vector3(5.802e-3f, 13.558e-3f, 33.1e-3f), "rtx.atmosphere.rayleighScattering", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The air's base scattering coefficients per color channel, per kilometer. They give the sky its blue color.")
NUMOS_SETTING(Vector3, mieScattering, Vector3(3.996e-3f, 3.996e-3f, 3.996e-3f), "rtx.atmosphere.mieScattering", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The haze's base scattering coefficients per color channel, per kilometer.")
NUMOS_SETTING(Vector3, mieAbsorption, Vector3(4.4e-3f, 4.4e-3f, 4.4e-3f), "rtx.atmosphere.mieAbsorption", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The haze's base absorption coefficients per color channel, per kilometer. Real haze absorbs about as much light as it scatters. Raising this relative to Mie Scattering darkens the haze, and making it differ between channels tints it: this is how dust becomes brown and dim, or smoke gray and dark, rather than only denser. Scaled by Aerosol Density.")
NUMOS_SETTING(Vector3, airTint, Vector3(1.0f, 1.0f, 1.0f), "rtx.atmosphere.airTint", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A per-channel multiplier on the air's scattering. 1, 1, 1 is Earth's air. Change it for an alien or polluted sky color. Weather can blend it.")
NUMOS_SETTING(Vector3, aerosolTint, Vector3(1.0f, 1.0f, 1.0f), "rtx.atmosphere.aerosolTint", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A per-channel multiplier on the haze's scattering and absorption together. 1, 1, 1 leaves the haze as configured. Lowering a channel makes the haze affect that color less, so 1, 0.8, 0.55 gives a warm dust storm. Weather and game integrations can set it.")
NUMOS_SETTING(Vector3, ozoneAbsorption, Vector3(0.650e-3f, 1.881e-3f, 0.085e-3f), "rtx.atmosphere.ozoneAbsorption", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The ozone layer's base absorption coefficients per color channel, per kilometer.")
NUMOS_SETTING(float, ozoneLayerAltitude, 25.0f, "rtx.atmosphere.ozoneLayerAltitude", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The height of the ozone layer's densest point, in kilometers.")
NUMOS_SETTING(float, ozoneLayerWidth, 15.0f, "rtx.atmosphere.ozoneLayerWidth", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The half-thickness of the ozone layer, in kilometers. Together with Ozone Density it sets the total amount of ozone.")
NUMOS_SETTING(Vector3, sunGroundColor, Vector3(0.0f, 0.0f, 0.0f), "rtx.atmosphere.sunGroundColor", 0.0f, 16.0f, 0,
  "The sunlight on the ground, relative to the sun 60 degrees up through clear air, per channel. For a game that sets its own sunlight color through the day (an orange evening sun, a dim overcast one): it replaces the air's transmittance for the sun's light on surfaces, so a low sun is as bright and as colored as the game draws it. The sky, the clouds and the haze keep their physical sunlight. 0, 0, 0 (default) leaves the sunlight physical.")
NUMOS_SETTING(Vector3, sunIlluminance, Vector3(15.0f, 15.0f, 15.0f), "rtx.atmosphere.sunIlluminance", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The sun's base color and brightness. The night sky (moons, stars, airglow) keeps its physical light.")
NUMOS_SETTING(bool, radianceAutoScale, true, "rtx.atmosphere.radianceAutoScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Scales everything the sky outputs by a power of two that follows the light level, so a night sky, which is about a hundred-millionth as bright as the day sky, keeps its precision in 16-bit render targets. Daylight always uses a scale of 1. Turn it off only for debugging: a moonless night then turns black in 16-bit targets.")
NUMOS_SETTING(float, multiScatterPhysicalStrength, 1.0f, "rtx.atmosphere.multiScatterPhysicalStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Blends between a simple approximation of light that scatters many times in the air (0) and the physical calculation (1). 1 gives a natural gradient from the zenith to a warm horizon. Lower values flatten the gradient and turn the horizon bluer.")
NUMOS_SETTING(float, multiScatterStrength, 1.0f, "rtx.atmosphere.multiScatterStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: the multiple scattering is always physical. Save the config again to stop the notice.")
NUMOS_SETTING(float, sunsetSaturation, 1.0f, "rtx.atmosphere.sunsetSaturation", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: color grading belongs in the tonemapper. Save the config again to stop the notice.")
NUMOS_SETTING(float, skyIndirectRadianceScale, 1.0f, "rtx.atmosphere.skyIndirectRadianceScale", 0.0f, NUMOS_NO_MAX, 0,
  "A multiplier on the sky light that reaches surfaces through diffuse bounces. 1 is physical. Raise it when shaded areas look too dull next to sunlit ones. Reflections and the visible sky keep their physical brightness, so reflections still match the sky.")
NUMOS_SETTING(bool, nightSkyStars, true, "rtx.atmosphere.nightSkyStars", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws the real night sky: about 25,700 catalogue stars as points and the fainter stars as the Milky Way, at their real brightness and color. The stars turn with the date, time and latitude, dim and redden near the horizon, twinkle, and light the clouds and the ground. Needs the night sky data files. Turn it off for a game that draws its own stars.")
NUMOS_SETTING(bool, cloudDiskAureole, true, "rtx.atmosphere.cloudDiskAureole", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws the glow (aureole) that forms around the sun and the moons behind thin cloud, where cloud droplets bend light a few degrees off its path. Behind thin cloud the disc becomes a bright glow, and behind thicker cloud only the glow remains. Off, the disc is only dimmed.")
NUMOS_SETTING(float, cloudDropletDiameter, 20.0f, "rtx.atmosphere.cloudDropletDiameter", 5.0f, 50.0f, 0,
  "The typical cloud droplet size, in micrometers, from 5 to 50. 20 is typical of stratocumulus. Smaller droplets, as in fresh cumulus and fog, give a wider glow around the sun and the moons.")
NUMOS_SETTING(float, nightGainStops, 0.0f, "rtx.atmosphere.nightGainStops", 0.0f, 16.0f, 0,
  "Night Gain, in stops. 0 is physical. Brightens all natural night light together (the moons, the moonlit sky, starlight, airglow) so the sky, clouds and ground stay consistent. Star Gain, Moonlight Gain and Moon Disc Gain adjust the stars and the moons on top of it.\nSmall values, about +1 to +3, make up for the eye's dark adaptation, which a display cannot reproduce, so a physical night looks darker on screen than in reality. Large values, up to +10 and beyond, balance the night against a game whose own lights are much brighter than physical.\nThe sun, twilight and lightning are not changed, and the gain fades in through twilight so the sky never brightens after sunset.")
NUMOS_SETTING(float, starGainStops, 0.0f, "rtx.atmosphere.starGainStops", -16.0f, 16.0f, 0,
  "Star Gain, in stops, on top of Night Gain. 0 adds nothing. Brightens or dims the stars and the Milky Way, and the starlight on the sky, clouds and ground, without changing the moons. Raise it to show more stars on a moonlit night or under a game whose own lights are bright.\nLike Night Gain, it does nothing by day and fades in through twilight.")
NUMOS_SETTING(float, moonlightGainStops, 0.0f, "rtx.atmosphere.moonlightGainStops", -16.0f, 16.0f, 0,
  "Moonlight Gain, in stops, on top of Night Gain. 0 adds nothing. Brightens or dims everything the moons light: their light on the scene, the moonlit sky and clouds, and their discs. The stars are not changed. Lower it when a raised Night Gain makes the moonlight too strong next to the stars.\nLike Night Gain, it does nothing by day and fades in through twilight.")
NUMOS_SETTING(float, moonDiscGainStops, 0.0f, "rtx.atmosphere.moonDiscGainStops", -16.0f, 16.0f, 0,
  "Moon Disc Gain, in stops, on top of Moonlight Gain. 0 adds nothing. Brightens or dims only the visible moon discs, not the light they give, so a blown-out moon can be tamed without darkening the moonlit scene.\nLike Night Gain, it does nothing by day and fades in through twilight.")
NUMOS_SETTING(float, starScintillation, 1.0f, "rtx.atmosphere.starScintillation", 0.0f, 4.0f, 0,
  "How strongly the stars twinkle, relative to a typical night (1). Stars near the horizon twinkle most and can flash colors, while high stars stay steady. 0 turns twinkling off.")
NUMOS_SETTING(float, directionalLightRadianceScale, 1.0f, "rtx.atmosphere.directionalLightRadianceScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A multiplier on the brightness of the sun and moon lights the sky adds to the scene. Adjust it if sunlight and moonlight on surfaces read too bright or too dim overall.")
NUMOS_SETTING(bool, realMoonEnabled, true, "rtx.atmosphere.realMoonEnabled", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws Earth's Moon where it really is for the configured date, time and latitude. Its phase, brightness, earthshine and eclipses follow from where the sun is. It lights the sky, the clouds and the ground. Turn it off for a game that places its own moon with rtx.atmosphere.moon0-3.")
NUMOS_SETTING(float, realMoonAngularDiameter, 0.518f, "rtx.atmosphere.realMoonAngularDiameter", 0.05f, 20.0f, 0,
  "The drawn size of the real moon, in degrees. 0.518 is the Moon's real size. A larger disc gives the same total moonlight, so its surface looks dimmer.")
NUMOS_SETTING(int32_t, calendarYear, 2026, "rtx.atmosphere.calendarYear", 1900, 2100, 0,
  "The year of the date the sky is drawn for, used with Day of Year and Time of Day. The real moon's position and phase, and the stars, follow it.")
NUMOS_SETTING(bool, cloudEnabled, true, "rtx.atmosphere.cloudEnabled", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws the clouds.")
NUMOS_SETTING(float, cloudDensity, 20.0f, "rtx.atmosphere.cloudDensity", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How dense and opaque the clouds are. Higher values give darker, more solid clouds.")
NUMOS_SETTING(float, cloudAltitude, 1.3f, "rtx.atmosphere.cloudAltitude", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudBaseHeightMeters. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(Vector3, cloudColor, Vector3(0.89f, 0.92f, 1.0f), "rtx.atmosphere.cloudColor", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The base color of the clouds.")
NUMOS_SETTING(float, cloudWindSpeed, 0.02f, "rtx.atmosphere.cloudWindSpeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How fast the clouds drift, in kilometers per second.")
NUMOS_SETTING(float, cloudWindDirection, 45.0f, "rtx.atmosphere.cloudWindDirection", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The direction the clouds drift toward, in degrees (0 = +X, 90 = +Z).")
NUMOS_SETTING(bool, cloudRandomStart, true, "rtx.atmosphere.cloudRandomStart", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Starts the clouds at a random place in their drift and evolution when the renderer starts, so each session opens on a different sky. Turn it off for identical clouds on every start, for example to compare captures. Switching it off returns the clouds to that fixed start, and switching it on picks a new random place. A seed with clocks sets the clouds' place either way.")
NUMOS_SETTING(float, nubis3JitterAnimateKm, 1.0e9f, "rtx.atmosphere.nubis3JitterAnimateKm", 0.0f, NUMOS_NO_MAX, 0,
  "The distance, in kilometers, beyond which the cloud sampling noise stops changing every frame. By default it never stops. Lower values make distant cloud noise hold still on screen instead of shimmering.")
NUMOS_SETTING(float, cloudEvolutionSpeed, 0.002f, "rtx.atmosphere.cloudEvolutionSpeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How fast cloud detail rises through each cloud, in kilometers per second, which makes cumulus look like it is building. It does not move the clouds themselves. 0 stops the rise.")
NUMOS_SETTING(float, cloudBoilSpeed, 0.002f, "rtx.atmosphere.cloudBoilSpeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How fast cloud detail is sheared downwind, in kilometers per second. The tops stream downwind while the bases stay put. 0 turns the shear off.")
NUMOS_SETTING(float, cloudShadowStrength, 1.0f, "rtx.atmosphere.cloudShadowStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How strongly the clouds shade the sunlight on the ground and in the air, from 0 to 1. 1 is physical and 0 removes cloud shadows.")
NUMOS_SETTING(bool, cloudProfilingLog, false, "rtx.atmosphere.cloudProfilingLog", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Writes cloud GPU timings to the log every 120 frames.")
NUMOS_SETTING(int32_t, cloudProfilingMode, 0, "rtx.atmosphere.cloudProfilingMode", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "A cloud diagnostic mode. 0: Normal. 9: Reference, a slow, exact path tracer for the cloud lighting, for comparing against the normal mode.")
NUMOS_SETTING(uint32_t, cloudViewSamples, 32, "rtx.atmosphere.cloudViewSamples", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The base number of march steps through the cloud layer, from 1 to 32, used while Cloud Step Spacing is 0. Higher values look better and cost more GPU time.")
NUMOS_SETTING(float, cloudThickness, 3.05f, "rtx.atmosphere.cloudThickness", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudDepthMeters. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudSkyAmbientCloudOcclusionStrength, 1.0f, "rtx.atmosphere.cloudSkyAmbientCloudOcclusionStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much the clouds change the sky light in the air, from 0 to 1: they hide the sky behind them and add their own scattered light. 1 is physical. 0 ignores cloud cover and is meant for debugging.")
NUMOS_SETTING(uint32_t, cloudMultiScatterOctaves, 3, "rtx.atmosphere.cloudMultiScatterOctaves", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How many orders of light scattering inside the clouds are approximated, from 1 to 4. 3 is a good balance. 1 keeps only light scattered once, which makes cloud interiors dark.")
NUMOS_SETTING(float, cloudTypeMean, 0.0f, "rtx.atmosphere.cloudTypeMean", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The average cloud type across the sky, from 0 to 1: 0 is stratus, 0.5 stratocumulus and 1 cumulus.")
NUMOS_SETTING(float, cloudTypeSpread, 0.54f, "rtx.atmosphere.cloudTypeSpread", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much the cloud type varies across the sky, from 0 (the same everywhere) to 1 (the full range).")
NUMOS_SETTING(float, cloudTypeNoiseScale, 0.0034f, "rtx.atmosphere.cloudTypeNoiseScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How large the regions of different cloud type are. Smaller values give larger regions.")
NUMOS_SETTING(float, cloudCoverageMean, 0.54f, "rtx.atmosphere.cloudCoverageMean", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The average share of the sky covered by cloud, from 0 (clear) to 1 (overcast).")
NUMOS_SETTING(float, cloudCoverageSpread, 0.0f, "rtx.atmosphere.cloudCoverageSpread", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much the cloud coverage varies across the sky, from 0 (the same everywhere) to 1 (the full range).")
NUMOS_SETTING(float, cloudCoverageNoiseScale, 0.00257732f, "rtx.atmosphere.cloudCoverageNoiseScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How large the regions of different coverage are. Smaller values give larger regions.")
NUMOS_SETTING(float, cloudNoiseTileKm, 12.0f, "rtx.atmosphere.cloudNoiseTileKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far, in kilometers, the cloud detail pattern runs before it repeats. Smaller values show repetition more. Larger values give coarser detail. 6 to 24 works well.")
NUMOS_SETTING(bool, cloudHexTilingEnable, true, "rtx.atmosphere.cloudHexTilingEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Hides repetition in the cloud pattern by blending randomly offset, rotated and mirrored copies of it. Turn it off only to see the plain repeating pattern.")
NUMOS_SETTING(float, cloudCellSizeKm, 3.65f, "rtx.atmosphere.cloudCellSizeKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The average size of a cloud cluster, in kilometers, from 0.5 to 6. Smaller values give many small clouds, larger values fewer and broader banks.")
NUMOS_SETTING(float, cloudColumnTopVariation, 0.45f, "rtx.atmosphere.cloudColumnTopVariation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much cloud tops vary in height, from 0 to 1. 0 puts all tops at one height, a flat deck. Higher values give a varied skyline.")
NUMOS_SETTING(float, cloudColumnTopShape, 0.4f, "rtx.atmosphere.cloudColumnTopShape", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How cloud tops rise, from 0.1 to 2. Low values let thin cluster edges tower too, for blockier clouds. High values let only dense cores rise, for domed tops and feathered edges.")
NUMOS_SETTING(float, cloudColumnBaseVariation, 0.12f, "rtx.atmosphere.cloudColumnBaseVariation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much cloud bases rise and fall, as a share of the layer depth, from 0 to 0.4. 0 gives perfectly flat bases.")
NUMOS_SETTING(float, cloudColumnFeather, 0.35f, "rtx.atmosphere.cloudColumnFeather", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How soft the edges of cloud clusters are, from 0.05 to 1. Low values give crisp, solid clouds. High values give soft, wispy edges.")
NUMOS_SETTING(float, nvdfNominalCoverage, 0.0f, "rtx.atmosphere.nvdfNominalCoverage", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The cloud coverage the cloud shape field is built for, from 0 to 1. 0 (Auto) follows the current coverage and rebuilds the field in the background when it changes. A fixed value is meant for debugging and look tuning.")
NUMOS_SETTING(float, nvdfProfileDepthKm, 0.12f, "rtx.atmosphere.nvdfProfileDepthKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far into a cloud, in kilometers, its density takes to build up from the edge, from 0.1 to 3. Small values give dense, hard-edged clouds. Large values give soft, translucent edges.")
NUMOS_SETTING(float, nvdfCoverageOffsetKm, 0.2f, "rtx.atmosphere.nvdfCoverageOffsetKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much the clouds grow or shrink, in kilometers, per unit of coverage change from the coverage the shape field was built for, from 0 to 4. Higher values make coverage changes grow clouds faster, so they merge sooner at high coverage.")
NUMOS_SETTING(float, nubis3ErosionStrength, 0.58f, "rtx.atmosphere.nubis3ErosionStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How strongly the detail noise carves into the clouds, from 0 to 2. 0 gives smooth blobs, 1 the standard look and higher values ragged, heavily carved clouds.")
NUMOS_SETTING(float, cloudBodyBillowStrength, 2.0f, "rtx.atmosphere.cloudBodyBillowStrength", 0.0f, 3.0f, 0,
  "How far the billows push the cloud surface in and out, as a multiple of Billow Size. 0 gives smooth towers. Changing it rebuilds the cloud shape field.")
NUMOS_SETTING(float, cloudBodyBillowSizeKm, 1.2f, "rtx.atmosphere.cloudBodyBillowSizeKm", 0.2f, 4.0f, 0,
  "The size of the largest billows, in kilometers. Three finer sizes follow at a half, a quarter and an eighth of it. Keep the finest above about 0.1 km. Changing it rebuilds the cloud shape field.")
NUMOS_SETTING(float, cloudCurlStrengthKm, 0.12f, "rtx.atmosphere.cloudCurlStrengthKm", 0.0f, 1.0f, 0,
  "How far, in kilometers, the detail is swirled sideways at the cloud base. It tears the base into wind-torn wisps and keeps the detail from looking stamped on. 0 turns it off.")
NUMOS_SETTING(float, cloudDiffuseSunStrength, 0.0f, "rtx.atmosphere.cloudDiffuseSunStrength", 0.0f, 1.0f, 0,
  "How much sunlight reaches the shaded parts of clouds after passing through the cloud above them, from 0 to 1. 0 keeps deep shadows under and between clouds. 1 lights gray, overcast or stormy skies the way thick cloud passes light, neutral gray rather than blue. The overcast, drizzle and storm weather presets set 1.")
NUMOS_SETTING(float, cloudBodyBillowGain, 0.65f, "rtx.atmosphere.cloudBodyBillowGain", 0.0f, 1.0f, 0,
  "The strength of each finer billow size relative to the one above it. 0.5 lets the large billows dominate, for smooth lobes. Toward 0.8, small billows are nearly as strong as large ones, for a cauliflower look. Changing it rebuilds the cloud shape field.")
NUMOS_SETTING(float, cloudLightingLodThreshold, 0.05f, "rtx.atmosphere.cloudLightingLodThreshold", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Saves GPU time by reusing the lighting of nearby cloud samples for samples that barely show, deep inside a cloud or far away, from 0 to 0.25. 0 lights every sample. Raise it for speed. Too high a value can flatten cloud shading.")
NUMOS_SETTING(float, nvdfStepScale, 0.95f, "rtx.atmosphere.nvdfStepScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far the cloud march jumps through empty air, as a share of the distance to the nearest cloud, from 0 to 0.95. Higher values save GPU time, especially toward the horizon. 0 steps evenly. Lower it if cloud outlines show onion-like banding.")
NUMOS_SETTING(float, nubis3AdaptiveStepKm, 0.025f, "rtx.atmosphere.nubis3AdaptiveStepKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The smallest cloud march step, in kilometers, from 0 to 0.2. Steps start this fine near the camera to resolve close detail and grow with distance. 0 uses an even step length everywhere.")
NUMOS_SETTING(float, cloudViewStepKm, 0.25f, "rtx.atmosphere.cloudViewStepKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The target spacing of cloud samples, in kilometers, from 0 to 4. Larger spacing saves GPU time but can lose detail or miss thin clouds. Max Cloud Samples separately limits the steps per ray. 0 uses the fixed step count of Cloud View Samples.")
NUMOS_SETTING(uint32_t, cloudViewSamplesMax, 128, "rtx.atmosphere.cloudViewSamplesMax", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The maximum number of march steps per ray through the main cloud layer, from 2 to 256. Rays that leave the clouds or become opaque stop earlier. Lower it to limit the worst-case GPU cost. It has no effect while Cloud Step Spacing is 0.")
NUMOS_SETTING(bool, lightningEnable, true, "rtx.atmosphere.lightningEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Turns lightning on or off. While on, Lightning Strikes per Minute sets how often it strikes, and the storm weather presets raise that rate. Turn it off to silence lightning everywhere, including the storm presets and the Test Strike button.")
NUMOS_SETTING(float, lightningStrikesPerMinute, 0.0f, "rtx.atmosphere.lightningStrikesPerMinute", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The average number of lightning strikes per minute, from 0 to 60. The gaps between strikes are random, so strikes cluster and pause naturally. 0 means no automatic strikes. Test Strike still works.")
NUMOS_SETTING(float, lightningLuminousIntensity, 2e8f, "rtx.atmosphere.lightningLuminousIntensity", 0.0f, NUMOS_NO_MAX, 0,
  "The peak brightness of a lightning flash, in candela. It drives the glow in the clouds, the glow in the haze and the light on the scene. The default is realistic: a flash lights the ground a few kilometers away like a dim overcast day, outshines everything at night, and is barely visible against a daylit cloud. Raise it for a dramatic daytime storm.")
NUMOS_SETTING(bool, lightningSceneLight, true, "rtx.atmosphere.lightningSceneLight", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Adds each flash to the scene as a light at the strike. Off, the flash lights only the clouds and the air.")
NUMOS_SETTING(float, lightningFlashIntensity, 50.0f, "rtx.atmosphere.lightningFlashIntensity", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.lightningLuminousIntensity. Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, lightningSceneLightIntensity, 2000.0f, "rtx.atmosphere.lightningSceneLightIntensity", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.lightningLuminousIntensity (its strength) and rtx.atmosphere.lightningSceneLight (on or off). Ignored. Save the config again to stop the notice.")
NUMOS_SETTING(float, lightningRangeKm, 15.0f, "rtx.atmosphere.lightningRangeKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The farthest distance from the camera a strike can land, in kilometers, from 1.5 to 30. Strikes spread evenly over the area between 1 km and this distance.")
NUMOS_SETTING(Vector3, lightningColor, Vector3(0.72f, 0.78f, 1.0f), "rtx.atmosphere.lightningColor", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The color of a lightning flash, in linear RGB, for both the cloud glow and the scene light. Only the hue counts. The brightness is set by Lightning Luminous Intensity.")
NUMOS_SETTING(float, cloudPhaseG1, 0.8f, "rtx.atmosphere.cloudPhaseG1", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How strongly clouds scatter light forward. It creates the bright silver lining at the edges of clouds in front of the sun.")
NUMOS_SETTING(uint32_t, cloudSunOctaveCount, 6, "rtx.atmosphere.cloudSunOctaveCount", 1, 8, 0,
  "How many orders of sunlight scattering inside the clouds are approximated, from 1 to 8. Dense clouds (high Cloud Density) need more to stay bright inside.")
NUMOS_SETTING(float, cloudSunOctaveA, 0.45f, "rtx.atmosphere.cloudSunOctaveA", 0.0f, 1.0f, 0,
  "How much less each further order of scattered sunlight is dimmed by the cloud. Lower values let more light through, for brighter, softer cloud interiors.")
NUMOS_SETTING(float, cloudSunOctaveB, 0.55f, "rtx.atmosphere.cloudSunOctaveB", 0.0f, 1.0f, 0,
  "How much each further order of scattered sunlight contributes. Higher values add more scattered light overall. Keep it at or below Octave A to stay plausible.")
NUMOS_SETTING(float, cloudSunOctaveC, 0.5f, "rtx.atmosphere.cloudSunOctaveC", 0.0f, 1.0f, 0,
  "How directional each further order of scattered sunlight is. Lower values spread the later orders more evenly in all directions.")
NUMOS_SETTING(float, fogNearFadeMeters, 40.0f, "rtx.atmosphere.fogNearFadeMeters", 0.0f, 1000.0f, 0,
  "A clear zone around the camera for ground-level fog. The height fog and cloud layer 2 fade in from nothing at the camera to full density at this distance, so the player's surroundings stay readable in thick fog. It is a readability aid, not physical. The v3 haze has its own, Haze Near Clear Zone, and ignores this one. 0 turns it off.")
NUMOS_SETTING(float, groundAlbedo, 0.3f, "rtx.atmosphere.groundAlbedo", 0.0f, 1.0f, 0,
  "The share of light the ground reflects. Light bounced off the ground brightens the lower sky, lights cloud bases from below and, in the v3 haze, lights the fog from underneath. Set it to the scene's typical ground: snow lights cloud bases more than forest or sea.")
NUMOS_SETTING(float, cloudGroundAlbedo, 0.2f, "rtx.atmosphere.cloudGroundAlbedo", 0.0f, 1.0f, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.groundAlbedo. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(bool, cloudSecondaryLutEnable, true, "rtx.atmosphere.cloudSecondaryLutEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Gives reflections and indirect light their clouds from a small sky dome rebuilt every frame instead of marching the clouds per ray. This saves a lot of GPU time on cloudy skies. Off, reflections and indirect light see a cloudless sky.")
NUMOS_SETTING(float, cloudHistoryDepthTolerance, 0.1f, "rtx.atmosphere.cloudHistoryDepthTolerance", 0.0f, 1.0f, 0,
  "How different the distance to the surface behind a cloud pixel may be for the cloud filters to still reuse a sample there, as a share of that distance. Lower values reject more history next to moving objects, which avoids smearing at the cost of more noise.")
NUMOS_SETTING(float, cloudTemporalHistoryWeight, 0.95f, "rtx.atmosphere.cloudTemporalHistoryWeight", 0.0f, 0.98f, 0,
  "How much of the previous frames the cloud filter keeps while the camera or the clouds move. 0.95 averages about 20 frames. Higher values hide more noise but smear more in motion. 0 turns the filter off and shows the raw, noisy march.")
NUMOS_SETTING(int32_t, cloudTemporalStillSamples, 64, "rtx.atmosphere.cloudTemporalStillSamples", 1, 1024, 0,
  "How many frames each cloud pixel averages while the view and the clouds are still. Higher values give calmer still images but take longer to settle after a change the filter does not detect.")
NUMOS_SETTING(int32_t, cloudTemporalInCloudMinFrames, 6, "rtx.atmosphere.cloudTemporalInCloudMinFrames", 0, 64, 0,
  "The shortest history, in frames, the cloud filter keeps inside a cloud or fog bank while the camera moves. There the filter shortens its history to stop the in-cloud glow from trailing, and at speed it could drop to one or two frames, which showed as blotchy noise while moving through cloud and ground fog. Higher is calmer but trails more. 0 removes the floor.")
NUMOS_SETTING(bool, cloudTemporalSmoothLagGradient, true, "rtx.atmosphere.cloudTemporalSmoothLagGradient", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Inside a cloud the filter decides how much trailing it can afford from how fast the image changes across the screen. With this on it measures that change on a slightly blurred history and allows up to 64 instead of 16 pixels of trailing on smooth in-cloud glow, so the measurement's own noise no longer cuts the history short. Off uses the raw history.")
NUMOS_SETTING(bool, cloudTemporalStableDepth, true, "rtx.atmosphere.cloudTemporalStableDepth", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Inside a cloud or fog bank the cloud filter finds last frame's image at the cloud's average depth, which in-cloud wobbles by tens of percent from frame to frame and makes the history swim. With this on, such pixels use a depth averaged over time instead, so the history holds still while the camera moves. The cloud depth handed to the haze is that steadier one too. Off uses this frame's depth.")
NUMOS_SETTING(int32_t, cloudWeatherJumpResetFrames, 4, "rtx.atmosphere.cloudWeatherJumpResetFrames", 0, 30, 0,
  "When the weather changes in a frame or two (a preset switch with no or a very short ease), the cloud filter drops nearly all of its history for this many frames, so the whole sky takes on the new weather together instead of patch by patch, with stale patches and blocky fill. A gradual ease does not trigger it. 0 turns it off.")
NUMOS_SETTING(int32_t, cloudMarchRate, 0, "rtx.atmosphere.cloudMarchRate", 0, 4, 0,
  "How many cloud pixels are marched each frame. The others are rebuilt from neighbouring samples and the cloud filter's history.\n0: Auto, chosen from the render and output resolution: quarter rate at native resolution and mild upscaling with at least 720 render lines, full rate otherwise.\n1: Full, every pixel every frame.\n2: Quarter, one pixel of each 2x2 block per frame, for a quarter of the cost. A still view looks the same as at full rate.\n3: Sixteenth, one pixel of each 4x4 block per frame, for a sixteenth of the cost. Noisy and soft in motion.\n4: Half, every other pixel in a checkerboard each frame, for about half of the cost. Auto picks it only with Cloud March Half Auto on.\nThe half, quarter and sixteenth rates need Cloud Temporal History Weight above 0.")
NUMOS_SETTING(bool, cloudFullRateInsideCloud, true, "rtx.atmosphere.cloudFullRateInsideCloud", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "With Cloud March Rate on Auto, marches every cloud pixel every frame while the camera moves inside a cloud layer (including a ground fog bank made with layer 2), and for a second after. There the filter can keep only a short history, so the quarter rate leaves about one sample per pixel and the cloud looks blotchy in motion. It costs up to four times the cloud march's GPU time while it is active. Off keeps Auto's usual rate.")
NUMOS_SETTING(int32_t, cloudQuarterMarchSchedule, 2, "rtx.atmosphere.cloudQuarterMarchSchedule", 0, 3, 0,
  "How the GPU runs the quarter-rate cloud march. It has no effect at other march rates.\n0: One pass.\n1: Split: three passes (the march, a rebuild of every pixel, and a march of the few pixels at object edges that no sample covers), reading neighboring samples across the passes' tiles. The image is very close to One pass.\n2: Split, exact (default): the split passes arranged to give exactly the One pass image.\n3: Split with full-precision samples, for diagnosing the difference between 1 and 2.")
NUMOS_SETTING(bool, cloudCrossTileFillShortHistory, true, "rtx.atmosphere.cloudCrossTileFillShortHistory", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "With Quarter March Schedule 2 (Split, exact), cloud pixels with almost no history (after a weather switch, a camera cut or a reveal) fill from the samples around them across the march's 16-pixel tiles instead of inside their own tile. Inside one tile that fill is a single flat blur, which shows as square blocks until the history builds up. Pixels with a history keep the exact schedule's image. Off keeps every pixel inside its tile.")
NUMOS_SETTING(bool, cloudEmptyPixelSkip, true, "rtx.atmosphere.cloudEmptyPixelSkip", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Skips the cloud filter's work on pixels with no cloud this frame or last frame, such as clear sky and terrain under the deck. The only visible change is that a pixel a cloud has just left clears up to a frame sooner. Turn it off to compare.")
NUMOS_SETTING(bool, cloudSkipUnseenTiles, false, "rtx.atmosphere.cloudSkipUnseenTiles", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Leaves out the cloud work on the parts of the screen that show only surfaces in front of the clouds: a whole room, or the ground outdoors. This frame's own depth decides, so clouds are there in the same frame a door opens on the sky. The picture stays the same. It works with Cloud March Rate at half, quarter or sixteenth rate (Auto often picks one), not at full rate or with Quarter March Schedule 0. Reflections and the sky's light do not use these passes and are not affected.")
NUMOS_SETTING(bool, cloudMarchEarlyExit, false, "rtx.atmosphere.cloudMarchEarlyExit", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Stops each cloud ray once 3% of the light behind the cloud still gets through, instead of 1%, so thick cloud cores cost fewer steps. The result is rescaled so an opaque core stays opaque.")
NUMOS_SETTING(bool, cloudLightingLodByDistance, true, "rtx.atmosphere.cloudLightingLodByDistance", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Raises Cloud Lighting LOD Threshold with distance: unchanged within 20 km, four times the threshold from 60 km. Far clouds reuse their lighting more often, which saves GPU time; their billows can look slightly softer.")
NUMOS_SETTING(float, cloudMarchRayBudgetMillions, 0.0f, "rtx.atmosphere.cloudMarchRayBudgetMillions", 0.0f, NUMOS_NO_MAX, 0,
  "With Cloud March Rate on Auto, the most cloud rays a frame may march, in millions. Past it Auto marches a sparser pattern (a quarter, then a sixteenth of the pixels), so high render resolutions cost no more than this. Sparser patterns are noisier in motion. 0 turns the budget off.")
NUMOS_SETTING(bool, cloudQuarterMarch, true, "rtx.atmosphere.cloudQuarterMarch", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudMarchRate (2 = Quarter, 1 = Full, 0 = Auto). An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(bool, cloudSixteenthMarch, false, "rtx.atmosphere.cloudSixteenthMarch", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudMarchRate = 3 (Sixteenth). An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudSpatialDenoise, 0.1f, "rtx.atmosphere.cloudSpatialDenoise", 0.0f, 1.0f, 0,
  "An edge-aware blur on the clouds after the temporal filter, for the noise left where there is little history, such as while flying or inside a cloud. The value is the brightness difference, as a share, that still gets smoothed: 0.1 is about 10%. It changes only the displayed image, not the history. 0 turns it off.")
NUMOS_SETTING(bool, cloudShadowMapEnable, true, "rtx.atmosphere.cloudShadowMapEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Stores the clouds' shading toward the sun in a shadow map, rebuilt as the sun moves, instead of marching toward the sun for every cloud sample. It is much faster. Turn it off only to compare against the slow reference.")
NUMOS_SETTING(float, cloudShadowMapWindowKm, 6.0f, "rtx.atmosphere.cloudShadowMapWindowKm", 1.0f, 50.0f, 0,
  "The half-width, in kilometers, of the most detailed cloud shadow map level around the camera. Each further level is about 3.3 times wider, and the last reaches the horizon.")
NUMOS_SETTING(float, cloudShadowMapRebakeDegrees, 0.1f, "rtx.atmosphere.cloudShadowMapRebakeDegrees", 0.0f, 10.0f, 0,
  "How many degrees the sun has to move before the finest level of the cloud shadow map is rebuilt. The wider and coarser levels wait longer, up to Shadow Map Max Lag. The map is also rebuilt when the camera moves a quarter of its width or the clouds change. 0 rebuilds it continuously.")
NUMOS_SETTING(int32_t, cloudShadowMapBakeRowsPerFrame, 32, "rtx.atmosphere.cloudShadowMapBakeRowsPerFrame", 8, 256, 0,
  "Cloud shadow map rebuilds are spread over several frames, this many rows (out of 256) per frame. Lower values make frames cheaper but follow a moving sun or camera more slowly.")
NUMOS_SETTING(float, cloudShadowMapMaxLagDegrees, 0.25f, "rtx.atmosphere.cloudShadowMapMaxLagDegrees", 0.0f, 10.0f, 0,
  "While the sun moves fast, such as with a sped-up time cycle, the shadow map is rebuilt faster so it trails the sun by at most this many degrees. With a slow sun it costs nothing extra. 0 always uses Bake Rows per Frame.")
NUMOS_SETTING(int32_t, cloudPerformancePreset, 0, "rtx.atmosphere.cloudPerformancePreset", 0, 1, 0,
  "A switch for cloud shortcuts that are faster but look slightly different.\n0: Quality.\n1: Performance. Each cloud sample takes its sun shadow from a simpler shadow map. Fine billow detail is softer, and billow tops look slightly brighter when the sun is low.\nThe cloud march rate is set separately by Cloud March Rate.")
NUMOS_SETTING(int32_t, qualityLevel, 0, "rtx.atmosphere.qualityLevel", 0, 2, NUMOS_SETTING_NO_SEED,
  "Scales the GPU cost of the clouds and the haze for slower GPUs. It works on top of the other quality settings and changes none of them.\n0: High, the full quality.\n1: Medium. The clouds march a quarter of their pixels each frame at every resolution, and the near-field haze uses larger froxels and fewer depth slices. A still view looks nearly the same; in motion the clouds are slightly softer.\n2: Low. Medium's savings, plus the faster cloud sun shadows of Cloud Performance Preset 1, fewer cloud samples per ray and a coarser haze grid. Fine billow detail and sun shafts are softer.")
NUMOS_SETTING(int32_t, cloudSecondaryLutInterleaveMode, 2, "rtx.atmosphere.cloudSecondaryLutInterleaveMode", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much of the cloud reflection dome is updated each frame. The rest is at most a few frames old. The whole dome is still rebuilt when the clouds change noticeably or the camera cuts.\n0: All of it every frame.\n1: Half.\n2: A quarter.")
NUMOS_SETTING(bool, cloudSecondaryLutDriftInterleave, false, "rtx.atmosphere.cloudSecondaryLutDriftInterleave", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Keeps updating the cloud reflection dome in parts while the weather or the sun changes slowly. Without it any change, however small, updates the whole dome, so the saving is lost for as long as a weather transition lasts. A fast change still updates the whole dome every frame, and a sudden one (a weather command, switching a cloud layer on or off) starts it over at once instead of fading in. No effect with Cloud Reflection Interleave at 0.")
NUMOS_SETTING(int32_t, cloudDetailLodMode, 2, "rtx.atmosphere.cloudDetailLodMode", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Reads coarser levels of the cloud detail volume where the march's steps are long, which is cheaper on the GPU. With the default bias only long steps, far from the camera, read a coarser level, and the image barely changes.\n0: Off, full detail at every step.\n1: Off, the same as 0.\n2: On, by step length (default).")
NUMOS_SETTING(float, cloudDetailLodBias, -3.0f, "rtx.atmosphere.cloudDetailLodBias", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The blur bias used while Cloud Detail LOD Mode is on. Negative values keep more detail, positive values blur further. It has no effect while the mode is off.")
NUMOS_SETTING(float, cloudVoxelGridRebakeGranularityKm, 0.1f, "rtx.atmosphere.cloudVoxelGridRebakeGranularityKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far, in kilometers, the clouds or the camera have to move before the clouds count as changed. A change restarts the gradual updates of the reflection dome and the cloud history. 0 counts any movement.")
NUMOS_SETTING(bool, debugDispatchCloudRender, true, "rtx.atmosphere.debugDispatchCloudRender", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Diagnostic: runs the on-screen cloud pass. It is skipped anyway while the clouds or Cloud Render are off and no debug view is shown. Turn it off to measure the pass's cost. The clouds then freeze in place.")
NUMOS_SETTING(bool, debugDispatchCloudSkyTransmittance, true, "rtx.atmosphere.debugDispatchCloudSkyTransmittance", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Diagnostic: runs the small per-frame pass that measures how much the clouds hide the sky. Turn it off to measure its cost.")
NUMOS_SETTING(bool, debugDispatchSkyLuts, true, "rtx.atmosphere.debugDispatchSkyLuts", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Diagnostic: rebuilds the sky's lookup tables when the sun or the atmosphere changes. Turn it off to freeze them and measure their cost. The sky then stops following the sun.")
NUMOS_SETTING(bool, debugEnableSkyMissShading, true, "rtx.atmosphere.debugEnableSkyMissShading", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Diagnostic: shades rays that reach the sky. Turn it off to draw a flat gray sky and measure the cost of sky shading.")
NUMOS_SETTING(float, skyViewRebakeGranularityDeg, 0.1f, "rtx.atmosphere.skyViewRebakeGranularityDeg", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How many degrees the sun or a moon has to move before the sky is recalculated. 0.1 follows the sun smoothly at a small cost. 0 recalculates every frame while the sun moves. Other sky changes always recalculate at once.")
NUMOS_SETTING(float, skyViewAltitudeRebakeGranularityKm, 0.05f, "rtx.atmosphere.skyViewAltitudeRebakeGranularityKm", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How far, in kilometers, the camera has to climb or descend before the sky is recalculated for the new height. The default is 0.05 (50 m). 0 never recalculates for height, so the sky stays as seen from where it was last calculated.")
NUMOS_SETTING(bool, skyLutCacheKeySplitEnable, true, "rtx.atmosphere.skyLutCacheKeySplitEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Recalculates each part of the sky only when its own inputs change, so a moving sun updates only the small sky view table. The image is unchanged. Turn it off only to compare against recalculating everything together.")
NUMOS_SETTING(bool, cloudRenderRTEnable, true, "rtx.atmosphere.cloudRenderRTEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws the clouds where the camera sees the sky. Off, the directly visible sky is cloudless and the on-screen cloud pass is skipped, unless a debug view needs it. Reflections and indirect light still get their clouds from the reflection dome.")
NUMOS_SETTING(bool, cloudVoxelShadowsEnable, true, "rtx.atmosphere.cloudVoxelShadowsEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Casts cloud shadows from the cloud shadow map, on the air and on the ground. Off, there are no cloud shadows on either.")
NUMOS_SETTING(float, cloudShadowMarchStrength, 1.0f, "rtx.atmosphere.cloudShadowMarchStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: cloud shadows come from the clouds themselves. Use rtx.atmosphere.cloudShadowStrength to fade them. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudShadowFactorStrength, 1.0f, "rtx.atmosphere.cloudShadowFactorStrength", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: cloud shadows come from the clouds themselves. Use rtx.atmosphere.cloudShadowStrength to fade them. Save the config again to stop the notice.")
NUMOS_SETTING(bool, cloudLayer2Enable, false, "rtx.atmosphere.cloudLayer2Enable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws cloud layer 2: a flat layer such as ground fog, stratus, a high deck or dust. It is lit like the main deck, works at any height (including on the ground with the camera inside it) and is cut off by scene geometry. It shades and is shaded by the main deck when one lies between the other and the sun. Shadows on the ground and in the air come only from the main deck.")
NUMOS_SETTING(float, cloudLayer2Altitude, 5.5f, "rtx.atmosphere.cloudLayer2Altitude", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudLayer2BaseHeightMeters. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudLayer2Thickness, 2.0f, "rtx.atmosphere.cloudLayer2Thickness", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudLayer2DepthMeters. An existing value is migrated automatically. Save the config again to stop the notice.")
NUMOS_SETTING(float, cloudLayer2TypeMean, 0.6f, "rtx.atmosphere.cloudLayer2TypeMean", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How layer 2's density changes with height, from 0 to 1. 0 is stratus or fog, densest at the base and thinning toward a ragged top. 1 is cumulus-like, thin at the base and full by mid-height, with billowy rather than wispy detail.")
NUMOS_SETTING(float, cloudLayer2CoverageMean, 0.85f, "rtx.atmosphere.cloudLayer2CoverageMean", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The share of the area layer 2 covers, from 0 to 1. The layer is a sheet broken into patches a few kilometers across. Near 1 they merge into a closed sheet with a few holes. Independent of the main deck's coverage.")
NUMOS_SETTING(float, cloudLayer2TypeSpread, 1.0f, "rtx.atmosphere.cloudLayer2TypeSpread", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "How much layer 2's cloud type varies across the sky, from 0 to 1. Independent of the main deck.")
NUMOS_SETTING(float, cloudLayer2NoiseSeed, 1000.0f, "rtx.atmosphere.cloudLayer2NoiseSeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The seed for layer 2's patch layout. Different seeds give unrelated layouts.")
NUMOS_SETTING(float, cloudLayer2DensityScale, 0.65f, "rtx.atmosphere.cloudLayer2DensityScale", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Layer 2's density as a multiple of Cloud Density. At the default cloud density, 1 gives about 200 m of visibility inside a fog bank and 0.25 about 800 m.")
NUMOS_SETTING(Vector3, cloudLayer2Albedo, Vector3(1.0f, 1.0f, 1.0f), "rtx.atmosphere.cloudLayer2Albedo", 0.0f, 1.0f, 0,
  "The share of light layer 2's particles scatter rather than absorb, per color channel. 1, 1, 1 is water droplets, which absorb nothing. Lower values absorb, and because light scatters many times the color shifts far more than the value suggests. Dust is about 0.95, 0.9, 0.8. Smoke and soot are lower.")
NUMOS_SETTING(bool, cloudLayer2FollowCamera, false, "rtx.atmosphere.cloudLayer2FollowCamera", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Keeps layer 2's base at the camera's height plus Layer 2 Camera Offset instead of at Layer 2 Base Height, for a dust or fog layer the player always stands in, whatever the terrain height. Only the height follows the camera.")
NUMOS_SETTING(float, cloudLayer2CameraOffsetMeters, -30.0f, "rtx.atmosphere.cloudLayer2CameraOffsetMeters", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Layer 2's base relative to the camera while Layer 2 Follows Camera is on, in meters. Negative values put the base below the eye: -30 with a depth of 60 puts the camera in the middle of the layer.")
NUMOS_SETTING(uint32_t, cloudLayer2StepFloor, 8, "rtx.atmosphere.cloudLayer2StepFloor", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: layer 2 uses the main deck's step settings. Save the config again to stop the notice.")
NUMOS_SETTING(uint32_t, cloudLayer2StepMax, 32, "rtx.atmosphere.cloudLayer2StepMax", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated and ignored: layer 2 uses the main deck's step limit (rtx.atmosphere.cloudViewSamplesMax). Save the config again to stop the notice.")
NUMOS_SETTING(Vector3, cloudLayer2Color, Vector3(0.89f, 0.92f, 1.0f), "rtx.atmosphere.cloudLayer2Color", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: replaced by rtx.atmosphere.cloudLayer2Albedo. Layer 2 uses the main deck's Cloud Color with its own albedo. An existing value is migrated. Save the config again to stop the notice.")
NUMOS_SETTING(bool, cloudAltocumulusEnable, false, "rtx.atmosphere.cloudAltocumulusEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws altocumulus: thin broken clouds, patches of small soft cloudlets with clear sky between them, below the cirrus and above the other clouds. Like the cirrus it is a textured sheet rather than a marched volume, so it costs little. It casts a faint shadow and shows in reflections. Off, it costs nothing.")
NUMOS_SETTING(float, cloudAltocumulusBaseHeightMeters, 5500.0f, "rtx.atmosphere.cloudAltocumulusBaseHeightMeters", 0.0f, NUMOS_NO_MAX, 0,
  "The height of the sheet of thin broken clouds, in metres. Real ones form from about 2000 to 7000. Higher up the cloudlets look smaller.")
NUMOS_SETTING(float, cloudAltocumulusCoverageMean, 0.5f, "rtx.atmosphere.cloudAltocumulusCoverageMean", 0.0f, 1.0f, 0,
  "The share of the sky the patches of thin broken clouds take, from 0 to 1. The gaps between the cloudlets of a patch come on top. Toward the edge of a patch the cloudlets grow smaller and fewer.")
NUMOS_SETTING(float, cloudAltocumulusOpticalDepth, 0.5f, "rtx.atmosphere.cloudAltocumulusOpticalDepth", 0.0f, 5.0f, 0,
  "How opaque the thickest cloudlets are looking straight up. Around 0.3 is a faint veil of cloudlets the blue shows through, 1 is white, and above 2 they turn grey underneath.")
NUMOS_SETTING(float, cloudAltocumulusCellSizeMeters, 400.0f, "rtx.atmosphere.cloudAltocumulusCellSizeMeters", 20.0f, NUMOS_NO_MAX, 0,
  "The size of one cloudlet with the gap beside it, in metres. 200 gives the fine grains of cirrocumulus, 400 altocumulus, 1000 large loose lumps. Use one size for all weathers: while it changes, the whole pattern slides across the sky.")
NUMOS_SETTING(float, cloudAltocumulusRippleAmount, 0.3f, "rtx.atmosphere.cloudAltocumulusRippleAmount", 0.0f, 1.0f, 0,
  "How strongly the cloudlets line up in ripples, in the parts of the sky that have them. 0 leaves loose cloudlets everywhere.")
NUMOS_SETTING(float, cloudAltocumulusRippleDirection, 60.0f, "rtx.atmosphere.cloudAltocumulusRippleDirection", 0.0f, 360.0f, 0,
  "The compass direction the ripples follow one another in, in degrees. The rolls themselves lie across it.")
NUMOS_SETTING(float, cloudAltocumulusWindScale, 1.5f, "rtx.atmosphere.cloudAltocumulusWindScale", 0.0f, NUMOS_NO_MAX, 0,
  "How fast the thin broken clouds drift, as a multiple of Cloud Wind Speed and along Cloud Wind Direction.")
NUMOS_SETTING(float, cloudAltocumulusNoiseSeed, 1.0f, "rtx.atmosphere.cloudAltocumulusNoiseSeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Picks a different pattern of thin broken clouds. Changing it bakes the pattern again, which takes a fraction of a millisecond.")
NUMOS_SETTING(bool, cloudCirrusEnable, false, "rtx.atmosphere.cloudCirrusEnable", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws cirrus: thin, streaked ice cloud high above the other layers. It is a textured sheet rather than a marched volume, so it costs little, and from below it sits behind every other cloud. It lights up at sunset after the lower clouds have gone dark. It casts a faint shadow, stronger with a low sun, which Cloud Shadow Strength fades.")
NUMOS_SETTING(float, cloudCirrusBaseHeightMeters, 9500.0f, "rtx.atmosphere.cloudCirrusBaseHeightMeters", 0.0f, NUMOS_NO_MAX, 0,
  "The height of the cirrus sheet, in metres. Real cirrus forms from about 6000 to 13000.")
NUMOS_SETTING(float, cloudCirrusCoverageMean, 0.6f, "rtx.atmosphere.cloudCirrusCoverageMean", 0.0f, 1.0f, 0,
  "The share of the sky the cirrus patches cover, from 0 to 1. Low values leave a few isolated streaks, high values a sky combed with them.")
NUMOS_SETTING(float, cloudCirrusOpticalDepth, 0.25f, "rtx.atmosphere.cloudCirrusOpticalDepth", 0.0f, 3.0f, 0,
  "How opaque the streaks are looking straight up. Thin cirrus is around 0.1, thick cirrus around 1. The path through the sheet lengthens toward the horizon, so they grow more opaque there.")
NUMOS_SETTING(float, cloudCirrusStreakDirection, 30.0f, "rtx.atmosphere.cloudCirrusStreakDirection", 0.0f, 360.0f, 0,
  "The compass direction the streaks lie along, in degrees. Real streaks follow the high wind's shear, which can differ from the wind at the lower clouds.")
NUMOS_SETTING(float, cloudCirrusWindScale, 2.0f, "rtx.atmosphere.cloudCirrusWindScale", 0.0f, NUMOS_NO_MAX, 0,
  "How fast the cirrus drifts, as a multiple of Cloud Wind Speed and along Cloud Wind Direction. Winds are faster at this height, but the distance makes the drift look slow.")
NUMOS_SETTING(float, cloudCirrusNoiseSeed, 1.0f, "rtx.atmosphere.cloudCirrusNoiseSeed", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Picks a different pattern of streaks. Changing it bakes a new map.")
NUMOS_SETTING(float, cloudCirrusHaloStrength, 1.0f, "rtx.atmosphere.cloudCirrusHaloStrength", 0.0f, NUMOS_NO_MAX, 0,
  "The pale ring ice crystals draw 22 degrees from the sun or moon, red on its inner edge, with darker sky just inside it. It shows only where there is cirrus, so broken streaks give a broken ring. 0 removes it.")
NUMOS_SETTING(bool, cloudMarchHalfAuto, false, "rtx.atmosphere.cloudMarchHalfAuto", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "With Cloud March Rate on Auto, uses the half rate where Auto would otherwise march every cloud pixel because the quarter rate would show at that upscaling (DLSS Balanced and Performance) or below 720 render lines. It roughly halves the cloud march there; the clouds are a little noisier in motion. It never replaces the full rate inside a cloud layer while moving, or at Ultra Performance. Off keeps Auto's choice as it was.")
NUMOS_SETTING(int32_t, aerialPerspectiveFarLutInterval, 1, "rtx.atmosphere.aerialPerspectiveFarLutInterval", 1, 4, 0,
  "Spreads the work on the distant air's light (past the haze grid, out to the horizon) over this many frames: each frame redoes one of every this many rows of directions, in turn. That light is kept for directions around the camera rather than for the screen, so turning the camera changes nothing in it; only moving, the sun and the clouds do, and those then reach the distant air up to this many frames late. 1 redoes it all every frame.")
NUMOS_SETTING(int32_t, hazeLitMediumInterval, 1, "rtx.atmosphere.hazeLitMediumInterval", 1, 2, 0,
  "v3 haze: at 2, every other depth slice of the haze grid works out its light only every other frame and otherwise takes last frame's light at the same spot. Sun shaft edges, spots whose sun or sky light changed, lamps, the screen edges and the air next to surfaces are still worked out every frame. Saves up to about half of the haze's lighting work; in motion the reused light is blended from neighbouring cells, so drifting fog wisps and shaft edges can look a little softer. 1 works out every slice every frame.")
NUMOS_SETTING(bool, hazeSkipEmptyInterior, false, "rtx.atmosphere.hazeSkipEmptyInterior", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "v3 haze: in an interior whose air holds no fog (no Interior Fog Visibility, no fog from the game and no fog volume in range), leaves out the haze work that has nothing to light. In every interior it also refreshes the distant air's light only now and then, because no pixel shows it there. The picture is the same. The frame that brings fog into the room, or that leaves the interior, does all of the work again at once.")

NUMOS_MOON_SETTING(bool, enabled, false, "enabled", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "Draws this extra moon, placed by its elevation and rotation, for a game that drives its own moon. Turn rtx.atmosphere.realMoonEnabled off when it replaces the real moon. Its phase, light and earthshine follow from its position and the sun's, like the real moon's.")
NUMOS_MOON_SETTING(float, angularDiameter, 0.518f, "angularDiameter", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The moon's size in the sky, in degrees. 0.518 is the size of Earth's Moon. Its total light stays the same at any size, so a bigger disc has a dimmer surface.")
NUMOS_MOON_SETTING(float, angularRadius, 0.518f, "angularRadius", NUMOS_NO_MIN, NUMOS_NO_MAX, NUMOS_SETTING_NO_SAVE,
  "Deprecated: renamed angularDiameter, which takes the same value. An existing value is migrated. Save the config again to stop the notice.")
NUMOS_MOON_SETTING(Vector3, color, Vector3(1.0f, 1.0f, 1.0f), "color", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The moon's surface brightness and color relative to Earth's Moon. 1, 1, 1 is lunar. It scales the moon's light and its disc alike.")
NUMOS_MOON_SETTING(float, elevation, 45.0f, "elevation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The moon's height above the horizon, in degrees. A game integration can set it every frame, which overrides the saved value.")
NUMOS_MOON_SETTING(float, rotation, 90.0f, "rotation", NUMOS_NO_MIN, NUMOS_NO_MAX, 0,
  "The moon's compass direction (azimuth), in degrees. A game integration can set it every frame, which overrides the saved value.")
NUMOS_MOON_SETTING(float, phase, -1.0f, "phase", -1.0f, 1.0f, 0,
  "The moon's phase as a point in its cycle: 0 new, 0.25 first quarter, 0.5 full and 0.75 last quarter. A negative value takes the phase from the moon's position relative to the sun, like the real moon. Set it for a game whose moon follows its own phase calendar. Its light, earthshine and lit side follow this phase. A game integration can set it every frame.")

#undef NUMOS_SETTING
#undef NUMOS_MOON_SETTING