// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// NUMOS unit tests. No framework: each CHECK prints on failure and the exit code counts failures.
// Optional argument: path to an rtx.conf to load (reports how many NUMOS keys it set).
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "numos/gpu.h"
#include "numos/lib/aerial_perspective_binding_indices.h"
#include "numos/lib/aerial_perspective_light.h"
#include "numos/lib/ground_probe.h"
#include "numos/lib/atmosphere_args.h"
#include "numos/lib/exponential_column.h"
#include "numos/lib/haze_v3_binding_indices.h"
#include "numos/lib/haze_v3_sun_map.h"
#include "numos/lib/haze_v3_fog_light_table.h"
#include "numos/lib/haze_v3_sky_fog_lut.h"
#include "numos/lib/haze_v3_roll_noise.h"
#include "numos/log.h"
#include "numos/renderer.h"
#include "numos/seed.h"
#include "numos/settings.h"
#include "numos/shaders.h"
#include "numos/weather.h"

#include "../src/cloud_shadow_schedule.h"
#include "../src/bake_turns.h"
#include "../src/ground_field.h"
#include "../src/haze_roll.h"
#include "../src/haze_volumes.h"
#include "ground_host.h"
#include "ground_scenarios.h"
#include "../src/night_gain.h"

static int g_failures = 0;
#define CHECK(cond)                                                     \
  do {                                                                  \
    if (!(cond)) {                                                      \
      std::printf("FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);     \
      ++g_failures;                                                     \
    }                                                                   \
  } while (0)

using namespace numos;

static void testInfos() {
  const auto& infos = settingInfos();
  CHECK(infos.size() == 314 + 7 * kMaxMoons);
  CHECK(findSetting("rtx.atmosphere.sunSize") != nullptr);
  CHECK(findSetting("rtx.atmosphere.moon3.rotation") != nullptr);
  CHECK(findSetting("rtx.atmosphere.nope") == nullptr);
  // Keys are unique.
  for (size_t i = 0; i < infos.size(); ++i) {
    CHECK(findSetting(infos[i].key) == &infos[i]);
  }
}

static void testRoundTrip() {
  Settings s;
  CHECK(std::fabs(s.sunSize - 0.545f) < 1e-6f);
  CHECK(setSetting(s, "rtx.atmosphere.sunSize", " 1.25 "));
  CHECK(s.sunSize == 1.25f);
  CHECK(setSetting(s, "rtx.atmosphere.aerialPerspective", "False"));
  CHECK(!s.aerialPerspective);
  CHECK(setSetting(s, "rtx.atmosphere.rayleighScattering", "0.1, 0.2, 0.3"));
  CHECK(s.rayleighScattering.y == 0.2f);
  CHECK(setSetting(s, "rtx.atmosphere.moon2.enabled", "True"));
  CHECK(s.moons[2].enabled && !s.moons[1].enabled);
  CHECK(s.moons[0].phase < 0.0f);
  CHECK(setSetting(s, "rtx.atmosphere.moon0.phase", "0.25"));
  CHECK(s.moons[0].phase == 0.25f);
  CHECK(!setSetting(s, "rtx.atmosphere.sunSize", "abc"));
  // Clamped to minValue (worldScale has min 0.001).
  CHECK(setSetting(s, "rtx.atmosphere.worldScale", "0.0001"));
  CHECK(std::fabs(s.worldScale - 0.001f) < 1e-9f);

  // writeConfig -> applyConfig reproduces the settings.
  Settings t;
  const std::string conf = writeConfig(s);
  applyConfig(t, conf);
  for (const SettingInfo& info : settingInfos()) {
    if (!(info.flags & NUMOS_SETTING_NO_SAVE)) {
      CHECK(formatSetting(s, info) == formatSetting(t, info));
    }
  }
}

static void testParsing() {
  Settings s;
  // Floats: '+' and 'f' accepted; NaN / inf rejected and the value kept (NaN would slip past the clamp).
  CHECK(setSetting(s, "rtx.atmosphere.sunSize", "+1.5f"));
  CHECK(s.sunSize == 1.5f);
  CHECK(!setSetting(s, "rtx.atmosphere.sunSize", "nan"));
  CHECK(!setSetting(s, "rtx.atmosphere.sunSize", "inf"));
  CHECK(!setSetting(s, "rtx.atmosphere.sunSize", "+-1"));
  CHECK(s.sunSize == 1.5f);
  CHECK(!setSetting(s, "rtx.atmosphere.rayleighScattering", "0.1, nan, 0.3"));
  CHECK(!setSetting(s, "rtx.atmosphere.rayleighScattering", "0.1, 0.2"));
  CHECK(!setSetting(s, "rtx.atmosphere.rayleighScattering", "0.1, 0.2, 0.3, 0.4"));
  // Integers over 2^24 in an unbounded range survive exactly: they must not round through float,
  // where INT32_MAX / UINT32_MAX would round out of range.
  CHECK(setSetting(s, "rtx.atmosphere.cloudProfilingMode", "2147483647"));
  CHECK(s.cloudProfilingMode == 2147483647);
  CHECK(setSetting(s, "rtx.atmosphere.cloudProfilingMode", "-2147483648"));
  CHECK(s.cloudProfilingMode == INT32_MIN);
  CHECK(setSetting(s, "rtx.atmosphere.cloudViewSamples", "4294967295"));
  CHECK(s.cloudViewSamples == 4294967295u);
  CHECK(setSetting(s, "rtx.atmosphere.cloudViewSamples", "+16777217"));
  CHECK(s.cloudViewSamples == 16777217u);
  CHECK(!setSetting(s, "rtx.atmosphere.cloudViewSamples", "-1"));
  CHECK(!setSetting(s, "rtx.atmosphere.cloudViewSamples", "2.5"));
  // Clamped to the setting's integer range (dayOfYear 1..365).
  CHECK(setSetting(s, "rtx.atmosphere.dayOfYear", "9999"));
  CHECK(s.dayOfYear == 365);
  // Bools in any case.
  CHECK(setSetting(s, "rtx.atmosphere.aerialPerspective", "FALSE"));
  CHECK(!s.aerialPerspective);
  CHECK(setSetting(s, "rtx.atmosphere.aerialPerspective", "true"));
  CHECK(s.aerialPerspective);
  CHECK(!setSetting(s, "rtx.atmosphere.aerialPerspective", "yes"));

  // Config text: BOM, CRLF, comments, blank lines, a duplicate key (last wins), a bad value (skipped).
  Settings c;
  ExplicitSettings e;
  const size_t n = applyConfig(c, "\xEF\xBB\xBFrtx.atmosphere.sunSize = 0.7\r\n"
                                  "# rtx.atmosphere.dayOfYear = 10\r\n"
                                  "\r\n"
                                  "  rtx.atmosphere.dayOfYear=20   # comment\r\n"
                                  "rtx.atmosphere.dayOfYear = 30\r\n"
                                  "rtx.atmosphere.calendarYear = abc\r\n"
                                  "rtx.someOtherOption = 1", &e);
  CHECK(n == 3);
  CHECK(c.sunSize == 0.7f);
  CHECK(c.dayOfYear == 30);
  CHECK(c.calendarYear == Settings{}.calendarYear);
  CHECK(e.size() == settingInfos().size());
  CHECK(e[size_t(findSetting("rtx.atmosphere.sunSize") - settingInfos().data())]);
  CHECK(!e[size_t(findSetting("rtx.atmosphere.calendarYear") - settingInfos().data())]);

  // Floats are written in their shortest exact form.
  Settings f;
  CHECK(setSetting(f, "rtx.atmosphere.sunSize", "0.1"));
  CHECK(formatSetting(f, *findSetting("rtx.atmosphere.sunSize")) == "0.1");
}

static void testMigration() {
  Settings s;
  ExplicitSettings e;
  applyConfig(s, "rtx.atmosphere.cloudAltitude = 2.0\n"
                 "rtx.atmosphere.cloudScale = 0.704   # legacy units per cm\n"
                 "rtx.sceneScale = 0.1\n", &e);
  migrateDeprecated(s, e, 0.1f);
  CHECK(std::fabs(s.cloudBaseHeightMeters - 2000.0f) < 1e-3f);
  CHECK(std::fabs(s.unitsPerMeter - 70.4f) < 1e-3f);
  CHECK(s.cloudScale == Settings{}.cloudScale);

  // An explicitly set replacement wins over the deprecated key.
  Settings t;
  ExplicitSettings et;
  applyConfig(t, "rtx.atmosphere.cloudAltitude = 2.0\nrtx.atmosphere.cloudBaseHeightMeters = 900\n", &et);
  migrateDeprecated(t, et, 0.0f);
  CHECK(t.cloudBaseHeightMeters == 900.0f);

  // A game moon's angularRadius (which holds a diameter) becomes angularDiameter, once.
  Settings mr;
  ExplicitSettings emr;
  applyConfig(mr, "rtx.atmosphere.moon1.angularRadius = 2.5\n"
                  "rtx.atmosphere.moon2.angularRadius = 3\nrtx.atmosphere.moon2.angularDiameter = 1.5\n", &emr);
  migrateDeprecated(mr, emr, 0.0f);
  CHECK(mr.moons[1].angularDiameter == 2.5f);
  CHECK(mr.moons[2].angularDiameter == 1.5f);
  CHECK(mr.moons[1].angularRadius == Settings{}.moons[1].angularRadius);
  CHECK(writeConfig(mr).find("angularRadius") == std::string::npos);

  // cloudLayer2Color becomes layer 2's albedo, as its ratio to cloudColor (at most 1).
  Settings l2;
  ExplicitSettings el2;
  applyConfig(l2, "rtx.atmosphere.cloudColor = 1, 1, 0.5\n"
                  "rtx.atmosphere.cloudLayer2Color = 0.8, 0.9, 0.62\n"
                  "rtx.atmosphere.cloudLayer2StepMax = 16\n", &el2);
  migrateDeprecated(l2, el2, 0.0f);
  CHECK(std::fabs(l2.cloudLayer2Albedo.x - 0.8f) < 1e-6f && std::fabs(l2.cloudLayer2Albedo.y - 0.9f) < 1e-6f
        && l2.cloudLayer2Albedo.z == 1.0f);
  CHECK(l2.cloudLayer2Color.x == Settings{}.cloudLayer2Color.x);
  CHECK(writeConfig(l2).find("cloudLayer2Step") == std::string::npos);

  // The deprecated local-light glow scale follows the clouds' scale (reported, not migrated: it is
  // the near field's own figure); deprecated aerial perspective keys still parse.
  Settings u;
  ExplicitSettings eu;
  applyConfig(u, "rtx.atmosphere.aerialPerspectiveLocalLightUnitsPerMeter = 70\n"
                 "rtx.atmosphere.aerialPerspectiveLutResolution = 64\n", &eu);
  migrateDeprecated(u, eu, 0.0f);
  CHECK(u.worldScale == 1.0f);
  CHECK(u.aerialPerspectiveFroxelUnitsPerMeter == Settings{}.aerialPerspectiveFroxelUnitsPerMeter);
  CHECK(u.aerialPerspectiveLocalLightUnitsPerMeter == Settings{}.aerialPerspectiveLocalLightUnitsPerMeter);
  // Both deprecated scales: cloudScale sets unitsPerMeter (the datums are converted with it), whatever
  // the line order; the aerial perspective's value is dropped.
  Settings u2;
  ExplicitSettings eu2;
  applyConfig(u2, "rtx.atmosphere.cloudScale = 0.5\nrtx.atmosphere.aerialPerspectiveScale = 0.25\n", &eu2);
  migrateDeprecated(u2, eu2, 0.0f);
  CHECK(std::fabs(u2.unitsPerMeter - 50.0f) < 1e-4f);
  CHECK(u2.aerialPerspectiveScale == Settings{}.aerialPerspectiveScale);
  // The aerial perspective's alone still migrates.
  Settings v2;
  ExplicitSettings ev2;
  applyConfig(v2, "rtx.atmosphere.aerialPerspectiveScale = 0.25\n", &ev2);
  migrateDeprecated(v2, ev2, 0.0f);
  CHECK(std::fabs(v2.unitsPerMeter - 25.0f) < 1e-4f);

  // One world scale. The clouds' game units per NUMOS metre are kept exactly; unitsPerMeter stays.
  {
    // Fallout: New Vegas: the true measurement with a 7.04x cloud compression.
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.unitsPerMeter = 70.4\nrtx.atmosphere.cloudWorldCompression = 7.04\n", &ew);
    migrateDeprecated(w, ew, 0.0f);
    CHECK(w.unitsPerMeter == 70.4f);
    CHECK(std::fabs(w.worldScale - 1.0f / 7.04f) < 1e-6f);
    CHECK(w.cloudWorldCompression == Settings{}.cloudWorldCompression);
    const std::string saved = writeConfig(w);
    CHECK(saved.find("rtx.atmosphere.worldScale") != std::string::npos);
    CHECK(saved.find("cloudWorldCompression") == std::string::npos);
  }
  {
    // A short shared figure, the clouds' own 100, the near field's own 70.
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.unitsPerMeter = 14.29\nrtx.atmosphere.cloudUnitsPerMeter = 100\n"
                   "rtx.atmosphere.aerialPerspectiveFroxelUnitsPerMeter = 70\n", &ew);
    migrateDeprecated(w, ew, 0.0f);
    CHECK(w.unitsPerMeter == 14.29f);
    CHECK(std::fabs(w.unitsPerMeter * w.worldScale - 100.0f) < 1e-3f);
    CHECK(w.cloudUnitsPerMeter == Settings{}.cloudUnitsPerMeter);
    CHECK(w.aerialPerspectiveFroxelUnitsPerMeter == Settings{}.aerialPerspectiveFroxelUnitsPerMeter);
  }
  {
    // No measurement anywhere: the clouds' own becomes the shared one.
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.cloudUnitsPerMeter = 70\nrtx.atmosphere.cloudWorldCompression = 2\n", &ew);
    migrateDeprecated(w, ew, 0.0f);
    CHECK(w.unitsPerMeter == 70.0f);
    CHECK(std::fabs(w.worldScale - 0.5f) < 1e-6f);
  }
  {
    // The measurement inherited from the host (rtx.sceneScale 0.1 = 10 units per metre).
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.cloudUnitsPerMeter = 70\n", &ew);
    migrateDeprecated(w, ew, 0.1f);
    CHECK(w.unitsPerMeter == 0.0f);
    CHECK(std::fabs(w.worldScale - 7.0f) < 1e-4f);
  }
  {
    // An explicit worldScale wins; the deprecated keys are only reset.
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.worldScale = 0.25\nrtx.atmosphere.cloudWorldCompression = 3\n"
                   "rtx.atmosphere.aerialPerspectiveWorldCompression = 2\n", &ew);
    migrateDeprecated(w, ew, 0.0f);
    CHECK(w.worldScale == 0.25f);
    CHECK(w.cloudWorldCompression == Settings{}.cloudWorldCompression);
    CHECK(w.aerialPerspectiveWorldCompression == Settings{}.aerialPerspectiveWorldCompression);
  }
  {
    // An explicit worldScale equal to its default (1) is a choice too: "set" means present, not
    // different, so 1.0 must not be overridden by the deprecated keys.
    Settings w;
    ExplicitSettings ew;
    applyConfig(w, "rtx.atmosphere.unitsPerMeter = 14.29\nrtx.atmosphere.cloudUnitsPerMeter = 100\n"
                   "rtx.atmosphere.worldScale = 1\n", &ew);
    migrateDeprecated(w, ew, 0.0f);
    CHECK(w.worldScale == 1.0f);
    CHECK(w.cloudUnitsPerMeter == Settings{}.cloudUnitsPerMeter);
  }
  {
    // Migrate once, write back, drop the deprecated keys: the saved result is a fixed point, and the
    // deprecated keys are exactly the ones isDeprecated() names.
    Settings w;
    ExplicitSettings ew;
    const char* legacy = "rtx.atmosphere.unitsPerMeter = 14.29\nrtx.atmosphere.cloudUnitsPerMeter = 100\n"
                         "rtx.atmosphere.cloudAltitude = 2\nrtx.atmosphere.seaLevelWorldKm = 0.5\n";
    applyConfig(w, legacy, &ew);
    for (size_t i = 0; i < settingInfos().size(); ++i) {
      if (ew[i]) {
        const std::string& key = settingInfos()[i].key;
        CHECK(isDeprecated(settingInfos()[i]) == (key != "rtx.atmosphere.unitsPerMeter"));
      }
    }
    migrateDeprecated(w, ew, 0.0f);
    const std::string saved = writeConfig(w);
    CHECK(saved.find("cloudUnitsPerMeter") == std::string::npos && saved.find("cloudAltitude") == std::string::npos);
    Settings again;
    ExplicitSettings eAgain;
    applyConfig(again, saved, &eAgain);
    migrateDeprecated(again, eAgain, 0.0f);
    for (const SettingInfo& info : settingInfos()) {
      CHECK(formatSetting(again, info) == formatSetting(w, info));
    }
    // And the migrated worldScale, saved, is then an explicit choice like any other.
    CHECK(std::fabs(again.unitsPerMeter * again.worldScale - 100.0f) < 1e-3f);
  }
}

static void testPasses() {
  CHECK(passCount() == 74);
  const PassInfo& p = passInfo(PassId::transmittance_lut);
  CHECK(std::string(p.name) == "transmittance_lut");
  CHECK(p.localSize[0] == 16 && p.localSize[1] == 16);
  CHECK(passInfo(PassId::cloud_nvdf_jfa).pushConstantSize == 16);
#ifdef NUMOS_TEST_SPIRV_DIR
  for (uint32_t i = 0; i < passCount(); ++i) {
    CHECK(!loadPassSpirv(PassId(i), NUMOS_TEST_SPIRV_DIR).empty());
  }
#endif
}

// An IGpu that records nothing and checks resource lifetime: no double or unknown destroy, no
// destroyed handle bound or written, nothing left alive after releaseGpuResources.
class LifetimeGpu final : public IGpu {
public:
  std::unordered_set<GpuHandle> live;
  size_t created = 0;
  size_t dispatches = 0;
  std::vector<uint32_t> passes;  // every dispatch's pass, in order
  std::unordered_map<uint32_t, uint32_t> groupRows;  // groups along y per pass; a test clears it per frame
  GpuHandle litLocalVisibility = 0;  // what the last haze_v3_lit_medium bound at HAZE_LIT_LOCAL_VISIBILITY
  GpuHandle litOutput = 0;           // ... at HAZE_LIT_OUTPUT
  GpuHandle litFogLightTable = 0;    // ... at HAZE_LIT_FOG_LIGHT_TABLE
  GpuHandle litRollNoise = 0;        // ... at HAZE_LIT_ROLL_NOISE (the _roll variants)
  std::unordered_map<GpuHandle, TextureDesc> textures;  // every texture's description
  AtmosphereArgs litArgs {};         // the atmosphere args the last haze_v3_lit_medium bound
  uint32_t filterArgs[8] = {};       // the args the last aerial_perspective_froxel_filter bound
  // Per froxel lighting dispatch: its atmosphere args' apHistoryReset, its packedVisibility, and what it bound at
  // AP_LIGHTING_OUTPUT.
  struct LightingCall { uint32_t historyReset, packed; GpuHandle output; };
  std::vector<LightingCall> lightingCalls;
  std::vector<std::vector<char>> constants;  // every constants upload, at offset index x 256
  std::vector<std::vector<uint32_t>> farSunParams;  // what each haze_v3_far_sun_interval bound at HAZE_FAR_SUN_PARAMS
  std::unordered_map<GpuHandle, std::string> textureNames;
  // Every constant block bound, per (pass << 8 | slot), in dispatch order.
  std::unordered_map<uint32_t, std::vector<std::vector<char>>> boundConstants;
  // The resource each (pass << 8 | slot) bound last, for textures and buffers.
  std::unordered_map<uint32_t, GpuHandle> lastResource;
  template <class T>
  std::vector<T> bound(PassId pass, uint32_t slot) const {
    std::vector<T> out;
    const auto it = boundConstants.find((uint32_t(pass) << 8) | slot);
    if (it != boundConstants.end()) {
      for (const std::vector<char>& c : it->second) {
        T v {};
        std::memcpy(&v, c.data(), std::min(sizeof(T), c.size()));
        out.push_back(v);
      }
    }
    return out;
  }
  static constexpr GpuHandle kRing = 1;  // the host's constant ring, not NUMOS's to destroy

  bool known(GpuHandle h) const { return h == 0 || h == kRing || live.count(h) != 0; }
  GpuHandle make() { ++created; live.insert(m_next); return m_next++; }
  // The live textures whose debug name starts with `prefix`.
  std::vector<TextureDesc> liveTextures(const std::string& prefix) const {
    std::vector<TextureDesc> out;
    for (const auto& [h, name] : textureNames) {
      if (live.count(h) != 0 && name.rfind(prefix, 0) == 0) {
        out.push_back(textures.at(h));
      }
    }
    return out;
  }

  GpuHandle createTexture(const TextureDesc& d) override {
    const GpuHandle h = make();
    textures[h] = d;
    textureNames[h] = d.debugName ? d.debugName : "";
    return h;
  }
  GpuHandle createBuffer(const BufferDesc&) override { return make(); }
  GpuHandle createSampler(const SamplerDesc&) override { return make(); }
  void destroy(GpuHandle h) override { CHECK(h != 0 && live.erase(h) == 1); }
  ConstantsRegion uploadConstants(const void* data, size_t size) override {
    constants.emplace_back(static_cast<const char*>(data), static_cast<const char*>(data) + size);
    return { kRing, (constants.size() - 1u) * 256u, size };
  }
  void updateBuffer(GpuHandle b, size_t, size_t, const void*) override { CHECK(b != 0 && known(b)); }
  void copyBuffer(GpuHandle d, size_t, GpuHandle s, size_t, size_t) override { CHECK(known(d) && known(s)); }
  void copyTexture(GpuHandle d, GpuHandle s) override { CHECK(known(d) && known(s)); }
  void clearTexture(GpuHandle t, const float*) override { CHECK(t != 0 && known(t)); }
  void uploadTexture(GpuHandle t, uint32_t, const void*, size_t) override { CHECK(t != 0 && known(t)); }
  void dispatch(const DispatchDesc& d) override {
    ++dispatches;
    passes.push_back(d.pass);
    groupRows[d.pass] += d.groupsY;
    CHECK(d.pass < passCount() && d.bindingCount == passInfo(d.pass).bindingCount);
    for (uint32_t i = 0; i < d.bindingCount; ++i) {
      CHECK(d.bindings[i].slot == passInfo(d.pass).bindings[i].slot);
      if (d.bindings[i].kind != BindingKind::AccelerationStructure) {
        CHECK(known(d.bindings[i].resource) && known(d.bindings[i].sampler));
      }
      if (d.pass == uint32_t(PassId::haze_v3_lit_medium) && d.bindings[i].slot == HAZE_LIT_LOCAL_VISIBILITY) {
        litLocalVisibility = d.bindings[i].resource;
      }
      if (d.pass == uint32_t(PassId::haze_v3_lit_medium) && d.bindings[i].slot == HAZE_LIT_OUTPUT) {
        litOutput = d.bindings[i].resource;
      }
      if ((d.pass == uint32_t(PassId::haze_v3_lit_medium_table) || d.pass == uint32_t(PassId::haze_v3_lit_medium_table_roll))
          && d.bindings[i].slot == HAZE_LIT_FOG_LIGHT_TABLE) {
        litFogLightTable = d.bindings[i].resource;
      }
      if ((d.pass == uint32_t(PassId::haze_v3_lit_medium_roll) || d.pass == uint32_t(PassId::haze_v3_lit_medium_table_roll))
          && d.bindings[i].slot == HAZE_LIT_ROLL_NOISE) {
        litRollNoise = d.bindings[i].resource;
      }
      const Binding& b = d.bindings[i];
      if (b.kind != BindingKind::ConstantBuffer) {
        lastResource[(d.pass << 8) | b.slot] = b.resource;
      }
      if (b.kind == BindingKind::ConstantBuffer && b.offset / 256u < constants.size()) {
        const std::vector<char>& c = constants[b.offset / 256u];
        boundConstants[(d.pass << 8) | b.slot].push_back(c);
        if ((d.pass == uint32_t(PassId::haze_v3_lit_medium) || d.pass == uint32_t(PassId::haze_v3_lit_medium_table)
             || d.pass == uint32_t(PassId::haze_v3_lit_medium_roll) || d.pass == uint32_t(PassId::haze_v3_lit_medium_table_roll))
            && b.slot == HAZE_LIT_ATMOSPHERE_ARGS
            && c.size() >= sizeof(AtmosphereArgs)) {
          std::memcpy(&litArgs, c.data(), sizeof(AtmosphereArgs));
        }
        if (d.pass == uint32_t(PassId::aerial_perspective_froxel_filter) && b.slot == AP_FILTER_ARGS
            && c.size() >= sizeof(filterArgs)) {
          std::memcpy(filterArgs, c.data(), sizeof(filterArgs));
        }
        if (d.pass == uint32_t(PassId::haze_v3_far_sun_interval) && b.slot == HAZE_FAR_SUN_PARAMS
            && c.size() >= 4 * sizeof(uint32_t)) {
          std::vector<uint32_t> p(4);
          std::memcpy(p.data(), c.data(), 4 * sizeof(uint32_t));
          farSunParams.push_back(p);
        }
      }
    }
    if (d.pass == uint32_t(PassId::aerial_perspective_froxel_lighting)
        || d.pass == uint32_t(PassId::aerial_perspective_froxel_lighting_traced)) {
      LightingCall call {};
      for (uint32_t i = 0; i < d.bindingCount; ++i) {
        const Binding& b = d.bindings[i];
        if (b.slot == AP_LIGHTING_OUTPUT) {
          call.output = b.resource;
        }
        if (b.kind != BindingKind::ConstantBuffer || b.offset / 256u >= constants.size()) {
          continue;
        }
        const std::vector<char>& c = constants[b.offset / 256u];
        if (b.slot == AP_LIGHTING_ATMOSPHERE_ARGS && c.size() >= sizeof(AtmosphereArgs)) {
          AtmosphereArgs a;
          std::memcpy(&a, c.data(), sizeof(a));
          call.historyReset = a.apHistoryReset;
        }
        if (b.slot == AP_LIGHTING_PARAMS && c.size() >= 13u * sizeof(uint32_t)) {
          std::memcpy(&call.packed, c.data() + 12u * sizeof(uint32_t), sizeof(uint32_t));  // ApLightingArgs::packedVisibility
        }
      }
      lightingCalls.push_back(call);
    }
  }
  void barrier() override {}
  bool readBuffer(GpuHandle b, void*, size_t) override { CHECK(known(b)); return false; }

private:
  GpuHandle m_next = 2;
};

static std::vector<char> readFile(const std::string& path) {
  std::ifstream f(path, std::ios::binary);
  return std::vector<char>(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
}

static void testGpuLifetime() {
  LifetimeGpu gpu;
  GpuHandle depth = gpu.make();  // host-owned linear view Z
  const GpuHandle hostOwned = depth;
  Renderer renderer;
  renderer.setSettings(Settings{});

#ifdef NUMOS_TEST_SPIRV_DIR
  const std::string assets = std::string(NUMOS_TEST_SPIRV_DIR) + "/../../assets/nightsky/";
  const std::vector<char> stars = readFile(assets + "stars.bin"), milkyWay = readFile(assets + "milkyway.bin");
  const std::vector<char> low = readFile(assets + "starlight_low.bin"), moon = readFile(assets + "moon.bin");
  const bool haveNightSky = !stars.empty() && !milkyWay.empty() && !low.empty() && !moon.empty();
  if (haveNightSky) {
    NightSkyAssets a;
    a.stars = stars.data(); a.starsSize = stars.size();
    a.milkyWay = milkyWay.data(); a.milkyWaySize = milkyWay.size();
    a.starlightLow = low.data(); a.starlightLowSize = low.size();
    a.moon = moon.data(); a.moonSize = moon.size();
    CHECK(renderer.setNightSkyAssets(a));
  }
#else
  const bool haveNightSky = false;
#endif

  // Column-major identity view and a plain perspective projection.
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  uint32_t frame = 0;
  auto run = [&](uint32_t frames, uint32_t width) {
    for (uint32_t i = 0; i < frames; ++i) {
      ++frame;
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, width, width / 2, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = width;
      in.renderHeight = width / 2;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
  };
  auto nightSkyUp = [&] {
    const FrameOutputs& o = renderer.outputs();
    return o.nightSkyStars != 0 && gpu.live.count(o.nightSkyStars) && o.nightSkyMoon != 0 && gpu.live.count(o.nightSkyMoon);
  };

  run(8, 64);
  CHECK(gpu.dispatches > 0);
  // Resource re-creation paths: render extent, aerial perspective LUT size.
  run(2, 96);
  Settings s;
  s.aerialPerspectiveLutResolution = 64;
  renderer.setSettings(s);
  run(2, 96);
  if (haveNightSky) {
    run(16, 96);
    CHECK(nightSkyUp());
  }

  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1 && gpu.live.count(hostOwned) == 1);

  // Re-initialisation after a release (device reset): everything comes back, the night sky included.
  run(24, 64);
  CHECK(renderer.outputs().transmittanceLut != 0 && gpu.live.count(renderer.outputs().transmittanceLut));
  if (haveNightSky) {
    CHECK(nightSkyUp());
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1);
}

// The v3 haze and its reference with no scene TLAS (a host without ray tracing): v3 traces no rays at all,
// and the reference falls back to its untraced variant. Every binding is live (LifetimeGpu), the composite's
// near-field input is the integrated haze volume, and everything is released.
static void testHazeNoTlas() {
  for (int mode = 1; mode <= 2; ++mode) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();  // host-owned linear view Z
    Renderer renderer;
    Settings s;
    s.hazeMode = mode;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    for (uint32_t frame = 1; frame <= 4; ++frame) {
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 0;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
    auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
    CHECK(count(PassId::haze_v3_lit_medium) == 4 && count(PassId::haze_v3_integrate) == 4);
    CHECK(count(PassId::haze_v3_reference_traced) == 0);
    CHECK(count(PassId::haze_v3_reference) == (mode == 2 ? 4 : 0));
    // No v2 near-field pass runs under v3.
    CHECK(count(PassId::aerial_perspective_froxel_lighting) == 0);
    const FrameOutputs& o = renderer.outputs();
    CHECK(o.apNearScatter != 0 && gpu.live.count(o.apNearScatter) == 1);
    CHECK((o.hazeReference != 0) == (mode == 2));
    CHECK(o.args.apHazeMode == uint32_t(mode));
    // No TLAS: no hidden depth pass ran, so neither the lit medium nor the integration skips by it (the hidden
    // depth is 0 from creation and would leave every slice but the first unlit).
    for (const AtmosphereArgs& a : gpu.bound<AtmosphereArgs>(PassId::haze_v3_lit_medium, HAZE_LIT_ATMOSPHERE_ARGS)) {
      CHECK(a.hazeSkipHidden == 0u);
    }
    for (const AtmosphereArgs& a : gpu.bound<AtmosphereArgs>(PassId::haze_v3_integrate, HAZE_INTEGRATE_ATMOSPHERE_ARGS)) {
      CHECK(a.hazeSkipHidden == 0u);
    }
    CHECK(count(PassId::aerial_perspective_tile_depth_dilate) == 0);
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// The v3 haze with a scene TLAS: with Scene Shadows the froxel lighting pass traces the sun's visibility every
// frame (sun only) and the lit medium reads it; the legacy integration still does not run. Without Scene Shadows
// nothing is traced and the lit medium's sun stays unshadowed. Every binding is live and everything is released.
static void testHazeSunShadow() {
  for (int shadows = 0; shadows <= 1; ++shadows) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();  // host-owned linear view Z
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveSceneShadow = shadows != 0;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    for (uint32_t frame = 1; frame <= 4; ++frame) {
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 999;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
    auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
    CHECK(count(PassId::haze_v3_lit_medium) == 4 && count(PassId::haze_v3_integrate) == 4);
    CHECK(count(PassId::aerial_perspective_froxel_lighting_traced) == (shadows ? 4 : 0));
    CHECK(count(PassId::aerial_perspective_tile_depth) == (shadows ? 4 : 0));
    CHECK(count(PassId::aerial_perspective_froxel_lighting) == 0);
    CHECK(count(PassId::aerial_perspective_froxel_integrate) == 0);
    // The lit medium and the integration skip hidden froxels only on frames that wrote the hidden depth: without
    // Scene Shadows (and no lamps) the hidden depth pass does not run and nothing is skipped.
    CHECK(count(PassId::aerial_perspective_tile_depth_dilate) == (shadows ? 4 : 0));
    const std::vector<AtmosphereArgs> litBound = gpu.bound<AtmosphereArgs>(PassId::haze_v3_lit_medium, HAZE_LIT_ATMOSPHERE_ARGS);
    const std::vector<AtmosphereArgs> intBound = gpu.bound<AtmosphereArgs>(PassId::haze_v3_integrate, HAZE_INTEGRATE_ATMOSPHERE_ARGS);
    CHECK(litBound.size() == 4 && intBound.size() == 4);
    for (size_t i = 0; i < litBound.size() && i < intBound.size(); ++i) {
      CHECK(litBound[i].hazeSkipHidden == (shadows ? 1u : 0u) && intBound[i].hazeSkipHidden == (shadows ? 1u : 0u));
    }
    // The sky's visibility is traced with the sun's and filtered (Sky Filter Radius 1).
    CHECK(count(PassId::aerial_perspective_froxel_filter) == (shadows ? 4 : 0));
    CHECK(renderer.outputs().args.hazeSkyShadow == (shadows ? 1u : 0u));
    // The far field past the froxel range takes the scene's sun shadow from haze_v3_far_sun, published with
    // its flag only on frames that wrote it.
    CHECK(count(PassId::haze_v3_far_sun) == (shadows ? 4 : 0));
    CHECK(count(PassId::haze_v3_far_sun_interval) == 0);  // hazeFarSunInterval 1 (default): today's pass only
    // Sky visibility on the froxel grid (hazeSkyVisibilityCellPixels / Slices 0, default): no cell pass, no
    // upsampling filter, no cell volumes.
    CHECK(count(PassId::haze_v3_sky_visibility) == 0);
    CHECK(count(PassId::aerial_perspective_froxel_filter_sky_upsample) == 0);
    CHECK(count(PassId::haze_v3_sky_cell_filter) == 0);
    CHECK(gpu.liveTextures("Haze v3 Sky").empty());
    // No sun shadow map (hazeSunShadowMap 0, default): no map pass, no map variant, no map.
    CHECK(count(PassId::haze_v3_sun_map) == 0);
    CHECK(count(PassId::aerial_perspective_froxel_lighting_traced_sunmap) == 0);
    CHECK(gpu.liveTextures("Haze v3 Sun Map").empty());
    CHECK((renderer.outputs().hazeFarSun != 0) == (shadows != 0));
    CHECK(renderer.outputs().args.hazeFarSunShadow == (shadows ? 1u : 0u));
    // The lit medium runs after the lighting pass of its frame.
    if (shadows) {
      const auto lit = std::find(gpu.passes.begin(), gpu.passes.end(), uint32_t(PassId::haze_v3_lit_medium));
      const auto traced = std::find(gpu.passes.begin(), gpu.passes.end(),
                                    uint32_t(PassId::aerial_perspective_froxel_lighting_traced));
      CHECK(traced < lit);
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// Haze v3's packed visibility layout (renderer_impl.h, apPackedVisibility): with a TLAS the lighting pass keeps the
// sun's history in aux A and writes no lighting volume, so neither the lighting pair, legacy's near scatter nor the
// host injection exists (FrameOutputs::apFroxelLighting and apLightInjection are 0). Legacy and debug views 9 and 10
// keep the lighting pair. Every switch between the layouts resets the history and releases the other layout's
// volumes, and nothing leaks.
static void testHazePackedLayout() {
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();  // host-owned linear view Z
  Renderer renderer;
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  struct Phase { int hazeMode, debugView; bool packed; };
  const Phase phases[] = { { 1, 0, true }, { 0, 0, false }, { 1, 9, false }, { 1, 0, true }, { 1, 10, false } };
  uint32_t frame = 0;
  for (const Phase& ph : phases) {
    Settings s;
    s.hazeMode = ph.hazeMode;
    s.aerialPerspectiveDebugView = ph.debugView;
    s.aerialPerspectiveSceneShadow = true;
    renderer.setSettings(s);
    const size_t firstCall = gpu.lightingCalls.size();
    for (uint32_t i = 0; i < 3; ++i) {
      ++frame;
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 999;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
    const FrameOutputs& o = renderer.outputs();
    CHECK((o.apFroxelLighting != 0) == !ph.packed && (o.apLightInjection != 0) == !ph.packed);
    CHECK(o.apFroxelAux != 0 && gpu.live.count(o.apFroxelAux) == 1);
    CHECK(gpu.lightingCalls.size() == firstCall + 3u);
    for (size_t k = firstCall; k < gpu.lightingCalls.size(); ++k) {
      const LifetimeGpu::LightingCall& call = gpu.lightingCalls[k];
      CHECK(call.packed == (ph.packed ? 1u : 0u));
      // A switch of mode or layout starts over; the frames after it keep their history.
      CHECK(call.historyReset == (k == firstCall ? 1u : 0u));
      // The packed layout writes the 1x1 stand-in, the other the published lighting volume of its frame.
      CHECK(ph.packed ? call.output != o.apFroxelLighting : call.output != 0);
    }
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
}

// aerialPerspectiveFroxelMaxColumns and aerialPerspectiveFroxelLinearDepthMeters: 0 keeps the grid exactly as
// before (size from the pixels, d0 = range / 500); a cap grows the froxels in both directions, and a linear depth
// sets d0 and the log scale that reaches the range at the last slice.
static void testFroxelGridOptions() {
  struct Case { int maxColumns; float linearMeters; uint32_t x, y; };
  const Case cases[] = { { 0, 0.0f, 8u, 4u }, { 4, 0.0f, 4u, 2u }, { 8, 0.0f, 8u, 4u }, { 0, 8.0f, 8u, 4u } };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveFroxelSizePixels = 8;
    s.aerialPerspectiveFroxelMaxColumns = c.maxColumns;
    s.aerialPerspectiveFroxelLinearDepthMeters = c.linearMeters;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    FrameInputs in;
    in.frameIndex = 1;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = true;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.hostUnitsPerMeter = 1.0f;
    in.renderWidth = 64;
    in.renderHeight = 32;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, depth, 1e9f);
    const AtmosphereArgs& a = renderer.outputs().args;
    CHECK(a.apFroxelSizeX == c.x && a.apFroxelSizeY == c.y);
    if (c.linearMeters > 0.0f) {
      const float d0 = a.apFroxelRange * (c.linearMeters / s.aerialPerspectiveFroxelRangeMeters);
      CHECK(std::fabs(a.apFroxelLinearDepth - d0) <= 1e-4f * d0);
      CHECK(std::fabs(a.apFroxelLogScale - std::log(1.0f + a.apFroxelRange / a.apFroxelLinearDepth)) < 1e-5f);
    } else {
      // Bit for bit the expressions of before.
      CHECK(a.apFroxelLinearDepth == a.apFroxelRange / 500.0f);
      CHECK(a.apFroxelLogScale == std::log(1.0f + 500.0f));
    }
    renderer.releaseGpuResources(gpu);
  }
}

// The sun's phase per pixel (hazeSunPhasePerPixel): only with a host that reads the near field through the helpers
// (FrameInputs::hostReadsSunLobe) does args.hazeSunLobe turn on, and then the lit medium (and the integrated volume,
// FrameOutputs::apNearScatter) is twice as deep. Turning it off again goes back to one half, without leaks.
static void testHazeSunLobe() {
  struct Case { bool setting, host; uint32_t lobe; };
  const Case phases[] = { { false, true, 0u }, { true, false, 0u }, { true, true, 1u }, { false, true, 0u }, { true, true, 1u } };
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  uint32_t frame = 1;
  for (const Case& c : phases) {
    Settings s;
    s.hazeMode = 1;
    s.hazeSunPhasePerPixel = c.setting;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    FrameInputs in;
    in.frameIndex = frame;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = frame == 1;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.hostUnitsPerMeter = 1.0f;
    in.renderWidth = 64;
    in.renderHeight = 32;
    in.hostReadsSunLobe = c.host;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, depth, 1e9f);
    const FrameOutputs& o = renderer.outputs();
    CHECK(o.args.hazeSunLobe == c.lobe && gpu.litArgs.hazeSunLobe == c.lobe);
    const uint32_t slices = o.args.apFroxelSlices;
    CHECK(gpu.textures.count(gpu.litOutput) == 1 && gpu.textures[gpu.litOutput].depth == (c.lobe ? 2u : 1u) * slices);
    CHECK(gpu.textures.count(o.apNearScatter) == 1 && gpu.textures[o.apNearScatter].depth == (c.lobe ? 2u : 1u) * slices);
    ++frame;
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1u);  // the host's depth
}

// One v3 haze frame on `gpu` with a scene TLAS (Scene Shadows default on), 64x32, a still camera.
// With `worldOrigin` the host renders around it, and `position` is relative to it.
static void runHazeFrame(LifetimeGpu& gpu, Renderer& renderer, GpuHandle depth, uint32_t frame, uint32_t width = 64,
                         uint32_t height = 32, bool cut = false, const Vector3& position = Vector3(0.0f, 2.0f, 0.0f),
                         const Vector3* worldOrigin = nullptr) {
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  position.x, position.y, position.z, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  FrameInputs in;
  in.frameIndex = frame;
  in.deltaSeconds = 1.0f / 60.0f;
  in.cameraCut = frame == 1;
  in.lastCameraCutFrame = 1;
  in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, width, height, 0.1f, false);
  in.cameraPosition = position;
  in.cameraPositionGame = in.cameraPosition;
  in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
  std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
  std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
  in.hostUnitsPerMeter = 1.0f;
  in.renderWidth = width;
  in.renderHeight = height;
  in.opaqueTlas = 999;
  in.cameraCut = in.cameraCut || cut;
  if (worldOrigin != nullptr) {
    in.hasWorldOrigin = true;
    in.worldOrigin = *worldOrigin;
  }
  renderer.beginFrame(gpu, in);
  renderer.dispatchPostDepth(gpu, depth, 1e9f);
}

// A move of the host's world origin leaves the sun shadow map where it is in the world. Two renderers take the same
// walk, one with a fixed origin and one whose origin moves during a build, on a build's first frame, and twice in a row.
static void testHazeSunMapOriginMove() {
  constexpr uint32_t kFrames = 40;
  const auto originAt = [](uint32_t frame) {
    Vector3 origin(0.0f, 0.0f, 0.0f);
    if (frame >= 13) { origin = Vector3(4096.0f, 0.0f, 0.0f); }
    if (frame >= 25) { origin = Vector3(4096.0f, 0.0f, 8192.0f); }
    if (frame >= 30) { origin = Vector3(8192.0f, 0.0f, 8192.0f); }
    if (frame >= 31) { origin = Vector3(8192.0f, 4096.0f, 4096.0f); }
    return origin;
  };
  std::vector<HazeSunMapArgs> built[2];
  std::vector<HazeSunMapArgs> read[2];
  for (int moving = 0; moving <= 1; ++moving) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeSunShadowMap = 1;
    s.hazeSunShadowMapFrames = 8;
    renderer.setSettings(s);
    for (uint32_t f = 1; f <= kFrames; ++f) {
      const Vector3 origin = moving ? originAt(f) : Vector3(0.0f, 0.0f, 0.0f);
      const Vector3 world(4000.0f + 0.25f * float(f), 2.0f, 4000.0f + 0.5f * float(f));
      runHazeFrame(gpu, renderer, depth, f, 64, 32, false, world - origin, &origin);
    }
    built[moving] = gpu.bound<HazeSunMapArgs>(PassId::haze_v3_sun_map, HAZE_SUN_MAP_ARGS);
    read[moving] = gpu.bound<HazeSunMapArgs>(PassId::aerial_perspective_froxel_lighting_traced_sunmap,
                                             AP_LIGHTING_SUN_MAP_ARGS);
    renderer.releaseGpuResources(gpu);
  }
  CHECK(built[0].size() == kFrames && built[1].size() == kFrames);
  CHECK(read[0].size() == kFrames - 7u && read[1].size() == read[0].size());
  const auto same = [&](const HazeSunMapArgs& a, const HazeSunMapArgs& b, uint32_t frame) {
    const Vector3 origin = originAt(frame);
    const float texel = a.cascade[0].z;
    bool ok = std::fabs(a.anchor.x - (b.anchor.x + origin.x)) < 2e-3f && std::fabs(a.anchor.y - (b.anchor.y + origin.y)) < 2e-3f
           && std::fabs(a.anchor.z - (b.anchor.z + origin.z)) < 2e-3f;
    ok = ok && std::fabs(a.planeOffset - b.planeOffset) < 1e-3f * a.planeOffset
            && std::fabs(a.depthRange - b.depthRange) < 1e-3f * a.depthRange;
    for (uint32_t c = 0; c < 4u; ++c) {
      ok = ok && std::fabs(a.cascade[c].x - b.cascade[c].x) < 0.05f * texel
              && std::fabs(a.cascade[c].y - b.cascade[c].y) < 0.05f * texel;
    }
    return ok;
  };
  for (uint32_t i = 0; i < kFrames; ++i) {
    CHECK(same(built[0][i], built[1][i], i + 1u));
  }
  for (uint32_t i = 0; i < read[0].size(); ++i) {
    CHECK(same(read[0][i], read[1][i], i + 8u));
  }
}

// The haze sun shadow map (hazeSunShadowMap). Mode 1 builds it over hazeSunShadowMapFrames frames, one
// interleave phase a frame (haze_v3_sun_map before the lighting pass); the lighting pass takes the plain traced
// variant until a build is complete, then the _sunmap variant with the front map's args (valid, mode, lookups).
// A camera cut drops the front map and restarts the build; mode 2 builds it only for grids of 2 M froxels or more;
// mode 3 (compare) reads it with its counters on; back to 0 everything goes, without leaks.
static void testHazeSunMap() {
  auto count = [](const LifetimeGpu& gpu, size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  struct Case { int frames, resolution; uint32_t g, gx, gy, n; };
  const Case cases[] = { { 8, 512, 8, 4, 2, 512 }, { 1, 1024, 1, 1, 1, 1024 }, { 3, 2048, 2, 2, 1, 2048 },
                         { 16, 700, 16, 4, 4, 512 } };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeSunShadowMap = 1;
    s.hazeSunShadowMapFrames = c.frames;
    s.hazeSunShadowMapResolution = c.resolution;
    s.hazeSunShadowMapSamples = 2;
    s.hazeSunShadowMapRayMeters = c.frames == 8 ? 5.0f : 0.0f;  // 1 world unit per meter here
    renderer.setSettings(s);
    // Two builds, then a cut and one more build.
    const uint32_t cutFrame = 2u * c.g + 2u;
    const uint32_t last = cutFrame + c.g + 1u;
    std::vector<int> usedMap;
    for (uint32_t f = 1; f <= last; ++f) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, f, 64, 32, f == cutFrame);
      CHECK(count(gpu, before, PassId::haze_v3_sun_map) == 1u);
      const uint32_t mapped = count(gpu, before, PassId::aerial_perspective_froxel_lighting_traced_sunmap);
      const uint32_t traced = count(gpu, before, PassId::aerial_perspective_froxel_lighting_traced);
      CHECK(mapped + traced == 1u);
      usedMap.push_back(int(mapped));
      // The map pass runs before the lighting pass of its frame.
      const auto mapPass = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_sun_map));
      const auto lighting = std::find_if(gpu.passes.begin() + before, gpu.passes.end(), [](uint32_t p) {
        return p == uint32_t(PassId::aerial_perspective_froxel_lighting_traced)
            || p == uint32_t(PassId::aerial_perspective_froxel_lighting_traced_sunmap);
      });
      CHECK(mapPass < lighting);
    }
    // The first build completes on frame g (read that frame); after the cut the next one g frames later.
    for (uint32_t f = 1; f <= last; ++f) {
      const bool expect = (f >= c.g && f < cutFrame) || f >= cutFrame + c.g - 1u;
      CHECK(usedMap[f - 1u] == (expect ? 1 : 0));
    }
    // The build phases: 0..g-1 over the interleave, restarted by the cut.
    const std::vector<HazeSunMapArgs> built = gpu.bound<HazeSunMapArgs>(PassId::haze_v3_sun_map, HAZE_SUN_MAP_ARGS);
    CHECK(built.size() == last);
    for (uint32_t i = 0; i < built.size(); ++i) {
      const uint32_t f = i + 1u;
      const uint32_t phase = f < cutFrame ? (f - 1u) % c.g : (f - cutFrame) % c.g;
      const HazeSunMapArgs& a = built[i];
      CHECK(a.build.x == phase % c.gx && a.build.y == phase / c.gx && a.build.z == c.gx && a.build.w == c.gy);
      CHECK(a.resolution == float(c.n) && a.cascadeCount == 4.0f && a.flags.x == 0u);
      // Nested cascades, 4x apart up to the outer one; the plane above the froxel range, the depth range below it.
      CHECK(a.cascade[1].z > 3.9f * a.cascade[0].z && a.cascade[1].z < 4.1f * a.cascade[0].z);
      CHECK(a.cascade[3].z > a.cascade[2].z && std::fabs(a.cascade[0].z * a.cascade[0].w - 1.0f) < 1e-4f);
      CHECK(a.planeOffset > 0.0f && a.depthRange > 2.0f * a.planeOffset * 0.95f);
      CHECK(std::fabs(a.sunDirection.x * a.basisU.x + a.sunDirection.y * a.basisU.y + a.sunDirection.z * a.basisU.z) < 1e-4f);
      CHECK(std::fabs(a.basisU.x * a.basisV.x + a.basisU.y * a.basisV.y + a.basisU.z * a.basisV.z) < 1e-4f);
    }
    const std::vector<HazeSunMapArgs> read = gpu.bound<HazeSunMapArgs>(
      PassId::aerial_perspective_froxel_lighting_traced_sunmap, AP_LIGHTING_SUN_MAP_ARGS);
    CHECK(!read.empty());
    for (const HazeSunMapArgs& a : read) {
      CHECK(a.flags.x == 1u && a.flags.y == 1u && a.flags.z == 2u && a.flags.w == 0u);
      CHECK(std::fabs(a.limits.x - (c.frames == 8 ? 5.0f : 0.0f)) < 1e-3f);
    }
    const std::vector<TextureDesc> maps = gpu.liveTextures("Haze v3 Sun Map");
    CHECK(maps.size() == 2);
    for (const TextureDesc& d : maps) {
      CHECK(d.type == TextureType::Tex2DArray && d.format == Format::R32Float);
      CHECK(d.width == c.n && d.height == c.n && d.depth == 4u);
    }

    // Compare mode: the map is read with its counters on.
    s.hazeSunShadowMap = 3;
    renderer.setSettings(s);
    for (uint32_t f = last + 1u; f <= last + 2u * c.g; ++f) {
      runHazeFrame(gpu, renderer, depth, f);
    }
    const std::vector<HazeSunMapArgs> compared = gpu.bound<HazeSunMapArgs>(
      PassId::aerial_perspective_froxel_lighting_traced_sunmap, AP_LIGHTING_SUN_MAP_ARGS);
    CHECK(compared.size() > read.size() && compared.back().flags.y == 3u && compared.back().flags.w == 1u);

    // Off again: no map pass, the plain traced variant, the map and its counters released.
    s.hazeSunShadowMap = 0;
    renderer.setSettings(s);
    const size_t before = gpu.passes.size();
    const uint32_t offFrame = last + 2u * c.g + 1u;
    runHazeFrame(gpu, renderer, depth, offFrame);
    CHECK(count(gpu, before, PassId::haze_v3_sun_map) == 0u);
    CHECK(count(gpu, before, PassId::aerial_perspective_froxel_lighting_traced_sunmap) == 0u);
    CHECK(count(gpu, before, PassId::aerial_perspective_froxel_lighting_traced) == 1u);
    CHECK(gpu.liveTextures("Haze v3 Sun Map").empty());
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }

  // Mode 2: only from 2 M froxels (64x32 at 8 px is far below; 1920x1080 at 4 px / 64 slices = 480x270x64 = 8.3 M).
  for (int big = 0; big <= 1; ++big) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeSunShadowMap = 2;
    s.aerialPerspectiveFroxelSizePixels = big ? 4 : 8;
    s.aerialPerspectiveFroxelDepthSlices = 64;
    renderer.setSettings(s);
    for (uint32_t f = 1; f <= 3; ++f) {
      runHazeFrame(gpu, renderer, depth, f, big ? 1920u : 64u, big ? 1080u : 32u);
    }
    CHECK(count(gpu, 0, PassId::haze_v3_sun_map) == (big ? 3u : 0u));
    CHECK(gpu.liveTextures("Haze v3 Sun Map").size() == (big ? 2u : 0u));
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }

  // Without Scene Shadows nothing is built.
  {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeSunShadowMap = 1;
    s.aerialPerspectiveSceneShadow = false;
    renderer.setSettings(s);
    for (uint32_t f = 1; f <= 3; ++f) {
      runHazeFrame(gpu, renderer, depth, f);
    }
    CHECK(count(gpu, 0, PassId::haze_v3_sun_map) == 0u && gpu.liveTextures("Haze v3 Sun Map").empty());
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// The fog light table (hazeFogLightTable). Off by default: no table pass, nothing published, the lit medium's
// args say none. On: one table pass a frame in beginFrame (after the LUTs it reads, before the lit medium in
// dispatchPostDepth), an RGBA32F table of 1 layer, published with its layer count in the args, which the lit medium
// gets with the table bound. Rolling fog with patchiness: HAZE_FLT_LAYERS_ROLLING layers. None for a test medium or
// legacy haze. The check pass runs after the table while hazeFogLightTableCheck is on. Off again: released, no leaks.
static void testHazeFogLightTable() {
  auto count = [](const LifetimeGpu& gpu, size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  struct Case { const char* what; int hazeMode; bool table, check; float patchiness; int testMedium; uint32_t layers; };
  const Case cases[] = {
    { "default", 1, false, false, 0.0f, 0, 0u },
    { "on", 1, true, false, 0.0f, 0, 1u },
    { "rolling", 1, true, false, 0.6f, 0, HAZE_FLT_LAYERS_ROLLING },
    { "check", 1, true, true, 0.0f, 0, 1u },
    { "test medium", 1, true, false, 0.0f, 1, 0u },
    { "legacy", 0, true, false, 0.0f, 0, 0u },
    { "off again", 1, false, false, 0.0f, 0, 0u },
  };
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  uint32_t frame = 1;
  for (const Case& c : cases) {
    Settings s;
    s.hazeMode = c.hazeMode;
    s.hazeFogLightTable = c.table;
    s.hazeFogLightTableCheck = c.check;
    s.hazeRollPatchiness = c.patchiness;
    s.hazeRollFeatureMeters = c.patchiness > 0.0f ? 6.0f : 0.0f;
    s.hazeTestMedium = c.testMedium;
    s.fogVisibilityMeters = 300.0f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 2; ++k, ++frame) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame);
      const FrameOutputs& o = renderer.outputs();
      const uint32_t tables = count(gpu, before, PassId::haze_v3_fog_light_table);
      CHECK(tables == (c.layers != 0u ? 1u : 0u));
      CHECK(o.args.hazeFogLightTable == c.layers);
      CHECK((o.hazeFogLightTable != 0) == (c.layers != 0u));
      CHECK(count(gpu, before, PassId::haze_v3_fog_light_table_check) == (c.check ? 1u : 0u));
      if (c.hazeMode != 0) {
        // The table variant exactly when there is a table; the plain one (no table code) otherwise.
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium) == (c.layers != 0u ? 0u : 1u));
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium_table) == (c.layers != 0u ? 1u : 0u));
        CHECK(gpu.litArgs.hazeFogLightTable == c.layers);
        if (c.layers != 0u) {
          CHECK(gpu.litFogLightTable == o.hazeFogLightTable);
        }
      }
      if (tables != 0u) {
        const auto table = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_fog_light_table));
        const auto lit = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_lit_medium_table));
        const auto skyView = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::cloud_sky_transmittance_lut));
        CHECK(table < lit && (skyView == gpu.passes.end() || skyView < table));
        if (c.check) {
          const auto check = std::find(gpu.passes.begin() + before, gpu.passes.end(),
                                       uint32_t(PassId::haze_v3_fog_light_table_check));
          CHECK(table < check);
        }
        const std::vector<AtmosphereArgs> bound = gpu.bound<AtmosphereArgs>(PassId::haze_v3_fog_light_table,
                                                                            HAZE_FLT_ATMOSPHERE_ARGS);
        CHECK(!bound.empty() && bound.back().hazeFogLightTable == c.layers);
        const std::vector<TextureDesc> t = gpu.liveTextures("Haze v3 Fog Light Table");
        CHECK(t.size() == 1u);
        if (t.size() == 1u) {
          CHECK(t[0].type == TextureType::Tex2D && t[0].format == Format::RGBA32Float);
          CHECK(t[0].width == HAZE_FLT_WIDTH && t[0].height == 1u + HAZE_FLT_ROWS * c.layers);
        }
      } else {
        CHECK(gpu.liveTextures("Haze v3 Fog Light Table").empty());
      }
    }
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
}

