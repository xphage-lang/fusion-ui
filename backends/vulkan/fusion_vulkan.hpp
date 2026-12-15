// fusion_vulkan.hpp -- Fusion UI Vulkan presentation backend.
//
// One header, no link-time Vulkan dependency: libvulkan is
// dlopen()ed and every entry point resolved at runtime, so a
// device/host without Vulkan (or without a swapchain-capable
// queue) fails LOUDLY with a named error and the shell falls
// back to GLES3 instead of crashing at load time. This is the
// same display list (docs/dl-spec.md v2, kinds 0..6) the GLES3
// shell consumes, drawn with the embedded SPIR-V in
// fusion_dl_spirv.h (shaders/fusion_dl.{vert,frag}).
//
// Two presentation modes share pipeline/descriptors/vertex
// format: swapchain (Android VK_KHR_android_surface, desktop
// Linux VK_KHR_xlib_surface; any VkSurfaceKHR works) and
// offscreen image + readback (host exact-pixel test,
// tests/vulkan/). Proof honesty: this code is compile-verified
// for Android arm64/armv7/x86_64 and host-tested offscreen
// when an ICD exists; on-device Android swapchain presentation
// is NOT claimed until a phone runs it. Desktop presentation
// proof levels live in backends/desktop/README.md.
#pragma once

#include <dlfcn.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#ifndef VK_NO_PROTOTYPES
#define VK_NO_PROTOTYPES
#endif
#include <vulkan/vulkan.h>

#include "fusion_dl_spirv.h"

namespace fusion_vk {

// Vertex: byte-identical to the GLES shell GpuVert (32 floats).
struct Vertex {
    float x, y;
    float r, g, b, a;
    float r2, g2, b2, a2;
    float rx, ry, rw, rh;
    float radius, kind, seed, pad;
    float cx, cy, cw, ch;
    float ma, mb, mc, md, mtx, mty;
    float u0, v0, u1, v1;
};
static_assert(sizeof(Vertex) == 32 * sizeof(float), "DL vertex layout");

struct PushConstants {
    float res_x, res_y, scale, offset_y, logical_h, pad;
};

struct Segment {
    uint32_t first_vertex;
    uint32_t vertex_count;
    VkDescriptorSet set; // atlas/image/text for this segment
};

enum class PresentResult { kOk, kRecreate, kError };

struct Texture {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE;
    uint32_t w = 0, h = 0;
    VkFormat format = VK_FORMAT_UNDEFINED;
    bool valid() const { return image != VK_NULL_HANDLE; }
};

typedef void (*LogFn)(const char *msg);

class Renderer {
  public:
    LogFn log_fn = nullptr;
    std::string last_error;
    std::string device_name;

    ~Renderer() { shutdown(); }

    // ---- lifecycle -------------------------------------------------
    // instance_extensions: e.g. VK_KHR_surface +
    // VK_KHR_android_surface on Android; empty for offscreen.
    bool init_instance(const std::vector<const char *> &instance_extensions) {
        if (!load_library()) return false;
        VkApplicationInfo app{};
        app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
        app.pApplicationName = "Fusion UI";
        app.applicationVersion = VK_MAKE_VERSION(0, 1, 0);
        app.pEngineName = "Fusion";
        app.apiVersion = VK_API_VERSION_1_0;
        VkInstanceCreateInfo ci{};
        ci.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
        ci.pApplicationInfo = &app;
        ci.enabledExtensionCount = (uint32_t)instance_extensions.size();
        ci.ppEnabledExtensionNames = instance_extensions.data();
        VkResult r = vkCreateInstance_(&ci, nullptr, &instance_);
        if (r != VK_SUCCESS) return fail("vkCreateInstance", r);
        if (!load_instance_fns()) return false;
        log("instance created");
        return true;
    }

    // Pick a physical device + graphics queue. With a surface,
    // the queue must present to it and the device must expose
    // VK_KHR_swapchain; without one (offscreen) graphics only.
    bool init_device(VkSurfaceKHR surface) {
        uint32_t count = 0;
        VkResult r = vkEnumeratePhysicalDevices_(instance_, &count, nullptr);
        if (r != VK_SUCCESS) return fail("vkEnumeratePhysicalDevices", r);
        if (count == 0)
            return fail_msg("no Vulkan physical device (no ICD/driver)");
        std::vector<VkPhysicalDevice> devs(count);
        vkEnumeratePhysicalDevices_(instance_, &count, devs.data());
        int best_score = -1;
        for (VkPhysicalDevice pd : devs) {
            VkPhysicalDeviceProperties props{};
            vkGetPhysicalDeviceProperties_(pd, &props);
            uint32_t qn = 0;
            vkGetPhysicalDeviceQueueFamilyProperties_(pd, &qn, nullptr);
            std::vector<VkQueueFamilyProperties> qf(qn);
            vkGetPhysicalDeviceQueueFamilyProperties_(pd, &qn, qf.data());
            for (uint32_t qi = 0; qi < qn; qi++) {
                if (!(qf[qi].queueFlags & VK_QUEUE_GRAPHICS_BIT)) continue;
                if (surface != VK_NULL_HANDLE) {
                    VkBool32 present = VK_FALSE;
                    vkGetPhysicalDeviceSurfaceSupportKHR_(pd, qi, surface,
                                                          &present);
                    if (!present) continue;
                    if (!device_has_extension(pd, VK_KHR_SWAPCHAIN_EXTENSION_NAME))
                        continue;
                }
                int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 3
                          : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU ? 2
                          : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU ? 1 : 0;
                if (score > best_score) {
                    best_score = score;
                    physical_ = pd;
                    queue_family_ = qi;
                    device_name = props.deviceName;
                }
                break;
            }
        }
        if (physical_ == VK_NULL_HANDLE)
            return fail_msg(surface != VK_NULL_HANDLE
                ? "no graphics+present queue with VK_KHR_swapchain"
                : "no graphics queue on any Vulkan device");
        float prio = 1.0f;
        VkDeviceQueueCreateInfo qci{};
        qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        qci.queueFamilyIndex = queue_family_;
        qci.queueCount = 1;
        qci.pQueuePriorities = &prio;
        const char *exts[] = {VK_KHR_SWAPCHAIN_EXTENSION_NAME};
        VkDeviceCreateInfo dci{};
        dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
        dci.queueCreateInfoCount = 1;
        dci.pQueueCreateInfos = &qci;
        if (surface != VK_NULL_HANDLE) {
            dci.enabledExtensionCount = 1;
            dci.ppEnabledExtensionNames = exts;
        }
        r = vkCreateDevice_(physical_, &dci, nullptr, &device_);
        if (r != VK_SUCCESS) return fail("vkCreateDevice", r);
        if (!load_device_fns()) return false;
        vkGetDeviceQueue_(device_, queue_family_, 0, &queue_);
        vkGetPhysicalDeviceMemoryProperties_(physical_, &mem_props_);
        if (!create_shared_objects()) return false;
        log(("device: " + device_name).c_str());
        return true;
    }

    // ---- swapchain -------------------------------------------------
    bool create_swapchain(VkSurfaceKHR surface, uint32_t w, uint32_t h) {
        surface_ = surface;
        return build_swapchain(w, h);
    }
    bool recreate_swapchain(uint32_t w, uint32_t h) {
        if (surface_ == VK_NULL_HANDLE) return fail_msg("recreate: no surface");
        vkDeviceWaitIdle_(device_);
        return build_swapchain(w, h);
    }
    uint32_t swapchain_width() const { return swap_extent_.width; }
    uint32_t swapchain_height() const { return swap_extent_.height; }
    VkFormat swapchain_format() const { return swap_format_; }

