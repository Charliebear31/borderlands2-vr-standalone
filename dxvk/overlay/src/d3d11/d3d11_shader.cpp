#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <sstream>
#include <unordered_map>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>

#include "d3d11_device.h"
#include "d3d11_shader.h"

namespace dxvk {

  /* bl2vr: converted shaders kept on disk (DXVK_STATE_CACHE_PATH/app_process64.spvc). The game
   * creates its shaders while loading and DXVK turned each one from DXBC into SPIR-V again at
   * every start (about 12% of the loading thread, 2026-12-10). An entry is keyed by the shader's
   * name (its stage and the SHA-1 of its bytecode) and every compile option, and holds what the
   * compiler hands to DxvkShader: stage, resource slots, interface, options, constants, SPIR-V.
   * One file; only an index (key -> place in the file) is kept in memory and each entry is read
   * when its shader is created (the game has ~20000 shaders: 300 MB of SPIR-V uncompressed).
   * Entries are zlib-compressed (the system's libz.so, opened at run time); without it the
   * cache is off. New shaders are appended; a cut-off last entry (the game closed mid-write) is
   * cut away. Off by default; BL2VR_SPVC=1 turns it on (see the constructor). */
  class SpirvDiskCache {
    typedef int (*CompressFn)(unsigned char*, unsigned long*, const unsigned char*, unsigned long, int);
    typedef int (*UncompressFn)(unsigned char*, unsigned long*, const unsigned char*, unsigned long);
    typedef unsigned long (*BoundFn)(unsigned long);
    struct Ent { off_t at; uint32_t words, clen; };
  public:
    static SpirvDiskCache& get() { static SpirvDiskCache c; return c; }

    Rc<DxvkShader> load(const std::string& key) {
      std::vector<uint32_t> d;
      {
        std::lock_guard<std::mutex> lock(m_mutex);
        auto e = m_index.find(key);
        if (e == m_index.end()) return nullptr;
        std::vector<unsigned char> c(e->second.clen);
        if (::pread(m_fd, c.data(), c.size(), e->second.at) != ssize_t(c.size())) return nullptr;
        d.resize(e->second.words);
        unsigned long n = d.size() * 4;
        if (m_uncompress((unsigned char*)d.data(), &n, c.data(), c.size()) != 0 || n != d.size() * 4) return nullptr;
      }
      size_t i = 0;
      auto take = [&] (size_t n) -> const uint32_t* {
        if (i + n > d.size()) return nullptr;
        const uint32_t* p = d.data() + i; i += n; return p; };
      const uint32_t* h = take(2);
      if (!h) return nullptr;
      VkShaderStageFlagBits stage = VkShaderStageFlagBits(h[0]);
      uint32_t nslots = h[1];
      std::vector<DxvkResourceSlot> slots(nslots);
      for (uint32_t s = 0; s < nslots; s++) {
        const uint32_t* p = take(4);
        if (!p) return nullptr;
        slots[s].slot = p[0]; slots[s].type = VkDescriptorType(p[1]);
        slots[s].view = VkImageViewType(p[2]); slots[s].access = VkAccessFlags(p[3]);
      }
      const uint32_t* f = take(4 + 1 + MaxNumXfbBuffers + 1);
      if (!f) return nullptr;
      DxvkInterfaceSlots iface;
      iface.inputSlots = f[0]; iface.outputSlots = f[1]; iface.pushConstOffset = f[2]; iface.pushConstSize = f[3];
      DxvkShaderOptions opt;
      opt.rasterizedStream = int32_t(f[4]);
      for (uint32_t x = 0; x < MaxNumXfbBuffers; x++) opt.xfbStrides[x] = f[5 + x];
      uint32_t nconst = f[5 + MaxNumXfbBuffers];
      const uint32_t* cdata = nconst ? take(nconst) : nullptr;
      if (nconst && !cdata) return nullptr;
      const uint32_t* nc = take(1);
      if (!nc) return nullptr;
      const uint32_t* code = take(*nc);
      if (!code) return nullptr;
      DxvkShaderConstData cd = nconst ? DxvkShaderConstData(nconst, cdata) : DxvkShaderConstData();
      m_hits++;
      return new DxvkShader(stage, nslots, slots.data(), iface,
        SpirvCodeBuffer(*nc, code), opt, std::move(cd));
    }