// The cloud fog shortcut (hazeCloudFogShortcut): a host-side shader option, so NUMOS only says when it is on. Off by
// default; on under v3 haze, with or without the fog light table; never for legacy haze or a test medium; off again
// when the setting goes off.
static void testHazeCloudFogShortcut() {
  struct Case { const char* what; int hazeMode; bool shortcut, table; int testMedium; bool published; };
  const Case cases[] = {
    { "default", 1, false, false, 0, false },
    { "on", 1, true, false, 0, true },
    { "on, table", 1, true, true, 0, true },
    { "test medium", 1, true, false, 1, false },
    { "legacy", 0, true, false, 0, false },
    { "off again", 1, false, false, 0, false },
  };
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  uint32_t frame = 1;
  for (const Case& c : cases) {
    Settings s;
    s.hazeMode = c.hazeMode;
    s.hazeCloudFogShortcut = c.shortcut;
    s.hazeFogLightTable = c.table;
    s.hazeTestMedium = c.testMedium;
    s.fogVisibilityMeters = 300.0f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 2; ++k, ++frame) {
      runHazeFrame(gpu, renderer, depth, frame);
      CHECK(renderer.outputs().hazeCloudFogShortcut == c.published);
    }
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
}

// The sky fog LUT (hazeSkyFogLut). Off by default: no pass, nothing published. On under v3: haze_v3_sky_fog_lut once a
// frame after the far field and the cloud sky-light LUT, with this frame's camera and the args the frame publishes, into
// an RGBA32F (H / 2 + 2) x 4 H texture (H = hazeSkyFogLutSize, made even), published as FrameOutputs::hazeSkyFogLut; a
// new size makes a new texture. The check pass follows it while hazeSkyFogLutCheck is on. None for a test medium (or an
// interior), legacy haze, or several scattering orders without Fog Diffusion (their sun light has more than one phase).
// Off again: released, no leaks.
static void testHazeSkyFogLut() {
  auto count = [](const LifetimeGpu& gpu, size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  struct Case { const char* what; int hazeMode; bool lut, check; int size; int testMedium; float diffusion;
                bool built; };
  const Case cases[] = {
    { "default", 1, false, false, 256, 0, 0.95f, false },
    { "on", 1, true, false, 256, 0, 0.95f, true },
    { "odd size", 1, true, false, 129, 0, 0.95f, true },
    { "check", 1, true, true, 64, 0, 0.95f, true },
    { "no diffusion", 1, true, false, 256, 0, 0.0f, false },
    { "test medium", 1, true, false, 256, 1, 0.95f, false },
    { "legacy", 0, true, false, 256, 0, 0.95f, false },
    { "off again", 1, false, false, 256, 0, 0.95f, false },
  };
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  uint32_t frame = 1;
  for (const Case& c : cases) {
    Settings s;
    s.hazeMode = c.hazeMode;
    s.hazeSkyFogLut = c.lut;
    s.hazeSkyFogLutCheck = c.check;
    s.hazeSkyFogLutSize = c.size;
    s.hazeTestMedium = c.testMedium;
    s.hazeFogDiffusion = c.diffusion;
    s.fogVisibilityMeters = 300.0f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 3; ++k, ++frame) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame);
      const FrameOutputs& o = renderer.outputs();
      if (k == 0u) {
        continue;  // the far field's first complete update
      }
      const uint32_t luts = count(gpu, before, PassId::haze_v3_sky_fog_lut);
      CHECK(luts == (c.built ? 1u : 0u));
      CHECK((o.hazeSkyFogLut != 0) == c.built);
      CHECK(count(gpu, before, PassId::haze_v3_sky_fog_check) == (c.built && c.check ? 1u : 0u));
      if (c.built) {
        const auto lut = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_sky_fog_lut));
        const auto far = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::aerial_perspective_far));
        const auto cloudSky = std::find(gpu.passes.begin() + before, gpu.passes.end(),
                                        uint32_t(PassId::cloud_sky_transmittance_lut));
        CHECK(far == gpu.passes.end() || far < lut);
        CHECK(cloudSky == gpu.passes.end() || cloudSky < lut);
        if (c.check) {
          const auto check = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_sky_fog_check));
          CHECK(lut < check);
        }
        const std::vector<AtmosphereArgs> bound = gpu.bound<AtmosphereArgs>(PassId::haze_v3_sky_fog_lut,
                                                                            HAZE_SKY_FOG_ATMOSPHERE_ARGS);
        CHECK(!bound.empty() && bound.back().apFroxelRange == o.args.apFroxelRange
              && bound.back().apCameraAltitudeKm == o.args.apCameraAltitudeKm
              && bound.back().sunDirection.x == o.args.sunDirection.x && bound.back().sunDirection.y == o.args.sunDirection.y);
        const std::vector<TextureDesc> t = gpu.liveTextures("Haze v3 Sky Fog LUT");
        CHECK(t.size() == 1u);
        if (t.size() == 1u) {
          const uint32_t h = uint32_t(c.size) & ~1u;
          CHECK(t[0].type == TextureType::Tex2D && t[0].format == Format::RGBA32Float);
          CHECK(t[0].width == h / 2u + 2u && t[0].height == HAZE_SKY_FOG_LUT_BLOCKS * h);
        }
      } else {
        CHECK(gpu.liveTextures("Haze v3 Sky Fog LUT").empty());
      }
    }
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
}