    // Draw one DL frame to the swapchain and present it.
    // kRecreate: caller recreates (resize/out-of-date) and
    // retries next frame; never a silent black frame.
    PresentResult present_frame(const Vertex *verts, uint32_t vert_count,
                                const std::vector<Segment> &segments,
                                const PushConstants &push,
                                float clear_r, float clear_g, float clear_b) {
        if (swapchain_ == VK_NULL_HANDLE) {
            fail_msg("present: no swapchain");
            return PresentResult::kError;
        }
        FrameSlot &slot = slots_[frame_index_ % kFramesInFlight];
        vkWaitForFences_(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX);
        uint32_t image_index = 0;
        VkResult r = vkAcquireNextImageKHR_(device_, swapchain_, UINT64_MAX,
                                            slot.image_available,
                                            VK_NULL_HANDLE, &image_index);
        if (r == VK_ERROR_OUT_OF_DATE_KHR) return PresentResult::kRecreate;
        if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR) {
            fail("vkAcquireNextImageKHR", r);
            return PresentResult::kError;
        }
        if (!record(slot, swap_views_[image_index], swap_format_,
                    VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, swap_extent_,
                    verts, vert_count, segments, push,
                    clear_r, clear_g, clear_b))
            return PresentResult::kError;
        vkResetFences_(device_, 1, &slot.fence);
        VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.waitSemaphoreCount = 1;
        si.pWaitSemaphores = &slot.image_available;
        si.pWaitDstStageMask = &wait_stage;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        si.signalSemaphoreCount = 1;
        si.pSignalSemaphores = &slot.render_finished;
        r = vkQueueSubmit_(queue_, 1, &si, slot.fence);
        if (r != VK_SUCCESS) { fail("vkQueueSubmit", r); return PresentResult::kError; }
        VkPresentInfoKHR pi{};
        pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
        pi.waitSemaphoreCount = 1;
        pi.pWaitSemaphores = &slot.render_finished;
        pi.swapchainCount = 1;
        pi.pSwapchains = &swapchain_;
        pi.pImageIndices = &image_index;
        r = vkQueuePresentKHR_(queue_, &pi);
        frame_index_++;
        if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_SUBOPTIMAL_KHR)
            return PresentResult::kRecreate;
        if (r != VK_SUCCESS) { fail("vkQueuePresentKHR", r); return PresentResult::kError; }
        return PresentResult::kOk;
    }

    // ---- offscreen (host test / screenshot) ------------------------
    bool create_offscreen(uint32_t w, uint32_t h, VkFormat format) {
        destroy_offscreen();
        offscreen_ = create_image(w, h, format,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!offscreen_.valid()) return false;
        offscreen_extent_ = {w, h};
        return true;
    }
    bool render_offscreen(const Vertex *verts, uint32_t vert_count,
                          const std::vector<Segment> &segments,
                          const PushConstants &push,
                          float clear_r, float clear_g, float clear_b) {
        if (!offscreen_.valid()) return fail_msg("offscreen: no target");
        FrameSlot &slot = slots_[0];
        vkWaitForFences_(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX);
        if (!record(slot, offscreen_.view, offscreen_.format,
                    VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, offscreen_extent_,
                    verts, vert_count, segments, push,
                    clear_r, clear_g, clear_b))
            return false;
        vkResetFences_(device_, 1, &slot.fence);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &slot.cmd;
        VkResult r = vkQueueSubmit_(queue_, 1, &si, slot.fence);
        if (r != VK_SUCCESS) return fail("vkQueueSubmit(offscreen)", r);
        vkWaitForFences_(device_, 1, &slot.fence, VK_TRUE, UINT64_MAX);
        return true;
    }
    // RGBA8 readback of the offscreen target (format must be
    // VK_FORMAT_R8G8B8A8_UNORM or _SRGB with same byte order).
    bool readback_offscreen(std::vector<uint8_t> *rgba) {
        uint32_t w = offscreen_extent_.width, h = offscreen_extent_.height;
        VkDeviceSize bytes = (VkDeviceSize)w * h * 4;
        VkBuffer buf; VkDeviceMemory mem;
        if (!create_buffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, &buf, &mem))
            return false;
        VkCommandBuffer cmd = begin_one_time();
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageExtent = {w, h, 1};
        vkCmdCopyImageToBuffer_(cmd, offscreen_.image,
            VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &region);
        end_one_time(cmd);
        void *ptr = nullptr;
        vkMapMemory_(device_, mem, 0, bytes, 0, &ptr);
        rgba->assign((uint8_t *)ptr, (uint8_t *)ptr + bytes);
        vkUnmapMemory_(device_, mem);
        vkDestroyBuffer_(device_, buf, nullptr);
        vkFreeMemory_(device_, mem, nullptr);
        return true;
    }

    // ---- textures + descriptors ------------------------------------
    // format: VK_FORMAT_R8_UNORM (SDF atlas) or
    // VK_FORMAT_R8G8B8A8_UNORM (image / shaped-text atlas).
    // bytes tightly packed, row 0 = top (matches GLES upload).
    bool upload_texture(Texture *tex, uint32_t w, uint32_t h,
                        VkFormat format, const uint8_t *bytes) {
        destroy_texture(tex);
        *tex = create_image(w, h, format,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
        if (!tex->valid()) return false;
        return write_image_region(*tex, 0, 0, w, h, bytes,
                                  VK_IMAGE_LAYOUT_UNDEFINED);
    }
    bool upload_texture_region(Texture &tex, uint32_t x, uint32_t y,
                               uint32_t w, uint32_t h,
                               const uint8_t *bytes) {
        if (!tex.valid()) return fail_msg("upload region: no texture");
        return write_image_region(tex, x, y, w, h, bytes,
                                  VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    }
    void destroy_texture(Texture *tex) {
        if (device_ == VK_NULL_HANDLE || !tex->valid()) { *tex = Texture{}; return; }
        vkDeviceWaitIdle_(device_);
        vkDestroyImageView_(device_, tex->view, nullptr);
        vkDestroyImage_(device_, tex->image, nullptr);
        vkFreeMemory_(device_, tex->memory, nullptr);
        *tex = Texture{};
    }
    // Descriptor set for one (atlas, image, text) triple,
    // cached; any texture may be the 1x1 dummy via dummy().
    VkDescriptorSet descriptor_set(const Texture &atlas,
                                   const Texture &image,
                                   const Texture &text) {
        char key[96];
        snprintf(key, sizeof(key), "%p/%p/%p", (void *)atlas.view,
                 (void *)image.view, (void *)text.view);
        auto it = set_cache_.find(key);
        if (it != set_cache_.end()) return it->second;
        VkDescriptorSet set = VK_NULL_HANDLE;
        VkDescriptorSetAllocateInfo ai{};
        ai.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        ai.descriptorPool = desc_pool_;
        ai.descriptorSetCount = 1;
        ai.pSetLayouts = &desc_layout_;
        if (vkAllocateDescriptorSets_(device_, &ai, &set) != VK_SUCCESS) {
            fail_msg("vkAllocateDescriptorSets failed (pool exhausted?)");
            return VK_NULL_HANDLE;
        }
        const Texture *texs[3] = {&atlas, &image, &text};
        VkDescriptorImageInfo infos[3]{};
        VkWriteDescriptorSet writes[3]{};
        for (int i = 0; i < 3; i++) {
            infos[i].sampler = sampler_;
            infos[i].imageView = texs[i]->view;
            infos[i].imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
            writes[i].sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
            writes[i].dstSet = set;
            writes[i].dstBinding = (uint32_t)i;
            writes[i].descriptorCount = 1;
            writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            writes[i].pImageInfo = &infos[i];
        }
        vkUpdateDescriptorSets_(device_, 3, writes, 0, nullptr);
        set_cache_[key] = set;
        return set;
    }
    const Texture &dummy() {
        if (!dummy_.valid()) {
            const uint8_t px[4] = {255, 255, 255, 255};
            upload_texture(&dummy_, 1, 1, VK_FORMAT_R8G8B8A8_UNORM, px);
        }
        return dummy_;
    }
    void invalidate_descriptor_cache() {
        // Call after destroying a texture whose view was in a
        // cached set; sets are recycled by resetting the pool
        // only when the device is idle (surface teardown).
        if (device_ != VK_NULL_HANDLE && desc_pool_ != VK_NULL_HANDLE)
            for (auto &kv : set_cache_)
                vkFreeDescriptorSets_(device_, desc_pool_, 1, &kv.second);
        set_cache_.clear();
    }

    void shutdown() {
        if (device_ != VK_NULL_HANDLE) {
            vkDeviceWaitIdle_(device_);
            destroy_swapchain_objects();
            destroy_offscreen();
            destroy_texture(&dummy_);
            for (auto &slot : slots_) {
                if (slot.vbo) vkDestroyBuffer_(device_, slot.vbo, nullptr);
                if (slot.vbo_mem) vkFreeMemory_(device_, slot.vbo_mem, nullptr);
                if (slot.fence) vkDestroyFence_(device_, slot.fence, nullptr);
                if (slot.image_available)
                    vkDestroySemaphore_(device_, slot.image_available, nullptr);
                if (slot.render_finished)
                    vkDestroySemaphore_(device_, slot.render_finished, nullptr);
            }
            slots_.clear();
            for (auto &kv : pipelines_) {
                vkDestroyPipeline_(device_, kv.second.pipeline, nullptr);
                vkDestroyRenderPass_(device_, kv.second.render_pass, nullptr);
            }
            pipelines_.clear();
            set_cache_.clear(); /* sets die with the pool */
            if (desc_pool_) vkDestroyDescriptorPool_(device_, desc_pool_, nullptr);
            if (desc_layout_) vkDestroyDescriptorSetLayout_(device_, desc_layout_, nullptr);
            if (pipeline_layout_) vkDestroyPipelineLayout_(device_, pipeline_layout_, nullptr);
            if (sampler_) vkDestroySampler_(device_, sampler_, nullptr);
            if (cmd_pool_) vkDestroyCommandPool_(device_, cmd_pool_, nullptr);
            vkDestroyDevice_(device_, nullptr);
            device_ = VK_NULL_HANDLE;
        }
        if (surface_ != VK_NULL_HANDLE && vkDestroySurfaceKHR_) {
            vkDestroySurfaceKHR_(instance_, surface_, nullptr);
            surface_ = VK_NULL_HANDLE;
        }
        if (instance_ != VK_NULL_HANDLE) {
            vkDestroyInstance_(instance_, nullptr);
            instance_ = VK_NULL_HANDLE;
        }
        if (lib_) { dlclose(lib_); lib_ = nullptr; }
    }
#ifdef VK_USE_PLATFORM_ANDROID_KHR
    // VK_KHR_android_surface: ANativeWindow -> VkSurfaceKHR.
    // Resolved dynamically like everything else; returns
    // VK_NULL_HANDLE + last_error on failure (shell falls
    // back to GLES3 loudly).
    VkSurfaceKHR create_android_surface(struct ANativeWindow *window) {
        PFN_vkCreateAndroidSurfaceKHR create_fn =
            (PFN_vkCreateAndroidSurfaceKHR)vkGetInstanceProcAddr_(
                instance_, "vkCreateAndroidSurfaceKHR");
        if (!create_fn) {
            fail_msg("vkCreateAndroidSurfaceKHR missing "
                     "(VK_KHR_android_surface unsupported)");
            return VK_NULL_HANDLE;
        }
        VkAndroidSurfaceCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_ANDROID_SURFACE_CREATE_INFO_KHR;
        ci.window = window;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkResult r = create_fn(instance_, &ci, nullptr, &surface);
        if (r != VK_SUCCESS) {
            fail("vkCreateAndroidSurfaceKHR", r);
            return VK_NULL_HANDLE;
        }
        return surface;
    }
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
    // VK_KHR_xlib_surface: X11 Display/Window -> VkSurfaceKHR
    // (desktop Linux shell, backends/desktop/linux/). Same
    // dynamic-resolution contract as the Android surface:
    // VK_NULL_HANDLE + last_error on failure, never a crash.
    VkSurfaceKHR create_xlib_surface(Display *display, Window window) {
        PFN_vkCreateXlibSurfaceKHR create_fn =
            (PFN_vkCreateXlibSurfaceKHR)vkGetInstanceProcAddr_(
                instance_, "vkCreateXlibSurfaceKHR");
        if (!create_fn) {
            fail_msg("vkCreateXlibSurfaceKHR missing "
                     "(VK_KHR_xlib_surface unsupported)");
            return VK_NULL_HANDLE;
        }
        VkXlibSurfaceCreateInfoKHR ci{};
        ci.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        ci.dpy = display;
        ci.window = window;
        VkSurfaceKHR surface = VK_NULL_HANDLE;
        VkResult r = create_fn(instance_, &ci, nullptr, &surface);
        if (r != VK_SUCCESS) {
            fail("vkCreateXlibSurfaceKHR", r);
            return VK_NULL_HANDLE;
        }
        return surface;
    }
#endif
    void wait_idle() {
        if (device_ != VK_NULL_HANDLE) vkDeviceWaitIdle_(device_);
    }
    bool ready() const { return device_ != VK_NULL_HANDLE; }
    VkInstance instance() const { return instance_; }

  private:
    static const int kFramesInFlight = 2;
    struct FrameSlot {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkFence fence = VK_NULL_HANDLE;
        VkSemaphore image_available = VK_NULL_HANDLE;
        VkSemaphore render_finished = VK_NULL_HANDLE;
        VkBuffer vbo = VK_NULL_HANDLE;
        VkDeviceMemory vbo_mem = VK_NULL_HANDLE;
        VkDeviceSize vbo_capacity = 0;
    };
    struct PipelineEntry {
        VkRenderPass render_pass = VK_NULL_HANDLE;
        VkPipeline pipeline = VK_NULL_HANDLE;
    };

    void log(const char *msg) { if (log_fn) log_fn(msg); }
    bool fail_msg(const std::string &m) {
        last_error = m;
        log(("vulkan error: " + m).c_str());
        return false;
    }
    bool fail(const char *what, VkResult r) {
        char buf[160];
        snprintf(buf, sizeof(buf), "%s failed VkResult=%d", what, (int)r);
        return fail_msg(buf);
    }

    bool device_has_extension(VkPhysicalDevice pd, const char *name) {
        uint32_t n = 0;
        vkEnumerateDeviceExtensionProperties_(pd, nullptr, &n, nullptr);
        std::vector<VkExtensionProperties> exts(n);
        vkEnumerateDeviceExtensionProperties_(pd, nullptr, &n, exts.data());
        for (auto &e : exts) if (strcmp(e.extensionName, name) == 0) return true;
        return false;
    }

    bool create_shared_objects() {
        VkCommandPoolCreateInfo pci{};
        pci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
        pci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        pci.queueFamilyIndex = queue_family_;
        VkResult r = vkCreateCommandPool_(device_, &pci, nullptr, &cmd_pool_);
        if (r != VK_SUCCESS) return fail("vkCreateCommandPool", r);
        slots_.resize(kFramesInFlight);
        for (auto &slot : slots_) {
            VkCommandBufferAllocateInfo cai{};
            cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
            cai.commandPool = cmd_pool_;
            cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
            cai.commandBufferCount = 1;
            r = vkAllocateCommandBuffers_(device_, &cai, &slot.cmd);
            if (r != VK_SUCCESS) return fail("vkAllocateCommandBuffers", r);
            VkFenceCreateInfo fci{};
            fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
            fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
            vkCreateFence_(device_, &fci, nullptr, &slot.fence);
            VkSemaphoreCreateInfo sci{};
            sci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
            vkCreateSemaphore_(device_, &sci, nullptr, &slot.image_available);
            vkCreateSemaphore_(device_, &sci, nullptr, &slot.render_finished);
        }
        VkSamplerCreateInfo samp{};
        samp.sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO;
        samp.magFilter = VK_FILTER_LINEAR;
        samp.minFilter = VK_FILTER_LINEAR;
        samp.addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp.addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        samp.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        r = vkCreateSampler_(device_, &samp, nullptr, &sampler_);
        if (r != VK_SUCCESS) return fail("vkCreateSampler", r);
        VkDescriptorSetLayoutBinding bindings[3]{};
        for (int i = 0; i < 3; i++) {
            bindings[i].binding = (uint32_t)i;
            bindings[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
            bindings[i].descriptorCount = 1;
            bindings[i].stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT;
        }
        VkDescriptorSetLayoutCreateInfo dlci{};
        dlci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
        dlci.bindingCount = 3;
        dlci.pBindings = bindings;
        r = vkCreateDescriptorSetLayout_(device_, &dlci, nullptr, &desc_layout_);
        if (r != VK_SUCCESS) return fail("vkCreateDescriptorSetLayout", r);
        VkDescriptorPoolSize pool_size{};
        pool_size.type = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        pool_size.descriptorCount = 3 * 256;
        VkDescriptorPoolCreateInfo dpci{};
        dpci.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        dpci.flags = VK_DESCRIPTOR_POOL_CREATE_FREE_DESCRIPTOR_SET_BIT;
        dpci.maxSets = 256;
        dpci.poolSizeCount = 1;
        dpci.pPoolSizes = &pool_size;
        r = vkCreateDescriptorPool_(device_, &dpci, nullptr, &desc_pool_);
        if (r != VK_SUCCESS) return fail("vkCreateDescriptorPool", r);
        VkPushConstantRange push_range{};
        push_range.stageFlags = VK_SHADER_STAGE_VERTEX_BIT |
                                VK_SHADER_STAGE_FRAGMENT_BIT;
        push_range.offset = 0;
        push_range.size = sizeof(PushConstants);
        VkPipelineLayoutCreateInfo plci{};
        plci.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
        plci.setLayoutCount = 1;
        plci.pSetLayouts = &desc_layout_;
        plci.pushConstantRangeCount = 1;
        plci.pPushConstantRanges = &push_range;
        r = vkCreatePipelineLayout_(device_, &plci, nullptr, &pipeline_layout_);
        if (r != VK_SUCCESS) return fail("vkCreatePipelineLayout", r);
        return true;
    }

    PipelineEntry *pipeline_for(VkFormat format, VkImageLayout final_layout) {
        uint64_t key = ((uint64_t)format << 32) | (uint32_t)final_layout;
        auto it = pipelines_.find(key);
        if (it != pipelines_.end()) return &it->second;
        PipelineEntry entry;
        VkAttachmentDescription att{};
        att.format = format;
        att.samples = VK_SAMPLE_COUNT_1_BIT;
        att.loadOp = VK_ATTACHMENT_LOAD_OP_CLEAR;
        att.storeOp = VK_ATTACHMENT_STORE_OP_STORE;
        att.stencilLoadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE;
        att.stencilStoreOp = VK_ATTACHMENT_STORE_OP_DONT_CARE;
        att.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        att.finalLayout = final_layout;
        VkAttachmentReference ref{0, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL};
        VkSubpassDescription sub{};
        sub.pipelineBindPoint = VK_PIPELINE_BIND_POINT_GRAPHICS;
        sub.colorAttachmentCount = 1;
        sub.pColorAttachments = &ref;
        VkSubpassDependency dep{};
        dep.srcSubpass = VK_SUBPASS_EXTERNAL;
        dep.dstSubpass = 0;
        dep.srcStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstStageMask = VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT;
        dep.dstAccessMask = VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
        VkRenderPassCreateInfo rpci{};
        rpci.sType = VK_STRUCTURE_TYPE_RENDER_PASS_CREATE_INFO;
        rpci.attachmentCount = 1;
        rpci.pAttachments = &att;
        rpci.subpassCount = 1;
        rpci.pSubpasses = &sub;
        rpci.dependencyCount = 1;
        rpci.pDependencies = &dep;
        if (vkCreateRenderPass_(device_, &rpci, nullptr, &entry.render_pass) != VK_SUCCESS) {
            fail_msg("vkCreateRenderPass failed");
            return nullptr;
        }
        auto make_module = [&](const uint32_t *words, uint32_t n) {
            VkShaderModuleCreateInfo smci{};
            smci.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
            smci.codeSize = n * 4;
            smci.pCode = words;
            VkShaderModule mod = VK_NULL_HANDLE;
            vkCreateShaderModule_(device_, &smci, nullptr, &mod);
            return mod;
        };
        VkShaderModule vert = make_module(kDlVertSpv, kDlVertSpvWords);
        VkShaderModule frag = make_module(kDlFragSpv, kDlFragSpvWords);
        if (!vert || !frag) { fail_msg("vkCreateShaderModule failed"); return nullptr; }
        VkPipelineShaderStageCreateInfo stages[2]{};
        stages[0].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[0].stage = VK_SHADER_STAGE_VERTEX_BIT;
        stages[0].module = vert;
        stages[0].pName = "main";
        stages[1].sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO;
        stages[1].stage = VK_SHADER_STAGE_FRAGMENT_BIT;
        stages[1].module = frag;
        stages[1].pName = "main";
        // Vertex attribs: locations 0..9 at GpuVert offsets.
        struct Attr { uint32_t loc; VkFormat fmt; uint32_t off; };
        const Attr attrs[] = {
            {0, VK_FORMAT_R32G32_SFLOAT, 0},
            {1, VK_FORMAT_R32G32B32A32_SFLOAT, 8},
            {2, VK_FORMAT_R32G32B32A32_SFLOAT, 24},
            {3, VK_FORMAT_R32G32B32A32_SFLOAT, 40},
            {4, VK_FORMAT_R32G32B32A32_SFLOAT, 56},
            {5, VK_FORMAT_R32G32B32A32_SFLOAT, 72},
            {6, VK_FORMAT_R32G32_SFLOAT, 88},
            {7, VK_FORMAT_R32G32_SFLOAT, 96},
            {8, VK_FORMAT_R32G32_SFLOAT, 104},
            {9, VK_FORMAT_R32G32B32A32_SFLOAT, 112},
        };
        VkVertexInputBindingDescription binding{};
        binding.binding = 0;
        binding.stride = sizeof(Vertex);
        binding.inputRate = VK_VERTEX_INPUT_RATE_VERTEX;
        VkVertexInputAttributeDescription vattrs[10]{};
        for (int i = 0; i < 10; i++) {
            vattrs[i].location = attrs[i].loc;
            vattrs[i].binding = 0;
            vattrs[i].format = attrs[i].fmt;
            vattrs[i].offset = attrs[i].off;
        }
        VkPipelineVertexInputStateCreateInfo vi{};
        vi.sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO;
        vi.vertexBindingDescriptionCount = 1;
        vi.pVertexBindingDescriptions = &binding;
        vi.vertexAttributeDescriptionCount = 10;
        vi.pVertexAttributeDescriptions = vattrs;
        VkPipelineInputAssemblyStateCreateInfo ia{};
        ia.sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO;
        ia.topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
        VkPipelineViewportStateCreateInfo vp{};
        vp.sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO;
        vp.viewportCount = 1;
        vp.scissorCount = 1;
        VkPipelineRasterizationStateCreateInfo rs{};
        rs.sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO;
        rs.polygonMode = VK_POLYGON_MODE_FILL;
        rs.cullMode = VK_CULL_MODE_NONE;
        rs.frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE;
        rs.lineWidth = 1.0f;
        VkPipelineMultisampleStateCreateInfo ms{};
        ms.sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO;
        ms.rasterizationSamples = VK_SAMPLE_COUNT_1_BIT;
        VkPipelineColorBlendAttachmentState blend{};
        blend.blendEnable = VK_TRUE;
        blend.srcColorBlendFactor = VK_BLEND_FACTOR_SRC_ALPHA;
        blend.dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.colorBlendOp = VK_BLEND_OP_ADD;
        blend.srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE;
        blend.dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        blend.alphaBlendOp = VK_BLEND_OP_ADD;
        blend.colorWriteMask = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT |
                               VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT;
        VkPipelineColorBlendStateCreateInfo cb{};
        cb.sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO;
        cb.attachmentCount = 1;
        cb.pAttachments = &blend;
        VkDynamicState dyn_states[] = {VK_DYNAMIC_STATE_VIEWPORT,
                                       VK_DYNAMIC_STATE_SCISSOR};
        VkPipelineDynamicStateCreateInfo dyn{};
        dyn.sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO;
        dyn.dynamicStateCount = 2;
        dyn.pDynamicStates = dyn_states;
        VkGraphicsPipelineCreateInfo gpci{};
        gpci.sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO;
        gpci.stageCount = 2;
        gpci.pStages = stages;
        gpci.pVertexInputState = &vi;
        gpci.pInputAssemblyState = &ia;
        gpci.pViewportState = &vp;
        gpci.pRasterizationState = &rs;
        gpci.pMultisampleState = &ms;
        gpci.pColorBlendState = &cb;
        gpci.pDynamicState = &dyn;
        gpci.layout = pipeline_layout_;
        gpci.renderPass = entry.render_pass;
        VkResult r = vkCreateGraphicsPipelines_(device_, VK_NULL_HANDLE, 1,
                                                &gpci, nullptr, &entry.pipeline);
        vkDestroyShaderModule_(device_, vert, nullptr);
        vkDestroyShaderModule_(device_, frag, nullptr);
        if (r != VK_SUCCESS) { fail("vkCreateGraphicsPipelines", r); return nullptr; }
        pipelines_[key] = entry;
        return &pipelines_[key];
    }

    bool record(FrameSlot &slot, VkImageView view, VkFormat format,
                VkImageLayout final_layout, VkExtent2D extent,
                const Vertex *verts, uint32_t vert_count,
                const std::vector<Segment> &segments,
                const PushConstants &push,
                float cr, float cg, float cb) {
        PipelineEntry *pipe = pipeline_for(format, final_layout);
        if (!pipe) return false;
        VkDeviceSize bytes = (VkDeviceSize)vert_count * sizeof(Vertex);
        if (bytes > slot.vbo_capacity) {
            if (slot.vbo) {
                vkDestroyBuffer_(device_, slot.vbo, nullptr);
                vkFreeMemory_(device_, slot.vbo_mem, nullptr);
            }
            VkDeviceSize cap = bytes ? bytes * 2 : 65536;
            if (!create_buffer(cap, VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,
                               VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                               &slot.vbo, &slot.vbo_mem))
                return false;
            slot.vbo_capacity = cap;
        }
        if (bytes) {
            void *ptr = nullptr;
            vkMapMemory_(device_, slot.vbo_mem, 0, bytes, 0, &ptr);
            memcpy(ptr, verts, (size_t)bytes);
            vkUnmapMemory_(device_, slot.vbo_mem);
        }
        VkFramebuffer fb = VK_NULL_HANDLE;
        VkFramebufferCreateInfo fbci{};
        fbci.sType = VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO;
        fbci.renderPass = pipe->render_pass;
        fbci.attachmentCount = 1;
        fbci.pAttachments = &view;
        fbci.width = extent.width;
        fbci.height = extent.height;
        fbci.layers = 1;
        if (vkCreateFramebuffer_(device_, &fbci, nullptr, &fb) != VK_SUCCESS)
            return fail_msg("vkCreateFramebuffer failed");
        vkResetCommandBuffer_(slot.cmd, 0);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        vkBeginCommandBuffer_(slot.cmd, &bi);
        VkClearValue clear{};
        clear.color = {{cr, cg, cb, 1.0f}};
        VkRenderPassBeginInfo rpbi{};
        rpbi.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
        rpbi.renderPass = pipe->render_pass;
        rpbi.framebuffer = fb;
        rpbi.renderArea = {{0, 0}, extent};
        rpbi.clearValueCount = 1;
        rpbi.pClearValues = &clear;
        vkCmdBeginRenderPass_(slot.cmd, &rpbi, VK_SUBPASS_CONTENTS_INLINE);
        VkViewport viewport{0, 0, (float)extent.width, (float)extent.height, 0, 1};
        VkRect2D scissor{{0, 0}, extent};
        vkCmdSetViewport_(slot.cmd, 0, 1, &viewport);
        vkCmdSetScissor_(slot.cmd, 0, 1, &scissor);
        vkCmdBindPipeline_(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipe->pipeline);
        vkCmdPushConstants_(slot.cmd, pipeline_layout_,
            VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
            0, sizeof(PushConstants), &push);
        if (vert_count) {
            VkDeviceSize off = 0;
            vkCmdBindVertexBuffers_(slot.cmd, 0, 1, &slot.vbo, &off);
            for (const Segment &seg : segments) {
                if (!seg.vertex_count || seg.set == VK_NULL_HANDLE) continue;
                vkCmdBindDescriptorSets_(slot.cmd, VK_PIPELINE_BIND_POINT_GRAPHICS,
                    pipeline_layout_, 0, 1, &seg.set, 0, nullptr);
                vkCmdDraw_(slot.cmd, seg.vertex_count, 1, seg.first_vertex, 0);
            }
        }
        vkCmdEndRenderPass_(slot.cmd);
        vkEndCommandBuffer_(slot.cmd);
        // Framebuffer lifetime: destroyed after submit waits.
        // Simplest correct choice for a UI shell: wait idle
        // happens on next fence wait of this slot, so keep a
        // per-slot framebuffer and destroy the previous one
        // here (its fence was waited before record()).
        if (slot_fb_[&slot - &slots_[0]] != VK_NULL_HANDLE)
            vkDestroyFramebuffer_(device_, slot_fb_[&slot - &slots_[0]], nullptr);
        slot_fb_[&slot - &slots_[0]] = fb;
        return true;
    }

    bool build_swapchain(uint32_t w, uint32_t h) {
        VkSurfaceCapabilitiesKHR caps{};
        VkResult r = vkGetPhysicalDeviceSurfaceCapabilitiesKHR_(physical_, surface_, &caps);
        if (r != VK_SUCCESS) return fail("vkGetPhysicalDeviceSurfaceCapabilitiesKHR", r);
        uint32_t fmt_count = 0;
        vkGetPhysicalDeviceSurfaceFormatsKHR_(physical_, surface_, &fmt_count, nullptr);
        std::vector<VkSurfaceFormatKHR> formats(fmt_count);
        vkGetPhysicalDeviceSurfaceFormatsKHR_(physical_, surface_, &fmt_count, formats.data());
        if (formats.empty()) return fail_msg("surface has no formats");
        VkSurfaceFormatKHR chosen = formats[0];
        for (auto &f : formats) {
            // Prefer UNORM (shader colours are already sRGB-space
            // values, matching the GLES default framebuffer);
            // an SRGB swapchain would double-convert.
            if (f.format == VK_FORMAT_B8G8R8A8_UNORM ||
                f.format == VK_FORMAT_R8G8B8A8_UNORM) { chosen = f; break; }
        }
        uint32_t mode_count = 0;
        vkGetPhysicalDeviceSurfacePresentModesKHR_(physical_, surface_, &mode_count, nullptr);
        std::vector<VkPresentModeKHR> modes(mode_count);
        vkGetPhysicalDeviceSurfacePresentModesKHR_(physical_, surface_, &mode_count, modes.data());
        VkPresentModeKHR mode = VK_PRESENT_MODE_FIFO_KHR; // always present
        for (auto m : modes)
            if (m == VK_PRESENT_MODE_MAILBOX_KHR) mode = m;
        VkExtent2D extent = caps.currentExtent;
        if (extent.width == 0xFFFFFFFFu) {
            extent.width = w < caps.minImageExtent.width ? caps.minImageExtent.width
                         : w > caps.maxImageExtent.width ? caps.maxImageExtent.width : w;
            extent.height = h < caps.minImageExtent.height ? caps.minImageExtent.height
                          : h > caps.maxImageExtent.height ? caps.maxImageExtent.height : h;
        }
        uint32_t image_count = caps.minImageCount + 1;
        if (caps.maxImageCount && image_count > caps.maxImageCount)
            image_count = caps.maxImageCount;
        VkSwapchainKHR old = swapchain_;
        VkSwapchainCreateInfoKHR sci{};
        sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
        sci.surface = surface_;
        sci.minImageCount = image_count;
        sci.imageFormat = chosen.format;
        sci.imageColorSpace = chosen.colorSpace;
        sci.imageExtent = extent;
        sci.imageArrayLayers = 1;
        sci.imageUsage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
        sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
        sci.preTransform = caps.currentTransform;
        sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
        sci.presentMode = mode;
        sci.clipped = VK_TRUE;
        sci.oldSwapchain = old;
        VkSwapchainKHR created = VK_NULL_HANDLE;
        r = vkCreateSwapchainKHR_(device_, &sci, nullptr, &created);
        if (r != VK_SUCCESS) return fail("vkCreateSwapchainKHR", r);
        destroy_swapchain_views();
        if (old != VK_NULL_HANDLE) vkDestroySwapchainKHR_(device_, old, nullptr);
        swapchain_ = created;
        swap_format_ = chosen.format;
        swap_extent_ = extent;
        uint32_t n = 0;
        vkGetSwapchainImagesKHR_(device_, swapchain_, &n, nullptr);
        swap_images_.resize(n);
        vkGetSwapchainImagesKHR_(device_, swapchain_, &n, swap_images_.data());
        swap_views_.resize(n);
        for (uint32_t i = 0; i < n; i++) {
            VkImageViewCreateInfo ivci{};
            ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
            ivci.image = swap_images_[i];
            ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
            ivci.format = swap_format_;
            ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            vkCreateImageView_(device_, &ivci, nullptr, &swap_views_[i]);
        }
        char buf[160];
        snprintf(buf, sizeof(buf), "swapchain %ux%u format=%d images=%u mode=%d",
                 extent.width, extent.height, (int)swap_format_, n, (int)mode);
        log(buf);
        return true;
    }
    void destroy_swapchain_views() {
        for (VkImageView v : swap_views_)
            if (v) vkDestroyImageView_(device_, v, nullptr);
        swap_views_.clear();
        swap_images_.clear();
    }
    void destroy_swapchain_objects() {
        destroy_swapchain_views();
        if (swapchain_ != VK_NULL_HANDLE) {
            vkDestroySwapchainKHR_(device_, swapchain_, nullptr);
            swapchain_ = VK_NULL_HANDLE;
        }
        for (int i = 0; i < kFramesInFlight; i++)
            if (slot_fb_[i]) {
                vkDestroyFramebuffer_(device_, slot_fb_[i], nullptr);
                slot_fb_[i] = VK_NULL_HANDLE;
            }
    }
    void destroy_offscreen() {
        if (offscreen_.valid()) destroy_texture(&offscreen_);
    }

    uint32_t find_memory_type(uint32_t type_bits, VkMemoryPropertyFlags want) {
        for (uint32_t i = 0; i < mem_props_.memoryTypeCount; i++)
            if ((type_bits & (1u << i)) &&
                (mem_props_.memoryTypes[i].propertyFlags & want) == want)
                return i;
        return UINT32_MAX;
    }
    bool create_buffer(VkDeviceSize size, VkBufferUsageFlags usage,
                       VkMemoryPropertyFlags props,
                       VkBuffer *buf, VkDeviceMemory *mem) {
        VkBufferCreateInfo bci{};
        bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        bci.size = size;
        bci.usage = usage;
        bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer_(device_, &bci, nullptr, buf) != VK_SUCCESS)
            return fail_msg("vkCreateBuffer failed");
        VkMemoryRequirements req{};
        vkGetBufferMemoryRequirements_(device_, *buf, &req);
        uint32_t type = find_memory_type(req.memoryTypeBits, props);
        if (type == UINT32_MAX) return fail_msg("no suitable buffer memory type");
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        if (vkAllocateMemory_(device_, &mai, nullptr, mem) != VK_SUCCESS)
            return fail_msg("vkAllocateMemory(buffer) failed");
        vkBindBufferMemory_(device_, *buf, *mem, 0);
        return true;
    }
    Texture create_image(uint32_t w, uint32_t h, VkFormat format,
                         VkImageUsageFlags usage,
                         VkMemoryPropertyFlags props) {
        Texture tex;
        VkImageCreateInfo ici{};
        ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
        ici.imageType = VK_IMAGE_TYPE_2D;
        ici.format = format;
        ici.extent = {w, h, 1};
        ici.mipLevels = 1;
        ici.arrayLayers = 1;
        ici.samples = VK_SAMPLE_COUNT_1_BIT;
        ici.tiling = VK_IMAGE_TILING_OPTIMAL;
        ici.usage = usage;
        ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
        if (vkCreateImage_(device_, &ici, nullptr, &tex.image) != VK_SUCCESS) {
            fail_msg("vkCreateImage failed");
            return Texture{};
        }
        VkMemoryRequirements req{};
        vkGetImageMemoryRequirements_(device_, tex.image, &req);
        uint32_t type = find_memory_type(req.memoryTypeBits, props);
        if (type == UINT32_MAX) { fail_msg("no suitable image memory type"); return Texture{}; }
        VkMemoryAllocateInfo mai{};
        mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        mai.allocationSize = req.size;
        mai.memoryTypeIndex = type;
        if (vkAllocateMemory_(device_, &mai, nullptr, &tex.memory) != VK_SUCCESS) {
            fail_msg("vkAllocateMemory(image) failed");
            return Texture{};
        }
        vkBindImageMemory_(device_, tex.image, tex.memory, 0);
        VkImageViewCreateInfo ivci{};
        ivci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        ivci.image = tex.image;
        ivci.viewType = VK_IMAGE_VIEW_TYPE_2D;
        ivci.format = format;
        ivci.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        if (vkCreateImageView_(device_, &ivci, nullptr, &tex.view) != VK_SUCCESS) {
            fail_msg("vkCreateImageView failed");
            return Texture{};
        }
        tex.w = w; tex.h = h; tex.format = format;
        return tex;
    }
    VkCommandBuffer begin_one_time() {
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        VkCommandBufferAllocateInfo cai{};
        cai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
        cai.commandPool = cmd_pool_;
        cai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        cai.commandBufferCount = 1;
        vkAllocateCommandBuffers_(device_, &cai, &cmd);
        VkCommandBufferBeginInfo bi{};
        bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
        bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
        vkBeginCommandBuffer_(cmd, &bi);
        return cmd;
    }
    void end_one_time(VkCommandBuffer cmd) {
        vkEndCommandBuffer_(cmd);
        VkSubmitInfo si{};
        si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
        si.commandBufferCount = 1;
        si.pCommandBuffers = &cmd;
        vkQueueSubmit_(queue_, 1, &si, VK_NULL_HANDLE);
        vkQueueWaitIdle_(queue_);
        vkFreeCommandBuffers_(device_, cmd_pool_, 1, &cmd);
    }
    bool write_image_region(Texture &tex, uint32_t x, uint32_t y,
                            uint32_t w, uint32_t h, const uint8_t *bytes,
                            VkImageLayout from_layout) {
        uint32_t bpp = tex.format == VK_FORMAT_R8_UNORM ? 1 : 4;
        VkDeviceSize size = (VkDeviceSize)w * h * bpp;
        VkBuffer staging; VkDeviceMemory staging_mem;
        if (!create_buffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                           VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                           &staging, &staging_mem))
            return false;
        void *ptr = nullptr;
        vkMapMemory_(device_, staging_mem, 0, size, 0, &ptr);
        memcpy(ptr, bytes, (size_t)size);
        vkUnmapMemory_(device_, staging_mem);
        VkCommandBuffer cmd = begin_one_time();
        auto barrier = [&](VkImageLayout from, VkImageLayout to,
                           VkAccessFlags src_access, VkAccessFlags dst_access,
                           VkPipelineStageFlags src_stage,
                           VkPipelineStageFlags dst_stage) {
            VkImageMemoryBarrier b{};
            b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            b.oldLayout = from;
            b.newLayout = to;
            b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            b.image = tex.image;
            b.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
            b.srcAccessMask = src_access;
            b.dstAccessMask = dst_access;
            vkCmdPipelineBarrier_(cmd, src_stage, dst_stage, 0, 0, nullptr,
                                  0, nullptr, 1, &b);
        };
        barrier(from_layout, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT);
        VkBufferImageCopy region{};
        region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        region.imageOffset = {(int32_t)x, (int32_t)y, 0};
        region.imageExtent = {w, h, 1};
        vkCmdCopyBufferToImage_(cmd, staging, tex.image,
                                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);
        barrier(VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
                VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT);
        end_one_time(cmd);
        vkDestroyBuffer_(device_, staging, nullptr);
        vkFreeMemory_(device_, staging_mem, nullptr);
        return true;
    }

    // ---- dynamic loading -------------------------------------------
    bool load_library() {
        const char *names[] = {"libvulkan.so", "libvulkan.so.1"};
        for (const char *n : names) {
            lib_ = dlopen(n, RTLD_NOW | RTLD_LOCAL);
            if (lib_) break;
        }
        if (!lib_) return fail_msg("libvulkan not loadable (dlopen failed)");
        vkGetInstanceProcAddr_ = (PFN_vkGetInstanceProcAddr)
            dlsym(lib_, "vkGetInstanceProcAddr");
        if (!vkGetInstanceProcAddr_)
            return fail_msg("vkGetInstanceProcAddr missing in libvulkan");
        vkCreateInstance_ = (PFN_vkCreateInstance)
            vkGetInstanceProcAddr_(VK_NULL_HANDLE, "vkCreateInstance");
        vkEnumerateInstanceExtensionProperties_ =
            (PFN_vkEnumerateInstanceExtensionProperties)
            vkGetInstanceProcAddr_(VK_NULL_HANDLE,
                                   "vkEnumerateInstanceExtensionProperties");
        if (!vkCreateInstance_) return fail_msg("vkCreateInstance missing");
        return true;
    }
#define FVK_INST(name) \
    name##_ = (PFN_##name)vkGetInstanceProcAddr_(instance_, #name); \
    if (!name##_) return fail_msg(#name " missing");
#define FVK_DEV(name) \
    name##_ = (PFN_##name)vkGetDeviceProcAddr_(device_, #name); \
    if (!name##_) return fail_msg(#name " missing");
    bool load_instance_fns() {
        FVK_INST(vkDestroyInstance)
        FVK_INST(vkEnumeratePhysicalDevices)
        FVK_INST(vkGetPhysicalDeviceProperties)
        FVK_INST(vkGetPhysicalDeviceQueueFamilyProperties)
        FVK_INST(vkGetPhysicalDeviceMemoryProperties)
        FVK_INST(vkEnumerateDeviceExtensionProperties)
        FVK_INST(vkCreateDevice)
        FVK_INST(vkGetDeviceProcAddr)
        // Surface fns exist only with VK_KHR_surface; optional
        // here, required checked by the surface path.
        vkDestroySurfaceKHR_ = (PFN_vkDestroySurfaceKHR)
            vkGetInstanceProcAddr_(instance_, "vkDestroySurfaceKHR");
        vkGetPhysicalDeviceSurfaceSupportKHR_ =
            (PFN_vkGetPhysicalDeviceSurfaceSupportKHR)
            vkGetInstanceProcAddr_(instance_, "vkGetPhysicalDeviceSurfaceSupportKHR");
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR_ =
            (PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR)
            vkGetInstanceProcAddr_(instance_, "vkGetPhysicalDeviceSurfaceCapabilitiesKHR");
        vkGetPhysicalDeviceSurfaceFormatsKHR_ =
            (PFN_vkGetPhysicalDeviceSurfaceFormatsKHR)
            vkGetInstanceProcAddr_(instance_, "vkGetPhysicalDeviceSurfaceFormatsKHR");
        vkGetPhysicalDeviceSurfacePresentModesKHR_ =
            (PFN_vkGetPhysicalDeviceSurfacePresentModesKHR)
            vkGetInstanceProcAddr_(instance_, "vkGetPhysicalDeviceSurfacePresentModesKHR");
        return true;
    }
    bool load_device_fns() {
        FVK_DEV(vkDestroyDevice)
        FVK_DEV(vkGetDeviceQueue)
        FVK_DEV(vkDeviceWaitIdle)
        FVK_DEV(vkQueueWaitIdle)
        FVK_DEV(vkQueueSubmit)
        FVK_DEV(vkCreateCommandPool)
        FVK_DEV(vkDestroyCommandPool)
        FVK_DEV(vkAllocateCommandBuffers)
        FVK_DEV(vkFreeCommandBuffers)
        FVK_DEV(vkBeginCommandBuffer)
        FVK_DEV(vkEndCommandBuffer)
        FVK_DEV(vkResetCommandBuffer)
        FVK_DEV(vkCreateFence)
        FVK_DEV(vkDestroyFence)
        FVK_DEV(vkWaitForFences)
        FVK_DEV(vkResetFences)
        FVK_DEV(vkCreateSemaphore)
        FVK_DEV(vkDestroySemaphore)
        FVK_DEV(vkCreateBuffer)
        FVK_DEV(vkDestroyBuffer)
        FVK_DEV(vkGetBufferMemoryRequirements)
        FVK_DEV(vkCreateImage)
        FVK_DEV(vkDestroyImage)
        FVK_DEV(vkGetImageMemoryRequirements)
        FVK_DEV(vkAllocateMemory)
        FVK_DEV(vkFreeMemory)
        FVK_DEV(vkBindBufferMemory)
        FVK_DEV(vkBindImageMemory)
        FVK_DEV(vkMapMemory)
        FVK_DEV(vkUnmapMemory)
        FVK_DEV(vkCreateImageView)
        FVK_DEV(vkDestroyImageView)
        FVK_DEV(vkCreateSampler)
        FVK_DEV(vkDestroySampler)
        FVK_DEV(vkCreateDescriptorSetLayout)
        FVK_DEV(vkDestroyDescriptorSetLayout)
        FVK_DEV(vkCreateDescriptorPool)
        FVK_DEV(vkDestroyDescriptorPool)
        FVK_DEV(vkAllocateDescriptorSets)
        FVK_DEV(vkFreeDescriptorSets)
        FVK_DEV(vkUpdateDescriptorSets)
        FVK_DEV(vkCreatePipelineLayout)
        FVK_DEV(vkDestroyPipelineLayout)
        FVK_DEV(vkCreateRenderPass)
        FVK_DEV(vkDestroyRenderPass)
        FVK_DEV(vkCreateFramebuffer)
        FVK_DEV(vkDestroyFramebuffer)
        FVK_DEV(vkCreateShaderModule)
        FVK_DEV(vkDestroyShaderModule)
        FVK_DEV(vkCreateGraphicsPipelines)
        FVK_DEV(vkDestroyPipeline)
        FVK_DEV(vkCmdBeginRenderPass)
        FVK_DEV(vkCmdEndRenderPass)
        FVK_DEV(vkCmdBindPipeline)
        FVK_DEV(vkCmdSetViewport)
        FVK_DEV(vkCmdSetScissor)
        FVK_DEV(vkCmdBindVertexBuffers)
        FVK_DEV(vkCmdBindDescriptorSets)
        FVK_DEV(vkCmdPushConstants)
        FVK_DEV(vkCmdDraw)
        FVK_DEV(vkCmdPipelineBarrier)
        FVK_DEV(vkCmdCopyBufferToImage)
        FVK_DEV(vkCmdCopyImageToBuffer)
        // Swapchain fns: present only when the extension was
        // enabled; the surface path checks before use.
        vkCreateSwapchainKHR_ = (PFN_vkCreateSwapchainKHR)
            vkGetDeviceProcAddr_(device_, "vkCreateSwapchainKHR");
        vkDestroySwapchainKHR_ = (PFN_vkDestroySwapchainKHR)
            vkGetDeviceProcAddr_(device_, "vkDestroySwapchainKHR");
        vkGetSwapchainImagesKHR_ = (PFN_vkGetSwapchainImagesKHR)
            vkGetDeviceProcAddr_(device_, "vkGetSwapchainImagesKHR");
        vkAcquireNextImageKHR_ = (PFN_vkAcquireNextImageKHR)
            vkGetDeviceProcAddr_(device_, "vkAcquireNextImageKHR");
        vkQueuePresentKHR_ = (PFN_vkQueuePresentKHR)
            vkGetDeviceProcAddr_(device_, "vkQueuePresentKHR");
        return true;
    }
#undef FVK_INST
#undef FVK_DEV

    void *lib_ = nullptr;
    VkInstance instance_ = VK_NULL_HANDLE;
    VkPhysicalDevice physical_ = VK_NULL_HANDLE;
    VkDevice device_ = VK_NULL_HANDLE;
    VkQueue queue_ = VK_NULL_HANDLE;
    uint32_t queue_family_ = 0;
    VkPhysicalDeviceMemoryProperties mem_props_{};
    VkCommandPool cmd_pool_ = VK_NULL_HANDLE;
    VkSampler sampler_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout desc_layout_ = VK_NULL_HANDLE;
    VkDescriptorPool desc_pool_ = VK_NULL_HANDLE;
    VkPipelineLayout pipeline_layout_ = VK_NULL_HANDLE;
    std::vector<FrameSlot> slots_;
    VkFramebuffer slot_fb_[kFramesInFlight] = {};
    uint64_t frame_index_ = 0;
    std::map<uint64_t, PipelineEntry> pipelines_;
    std::map<std::string, VkDescriptorSet> set_cache_;
    Texture dummy_;
    Texture offscreen_;
    VkExtent2D offscreen_extent_{0, 0};
    VkSurfaceKHR surface_ = VK_NULL_HANDLE;
    VkSwapchainKHR swapchain_ = VK_NULL_HANDLE;
    VkFormat swap_format_ = VK_FORMAT_UNDEFINED;
    VkExtent2D swap_extent_{0, 0};
    std::vector<VkImage> swap_images_;
    std::vector<VkImageView> swap_views_;

    PFN_vkGetInstanceProcAddr vkGetInstanceProcAddr_ = nullptr;
    PFN_vkCreateInstance vkCreateInstance_ = nullptr;
    PFN_vkEnumerateInstanceExtensionProperties vkEnumerateInstanceExtensionProperties_ = nullptr;
    PFN_vkDestroyInstance vkDestroyInstance_ = nullptr;
    PFN_vkEnumeratePhysicalDevices vkEnumeratePhysicalDevices_ = nullptr;
    PFN_vkGetPhysicalDeviceProperties vkGetPhysicalDeviceProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties vkGetPhysicalDeviceQueueFamilyProperties_ = nullptr;
    PFN_vkGetPhysicalDeviceMemoryProperties vkGetPhysicalDeviceMemoryProperties_ = nullptr;
    PFN_vkEnumerateDeviceExtensionProperties vkEnumerateDeviceExtensionProperties_ = nullptr;
    PFN_vkCreateDevice vkCreateDevice_ = nullptr;
    PFN_vkGetDeviceProcAddr vkGetDeviceProcAddr_ = nullptr;
    PFN_vkDestroySurfaceKHR vkDestroySurfaceKHR_ = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR vkGetPhysicalDeviceSurfaceSupportKHR_ = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR vkGetPhysicalDeviceSurfaceCapabilitiesKHR_ = nullptr;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR vkGetPhysicalDeviceSurfaceFormatsKHR_ = nullptr;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR vkGetPhysicalDeviceSurfacePresentModesKHR_ = nullptr;
    PFN_vkDestroyDevice vkDestroyDevice_ = nullptr;
    PFN_vkGetDeviceQueue vkGetDeviceQueue_ = nullptr;
    PFN_vkDeviceWaitIdle vkDeviceWaitIdle_ = nullptr;
    PFN_vkQueueWaitIdle vkQueueWaitIdle_ = nullptr;
    PFN_vkQueueSubmit vkQueueSubmit_ = nullptr;
    PFN_vkCreateCommandPool vkCreateCommandPool_ = nullptr;
    PFN_vkDestroyCommandPool vkDestroyCommandPool_ = nullptr;
    PFN_vkAllocateCommandBuffers vkAllocateCommandBuffers_ = nullptr;
    PFN_vkFreeCommandBuffers vkFreeCommandBuffers_ = nullptr;
    PFN_vkBeginCommandBuffer vkBeginCommandBuffer_ = nullptr;
    PFN_vkEndCommandBuffer vkEndCommandBuffer_ = nullptr;
    PFN_vkResetCommandBuffer vkResetCommandBuffer_ = nullptr;
    PFN_vkCreateFence vkCreateFence_ = nullptr;
    PFN_vkDestroyFence vkDestroyFence_ = nullptr;
    PFN_vkWaitForFences vkWaitForFences_ = nullptr;
    PFN_vkResetFences vkResetFences_ = nullptr;
    PFN_vkCreateSemaphore vkCreateSemaphore_ = nullptr;
    PFN_vkDestroySemaphore vkDestroySemaphore_ = nullptr;
    PFN_vkCreateBuffer vkCreateBuffer_ = nullptr;
    PFN_vkDestroyBuffer vkDestroyBuffer_ = nullptr;
    PFN_vkGetBufferMemoryRequirements vkGetBufferMemoryRequirements_ = nullptr;
    PFN_vkCreateImage vkCreateImage_ = nullptr;
    PFN_vkDestroyImage vkDestroyImage_ = nullptr;
    PFN_vkGetImageMemoryRequirements vkGetImageMemoryRequirements_ = nullptr;
    PFN_vkAllocateMemory vkAllocateMemory_ = nullptr;
    PFN_vkFreeMemory vkFreeMemory_ = nullptr;
    PFN_vkBindBufferMemory vkBindBufferMemory_ = nullptr;
    PFN_vkBindImageMemory vkBindImageMemory_ = nullptr;
    PFN_vkMapMemory vkMapMemory_ = nullptr;
    PFN_vkUnmapMemory vkUnmapMemory_ = nullptr;
    PFN_vkCreateImageView vkCreateImageView_ = nullptr;
    PFN_vkDestroyImageView vkDestroyImageView_ = nullptr;
    PFN_vkCreateSampler vkCreateSampler_ = nullptr;
    PFN_vkDestroySampler vkDestroySampler_ = nullptr;
    PFN_vkCreateDescriptorSetLayout vkCreateDescriptorSetLayout_ = nullptr;
    PFN_vkDestroyDescriptorSetLayout vkDestroyDescriptorSetLayout_ = nullptr;
    PFN_vkCreateDescriptorPool vkCreateDescriptorPool_ = nullptr;
    PFN_vkDestroyDescriptorPool vkDestroyDescriptorPool_ = nullptr;
    PFN_vkAllocateDescriptorSets vkAllocateDescriptorSets_ = nullptr;
    PFN_vkFreeDescriptorSets vkFreeDescriptorSets_ = nullptr;
    PFN_vkUpdateDescriptorSets vkUpdateDescriptorSets_ = nullptr;
    PFN_vkCreatePipelineLayout vkCreatePipelineLayout_ = nullptr;
    PFN_vkDestroyPipelineLayout vkDestroyPipelineLayout_ = nullptr;
    PFN_vkCreateRenderPass vkCreateRenderPass_ = nullptr;
    PFN_vkDestroyRenderPass vkDestroyRenderPass_ = nullptr;
    PFN_vkCreateFramebuffer vkCreateFramebuffer_ = nullptr;
    PFN_vkDestroyFramebuffer vkDestroyFramebuffer_ = nullptr;
    PFN_vkCreateShaderModule vkCreateShaderModule_ = nullptr;
    PFN_vkDestroyShaderModule vkDestroyShaderModule_ = nullptr;
    PFN_vkCreateGraphicsPipelines vkCreateGraphicsPipelines_ = nullptr;
    PFN_vkDestroyPipeline vkDestroyPipeline_ = nullptr;
    PFN_vkCmdBeginRenderPass vkCmdBeginRenderPass_ = nullptr;
    PFN_vkCmdEndRenderPass vkCmdEndRenderPass_ = nullptr;
    PFN_vkCmdBindPipeline vkCmdBindPipeline_ = nullptr;
    PFN_vkCmdSetViewport vkCmdSetViewport_ = nullptr;
    PFN_vkCmdSetScissor vkCmdSetScissor_ = nullptr;
    PFN_vkCmdBindVertexBuffers vkCmdBindVertexBuffers_ = nullptr;
    PFN_vkCmdBindDescriptorSets vkCmdBindDescriptorSets_ = nullptr;
    PFN_vkCmdPushConstants vkCmdPushConstants_ = nullptr;
    PFN_vkCmdDraw vkCmdDraw_ = nullptr;
    PFN_vkCmdPipelineBarrier vkCmdPipelineBarrier_ = nullptr;
    PFN_vkCmdCopyBufferToImage vkCmdCopyBufferToImage_ = nullptr;
    PFN_vkCmdCopyImageToBuffer vkCmdCopyImageToBuffer_ = nullptr;
    PFN_vkCreateSwapchainKHR vkCreateSwapchainKHR_ = nullptr;
    PFN_vkDestroySwapchainKHR vkDestroySwapchainKHR_ = nullptr;
    PFN_vkGetSwapchainImagesKHR vkGetSwapchainImagesKHR_ = nullptr;
    PFN_vkAcquireNextImageKHR vkAcquireNextImageKHR_ = nullptr;
    PFN_vkQueuePresentKHR vkQueuePresentKHR_ = nullptr;
};

} // namespace fusion_vk
