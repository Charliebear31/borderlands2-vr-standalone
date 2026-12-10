#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>

#include "dxvk_include.h"

namespace dxvk {

  /**
   * \brief Pipeline cache
   *
   * Allows the Vulkan implementation to
   * re-use previously compiled pipelines.
   *
   * bl2vr: kept on disk (DXVK_STATE_CACHE_PATH/app_process64.vkpc). The state cache makes DXVK
   * rebuild every known pipeline at each start; without the driver's compiled pipelines that
   * meant running the Adreno shader compiler ~2700 times during every launch. Saved every 20 s
   * when it grew (temp file + rename), and once more at shutdown.
   */
  class DxvkPipelineCache : public RcObject {

  public:

    DxvkPipelineCache(const Rc<vk::DeviceFn>& vkd);
    ~DxvkPipelineCache();

    /**
     * \brief Pipeline cache handle
     * \returns Pipeline cache handle
     */
    VkPipelineCache handle() const {
      return m_handle;
    }

  private:

    Rc<vk::DeviceFn>        m_vkd;
    VkPipelineCache         m_handle;

    std::string             m_file;
    size_t                  m_savedSize = 0;
    bool                    m_stop = false;
    std::mutex              m_mutex;
    std::condition_variable m_cond;
    std::thread             m_thread;

    void save();
    void run();

  };

}