// The rolling fog's noise volume (hazeRollNoiseTexture). Off by default: no bake, the plain lit medium, nothing published.
// On: the volume (R8 HAZE_ROLL_NOISE_SIZE^3) is created and baked once, before the first lit medium that reads it, and
// never again while the setting stays on; every frame's lit medium is the _roll variant (_table_roll with the fog light
// table) with the volume bound, and the frame publishes it with args.hazeRollNoise 1. Reference mode (the reference
// march keeps the hashed noise, so both draw the same wisps), legacy haze or the setting off
// again: released and nothing published; on once more: baked again. No leaks.
static void testHazeRollNoise() {
  auto count = [](const LifetimeGpu& gpu, size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  struct Case { const char* what; int hazeMode; bool noise, table; uint32_t bakes; };
  const Case cases[] = {
    { "default", 1, false, false, 0u },
    { "on", 1, true, false, 1u },
    { "on, table", 1, true, true, 0u },
    { "reference", 2, true, false, 0u },
    { "legacy", 0, true, false, 0u },
    { "on after legacy", 1, true, false, 1u },
    { "off", 1, false, false, 0u },
    { "on again", 1, true, false, 1u },
  };
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  uint32_t frame = 1;
  for (const Case& c : cases) {
    Settings s;
    s.hazeMode = c.hazeMode;
    s.hazeRollNoiseTexture = c.noise;
    s.hazeFogLightTable = c.table;
    s.hazeRollTurbulence = 1.0f;
    s.hazeRollFeatureMeters = 6.0f;
    s.fogVisibilityMeters = 300.0f;
    renderer.setSettings(s);
    const size_t first = gpu.passes.size();
    for (uint32_t k = 0; k < 3; ++k, ++frame) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame);
      const FrameOutputs& o = renderer.outputs();
      const bool on = c.noise && c.hazeMode == 1;
      CHECK((o.hazeRollNoise != 0) == on);
      CHECK(o.args.hazeRollNoise == (on ? 1.0f : 0.0f));
      if (c.hazeMode != 0) {
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium) == (!on && !c.table ? 1u : 0u));
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium_table) == (!on && c.table ? 1u : 0u));
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium_roll) == (on && !c.table ? 1u : 0u));
        CHECK(count(gpu, before, PassId::haze_v3_lit_medium_table_roll) == (on && c.table ? 1u : 0u));
        if (on) {
          CHECK(gpu.litRollNoise == o.hazeRollNoise);
        }
      }
      if (count(gpu, before, PassId::haze_v3_roll_noise_bake) != 0u) {
        const auto bake = std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_roll_noise_bake));
        const auto lit = std::find(gpu.passes.begin() + before, gpu.passes.end(),
                                   uint32_t(c.table ? PassId::haze_v3_lit_medium_table_roll : PassId::haze_v3_lit_medium_roll));
        CHECK(bake < lit);
      }
      const std::vector<TextureDesc> t = gpu.liveTextures("Haze v3 Rolling Fog Noise");
      CHECK(t.size() == (on ? 1u : 0u));
      if (t.size() == 1u) {
        CHECK(t[0].type == TextureType::Tex3D && t[0].format == Format::R8Unorm);
        CHECK(t[0].width == HAZE_ROLL_NOISE_SIZE && t[0].height == HAZE_ROLL_NOISE_SIZE && t[0].depth == HAZE_ROLL_NOISE_SIZE);
      }
    }
    // One bake when the volume comes into being, none while it lives.
    CHECK(count(gpu, first, PassId::haze_v3_roll_noise_bake) == c.bakes);
  }
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  CHECK(HAZE_ROLL_NOISE_SIZE == HAZE_ROLL_NOISE_PERIOD_CELLS * HAZE_ROLL_NOISE_TEXELS_PER_CELL);
  CHECK(HAZE_ROLL_PERIOD_CELLS % HAZE_ROLL_NOISE_PERIOD_CELLS == 0u);
}

// hazeLitMediumInterval (lit medium every other frame). At 1 (default) the lit medium is one of today's four variants
// and nothing else is allocated. At 2 every frame runs the matching _interval variant, writing one volume of the pair
// and reading last frame's from the other, with its flags: the first frame (a cut) and the frame after a gap light
// every froxel (reuse 0); the next reuses with last frame's slices all fresh (stride 1), then every other slice
// (stride 2, offset = last frame's phase). Reference mode and 1 again release the pair, without leaks.
static void testHazeLitMediumInterval() {
  struct Params { uint32_t reuse, phase, prevStride, prevOffset; float tolerance, pad0, pad1, pad2; };
  auto count = [](const LifetimeGpu& gpu, size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  for (const bool table : { false, true }) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeFogLightTable = table;
    s.fogVisibilityMeters = 300.0f;
    s.hazeLitMediumInterval = 1;
    s.hazeGroundFromCamera = true;
    renderer.setSettings(s);
    const PassId plain = table ? PassId::haze_v3_lit_medium_table : PassId::haze_v3_lit_medium;
    const PassId interval = table ? PassId::haze_v3_lit_medium_table_interval : PassId::haze_v3_lit_medium_interval;
    uint32_t frame = 1;
    for (uint32_t k = 0; k < 3; ++k, ++frame) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame);
      CHECK(count(gpu, before, plain) == 1u && count(gpu, before, interval) == 0u);
      CHECK(gpu.liveTextures("Haze v3 Lit Medium Previous").empty() && gpu.liveTextures("Haze v3 Lit Medium Flags").empty());
    }
    s.hazeLitMediumInterval = 2;
    renderer.setSettings(s);
    // Frames 4-7, then 9 after a gap (8 skipped), then 10.
    const uint32_t frames[] = { 4, 5, 6, 7, 9, 10 };
    const uint32_t reuse[] = { 0, 1, 1, 1, 0, 1 };
    // Stride and offset follow last frame (its reuse and phase), also on a frame that lights every froxel.
    const uint32_t stride[] = { 1, 1, 2, 2, 2, 1 };
    const uint32_t offset[] = { 0, 0, 1, 0, 1, 0 };
    GpuHandle lastOutput = 0;
    for (size_t i = 0; i < 6; ++i) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frames[i]);
      CHECK(count(gpu, before, plain) == 0u && count(gpu, before, interval) == 1u);
      const std::vector<Params> p = gpu.bound<Params>(interval, HAZE_LIT_INTERVAL_PARAMS);
      CHECK(p.size() == i + 1u);
      if (p.size() == i + 1u) {
        const Params& q = p.back();
        CHECK(q.reuse == reuse[i] && q.phase == (frames[i] & 1u) && q.prevStride == stride[i]);
        CHECK(q.prevOffset == offset[i]);
        CHECK(q.tolerance > 0.0f && q.tolerance < 0.05f);
      }
      const GpuHandle output = gpu.lastResource[(uint32_t(interval) << 8) | HAZE_LIT_OUTPUT];
      const GpuHandle previous = gpu.lastResource[(uint32_t(interval) << 8) | HAZE_LIT_PREVIOUS];
      const GpuHandle flagsOut = gpu.lastResource[(uint32_t(interval) << 8) | HAZE_LIT_FLAGS_OUTPUT];
      const GpuHandle flagsIn = gpu.lastResource[(uint32_t(interval) << 8) | HAZE_LIT_PREVIOUS_FLAGS];
      CHECK(output != previous && flagsOut != flagsIn);
      if (i > 0) {
        CHECK(previous == lastOutput);  // last frame's output is read
      }
      lastOutput = output;
      // The integration reads this frame's output.
      CHECK(gpu.lastResource[(uint32_t(PassId::haze_v3_integrate) << 8) | HAZE_INTEGRATE_LIT_MEDIUM] == output);
      const std::vector<TextureDesc> prev = gpu.liveTextures("Haze v3 Lit Medium Previous");
      const std::vector<TextureDesc> flags = gpu.liveTextures("Haze v3 Lit Medium Flags");
      CHECK(prev.size() == 1u && flags.size() == 2u);
      if (prev.size() == 1u && flags.size() == 2u) {
        CHECK(prev[0].type == TextureType::Tex3D && prev[0].format == Format::RGBA16Float);
        CHECK(flags[0].type == TextureType::Tex3D && flags[0].format == Format::RGBA8Unorm);
        CHECK(flags[0].width == prev[0].width && flags[0].height == prev[0].height
              && (flags[0].depth == prev[0].depth || 2u * flags[0].depth == prev[0].depth));
      }
    }
    // Reference mode: today's lit medium, the pair released.
    s.hazeMode = 2;
    renderer.setSettings(s);
    {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, 11);
      CHECK(count(gpu, before, interval) == 0u);
      CHECK(gpu.liveTextures("Haze v3 Lit Medium Previous").empty() && gpu.liveTextures("Haze v3 Lit Medium Flags").empty());
    }
    // Legacy, then v3 at 2 again (a gap: every froxel lit), then 1.
    s.hazeMode = 0;
    renderer.setSettings(s);
    runHazeFrame(gpu, renderer, depth, 12);
    s.hazeMode = 1;
    renderer.setSettings(s);
    runHazeFrame(gpu, renderer, depth, 13);
    runHazeFrame(gpu, renderer, depth, 14);
    {
      const std::vector<Params> p = gpu.bound<Params>(interval, HAZE_LIT_INTERVAL_PARAMS);
      CHECK(p.size() == 8u);
      if (p.size() == 8u) {
        CHECK(p[6].reuse == 0u && p[7].reuse == 1u);
      }
    }
    // A step in the camera's height above the fog's ground (here Haze Eye Height under Haze Ground From Camera):
    // every froxel lit that frame, reuse again the next.
    s.hazeEyeHeightWorldUnits = 130.0f;
    renderer.setSettings(s);
    runHazeFrame(gpu, renderer, depth, 15);
    runHazeFrame(gpu, renderer, depth, 16);
    {
      const std::vector<Params> p = gpu.bound<Params>(interval, HAZE_LIT_INTERVAL_PARAMS);
      CHECK(p.size() == 10u);
      if (p.size() == 10u) {
        CHECK(p[8].reuse == 0u && p[9].reuse == 1u);
      }
    }
    s.hazeLitMediumInterval = 1;
    renderer.setSettings(s);
    runHazeFrame(gpu, renderer, depth, 17);
    CHECK(gpu.liveTextures("Haze v3 Lit Medium Previous").empty() && gpu.liveTextures("Haze v3 Lit Medium Flags").empty());
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// aerialPerspectiveFarLutInterval. At 1 (default) every frame rebuilds the whole far LUT with today's pass. Above 1
// the first frame, the frame after a gap and a cut rebuild it whole; the others run aerial_perspective_far_interval
// over one row phase in turn (stride = interval, offset 1, 2, ..., 0), with ceil((64 - offset) / interval) rows.
static void testApFarLutInterval() {
  for (int interval = 1; interval <= 3; ++interval) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveFarLutInterval = interval;
    renderer.setSettings(s);
    const uint32_t frames[] = { 1, 2, 3, 4, 5, 7, 8 };  // 6 skipped: a gap
    std::vector<uint32_t> whole;
    for (uint32_t f : frames) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, f);
      const auto n = [&](PassId p) { return uint32_t(std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(p))); };
      CHECK(n(PassId::aerial_perspective_far) + n(PassId::aerial_perspective_far_interval) == 1u);
      whole.push_back(n(PassId::aerial_perspective_far));
    }
    const uint32_t n = uint32_t(interval);
    const std::vector<uint32_t> expected = n == 1u ? std::vector<uint32_t> { 1, 1, 1, 1, 1, 1, 1 }
                                                   : std::vector<uint32_t> { 1, 0, 0, 0, 0, 1, 0 };
    CHECK(whole == expected);
    const std::vector<std::array<uint32_t, 4>> p =
      gpu.bound<std::array<uint32_t, 4>>(PassId::aerial_perspective_far_interval, AP_FAR_INTERVAL_PARAMS);
    CHECK(p.size() == (n == 1u ? 0u : 5u));
    const uint32_t offsets[] = { 1, 2, 3, 4, 1 };
    for (size_t i = 0; i < p.size() && i < 5; ++i) {
      CHECK(p[i][0] == n && p[i][1] == offsets[i] % n);
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// hazeFarSunInterval. At 1 (default) the far-sun pass is today's haze_v3_far_sun and the interval variant
// never runs. Above 1 every frame runs haze_v3_far_sun_interval with the frame's phase of the interval x interval
// pattern; the first frame, and the frame after a gap, trace every column.
static void testHazeFarSunInterval() {
  for (int interval = 1; interval <= 3; ++interval) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeFarSunInterval = interval;
    renderer.setSettings(s);
    const uint32_t frames[] = { 1, 2, 3, 4, 5, 6, 8, 9 };  // 7 skipped: a gap
    for (uint32_t f : frames) {
      runHazeFrame(gpu, renderer, depth, f);
    }
    auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
    const uint32_t n = uint32_t(interval);
    CHECK(count(PassId::haze_v3_far_sun) == (n == 1 ? 8 : 0));
    CHECK(count(PassId::haze_v3_far_sun_interval) == (n == 1 ? 0 : 8));
    CHECK(renderer.outputs().hazeFarSun != 0 && renderer.outputs().args.hazeFarSunShadow == 1u);
    if (n > 1) {
      CHECK(gpu.farSunParams.size() == 8);
      for (size_t i = 0; i < gpu.farSunParams.size() && i < 8; ++i) {
        const std::vector<uint32_t>& p = gpu.farSunParams[i];
        CHECK(p[0] == n);
        CHECK(p[1] == frames[i] % (n * n));
        // Frame 1 (new volume, history reset) and frame 8 (after the gap) trace everything.
        CHECK(p[2] == ((frames[i] == 1 || frames[i] == 8) ? 1u : 0u));
      }
    } else {
      CHECK(gpu.farSunParams.empty());
    }
    // One far-sun volume whatever the interval: (columns, rows, samples + 1).
    const std::vector<TextureDesc> farSun = gpu.liveTextures("Haze v3 Far Sun");
    CHECK(farSun.size() == 1 && farSun[0].depth == HAZE_FAR_SUN_SAMPLES + 1u);
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// Sky visibility on its own cell grid. 96x48 render, 4 px froxels (24x12), 64 slices; cells 12 px (8x4) and
// 32 slices. Each frame: the froxel tile depth, the lighting pass (no sky: sunOnly 1, skyWithSun 0), the cell tile
// depth and haze_v3_sky_visibility on the cell grid, the upsampling filter variant (never the plain one), then the
// lit medium. Two cell volumes and two cell tile depths, released when the option goes back to 0, which also resets
// the froxel history once.
static void testHazeSkyCells() {
  struct Case { int cellPixels, slices; uint32_t x, y, z; };
  const Case cases[] = { { 12, 32, 8, 4, 32 }, { 12, 0, 8, 4, 64 }, { 0, 20, 24, 12, 20 }, { 2, 300, 24, 12, 64 } };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveFroxelSizePixels = 4;
    s.aerialPerspectiveFroxelDepthSlices = 64;
    s.hazeSkyVisibilityCellPixels = c.cellPixels;
    s.hazeSkyVisibilitySlices = c.slices;
    renderer.setSettings(s);
    const uint32_t frames = 4;
    for (uint32_t f = 1; f <= frames; ++f) {
      runHazeFrame(gpu, renderer, depth, f, 96, 48);
    }
    auto count = [&](PassId p) { return uint32_t(std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p))); };
    CHECK(count(PassId::haze_v3_sky_visibility) == frames);
    CHECK(count(PassId::aerial_perspective_froxel_filter_sky_upsample) == frames);
    CHECK(count(PassId::aerial_perspective_froxel_filter) == 0);
    CHECK(count(PassId::aerial_perspective_tile_depth) == 2 * frames);
    CHECK(count(PassId::aerial_perspective_froxel_lighting_traced) == frames);
    CHECK(renderer.outputs().args.hazeSkyShadow == 1u);
    // Order within the last frame.
    const auto last = [&](PassId p) {
      return std::find(gpu.passes.rbegin(), gpu.passes.rend(), uint32_t(p)).base() - gpu.passes.begin();
    };
    CHECK(last(PassId::aerial_perspective_froxel_lighting_traced) < last(PassId::haze_v3_sky_visibility));
    CHECK(last(PassId::haze_v3_sky_visibility) < last(PassId::aerial_perspective_froxel_filter_sky_upsample));
    CHECK(last(PassId::aerial_perspective_froxel_filter_sky_upsample) < last(PassId::haze_v3_lit_medium));
    // The cell volumes.
    const std::vector<TextureDesc> vis = gpu.liveTextures("Haze v3 Sky Visibility");
    const std::vector<TextureDesc> tile = gpu.liveTextures("Haze v3 Sky Tile Depth");
    CHECK(vis.size() == 2 && tile.size() == 2);
    for (const TextureDesc& d : vis) {
      CHECK(d.type == TextureType::Tex3D && d.format == Format::RG16Float);
      CHECK(d.width == c.x && d.height == c.y && d.depth == c.z);
    }
    for (const TextureDesc& d : tile) {
      CHECK(d.format == Format::RG32Float && d.width == c.x && d.height == c.y);
    }
    // The cell pass's args carry the cell grid; its own history resets on the first frame only.
    const std::vector<AtmosphereArgs> cellArgs = gpu.bound<AtmosphereArgs>(PassId::haze_v3_sky_visibility,
                                                                           HAZE_SKY_VIS_ATMOSPHERE_ARGS);
    CHECK(cellArgs.size() == frames);
    for (size_t i = 0; i < cellArgs.size(); ++i) {
      CHECK(cellArgs[i].apFroxelSizeX == c.x && cellArgs[i].apFroxelSizeY == c.y && cellArgs[i].apFroxelSlices == c.z);
      CHECK(cellArgs[i].apHistoryReset == (i == 0 ? 1u : 0u));
    }
    // The lighting pass traces no sky (ApLightingArgs: sunOnly word 9, skyWithSun word 10).
    struct LightingWords { uint32_t w[12]; };
    const std::vector<LightingWords> lighting = gpu.bound<LightingWords>(PassId::aerial_perspective_froxel_lighting_traced,
                                                                         AP_LIGHTING_PARAMS);
    CHECK(!lighting.empty() && lighting.back().w[9] == 1u && lighting.back().w[10] == 0u);

    // Back to the froxel grid: the cell volumes go, the plain filter and the lighting pass's sky return, and the
    // froxel history resets once.
    s.hazeSkyVisibilityCellPixels = 0;
    s.hazeSkyVisibilitySlices = 0;
    renderer.setSettings(s);
    const size_t before = gpu.passes.size();
    const size_t lightingBefore = gpu.bound<AtmosphereArgs>(PassId::aerial_perspective_froxel_lighting_traced,
                                                            AP_LIGHTING_ATMOSPHERE_ARGS).size();
    for (uint32_t f = frames + 1; f <= frames + 2; ++f) {
      runHazeFrame(gpu, renderer, depth, f, 96, 48);
    }
    CHECK(std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::haze_v3_sky_visibility)) == 0);
    CHECK(std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::aerial_perspective_froxel_filter)) == 2);
    CHECK(gpu.liveTextures("Haze v3 Sky").empty());
    const std::vector<AtmosphereArgs> la = gpu.bound<AtmosphereArgs>(PassId::aerial_perspective_froxel_lighting_traced,
                                                                     AP_LIGHTING_ATMOSPHERE_ARGS);
    CHECK(la.size() == lightingBefore + 2 && la[lightingBefore].apHistoryReset == 1u && la[lightingBefore + 1].apHistoryReset == 0u);
    const std::vector<LightingWords> l2 = gpu.bound<LightingWords>(PassId::aerial_perspective_froxel_lighting_traced,
                                                                   AP_LIGHTING_PARAMS);
    CHECK(!l2.empty() && l2.back().w[10] == 1u);
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// hazeSkyVisibilityCellFilter: with the sky on cells, haze_v3_sky_cell_filter runs between the cell pass and the
// upsample every frame, writes its own RG16F volume of the cells' size, and the upsample reads that volume. Turning
// the option off (cells still on) or the cells off releases it; without the cells the option does nothing.
static void testHazeSkyCellFilter() {
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  Settings s;
  s.hazeMode = 1;
  s.aerialPerspectiveFroxelSizePixels = 4;
  s.aerialPerspectiveFroxelDepthSlices = 64;
  s.hazeSkyVisibilityCellPixels = 12;
  s.hazeSkyVisibilitySlices = 32;
  s.hazeSkyVisibilityCellFilter = true;
  renderer.setSettings(s);
  const uint32_t frames = 4;
  for (uint32_t f = 1; f <= frames; ++f) {
    runHazeFrame(gpu, renderer, depth, f, 96, 48);
  }
  auto countFrom = [&](size_t from, PassId p) {
    return uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
  };
  CHECK(countFrom(0, PassId::haze_v3_sky_cell_filter) == frames);
  CHECK(countFrom(0, PassId::haze_v3_sky_visibility) == frames);
  CHECK(countFrom(0, PassId::aerial_perspective_froxel_filter_sky_upsample) == frames);
  const auto last = [&](PassId p) {
    return std::find(gpu.passes.rbegin(), gpu.passes.rend(), uint32_t(p)).base() - gpu.passes.begin();
  };
  CHECK(last(PassId::haze_v3_sky_visibility) < last(PassId::haze_v3_sky_cell_filter));
  CHECK(last(PassId::haze_v3_sky_cell_filter) < last(PassId::aerial_perspective_froxel_filter_sky_upsample));
  // Its volume: the cells' size (8 x 4 x 32 at 96 x 48 with 12 px cells), RG16F; the cell pair stays.
  const std::vector<TextureDesc> filtered = gpu.liveTextures("Haze v3 Sky Visibility Filtered");
  CHECK(filtered.size() == 1);
  CHECK(!filtered.empty() && filtered[0].type == TextureType::Tex3D && filtered[0].format == Format::RG16Float
        && filtered[0].width == 8 && filtered[0].height == 4 && filtered[0].depth == 32);
  CHECK(gpu.liveTextures("Haze v3 Sky Visibility").size() == 3);
  // The filter reads the cells the cell pass just wrote and writes the volume the upsample reads.
  const uint32_t filterPass = uint32_t(PassId::haze_v3_sky_cell_filter) << 8;
  const uint32_t visPass = uint32_t(PassId::haze_v3_sky_visibility) << 8;
  const uint32_t upPass = uint32_t(PassId::aerial_perspective_froxel_filter_sky_upsample) << 8;
  CHECK(gpu.lastResource[filterPass | HAZE_SKY_FILTER_INPUT] == gpu.lastResource[visPass | HAZE_SKY_VIS_OUTPUT]);
  CHECK(gpu.lastResource[filterPass | HAZE_SKY_FILTER_TILE_DEPTH] == gpu.lastResource[visPass | HAZE_SKY_VIS_TILE_DEPTH]);
  CHECK(gpu.lastResource[upPass | AP_FILTER_SKY_VISIBILITY] == gpu.lastResource[filterPass | HAZE_SKY_FILTER_OUTPUT]);
  CHECK(gpu.lastResource[filterPass | HAZE_SKY_FILTER_OUTPUT] != gpu.lastResource[visPass | HAZE_SKY_VIS_OUTPUT]);
  // Its params (cells, edge-aware) and the cell grid's atmosphere args.
  struct Params { uint32_t w[4]; };
  const std::vector<Params> params = gpu.bound<Params>(PassId::haze_v3_sky_cell_filter, HAZE_SKY_FILTER_PARAMS);
  CHECK(params.size() == frames && params.back().w[0] == 8u && params.back().w[1] == 4u && params.back().w[2] == 32u
        && params.back().w[3] == (s.aerialPerspectiveEdgeAwareFilter ? 1u : 0u));
  const std::vector<AtmosphereArgs> fa = gpu.bound<AtmosphereArgs>(PassId::haze_v3_sky_cell_filter,
                                                                   HAZE_SKY_FILTER_ATMOSPHERE_ARGS);
  CHECK(!fa.empty() && fa.back().apFroxelSizeX == 8u && fa.back().apFroxelSizeY == 4u && fa.back().apFroxelSlices == 32u);

  // Option off, cells on: no filter pass, its volume goes, the upsample reads the cells again.
  s.hazeSkyVisibilityCellFilter = false;
  renderer.setSettings(s);
  size_t before = gpu.passes.size();
  runHazeFrame(gpu, renderer, depth, frames + 1, 96, 48);
  CHECK(countFrom(before, PassId::haze_v3_sky_cell_filter) == 0);
  CHECK(countFrom(before, PassId::aerial_perspective_froxel_filter_sky_upsample) == 1);
  CHECK(gpu.liveTextures("Haze v3 Sky Visibility Filtered").empty());
  CHECK(gpu.liveTextures("Haze v3 Sky Visibility").size() == 2);
  CHECK(gpu.lastResource[upPass | AP_FILTER_SKY_VISIBILITY] == gpu.lastResource[visPass | HAZE_SKY_VIS_OUTPUT]);

  // On again, then the cells off: the option alone does nothing and everything of the cells goes.
  s.hazeSkyVisibilityCellFilter = true;
  renderer.setSettings(s);
  runHazeFrame(gpu, renderer, depth, frames + 2, 96, 48);
  CHECK(gpu.liveTextures("Haze v3 Sky Visibility Filtered").size() == 1);
  s.hazeSkyVisibilityCellPixels = 0;
  s.hazeSkyVisibilitySlices = 0;
  renderer.setSettings(s);
  before = gpu.passes.size();
  runHazeFrame(gpu, renderer, depth, frames + 3, 96, 48);
  runHazeFrame(gpu, renderer, depth, frames + 4, 96, 48);
  CHECK(countFrom(before, PassId::haze_v3_sky_cell_filter) == 0);
  CHECK(countFrom(before, PassId::haze_v3_sky_visibility) == 0);
  CHECK(countFrom(before, PassId::aerial_perspective_froxel_filter) == 2);
  CHECK(gpu.liveTextures("Haze v3 Sky").empty());

  // On with cells, then release: nothing left.
  s.hazeSkyVisibilityCellPixels = 12;
  renderer.setSettings(s);
  runHazeFrame(gpu, renderer, depth, frames + 5, 96, 48);
  CHECK(gpu.liveTextures("Haze v3 Sky Visibility Filtered").size() == 1);
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
}

// The v3 haze with local lights and a scene TLAS: with Local Light Shadows the froxel lighting pass traces one
// shadow ray per froxel toward a light of its cluster (with or without Scene Shadows), the local-light
// visibility filter runs, the lit medium reads the filtered aux volume the composite's glow also gets
// (FrameOutputs::apFroxelAux) and the flag says so. Without lamps or without the option nothing is traced for
// them and the flag stays 0. The sun's far-field pass stays tied to Scene Shadows alone.
static void testHazeLocalShadow() {
  struct Case { bool sun, local, lamps; };
  const Case cases[] = {
    { false, true, true }, { true, true, true }, { true, false, true }, { false, true, false }, { false, false, true },
  };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();  // host-owned linear view Z
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveSceneShadow = c.sun;
    s.aerialPerspectiveLocalLightShadows = c.local;
    s.aerialPerspectiveLocalLights = true;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    LocalLight lamp;
    lamp.type = LocalLight::Type::Sphere;
    lamp.position = Vector3(0.0f, 2.0f, 20.0f);
    lamp.radiance = Vector3(5e4f, 4e4f, 3e4f);
    lamp.radius = 0.2f;
    for (uint32_t frame = 1; frame <= 4; ++frame) {
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 999;
      in.localLights = c.lamps ? &lamp : nullptr;
      in.localLightCount = c.lamps ? 1u : 0u;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
    const bool localTraced = c.local && c.lamps;
    const bool traced = c.sun || localTraced;
    auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
    CHECK(renderer.outputs().args.apLocalLightCount == (c.lamps ? 1u : 0u));
    CHECK(count(PassId::haze_v3_lit_medium) == 4 && count(PassId::haze_v3_integrate) == 4);
    CHECK(count(PassId::aerial_perspective_froxel_lighting_traced) == (traced ? 4 : 0));
    CHECK(count(PassId::aerial_perspective_tile_depth) == (traced ? 4 : 0));
    CHECK(count(PassId::aerial_perspective_froxel_lighting) == 0);
    CHECK(count(PassId::aerial_perspective_froxel_integrate) == 0);
    CHECK(count(PassId::aerial_perspective_froxel_filter) == (localTraced || c.sun ? 4 : 0));
    CHECK(renderer.outputs().args.hazeSkyShadow == (c.sun ? 1u : 0u));
    CHECK(count(PassId::haze_v3_far_sun) == (c.sun ? 4 : 0));
    CHECK(renderer.outputs().args.hazeFarSunShadow == (c.sun ? 1u : 0u));
    CHECK(renderer.outputs().args.hazeLocalShadow == (localTraced ? 1u : 0u));
    // The lit medium and the composite's glow read the same (filtered) local-light visibility.
    CHECK(gpu.litLocalVisibility != 0 && gpu.litLocalVisibility == renderer.outputs().apFroxelAux);
    if (localTraced) {
      const auto lit = std::find(gpu.passes.begin(), gpu.passes.end(), uint32_t(PassId::haze_v3_lit_medium));
      const auto filter = std::find(gpu.passes.begin(), gpu.passes.end(),
                                    uint32_t(PassId::aerial_perspective_froxel_filter));
      CHECK(filter < lit);
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }
}

// Runs the v3 haze for four frames (camera at y 2 looking down +Z, 64x32) and returns the renderer's outputs.
struct HazeRun {
  bool interior = false, sealed = false, tlas = true;
  float hostFogMeters = 0.0f;  // world units (FrameInputs::hostFogVisibilityWorldUnits)
  Vector3 hostFogColor = Vector3(1.0f, 1.0f, 1.0f);
  const LocalLight* lights = nullptr;
  uint32_t lightCount = 0u;
  uint32_t firstFrame = 1u, frames = 4u;
};

static void runHaze(Renderer& renderer, LifetimeGpu& gpu, GpuHandle depth, const HazeRun& r) {
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  for (uint32_t frame = r.firstFrame; frame < r.firstFrame + r.frames; ++frame) {
    FrameInputs in;
    in.frameIndex = frame;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = frame == 1;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.hostUnitsPerMeter = 1.0f;
    in.renderWidth = 64;
    in.renderHeight = 32;
    in.opaqueTlas = r.tlas ? 999 : 0;
    in.interior = r.interior;
    in.sealed = r.sealed;
    in.hostFogVisibilityWorldUnits = r.hostFogMeters;  // 1 unit per meter here
    in.hostFogColor = r.hostFogColor;
    in.localLights = r.lights;
    in.localLightCount = r.lightCount;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, depth, 1e9f);
  }
}

// Haze Near Clear Zone: off by default, in km in the args, never past the froxel range, and none without v3.
static void testHazeNearFade() {
  struct Case { int mode; float meters; };
  const Case cases[] = { { 1, 0.0f }, { 1, 10.0f }, { 2, 10.0f }, { 1, 1000.0f }, { 0, 10.0f } };
  CHECK(Settings().hazeNearFadeMeters == 0.0f);
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = c.mode;
    s.hazeNearFadeMeters = c.meters;
    renderer.setSettings(s);
    runHaze(renderer, gpu, depth, HazeRun());
    const AtmosphereArgs& o = renderer.outputs().args;
    const float rangeKm = o.apFroxelRange / o.apWorldUnitsPerKm;
    const float expected = c.mode != 0 ? std::min(c.meters * 0.001f, rangeKm) : 0.0f;
    CHECK(std::abs(o.hazeNearFadeKm - expected) < 1e-6f);
  }
}