    void store(const std::string& key, const Rc<DxvkShader>& sh) {
      std::vector<uint32_t> d;
      d.push_back(uint32_t(sh->stage()));
      const auto& slots = sh->resourceSlots();
      d.push_back(uint32_t(slots.size()));
      for (const auto& s : slots) { d.push_back(s.slot); d.push_back(uint32_t(s.type)); d.push_back(uint32_t(s.view)); d.push_back(uint32_t(s.access)); }
      DxvkInterfaceSlots iface = sh->interfaceSlots();
      d.push_back(iface.inputSlots); d.push_back(iface.outputSlots); d.push_back(iface.pushConstOffset); d.push_back(iface.pushConstSize);
      DxvkShaderOptions opt = sh->shaderOptions();
      d.push_back(uint32_t(opt.rasterizedStream));
      for (uint32_t x = 0; x < MaxNumXfbBuffers; x++) d.push_back(opt.xfbStrides[x]);
      const DxvkShaderConstData& cd = sh->shaderConstants();
      uint32_t nconst = cd.data() ? uint32_t(cd.sizeInBytes() / 4) : 0;
      d.push_back(nconst);
      for (uint32_t c = 0; c < nconst; c++) d.push_back(cd.data()[c]);
      std::ostringstream os;
      sh->dump(os);
      std::string spv = os.str();
      d.push_back(uint32_t(spv.size() / 4));
      size_t at = d.size();
      d.resize(at + spv.size() / 4);
      std::memcpy(d.data() + at, spv.data(), (spv.size() / 4) * 4);

      unsigned long cl = m_bound(d.size() * 4);
      std::vector<unsigned char> c(cl);
      if (m_compress(c.data(), &cl, (const unsigned char*)d.data(), d.size() * 4, 6) != 0) return;

      std::lock_guard<std::mutex> lock(m_mutex);
      if (m_fd < 0 || m_index.count(key)) return;
      uint32_t kl = uint32_t(key.size()), words = uint32_t(d.size()), clen = uint32_t(cl);
      std::vector<unsigned char> rec(12 + kl + clen);
      std::memcpy(&rec[0], &kl, 4); std::memcpy(&rec[4], key.data(), kl);
      std::memcpy(&rec[4 + kl], &words, 4); std::memcpy(&rec[8 + kl], &clen, 4);
      std::memcpy(&rec[12 + kl], c.data(), clen);
      if (::pwrite(m_fd, rec.data(), rec.size(), m_end) != ssize_t(rec.size())) {
        ::close(m_fd); m_fd = -1; m_enabled = false;
        Logger::warn("bl2vr: shader cache write failed, stopped");
        return;
      }
      m_index.emplace(key, Ent { off_t(m_end + 12 + kl), words, clen });
      m_end += rec.size();
      m_stores++;
    }

    bool enabled() const { return m_enabled; }

    ~SpirvDiskCache() {
      Logger::info(str::format("bl2vr: shader cache: ", m_hits, " loaded, ", m_stores, " converted and saved"));
      if (m_fd >= 0) ::close(m_fd);
    }

  private:
    std::mutex m_mutex;
    std::unordered_map<std::string, Ent> m_index;
    int m_fd = -1;
    off_t m_end = 0;
    bool m_enabled = false;
    std::atomic<uint32_t> m_hits = { 0 };
    uint32_t m_stores = 0;
    CompressFn m_compress = nullptr;
    UncompressFn m_uncompress = nullptr;
    BoundFn m_bound = nullptr;

