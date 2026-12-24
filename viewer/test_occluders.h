// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// numos_viewer --occluders: a fixed test scene in a ray tracing acceleration structure, passed to NUMOS as
// FrameInputs::opaqueTlas, so the headless viewer runs the traced near-field passes (Scene Shadows, Local Light
// Shadows: the froxel lighting pass, its filter and the lit medium's visibility reads) that a host's TLAS turns on.
// The scene is not drawn: the viewer's depth still sees only the ground plane. It is meant for A/B checks of
// the traced passes, not for pictures of the scene itself.
//
// The scene (metres, Y up, around the camera's start at the origin): a slatted roof 10 m up over a 40 m square
// (beams 1.5 m wide every 4 m along x), so the air under it sees the sun and the sky through gaps, and a ring of
// 24 pillars, 1.5 m wide and 15 m tall, 25 m out, on a ground slab at y = 0 (the plane the viewer draws).
// --occluders-town adds, from 40 m out to 600 m: blocks of buildings 5-30 m tall on a 24 m street grid, street
// poles 0.15 m and 0.3 m wide and 6 m tall every 6 m, and railings (0.05 m bars) along them: thin occluders for
// the haze sun shadow map's texel-size checks, and enough geometry for ray costs.

#pragma once

#include <vulkan/vulkan.h>

#include <vector>

namespace numos::viewer {

// The device extensions --occluders needs (acceleration structures and ray queries).
const std::vector<const char*>& testOccluderExtensions();
// Whether the physical device has them.
bool testOccludersSupported(VkPhysicalDevice pd);

struct TestOccluders {
  VkAccelerationStructureKHR blas = VK_NULL_HANDLE;
  VkAccelerationStructureKHR tlas = VK_NULL_HANDLE;
  std::vector<VkBuffer> buffers;
  std::vector<VkDeviceMemory> memories;
};

// Builds the scene and waits for the build. The device must have been created with testOccluderExtensions()
// and the bufferDeviceAddress, accelerationStructure and rayQuery features.
// town: add the --occluders-town blocks (sceneBoxes in test_occluders.cpp).
TestOccluders buildTestOccluders(VkPhysicalDevice pd, VkDevice device, VkQueue queue, VkCommandPool pool,
                                 bool town = false);
void destroyTestOccluders(VkDevice device, TestOccluders& o);

}  // namespace numos::viewer
