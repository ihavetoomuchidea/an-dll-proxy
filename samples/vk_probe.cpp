// vk_probe: minimal Vulkan device enumeration + logical device creation test.
// If this crashes or fails, the HasVK Mesa driver is not stable enough for DXVK.
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <vulkan/vulkan.h>
#include <cstdio>

int main() {
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO };
    app.pApplicationName = "vk_probe";
    app.apiVersion = VK_API_VERSION_1_1;

    VkInstanceCreateInfo ci = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO };
    ci.pApplicationInfo = &app;

    VkInstance inst = VK_NULL_HANDLE;
    VkResult r = vkCreateInstance(&ci, nullptr, &inst);
    printf("vkCreateInstance: %d (0=OK)\n", r);
    if (r != VK_SUCCESS) return 1;

    uint32_t count = 0;
    r = vkEnumeratePhysicalDevices(inst, &count, nullptr);
    printf("physical devices: %u\n", count);
    if (r != VK_SUCCESS || count == 0) return 2;

    std::vector<VkPhysicalDevice> devs(count);
    r = vkEnumeratePhysicalDevices(inst, &count, devs.data());
    printf("enum2: %d\n", r);

    VkPhysicalDeviceProperties props = {};
    vkGetPhysicalDeviceProperties(devs[0], &props);
    printf("device0: %s (api 0x%X)\n", props.deviceName, props.apiVersion);

    // find a graphics queue family
    uint32_t qf = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(devs[0], &qf, nullptr);
    std::vector<VkQueueFamilyProperties> queues(qf);
    vkGetPhysicalDeviceQueueFamilyProperties(devs[0], &qf, queues.data());
    int gfx = -1;
    for (uint32_t i = 0; i < qf; ++i)
        if (queues[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) { gfx = (int)i; break; }
    printf("graphics queue family: %d\n", gfx);
    if (gfx < 0) return 3;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO };
    qci.queueFamilyIndex = (uint32_t)gfx;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO };
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;

    VkDevice dev = VK_NULL_HANDLE;
    r = vkCreateDevice(devs[0], &dci, nullptr, &dev);
    printf("vkCreateDevice: %d (0=OK)\n", r);
    if (r == VK_SUCCESS) printf("Vulkan device creation works - HasVK driver is usable\n");
    else printf("HasVK driver fails at logical device creation\n");
    return r == VK_SUCCESS ? 0 : 4;
}