// Interiors (FrameInputs::interior) pick the medium only: the interior's own fog, even through the room, and
// no atmosphere. The sun and the sky stay, shadowed by the scene: the sky's visibility is traced and filtered
// (edge-aware) and the lit medium takes it. Only a host-verified sealed interior, or one with nothing to measure
// by (no TLAS, Scene Shadows off), drops them (hazeSealed), as interiors always did before. Exteriors trace the
// sky too. The interior's fog visibility reaches the args (the "RedRocket01 = 0 at 60 m" question):
// sigma = ln(50) / 60 m = 65.2 / km, H = 10 000 km.
static void testHazeOpenness() {
  struct Case { bool interior, sealed, tlas, sceneShadow; uint32_t sealedArg, skyShadow, interiorArg; };
  const Case cases[] = {
    { false, false, true, true, 0u, 1u, 0u },   // exterior: sky traced
    { true, false, true, true, 0u, 1u, 1u },    // interior with windows: medium only, sky traced
    { true, true, true, true, 1u, 0u, 1u },     // sealed (host-verified): no sun or sky
    { true, false, false, true, 1u, 0u, 1u },   // no TLAS: the old fallback
    { true, false, true, false, 1u, 0u, 1u },   // Scene Shadows off: the old fallback
    { false, true, true, true, 0u, 1u, 0u },    // sealed without interior means nothing
  };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveSceneShadow = c.sceneShadow;
    s.hazeInteriorFogVisibilityMeters = 60.0f;
    s.fogVisibilityMeters = 1000.0f;
    renderer.setSettings(s);
    HazeRun r;
    r.interior = c.interior;
    r.sealed = c.sealed;
    r.tlas = c.tlas;
    runHaze(renderer, gpu, depth, r);
    auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
    const AtmosphereArgs& o = renderer.outputs().args;
    CHECK(o.hazeInterior == c.interiorArg && o.hazeSealed == c.sealedArg && o.hazeSkyShadow == c.skyShadow);
    CHECK(gpu.litArgs.hazeInterior == c.interiorArg && gpu.litArgs.hazeSealed == c.sealedArg);
    CHECK(gpu.litArgs.hazeSkyShadow == c.skyShadow);
    CHECK(count(PassId::aerial_perspective_froxel_filter) == (c.skyShadow ? 4 : 0));
    if (c.skyShadow) {
      // ApFilterArgs: B radius 0 (no lamps), the grid, the sky radius 1, edge-aware on.
      CHECK(gpu.filterArgs[0] == 0u && gpu.filterArgs[4] == 1u && gpu.filterArgs[5] == 1u);
      // Word 7: the share of sky under which a crack's light is left out, by default on.
      float pinholes = 0.0f;
      std::memcpy(&pinholes, &gpu.filterArgs[7], sizeof(pinholes));
      CHECK(pinholes == 0.15f);
      // The lit medium and the composite read the filtered copy.
      CHECK(gpu.litLocalVisibility == renderer.outputs().apFroxelAux);
    }
    if (c.interior) {
      CHECK(std::fabs(o.fogExtinctionPerKm - 3.912f / 0.06f) < 1e-3f && o.fogScaleHeightKm == 1.0e4f);
      CHECK(std::fabs(gpu.litArgs.fogExtinctionPerKm - 3.912f / 0.06f) < 1e-3f);
    } else {
      CHECK(std::fabs(o.fogExtinctionPerKm - 3.912f) < 1e-4f);
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
  }

  // Edge-aware filter off.
  {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.aerialPerspectiveEdgeAwareFilter = false;
    renderer.setSettings(s);
    runHaze(renderer, gpu, depth, HazeRun {});
    CHECK(gpu.filterArgs[5] == 0u);
    renderer.releaseGpuResources(gpu);
  }
}

// hazeSkipEmptyInterior: in an interior without fog one frame writes the empty integrated volume and the frames after
// it leave the lighting, the sun map, the lit medium and the integration out. The sky's visibility keeps its passes
// (the host's particles read it) unless the interior is sealed. Fog brings every pass back in its first frame, with the
// lighting history restarted, and the far field, idle in every interior, is whole on the first frame outdoors.
static void testHazeSkipEmptyInterior() {
  struct Step { bool interior; float fogMeters; uint32_t frames; };
  const Step steps[] = { { false, 0.0f, 2 }, { true, 0.0f, 10 }, { true, 50.0f, 3 }, { true, 0.0f, 4 }, { false, 0.0f, 2 } };
  for (int variant = 0; variant < 4; ++variant) {
    const bool on = variant != 0;
    const bool skyCells = variant != 2;  // 2: the sky is traced in the lighting pass, which then has to run
    const bool sealed = variant == 3;
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.fogVisibilityMeters = 1000.0f;
    s.hazeSkipEmptyInterior = on;
    s.hazeSkyVisibilityCellPixels = skyCells ? 12 : 0;
    s.hazeSunShadowMap = 1;
    renderer.setSettings(s);
    uint32_t frame = 1u;
    for (const Step& step : steps) {
      const bool entered = step.interior && frame > 1u;
      for (uint32_t i = 0; i < step.frames; ++i, ++frame) {
        const size_t before = gpu.passes.size();
        HazeRun r;
        r.interior = step.interior;
        r.sealed = sealed;
        r.hostFogMeters = step.fogMeters;
        r.firstFrame = frame;
        r.frames = 1u;
        runHaze(renderer, gpu, depth, r);
        const auto n = [&](PassId p) { return uint32_t(std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(p))); };
        const uint32_t lighting = n(PassId::aerial_perspective_froxel_lighting_traced)
          + n(PassId::aerial_perspective_froxel_lighting_traced_sunmap);
        const bool empty = on && step.interior && step.fogMeters <= 0.0f;
        CHECK(n(PassId::haze_v3_lit_medium) == (empty && i > 0u ? 0u : 1u));
        CHECK(n(PassId::haze_v3_integrate) == (empty && i > 0u ? 0u : 1u));
        CHECK(lighting == (empty && (skyCells || sealed) ? 0u : 1u));
        CHECK(n(PassId::haze_v3_far_sun) == (on && step.interior ? 0u : 1u));
        const bool skySeen = !(step.interior && sealed);
        CHECK(n(PassId::haze_v3_sky_visibility) == (skySeen && skyCells ? 1u : 0u));
        CHECK(renderer.outputs().args.hazeSkyShadow == (skySeen ? 1u : 0u));
        CHECK(renderer.outputs().apNearScatter != 0u);
        if (empty) {
          CHECK(renderer.outputs().args.hazeFarSunShadow == 0u && renderer.outputs().args.hazeLocalShadow == 0u);
        }
        // Outdoors the far field is rebuilt every frame, in an interior every 8th.
        const uint32_t far = n(PassId::aerial_perspective_far);
        if (!on || !step.interior) {
          CHECK(far == 1u);
        } else if (step.fogMeters <= 0.0f && step.frames == 10u) {
          CHECK(far == (i == 7u ? 1u : 0u));
        }
        // The lighting pass starts over when it comes back.
        if (on && (skyCells || sealed) && entered && lighting == 1u && !gpu.lightingCalls.empty()) {
          const std::vector<AtmosphereArgs> a = gpu.bound<AtmosphereArgs>(PassId::aerial_perspective_froxel_lighting_traced,
                                                                         AP_LIGHTING_ATMOSPHERE_ARGS);
          CHECK(i != 0u || (!a.empty() && a.back().apHistoryReset == 1u));
        }
      }
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// The host's game fog (FrameInputs::hostFogVisibilityWorldUnits, Remix's D3D9 fog): the v3 fog is the denser of it and
// the configured one at the fog's base, outdoors and in an interior, and its tint follows the denser one.
static void testHazeHostFog() {
  struct Case { bool interior; float host; float expectSigma; bool hostTint; };
  const float sigma1000 = 3.912f, sigma300 = 3.912f / 0.3f, sigma60 = 3.912f / 0.06f, sigma30 = 3.912f / 0.03f;
  const Case cases[] = {
    { false, 0.0f, sigma1000, false }, { false, 300.0f, sigma300, true }, { false, 4000.0f, sigma1000, false },
    { true, 0.0f, sigma60, false }, { true, 30.0f, sigma30, true }, { true, 300.0f, sigma60, false },
  };
  for (const Case& c : cases) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.fogVisibilityMeters = 1000.0f;
    s.hazeInteriorFogVisibilityMeters = 60.0f;
    s.fogTint = Vector3(1.0f, 1.0f, 1.0f);
    renderer.setSettings(s);
    HazeRun r;
    r.interior = c.interior;
    r.hostFogMeters = c.host;
    r.hostFogColor = Vector3(0.4f, 0.2f, 0.1f);  // normalised to (1, 0.5, 0.25)
    runHaze(renderer, gpu, depth, r);
    const AtmosphereArgs& o = renderer.outputs().args;
    CHECK(std::fabs(o.fogExtinctionPerKm - c.expectSigma) < 1e-3f * c.expectSigma);
    if (c.hostTint) {
      CHECK(std::fabs(o.fogTintR - 1.0f) < 1e-5f && std::fabs(o.fogTintG - 0.5f) < 1e-5f && std::fabs(o.fogTintB - 0.25f) < 1e-5f);
    } else if (c.host > 0.0f) {
      // A thinner game fog pulls the tint toward its colour in proportion to its density.
      const float share = (3.912f / (c.host * 0.001f)) / c.expectSigma;
      CHECK(std::fabs(o.fogTintG - (1.0f - 0.5f * share)) < 1e-4f);
    } else {
      CHECK(o.fogTintR == 1.0f && o.fogTintG == 1.0f && o.fogTintB == 1.0f);
    }
    renderer.releaseGpuResources(gpu);
  }
  // The host gives world units; NUMOS converts with the haze's scale (unitsPerMeter x hazeWorldScale):
  // 42000 units at 70 units per meter and haze world scale 2 are 300 haze meters.
  {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.fogVisibilityMeters = 1000.0f;
    s.unitsPerMeter = 70.0f;
    s.hazeWorldScale = 2.0f;
    renderer.setSettings(s);
    HazeRun r;
    r.hostFogMeters = 42000.0f;
    runHaze(renderer, gpu, depth, r);
    CHECK(std::fabs(renderer.outputs().args.fogExtinctionPerKm - sigma300) < 1e-3f * sigma300);
    renderer.releaseGpuResources(gpu);
  }
  // Legacy takes no host fog (its composite draws the game's fog itself).
  {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 0;
    s.fogVisibilityMeters = 1000.0f;
    renderer.setSettings(s);
    HazeRun r;
    r.hostFogMeters = 100.0f;
    runHaze(renderer, gpu, depth, r);
    CHECK(std::fabs(renderer.outputs().args.fogExtinctionPerKm - sigma1000) < 1e-4f);
    renderer.releaseGpuResources(gpu);
  }
}

// RedRocket01 (a cave interior lit by 37 dim lamps, fade 0.16-0.27) read exactly 0 haze in v3 and the reference
// with Interior Fog Visibility 60 m. FO4's lamps (FO4-Remix light_record.h, engine-matched): emitter radius r,
// radiance 0.1138 x fade x (1 - f^2)^2 x (f R / r)^2 x colour with f = 0.5 and the game radius R. Their reach at
// Local Light Cutoff 0.002 is r sqrt(pi L / cutoff): with R = 5.7 m and r = 0.15 m about 12 m. They must all reach
// the haze (in front of the camera) and the fog must be there.
static void testHazeInteriorDimLamps() {
  std::vector<LocalLight> lamps;
  for (int i = 0; i < 37; ++i) {
    const float fade = 0.16f + 0.11f * float(i % 4) / 3.0f;
    const float gameRadius = 5.7f, emitter = 0.15f, f = 0.5f;
    const float w = (1.0f - f * f) * (1.0f - f * f);
    const float l = 0.1138f * fade * w * (f * gameRadius / emitter) * (f * gameRadius / emitter);
    LocalLight lamp;
    lamp.type = LocalLight::Type::Sphere;
    lamp.position = Vector3(-6.0f + 0.35f * float(i), 1.0f + 0.1f * float(i % 5), 3.0f + 0.3f * float(i));
    lamp.radiance = Vector3(l, 0.8f * l, 0.6f * l);
    lamp.radius = emitter;
    lamps.push_back(lamp);
  }
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();
  Renderer renderer;
  Settings s;
  s.hazeMode = 1;
  s.hazeInteriorFogVisibilityMeters = 60.0f;
  renderer.setSettings(s);
  HazeRun r;
  r.interior = true;
  r.lights = lamps.data();
  r.lightCount = uint32_t(lamps.size());
  runHaze(renderer, gpu, depth, r);
  const AtmosphereArgs& o = renderer.outputs().args;
  CHECK(o.hazeInterior == 1u && o.hazeSealed == 0u);
  CHECK(std::fabs(o.fogExtinctionPerKm - 3.912f / 0.06f) < 1e-3f);
  CHECK(o.apLocalLightCount == 37u);
  CHECK(gpu.litArgs.apLocalLightCount == 37u && gpu.litArgs.apLocalLightShadows == 1u);
  renderer.releaseGpuResources(gpu);
}

// Local fog volumes on the CPU (src/haze_volumes.h): the bounding sphere holds the shape, only volumes in view
// are kept, the nearest HAZE_MAX_VOLUMES of them, uploaded in the host's (priority) order.
static void testHazeVolumeSelection() {
  const auto len = [](const Vector3& a) { return std::sqrt(dot(a, a)); };
  // Bounds: a rotated box's farthest corner, an ellipsoid's longest axis, a skewed ellipsoid's points.
  {
    FogVolume box;
    box.shape = FogVolume::Box;
    const float c = std::cos(0.5f), s = std::sin(0.5f);
    box.halfAxisX = Vector3(10.0f * c, 0.0f, 10.0f * s);
    box.halfAxisY = Vector3(0.0f, 2.0f, 0.0f);
    box.halfAxisZ = Vector3(-3.0f * s, 0.0f, 3.0f * c);
    CHECK(std::fabs(hazeVolumeBoundRadius(box) - std::sqrt(100.0f + 4.0f + 9.0f)) < 1e-4f);
    FogVolume ellipsoid = box;
    ellipsoid.shape = FogVolume::Ellipsoid;
    CHECK(std::fabs(hazeVolumeBoundRadius(ellipsoid) - 10.0f) < 1e-4f);
    FogVolume skewed = ellipsoid;
    skewed.halfAxisY = Vector3(6.0f, 2.0f, 6.0f);  // not at a right angle to X
    const float bound = hazeVolumeBoundRadius(skewed);
    float farthest = 0.0f;
    for (int i = 0; i < 64; ++i) {
      for (int j = 0; j < 32; ++j) {
        const float phi = 6.2831853f * float(i) / 64.0f, theta = 3.14159265f * (float(j) + 0.5f) / 32.0f;
        const Vector3 p = skewed.halfAxisX * (std::sin(theta) * std::cos(phi)) + skewed.halfAxisY * (std::sin(theta) * std::sin(phi))
                        + skewed.halfAxisZ * std::cos(theta);
        farthest = std::max(farthest, len(p));
      }
    }
    CHECK(bound >= farthest && bound < 1.5f * farthest);
    HazeFogVolume g;
    FogVolume flat;
    flat.halfAxisZ = Vector3(0.0f, 0.0f, 0.0f);
    CHECK(!packHazeVolume(flat, g));
    CHECK(packHazeVolume(box, g) && g.shape == HAZE_VOLUME_SHAPE_BOX && g.boundRadius == hazeVolumeBoundRadius(box));
    // toUnit takes a half axis to a unit axis.
    const Vector3 hx = box.halfAxisX;
    CHECK(std::fabs(g.toUnitX.x * hx.x + g.toUnitX.y * hx.y + g.toUnitX.z * hx.z - 1.0f) < 1e-5f);
    CHECK(std::fabs(g.toUnitY.x * hx.x + g.toUnitY.y * hx.y + g.toUnitY.z * hx.z) < 1e-5f);
  }

  // The camera at the origin looking along +Z, 90 degrees each way, a 1000 m range.
  HazeVolumeView view;
  view.position = Vector3(0.0f, 0.0f, 0.0f);
  view.forward = Vector3(0.0f, 0.0f, 1.0f);
  const float r = std::sqrt(0.5f);
  view.planes[0] = Vector3(r, 0.0f, r);
  view.planes[1] = Vector3(-r, 0.0f, r);
  view.planes[2] = Vector3(0.0f, r, r);
  view.planes[3] = Vector3(0.0f, -r, r);
  view.range = 1000.0f;
  auto sphere = [](float x, float y, float z, float radius) {
    FogVolume v;
    v.center = Vector3(x, y, z);
    v.halfAxisX = Vector3(radius, 0.0f, 0.0f);
    v.halfAxisY = Vector3(0.0f, radius, 0.0f);
    v.halfAxisZ = Vector3(0.0f, 0.0f, radius);
    return v;
  };
  std::vector<FogVolume> list = {
    sphere(0.0f, 0.0f, 100.0f, 10.0f),     // 0: ahead
    sphere(0.0f, 0.0f, -100.0f, 10.0f),    // 1: behind
    sphere(0.0f, 0.0f, -5.0f, 10.0f),      // 2: around the camera
    sphere(0.0f, 0.0f, 1200.0f, 100.0f),   // 3: past the range
    sphere(0.0f, 0.0f, 1050.0f, 100.0f),   // 4: reaches into the range's end
    sphere(-300.0f, 0.0f, 100.0f, 50.0f),  // 5: off to the left
    sphere(-130.0f, 0.0f, 100.0f, 50.0f),  // 6: reaches in from the left
  };
  // 7: a long thin box lying across the view, its centre far outside the side planes but its end inside.
  FogVolume bar = sphere(-400.0f, 0.0f, 300.0f, 1.0f);
  bar.shape = FogVolume::Box;
  bar.halfAxisX = Vector3(350.0f, 0.0f, 0.0f);
  list.push_back(bar);
  std::vector<HazeFogVolume> out;
  HazeVolumeSelection sel = selectHazeVolumes(list.data(), list.size(), view, out);
  CHECK(sel.offered == 8u && sel.inView == 5u && sel.used == 5u && out.size() == 5u);
  if (out.size() == 5u) {
    const float zs[5] = { 100.0f, -5.0f, 1050.0f, 100.0f, 300.0f };  // the host's order: 0, 2, 4, 6, 7
    for (size_t i = 0; i < 5; ++i) {
      CHECK(out[i].center.z == zs[i]);
    }
  }

  // More than the limit in view: the nearest are kept, then handed over in the host's order.
  std::vector<FogVolume> many;
  for (uint32_t i = 0; i < HAZE_MAX_VOLUMES + 10u; ++i) {
    // Far ones first in the list: the nearest are the last.
    many.push_back(sphere(0.0f, 0.0f, 900.0f - 10.0f * float(i), 2.0f));
  }
  sel = selectHazeVolumes(many.data(), many.size(), view, out);
  CHECK(sel.inView == HAZE_MAX_VOLUMES + 10u && sel.used == HAZE_MAX_VOLUMES && out.size() == HAZE_MAX_VOLUMES);
  bool ordered = true;
  for (size_t i = 0; i < out.size(); ++i) {
    ordered = ordered && out[i].center.z == 900.0f - 10.0f * float(i + 10u);
  }
  CHECK(ordered);
  // Ties (every volume the camera is inside is at distance 0): the host's order decides which stay.
  std::vector<FogVolume> around;
  for (uint32_t i = 0; i < HAZE_MAX_VOLUMES + 4u; ++i) {
    around.push_back(sphere(0.0f, 0.0f, 0.0f, 20.0f + float(i)));
  }
  sel = selectHazeVolumes(around.data(), around.size(), view, out);
  CHECK(out.size() == HAZE_MAX_VOLUMES && out.front().boundRadius == 20.0f && out.back().boundRadius == 20.0f + float(HAZE_MAX_VOLUMES - 1u));
}

// Fog volumes through the renderer: given from the first frame (the volume list existed only after its first
// fill once), the mask pass runs only while one is in view, the lit pass sees the used count, and the
// outputs report it.
static void testHazeVolumes() {
  LifetimeGpu gpu;
  const GpuHandle depth = gpu.make();  // host-owned linear view Z
  Renderer renderer;
  Settings s;
  s.hazeMode = 1;
  renderer.setSettings(s);
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  auto volume = [](float z) {
    FogVolume v;
    v.center = Vector3(0.0f, 2.0f, z);
    v.halfAxisX = Vector3(5.0f, 0.0f, 0.0f);
    v.halfAxisY = Vector3(0.0f, 5.0f, 0.0f);
    v.halfAxisZ = Vector3(0.0f, 0.0f, 5.0f);
    return v;
  };
  const FogVolume both[2] = { volume(50.0f), volume(-50.0f) };
  const FogVolume behind[1] = { volume(-50.0f) };
  uint32_t frame = 0;
  auto run = [&](const FogVolume* volumes, uint32_t count, uint32_t frames) {
    for (uint32_t i = 0; i < frames; ++i) {
      ++frame;
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.fogVolumes = volumes;
      in.fogVolumeCount = count;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
    }
  };
  auto count = [&](PassId p) { return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(p)); };
  run(both, 2u, 3u);
  CHECK(count(PassId::haze_v3_volume_mask) == 3 && count(PassId::haze_v3_lit_medium) == 3);
  CHECK(gpu.litArgs.hazeVolumeCount == 1u);
  const FrameOutputs& o = renderer.outputs();
  CHECK(o.fogVolumesOffered == 2u && o.fogVolumesInView == 1u && o.fogVolumesUsed == 1u && o.fogVolumeBlocksOverCap == 0u);
  // Only a volume behind the camera: no mask pass, nothing for the lit pass.
  run(behind, 1u, 2u);
  CHECK(count(PassId::haze_v3_volume_mask) == 3 && count(PassId::haze_v3_lit_medium) == 5);
  CHECK(gpu.litArgs.hazeVolumeCount == 0u);
  CHECK(renderer.outputs().fogVolumesOffered == 1u && renderer.outputs().fogVolumesUsed == 0u);
  // Legacy haze: volumes are not used at all.
  s.hazeMode = 0;
  renderer.setSettings(s);
  run(both, 2u, 2u);
  CHECK(count(PassId::haze_v3_volume_mask) == 3 && renderer.outputs().fogVolumesUsed == 0u);
  renderer.releaseGpuResources(gpu);
  CHECK(gpu.live.size() == 1 && gpu.live.count(depth) == 1);
}

// Every haze speed option together with what also shapes the near field: fog volumes, the clear zone around the camera
// (hazeNearFadeMeters) and a ground level that Ground Level: Auto still moves. Each frame the volume mask is written
// before the lit medium, whichever variant runs; the lit medium and the outputs carry the same volume list and mask;
// and the fog light table and the sky fog LUT are built with the very args the frame publishes (a host that reads
// them with other args would draw another fog). Each option alone does the same, and nothing leaks.
static void testHazeSpeedOptionsWithVolumes() {
  struct Option { const char* what; void (*set)(Settings&); };
  const Option options[] = {
    { "none", [](Settings&) {} },
    { "fog light table", [](Settings& s) { s.hazeFogLightTable = true; } },
    { "roll noise", [](Settings& s) { s.hazeRollNoiseTexture = true; s.hazeRollSkipThinFog = true; } },
    { "sun map", [](Settings& s) { s.hazeSunShadowMap = 1; s.hazeSunShadowMapFrames = 2; } },
    { "sun phase", [](Settings& s) { s.hazeSunPhasePerPixel = true; } },
    { "sky cells", [](Settings& s) { s.hazeSkyVisibilityCellPixels = 16; s.hazeSkyVisibilityCellFilter = true; } },
    { "far sun", [](Settings& s) { s.hazeFarSunInterval = 2; s.hazeFarSunHalfRays = true; } },
    { "sky fog", [](Settings& s) { s.hazeSkyFogLut = true; s.hazeSkyFogLutSize = 64; s.hazeCloudFogShortcut = true; } },
    { "intervals", [](Settings& s) { s.hazeLitMediumInterval = 2; s.aerialPerspectiveFarLutInterval = 2; } },
    { "all", [](Settings& s) {
      s.hazeFogLightTable = true;
      s.hazeRollNoiseTexture = true;
      s.hazeRollSkipThinFog = true;
      s.hazeSunShadowMap = 1;
      s.hazeSunShadowMapFrames = 2;
      s.hazeSunPhasePerPixel = true;
      s.hazeSkyVisibilityCellPixels = 16;
      s.hazeSkyVisibilityCellFilter = true;
      s.hazeFarSunInterval = 2;
      s.hazeFarSunHalfRays = true;
      s.hazeSkyFogLut = true;
      s.hazeSkyFogLutSize = 64;
      s.hazeCloudFogShortcut = true;
      s.hazeLitMediumInterval = 2;
      s.aerialPerspectiveFarLutInterval = 2;
    } },
  };
  const PassId litPasses[] = { PassId::haze_v3_lit_medium, PassId::haze_v3_lit_medium_table, PassId::haze_v3_lit_medium_roll,
                               PassId::haze_v3_lit_medium_table_roll, PassId::haze_v3_lit_medium_interval,
                               PassId::haze_v3_lit_medium_table_interval, PassId::haze_v3_lit_medium_roll_interval,
                               PassId::haze_v3_lit_medium_table_roll_interval };
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  for (const Option& option : options) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.unitsPerMeter = 1.0f;
    s.hazeMode = 1;
    s.fogVisibilityMeters = 300.0f;
    s.hazeRollTurbulence = 1.0f;
    s.hazeRollFeatureMeters = 6.0f;
    s.hazeNearFadeMeters = 10.0f;
    option.set(s);
    renderer.setSettings(s);
    FogVolume box;
    box.halfAxisX = Vector3(5.0f, 0.0f, 0.0f);
    box.halfAxisY = Vector3(0.0f, 5.0f, 0.0f);
    box.halfAxisZ = Vector3(0.0f, 0.0f, 5.0f);
    float firstAltitude = 0.0f, lastAltitude = 0.0f;
    const char* wrong = nullptr;  // the first thing that did not hold
    const auto need = [&wrong](bool holds, const char* what) {
      if (!holds && !wrong) {
        wrong = what;
      }
    };
    for (uint32_t frame = 1; frame <= 24; ++frame) {
      const bool inView = frame <= 16;  // then only behind the camera
      box.center = Vector3(0.0f, 2.0f, inView ? 50.0f : -50.0f);
      // The ground around the camera drops by 12 m on frame 6; the level eases down over the next frames.
      Vector3 points[32];
      for (int i = 0; i < 32; ++i) {
        points[i] = Vector3(float(i % 8) * 25.0f, frame < 6 ? 0.0f : -12.0f, float(i / 8) * 25.0f);
      }
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 999;
      in.hostReadsSunLobe = true;
      in.groundPoints = points;
      in.groundPointCount = 32;
      in.fogVolumes = &box;
      in.fogVolumeCount = 1;
      const size_t before = gpu.passes.size();
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, depth, 1e9f);
      const FrameOutputs& o = renderer.outputs();
      const auto first = [&](PassId p) { return std::find(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(p)); };
      if (frame == 5) {
        firstAltitude = o.args.apCameraAltitudeKm;
      }
      lastAltitude = o.args.apCameraAltitudeKm;

      // One lit medium, after the mask, with the published list and mask.
      uint32_t lits = 0;
      for (PassId lit : litPasses) {
        const auto at = first(lit);
        if (at == gpu.passes.end()) {
          continue;
        }
        ++lits;
        const auto mask = first(PassId::haze_v3_volume_mask);
        need(inView ? mask < at : mask == gpu.passes.end(), "the mask pass before the lit medium, only with a volume in view");
        need(o.hazeVolumes != 0 && o.hazeVolumeMask != 0, "the volume list and mask published");
        need(gpu.lastResource[(uint32_t(lit) << 8) | HAZE_LIT_VOLUME_MASK] == o.hazeVolumeMask, "the lit medium's mask");
        const std::vector<AtmosphereArgs> litArgs = gpu.bound<AtmosphereArgs>(lit, HAZE_LIT_ATMOSPHERE_ARGS);
        need(!litArgs.empty() && litArgs.back().hazeVolumeCount == (inView ? 1u : 0u)
             && litArgs.back().hazeNearFadeKm == o.args.hazeNearFadeKm
             && litArgs.back().apCameraAltitudeKm == o.args.apCameraAltitudeKm, "the lit medium's args");
      }
      need(lits == 1u, "one lit medium");
      need(o.args.hazeVolumeCount == (inView ? 1u : 0u) && std::fabs(o.args.hazeNearFadeKm - 0.01f) < 1e-6f,
           "the volume count and the clear zone published");

      // The two lookups a host reads: the args they were built with are the published ones.
      const auto sameFog = [&](const AtmosphereArgs& a) {
        return a.apCameraAltitudeKm == o.args.apCameraAltitudeKm && a.fogBaseAltitudeKm == o.args.fogBaseAltitudeKm
          && a.fogScaleHeightKm == o.args.fogScaleHeightKm && a.hazeNearFadeKm == o.args.hazeNearFadeKm
          && a.hazeVolumeCount == o.args.hazeVolumeCount && a.apFroxelRange == o.args.apFroxelRange;
      };
      if (s.hazeFogLightTable) {
        const std::vector<AtmosphereArgs> a = gpu.bound<AtmosphereArgs>(PassId::haze_v3_fog_light_table, HAZE_FLT_ATMOSPHERE_ARGS);
        need(o.hazeFogLightTable != 0 && first(PassId::haze_v3_fog_light_table) != gpu.passes.end() && sameFog(a.back()),
             "the fog light table, with the published args");
      }
      if (s.hazeSkyFogLut && frame > 1) {
        const std::vector<AtmosphereArgs> a = gpu.bound<AtmosphereArgs>(PassId::haze_v3_sky_fog_lut, HAZE_SKY_FOG_ATMOSPHERE_ARGS);
        need(o.hazeSkyFogLut != 0 && first(PassId::haze_v3_sky_fog_lut) != gpu.passes.end() && sameFog(a.back()),
             "the sky fog LUT, with the published args");
      }
      if (wrong) {
        std::printf("FAILED haze speed option \"%s\", frame %u: %s\n", option.what, frame, wrong);
        break;
      }
    }
    CHECK(!wrong);
    CHECK(lastAltitude > firstAltitude);  // the ground level did move
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// The levels of the cloud shadow maps under a turning sun, as Renderer::updateCloudShadowMap bakes them:
// 32 of a level's 256 rows per frame. No level may be left out, however fast the sun turns.
static void testCloudShadowSchedule() {
  constexpr int kLevels = 8;
  constexpr float kWider[4] = { 1.0f, 3.3f, 11.0f, 40.0f };
  constexpr float kRebake = 0.1f, kMaxLag = 0.25f;
  // Degrees per frame: a day in 24 hours, in 72 minutes and in 48 minutes at 60 fps.
  for (const float perFrame : { 0.00007f, 0.0014f, 0.0021f }) {
    CloudShadowLevelAge ages[kLevels];
    for (int i = 0; i < kLevels; ++i) {
      ages[i].halfWidthKm = 6.0f * kWider[i % 4];
    }
    int bakes[kLevels] = {}, total = 0;
    float longest[kLevels] = {}, turnOfJob = 0.0f;
    const int frames = int(10.0f / perFrame);  // ten degrees
    for (int frame = 0, job = -1, row = 0; frame < frames; ++frame) {
      for (int i = 0; i < kLevels; ++i) {
        ages[i].turnDegrees += perFrame;
        longest[i] = std::max(longest[i], ages[i].turnDegrees);
      }
      turnOfJob += perFrame;
      if (job < 0) {
        job = nextCloudShadowLevel(ages, kLevels, ages[0].halfWidthKm, kRebake, kMaxLag);
        row = 0;
        turnOfJob = 0.0f;
      }
      if (job >= 0 && (row += 32) >= 256) {
        ages[job].turnDegrees = turnOfJob;
        ++bakes[job];
        ++total;
        job = -1;
      }
    }
    for (int i = 0; i < kLevels; ++i) {
      CHECK(bakes[i] >= 30);
      CHECK(longest[i] < (i % 4 == 0 ? 0.25f : 0.4f));
    }
    CHECK(total < 480);  // all eight at the finest level's rate would be 800
  }

  // Changed clouds: every level gets its turn, also with a still sun.
  CloudShadowLevelAge ages[kLevels];
  bool seen[kLevels] = {};
  for (int i = 0; i < kLevels; ++i) {
    ages[i].stale = true;
    ages[i].bakesSince = 1;
  }
  CHECK(nextCloudShadowLevel(ages, kLevels, 1.0f, kRebake, kMaxLag) == 0);
  for (int n = 0; n < kLevels; ++n) {
    const int next = nextCloudShadowLevel(ages, kLevels, 1.0f, kRebake, kMaxLag);
    CHECK(next >= 0);
    seen[next] = true;
    for (CloudShadowLevelAge& age : ages) {
      ++age.bakesSince;
    }
    ages[next].bakesSince = 1;
  }
  for (const bool s : seen) {
    CHECK(s);
  }

  // Nothing changed: nothing to bake. A setting of 0 bakes all the same.
  CloudShadowLevelAge fresh[kLevels];
  for (CloudShadowLevelAge& age : fresh) {
    age.bakesSince = 1;
  }
  CHECK(nextCloudShadowLevel(fresh, kLevels, 1.0f, kRebake, kMaxLag) == -1);
  CHECK(nextCloudShadowLevel(fresh, kLevels, 1.0f, 0.0f, kMaxLag) == 0);
}

