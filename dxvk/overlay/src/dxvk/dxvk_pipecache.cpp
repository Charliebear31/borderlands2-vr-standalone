#include <cstdio>
#include <cstdlib>
#include <vector>

#include "dxvk_pipecache.h"

namespace dxvk {

  DxvkPipelineCache::DxvkPipelineCache(
    const Rc<vk::DeviceFn>& vkd)
  : m_vkd(vkd) {
    // bl2vr: the driver's compiled pipelines from the last run (see the header)
    std::vector<char> data;
    const char* dir = std::getenv("DXVK_STATE_CACHE_PATH");
    const char* off = std::getenv("BL2VR_NO_VKPC");
    if (dir && *dir && !(off && *off == '1')) {
      m_file = std::string(dir) + "/app_process64.vkpc";
      if (FILE* f = std::fopen(m_file.c_str(), "rb")) {
        std::fseek(f, 0, SEEK_END);
        long n = std::ftell(f);
        std::fseek(f, 0, SEEK_SET);
        // the Vulkan header alone is 32 bytes; the driver checks vendor, device and UUID itself
        if (n > 32 && n < (512l << 20)) {
          data.resize(size_t(n));
          if (std::fread(data.data(), 1, data.size(), f) != data.size())
            data.clear();
        }
        std::fclose(f);
      }
    }

    VkPipelineCacheCreateInfo info;
    info.sType            = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.pNext            = nullptr;
    info.flags            = 0;
    info.initialDataSize  = data.size();
    info.pInitialData     = data.empty() ? nullptr : data.data();

    VkResult vr = m_vkd->vkCreatePipelineCache(m_vkd->device(), &info, nullptr, &m_handle);
    if (vr != VK_SUCCESS && !data.empty()) {
      Logger::warn("bl2vr: saved pipeline cache refused, starting empty");
      info.initialDataSize = 0;
      info.pInitialData    = nullptr;
      vr = m_vkd->vkCreatePipelineCache(m_vkd->device(), &info, nullptr, &m_handle);
    }
    if (vr != VK_SUCCESS)
      throw DxvkError("DxvkPipelineCache: Failed to create cache");

    if (!m_file.empty()) {
      Logger::info(str::format("bl2vr: pipeline cache ", m_file, ": loaded ", data.size(), " bytes"));
      m_savedSize = data.size();
      m_thread = std::thread([this] { run(); });
    }
  }


  DxvkPipelineCache::~DxvkPipelineCache() {
    if (m_thread.joinable()) {
      { std::lock_guard<std::mutex> lock(m_mutex); m_stop = true; }
      m_cond.notify_all();
      m_thread.join();
    }
    m_vkd->vkDestroyPipelineCache(
      m_vkd->device(), m_handle, nullptr);
  }


  void DxvkPipelineCache::run() {
    std::unique_lock<std::mutex> lock(m_mutex);
    while (!m_stop) {
      m_cond.wait_for(lock, std::chrono::seconds(20));
      lock.unlock();
      save();
      lock.lock();
    }
  }


  void DxvkPipelineCache::save() {
    size_t n = 0;
    if (m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_handle, &n, nullptr) != VK_SUCCESS || n <= m_savedSize)
      return;
    std::vector<char> data(n);
    if (m_vkd->vkGetPipelineCacheData(m_vkd->device(), m_handle, &n, data.data()) != VK_SUCCESS || n <= m_savedSize)
      return;
    std::string tmp = m_file + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "wb");
    if (!f) return;
    bool ok = std::fwrite(data.data(), 1, n, f) == n;
    ok = (std::fclose(f) == 0) && ok;
    if (ok && std::rename(tmp.c_str(), m_file.c_str()) == 0) {
      m_savedSize = n;
      Logger::info(str::format("bl2vr: pipeline cache saved, ", n, " bytes"));
    } else {
      std::remove(tmp.c_str());
    }
  }

}
