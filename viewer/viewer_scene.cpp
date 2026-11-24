// Copyright 2026 Kim2091 (Sparkles)
// SPDX-License-Identifier: Apache-2.0

#include "viewer_scene.h"

#include <cstring>
#include <functional>
#include <stdexcept>

namespace numos::viewer {

namespace {

void checkVk(VkResult r, const char* what) {
  if (r != VK_SUCCESS) {
    throw std::runtime_error(std::string(what) + " failed: " + std::to_string(int(r)));
  }
}

SceneBox box(float x0, float y0, float z0, float x1, float y1, float z1, float albedo) {
  SceneBox b;
  b.min = Vector3(x0, y0, z0);
  b.max = Vector3(x1, y1, z1);
  b.albedo = albedo;
  return b;
}

// A 6 x 3 m room around the origin (interior x and z in -3..3, y in 0..3) with 0.3 m walls and roof.
// The walls reach 0.1 m under the ground, so no ray slips under them. With a doorway, the +Z wall
// has a 1.2 x 2.2 m opening at x = 0.
void addRoom(std::vector<SceneBox>& out, bool doorway) {
  const float a = 0.5f;
  out.push_back(box(-3.3f, -0.1f, -3.3f, -3.0f, 3.3f, 3.3f, a));  // -X wall
  out.push_back(box(3.0f, -0.1f, -3.3f, 3.3f, 3.3f, 3.3f, a));    // +X wall
  out.push_back(box(-3.0f, -0.1f, -3.3f, 3.0f, 3.3f, -3.0f, a));  // -Z wall
  out.push_back(box(-3.3f, 3.0f, -3.3f, 3.3f, 3.3f, 3.3f, a));    // roof
  if (doorway) {
    out.push_back(box(-3.0f, -0.1f, 3.0f, -0.6f, 3.3f, 3.3f, a));
    out.push_back(box(0.6f, -0.1f, 3.0f, 3.0f, 3.3f, 3.3f, a));
    out.push_back(box(-0.6f, 2.2f, 3.0f, 0.6f, 3.3f, 3.3f, a));
  } else {
    out.push_back(box(-3.0f, -0.1f, 3.0f, 3.0f, 3.3f, 3.3f, a));
  }
}

} // namespace

const char* sceneNames() {
  return "room, doorway, pillars, window, farwall, branches";
}

std::vector<SceneBox> sceneBoxes(const std::string& name) {
  std::vector<SceneBox> out;
  if (name == "room" || name == "doorway") {
    addRoom(out, name == "doorway");
  } else if (name == "pillars") {
    // Ten 0.8 m pillars, 8 m tall, in a row across +Z at 25 m, with a 3.2 m gap on the view axis.
    for (int i = 0; i < 5; ++i) {
      const float x = 2.0f + 4.0f * float(i);
      out.push_back(box(x - 0.4f, -0.1f, 24.6f, x + 0.4f, 8.0f, 25.4f, 0.3f));
      out.push_back(box(-x - 0.4f, -0.1f, 24.6f, -x + 0.4f, 8.0f, 25.4f, 0.3f));
    }
  } else if (name == "window") {
    // A 60 m wide, 8 m tall wall across +Z at 15 m, with a 2 x 2 m window at x = 0, y = 3..5.
    const float a = 0.4f;
    out.push_back(box(-30.0f, -0.1f, 15.0f, -1.0f, 8.0f, 15.5f, a));
    out.push_back(box(1.0f, -0.1f, 15.0f, 30.0f, 8.0f, 15.5f, a));
    out.push_back(box(-1.0f, -0.1f, 15.0f, 1.0f, 3.0f, 15.5f, a));
    out.push_back(box(-1.0f, 5.0f, 15.0f, 1.0f, 8.0f, 15.5f, a));
  } else if (name == "farwall") {
    // An 800 m wide, 60 m tall wall across +Z at 300 m: a surface deep in fog that hides a low sun.
    out.push_back(box(-400.0f, -0.1f, 300.0f, 400.0f, 60.0f, 305.0f, 0.4f));
  } else if (name == "branches") {
    // A trunk at 12 m and thin crossing bars against the sky, from 6 cm to 20 cm thick.
    const float a = 0.25f;
    out.push_back(box(-0.25f, -0.1f, 11.75f, 0.25f, 9.0f, 12.25f, a));
    for (int i = 0; i < 6; ++i) {
      const float y = 5.0f + 0.7f * float(i);
      const float t = 0.06f + 0.028f * float(i);
      const float reach = 3.0f + 0.8f * float(i % 3);
      out.push_back(box(-reach, y, 12.0f - t * 0.5f, reach, y + t, 12.0f + t * 0.5f, a));
      out.push_back(box(-t * 0.5f - 1.5f + 0.6f * float(i), y - 1.2f, 12.0f - t * 0.5f,
                        t * 0.5f - 1.5f + 0.6f * float(i), y + 0.2f, 12.0f + t * 0.5f, a));
    }
  } else {
    throw std::runtime_error("unknown --scene " + name + " (" + sceneNames() + ")");
  }
  return out;
}

const std::vector<const char*>& SceneDeviceFeatures::extensions() {
  static const std::vector<const char*> list = {
    VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
    VK_KHR_RAY_QUERY_EXTENSION_NAME,
    VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
  };
  return list;
}

std::string SceneDeviceFeatures::missing(VkPhysicalDevice pd) {
  uint32_t count = 0;
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, nullptr);
  std::vector<VkExtensionProperties> props(count);
  vkEnumerateDeviceExtensionProperties(pd, nullptr, &count, props.data());
  std::string lacks;
  for (const char* e : extensions()) {
    bool found = false;
    for (const VkExtensionProperties& p : props) {
      found = found || std::strcmp(p.extensionName, e) == 0;
    }
    if (!found) {
      lacks += std::string(lacks.empty() ? "" : ", ") + e;
    }
  }
  SceneDeviceFeatures f;
  VkPhysicalDeviceFeatures2 f2 { VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2 };
  f2.pNext = f.chain();
  vkGetPhysicalDeviceFeatures2(pd, &f2);
  if (!f.address.bufferDeviceAddress) lacks += std::string(lacks.empty() ? "" : ", ") + "bufferDeviceAddress";
  if (!f.accel.accelerationStructure) lacks += std::string(lacks.empty() ? "" : ", ") + "accelerationStructure";
  if (!f.rayQuery.rayQuery) lacks += std::string(lacks.empty() ? "" : ", ") + "rayQuery";
  return lacks;
}