// The rolling fog's wind offset (src/haze_roll.h): wrapped to the noise's period, it must stand for the same
// fog as the unwrapped distance in every octave, and still move every frame after days of wind.
// A host that renders around a moving world origin: a point of the world keeps its place in the rolling fog.
static void testHazeRollOrigin() {
  const double period = double(HAZE_ROLL_PERIOD_CELLS);
  CHECK(hazeRollOriginCells(1.0, 0.0) == 0.0);
  for (double cells : kHazeRollOctaveCells) {
    CHECK(cells * kHazeRollBankFeatures == std::floor(cells * kHazeRollBankFeatures));  // whole periods per wrap
  }

  // A world point as the shader sees it from several origins. The unit is a centimeter, Z is up.
  const double featureMeters = 6.0, featureKm = 0.001 * featureMeters;
  const double point[3] = { -123456.0, 98765.0, 4321.0 };
  const float origins[][3] = {
    { 0.0f, 0.0f, 0.0f }, { -122880.0f, 98304.0f, 4096.0f }, { -126976.0f, 98304.0f, 0.0f }, { 4096000.0f, -4096000.0f, -8192.0f }
  };
  Settings s;
  s.hazeMode = 1;
  s.hazeRollTurbulence = 1.0f;
  s.hazeRollWindSpeed = 0.0f;
  s.hazeRollFeatureMeters = float(featureMeters);
  for (bool flip : { false, true }) {
    LifetimeGpu gpu;
    Renderer renderer;
    s.flipUpAxis = flip;
    renderer.setSettings(s);
    double worst = 0.0;
    bool inRange = true;
    double kmPerUnit = 0.0;
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    for (uint32_t frame = 1; frame <= 4; ++frame) {
      const float* origin = origins[frame - 1];
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 0.016f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraForward = Vector3(0.0f, 1.0f, 0.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.zUp = true;
      in.hostUnitsPerMeter = 100.0f;
      in.hasWorldOrigin = frame != 1;
      in.worldOrigin = Vector3(origin[0], origin[1], origin[2]);
      in.renderWidth = 64;
      in.renderHeight = 32;
      renderer.beginFrame(gpu, in);
      const AtmosphereArgs& a = renderer.outputs().args;
      kmPerUnit = 1.0 / a.apWorldUnitsPerKm;
      const float sent[3] = { a.hazeRollOriginX, a.hazeRollOriginY, a.hazeRollOriginZ };
      const int axisOf[3] = { 0, 2, 1 };
      for (int axis = 0; axis < 3; ++axis) {
        inRange = inRange && sent[axis] >= 0.0f && sent[axis] <= float(kHazeRollBankFeatures * period);
        const double sign = axis == 1 && flip ? -1.0 : 1.0;
        const double relative = sign * (point[axisOf[axis]] - double(origin[axisOf[axis]])) * kmPerUnit / featureKm;
        const double absolute = sign * point[axisOf[axis]] * kmPerUnit / featureKm;
        for (double cells : kHazeRollOctaveCells) {
          const double d = cells * (relative + double(sent[axis]) - absolute);
          worst = std::max(worst, std::fabs(d - period * std::round(d / period)));
        }
      }
    }
    CHECK(inRange && kmPerUnit > 0.0);
    if (worst > 2e-3) {
      std::printf("FAILED haze roll origin: octave position off by %g cells\n", worst);
    }
    CHECK(worst <= 2e-3);
  }
}

// The automatic feature size follows the visibility: the pattern stays still at the camera while the weather changes,
// also far from the world's zero point and when the origin moves meanwhile.
static void testHazeRollHold() {
  const double period = double(HAZE_ROLL_PERIOD_CELLS) * kHazeRollBankFeatures;
  double hold[3] = { 0.0, 0.0, 0.0 };
  const double distant[3] = { 1.0e6, 0.0, -2.0e6 };
  hazeRollHold(hold, distant, 0.0, 100.0);    // the first frame
  hazeRollHold(hold, distant, 100.0, 100.0);  // no change
  CHECK(hold[0] == 0.0 && hold[1] == 0.0 && hold[2] == 0.0);

  Settings s;
  s.hazeMode = 1;
  s.hazeRollTurbulence = 1.0f;
  s.hazeRollWindSpeed = 0.0f;
  s.hazeRollFeatureMeters = 0.0f;
  for (bool flip : { false, true }) {
    s.flipUpAxis = flip;
    LifetimeGpu gpu;
    Renderer renderer;
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 0, 0, 1 };
    const double camera[3] = { 1003456.0, -902345.0, 12345.0 };  // 13 km from the zero point, in centimeters, Z up
    double last[3] = {}, worst = 0.0, firstFeatureKm = 0.0, lastFeatureKm = 0.0;
    for (uint32_t frame = 1; frame <= 40; ++frame) {
      s.fogVisibilityMeters = 900.0f - 20.0f * float(frame);
      renderer.setSettings(s);
      const float origin[3] = { frame < 20 ? 999424.0f : 1003520.0f, -901120.0f, 12288.0f };
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 0.016f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(float(camera[0] - origin[0]), float(camera[1] - origin[1]), float(camera[2] - origin[2]));
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 1.0f, 0.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.zUp = true;
      in.hostUnitsPerMeter = 100.0f;
      in.hasWorldOrigin = true;
      in.worldOrigin = Vector3(origin[0], origin[1], origin[2]);
      in.renderWidth = 64;
      in.renderHeight = 32;
      renderer.beginFrame(gpu, in);
      const AtmosphereArgs& a = renderer.outputs().args;
      const double unitsPerFeature = double(a.apWorldUnitsPerKm) * a.hazeRollFeatureKm;
      const double cells[3] = {
        in.cameraPosition.x / unitsPerFeature + a.hazeRollOriginX,
        (flip ? -in.cameraPosition.z : in.cameraPosition.z) / unitsPerFeature + a.hazeRollOriginY,
        in.cameraPosition.y / unitsPerFeature + a.hazeRollOriginZ
      };
      for (int axis = 0; axis < 3; ++axis) {
        const double d = cells[axis] - last[axis];
        worst = frame == 1 ? 0.0 : std::max(worst, std::fabs(d - period * std::round(d / period)));
        last[axis] = cells[axis];
      }
      (frame == 1 ? firstFeatureKm : lastFeatureKm) = a.hazeRollFeatureKm;
    }
    CHECK(lastFeatureKm < 0.5 * firstFeatureKm);  // the weather did resize the pattern
    if (worst > 2e-3) {
      std::printf("FAILED haze roll hold: the pattern moved %g features at the camera in one frame\n", worst);
    }
    CHECK(worst <= 2e-3);
  }
}

static void testHazeRollWind() {
  const double period = double(HAZE_ROLL_PERIOD_CELLS);
  CHECK((HAZE_ROLL_PERIOD_CELLS & (HAZE_ROLL_PERIOD_CELLS - 1u)) == 0u);  // the shader wraps the lattice with a mask
  for (double drift : kHazeRollOctaveDrift) {
    CHECK(drift == std::floor(drift) && drift >= 1.0);  // whole periods of each octave per wrap
  }
  CHECK(hazeRollWrap(0.0) == 0.0 && hazeRollWrap(period) == 0.0 && hazeRollWrap(-period) == 0.0);
  CHECK(hazeRollWrap(-1e-300) == 0.0);  // not the period itself
  CHECK(std::fabs(hazeRollWrap(period + 1.25) - 1.25) < 1e-12 && std::fabs(hazeRollWrap(-1.25) - (period - 1.25)) < 1e-12);

  // Two days of a 4 m/s wind over 2 m features at 60 fps: 345 600 m, 84 wraps of the offset.
  const double speed = 4.0, direction = 0.7, feature = 2.0, dt = 1.0 / 60.0;
  const double step = speed * dt / (kHazeRollBankFeatures * feature);
  double offset[3] = { 0.0, 0.0, 0.0 };
  double worst = 0.0;       // an octave's lattice position against the unwrapped distance, in its cells
  double worstStep = 0.0;   // the frame's move as the shader's float against the true one, relative
  bool inRange = true;
  const long frames = 2L * 24L * 3600L * 60L;
  float previous = 0.0f;
  for (long frame = 1; frame <= frames; ++frame) {
    hazeRollAdvance(offset, speed, direction, feature, dt);
    inRange = inRange && offset[0] >= 0.0 && offset[0] < period && offset[1] >= 0.0 && offset[1] < period
                      && offset[2] >= 0.0 && offset[2] < period;
    const float sent = static_cast<float>(offset[0]);
    if (frame % 9973 == 0 || frame > frames - 600) {
      const double unwrapped[3] = { std::cos(direction) * step * double(frame), 0.15 * step * double(frame),
                                    std::sin(direction) * step * double(frame) };
      for (int axis = 0; axis < 3; ++axis) {
        for (double drift : kHazeRollOctaveDrift) {
          const double d = drift * (double(static_cast<float>(offset[axis])) - unwrapped[axis]);
          worst = std::max(worst, std::fabs(d - period * std::round(d / period)));
        }
      }
      // The move since the last frame, as the shader sees it (not across a wrap).
      const double moved = double(sent) - double(previous);
      if (frame > frames - 600 && moved > 0.0) {
        worstStep = std::max(worstStep, std::fabs(moved / (std::cos(direction) * step) - 1.0));
      }
    }
    previous = sent;
  }
  CHECK(inRange);
  if (worst > 2e-3 || worstStep > 0.02) {
    std::printf("FAILED haze roll wind: octave position off by %g cells, frame step off by %g\n", worst, worstStep);
  }
  CHECK(worst <= 2e-3);      // under a five-hundredth of the finest octave's cell
  CHECK(worstStep <= 0.02);  // the fog still moves each frame by what the wind blew
  // The distance itself as a float, as it was sent before: by then a frame's move is lost in its rounding.
  const double distanceKm = speed * 0.001 * dt * double(frames) * std::cos(direction);
  const float before = static_cast<float>(distanceKm), after = static_cast<float>(distanceKm + speed * 0.001 * dt * std::cos(direction));
  CHECK(std::fabs(double(after - before) / (speed * 0.001 * dt * std::cos(direction)) - 1.0) > 0.1);

  // The renderer sends the wrapped offset: a gale for a few frames wraps it many times.
  LifetimeGpu gpu;
  Renderer renderer;
  Settings s;
  s.hazeMode = 1;
  s.hazeRollTurbulence = 1.0f;
  s.hazeRollWindSpeed = 3.0e5f;
  s.hazeRollFeatureMeters = 2.0f;
  renderer.setSettings(s);
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  bool sentInRange = true, moved = false;
  for (uint32_t frame = 1; frame <= 8; ++frame) {
    FrameInputs in;
    in.frameIndex = frame;
    in.deltaSeconds = 0.5f;
    in.cameraCut = frame == 1;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.hostUnitsPerMeter = 1.0f;
    in.renderWidth = 64;
    in.renderHeight = 32;
    renderer.beginFrame(gpu, in);
    const AtmosphereArgs& a = renderer.outputs().args;
    for (float v : { a.hazeRollOffsetX, a.hazeRollOffsetY, a.hazeRollOffsetZ }) {
      sentInRange = sentInRange && v >= 0.0f && v < float(HAZE_ROLL_PERIOD_CELLS);
    }
    moved = moved || a.hazeRollOffsetX != 0.0f;
    CHECK(a.hazeRollWispGaps == 1.0f && std::fabs(a.hazeRollFeatureKm - 0.002f) < 1e-6f);
  }
  CHECK(sentInRange && moved);
  renderer.releaseGpuResources(gpu);
}

// The rolling fog's wind moves AtmosphereArgs every frame. No sky LUT reads it, so a still sky must not re-bake.
static void testSkyLutsStayCached() {
  // With the haze speed options off, and with all that change AtmosphereArgs on (they switch at frame 20: no sky LUT
  // reads them either).
  for (const uint32_t run : { 0u, 1u, 2u, 3u }) {
    const bool split = (run & 1u) == 0u, speed = run >= 2u;
    LifetimeGpu gpu;
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.hazeRollTurbulence = 1.0f;
    s.hazeRollWindSpeed = 2.0f;
    s.skyLutCacheKeySplitEnable = split;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    const auto skyBakes = [&gpu]() {
      return std::count(gpu.passes.begin(), gpu.passes.end(), uint32_t(PassId::sky_view_lut));
    };
    ptrdiff_t settled = 0;
    float firstOffset = 0.0f, lastOffset = 0.0f;
    for (uint32_t frame = 1; frame <= 40; ++frame) {
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 0.016f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
      in.cameraPositionGame = in.cameraPosition;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.hostUnitsPerMeter = 1.0f;
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.hostReadsSunLobe = true;
      if (speed && frame == 20) {
        s.hazeFogLightTable = true;
        s.hazeRollNoiseTexture = true;
        s.hazeRollSkipThinFog = true;
        s.hazeSunPhasePerPixel = true;
        s.hazeFarSunHalfRays = true;
        s.hazeNearFadeMeters = 10.0f;
        renderer.setSettings(s);
      }
      renderer.beginFrame(gpu, in);
      if (frame == 10) {
        settled = skyBakes();
        firstOffset = renderer.outputs().args.hazeRollOffsetX;
      }
      lastOffset = renderer.outputs().args.hazeRollOffsetX;
    }
    const ptrdiff_t extra = skyBakes() - settled;
    std::printf("sky LUT bakes, split key %d, haze speed options %d: %d in the first 10 frames, %d in the next 30\n",
                int(split), int(speed), int(settled), int(extra));
    CHECK(settled >= 1);
    CHECK(lastOffset != firstOffset);  // the wind did move the offset
    CHECK(extra == 0);
    renderer.releaseGpuResources(gpu);
  }
}

// A blend between two weathers moves the cloud layer and the air a little on every frame. That must not
// bake the cloud shadow maps (8 levels of 256 rows) or the multiscattering table (64 rows) whole each time.
static void testWeatherBlendBakes() {
  CHECK(cloudShadowRowsForLag(32, 256, 2048, 0.0f, 0.25f) == 32);
  CHECK(cloudShadowRowsForLag(32, 256, 2048, 0.01f, 0.0f) == 32);
  CHECK(cloudShadowRowsForLag(32, 256, 2048, 0.01f, 0.25f) == 86);  // three frames per level
  CHECK(cloudShadowRowsForLag(32, 256, 2048, 5.0f, 0.25f) == 256);

  LifetimeGpu gpu;
  Renderer renderer;
  Settings s;
  s.cloudBaseHeightMeters = 1300.0f;
  s.cloudDepthMeters = 1350.0f;
  s.aerosolDensity = 1.1f;
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, 2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  uint32_t frame = 0;
  const auto run = [&](uint32_t& shadowRows, uint32_t& scatterRows) {
    FrameInputs in;
    in.frameIndex = ++frame;
    in.deltaSeconds = 1.0f / 45.0f;
    in.cameraCut = frame == 1;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.hostUnitsPerMeter = 1.0f;
    in.renderWidth = 64;
    in.renderHeight = 32;
    gpu.groupRows.clear();
    renderer.setSettings(s);
    renderer.beginFrame(gpu, in);
    shadowRows = 8u * gpu.groupRows[uint32_t(PassId::cloud_shadow_map)];
    scatterRows = 8u * gpu.groupRows[uint32_t(PassId::multiscattering_lut)];
  };
  uint32_t shadowRows = 0, scatterRows = 0;
  run(shadowRows, scatterRows);
  CHECK(shadowRows >= 2048u && scatterRows == 64u);  // the first frame bakes all of it
  for (int i = 0; i < 200; ++i) {
    run(shadowRows, scatterRows);
  }
  CHECK(shadowRows <= 32u && scatterRows == 0u);

  // Clouds that change their shape while the air stays: nothing for the multiscattering table to do.
  uint32_t cloudsOnly = 0;
  for (int i = 0; i < 60; ++i) {
    s.nubis3ErosionStrength += 0.002f;
    s.cloudColumnTopShape += 0.002f;
    s.cloudDensity += 0.05f;
    s.cloudCoverageMean += 0.001f;
    run(shadowRows, scatterRows);
    cloudsOnly += scatterRows;
  }
  CHECK(cloudsOnly == 0u);

  // Seconds of the blend, up and back down.
  for (const float seconds : { 10.0f, 2.0f }) {
    const int frames = int(seconds * 45.0f);
    for (const bool up : { true, false }) {
      uint32_t mostShadow = 0, mostScatter = 0, allShadow = 0, allScatter = 0;
      for (int i = 1; i <= frames; ++i) {
        const float t = up ? float(i) / float(frames) : 1.0f - float(i) / float(frames);
        s.cloudBaseHeightMeters = 1300.0f - 500.0f * t;
        s.cloudDepthMeters = 1350.0f + 1200.0f * t;
        s.aerosolDensity = 1.1f * std::pow(4.0f, t);
        s.nubis3ErosionStrength = 0.4f + 0.3f * t;
        s.cloudColumnTopShape = 0.3f + 0.4f * t;
        run(shadowRows, scatterRows);
        mostShadow = std::max(mostShadow, shadowRows);
        mostScatter = std::max(mostScatter, scatterRows);
        allShadow += shadowRows;
        allScatter += scatterRows;
      }
      std::printf("weather blend, %g s: shadow map rows per frame %u at most, %u on average; scattering rows %u, %u\n",
                  seconds, mostShadow, allShadow / frames, mostScatter, allScatter / frames);
      // A level that is left behind is baked whole, on top of the one whose turn it is, so this also
      // proves that the layer never leaves a window before its turn comes.
      CHECK(mostShadow <= 256u && allShadow > 0u);
      if (seconds == 10.0f) {
        CHECK(mostShadow <= 80u && mostScatter == 8u);
      }
      // The changes still arrive, and then the bakes stop.
      uint32_t lateScatter = 0;
      for (int i = 0; i < 200; ++i) {
        run(shadowRows, scatterRows);
        lateScatter += scatterRows;
      }
      CHECK(lateScatter <= 128u && shadowRows <= 32u && scatterRows == 0u);
    }
  }

  // A cut to another weather: everything at once, in that frame.
  s.cloudBaseHeightMeters = 2500.0f;
  s.aerosolDensity = 6.0f;
  run(shadowRows, scatterRows);
  CHECK(shadowRows >= 2048u && scatterRows == 64u);
  renderer.releaseGpuResources(gpu);
}

// World Scale is one similarity transform at the host boundary: a scene shrunk by k in game units,
// rendered with worldScale and hazeWorldScale k, must give NUMOS exactly the same world. Every NUMOS-space quantity in
// AtmosphereArgs comes out the same, every game-space one scaled by k, and what NUMOS hands back
// (the lightning light, the aerial perspective's local lights) is the full-scale answer shrunk.
class CaptureGpu final : public IGpu {
public:
  std::unordered_map<GpuHandle, std::vector<uint8_t>> buffers;
  GpuHandle createTexture(const TextureDesc&) override { return m_next++; }
  GpuHandle createBuffer(const BufferDesc&) override { return m_next++; }
  GpuHandle createSampler(const SamplerDesc&) override { return m_next++; }
  void destroy(GpuHandle) override {}
  ConstantsRegion uploadConstants(const void*, size_t size) override { return { 1, 0, size }; }
  void updateBuffer(GpuHandle b, size_t offset, size_t size, const void* data) override {
    std::vector<uint8_t>& bytes = buffers[b];
    bytes.resize(std::max(bytes.size(), offset + size));
    std::memcpy(bytes.data() + offset, data, size);
  }
  void copyBuffer(GpuHandle, size_t, GpuHandle, size_t, size_t) override {}
  void copyTexture(GpuHandle, GpuHandle) override {}
  void clearTexture(GpuHandle, const float*) override {}
  void uploadTexture(GpuHandle, uint32_t, const void*, size_t) override {}
  void dispatch(const DispatchDesc&) override {}
  void barrier() override {}
  bool readBuffer(GpuHandle, void*, size_t) override { return false; }

private:
  GpuHandle m_next = 2;
};

struct ScaledFrame {
  AtmosphereArgs args;
  EmittedLight lightning;
  Vector3 cameraPosition;
  std::vector<AerialPerspectiveLight> apLights;
};

static ScaledFrame renderScaledScene(float k) {
  Settings s;
  s.cloudRandomStart = false;  // both scales must see the same clouds
  s.unitsPerMeter = 10.0f;
  s.worldScale = k;
  s.hazeWorldScale = k;
  s.groundLevelWorldUnits = 50.0f * k;           // game units: scale with the scene
  s.cloudVerticalOffsetWorldUnits = -200.0f * k;
  s.fogVisibilityMeters = 800.0f;                // NUMOS metres: do not
  s.fogNearFadeMeters = 10.0f;
  s.lightningEnable = true;
  s.lightningSceneLight = true;
  s.aerialPerspectiveLocalLights = true;
  Renderer renderer;
  renderer.setSettings(s);
  CaptureGpu gpu;

  const Vector3 camera(1000.0f * k, 300.0f * k, -400.0f * k);
  const float nearPlane = 0.1f * k;
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -camera.x, -camera.y, -camera.z, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -nearPlane, 0 };
  // Two lamps ahead of the camera, a sphere and a rect.
  LocalLight lamps[2];
  lamps[0].type = LocalLight::Type::Sphere;
  lamps[0].position = camera + Vector3(30.0f, -10.0f, 400.0f) * k;
  lamps[0].radiance = Vector3(5e4f, 4e4f, 3e4f);
  lamps[0].radius = 2.0f * k;
  lamps[1].type = LocalLight::Type::Rect;
  lamps[1].position = camera + Vector3(-60.0f, 5.0f, 900.0f) * k;
  lamps[1].radiance = Vector3(2e4f, 2e4f, 2e4f);
  lamps[1].dimensions = Vector2(4.0f * k, 1.0f * k);
  // Ground 300 units below the camera, with roofs 40 units above it on every fourth point. All inside
  // one ground cell (cells are 20000 units at k = 1), so no point can change cell under the scaling.
  // The ground is never taken above the camera's feet, an eye height of 1.7 true metres (17 units here)
  // that does not shrink with the world scale, so the camera stays more than that above the ground at
  // every k tested (300 k = 18.75 units at k = 1/16).
  std::vector<Vector3> ground;
  for (int i = 0; i < 16; ++i) {
    const float lift = i % 4 == 3 ? 40.0f : 0.0f;
    ground.push_back(Vector3(2000.0f + 150.0f * float(i), lift, 600.0f + 120.0f * float(i)) * k);
  }

  for (uint32_t frame = 1; frame <= 3; ++frame) {
    FrameInputs in;
    in.frameIndex = frame;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = frame == 1;
    in.lastCameraCutFrame = 1;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 128, 64, nearPlane, false);
    in.cameraPosition = camera;
    in.cameraPositionGame = camera;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.renderWidth = 128;
    in.renderHeight = 64;
    in.volumetricsHandoffWorldUnits = 30.0f * k;
    in.localLights = lamps;
    in.localLightCount = 2;
    in.groundPoints = ground.data();
    in.groundPointCount = uint32_t(ground.size());
    // A host-placed strike on the last frame: render space into the cloud frame and back out.
    in.lightningStrike = frame == 3;
    in.lightningStrikeAtPosition = true;
    in.lightningStrikePosition = camera + Vector3(2000.0f, 15000.0f, 8000.0f) * k;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, 0, 1e9f);
  }
  const FrameOutputs& o = renderer.outputs();
  ScaledFrame f;
  f.args = o.args;
  f.lightning = o.lights[FrameOutputs::kLightningLight];
  f.cameraPosition = camera;
  const std::vector<uint8_t>& bytes = gpu.buffers[o.apLights];
  f.apLights.resize(o.args.apLocalLightCount);
  CHECK(bytes.size() >= f.apLights.size() * sizeof(AerialPerspectiveLight));
  if (bytes.size() >= f.apLights.size() * sizeof(AerialPerspectiveLight)) {
    std::memcpy(f.apLights.data(), bytes.data(), f.apLights.size() * sizeof(AerialPerspectiveLight));
  }
  return f;
}

static bool nearlyEqual(float a, float b) {
  return std::fabs(a - b) <= 1e-4f * std::max(std::max(std::fabs(a), std::fabs(b)), 1e-3f);
}

static bool nearlyEqual(const Vector3& a, const Vector3& b) {
  return nearlyEqual(a.x, b.x) && nearlyEqual(a.y, b.y) && nearlyEqual(a.z, b.z);
}

static void testWorldScaleInvariance() {
  const float k = 0.0625f;
  const ScaledFrame full = renderScaledScene(1.0f);
  const ScaledFrame small = renderScaledScene(k);

  // The game-space words of AtmosphereArgs scale by k; every other word is identical.
  const size_t scaled[] = {
    offsetof(AtmosphereArgs, worldUnitsPerKm), offsetof(AtmosphereArgs, apWorldUnitsPerKm),
    offsetof(AtmosphereArgs, cameraPosition), offsetof(AtmosphereArgs, cameraPosition) + 4,
    offsetof(AtmosphereArgs, cameraPosition) + 8,
    offsetof(AtmosphereArgs, apFroxelRange), offsetof(AtmosphereArgs, apFroxelLinearDepth),
    offsetof(AtmosphereArgs, apStartDistance), offsetof(AtmosphereArgs, hazeRollFadeStart),
  };
  // Up to the last member: the bytes after it are the struct's tail padding, which holds no value.
  const size_t end = offsetof(AtmosphereArgs, hazeLocalShadow) + sizeof(uint32_t);
  const uint8_t* a = reinterpret_cast<const uint8_t*>(&full.args);
  const uint8_t* b = reinterpret_cast<const uint8_t*>(&small.args);
  size_t mismatches = 0;
  for (size_t offset = 0; offset + 4 <= end; offset += 4) {
    float fa, fb;
    std::memcpy(&fa, a + offset, 4);
    std::memcpy(&fb, b + offset, 4);
    const bool isScaled = std::find(std::begin(scaled), std::end(scaled), offset) != std::end(scaled);
    const bool ok = isScaled ? nearlyEqual(fa * k, fb)
                             : (std::memcmp(a + offset, b + offset, 4) == 0 || nearlyEqual(fa, fb));
    if (!ok) {
      std::printf("FAILED world scale invariance: AtmosphereArgs word at byte %zu: %g (full) vs %g (k = %g)\n",
                  offset, fa, fb, k);
      ++mismatches;
    }
  }
  CHECK(mismatches == 0);
  // The scene actually exercised the paths compared below.
  CHECK(full.args.apLocalLightCount == 3 && small.args.apLocalLightCount == 3);  // two lamps and the flash
  CHECK(full.args.lightningFlashIntensity > 0.0f && full.lightning.active && small.lightning.active);
  CHECK(full.args.fogExtinctionPerKm > 0.0f && full.args.cameraAltitudeKm > 0.0f);

  // The flash as a host light: placed and sized in the shrunk scene, exactly as bright.
  CHECK(nearlyEqual((full.lightning.position - full.cameraPosition) * k, small.lightning.position - small.cameraPosition));
  CHECK(nearlyEqual(full.lightning.radius * k, small.lightning.radius));
  CHECK(nearlyEqual(full.lightning.radiance, small.lightning.radiance));

  // The aerial perspective's lights: geometry shrinks, radiance and ranking do not.
  for (size_t i = 0; i < full.apLights.size() && i < small.apLights.size(); ++i) {
    const AerialPerspectiveLight& la = full.apLights[i];
    const AerialPerspectiveLight& lb = small.apLights[i];
    const Vector3 pa(la.position.x, la.position.y, la.position.z), pb(lb.position.x, lb.position.y, lb.position.z);
    CHECK(nearlyEqual((pa - full.cameraPosition) * k, pb - small.cameraPosition));
    CHECK(nearlyEqual(la.influenceRadius * k, lb.influenceRadius));
    CHECK(nearlyEqual(la.equivalentRadius * k, lb.equivalentRadius));
    CHECK(nearlyEqual(Vector3(la.radiance.x, la.radiance.y, la.radiance.z),
                      Vector3(lb.radiance.x, lb.radiance.y, lb.radiance.z)));
  }
}

// The automatic ground level's field (src/ground_field.h): a low quantile sees past roofs and past a
// hill, each bin has one vote, a bin never forgets, and the field depends on where, not when.
static void testGroundField() {
  GroundField f;
  f.configure(100.0f, 200.0f);
  // One bin of ground at 10 with a third of its samples on roofs at 25: the low quantile is ground.
  for (int i = 0; i < 60; ++i) {
    f.beginBatch();
    f.addSample(30.0f + float(i % 7), 40.0f + float(i % 5), i % 3 == 0 ? 25.0f : 10.0f);
  }
  float h = 0.0f;
  CHECK(f.evaluate(50.0f, 50.0f, h) && std::fabs(h - 10.0f) < 1e-3f);
  // It never forgets: a long look at the roofs alone (ten times the samples) leaves the ground where
  // the street measured it, as long as a quarter of everything the bin has seen is ground.
  for (int i = 0; i < 100; ++i) {
    f.addSample(30.0f + float(i % 7), 40.0f + float(i % 5), 25.0f);
  }
  CHECK(f.evaluate(50.0f, 50.0f, h) && std::fabs(h - 10.0f) < 1e-3f);

  // Two plateaus, 0 west of x = 0 and 100 east of it: the low one wins until the high one holds three
  // quarters of the weight, so the level stays low well into the high side and is high far inside it.
  GroundField g;
  g.configure(100.0f, 200.0f);
  for (int iz = -10; iz < 10; ++iz) {
    for (int ix = -10; ix < 10; ++ix) {
      for (int s = 0; s < 8; ++s) {
        g.beginBatch();
        g.addSample(100.0f * float(ix) + 50.0f, 100.0f * float(iz) + 50.0f, ix < 0 ? 0.0f : 100.0f);
      }
    }
  }
  CHECK(g.evaluate(0.0f, 0.0f, h) && h < 1.0f);
  CHECK(g.evaluate(-600.0f, 0.0f, h) && h < 1.0f);
  CHECK(g.evaluate(600.0f, 0.0f, h) && h > 99.0f);
  // It only rises on the way across.
  float previous = 0.0f;
  CHECK(g.evaluate(0.0f, 0.0f, previous));
  for (float x = 5.0f; x <= 600.0f; x += 5.0f) {
    CHECK(g.evaluate(x, 0.0f, h) && h >= previous - 1e-3f);
    previous = h;
  }
  // Out of reach of every bin: nothing to say.
  CHECK(!g.evaluate(1e5f, -3e4f, h));

  // A hill on a plain: 9 bins of hill at 80 among 400 of plain at 0. On the hilltop the level is the plain.
  GroundField hill;
  hill.configure(100.0f, 400.0f);
  for (int iz = -10; iz < 10; ++iz) {
    for (int ix = -10; ix < 10; ++ix) {
      const bool top = std::abs(ix) <= 1 && std::abs(iz) <= 1;
      // The hilltop is probed far more densely than the plain: it is one vote a bin all the same.
      for (int s = 0; s < (top ? 400 : 4); ++s) {
        hill.beginBatch();
        hill.addSample(100.0f * float(ix) + 50.0f, 100.0f * float(iz) + 50.0f, top ? 80.0f : 0.0f);
      }
    }
  }
  CHECK(hill.evaluate(50.0f, 50.0f, h) && std::fabs(h) < 1e-3f);

  // One batch alone has no say (a bad frame); a second one confirms the bin. A quarter of a bin's
  // samples may lie far too low (probes that fell through a hole) without moving it.
  GroundField n;
  n.configure(100.0f, 200.0f);
  n.beginBatch();
  n.addSample(50.0f, 50.0f, 27.0f);
  n.addSample(50.0f, 50.0f, 27.0f);
  CHECK(!n.evaluate(50.0f, 50.0f, h));
  n.beginBatch();
  n.addSample(50.0f, 50.0f, 27.0f);
  CHECK(n.evaluate(50.0f, 50.0f, h) && std::fabs(h - 27.0f) < 1e-4f);
  n.addSample(50.0f, 50.0f, -4000.0f);
  CHECK(n.evaluate(50.0f, 50.0f, h) && std::fabs(h - 27.0f) < 1e-4f);
  CHECK(GroundField::binRank(1) == 0 && GroundField::binRank(2) == 1 && GroundField::binRank(4) == 1
        && GroundField::binRank(8) == 2 && GroundField::binRank(16) == 4);
  // A different grid is a different field.
  n.configure(50.0f, 200.0f);
  CHECK(n.binCount() == 0 && !n.evaluate(50.0f, 50.0f, h));

  // Full: the least recently measured bins go, the rest stay.
  GroundField big;
  big.configure(1.0f, 1e6f);
  for (size_t i = 0; i < GroundField::kMaxBins + 100; ++i) {
    big.beginBatch();
    big.addSample(float(i % 1000) + 0.5f, float(i / 1000) + 0.5f, float(i));
  }
  CHECK(big.binCount() <= GroundField::kMaxBins && big.binCount() > GroundField::kMaxBins / 2);
}

