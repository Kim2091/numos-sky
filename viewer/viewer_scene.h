// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

// The viewer's test scenes (--scene NAME): a few rooms, walls and pillars made of axis-aligned boxes
// on the ground plane. The viewer's depth pass and composite intersect the boxes analytically, and
// the same boxes (and the ground) go into a bottom- and top-level acceleration structure that NUMOS
// traces as FrameInputs::opaqueTlas, so the haze's scene shadows have something to act on.

#pragma once

#include <string>
#include <vector>

#include <vulkan/vulkan.h>

#include "numos/math.h"

namespace numos::viewer {

struct SceneBox {
  Vector3 min, max;  // metres, Y up
  float albedo = 0.5f;
};

// The names --scene accepts, for messages.
const char* sceneNames();
// The boxes of the named scene; throws on an unknown name.
std::vector<SceneBox> sceneBoxes(const std::string& name);

// The device extensions and features a scene needs. supported() checks a physical device; chain()
// fills `features` for vkCreateDevice and returns the head of its pNext chain.
struct SceneDeviceFeatures {
  VkPhysicalDeviceBufferDeviceAddressFeatures address { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_BUFFER_DEVICE_ADDRESS_FEATURES };
  VkPhysicalDeviceAccelerationStructureFeaturesKHR accel { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR };
  VkPhysicalDeviceRayQueryFeaturesKHR rayQuery { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR };
  static const std::vector<const char*>& extensions();
  // Empty when the device has everything, else what it lacks.
  static std::string missing(VkPhysicalDevice pd);
  void* chain();
};

// The scene's triangles in one BLAS and one TLAS instance of it, built once.
class SceneAccel {
public:
  SceneAccel(VkPhysicalDevice pd, VkDevice device, VkQueue queue, uint32_t queueFamily,
             const std::vector<SceneBox>& boxes);
  ~SceneAccel();
  SceneAccel(const SceneAccel&) = delete;
  SceneAccel& operator=(const SceneAccel&) = delete;
  VkAccelerationStructureKHR tlas() const { return m_tlas; }

private:
  struct Buffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
  };
  Buffer createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible);
  void destroyBuffer(Buffer& b);

  VkPhysicalDevice m_pd;
  VkDevice m_device;
  Buffer m_blasBuffer, m_tlasBuffer;
  VkAccelerationStructureKHR m_blas = VK_NULL_HANDLE, m_tlas = VK_NULL_HANDLE;
  PFN_vkDestroyAccelerationStructureKHR m_destroy = nullptr;
};

} // namespace numos::viewer