void* SceneDeviceFeatures::chain() {
  address.pNext = &accel;
  accel.pNext = &rayQuery;
  rayQuery.pNext = nullptr;
  return &address;
}

SceneAccel::Buffer SceneAccel::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, bool hostVisible) {
  Buffer b;
  VkBufferCreateInfo bci { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO };
  bci.size = size;
  bci.usage = usage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
  checkVk(vkCreateBuffer(m_device, &bci, nullptr, &b.buffer), "vkCreateBuffer");
  VkMemoryRequirements req;
  vkGetBufferMemoryRequirements(m_device, b.buffer, &req);
  VkPhysicalDeviceMemoryProperties mp;
  vkGetPhysicalDeviceMemoryProperties(m_pd, &mp);
  const VkMemoryPropertyFlags want = hostVisible
    ? VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT
    : VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
  uint32_t type = ~0u;
  for (uint32_t i = 0; i < mp.memoryTypeCount && type == ~0u; ++i) {
    if ((req.memoryTypeBits & (1u << i)) && (mp.memoryTypes[i].propertyFlags & want) == want) {
      type = i;
    }
  }
  if (type == ~0u) {
    throw std::runtime_error("no memory type for a scene buffer");
  }
  VkMemoryAllocateFlagsInfo flags { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO };
  flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
  VkMemoryAllocateInfo mai { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO };
  mai.pNext = &flags;
  mai.allocationSize = req.size;
  mai.memoryTypeIndex = type;
  checkVk(vkAllocateMemory(m_device, &mai, nullptr, &b.memory), "vkAllocateMemory");
  checkVk(vkBindBufferMemory(m_device, b.buffer, b.memory, 0), "vkBindBufferMemory");
  VkBufferDeviceAddressInfo ai { VK_STRUCTURE_TYPE_BUFFER_DEVICE_ADDRESS_INFO };
  ai.buffer = b.buffer;
  b.address = vkGetBufferDeviceAddress(m_device, &ai);
  return b;
}

void SceneAccel::destroyBuffer(Buffer& b) {
  if (b.buffer) vkDestroyBuffer(m_device, b.buffer, nullptr);
  if (b.memory) vkFreeMemory(m_device, b.memory, nullptr);
  b = Buffer();
}