// The ground level in the renderer: host ground points and readback probe hits both reach it, in the
// world frame (world origin included); jumping does not move it; with Auto off the configured one.
class ProbeGpu final : public IGpu {
public:
  float groundHeight = 0.0f;  // render-space height (y) of every probe hit
  Vector3 around;             // hits are spread around this render-space point
  GpuHandle createTexture(const TextureDesc&) override { return m_next++; }
  GpuHandle createBuffer(const BufferDesc&) override { return m_next++; }
  GpuHandle createSampler(const SamplerDesc&) override { return m_next++; }
  void destroy(GpuHandle) override {}
  ConstantsRegion uploadConstants(const void*, size_t size) override { return { 1, 0, size }; }
  void updateBuffer(GpuHandle, size_t, size_t, const void*) override {}
  void copyBuffer(GpuHandle, size_t, GpuHandle, size_t, size_t) override {}
  void copyTexture(GpuHandle, GpuHandle) override {}
  void clearTexture(GpuHandle, const float*) override {}
  void uploadTexture(GpuHandle, uint32_t, const void*, size_t) override {}
  void dispatch(const DispatchDesc& d) override {
    if (d.pass == uint32_t(PassId::ground_probe)) {
      ++probeDispatches;
      CHECK(d.pushConstantSize == sizeof(GroundProbeArgs));
    }
  }
  void barrier() override {}
  bool readBuffer(GpuHandle, void* dst, size_t size) override {
    // Every readback is the probe batch: hits on flat ground, a quarter of them on roofs.
    float* hits = static_cast<float*>(dst);
    for (size_t i = 0; i < size / (4 * sizeof(float)); ++i) {
      hits[i * 4 + 0] = around.x + float(i % 8) * 30.0f;
      hits[i * 4 + 1] = groundHeight + (i % 4 == 3 ? 12.0f : 0.0f);
      hits[i * 4 + 2] = around.z + float(i / 8) * 30.0f;
      hits[i * 4 + 3] = 1.0f;
    }
    return true;
  }
  uint32_t probeDispatches = 0;

private:
  GpuHandle m_next = 2;
};

static void testGroundLevel() {
  auto run = [](Settings s, bool tlas, bool hostPoints, float cameraY, Vector3 origin, uint32_t frames,
                ProbeGpu& gpu) -> FrameOutputs {
    s.unitsPerMeter = 1.0f;
    Renderer renderer;
    renderer.setSettings(s);
    const Vector3 camera(100.0f, cameraY, 50.0f);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -camera.x, -camera.y, -camera.z, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    std::vector<Vector3> points;
    for (int i = 0; i < 32; ++i) {
      points.push_back(Vector3(camera.x + float(i % 8) * 25.0f, gpu.groundHeight, camera.z + float(i / 8) * 25.0f));
    }
    gpu.around = camera;
    for (uint32_t frame = 1; frame <= frames; ++frame) {
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = camera;
      in.cameraPositionGame = camera;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.hasWorldOrigin = true;
      in.worldOrigin = origin;
      in.opaqueTlas = tlas ? 999 : 0;
      in.groundPoints = hostPoints ? points.data() : nullptr;
      in.groundPointCount = hostPoints ? uint32_t(points.size()) : 0u;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, 0, 1e9f);
    }
    return renderer.outputs();
  };

  Settings s;
  s.groundLevelWorldUnits = -500.0f;
  {
    // Host points: the level is the ground, and the sky's altitude is the camera's height above it.
    ProbeGpu gpu;
    gpu.groundHeight = 40.0f;
    const FrameOutputs o = run(s, false, true, 70.0f, Vector3(0.0f), 4, gpu);
    CHECK(o.groundLevelMeasured && std::fabs(o.groundLevelWorldUnits - 40.0f) < 1e-2f);
    CHECK(std::fabs(o.args.cameraAltitudeKm - 0.030f) < 1e-5f);
    CHECK(gpu.probeDispatches == 0);
  }
  {
    // Probes against a TLAS, read back, in a host world whose origin moves the render frame up by 1000:
    // the level is a world height, 1040.
    ProbeGpu gpu;
    gpu.groundHeight = 40.0f;
    const FrameOutputs o = run(s, true, false, 70.0f, Vector3(0.0f, 1000.0f, 0.0f), 6, gpu);
    CHECK(gpu.probeDispatches > 0);
    CHECK(o.groundLevelMeasured && std::fabs(o.groundLevelWorldUnits - 1040.0f) < 1e-2f);
    CHECK(std::fabs(o.args.cameraAltitudeKm - 0.030f) < 1e-5f);
  }
  {
    // A jump does not move the ground level, only the camera's altitude above it.
    ProbeGpu gpu;
    gpu.groundHeight = 40.0f;
    const FrameOutputs o = run(s, false, true, 75.0f, Vector3(0.0f), 4, gpu);
    CHECK(std::fabs(o.groundLevelWorldUnits - 40.0f) < 1e-2f && std::fabs(o.args.cameraAltitudeKm - 0.035f) < 1e-5f);
  }
  {
    // Auto off: the configured level, and no probes.
    Settings manual = s;
    manual.groundLevelAuto = false;
    ProbeGpu gpu;
    gpu.groundHeight = 40.0f;
    const FrameOutputs o = run(manual, true, true, 70.0f, Vector3(0.0f), 4, gpu);
    CHECK(!o.groundLevelMeasured && o.groundLevelWorldUnits == -500.0f && gpu.probeDispatches == 0);
    CHECK(std::fabs(o.args.cameraAltitudeKm - 0.570f) < 1e-5f);
  }
}

// Before the first measurement (probes that take seconds to answer), with no level configured: the level is
// the camera's feet, not the host's origin, and the measurement eases in from there without a jump. The v3
// haze stands on the same level all along. A configured level is used as it is.
static void testGroundStandIn() {
  class LateProbeGpu final : public IGpu {
  public:
    bool answer = false;
    float groundHeight = 0.0f;
    Vector3 around;
    GpuHandle createTexture(const TextureDesc&) override { return m_next++; }
    GpuHandle createBuffer(const BufferDesc&) override { return m_next++; }
    GpuHandle createSampler(const SamplerDesc&) override { return m_next++; }
    void destroy(GpuHandle) override {}
    ConstantsRegion uploadConstants(const void*, size_t size) override { return { 1, 0, size }; }
    void updateBuffer(GpuHandle, size_t, size_t, const void*) override {}
    void copyBuffer(GpuHandle, size_t, GpuHandle, size_t, size_t) override {}
    void copyTexture(GpuHandle, GpuHandle) override {}
    void clearTexture(GpuHandle, const float*) override {}
    void uploadTexture(GpuHandle, uint32_t, const void*, size_t) override {}
    void dispatch(const DispatchDesc&) override {}
    void barrier() override {}
    bool readBuffer(GpuHandle, void* dst, size_t size) override {
      float* hits = static_cast<float*>(dst);
      for (size_t i = 0; answer && i < size / (4 * sizeof(float)); ++i) {
        hits[i * 4 + 0] = around.x + float(i % 8) * 30.0f;
        hits[i * 4 + 1] = groundHeight;
        hits[i * 4 + 2] = around.z + float(i / 8) * 30.0f;
        hits[i * 4 + 3] = 1.0f;
      }
      return answer;
    }
  private:
    GpuHandle m_next = 2;
  };

  // The eye is at 260 on a hill 28.3 above the region's ground (230). Frame 5 places it there from the
  // origin, as a load does; the probes answer from frame 240 (4 s) on.
  auto run = [](float configured, bool tlas, bool v3, std::vector<FrameOutputs>& out) {
    Settings s;
    s.unitsPerMeter = 1.0f;
    s.groundLevelWorldUnits = configured;
    s.hazeMode = v3 ? 1 : 0;
    Renderer renderer;
    renderer.setSettings(s);
    LateProbeGpu gpu;
    gpu.groundHeight = 230.0f;
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    for (uint32_t frame = 1; frame <= 480; ++frame) {
      // A jump of a metre while nothing is measured must not take the level along.
      const float jump = frame >= 100 && frame < 130 ? 1.0f : 0.0f;
      const Vector3 camera = frame < 5 ? Vector3(0.0f, 0.0f, 0.0f) : Vector3(100.0f, 260.0f + jump, 50.0f);
      const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -camera.x, -camera.y, -camera.z, 1 };
      gpu.answer = frame >= 240;
      gpu.around = camera;
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1;
      in.lastCameraCutFrame = 1;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = camera;
      in.cameraPositionGame = camera;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = tlas ? 999 : 0;
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, 0, 1e9f);
      out.push_back(renderer.outputs());
    }
  };

  for (const bool v3 : { false, true }) {
    std::vector<FrameOutputs> o;
    run(0.0f, true, v3, o);
    float fastest = 0.0f, fastestHaze = 0.0f;
    for (size_t i = 5; i < o.size(); ++i) {
      fastest = std::max(fastest, std::fabs(o[i].groundLevelWorldUnits - o[i - 1].groundLevelWorldUnits));
      const float jumpKm = i == 99 || i == 129 ? 0.001f : 0.0f;  // the camera's own
      fastestHaze = std::max(fastestHaze, std::fabs(o[i].args.apCameraAltitudeKm - o[i - 1].args.apCameraAltitudeKm) - jumpKm);
    }
    CHECK(!o[200].groundLevelMeasured && std::fabs(o[200].groundLevelWorldUnits - 258.3f) < 1e-2f);
    CHECK(std::fabs(o[200].args.cameraAltitudeKm - 0.0017f) < 1e-5f);
    CHECK(o.back().groundLevelMeasured && std::fabs(o.back().groundLevelWorldUnits - 230.0f) < 1e-2f);
    // 28.3 m in 2 s: 0.36 a frame at the smoothstep's steepest, where it was one step.
    CHECK(fastest < 0.4f && fastestHaze < 0.0004f);
  }
  {
    // A configured level holds until the measurement, in the v3 haze too.
    std::vector<FrameOutputs> o;
    run(225.0f, true, true, o);
    CHECK(!o[200].groundLevelMeasured && o[200].groundLevelWorldUnits == 225.0f);
    CHECK(std::fabs(o[200].args.apCameraAltitudeKm - 0.035f) < 1e-5f);
    CHECK(o.back().groundLevelMeasured && std::fabs(o.back().groundLevelWorldUnits - 230.0f) < 1e-2f);
  }
  {
    // ... and the measurement eases in from it: 35 m in 2 s, no step.
    std::vector<FrameOutputs> o;
    run(195.0f, true, true, o);
    float fastest = 0.0f;
    for (size_t i = 5; i < o.size(); ++i) {
      fastest = std::max(fastest, std::fabs(o[i].groundLevelWorldUnits - o[i - 1].groundLevelWorldUnits));
    }
    CHECK(o[200].groundLevelWorldUnits == 195.0f && std::fabs(o.back().groundLevelWorldUnits - 230.0f) < 1e-2f);
    CHECK(fastest > 0.1f && fastest < 0.5f);
  }
  {
    // A host that never gives anything to measure keeps the configured level, 0 included.
    std::vector<FrameOutputs> o;
    run(0.0f, false, false, o);
    CHECK(!o.back().groundLevelMeasured && o.back().groundLevelWorldUnits == 0.0f);
  }
}

// A probe GPU whose readbacks come back two frames after their copy, holding the ground as it was when
// the batch was cast (as a real GPU does): batches in flight across a teleport carry the old world.
class DelayedProbeGpu final : public IGpu {
public:
  float groundHeight = 0.0f;  // render-space height of every hit cast now
  Vector3 around;             // hits are cast around this render-space point
  uint32_t frame = 0;         // the test advances it once per frame
  GpuHandle createTexture(const TextureDesc&) override { return m_next++; }
  GpuHandle createBuffer(const BufferDesc&) override { return m_next++; }
  GpuHandle createSampler(const SamplerDesc&) override { return m_next++; }
  void destroy(GpuHandle) override {}
  ConstantsRegion uploadConstants(const void*, size_t size) override { return { 1, 0, size }; }
  void updateBuffer(GpuHandle, size_t, size_t, const void*) override {}
  void copyBuffer(GpuHandle dst, size_t, GpuHandle, size_t, size_t) override {
    m_copies[dst] = Copy { frame, groundHeight, around };
  }
  void copyTexture(GpuHandle, GpuHandle) override {}
  void clearTexture(GpuHandle, const float*) override {}
  void uploadTexture(GpuHandle, uint32_t, const void*, size_t) override {}
  void dispatch(const DispatchDesc&) override {}
  void barrier() override {}
  bool readBuffer(GpuHandle handle, void* dst, size_t size) override {
    const auto it = m_copies.find(handle);
    if (it == m_copies.end() || frame < it->second.frame + 2u) {
      return false;
    }
    float* hits = static_cast<float*>(dst);
    for (size_t i = 0; i < size / (4 * sizeof(float)); ++i) {
      hits[i * 4 + 0] = it->second.around.x + float(i % 8) * 30.0f;
      hits[i * 4 + 1] = it->second.height;
      hits[i * 4 + 2] = it->second.around.z + float(i / 8) * 30.0f;
      hits[i * 4 + 3] = 1.0f;
    }
    return true;
  }

private:
  struct Copy { uint32_t frame; float height; Vector3 around; };
  std::unordered_map<GpuHandle, Copy> m_copies;
  GpuHandle m_next = 2;
};

// A world change discards the ground field: nothing measured in the old world (cells near or far, the
// session mean, probes still in flight) reaches the new one. A camera cut alone keeps it.
static void testGroundReset() {
  enum class Cut { WorldChangedFlag, AnchorJump, CameraCutOnly };
  // Frames 1-40 in world A: ground 40 at the camera and, through host points, a wide plateau at 40
  // around it. Frame 41: the cut; from then on only probes, at the new ground. Returns whether every
  // measured level after the cut was the new world's, and the final level.
  auto run = [](Cut cut, float newGround, bool& allNew, bool& gap, float& finalLevel, bool& finalMeasured) {
    Settings s;
    s.unitsPerMeter = 1.0f;           // 1000 world units per km; ground sigma 4000, cells 2000
    s.groundLevelWorldUnits = -500.0f;
    Renderer renderer;
    renderer.setSettings(s);
    DelayedProbeGpu gpu;
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    std::vector<Vector3> plateau;
    allNew = true;
    gap = false;
    for (uint32_t frame = 1; frame <= 80; ++frame) {
      const bool after = frame > 40;
      // The anchor jump moves the camera 6 km (a teleport); the other cuts stay put.
      const Vector3 camera(after && cut == Cut::AnchorJump ? 6100.0f : 100.0f, after ? newGround + 30.0f : 70.0f, 50.0f);
      const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  -camera.x, -camera.y, -camera.z, 1 };
      plateau.clear();
      if (!after) {
        for (int iz = -4; iz <= 4; ++iz) {
          for (int ix = -4; ix <= 4; ++ix) {
            plateau.push_back(Vector3(camera.x + 2000.0f * float(ix), 40.0f, camera.z + 2000.0f * float(iz)));
          }
        }
      }
      gpu.frame = frame;
      gpu.groundHeight = after ? newGround : 40.0f;
      gpu.around = camera;
      FrameInputs in;
      in.frameIndex = frame;
      in.deltaSeconds = 1.0f / 60.0f;
      in.cameraCut = frame == 1 || (frame == 41 && cut != Cut::AnchorJump);
      in.worldChanged = frame == 41 && cut == Cut::WorldChangedFlag;
      in.lastCameraCutFrame = frame >= 41 ? 41u : 1u;
      in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
      in.cameraPosition = camera;
      in.cameraPositionGame = camera;
      in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
      std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
      std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
      in.renderWidth = 64;
      in.renderHeight = 32;
      in.opaqueTlas = 999;
      in.groundPoints = plateau.empty() ? nullptr : plateau.data();
      in.groundPointCount = uint32_t(plateau.size());
      renderer.beginFrame(gpu, in);
      renderer.dispatchPostDepth(gpu, 0, 1e9f);
      const FrameOutputs& o = renderer.outputs();
      if (after && o.groundLevelMeasured && std::fabs(o.groundLevelWorldUnits - newGround) > 1e-2f) {
        allNew = false;
      }
      gap = gap || (after && !o.groundLevelMeasured);
      finalLevel = o.groundLevelWorldUnits;
      finalMeasured = o.groundLevelMeasured;
    }
  };

  bool allNew = false, gap = false, measured = false;
  float level = 0.0f;
  // The host's flag: an interior at the same coordinates, its floor at 400.
  run(Cut::WorldChangedFlag, 400.0f, allNew, gap, level, measured);
  CHECK(allNew && measured && std::fabs(level - 400.0f) < 1e-2f);
  // A teleport (the anchor jumps 6 km, within the old plateau's kernel): no host flag needed.
  run(Cut::AnchorJump, 400.0f, allNew, gap, level, measured);
  CHECK(allNew && measured && std::fabs(level - 400.0f) < 1e-2f);
  // A camera cut alone is a view change over the same world: the field is kept, so the level stays
  // measured through the cut (no fallback to the configured -500) and still averages the plateau.
  run(Cut::CameraCutOnly, 40.0f, allNew, gap, level, measured);
  CHECK(allNew && !gap && measured && std::fabs(level - 40.0f) < 1e-2f);
}

// The automatic ground datum against a synthetic host (ground_world.h): a culled TLAS and scripted cameras
// (ground_scenarios.h). The plain run checks the game-scale, frustum-culled host on three scripts.
// NUMOS_GROUND_REPORT=1 runs every script against every host model at two scales and prints a table per
// run, NUMOS_GROUND_ONLY=<part of "scale-host-script"> picks runs, NUMOS_GROUND_TRACE=<dir> writes each
// run's datum as CSV.
static void testGroundWorld(bool report) {
  namespace gw = groundworld;
  struct Host { const char* name; gw::HostModel model; };
  gw::HostModel complete, frustum, culled, lagged, holes;
  complete.frustumCull = complete.occlusionCull = false;
  frustum.occlusionCull = false;
  lagged.lagged = true;
  holes.holes = true;
  const Host hosts[] = { { "culled", culled }, { "frustum", frustum }, { "complete", complete }, { "lagged", lagged },
                         { "holes", holes } };
  struct Scale { const char* name; double unitsPerMeter; float worldScale; };
  // "game": 70 units a metre and World Scale 0.25, so the default smoothing spans 1 km of ground.
  // "unit": 1 unit a metre at World Scale 1, 4 km.
  const Scale scales[] = { { "game", 70.0, 0.25f }, { "unit", 1.0, 1.0f } };
  struct Run { const char* name; gw::Script script; };
  const Run runs[] = { { "town", gw::townScript() }, { "hillwalk", gw::hillWalkScript() }, { "hill", gw::hillScript() },
                       { "teleport", gw::teleportScript() }, { "fly", gw::flyScript() }, { "deck", gw::deckScript() },
                       { "river", gw::riverScript() }, { "lake", gw::lakeScript() }, { "lakebed", gw::lakeScript() } };
  const char* traceDir = std::getenv("NUMOS_GROUND_TRACE");
  const char* only = std::getenv("NUMOS_GROUND_ONLY");
  for (const Scale& scale : scales) {
    for (const Host& host : hosts) {
      for (const Run& run : runs) {
        const std::string id = std::string(scale.name) + "-" + host.name + "-" + run.name;
        const bool plain = &scale == &scales[0] && &host == &hosts[1] && (&run == &runs[0] || &run == &runs[1] || &run == &runs[3] || &run == &runs[7]);
        if (only != nullptr ? id.find(only) == std::string::npos : !report && !plain) {
          continue;
        }
        Settings s;
        s.worldScale = scale.worldScale;
        s.groundLevelWorldUnits = float(-500.0 * scale.unitsPerMeter);
        const auto t0 = std::chrono::steady_clock::now();
        // The host names its water's mask bit as ground (FrameInputs::groundSurfaceMask), except in
        // "lakebed": the lake again without that, where the probes fall through the water to the bed.
        const bool waterIsGround = &run != &runs[8];
        const gw::Trace trace = gw::simulate(host.model, scale.unitsPerMeter, s, run.script.seconds(), run.script, false,
                                             waterIsGround ? gw::kWaterMask : 0u);
        const double wall = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (report) {
          std::printf("== %s / %s / %s: %zu frames in %.1f s; probes %llu, hits %.1f %%, accepted %.2f %% (%.1f a frame), sea bed accepted %llu,"
                      " lake bed %llu, water under land %llu\n",
                      scale.name, host.name, run.name, trace.time.size(), wall, (unsigned long long)trace.probes,
                      100.0 * double(trace.hits) / double(std::max<uint64_t>(trace.probes, 1)),
                      100.0 * double(trace.accepted) / double(std::max<uint64_t>(trace.probes, 1)),
                      64.0 * double(trace.accepted) / double(std::max<uint64_t>(trace.probes, 1)),
                      (unsigned long long)trace.acceptedSeaBed, (unsigned long long)trace.acceptedLakeBed,
                      (unsigned long long)trace.acceptedWaterUnderLand);
          for (const gw::Script::Segment& seg : run.script.segments()) {
            const gw::Span sp = gw::span(trace, seg.start, seg.end);
            const gw::Pose end = seg.at(1.0);
            std::printf("   %-16s %6.1f-%6.1f s  datum %8.2f .. %8.2f  (range %6.2f, end %8.2f, fastest %5.2f m/s)  camera above datum at end %7.2f%s\n",
                        seg.name, seg.start, seg.end, sp.lo, sp.hi, sp.range(), sp.last, sp.fastest, end.position.y - sp.last,
                        sp.allMeasured ? "" : "  [not measured at times]");
          }
        }
        if (traceDir != nullptr) {
          const std::string path = std::string(traceDir) + "/" + id + ".csv";
          if (FILE* f = std::fopen(path.c_str(), "w")) {
            std::fprintf(f, "t,datum,camera,measured\n");
            for (size_t i = 0; i < trace.time.size(); i += 6) {
              std::fprintf(f, "%.3f,%.3f,%.3f,%d\n", trace.time[i], trace.datum[i], trace.cameraY[i], int(trace.measured[i]));
            }
            std::fclose(f);
          }
        }
        // What "usable" means, on every host model and at both scales. Nothing far under the land is ever
        // taken for ground; measured within half a second of a cut (a few frames where the probes are dense,
        // longer where the world is large against what the camera sees of it); and once a cut's first
        // two seconds are over the level never moves faster than a walk warrants.
        const bool sound = &host != &hosts[3] && &host != &hosts[4];  // no hole the camera can see through, ever
        CHECK(!sound || trace.acceptedSeaBed == 0);
        // With the water named as ground, nothing under it is, nor the water plane where it runs under the land.
        CHECK(!sound || (trace.acceptedLakeBed == 0 && trace.acceptedWaterUnderLand == 0));
        if (&host == &hosts[4]) {
          continue;  // a TLAS with holes in view is outside what the probes can be asked to survive: reported only
        }
        for (size_t i = 0; i < trace.time.size(); ++i) {
          bool afterCut = trace.time[i] < 0.5;
          for (const gw::Script::Segment& seg : run.script.segments()) {
            afterCut = afterCut || (std::strstr(seg.name, "arrive") && trace.time[i] >= seg.start && trace.time[i] < seg.start + 0.5);
          }
          CHECK(afterCut || trace.measured[i]);
        }
        for (const gw::Script::Segment& seg : run.script.segments()) {
          const bool arrives = std::strstr(seg.name, "arrive") != nullptr || seg.start == 0.0;
          const gw::Span sp = gw::span(trace, seg.start + (arrives ? 2.1 : 0.0), seg.end);
          CHECK(sp.fastest <= (arrives ? 4.5 : 1.0));
          // Standing, turning, looking down and jumping move it at the creep rate at most.
          if (std::strstr(seg.name, "still") || std::strstr(seg.name, "turn") || std::strstr(seg.name, "jump")
              || std::strstr(seg.name, "look") || std::strstr(seg.name, "again")) {
            CHECK(arrives || sp.fastest <= 0.26);
          }
        }
        if (&scale != &scales[0]) {
          continue;  // the places below are judged at the game's scale (a region of 1 km)
        }
        if (&run == &runs[0]) {
          // The town: in the streets, where the houses hide everything else, the level is the street's
          // (standing, turning, walking). From the roof the land around the town comes into view, lower than
          // the town, and the level sinks to the region's low ground, once and slowly; back in the street
          // it stays there.
          const gw::Span streets = gw::span(trace, 2.1, 127.0), all = gw::span(trace, 2.1, run.script.seconds());
          const gw::Span back = gw::span(trace, 184.0, run.script.seconds());
          CHECK(streets.range() < 1.0 && std::fabs(streets.last - gw::World::kTownLevel) < 1.0);
          CHECK(all.range() < 12.0 && all.hi <= gw::World::kTownLevel + 0.01 && back.range() < 2.0);
        } else if (&run == &runs[1]) {
          // The hill, walked up from the valley: the level stays within a few metres of the valley's, so the
          // top is 90 m and more above the fog's ground.
          const gw::Span climb = gw::span(trace, 2.1, 160.0), top = gw::span(trace, 160.0, run.script.seconds());
          CHECK(climb.range() < 8.0 && top.range() < 12.0);
          CHECK(gw::eyeOnLand(gw::World::kHillX, gw::World::kHillZ - 20.0) - top.hi > 90.0);
        } else if (&run == &runs[3]) {
          // Arrivals: two seconds after each load the level is within a few metres of where it is half a
          // minute later, and on the hilltop that is 90 m and more below the camera.
          for (const gw::Script::Segment& seg : run.script.segments()) {
            if (std::strstr(seg.name, "arrive")) {
              CHECK(std::fabs(gw::datumAt(trace, seg.start + 2.1) - gw::datumAt(trace, seg.end - 0.1)) < 6.0);
            }
          }
          CHECK(gw::eyeOnLand(gw::World::kHillX, gw::World::kHillZ) - gw::datumAt(trace, 2.1) > 90.0);
        } else if (&run == &runs[7]) {
          // The lake, its water named as ground: on the shore the level is the water's. Swimming, it is the
          // camera's feet (1.4 m under the surface), and a dive of 8 m takes it down by the creep rate only.
          const gw::Span shore = gw::span(trace, 2.1, 147.0), all = gw::span(trace, 2.1, run.script.seconds());
          CHECK(std::fabs(shore.lo - gw::World::kLakeLevel) < 0.5 && std::fabs(shore.hi - gw::World::kLakeLevel) < 0.5);
          CHECK(all.hi <= gw::World::kLakeLevel + 0.01 && all.lo > gw::World::kLakeLevel - 4.5);
        } else if (&run == &runs[8]) {
          // The same lake with the water not named: the probes fall through it and the level is the bed's
          // (this is what a host sees that leaves FrameInputs::groundSurfaceMask at 0 over water).
          CHECK(gw::span(trace, 2.1, run.script.seconds()).hi < gw::World::kLakeLevel - 5.0);
        }
      }
    }
  }

  // A Z-up host measures the same world the same.
  {
    Settings s;
    s.worldScale = 0.25f;
    const gw::Script script = gw::teleportScript();
    const gw::Trace yUp = gw::simulate(frustum, 70.0, s, 32.0, script, false);
    const gw::Trace zUp = gw::simulate(frustum, 70.0, s, 32.0, script, true);
    double worst = 0.0;
    for (size_t i = 0; i < yUp.datum.size(); ++i) {
      worst = std::max(worst, std::fabs(yUp.datum[i] - zUp.datum[i]));
    }
    CHECK(zUp.accepted > 1000 && worst < 0.05);
  }
  // An arrival on a mountain that sees only the high ground at first (it faces the slope for 5 s), then the valley:
  // the level goes down to the region's low ground in well under a minute, not at the creep rate of the last metres.
  {
    Settings s;
    s.worldScale = 0.25f;
    const double x = 3800.0, z = 1250.0, eye = gw::eyeOnLand(x, z);
    const gw::Trace trace = gw::simulate(frustum, 70.0, s, 200.0, [&](double t) {
      return gw::poseAt(x, eye, z, t < 5.0 ? 90.0 : 270.0, t < 5.0 ? 25.0 : -10.0);
    });
    const double first = gw::datumAt(trace, 4.9), soon = gw::datumAt(trace, 45.0), last = trace.datum.back();
    if (report || first - last <= 100.0 || soon - last >= 45.0) {
      std::printf("== mountain: eye %.1f, level %.1f facing the slope, %.1f after 40 s of valley, %.1f at the end\n", eye, first, soon, last);
    }
    CHECK(first - last > 100.0);
    CHECK(soon - last < 45.0);
    CHECK(gw::span(trace, 20.0, 200.0).lo > last - 1.0);
  }
  // No TLAS, and a TLAS with nothing in reach: nothing measured, the configured level.
  {
    Settings s;
    s.worldScale = 0.25f;
    s.groundLevelWorldUnits = -35000.0f;
    const gw::Trace none = gw::simulate(frustum, 70.0, s, 3.0, [](double) {
      gw::Pose p = gw::poseAt(0, gw::World::kTownLevel + gw::kEye, -100, 0);
      p.tlas = false;
      return p;
    });
    gw::HostModel empty = frustum;
    empty.seaBed = false;
    const gw::Trace far = gw::simulate(empty, 70.0, s, 3.0, [](double) { return gw::poseAt(60000, 50, 0, 0, -20); });
    for (size_t i = 0; i < none.datum.size(); ++i) {
      CHECK(!none.measured[i] && std::fabs(none.datum[i] + 500.0) < 1e-3);
      CHECK(!far.measured[i] && std::fabs(far.datum[i] + 500.0) < 1e-3);
    }
  }

  if (report) {
    // The field's cost on the CPU: a full field (every bin within the kernel), one evaluation and one
    // batch of 64 samples a frame.
    GroundField field;
    field.configure(1.0f, 16.0f);
    uint32_t n = 0;
    for (int iz = -64; iz < 64; ++iz) {
      for (int ix = -64; ix < 64; ++ix) {
        for (int k = 0; k < 4; ++k) {
          field.beginBatch();
          field.addSample(float(ix) + 0.5f, float(iz) + 0.5f, float((n++ * 2654435761u) >> 20) * 0.01f);
        }
      }
    }
    const int rounds = 2000;
    float h = 0.0f, sum = 0.0f;
    auto t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < rounds; ++i) {
      field.evaluate(float(i % 7), float(i % 5), h);
      sum += h;
    }
    const double evaluate = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / rounds;
    t0 = std::chrono::steady_clock::now();
    for (int i = 0; i < rounds * 64; ++i) {
      field.addSample(float((i * 37) % 128) - 63.5f, float((i * 91) % 128) - 63.5f, float(i % 100));
    }
    const double add = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count() / rounds;
    std::printf("ground field cost: %zu bins; evaluate %.1f us, 64 samples %.1f us (checksum %g)\n", field.binCount(),
                evaluate * 1e6, add * 1e6, double(sum));
  }
}