    SpirvDiskCache() {
      const char* dir = std::getenv("DXVK_STATE_CACHE_PATH");
      /* off unless BL2VR_SPVC=1: measured 2026-12-10, 21960 shaders = 120 MB, and reading them
       * back cost about what converting did (title menu 89 s vs 77-82 s without it) */
      const char* on = std::getenv("BL2VR_SPVC");
      if (!dir || !*dir || !(on && *on == '1')) return;
      void* z = ::dlopen("libz.so", RTLD_NOW);
      if (z) {
        m_compress = (CompressFn)::dlsym(z, "compress2");
        m_uncompress = (UncompressFn)::dlsym(z, "uncompress");
        m_bound = (BoundFn)::dlsym(z, "compressBound");
      }
      if (!m_compress || !m_uncompress || !m_bound) { Logger::warn("bl2vr: no libz, shader cache off"); return; }
      std::string path = std::string(dir) + "/app_process64.spvc";
      static const char magic[8] = { 'B', 'L', '2', 'S', 'P', 'V', '0', '2' };
      auto t0 = std::chrono::steady_clock::now();
      int fd = ::open(path.c_str(), O_RDWR | O_CREAT, 0660);
      if (fd < 0) return;
      off_t size = ::lseek(fd, 0, SEEK_END), good = 0;
      char m[8];
      if (size >= 8 && ::pread(fd, m, 8, 0) == 8 && !std::memcmp(m, magic, 8)) {
        good = 8;
        for (;;) {                           /* headers only: the compressed bodies are skipped */
          uint32_t h[1], wc[2];
          if (good + 4 > size || ::pread(fd, h, 4, good) != 4 || h[0] > 4096) break;
          std::string key(h[0], '\0');
          if (::pread(fd, &key[0], h[0], good + 4) != ssize_t(h[0])) break;
          if (::pread(fd, wc, 8, good + 4 + h[0]) != 8) break;
          off_t body = good + 12 + h[0];
          if (wc[1] == 0 || body + off_t(wc[1]) > size) break;
          m_index.emplace(std::move(key), Ent { body, wc[0], wc[1] });
          good = body + wc[1];
        }
      }
      if (good == 0) {                       /* new, old format or not ours: start again */
        if (::ftruncate(fd, 0) != 0 || ::pwrite(fd, magic, 8, 0) != 8) { ::close(fd); return; }
        good = 8;
      } else if (good != size && ::ftruncate(fd, good) != 0) {
        ::close(fd); return;
      }
      m_fd = fd; m_end = good; m_enabled = true;
      long ms = long(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count());
      Logger::info(str::format("bl2vr: shader cache ", path, ": ", m_index.size(), " shaders, ", uint64_t(good), " bytes, index read in ", ms, " ms"));
    }
  };

  static std::string spvcKey(const std::string& name, const DxbcOptions& o) {
    uint32_t b = (o.useDepthClipWorkaround << 0) | (o.useStorageImageReadWithoutFormat << 1)
      | (o.useSubgroupOpsForAtomicCounters << 2) | (o.useDemoteToHelperInvocation << 3)
      | (o.useSubgroupOpsForEarlyDiscard << 4) | (o.useSdivForBufferIndex << 5)
      | (o.enableRtOutputNanFixup << 6) | (o.dynamicIndexedConstantBufferAsSsbo << 7)
      | (o.zeroInitWorkgroupMemory << 8) | (o.invariantPosition << 9)
      | (o.forceTgsmBarriers << 10) | (o.disableMsaa << 11);
    return str::format(name, "|", b, "|", uint32_t(o.floatControl.raw()), "|", uint64_t(o.minSsboAlignment));
  }