SceneAccel::SceneAccel(VkPhysicalDevice pd, VkDevice device, VkQueue queue, uint32_t queueFamily,
                       const std::vector<SceneBox>& boxes)
  : m_pd(pd), m_device(device) {
  auto load = [&](const char* name) {
    PFN_vkVoidFunction f = vkGetDeviceProcAddr(device, name);
    if (!f) throw std::runtime_error(std::string("missing ") + name);
    return f;
  };
  auto create = reinterpret_cast<PFN_vkCreateAccelerationStructureKHR>(load("vkCreateAccelerationStructureKHR"));
  auto sizes = reinterpret_cast<PFN_vkGetAccelerationStructureBuildSizesKHR>(load("vkGetAccelerationStructureBuildSizesKHR"));
  auto build = reinterpret_cast<PFN_vkCmdBuildAccelerationStructuresKHR>(load("vkCmdBuildAccelerationStructuresKHR"));
  auto address = reinterpret_cast<PFN_vkGetAccelerationStructureDeviceAddressKHR>(load("vkGetAccelerationStructureDeviceAddressKHR"));
  m_destroy = reinterpret_cast<PFN_vkDestroyAccelerationStructureKHR>(load("vkDestroyAccelerationStructureKHR"));

  // Twelve triangles per box and two for a 10 km ground square at y = 0.
  std::vector<float> vertices;
  auto quad = [&](const Vector3& a, const Vector3& b, const Vector3& c, const Vector3& d) {
    for (const Vector3* v : { &a, &b, &c, &a, &c, &d }) {
      vertices.insert(vertices.end(), { v->x, v->y, v->z });
    }
  };
  for (const SceneBox& bx : boxes) {
    const Vector3 lo = bx.min, hi = bx.max;
    const Vector3 p[8] = {
      { lo.x, lo.y, lo.z }, { hi.x, lo.y, lo.z }, { hi.x, hi.y, lo.z }, { lo.x, hi.y, lo.z },
      { lo.x, lo.y, hi.z }, { hi.x, lo.y, hi.z }, { hi.x, hi.y, hi.z }, { lo.x, hi.y, hi.z },
    };
    quad(p[0], p[1], p[2], p[3]);
    quad(p[5], p[4], p[7], p[6]);
    quad(p[4], p[0], p[3], p[7]);
    quad(p[1], p[5], p[6], p[2]);
    quad(p[3], p[2], p[6], p[7]);
    quad(p[4], p[5], p[1], p[0]);
  }
  const float g = 5000.0f;
  quad({ -g, 0.0f, -g }, { g, 0.0f, -g }, { g, 0.0f, g }, { -g, 0.0f, g });
  const uint32_t triangles = uint32_t(vertices.size() / 9);

  Buffer vb = createBuffer(vertices.size() * sizeof(float),
                           VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true);
  {
    void* mapped;
    checkVk(vkMapMemory(device, vb.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
    std::memcpy(mapped, vertices.data(), vertices.size() * sizeof(float));
    vkUnmapMemory(device, vb.memory);
  }

  VkCommandPoolCreateInfo cpi { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO };
  cpi.queueFamilyIndex = queueFamily;
  VkCommandPool pool;
  checkVk(vkCreateCommandPool(device, &cpi, nullptr, &pool), "vkCreateCommandPool");
  auto submit = [&](const std::function<void(VkCommandBuffer)>& record) {
    VkCommandBufferAllocateInfo cai { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO };
    cai.commandPool = pool;
    cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cai.commandBufferCount = 1;
    VkCommandBuffer cmd;
    checkVk(vkAllocateCommandBuffers(device, &cai, &cmd), "vkAllocateCommandBuffers");
    VkCommandBufferBeginInfo bi { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO };
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    checkVk(vkBeginCommandBuffer(cmd, &bi), "vkBeginCommandBuffer");
    record(cmd);
    checkVk(vkEndCommandBuffer(cmd), "vkEndCommandBuffer");
    VkSubmitInfo si { VK_STRUCTURE_TYPE_SUBMIT_INFO };
    si.commandBufferCount = 1;
    si.pCommandBuffers = &cmd;
    checkVk(vkQueueSubmit(queue, 1, &si, VK_NULL_HANDLE), "vkQueueSubmit");
    checkVk(vkQueueWaitIdle(queue), "vkQueueWaitIdle");
    vkFreeCommandBuffers(device, pool, 1, &cmd);
  };

  // Builds one acceleration structure of `type` from `geometry` into `storage` and returns it.
  auto buildOne = [&](VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geometry,
                      uint32_t primitives, Buffer& storage) {
    VkAccelerationStructureBuildGeometryInfoKHR info { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_GEOMETRY_INFO_KHR };
    info.type = type;
    info.flags = VK_BUILD_ACCELERATION_STRUCTURE_PREFER_FAST_TRACE_BIT_KHR;
    info.mode = VK_BUILD_ACCELERATION_STRUCTURE_MODE_BUILD_KHR;
    info.geometryCount = 1;
    info.pGeometries = &geometry;
    VkAccelerationStructureBuildSizesInfoKHR size { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_BUILD_SIZES_INFO_KHR };
    sizes(device, VK_ACCELERATION_STRUCTURE_BUILD_TYPE_DEVICE_KHR, &info, &primitives, &size);
    storage = createBuffer(size.accelerationStructureSize, VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_STORAGE_BIT_KHR, false);
    VkAccelerationStructureCreateInfoKHR aci { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_CREATE_INFO_KHR };
    aci.buffer = storage.buffer;
    aci.size = size.accelerationStructureSize;
    aci.type = type;
    VkAccelerationStructureKHR as;
    checkVk(create(device, &aci, nullptr, &as), "vkCreateAccelerationStructureKHR");
    // Scratch addresses must meet the device's alignment; 256 bytes covers every known device.
    Buffer scratch = createBuffer(size.buildScratchSize + 256, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, false);
    info.dstAccelerationStructure = as;
    info.scratchData.deviceAddress = (scratch.address + 255) & ~VkDeviceAddress(255);
    VkAccelerationStructureBuildRangeInfoKHR range {};
    range.primitiveCount = primitives;
    const VkAccelerationStructureBuildRangeInfoKHR* ranges = &range;
    submit([&](VkCommandBuffer cmd) { build(cmd, 1, &info, &ranges); });
    destroyBuffer(scratch);
    return as;
  };

  VkAccelerationStructureGeometryKHR tri { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
  tri.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
  tri.flags = VK_GEOMETRY_OPAQUE_BIT_KHR;
  tri.geometry.triangles.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
  tri.geometry.triangles.vertexFormat = VK_FORMAT_R32G32B32_SFLOAT;
  tri.geometry.triangles.vertexData.deviceAddress = vb.address;
  tri.geometry.triangles.vertexStride = 3 * sizeof(float);
  tri.geometry.triangles.maxVertex = triangles * 3 - 1;
  tri.geometry.triangles.indexType = VK_INDEX_TYPE_NONE_KHR;
  m_blas = buildOne(VK_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL_KHR, tri, triangles, m_blasBuffer);
  destroyBuffer(vb);

  VkAccelerationStructureDeviceAddressInfoKHR dai { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_DEVICE_ADDRESS_INFO_KHR };
  dai.accelerationStructure = m_blas;
  VkAccelerationStructureInstanceKHR instance {};
  instance.transform.matrix[0][0] = instance.transform.matrix[1][1] = instance.transform.matrix[2][2] = 1.0f;
  instance.mask = 0xFF;
  instance.flags = VK_GEOMETRY_INSTANCE_TRIANGLE_FACING_CULL_DISABLE_BIT_KHR | VK_GEOMETRY_INSTANCE_FORCE_OPAQUE_BIT_KHR;
  instance.accelerationStructureReference = address(device, &dai);
  Buffer ib = createBuffer(sizeof(instance), VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR, true);
  {
    void* mapped;
    checkVk(vkMapMemory(device, ib.memory, 0, VK_WHOLE_SIZE, 0, &mapped), "vkMapMemory");
    std::memcpy(mapped, &instance, sizeof(instance));
    vkUnmapMemory(device, ib.memory);
  }
  VkAccelerationStructureGeometryKHR inst { VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR };
  inst.geometryType = VK_GEOMETRY_TYPE_INSTANCES_KHR;
  inst.geometry.instances.sType = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_INSTANCES_DATA_KHR;
  inst.geometry.instances.data.deviceAddress = ib.address;
  m_tlas = buildOne(VK_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL_KHR, inst, 1, m_tlasBuffer);
  destroyBuffer(ib);
  vkDestroyCommandPool(device, pool, nullptr);
}

SceneAccel::~SceneAccel() {
  if (m_tlas) m_destroy(m_device, m_tlas, nullptr);
  if (m_blas) m_destroy(m_device, m_blas, nullptr);
  destroyBuffer(m_tlasBuffer);
  destroyBuffer(m_blasBuffer);
}

} // namespace numos::viewer