// The screen march rate: the deprecated switches migrate to fixed rates, Auto follows the resolutions.
static void testMarchRate() {
  {
    Settings s;
    ExplicitSettings e;
    applyConfig(s, "rtx.atmosphere.cloudQuarterMarch = False\n", &e);
    migrateDeprecated(s, e, 0.0f);
    CHECK(s.cloudMarchRate == 1 && s.cloudQuarterMarch == Settings{}.cloudQuarterMarch);
    Settings t;
    ExplicitSettings et;
    applyConfig(t, "rtx.atmosphere.cloudQuarterMarch = True\nrtx.atmosphere.cloudSixteenthMarch = True\n", &et);
    migrateDeprecated(t, et, 0.0f);
    CHECK(t.cloudMarchRate == 3);
    Settings u;
    ExplicitSettings eu;
    applyConfig(u, "rtx.atmosphere.cloudSixteenthMarch = False\n", &eu);
    migrateDeprecated(u, eu, 0.0f);
    CHECK(u.cloudMarchRate == 0);
    Settings v;
    ExplicitSettings ev;
    applyConfig(v, "rtx.atmosphere.cloudQuarterMarch = True\nrtx.atmosphere.cloudMarchRate = 0\n", &ev);
    migrateDeprecated(v, ev, 0.0f);
    CHECK(v.cloudMarchRate == 0);
    CHECK(writeConfig(v).find("cloudQuarterMarch") == std::string::npos);
  }
  auto stride = [](Settings s, uint32_t renderHeight, uint32_t outputHeight) {
    ProbeGpu gpu;
    Renderer renderer;
    s.unitsPerMeter = 1.0f;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    FrameInputs in;
    in.frameIndex = 1;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = true;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, renderHeight * 16 / 9, renderHeight, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.renderWidth = renderHeight * 16 / 9;
    in.renderHeight = renderHeight;
    in.outputWidth = outputHeight * 16 / 9;
    in.outputHeight = outputHeight;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, 0, 1e9f);
    return renderer.outputs().cloudMarchStride;
  };
  Settings s;
  CHECK(stride(s, 1080, 1080) == 2);  // native 1080p: quarter
  CHECK(stride(s, 1440, 2160) == 2);  // DLSS Quality at 4K (1.5x): quarter
  CHECK(stride(s, 720, 1080) == 2);   // DLSS Quality at 1080p: quarter, at the line floor
  CHECK(stride(s, 1253, 2160) == 1);  // Balanced (1.72x): full rate
  CHECK(stride(s, 1080, 2160) == 1);  // Performance (2x): full rate
  CHECK(stride(s, 720, 2160) == 1);   // Ultra Performance (3x): full rate
  CHECK(stride(s, 600, 600) == 1);    // native but below 720 lines: full rate
  Settings fixed = s;
  fixed.cloudMarchRate = 3;
  CHECK(stride(fixed, 720, 2160) == 4);  // a fixed rate is kept
  Settings off = s;
  off.cloudTemporalHistoryWeight = 0.0f;
  CHECK(stride(off, 1080, 1080) == 1);   // no temporal filter, no sparse march
  Settings medium = s;
  medium.qualityLevel = 1;
  CHECK(stride(medium, 626, 1080) == 2);   // Medium: quarter march below 720 lines and past 1.5x
  CHECK(stride(medium, 1080, 1080) == 2);
  Settings mediumFull = medium;
  mediumFull.cloudMarchRate = 1;
  CHECK(stride(mediumFull, 626, 1080) == 1);  // an explicit rate wins over the quality level
  Settings mediumOff = medium;
  mediumOff.cloudTemporalHistoryWeight = 0.0f;
  CHECK(stride(mediumOff, 626, 1080) == 1);
}

// What counts as a drift, a fast change and a jump for the bakes that take turns (src/bake_turns.h).
static void testBakeTurns() {
  AtmosphereArgs a {};
  a.sunDirection = vec3(0.0f, 0.6f, 0.8f);
  a.sunIlluminance = vec3(4.0f, 4.0f, 3.0f);
  a.cloudCoverageMean = 0.5f;
  a.cloudDensity = 20.0f;
  a.cloudCurlStrengthKm = 0.25f;
  a.moons[1].direction = vec3(0.0f, 1.0f, 0.0f);
  const auto steps = [&](auto change) {
    AtmosphereArgs b = a;
    change(b);
    return bakeDriftSteps(a, b);
  };
  const auto near = [](float value, float expected) { return std::fabs(value - expected) < 0.02f * expected; };
  CHECK(steps([](AtmosphereArgs&) {}) == 0.0f);
  const float turn = 0.1f * 3.14159265f / 180.0f;
  CHECK(near(steps([&](AtmosphereArgs& b) {
    b.sunDirection = vec3(0.0f, 0.6f * std::cos(turn) - 0.8f * std::sin(turn), 0.6f * std::sin(turn) + 0.8f * std::cos(turn));
  }), 1.0f));
  CHECK(near(steps([](AtmosphereArgs& b) { b.cloudCoverageMean += 0.01f; }), 1.0f));
  CHECK(near(steps([](AtmosphereArgs& b) { b.cloudDensity *= 0.98f; }), 2.0f));
  // One channel is enough, measured against the light's largest.
  CHECK(near(steps([](AtmosphereArgs& b) { b.sunIlluminance.z -= 0.08f; }), 2.0f));
  // A layer switched on, light that doubles with the pre-exposure, and a value that is no number are jumps.
  CHECK(steps([](AtmosphereArgs& b) { b.cloudLayer2Enable = 1u; }) >= kBakeJumpSteps);
  CHECK(steps([](AtmosphereArgs& b) { b.sunIlluminance = b.sunIlluminance * 2.0f; }) >= kBakeJumpSteps);
  CHECK(steps([](AtmosphereArgs& b) { b.cloudDensity = std::nanf(""); }) >= kBakeJumpSteps);
  // A moon that is off may move as it likes.
  const auto moveMoon = [](AtmosphereArgs& b) { b.moons[1].direction = vec3(1.0f, 0.0f, 0.0f); };
  CHECK(steps(moveMoon) == 0.0f);
  a.moons[1].enabled = 1.0f;
  CHECK(steps(moveMoon) >= kBakeJumpSteps);
  // Holding the drift leaves only the settings different.
  AtmosphereArgs b = a;
  b.cloudCoverageMean = 0.9f;
  b.sunDirection = vec3(1.0f, 0.0f, 0.0f);
  moveMoon(b);
  b.cloudPhaseG1 = 0.7f;
  holdBakeDrift(a, b);
  CHECK(bakeDriftSteps(a, b) == 0.0f && b.cloudPhaseG1 == 0.7f);

  CHECK(bakeTurn(0.0f, false, 16.0f, 2.0f) == BakeTurn::Part);
  CHECK(bakeTurn(0.12f, false, 16.0f, 2.0f) == BakeTurn::Part);
  CHECK(bakeTurn(0.13f, false, 16.0f, 2.0f) == BakeTurn::Whole);
  CHECK(bakeTurn(0.0f, true, 16.0f, 2.0f) == BakeTurn::Whole);
  CHECK(bakeTurn(kBakeJumpSteps, false, 16.0f, 2.0f) == BakeTurn::Fresh);
}

// cloudSecondaryLutDriftInterleave: a slow weather change keeps the dome on its row turns, where without the option any
// change bakes it whole. A fast one bakes it whole and blended. A jump starts it over in that same frame, and it stays
// whole while it settles. The far LUT's turns (aerialPerspectiveFarLutInterval) follow the same measure without the
// option.
static void testBakeTurnsRenderer() {
  for (const bool on : { false, true }) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.hazeMode = 1;
    s.cloudCoverageMean = 0.5f;
    // The clouds start at a random place, so their own motion would pass a step of the dome's key at random.
    s.cloudWindSpeed = s.cloudEvolutionSpeed = s.cloudBoilSpeed = 0.0f;
    s.cloudSecondaryLutDriftInterleave = on;
    s.aerialPerspectiveFarLutInterval = 4;
    uint32_t frame = 1u;
    struct Dome { uint32_t period; bool reset, farWhole; };
    const auto run = [&]() {
      renderer.setSettings(s);
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame++);
      const uint32_t word = gpu.bound<AtmosphereArgs>(PassId::cloud_secondary_lut, 0).back().cloudDomeInterleave;
      const bool whole = std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(PassId::aerial_perspective_far)) == 1;
      return Dome { word & 0xFFu, (word & 0x10000u) != 0u, whole };
    };
    for (int i = 0; i < 16; ++i) {
      const Dome d = run();
      CHECK(d.reset == (i == 0));
    }
    CHECK(run().period == 4u);
    // Slow: 0.05 % a frame, about 25 seconds for the whole range at 80 frames a second.
    for (int i = 0; i < 12; ++i) {
      s.cloudDensity *= 1.0005f;
      const Dome d = run();
      CHECK(d.period == (on ? 4u : 1u) && !d.reset && !d.farWhole);
    }
    // Fast: 1 % a frame.
    for (int i = 0; i < 4; ++i) {
      s.cloudDensity *= 1.01f;
      const Dome d = run();
      CHECK(d.period == 1u && !d.reset && d.farWhole);
    }
    CHECK(run().period == 4u);
    // A jump, in the frame it happens.
    s.cloudDensity *= 0.5f;
    Dome d = run();
    CHECK(d.period == 1u && d.reset == on && d.farWhole);
    for (int i = 0; i < 8; ++i) {
      d = run();
      CHECK(d.period == (on ? 1u : 4u) && !d.reset && !d.farWhole);
    }
    CHECK(run().period == 4u);
    // A setting that is not weather: whole for its frame, blended.
    s.cloudPhaseG1 *= 0.9f;
    d = run();
    CHECK(d.period == 1u && !d.reset);
    CHECK(run().period == 4u);
    renderer.releaseGpuResources(gpu);
  }
}

// The clouds' clear-sky skip (docs/cloud-temporal-filter.md, "Clear sky"). With no cloud in the sky the screen
// pass, its denoise, the dome bake and the cloud sky-light LUT would rewrite targets that already hold their clear
// constants: from the third clear frame on (both screen ping-pong copies written clear), and once every dome row was
// written clear with its mip chain built, none of them is dispatched. Any cloud brings every pass back on its first
// frame; cirrus and altocumulus keep the dome bake running; the published cloud render stays the denoised target throughout.
static void testCloudClearSkip() {
  auto count = [](const LifetimeGpu& gpu, size_t from, std::initializer_list<PassId> ids) {
    uint32_t n = 0u;
    for (PassId p : ids) {
      n += uint32_t(std::count(gpu.passes.begin() + from, gpu.passes.end(), uint32_t(p)));
    }
    return n;
  };
  const std::initializer_list<PassId> screen = {
    PassId::cloud_render, PassId::cloud_render_fast, PassId::cloud_render_march, PassId::cloud_render_march_fast,
    PassId::cloud_render_march_full, PassId::cloud_render_march_full_fast, PassId::cloud_render_rebuild,
    PassId::cloud_render_rebuild_full, PassId::cloud_render_fallback, PassId::cloud_render_fallback_fast,
    PassId::cloud_render_march_half, PassId::cloud_render_march_half_fast, PassId::cloud_render_rebuild_half,
    PassId::cloud_render_fallback_half, PassId::cloud_render_fallback_half_fast };
  for (int rate : { 0, 2, 3, 4 }) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.cloudMarchRate = rate;
    s.cloudCoverageMean = 0.0f;
    renderer.setSettings(s);
    uint32_t frame = 1u;
    struct Counts { uint32_t screen, denoise, dome, skyT; };
    auto run = [&]() {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame++);
      return Counts { count(gpu, before, screen), count(gpu, before, { PassId::cloud_denoise }),
                      count(gpu, before, { PassId::cloud_secondary_lut }),
                      count(gpu, before, { PassId::cloud_sky_transmittance_lut }) };
    };
    GpuHandle published = 0;
    for (uint32_t k = 0; k < 8u; ++k) {
      const Counts c = run();
      // Screen pass and denoise: the first two clear frames only.
      CHECK((c.screen != 0u) == (k < 2u));
      CHECK(c.denoise == (k < 2u ? 1u : 0u));
      // The dome bakes until every row phase was written clear (at most four frames), then stops; the sky-light
      // LUT runs once more after it, then stops with it.
      if (k >= 5u) {
        CHECK(c.dome == 0u && c.skyT == 0u);
      }
      if (k == 0u) {
        CHECK(c.dome == 1u && c.skyT == 1u);
        published = renderer.outputs().cloudRender;
      }
      CHECK(renderer.outputs().cloudRender == published);
    }
    // Any cloud: everything on its first frame.
    s.cloudCoverageMean = 0.5f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 3u; ++k) {
      const Counts c = run();
      CHECK(c.screen != 0u && c.denoise == 1u && c.dome == 1u && c.skyT == 1u);
    }
    // Clear again: the same sequence.
    s.cloudCoverageMean = 0.0f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 8u; ++k) {
      const Counts c = run();
      CHECK((c.screen != 0u) == (k < 2u));
      CHECK(c.denoise == (k < 2u ? 1u : 0u));
      if (k == 0u) {
        CHECK(c.dome == 1u && c.skyT == 1u);
      }
      if (k >= 5u) {
        CHECK(c.dome == 0u && c.skyT == 0u);
      }
    }
    // Cirrus: the dome is not constant, so it keeps baking; the screen pass (cirrus is composited apart) stays off.
    s.cloudCirrusEnable = true;
    s.cloudCirrusCoverageMean = 0.5f;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 4u; ++k) {
      const Counts c = run();
      CHECK(c.screen == 0u && c.dome == 1u && c.skyT == 1u);
    }
    // Altocumulus likewise. Its map is baked once, on the frame the layer is first drawn and not before; with it
    // off, nothing of it runs.
    s.cloudCirrusEnable = false;
    CHECK(count(gpu, 0u, { PassId::cloud_altocumulus_map, PassId::cloud_altocumulus_map_mip }) == 0u);
    s.cloudAltocumulusEnable = true;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 4u; ++k) {
      const size_t before = gpu.passes.size();
      const Counts c = run();
      CHECK(c.screen == 0u && c.dome == 1u && c.skyT == 1u);
      CHECK(count(gpu, before, { PassId::cloud_altocumulus_map }) == (k == 0u ? 1u : 0u));
      CHECK((count(gpu, before, { PassId::cloud_altocumulus_map_mip }) != 0u) == (k == 0u));
      CHECK(count(gpu, before, { PassId::cloud_cirrus_composite }) == 1u);
      CHECK(renderer.outputs().cloudRender != published);
    }
    // Other weather does not bake it again, another seed does.
    s.cloudAltocumulusCoverageMean = 0.8f;
    renderer.setSettings(s);
    size_t mapFrom = gpu.passes.size();
    run();
    CHECK(count(gpu, mapFrom, { PassId::cloud_altocumulus_map }) == 0u);
    s.cloudAltocumulusNoiseSeed = 2.0f;
    renderer.setSettings(s);
    mapFrom = gpu.passes.size();
    run();
    CHECK(count(gpu, mapFrom, { PassId::cloud_altocumulus_map }) == 1u);
    // A resize reallocates the screen targets: two clear frames run again.
    s.cloudAltocumulusEnable = false;
    renderer.setSettings(s);
    for (uint32_t k = 0; k < 3u; ++k) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame++, 48, 24);
      CHECK((count(gpu, before, screen) != 0u) == (k < 2u));
    }
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// The tiles without cloud (cloudSkipUnseenTiles, docs/cloud-temporal-filter.md "Tiles without cloud"). The tile pass
// runs once before the march of every cell schedule and never otherwise. Its counts start over on the first frame, a cut,
// a missed frame, a resize and another schedule. The denoise and the sheet composite use the tiles only when they
// wrote their output last frame.
static void testCloudScreenTiles() {
  constexpr uint32_t kTiles = 1u << 30u;
  constexpr uint32_t kRestart = 1u << 31u;
  struct Schedule { int rate; PassId march; };
  for (const Schedule schedule : { Schedule { 2, PassId::cloud_render_march_full }, Schedule { 3, PassId::cloud_render_march },
                                   Schedule { 4, PassId::cloud_render_march_half } }) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings s;
    s.cloudCoverageMean = 0.5f;
    s.cloudMarchRate = schedule.rate;
    s.cloudPerformancePreset = 0;
    s.cloudCirrusEnable = true;
    s.cloudCirrusCoverageMean = 0.5f;
    uint32_t frame = 1u;
    PassId march = schedule.march;
    struct Frame { uint32_t tilePasses, screenBits, sheetBits; bool denoise, order; };
    const auto run = [&](uint32_t width = 64u, bool cut = false) {
      renderer.setSettings(s);
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame++, width, 32u, cut);
      const auto bits = [&](PassId pass) {
        const std::vector<AtmosphereArgs> args = gpu.bound<AtmosphereArgs>(pass, 0);
        CHECK(!args.empty());
        return args.empty() ? 0u : args.back().cloudScreenInterleave & (kTiles | kRestart);
      };
      const auto begin = gpu.passes.begin() + before;
      const auto tiles = std::find(begin, gpu.passes.end(), uint32_t(PassId::cloud_render_tiles));
      const auto first = std::find(begin, gpu.passes.end(), uint32_t(march));
      Frame f {};
      f.tilePasses = uint32_t(std::count(begin, gpu.passes.end(), uint32_t(PassId::cloud_render_tiles)));
      f.order = tiles < first && first != gpu.passes.end();
      f.screenBits = bits(march);
      f.sheetBits = bits(PassId::cloud_cirrus_composite);
      const std::vector<std::array<float, 4>> denoise = gpu.bound<std::array<float, 4>>(PassId::cloud_denoise, 0);
      f.denoise = !denoise.empty() && denoise.back()[3] > 0.0f;
      return f;
    };
    // Off, the default: no pass, no texture and no flag.
    for (int i = 0; i < 3; ++i) {
      const Frame f = run();
      CHECK(f.tilePasses == 0u && f.screenBits == 0u && f.sheetBits == 0u && !f.denoise);
    }
    CHECK(gpu.liveTextures("Atmosphere Cloud Screen Tiles").empty());
    // Turned on, the counts start over, while the denoise and the composite have last frame's output already.
    s.cloudSkipUnseenTiles = true;
    Frame f = run();
    CHECK(f.tilePasses == 1u && f.order && f.screenBits == (kTiles | kRestart) && f.sheetBits == kTiles && f.denoise);
    const std::vector<TextureDesc> texture = gpu.liveTextures("Atmosphere Cloud Screen Tiles");
    CHECK(texture.size() == 1u && texture[0].width == 4u && texture[0].height == 2u && texture[0].format == Format::R32Uint);
    const auto steady = [&](const Frame& g) {
      return g.tilePasses == 1u && g.order && g.screenBits == kTiles && g.sheetBits == kTiles && g.denoise;
    };
    for (int i = 0; i < 3; ++i) {
      CHECK(steady(run()));
    }
    CHECK(run(64u, true).screenBits == (kTiles | kRestart));  // a cut
    CHECK(steady(run()));
    ++frame;                                                  // a missed frame
    CHECK(run().screenBits == (kTiles | kRestart));
    CHECK(steady(run()));
    f = run(50u);                                             // new targets, whose sheet composite holds nothing yet
    CHECK(f.screenBits == (kTiles | kRestart) && f.sheetBits == 0u);
    CHECK(gpu.liveTextures("Atmosphere Cloud Screen Tiles").size() == 1u);
    CHECK(steady(run(50u)));
    // The denoise turned off and on again: its first frame writes everything.
    const float denoise = s.cloudSpatialDenoise;
    s.cloudSpatialDenoise = 0.0f;
    run(50u);
    s.cloudSpatialDenoise = denoise;
    f = run(50u);
    CHECK(f.screenBits == kTiles && !f.denoise);
    CHECK(steady(run(50u)));
    // Another schedule describes other cells.
    s.cloudMarchRate = schedule.rate == 4 ? 2 : 4;
    march = schedule.rate == 4 ? PassId::cloud_render_march_full : PassId::cloud_render_march_half;
    CHECK(run(50u).screenBits == (kTiles | kRestart));
    CHECK(steady(run(50u)));
    // The full rate has no cells to leave out.
    s.cloudMarchRate = 1;
    march = PassId::cloud_render;
    f = run(50u);
    CHECK(f.tilePasses == 0u && f.screenBits == 0u && f.sheetBits == 0u && !f.denoise);
    s.cloudMarchRate = schedule.rate;
    march = schedule.march;
    CHECK(run(50u).screenBits == (kTiles | kRestart));
    CHECK(steady(run(50u)));
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// The half march (cloudMarchRate 4, docs/cloud-temporal-filter.md "Half march"): its own three passes with
// 2x1-cell fresh textures, bits 18 and 21 set, the stride reported as 1 with cloudMarchHalf. Auto takes it
// only with cloudMarchHalfAuto, where the quarter march fails the magnification tests and the half march
// (k^2 = 2) passes them; off, Auto's choice is unchanged.
static void testCloudHalfMarch() {
  struct Choice { uint32_t stride; bool half; };
  auto choose = [](Settings s, uint32_t renderHeight, uint32_t outputHeight) {
    ProbeGpu gpu;
    Renderer renderer;
    s.unitsPerMeter = 1.0f;
    renderer.setSettings(s);
    const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
    const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
    FrameInputs in;
    in.frameIndex = 1;
    in.deltaSeconds = 1.0f / 60.0f;
    in.cameraCut = true;
    in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, renderHeight * 16 / 9, renderHeight, 0.1f, false);
    in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
    in.cameraPositionGame = in.cameraPosition;
    in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
    std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
    std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
    in.renderWidth = renderHeight * 16 / 9;
    in.renderHeight = renderHeight;
    in.outputWidth = outputHeight * 16 / 9;
    in.outputHeight = outputHeight;
    renderer.beginFrame(gpu, in);
    renderer.dispatchPostDepth(gpu, 0, 1e9f);
    return Choice { renderer.outputs().cloudMarchStride, renderer.outputs().cloudMarchHalf };
  };
  auto is = [](Choice c, uint32_t stride, bool half) { return c.stride == stride && c.half == half; };
  Settings s;
  // Off (the default): Auto exactly as before, never half.
  CHECK(is(choose(s, 1080, 1080), 2, false));
  CHECK(is(choose(s, 1253, 2160), 1, false));
  CHECK(is(choose(s, 1080, 2160), 1, false));
  CHECK(is(choose(s, 720, 2160), 1, false));
  CHECK(is(choose(s, 600, 600), 1, false));
  Settings autoHalf = s;
  autoHalf.cloudMarchHalfAuto = true;
  CHECK(is(choose(autoHalf, 1080, 1080), 2, false));  // the quarter march still wins where it passes
  CHECK(is(choose(autoHalf, 720, 1080), 2, false));   // DLSS Quality at 1080p: quarter
  CHECK(is(choose(autoHalf, 1253, 2160), 1, true));   // Balanced (1.72x): half
  CHECK(is(choose(autoHalf, 1080, 2160), 1, true));   // Performance (2x): half
  CHECK(is(choose(autoHalf, 720, 2160), 1, false));   // Ultra Performance (3x): sqrt 2 * 3 > 3, full
  CHECK(is(choose(autoHalf, 600, 600), 1, true));     // native, 600 lines: 600 / sqrt 2 >= 360
  CHECK(is(choose(autoHalf, 500, 500), 1, false));    // 500 / sqrt 2 < 360: full
  Settings shortHistory = autoHalf;
  shortHistory.cloudTemporalHistoryWeight = 0.85f;    // F = 6.7: F / 2 < 4, full
  CHECK(is(choose(shortHistory, 1253, 2160), 1, false));
  Settings fixedFull = autoHalf;
  fixedFull.cloudMarchRate = 1;                       // an explicit rate is kept
  CHECK(is(choose(fixedFull, 1253, 2160), 1, false));
  Settings fixedHalf = s;
  fixedHalf.cloudMarchRate = 4;
  CHECK(is(choose(fixedHalf, 1080, 1080), 1, true));
  CHECK(is(choose(fixedHalf, 720, 2160), 1, true));
  Settings noFilter = fixedHalf;
  noFilter.cloudTemporalHistoryWeight = 0.0f;         // no temporal filter, no sparse march
  CHECK(is(choose(noFilter, 1080, 1080), 1, false));

  // The passes, the fresh textures and the flags of a half-march frame.
  for (bool fast : { false, true }) {
    LifetimeGpu gpu;
    const GpuHandle depth = gpu.make();
    Renderer renderer;
    Settings h;
    h.cloudMarchRate = 4;
    h.cloudCoverageMean = 0.5f;
    h.cloudPerformancePreset = fast ? 1 : 0;
    renderer.setSettings(h);
    for (uint32_t frame = 1u; frame <= 3u; ++frame) {
      const size_t before = gpu.passes.size();
      runHazeFrame(gpu, renderer, depth, frame, 63, 31);
      auto n = [&](PassId p) { return std::count(gpu.passes.begin() + before, gpu.passes.end(), uint32_t(p)); };
      CHECK(n(fast ? PassId::cloud_render_march_half_fast : PassId::cloud_render_march_half) == 1);
      CHECK(n(PassId::cloud_render_rebuild_half) == 1);
      CHECK(n(fast ? PassId::cloud_render_fallback_half_fast : PassId::cloud_render_fallback_half) == 1);
      CHECK(n(PassId::cloud_render) + n(PassId::cloud_render_fast) + n(PassId::cloud_render_march)
            + n(PassId::cloud_render_march_full) + n(PassId::cloud_render_rebuild) + n(PassId::cloud_render_rebuild_full)
            + n(PassId::cloud_render_fallback) + n(PassId::cloud_render_march_fast)
            + n(PassId::cloud_render_march_full_fast) + n(PassId::cloud_render_fallback_fast) == 0);
      CHECK(renderer.outputs().cloudMarchHalf && renderer.outputs().cloudMarchStride == 1u);
    }
    // One texel per 2x1 cell, full precision.
    const std::vector<TextureDesc> fresh = gpu.liveTextures("Atmosphere Cloud Fresh Color");
    CHECK(fresh.size() == 1u && fresh[0].width == 32u && fresh[0].height == 31u
          && fresh[0].format == Format::RGBA32Float);
    const std::vector<AtmosphereArgs> args = gpu.bound<AtmosphereArgs>(PassId::cloud_render_rebuild_half, 0);
    CHECK(!args.empty());
    if (!args.empty()) {
      const uint32_t bits = args.back().cloudScreenInterleave;
      CHECK((bits & (1u << 18u)) != 0u && (bits & (1u << 21u)) != 0u);
      CHECK((bits & (1u << 19u)) == 0u && (bits & (1u << 23u)) == 0u);
    }
    // Back to Auto: the full-rate pass and the old layout handling, no leaks.
    h.cloudMarchRate = 0;
    renderer.setSettings(h);
    const size_t before = gpu.passes.size();
    runHazeFrame(gpu, renderer, depth, 4u, 63, 31);
    CHECK(std::count(gpu.passes.begin() + before, gpu.passes.end(),
                     uint32_t(fast ? PassId::cloud_render_fast : PassId::cloud_render)) == 1);
    CHECK(!renderer.outputs().cloudMarchHalf);
    renderer.releaseGpuResources(gpu);
    CHECK(gpu.live.size() == 1u && gpu.live.count(depth) == 1u);
  }
}

// The exponential column and its inverse (lib/exponential_column.h, the shaders' own code) against a
// double-precision reference over heights, scale heights, lengths and directions. The plain form
// L e^(-h0/H) (1 - e^-a) / a gave 0, inf or NaN for a column straight down from more than about 87 scale
// heights (a camera 2 km above a 23 m fog, 1.3 km above a 15 m one).
static double referenceLogColumn(double h0, double mu, double L, double sh) {
  const double H = std::max(sh, double(1e-4f));
  const double a = mu * L / H;
  const double e0 = -std::max(h0, -30.0 * H) / H;
  if (a == 0.0) {
    return std::log(L) + e0;
  }
  const double b = std::fabs(a);
  // Factor out the denser end: e0 going up, e0 - a going down.
  return std::log(L) + (a > 0.0 ? e0 : e0 + b) + std::log(-std::expm1(-b) / b);
}

static void testExponentialColumn() {
  const float Hs[] = { 1e-4f, 0.005f, 0.015f, 0.023f, 0.05f, 0.2f, 1.2f, 8.0f };
  const float h0s[] = { -500.0f, -50.0f, -5.0f, -1.0f, -0.3f, -0.05f, -0.01f, 0.0f, 0.002f, 0.05f, 0.3f, 1.0f, 1.3f,
                        2.0f, 5.0f, 10.0f, 50.0f };
  const float Ls[] = { 1e-6f, 1e-3f, 0.05f, 0.5f, 1.3f, 2.0f, 5.0f, 10.0f, 100.0f, 2000.0f };
  const float mus[] = { -1.0f, -0.7f, -0.2f, -0.05f, -1e-3f, -1e-6f, 0.0f, 1e-6f, 1e-3f, 0.05f, 0.2f, 0.7f, 1.0f };
  int nonFinite = 0, overBound = 0, capped = 0;
  double worst = 0.0;
  for (float H : Hs) {
    for (float h0 : h0s) {
      for (float L : Ls) {
        for (float mu : mus) {
          const float v = numosExponentialColumn(h0, mu, L, H);
          if (!std::isfinite(v) || v < 0.0f) {
            ++nonFinite;
            continue;
          }
          const double Hd = std::max(double(H), double(1e-4f));
          const double e0 = -std::max(double(h0), -30.0 * Hd) / Hd;
          const double a = double(mu) * double(L) / Hd;
          if (e0 - std::min(a, 0.0) > 59.9) {
            // The end lies over 60 e-folds into the profile: capped there, still opaque by far.
            ++capped;
            CHECK(v > 1e20f * float(Hd));
            continue;
          }
          const double logRef = referenceLogColumn(h0, mu, L, H);
          if (logRef < -69.0 || logRef > 69.0) {
            continue;  // outside the range a shader can tell from 0 or opaque
          }
          const double ref = std::exp(logRef);
          const double err = std::fabs(double(v) - ref) / ref;
          worst = std::max(worst, err);
          // float inputs: the exponents carry about ulp(|e0| + |a|), which no form avoids.
          if (err > 1e-4 + 2.4e-7 * (std::fabs(e0) + std::fabs(a))) {
            ++overBound;
          }
        }
      }
    }
  }
  CHECK(nonFinite == 0);
  CHECK(overBound == 0);
  CHECK(capped > 0);
  std::printf("  exponential column: worst relative error %.3g (no non-finite, %d capped)\n", worst, capped);

  // The cases that broke: straight down to the fog base from 1.3, 2, 5 and 10 km in a 15 m and a 23 m fog.
  for (float H : { 0.015f, 0.023f }) {
    for (float h0 : { 1.3f, 2.0f, 5.0f, 10.0f }) {
      const float v = numosExponentialColumn(h0, -1.0f, h0, H);
      const double ref = std::exp(referenceLogColumn(h0, -1.0, h0, H));  // about H
      CHECK(std::isfinite(v) && std::fabs(v - ref) < 1e-4 * ref + 2.4e-7 * (h0 / H) * ref);
    }
  }

  // The inverse: the length back from extinction x the column, as the optical depth it stands for.
  int inverseBad = 0;
  double worstInverse = 0.0;
  const float extinction = 3.0f;
  for (float H : { 0.005f, 0.015f, 0.023f, 0.2f, 1.2f }) {
    for (float y0 : h0s) {
      for (float L : { 0.05f, 0.5f, 2.0f, 10.0f, 100.0f, 2000.0f }) {
        for (float mu : mus) {
          for (float share : { 1e-3f, 0.3f, 0.9f, 0.999f }) {
            const double logTau = referenceLogColumn(y0, mu, double(share) * L, H) + std::log(double(extinction));
            if (logTau < -60.0 || logTau > 60.0) {
              continue;
            }
            const float tau = float(std::exp(logTau));
            const float s = numosExponentialColumnInvert(tau, y0, mu, L, H, extinction);
            if (!std::isfinite(s) || s < 0.0f || s > L) {
              ++inverseBad;
              continue;
            }
            const double got = s > 0.0f ? extinction * std::exp(referenceLogColumn(y0, mu, s, H)) : 0.0;
            const double err = std::fabs(got - double(tau)) / double(tau);
            worstInverse = std::max(worstInverse, err);
            if (err > 2e-3) {
              ++inverseBad;
            }
          }
        }
      }
    }
  }
  CHECK(inverseBad == 0);
  CHECK(numosExponentialColumnInvert(0.0f, 2.0f, -1.0f, 2.0f, 0.015f, extinction) == 0.0f);
  std::printf("  exponential column inverse: worst optical-depth error %.3g\n", worstInverse);
}