  D3D11CommonShader:: D3D11CommonShader() { }
  D3D11CommonShader::~D3D11CommonShader() { }
  
  
  D3D11CommonShader::D3D11CommonShader(
          D3D11Device*    pDevice,
    const DxvkShaderKey*  pShaderKey,
    const DxbcModuleInfo* pDxbcModuleInfo,
    const void*           pShaderBytecode,
          size_t          BytecodeLength) {
    const std::string name = pShaderKey->toString();
    Logger::debug(str::format("Compiling shader ", name));
    
    DxbcReader reader(
      reinterpret_cast<const char*>(pShaderBytecode),
      BytecodeLength);
    
    DxbcModule module(reader);
    
    // If requested by the user, dump both the raw DXBC
    // shader and the compiled SPIR-V module to a file.
    const std::string dumpPath = env::getEnvVar("DXVK_SHADER_DUMP_PATH");
    
    if (dumpPath.size() != 0) {
#ifdef _WIN32
      reader.store(std::ofstream(str::tows(str::format(dumpPath, "/", name, ".dxbc").c_str()).c_str(),
        std::ios_base::binary | std::ios_base::trunc));
#else
      reader.store(std::ofstream(str::format(dumpPath, "/", name, ".dxbc").c_str(),
        std::ios_base::binary | std::ios_base::trunc));
#endif
    }
    
    // Decide whether we need to create a pass-through
    // geometry shader for vertex shader stream output
    bool passthroughShader = pDxbcModuleInfo->xfb != nullptr
      && (module.programInfo().type() == DxbcProgramType::VertexShader
       || module.programInfo().type() == DxbcProgramType::DomainShader);

    if (module.programInfo().shaderStage() != pShaderKey->type() && !passthroughShader)
      throw DxvkError("Mismatching shader type.");

    // bl2vr: plain shaders (no stream output, no tessellation limits) from the disk cache
    bool cacheable = !passthroughShader && !pDxbcModuleInfo->tess && !pDxbcModuleInfo->xfb
      && dumpPath.size() == 0 && SpirvDiskCache::get().enabled();
    std::string ckey = cacheable ? spvcKey(name, pDxbcModuleInfo->options) : std::string();
    if (cacheable)
      m_shader = SpirvDiskCache::get().load(ckey);
    if (m_shader == nullptr) {
      m_shader = passthroughShader
        ? module.compilePassthroughShader(*pDxbcModuleInfo, name)
        : module.compile                 (*pDxbcModuleInfo, name);
      if (cacheable)
        SpirvDiskCache::get().store(ckey, m_shader);
    }
    m_shader->setShaderKey(*pShaderKey);
    
    if (dumpPath.size() != 0) {
#ifdef _WIN32
      std::ofstream dumpStream(
        str::tows(str::format(dumpPath, "/", name, ".spv").c_str()).c_str(),
        std::ios_base::binary | std::ios_base::trunc);
#else
      std::ofstream dumpStream(
        str::format(dumpPath, "/", name, ".spv").c_str(),
        std::ios_base::binary | std::ios_base::trunc);
#endif
      
      m_shader->dump(dumpStream);
    }
    
    // Create shader constant buffer if necessary
    if (m_shader->shaderConstants().data() != nullptr) {
      DxvkBufferCreateInfo info;
      info.size   = m_shader->shaderConstants().sizeInBytes();
      info.usage  = VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
      info.stages = util::pipelineStages(m_shader->stage());
      info.access = VK_ACCESS_UNIFORM_READ_BIT;
      
      VkMemoryPropertyFlags memFlags
        = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT
        | VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT
        | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
      
      m_buffer = pDevice->GetDXVKDevice()->createBuffer(info, memFlags);

      std::memcpy(m_buffer->mapPtr(0),
        m_shader->shaderConstants().data(),
        m_shader->shaderConstants().sizeInBytes());
    }

    pDevice->GetDXVKDevice()->registerShader(m_shader);
  }

  
  D3D11ShaderModuleSet:: D3D11ShaderModuleSet() { }
  D3D11ShaderModuleSet::~D3D11ShaderModuleSet() { }
  
  
  HRESULT D3D11ShaderModuleSet::GetShaderModule(
          D3D11Device*        pDevice,
    const DxvkShaderKey*      pShaderKey,
    const DxbcModuleInfo*     pDxbcModuleInfo,
    const void*               pShaderBytecode,
          size_t              BytecodeLength,
          D3D11CommonShader*  pShader) {
    // Use the shader's unique key for the lookup
    { std::unique_lock<dxvk::mutex> lock(m_mutex);
      
      auto entry = m_modules.find(*pShaderKey);
      if (entry != m_modules.end()) {
        *pShader = entry->second;
        return S_OK;
      }
    }
    
    // This shader has not been compiled yet, so we have to create a
    // new module. This takes a while, so we won't lock the structure.
    D3D11CommonShader module;
    
    try {
      module = D3D11CommonShader(pDevice, pShaderKey,
        pDxbcModuleInfo, pShaderBytecode, BytecodeLength);
    } catch (const DxvkError& e) {
      Logger::err(e.message());
      return E_INVALIDARG;
    }
    
    // Insert the new module into the lookup table. If another thread
    // has compiled the same shader in the meantime, we should return
    // that object instead and discard the newly created module.
    { std::unique_lock<dxvk::mutex> lock(m_mutex);
      
      auto status = m_modules.insert({ *pShaderKey, module });
      if (!status.second) {
        *pShader = status.first->second;
        return S_OK;
      }
    }
    
    *pShader = std::move(module);
    return S_OK;
  }
  
}