// Night gain: none by day or at 0 stops, the full gain at night, and the sky never brightens while the
// sun sets (twilight from the renderer's relativeSkyLuminance fit, 10^(0.45 h)).
static void testNightGain() {
  CHECK(nightGainInForce(1.0f, 2e-6f, 0.0f) == 1.0f);
  for (float night : { 2e-6f, 2e-7f, 6e-8f }) {
    for (float stops : { 1.0f, 2.0f, 4.0f, 10.0f, 12.0f }) {
      CHECK(std::fabs(nightGainInForce(1.0f, night, stops) - 1.0f) < 1e-3f);
      CHECK(std::fabs(nightGainInForce(1e-12f, night, stops) - std::exp2(stops)) < 1e-3f * std::exp2(stops));
      float previous = 1e30f;
      for (float h = 10.0f; h > -30.0f; h -= 0.01f) {
        const float twilight = h >= 0.0f ? 1.0f : std::pow(10.0f, 0.45f * h);
        const float total = twilight + night * nightGainInForce(twilight, night, stops);
        CHECK(total <= previous * (1.0f + 1e-5f));
        previous = total;
      }
    }
  }
}

// The separate night gains: at 0 they are Night Gain exactly, by day they are all 1, at night each reaches
// its own total, and the sky (twilight + glow, stars and moon, each with its own factor) never brightens
// while the sun sets.
static void testNightGains() {
  for (float night : { 2e-6f, 2e-7f, 6e-8f }) {
    for (float stops : { 0.0f, 1.0f, 4.0f, 10.0f }) {
      for (float twilight : { 1.0f, 1e-3f, 1e-6f, 1e-8f, 1e-12f }) {
        const NightGains g = nightGainsInForce(twilight, night, stops, 0.0f, 0.0f, 0.0f);
        const float n = nightGainInForce(twilight, night, stops);
        CHECK(g.night == n && g.stars == n && g.moonlight == n && g.moonDisc == 1.0f);
      }
    }
  }
  const float combos[][4] = { { 0, 4, -4, -2 }, { 4, 3, -6, 2 }, { 10, -10, 0, -8 }, { 0, 12, 12, 4 },
                              { 12, 4, 4, -16 }, { 2, -2, 8, 0 }, { 16, 16, -16, 16 } };
  for (float night : { 2e-6f, 2e-7f, 6e-8f }) {
    for (const auto& c : combos) {
      const NightGains day = nightGainsInForce(1.0f, night, c[0], c[1], c[2], c[3]);
      const float tolerance = c[0] + std::max(c[1], c[2]) > 12.0f ? 1e-2f : 1e-6f;
      CHECK(std::fabs(day.night - 1.0f) < tolerance && std::fabs(day.stars - 1.0f) < tolerance);
      CHECK(std::fabs(day.moonlight - 1.0f) < tolerance && std::fabs(day.moonDisc - 1.0f) < tolerance);
      const NightGains dark = nightGainsInForce(1e-14f, night, c[0], c[1], c[2], c[3]);
      const auto near = [](float a, float stops) {
        return std::fabs(a - std::exp2(stops)) < 1e-3f * std::exp2(stops);
      };
      const auto total = [](float n, float x) { return std::min(std::max(n + x, -16.0f), 16.0f); };
      CHECK(near(dark.night, c[0]) && near(dark.stars, total(c[0], c[1])));
      CHECK(near(dark.moonlight, total(c[0], c[2])) && near(dark.moonDisc, c[3]));
      // Each gain depends on its own settings only.
      const NightGains other = nightGainsInForce(1e-5f, night, c[0], c[1] + 3.0f, c[2], c[3] - 3.0f);
      const NightGains base = nightGainsInForce(1e-5f, night, c[0], c[1], c[2], c[3]);
      CHECK(other.night == base.night && other.moonlight == base.moonlight);
      const NightGains moved = nightGainsInForce(1e-5f, night, c[0], c[1], c[2] - 2.0f, c[3]);
      CHECK(moved.night == base.night && moved.stars == base.stars);
      // A total gain above 12 stops brings a full moon's night within a few stops of daylight, where the
      // sky may brighten by a fraction of a percent near sunset, as with Night Gain alone.
      const float rise = tolerance > 1e-6f ? 1e-2f : 1e-5f;
      for (float moonShare : { 0.0f, 0.5f, 0.97f }) {
        float previous = 1e30f;
        for (float h = 10.0f; h > -30.0f; h -= 0.01f) {
          const float twilight = h >= 0.0f ? 1.0f : std::pow(10.0f, 0.45f * h);
          const NightGains g = nightGainsInForce(twilight, night, c[0], c[1], c[2], c[3]);
          const float glow = night * (1.0f - moonShare);
          const float sky = twilight + glow * 0.8f * g.night + glow * 0.2f * g.stars + night * moonShare * g.moonlight;
          CHECK(sky <= previous * (1.0f + rise));
          previous = sky;
        }
      }
    }
  }
}

// The renderer's night: one frame under a game moon at full phase, the sun 40 degrees down (or up).
static FrameOutputs nightFrame(Settings s, float sunElevation = -40.0f) {
  s.unitsPerMeter = 1.0f;
  s.realMoonEnabled = false;
  s.moons[0].enabled = true;
  s.moons[0].elevation = 45.0f;
  s.moons[0].phase = 0.5f;
  s.sunElevation = sunElevation;
  ProbeGpu gpu;
  Renderer renderer;
  renderer.setSettings(s);
  const float view[16] = { 1, 0, 0, 0,  0, 1, 0, 0,  0, 0, 1, 0,  0, -2, 0, 1 };
  const float proj[16] = { 1, 0, 0, 0,  0, 1.777f, 0, 0,  0, 0, 1, 1,  0, 0, -0.1f, 0 };
  FrameInputs in;
  in.frameIndex = 1;
  in.deltaSeconds = 1.0f / 60.0f;
  in.cameraCut = true;
  in.camera = makeCamera(view, proj, view, proj, 0.0f, 0.0f, 64, 32, 0.1f, false);
  in.cameraPosition = Vector3(0.0f, 2.0f, 0.0f);
  in.cameraPositionGame = in.cameraPosition;
  in.cameraForward = Vector3(0.0f, 0.0f, 1.0f);
  std::memcpy(in.viewToWorld, &in.camera.viewToWorld, sizeof(in.viewToWorld));
  std::memcpy(in.projectionToView, &in.camera.projectionToView, sizeof(in.projectionToView));
  in.renderWidth = 64;
  in.renderHeight = 32;
  renderer.beginFrame(gpu, in);
  renderer.dispatchPostDepth(gpu, 0, 1e9f);
  return renderer.outputs();
}

// The first moon's light, physical (the pre-exposure divided out).
static Vector3 moonLight(const FrameOutputs& o) {
  const vec3 e = o.args.moons[0].illuminance;
  return Vector3(e.x, e.y, e.z) * (1.0f / o.args.apDebugRadianceScale);
}

// a == b x ratio, per channel, to float precision.
static bool sameLight(Vector3 a, Vector3 b, float ratio) {
  return std::fabs(a.x - b.x * ratio) <= 1e-5f * std::fabs(b.x * ratio)
      && std::fabs(a.y - b.y * ratio) <= 1e-5f * std::fabs(b.y * ratio)
      && std::fabs(a.z - b.z * ratio) <= 1e-5f * std::fabs(b.z * ratio);
}

// The night sky is lit by the reference sun: the default sun, whatever the sun's settings.
static void testMoonReferenceSun() {
  const Settings defaults;
  const FrameOutputs base = nightFrame(defaults);
  const Vector3 moon = moonLight(base);
  CHECK(base.args.moons[0].enabled > 0.5f && moon.y > 0.0f);
  // With the default settings the sun is the reference sun, so the moon gets the light it always had.
  const Vector3 sun = defaults.sunIlluminance * defaults.sunIntensity;
  const Vector3 sunNow = Vector3(base.args.sunIlluminance.x, base.args.sunIlluminance.y,
                                 base.args.sunIlluminance.z) * (1.0f / base.args.apDebugRadianceScale);
  CHECK(sameLight(sunNow, sun, 1.0f));
  // Sun Intensity and the sun's illuminance (a weather preset's sunlight) leave the moon alone.
  Settings s = defaults;
  s.sunIntensity *= 4.0f;
  CHECK(sameLight(moonLight(nightFrame(s)), moon, 1.0f));
  s = defaults;
  s.sunIlluminance = Vector3(30.0f, 25.0f, 20.0f);
  CHECK(sameLight(moonLight(nightFrame(s)), moon, 1.0f));
  s = defaults;
  s.sunIntensity *= 4.0f;
  CHECK(sameLight(moonLight(nightFrame(s, 30.0f)), moonLight(nightFrame(defaults, 30.0f)), 1.0f));
  // The rest of the night sky too: the star field, airglow, zodiacal light and the night glow's in-scatter,
  // physical, under 4x Sun Intensity and under a different sun.
  const auto physical = [](const FrameOutputs& o, vec3 v) {
    return Vector3(v.x, v.y, v.z) * (1.0f / o.args.apDebugRadianceScale);
  };
  const auto nightSky = [&](const FrameOutputs& o, Vector3& stars, Vector3& airglow, Vector3& zodiacal,
                            Vector3& inScatter) {
    stars = physical(o, o.args.nightSkyIlluminance * o.args.nightSkyGain);
    airglow = physical(o, o.args.airglowEmission);
    zodiacal = physical(o, o.args.nightSkyIlluminance * o.args.zodiacalLightScale);
    inScatter = physical(o, o.args.nightGlowInScatter);
  };
  Vector3 stars0, airglow0, zodiacal0, inScatter0;
  nightSky(base, stars0, airglow0, zodiacal0, inScatter0);
  CHECK((base.args.nightSkyFlags & 8u) != 0u && airglow0.y > 0.0f && zodiacal0.y > 0.0f && stars0.y > 0.0f);
  CHECK(sameLight(physical(base, base.args.nightSkyIlluminance), sun, 1.0f));
  for (int variant = 0; variant < 2; ++variant) {
    Settings t = defaults;
    if (variant == 0) {
      t.sunIntensity *= 4.0f;
    } else {
      t.sunIlluminance = Vector3(30.0f, 25.0f, 20.0f);
    }
    const FrameOutputs o = nightFrame(t);
    Vector3 stars, airglow, zodiacal, inScatter;
    nightSky(o, stars, airglow, zodiacal, inScatter);
    CHECK(sameLight(stars, stars0, 1.0f) && sameLight(airglow, airglow0, 1.0f));
    CHECK(sameLight(zodiacal, zodiacal0, 1.0f) && sameLight(inScatter, inScatter0, 1.0f));
    CHECK(o.nightGain == base.nightGain);
  }
}

// The night gains reach only their own lights, and nothing by day.
static void testNightBrightness() {
  const Settings defaults;
  const FrameOutputs base = nightFrame(defaults);
  const Vector3 moon = moonLight(base);
  CHECK(base.nightGain == 1.0f && base.starGain == 1.0f && base.moonlightGain == 1.0f && base.moonDiscGain == 1.0f);
  CHECK(base.args.nightSkyGain == 1.0f && base.args.moons[0].discGain == 1.0f);
  {
    // Star Gain: the star field only.
    Settings s = defaults;
    s.starGainStops = 3.0f;
    const FrameOutputs o = nightFrame(s);
    CHECK(sameLight(moonLight(o), moon, 1.0f));
    CHECK(std::fabs(o.args.nightSkyGain - 8.0f) < 1e-3f && o.starGain == o.args.nightSkyGain);
    CHECK(o.nightGain == 1.0f && o.moonlightGain == 1.0f && o.args.moons[0].discGain == 1.0f);
  }
  {
    // Moonlight Gain: the moon's light, not the stars; the pre-exposure follows the moonlit sky.
    Settings s = defaults;
    s.moonlightGainStops = 3.0f;
    const FrameOutputs o = nightFrame(s);
    CHECK(sameLight(moonLight(o), moon, std::exp2(3.0f)));
    CHECK(o.args.nightSkyGain == 1.0f && o.args.moons[0].discGain == 1.0f);
    CHECK(o.args.apDebugRadianceScale < base.args.apDebugRadianceScale);
  }
  {
    // Moon Disc Gain: the disc factor only; the light and the pre-exposure stay.
    Settings s = defaults;
    s.moonDiscGainStops = -2.0f;
    const FrameOutputs o = nightFrame(s);
    CHECK(sameLight(moonLight(o), moon, 1.0f));
    CHECK(std::fabs(o.args.moons[0].discGain - 0.25f) < 1e-5f && o.args.nightSkyGain == 1.0f);
    CHECK(o.args.apDebugRadianceScale == base.args.apDebugRadianceScale);
  }
  {
    // Night Gain with the others: each on top of it.
    Settings s = defaults;
    s.nightGainStops = 4.0f;
    s.starGainStops = 2.0f;
    s.moonlightGainStops = -3.0f;
    const FrameOutputs o = nightFrame(s);
    CHECK(std::fabs(o.nightGain - 16.0f) < 1e-2f && std::fabs(o.args.nightSkyGain - 64.0f) < 4e-2f);
    CHECK(std::fabs(o.moonlightGain - 2.0f) < 2e-3f);
    const Vector3 m = moonLight(o);
    CHECK(std::fabs(m.y - 2.0f * moon.y) < 2e-3f * moon.y);
  }
  {
    // Daylight: no gain at all, and the moon (and everything else) as with the defaults.
    Settings s = defaults;
    s.nightGainStops = 6.0f;
    s.starGainStops = 5.0f;
    s.moonlightGainStops = -5.0f;
    s.moonDiscGainStops = 4.0f;
    const FrameOutputs day = nightFrame(s, 30.0f);
    const FrameOutputs dayBase = nightFrame(defaults, 30.0f);
    CHECK(day.nightGain == 1.0f && day.starGain == 1.0f && day.moonlightGain == 1.0f && day.moonDiscGain == 1.0f);
    CHECK(day.args.nightSkyGain == 1.0f && day.args.moons[0].discGain == 1.0f);
    CHECK(sameLight(moonLight(day), moonLight(dayBase), 1.0f));
    CHECK(day.args.apDebugRadianceScale == 1.0f && dayBase.args.apDebugRadianceScale == 1.0f);
  }
}

static void testConfigFile(const char* path) {
  std::ifstream f(path);
  if (!f) {
    std::printf("could not open %s\n", path);
    ++g_failures;
    return;
  }
  std::stringstream ss;
  ss << f.rdbuf();
  Settings s;
  ExplicitSettings e;
  const size_t n = applyConfig(s, ss.str(), &e);
  migrateDeprecated(s, e, 0.0f);
  std::printf("%s: %zu NUMOS settings applied\n", path, n);
}

static void testWeather() {
  const Settings base;
  // The settings' own weather round-trips.
  Settings applied = base;
  applyWeather(weatherFromSettings(base), applied);
  CHECK(applied.cloudCoverageMean == base.cloudCoverageMean && applied.cloudDepthMeters == base.cloudDepthMeters);

  // Colour settings travel per channel: a tinted aerosol round-trips and blends channel by channel.
  {
    Settings dusty = base;
    dusty.aerosolTint = Vector3(1.0f, 0.8f, 0.5f);
    Settings back = base;
    applyWeather(weatherFromSettings(dusty), back);
    CHECK(back.aerosolTint.x == 1.0f && back.aerosolTint.y == 0.8f && back.aerosolTint.z == 0.5f);
    const WeatherSnapshot half = blendWeather(weatherFromSettings(base), weatherFromSettings(dusty), 0.5f);
    CHECK(std::fabs(half.aerosolTintB - 0.75f) < 1e-6f && half.airTintG == 1.0f);
  }

  WeatherSnapshot a = weatherPreset(WeatherPreset::Clear, base);
  WeatherSnapshot b = weatherPreset(WeatherPreset::Storm, base);
  CHECK(a.cloudCoverageMean == 0.0f && b.lightningStrikesPerMinute > 0.0f);
  const WeatherSnapshot mid0 = blendWeather(a, b, 0.0f);
  const WeatherSnapshot mid1 = blendWeather(a, b, 1.0f);
  CHECK(mid0.cloudDepthMeters == a.cloudDepthMeters && mid1.cloudDepthMeters == b.cloudDepthMeters);
  CHECK(std::fabs(blendWeather(a, b, 0.5f).cloudCoverageMean - 0.5f * b.cloudCoverageMean) < 1e-6f);

  // Wind direction goes the short way round 0/360.
  a.cloudWindDirection = 350.0f;
  b.cloudWindDirection = 10.0f;
  CHECK(std::fabs(blendWeather(a, b, 0.5f).cloudWindDirection - 0.0f) < 1e-3f
        || std::fabs(blendWeather(a, b, 0.5f).cloudWindDirection - 360.0f) < 1e-3f);

  // Fog visibility blends as extinction: none -> 300 m passes 600 m halfway, never a 150 m jump.
  a.fogVisibilityMeters = 0.0f;
  b.fogVisibilityMeters = 300.0f;
  CHECK(std::fabs(blendWeather(a, b, 0.5f).fogVisibilityMeters - 600.0f) < 1e-2f);
  CHECK(blendWeather(a, b, 0.0f).fogVisibilityMeters == 0.0f);

  // Layer 2 fades in where Altostratus puts it: on through the transition, coverage from 0, and the
  // sheet's own height and depth from the first frame (not sweeping down from the settings' deck).
  {
    const WeatherSnapshot fair = weatherPreset(WeatherPreset::Fair, base);
    const WeatherSnapshot deck = weatherPreset(WeatherPreset::Altostratus, base);
    CHECK(fair.cloudLayer2Enable == 0.0f && deck.cloudLayer2Enable == 1.0f && deck.cloudLayer2CoverageMean > 0.5f);
    const WeatherSnapshot q = blendWeather(fair, deck, 0.25f);
    CHECK(q.cloudLayer2Enable == 1.0f);
    CHECK(std::fabs(q.cloudLayer2CoverageMean - 0.25f * deck.cloudLayer2CoverageMean) < 1e-6f);
    CHECK(q.cloudLayer2BaseHeightMeters == deck.cloudLayer2BaseHeightMeters
          && q.cloudLayer2DepthMeters == deck.cloudLayer2DepthMeters);
    const WeatherSnapshot back = blendWeather(deck, fair, 0.75f);
    CHECK(back.cloudLayer2Enable == 1.0f && back.cloudLayer2BaseHeightMeters == deck.cloudLayer2BaseHeightMeters);
    CHECK(blendWeather(deck, fair, 1.0f).cloudLayer2Enable == 0.0f);
    Settings s = base;
    applyWeather(deck, s);
    CHECK(s.cloudLayer2Enable && s.cloudLayer2DepthMeters == deck.cloudLayer2DepthMeters);
  }

  // Cirrus fades in where its preset puts it, and is off by default and in every other preset.
  {
    CHECK(!Settings{}.cloudCirrusEnable);
    const WeatherSnapshot fair = weatherPreset(WeatherPreset::Fair, base);
    const WeatherSnapshot cirrus = weatherPreset(WeatherPreset::Cirrus, base);
    CHECK(fair.cloudCirrusEnable == 0.0f && cirrus.cloudCirrusEnable == 1.0f && cirrus.cloudCirrusCoverageMean > 0.0f);
    const WeatherSnapshot q = blendWeather(fair, cirrus, 0.25f);
    CHECK(q.cloudCirrusEnable == 1.0f);
    CHECK(std::fabs(q.cloudCirrusCoverageMean - 0.25f * cirrus.cloudCirrusCoverageMean) < 1e-6f);
    CHECK(q.cloudCirrusBaseHeightMeters == cirrus.cloudCirrusBaseHeightMeters
          && q.cloudCirrusOpticalDepth == cirrus.cloudCirrusOpticalDepth);
    const WeatherSnapshot back = blendWeather(cirrus, fair, 0.75f);
    CHECK(back.cloudCirrusEnable == 1.0f && back.cloudCirrusBaseHeightMeters == cirrus.cloudCirrusBaseHeightMeters);
    CHECK(blendWeather(cirrus, fair, 1.0f).cloudCirrusEnable == 0.0f);
    Settings s = base;
    applyWeather(cirrus, s);
    CHECK(s.cloudCirrusEnable && s.cloudCirrusCoverageMean == cirrus.cloudCirrusCoverageMean);
    Settings seeded;
    seeded.cloudCirrusEnable = true;
    seeded.cloudCirrusStreakDirection = 75.0f;
    SeedContents decoded;
    CHECK(decodeSeed(encodeSeed(seeded), decoded));
    CHECK(decoded.settings.cloudCirrusEnable && decoded.settings.cloudCirrusStreakDirection == 75.0f);
  }

  // Altocumulus likewise; no preset of the library has it.
  {
    CHECK(!Settings{}.cloudAltocumulusEnable);
    for (uint32_t i = 0; i < uint32_t(WeatherPreset::Count); ++i) {
      CHECK(weatherPreset(WeatherPreset(i), base).cloudAltocumulusEnable == 0.0f);
    }
    const WeatherSnapshot fair = weatherPreset(WeatherPreset::Fair, base);
    WeatherSnapshot broken = fair;
    broken.cloudAltocumulusEnable = 1.0f;
    broken.cloudAltocumulusCoverageMean = 0.6f;
    broken.cloudAltocumulusBaseHeightMeters = 4500.0f;
    broken.cloudAltocumulusOpticalDepth = 0.8f;
    const WeatherSnapshot q = blendWeather(fair, broken, 0.25f);
    CHECK(q.cloudAltocumulusEnable == 1.0f && std::fabs(q.cloudAltocumulusCoverageMean - 0.15f) < 1e-6f);
    CHECK(q.cloudAltocumulusBaseHeightMeters == 4500.0f && q.cloudAltocumulusOpticalDepth == 0.8f);
    const WeatherSnapshot back = blendWeather(broken, fair, 0.75f);
    CHECK(back.cloudAltocumulusEnable == 1.0f && back.cloudAltocumulusBaseHeightMeters == 4500.0f);
    CHECK(blendWeather(broken, fair, 1.0f).cloudAltocumulusEnable == 0.0f);
    Settings s = base;
    applyWeather(broken, s);
    CHECK(s.cloudAltocumulusEnable && s.cloudAltocumulusCoverageMean == 0.6f);
    Settings seeded;
    seeded.cloudAltocumulusEnable = true;
    seeded.cloudAltocumulusRippleDirection = 75.0f;
    SeedContents decoded;
    CHECK(decodeSeed(encodeSeed(seeded), decoded));
    CHECK(decoded.settings.cloudAltocumulusEnable && decoded.settings.cloudAltocumulusRippleDirection == 75.0f);
  }

  // Names round-trip, case-insensitively.
  for (uint32_t i = 0; i < uint32_t(WeatherPreset::Count); ++i) {
    WeatherPreset p;
    CHECK(weatherPresetFromName(weatherPresetName(WeatherPreset(i)), p) && p == WeatherPreset(i));
  }
  WeatherPreset p;
  CHECK(weatherPresetFromName("partlycloudy", p) && p == WeatherPreset::PartlyCloudy);
  CHECK(!weatherPresetFromName("hail", p));

  // The blender eases to the target and stays there.
  WeatherBlender blender(weatherPreset(WeatherPreset::Clear, base));
  blender.setTarget(weatherPreset(WeatherPreset::Overcast, base), 10.0f);
  blender.update(5.0f);
  CHECK(blender.transitioning());
  CHECK(std::fabs(blender.current().cloudCoverageMean - 0.5f * weatherPreset(WeatherPreset::Overcast, base).cloudCoverageMean) < 1e-5f);
  blender.update(6.0f);
  CHECK(!blender.transitioning());
  CHECK(blender.current().cloudCoverageMean == weatherPreset(WeatherPreset::Overcast, base).cloudCoverageMean);

  // Every field names a float Settings field or a colour component (the X-lists would not compile
  // otherwise) and is listed once: 36 scalars, then air, aerosol and fog tint RGB.
  size_t n = 0;
  const WeatherFieldInfo* f = weatherFields(n);
  CHECK(n == 45 && f[0].member == &WeatherSnapshot::cloudCoverageMean && f[44].member == &WeatherSnapshot::fogTintB);
}

// Seeds: a configuration, weather and simulation state survive the trip; damage is rejected.
// Settings::cloudRandomStart: a random place per renderer, the fixed start when switched off, a seed's place kept.
static void testCloudRandomStart() {
  auto frame = [](Renderer& r, CaptureGpu& gpu) {
    FrameInputs in;
    in.frameIndex = 1;
    in.deltaSeconds = 0.0f;  // no drift: only the start moves the clouds
    in.renderWidth = 64;
    in.renderHeight = 32;
    r.beginFrame(gpu, in);
  };
  auto atStart = [](const SimulationState& st) {
    return st.cloudAdvectOffset[0] == 0.0f && st.cloudAdvectOffset[1] == 0.0f &&
           st.cloudEvolutionOffset[0] == 0.0f && st.cloudEvolutionOffset[1] == 0.0f;
  };
  Settings s;
  CHECK(s.cloudRandomStart);
  Renderer a;
  Renderer b;
  CaptureGpu gpuA;
  CaptureGpu gpuB;
  a.setSettings(s);
  b.setSettings(s);
  frame(a, gpuA);
  frame(b, gpuB);
  const SimulationState sa = a.simulationState();
  CHECK(!atStart(sa));
  CHECK(sa.cloudAdvectOffset[0] != b.simulationState().cloudAdvectOffset[0]);
  CHECK(std::fabs(sa.cloudAdvectOffset[0]) <= 200.0f && std::fabs(sa.cloudEvolutionOffset[1]) <= 200.0f);
  frame(a, gpuA);
  CHECK(a.simulationState().cloudAdvectOffset[0] == sa.cloudAdvectOffset[0]);

  s.cloudRandomStart = false;
  a.setSettings(s);
  frame(a, gpuA);
  CHECK(atStart(a.simulationState()));
  Renderer fixed;
  CaptureGpu gpuF;
  fixed.setSettings(s);
  frame(fixed, gpuF);
  CHECK(atStart(fixed.simulationState()));

  s.cloudRandomStart = true;
  a.setSettings(s);
  frame(a, gpuA);
  CHECK(!atStart(a.simulationState()));

  Renderer seeded;
  CaptureGpu gpuS;
  seeded.setSettings(s);
  SimulationState st;
  st.cloudAdvectOffset[0] = 5.0f;
  st.cloudAdvectOffset[1] = 6.0f;
  seeded.setSimulationState(st);
  frame(seeded, gpuS);
  CHECK(seeded.simulationState().cloudAdvectOffset[0] == 5.0f && seeded.simulationState().cloudAdvectOffset[1] == 6.0f);
}

static void testSeed() {
  {
    std::unordered_set<uint32_t> hashes;
    for (const SettingInfo& info : settingInfos()) {
      uint32_t h = 2166136261u;
      for (char c : info.key) h = (h ^ uint8_t(c)) * 16777619u;
      CHECK(hashes.insert(h).second);
    }
  }
  Settings s;
  s.cloudCoverageMean = 0.71f;
  s.cloudLayer2Enable = true;
  s.rayleighScattering = Vector3(1.0f, 2.0f, 3.0f);
  s.moons[1].enabled = !s.moons[1].enabled;
  WeatherSnapshot w = weatherPreset(WeatherPreset::Storm, s);
  SimulationState sim;
  sim.cloudAdvectOffset[0] = 12.5f;
  sim.timeOfDayHours = 18.25f;
  sim.animationSeconds = 1234.5;
  const std::string seed = encodeSeed(s, &w, &sim);
  std::printf("  seed (%zu chars): %s\n", seed.size(), seed.c_str());
  SeedContents c;
  CHECK(decodeSeed(seed, c));
  CHECK(std::memcmp(&c.settings, &s, sizeof(Settings)) == 0 || writeConfig(c.settings) == writeConfig(s));
  CHECK(c.hasWeather && c.hasSimulation && c.unknownEntries == 0);
  CHECK(std::memcmp(&c.weather, &w, sizeof(w)) == 0);
  CHECK(c.simulation.cloudAdvectOffset[0] == 12.5f && c.simulation.timeOfDayHours == 18.25f
        && c.simulation.animationSeconds == 1234.5);
  // Defaults: a short seed, decoding to defaults.
  const std::string plain = encodeSeed(Settings{});
  CHECK(plain.size() < 24);
  CHECK(decodeSeed(plain, c) && !c.hasWeather && writeConfig(c.settings) == writeConfig(Settings{}));
  // One wrong character fails the checksum.
  std::string bad = seed;
  bad[bad.size() / 2] = bad[bad.size() / 2] == 'A' ? 'B' : 'A';
  std::string error;
  CHECK(!decodeSeed(bad, c, &error) && !error.empty());
  CHECK(!decodeSeed("hello", c));
  // The quality level belongs to the machine: a seed neither carries nor applies it.
  Settings low;
  low.qualityLevel = 2;
  CHECK(encodeSeed(low) == plain);
  CHECK(decodeSeed(encodeSeed(low), c) && c.settings.qualityLevel == 0);
}

int main(int argc, char** argv) {
  setLogCallback([](LogLevel, const char* m, void*) { std::printf("  log: %s\n", m); }, nullptr);
  std::printf("sizeof(numos::AtmosphereArgs) = %zu, settings = %zu\n", sizeof(AtmosphereArgs), settingInfos().size());
  testInfos();
  testRoundTrip();
  testParsing();
  testMigration();
  testPasses();
  testWeather();
  testSeed();
  testCloudRandomStart();
  testGpuLifetime();
  testHazeNoTlas();
  testHazeSunShadow();
  testHazeFarSunInterval();
  testHazeSkyCells();
  testHazeSkyCellFilter();
  testHazeSunMap();
  testHazeSunMapOriginMove();
  testHazeFogLightTable();
  testHazeCloudFogShortcut();
  testHazeSkyFogLut();
  testHazeRollNoise();
  testHazeLitMediumInterval();
  testApFarLutInterval();
  testHazeLocalShadow();
  testHazeNearFade();
  testHazePackedLayout();
  testFroxelGridOptions();
  testHazeSunLobe();
  testHazeOpenness();
  testHazeSkipEmptyInterior();
  testHazeHostFog();
  testHazeInteriorDimLamps();
  testCloudShadowSchedule();
  testHazeRollWind();
  testHazeRollOrigin();
  testHazeRollHold();
  testHazeVolumeSelection();
  testHazeVolumes();
  testHazeSpeedOptionsWithVolumes();
  testSkyLutsStayCached();
  testWeatherBlendBakes();
  testWorldScaleInvariance();
  testGroundField();
  testGroundLevel();
  testGroundReset();
  testGroundStandIn();
  testGroundWorld(std::getenv("NUMOS_GROUND_REPORT") != nullptr);
  testMarchRate();
  testBakeTurns();
  testBakeTurnsRenderer();
  testCloudClearSkip();
  testCloudScreenTiles();
  testCloudHalfMarch();
  testExponentialColumn();
  testNightGain();
  testNightGains();
  testMoonReferenceSun();
  testNightBrightness();
  if (argc > 1) {
    testConfigFile(argv[1]);
  }
  std::printf(g_failures ? "%d FAILURES\n" : "all tests passed\n", g_failures);
  return g_failures;
}