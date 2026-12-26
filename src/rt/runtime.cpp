#include "krdtl/runtime.h"
#include "svc_thread.cpp"  // Include the thread SVC implementation

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>
#include <lz4frame.h>

extern "C" {
uint64_t sr_rt_load(void* ctx, uint64_t addr, uint32_t size, int sign_extend);
void sr_rt_store(void* ctx, uint64_t addr, uint64_t value, uint32_t size);
const char* sr_rt_romfs_path(void);
}

namespace kr {
bool sr_rt_query_memory(u64 addr, u64* base, u64* size, u32* type, u32* perm);
}

namespace {

using GuestFunction = void (*)(kr::SrCpuState*);

std::mutex g_function_mutex;
std::unordered_map<uint64_t, GuestFunction> g_functions;

constexpr uint64_t kGuestTlsCenter = 0x7E00000000ULL;
constexpr uint64_t kGuestTlsHalf = 0x40000ULL;
alignas(16) unsigned char g_guest_tls[0x80000];

GuestFunction FindGuestFunction(uint64_t addr) {
    std::lock_guard<std::mutex> lock(g_function_mutex);
    auto it = g_functions.find(addr);
    return it == g_functions.end() ? nullptr : it->second;
}

void RegisterGuestFunction(uint64_t addr, GuestFunction fn) {
    if (fn == nullptr) return;
    std::lock_guard<std::mutex> lock(g_function_mutex);
    g_functions[addr] = fn;
}

uint64_t NowTicks() {
    const auto now = std::chrono::steady_clock::now().time_since_epoch();
    const uint64_t ns = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(now).count());
    return ns * 192ULL / 10000ULL;  // 19.2 MHz CNTPCT
}

constexpr uint64_t kGuestHeapBase = 0x6000000000ULL;
uint64_t g_guest_heap_size = 0;

alignas(0x1000) unsigned char g_fake_winbuf[0x1000];
uint64_t FakeWsiBuffer() {
    static uint64_t base = 0;
    if (base == 0) {
        std::memset(g_fake_winbuf, 0, sizeof(g_fake_winbuf));
        if (::sr_guest_memory_map(0x6E000000ULL, g_fake_winbuf, 0x1000, 1)) {
            base = 0x6E000000ULL;
            auto put32 = [&](uint64_t off, uint32_t v) {
                std::memcpy(g_fake_winbuf + off, &v, sizeof(v));
            };
            auto put64 = [&](uint64_t off, uint64_t v) {
                std::memcpy(g_fake_winbuf + off, &v, sizeof(v));
            };
            const uint64_t handle = base + 0x200ULL;
            const uint64_t inner = base + 0x400ULL;
            const uint64_t fence_obj = base + 0x500ULL;
            // Fake ANativeWindowBuffer (GraphicBuffer's native base at +0x10).
            put32(0x00, 0x5F626672u);  // common.magic
            put32(0x04, 0x000000A8u);  // common.version
            put64(0x28, base + 0x100ULL);  // common.incRef
            put64(0x30, base + 0x108ULL);  // common.decRef
            put32(0x38, 1280u);  // width
            put32(0x3C, 720u);   // height
            put32(0x40, 1280u);  // stride
            put32(0x44, 1u);     // format (RGBA_8888)
            put32(0x48, 0u);     // usage
            put64(0x60, handle); // buffer_handle_t
            // Fake gralloc handle (magic checked by nvgr_is_valid).
            put32(0x200 + 0x18, 0xDAFFCAFFu);
            put32(0x200 + 0x20, 0u);
            put32(0x200 + 0x24, 0u);
            put32(0x200 + 0x28, 1u);
            put32(0x200 + 0x2C, 0u);
            put32(0x200 + 0x30, 1280u);
            put32(0x200 + 0x38, 1u);
            put64(0x200 + 0x148, inner);
            // Minimal gralloc-private state; nvgr_get_surfaces returns
            // inner+0x60 (base+0x460) as the surface descriptor.
            put64(0x400 + 0x40, fence_obj);
            put64(0x400 + 0x60, base + 0x600ULL);
            put32(0x400 + 0x68, 0u);
            put32(0x400 + 0x70, 0u);
            put32(0x500 + 0x00, 0xB00BD00Du);
            // Descriptor IDs must match the registered output slot.
            put32(0x460 + 0x18, 8u);  // surface/window id
            put32(0x460 + 0x1C, 0u);  // layer id
        }
    }
    return base;
}
void HleIncRef(kr::SrCpuState* cpu) {
    cpu->x[0] = 0;
}
void HleNvgrGetFence(kr::SrCpuState* cpu) {
    if (cpu->x[1] >= 0x100000ULL) {
        ::sr_rt_store(cpu, cpu->x[1], 0xFFFFFFFFULL, 4);
    }
    cpu->x[0] = 0;
}
void HleWsiDequeue(kr::SrCpuState* cpu) {
    const uint64_t buf = FakeWsiBuffer();
    if (buf != 0) {
        if (cpu->x[1] >= 0x100000ULL) ::sr_rt_store(cpu, cpu->x[1], buf, 8);
        if (cpu->x[2] >= 0x100000ULL) ::sr_rt_store(cpu, cpu->x[2], 0xFFFFFFFFULL, 4);
        cpu->x[0] = 0;
    } else {
        cpu->x[0] = 0xFFFFFFFFULL;
    }
}

} // namespace

namespace kr {

extern const char* g_lookup_kind;

using sr::common::u8;

u64 sr_ldr64(SrCpuState* cpu, SrMemory* mem, u64 addr) {
    u64 value = 0;
    if (mem->read) {
        mem->read(mem, addr, &value, 8);
    } else if (mem->base) {
        // Flat memory model: guest address = host address offset
        u8* ptr = static_cast<u8*>(mem->base) + addr;
        if (addr + 8 <= mem->size) {
            std::memcpy(&value, ptr, 8);
        }
    }
    return value;
}

void sr_str64(SrCpuState* cpu, SrMemory* mem, u64 addr, u64 value) {
    if (mem->write) {
        mem->write(mem, addr, &value, 8);
    } else if (mem->base) {
        // Flat memory model: guest address = host address offset
        u8* ptr = static_cast<u8*>(mem->base) + addr;
        if (addr + 8 <= mem->size) {
            std::memcpy(ptr, &value, 8);
        }
    }
}


GuestFunction sr_rt_lookup_target(SrCpuState* cpu, u64 target) {
    GuestFunction fn = FindGuestFunction(target);
    if (fn) {
        if (cpu && target == 0x7101e871c0ULL) {
            cpu->pc = target;
            return &HleWsiDequeue;
        }
        if (cpu && target == 0x7101e4b670ULL) {
            cpu->pc = target;
            return &HleNvgrGetFence;
        }
        if (cpu) cpu->pc = target;
        return fn;
    }

    if ((target == 0x6E000100ULL || target == 0x6E000108ULL) && cpu) {
        cpu->pc = target;
        return &HleIncRef;
    }
    static int unresolved_logs = 0;
    if (unresolved_logs++ < 64) {
        std::fprintf(stderr,
                     "KRTDLRecomp: unresolved call target 0x%llx (from pc 0x%llx)\n",
                     static_cast<unsigned long long>(target),
                     static_cast<unsigned long long>(cpu ? cpu->pc : 0));
    }

    // Record the unresolved target. Generated code already set LR for calls;
    // synthesize LR only when no caller has set one.
    if (cpu) {
        if (cpu->x[30] == 0) cpu->x[30] = cpu->pc + 4;
        cpu->pc = target;
    }
    return nullptr;
}

const char* g_lookup_kind = "?";

// Temporary HLE domain object tracking for CMIF service emulation.
enum ObjKind : u32 {
    K_UNKNOWN = 0,
    K_APP_SERVICE,
    K_APP_PROXY,
    K_COMMON,
    K_SELF,
    K_WINDOW,
    K_AUDIO,
    K_DISPLAY,
    K_WINDING,
    K_LIB_CREATOR,
    K_APP_FUNCS,
    K_DEBUG_FUNCS,
    K_LM_SERVICE,
    K_LOGGER,
    K_FS_PROXY,
    K_TIME_SERVICE,
    K_PCTL_FACTORY,
    K_PCTL_SERVICE,
    K_STORAGE,
    K_HID_SERVER,
    K_APPLET_RESOURCE,
    K_AUDIO_MANAGER,
    K_AUDIO_RENDERER,
    K_AUDIO_DEVICE,
    K_VI_MGR_ROOT,
    K_VI_SYS_ROOT,
    K_VI_APP_ROOT,
    K_VI_APP_DISPLAY,
    K_VI_SYS_DISPLAY,
    K_VI_MGR_DISPLAY,
    K_VI_HOSBINDER,
    K_NVDRV,
    K_APM_MANAGER,
    K_APM_SESSION,
    K_BSD,
    K_NFP_USER,
    K_NFP_USER_OBJ,
    K_PL,
};
static std::unordered_map<u32, ObjKind> g_domain_objects;
static std::unordered_map<u32, ObjKind> g_handle_kind;
static std::unordered_map<u32, u32> g_handle_root_obj;
static std::unordered_map<u32, bool> g_handle_domain;
static u32 g_next_obj_id = 0x4000;
static u32 g_next_move_handle = 0x6000;
static u32 g_next_event_handle = 0x5000;
static u32 g_next_shmem_handle = 0x7000;
struct HleEventState {
    std::atomic<bool> signaled{false};
};
static std::mutex g_event_mutex;
static std::unordered_map<u32, std::shared_ptr<HleEventState>> g_events;
static u32 hle_new_event(bool signaled = false) {
    const u32 handle = g_next_event_handle++;
    auto state = std::make_shared<HleEventState>();
    state->signaled.store(signaled);
    std::lock_guard<std::mutex> lk(g_event_mutex);
    g_events[handle] = state;
    return handle;
}
static std::shared_ptr<HleEventState> hle_find_event(u32 handle) {
    std::lock_guard<std::mutex> lk(g_event_mutex);
    auto it = g_events.find(handle);
    return it == g_events.end() ? nullptr : it->second;
}
static void hle_set_event(u32 handle, bool signaled) {
    auto st = hle_find_event(handle);
    if (st) st->signaled.store(signaled);
}
static bool hle_reset_event(u32 handle) {
    auto st = hle_find_event(handle);
    if (!st) return false;
    st->signaled.store(false);
    return true;
}
static u32 hle_new_object(ObjKind kind) {
    const u32 id = g_next_obj_id++;
    g_domain_objects[id] = kind;
    return id;
}
static ObjKind hle_object_kind(u32 id) {
    auto it = g_domain_objects.find(id);
    return it == g_domain_objects.end() ? K_UNKNOWN : it->second;
}
static ObjKind hle_service_kind(const char* name) {
    if (std::strcmp(name, "lm") == 0) return K_LM_SERVICE;
    if (std::strcmp(name, "appletOE") == 0) return K_APP_SERVICE;
    if (std::strcmp(name, "fsp-srv") == 0) return K_FS_PROXY;
    if (std::strcmp(name, "time:u") == 0) return K_TIME_SERVICE;
    if (std::strncmp(name, "pctl", 4) == 0) return K_PCTL_FACTORY;
    if (std::strcmp(name, "hid") == 0) return K_HID_SERVER;
    if (std::strcmp(name, "audren:u") == 0) return K_AUDIO_MANAGER;
    if (std::strcmp(name, "vi:m") == 0) return K_VI_MGR_ROOT;
    if (std::strcmp(name, "vi:s") == 0) return K_VI_SYS_ROOT;
    if (std::strcmp(name, "vi:u") == 0) return K_VI_APP_ROOT;
    if (std::strcmp(name, "nvdrv") == 0) return K_NVDRV;
    if (std::strcmp(name, "apm") == 0) return K_APM_MANAGER;
    if (std::strcmp(name, "bsd:u") == 0 || std::strcmp(name, "bsd:s") == 0) return K_BSD;
    if (std::strcmp(name, "nfp:user") == 0) return K_NFP_USER;
    if (std::strcmp(name, "pl:u") == 0) return K_PL;
    return K_UNKNOWN;
}

struct RomfsSegment {
    u64 image_off = 0;
    u64 size = 0;
    const std::vector<u8>* mem = nullptr;
    std::string host_path;
};

// Read-only ROM file system image built from the extracted RomFS directory.
// File data is served directly from the host files on demand; only metadata
// lives in memory.
struct VirtualRomfs {
    bool attempted = false;
    bool ok = false;
    std::string root;
    u64 image_size = 0;
    std::vector<u8> header;
    std::vector<u8> dir_hash, dir_meta, file_hash, file_meta;
    std::vector<RomfsSegment> segments;

    static void Put32(std::vector<u8>& b, size_t off, u32 v) {
        if (off + 4 > b.size()) return;
        b[off + 0] = static_cast<u8>(v);
        b[off + 1] = static_cast<u8>(v >> 8);
        b[off + 2] = static_cast<u8>(v >> 16);
        b[off + 3] = static_cast<u8>(v >> 24);
    }
    static void Put64(std::vector<u8>& b, size_t off, u64 v) {
        Put32(b, off, static_cast<u32>(v));
        Put32(b, off + 4, static_cast<u32>(v >> 32));
    }
    static u64 AlignUp(u64 v, u64 a) { return (v + a - 1) / a * a; }
    static u32 RomfsHash(u32 parent, const std::string& name) {
        u32 h = parent ^ 123456789u;
        for (unsigned char c : name) {
            h = (h >> 5) | (h << 27);
            h ^= static_cast<u32>(c);
        }
        return h;
    }
    static u32 BucketCount(u32 n) {
        if (n < 3) return 3;
        if (n < 19) return n | 1u;
        u32 c = n;
        for (;;) {
            bool good = true;
            for (u32 p : {2u, 3u, 5u, 7u, 11u, 13u, 17u}) {
                if (c % p == 0) {
                    good = false;
                    break;
                }
            }
            if (good) return c;
            ++c;
        }
    }

    void Build() {
        attempted = true;
        const char* romfs_path = sr_rt_romfs_path();
        root = romfs_path ? romfs_path : "";
        if (root.empty()) {
            std::fprintf(stderr, "KRTDLRecomp: romfs: no RomFS directory (set KRTDL_ROMFS_PATH)\n");
            return;
        }
        namespace fsx = std::filesystem;
        std::error_code root_ec;
        if (!fsx::is_directory(root, root_ec)) {
            std::fprintf(stderr, "KRTDLRecomp: romfs: directory not found: %s\n", root.c_str());
            return;
        }

        struct DirInfo {
            std::string name;
            u32 parent = 0;
            u32 meta = 0;
            std::vector<u32> child_dirs;
            std::vector<u32> child_files;
        };
        struct FileInfo {
            std::string name;
            std::string host;
            u32 parent = 0;
            u32 meta = 0;
            u64 size = 0;
            u64 data_off = 0;
        };
        std::vector<DirInfo> dirs;
        std::vector<FileInfo> files;
        dirs.push_back(DirInfo{});

        std::function<void(u32, const std::string&)> scan =
            [&](u32 di, const std::string& host) {
                std::vector<fsx::directory_entry> entries;
                std::error_code iter_ec;
                for (fsx::directory_iterator it(host, iter_ec), end;
                     !iter_ec && it != end; it.increment(iter_ec)) {
                    entries.push_back(*it);
                }
                if (iter_ec) {
                    std::fprintf(stderr, "KRTDLRecomp: romfs: scan error at %s: %s\n",
                                 host.c_str(), iter_ec.message().c_str());
                }
                std::sort(entries.begin(), entries.end(),
                          [](const fsx::directory_entry& a, const fsx::directory_entry& b) {
                              return a.path().filename().string() <
                                     b.path().filename().string();
                          });
                for (const auto& e : entries) {
                    const std::string name = e.path().filename().string();
                    std::error_code ec;
                    if (e.is_directory(ec)) {
                        const u32 idx = static_cast<u32>(dirs.size());
                        DirInfo d;
                        d.name = name;
                        d.parent = di;
                        dirs.push_back(d);
                        dirs[di].child_dirs.push_back(idx);
                        scan(idx, e.path().string());
                    } else if (e.is_regular_file(ec)) {
                        const u64 sz = e.file_size(ec);
                        FileInfo f;
                        f.name = name;
                        f.host = e.path().string();
                        f.parent = di;
                        f.size = ec ? 0 : sz;
                        const u32 idx = static_cast<u32>(files.size());
                        files.push_back(f);
                        dirs[di].child_files.push_back(idx);
                    }
                }
            };
        scan(0, root);

        u64 dir_meta_size = 0;
        for (auto& d : dirs) {
            d.meta = static_cast<u32>(dir_meta_size);
            dir_meta_size += AlignUp(0x18 + d.name.size(), 4);
        }
        u64 file_meta_size = 0;
        for (auto& f : files) {
            f.meta = static_cast<u32>(file_meta_size);
            file_meta_size += AlignUp(0x20 + f.name.size(), 4);
        }
        if (dir_meta_size > 0x7FFFFFFFull || file_meta_size > 0x7FFFFFFFull) {
            std::fprintf(stderr, "KRTDLRecomp: romfs: metadata too large\n");
            return;
        }
        dir_meta.assign(static_cast<size_t>(dir_meta_size), 0);
        file_meta.assign(static_cast<size_t>(file_meta_size), 0);

        for (u32 i = 0; i < static_cast<u32>(dirs.size()); ++i) {
            const DirInfo& d = dirs[i];
            const u32 base = d.meta;
            Put32(dir_meta, base + 0, i == 0 ? 0u : dirs[d.parent].meta);
            u32 sib = 0xFFFFFFFFu;
            if (i != 0) {
                const auto& sibs = dirs[d.parent].child_dirs;
                for (size_t k = 0; k + 1 < sibs.size(); ++k) {
                    if (sibs[k] == i) {
                        sib = dirs[sibs[k + 1]].meta;
                        break;
                    }
                }
            }
            Put32(dir_meta, base + 4, sib);
            Put32(dir_meta, base + 8,
                  d.child_dirs.empty() ? 0xFFFFFFFFu : dirs[d.child_dirs[0]].meta);
            Put32(dir_meta, base + 12,
                  d.child_files.empty() ? 0xFFFFFFFFu : files[d.child_files[0]].meta);
            Put32(dir_meta, base + 16, 0xFFFFFFFFu);
            Put32(dir_meta, base + 20, static_cast<u32>(d.name.size()));
            if (!d.name.empty()) {
                std::memcpy(dir_meta.data() + base + 0x18, d.name.data(), d.name.size());
            }
        }
        for (u32 i = 0; i < static_cast<u32>(files.size()); ++i) {
            const FileInfo& f = files[i];
            const u32 base = f.meta;
            Put32(file_meta, base + 0, dirs[f.parent].meta);
            u32 sib = 0xFFFFFFFFu;
            const auto& sibs = dirs[f.parent].child_files;
            for (size_t k = 0; k + 1 < sibs.size(); ++k) {
                if (sibs[k] == i) {
                    sib = files[sibs[k + 1]].meta;
                    break;
                }
            }
            Put32(file_meta, base + 4, sib);
            Put64(file_meta, base + 8, 0);
            Put64(file_meta, base + 16, f.size);
            Put32(file_meta, base + 24, 0xFFFFFFFFu);
            Put32(file_meta, base + 28, static_cast<u32>(f.name.size()));
            if (!f.name.empty()) {
                std::memcpy(file_meta.data() + base + 0x20, f.name.data(), f.name.size());
            }
        }

        const u32 dir_buckets = BucketCount(static_cast<u32>(dirs.size() - 1));
        dir_hash.assign(static_cast<size_t>(dir_buckets) * 4, 0xFF);
        for (u32 i = 0; i < static_cast<u32>(dirs.size()); ++i) {
            DirInfo& d = dirs[i];
            const u32 bucket = RomfsHash(dirs[d.parent].meta, d.name) % dir_buckets;
            u32 head = 0;
            std::memcpy(&head, dir_hash.data() + static_cast<size_t>(bucket) * 4, 4);
            Put32(dir_meta, d.meta + 16, head);
            Put32(dir_hash, static_cast<size_t>(bucket) * 4, d.meta);
        }
        const u32 file_buckets = BucketCount(static_cast<u32>(files.size()));
        file_hash.assign(static_cast<size_t>(file_buckets) * 4, 0xFF);
        for (u32 i = 0; i < static_cast<u32>(files.size()); ++i) {
            FileInfo& f = files[i];
            const u32 bucket = RomfsHash(dirs[f.parent].meta, f.name) % file_buckets;
            u32 head = 0;
            std::memcpy(&head, file_hash.data() + static_cast<size_t>(bucket) * 4, 4);
            Put32(file_meta, f.meta + 24, head);
            Put32(file_hash, static_cast<size_t>(bucket) * 4, f.meta);
        }

        u64 data_cursor = 0;
        for (auto& f : files) {
            data_cursor = AlignUp(data_cursor, 0x10);
            f.data_off = data_cursor;
            Put64(file_meta, f.meta + 8, f.data_off);
            data_cursor += f.size;
        }
        const u64 dir_hash_off = 0x50;
        const u64 dir_meta_off = AlignUp(dir_hash_off + dir_hash.size(), 4);
        const u64 file_hash_off = AlignUp(dir_meta_off + dir_meta.size(), 4);
        const u64 file_meta_off = AlignUp(file_hash_off + file_hash.size(), 4);
        const u64 file_data_off = AlignUp(file_meta_off + file_meta.size(), 0x10);
        image_size = file_data_off + data_cursor;

        header.assign(0x50, 0);
        Put64(header, 0x00, 0x50);
        Put64(header, 0x08, dir_hash_off);
        Put64(header, 0x10, dir_hash.size());
        Put64(header, 0x18, dir_meta_off);
        Put64(header, 0x20, dir_meta.size());
        Put64(header, 0x28, file_hash_off);
        Put64(header, 0x30, file_hash.size());
        Put64(header, 0x38, file_meta_off);
        Put64(header, 0x40, file_meta.size());
        Put64(header, 0x48, file_data_off);

        segments.clear();
        auto add_mem = [&](u64 off, const std::vector<u8>& v) {
            if (!v.empty()) {
                segments.push_back(RomfsSegment{off, v.size(), &v, {}});
            }
        };
        add_mem(0, header);
        add_mem(dir_hash_off, dir_hash);
        add_mem(dir_meta_off, dir_meta);
        add_mem(file_hash_off, file_hash);
        add_mem(file_meta_off, file_meta);
        for (const auto& f : files) {
            if (f.size == 0) continue;
            segments.push_back(RomfsSegment{file_data_off + f.data_off, f.size, nullptr, f.host});
        }
        std::sort(segments.begin(), segments.end(),
                  [](const RomfsSegment& a, const RomfsSegment& b) {
                      return a.image_off < b.image_off;
                  });
        ok = true;
    }

    bool Read(u64 off, u64 len, u8* dst) const {
        if (!ok) return false;
        if (off > image_size || len > image_size - off) return false;
        if (len == 0) return true;
        std::memset(dst, 0, static_cast<size_t>(len));
        const u64 end = off + len;
        for (const RomfsSegment& seg : segments) {
            const u64 seg_end = seg.image_off + seg.size;
            if (seg_end <= off) continue;
            if (seg.image_off >= end) break;
            const u64 start = seg.image_off > off ? seg.image_off : off;
            const u64 stop = seg_end < end ? seg_end : end;
            const u64 n = stop - start;
            const u64 src_off = start - seg.image_off;
            const u64 dst_off = start - off;
            if (n > 0x40000000ULL) return false;
            if (seg.mem != nullptr) {
                std::memcpy(dst + dst_off, seg.mem->data() + src_off, static_cast<size_t>(n));
            } else {
                FILE* f = std::fopen(seg.host_path.c_str(), "rb");
                if (!f) return false;
#ifdef _WIN32
                const bool seek_ok = _fseeki64(f, static_cast<long long>(src_off), SEEK_SET) == 0;
#else
                const bool seek_ok = fseeko(f, static_cast<off_t>(src_off), SEEK_SET) == 0;
#endif
                const size_t got = seek_ok
                    ? std::fread(dst + dst_off, 1, static_cast<size_t>(n), f)
                    : 0;
                std::fclose(f);
                if (got != static_cast<size_t>(n)) return false;
            }
        }
        return true;
    }
};

// nn::pl shared system font (pl:u service).
// The System-* font collections load a console shared font instead of a
// RomFS file. Serve a BFTTF font from the game's own RomFS here.
static std::vector<u8> g_pl_font_blob;
static bool g_pl_font_loaded = false;
static u32 g_pl_font_handle = 0;

static void EnsurePlSharedFont() {
    if (g_pl_font_loaded) return;
    g_pl_font_loaded = true;
    const char* root_c = sr_rt_romfs_path();
    std::string root = root_c ? root_c : "";
    if (root.empty()) return;
    const std::string path = root + "/font/ScalableFontBin/AsiaKRKT-R.bfttf.cmp";
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) {
        std::fprintf(stderr, "KRTDLRecomp: pl: shared font file missing: %s\n", path.c_str());
        return;
    }
    std::fseek(f, 0, SEEK_END);
    const long fsz = std::ftell(f);
    std::fseek(f, 0, SEEK_SET);
    if (fsz < 8) {
        std::fclose(f);
        return;
    }
    std::vector<u8> raw(static_cast<size_t>(fsz));
    const size_t got = std::fread(raw.data(), 1, raw.size(), f);
    std::fclose(f);
    if (got != raw.size()) return;
    const u32 out_size = static_cast<u32>(raw[0]) | (static_cast<u32>(raw[1]) << 8) |
                         (static_cast<u32>(raw[2]) << 16) | (static_cast<u32>(raw[3]) << 24);
    if (out_size < 16 || out_size > 64u * 1024u * 1024u) return;
    std::vector<u8> out(out_size, 0);
    LZ4F_dctx* dctx = nullptr;
    if (LZ4F_isError(LZ4F_createDecompressionContext(&dctx, LZ4F_VERSION))) return;
    size_t src_pos = 4;
    size_t dst_pos = 0;
    size_t ret = 1;
    while (src_pos < raw.size() && dst_pos < out.size() && ret != 0) {
        size_t src_avail = raw.size() - src_pos;
        size_t dst_avail = out.size() - dst_pos;
        ret = LZ4F_decompress(dctx, out.data() + dst_pos, &dst_avail,
                              raw.data() + src_pos, &src_avail, nullptr);
        if (LZ4F_isError(ret)) {
            dst_pos = 0;
            break;
        }
        src_pos += src_avail;
        dst_pos += dst_avail;
    }
    LZ4F_freeDecompressionContext(dctx);
    if (dst_pos != out.size() || out.size() < 8) {
        std::fprintf(stderr, "KRTDLRecomp: pl: shared font decode failed\n");
        return;
    }
    // The pl:u service exposes decoded sfnt bytes: strip the BFTTF header
    // and XOR-decrypt the body (see nn::fontll::ScalableFontEngineHelper::Decode).
    auto rev32 = [](u32 v) {
        return (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
    };
    auto load32le = [](const u8* p) -> u32 {
        return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) |
               (static_cast<u32>(p[2]) << 16) | (static_cast<u32>(p[3]) << 24);
    };
    const u32 w0 = load32le(out.data());
    const bool already_decoded = (w0 == 0x18029a7fu);
    u32 key = 0x49621806u;
    u32 magic = 0x7f9a0218u;
    u32 body_size = static_cast<u32>(out.size() - 8);
    if (!already_decoded) {
        key = (w0 == 0x1a879bd9u) ? 0xa6018502u : 0x49621806u;
        magic = rev32(w0) ^ key;
        body_size = rev32(load32le(out.data() + 4)) ^ key;
    }
    if (magic != 0x7f9a0218u || body_size > out.size() - 8) {
        std::fprintf(stderr, "KRTDLRecomp: pl: shared font header invalid\n");
        return;
    }
    std::vector<u8> sfnt(out.begin() + 8, out.begin() + 8 + body_size);
    if (!already_decoded) {
        const u8 kb[4] = {static_cast<u8>(key >> 24), static_cast<u8>(key >> 16),
                          static_cast<u8>(key >> 8), static_cast<u8>(key)};
        for (size_t i = 0; i < sfnt.size(); ++i) sfnt[i] ^= kb[i & 3];
    }
    g_pl_font_blob = std::move(sfnt);
}

VirtualRomfs& GetVirtualRomfs() {
    static VirtualRomfs* romfs = new VirtualRomfs();
    if (!romfs->attempted) romfs->Build();
    return *romfs;
}

// ---------------------------------------------------------------------------
// Guest threads and process-wide synchronization.
// Guest code runs cooperatively under g_exec_mutex; blocking SVCs release it
// while their host thread sleeps so another guest thread can run.
// ---------------------------------------------------------------------------
namespace GuestThreading {

struct GuestThread {
    u32 handle = 1;
    SrCpuState* cpu = nullptr;
    u64 entry = 0;
    u64 arg = 0;
    bool exited = false;
    std::thread host;
    std::condition_variable cv;
    bool wake = false;
    u32 wait_result = 0;
    u64 wait_mutex = 0;
    u64 wait_key = 0;
    u32 wait_tag = 0;
    bool in_mutex_queue = false;
    u64 addr_wait_addr = 0;
    bool addr_woken = false;
    u32 addr_result = 0;
};

std::mutex g_exec_mutex;
thread_local bool t_exec_held = false;
thread_local GuestThread* t_current_thread = nullptr;
std::mutex g_sched_mutex;
std::unordered_map<u32, std::unique_ptr<GuestThread>> g_threads;
std::vector<GuestThread*> g_mutex_waiters;
std::vector<GuestThread*> g_cv_waiters;
std::vector<GuestThread*> g_addr_waiters;
constexpr u32 kHandleWaitMask = 0x40000000u;
u32 g_next_thread_handle = 0x8000;
u32 g_tls_slots = 0;
constexpr u64 kThreadTlsBase = 0x7E10000000ULL;
constexpr u64 kThreadTlsStride = 0x5000ULL;

std::atomic<u32> g_exec_holder{0};

void AcquireExec() {
    if (!t_exec_held) {
        g_exec_mutex.lock();
        t_exec_held = true;
        g_exec_holder.store(t_current_thread ? t_current_thread->handle : 1u);
    }
}

void ReleaseExec() {
    if (t_exec_held) {
        g_exec_holder.store(0);
        t_exec_held = false;
        g_exec_mutex.unlock();
    }
}

void ExecUnlock() { ReleaseExec(); }

void ExecRelock() { AcquireExec(); }

void ExecPause(std::chrono::nanoseconds dur) {
    ExecUnlock();
    std::this_thread::sleep_for(dur);
    ExecRelock();
}

GuestThread* CurrentThread(SrCpuState* cpu) {
    if (!t_current_thread) {
        auto t = std::make_unique<GuestThread>();
        GuestThread* p = t.get();
        p->handle = 1;
        p->cpu = cpu;
        {
            std::lock_guard<std::mutex> lk(g_sched_mutex);
            g_threads[p->handle] = std::move(t);
        }
        t_current_thread = p;
    }
    return t_current_thread;
}

GuestThread* FindThread(u32 handle) {
    std::lock_guard<std::mutex> lk(g_sched_mutex);
    auto it = g_threads.find(handle);
    return it == g_threads.end() ? nullptr : it->second.get();
}

void RemoveFrom(std::vector<GuestThread*>& v, GuestThread* t) {
    v.erase(std::remove(v.begin(), v.end(), t), v.end());
}

void HandoffMutexLocked(SrCpuState* cpu, u64 addr) {
    GuestThread* next = nullptr;
    for (GuestThread* t : g_mutex_waiters) {
        if (t->wait_mutex == addr) { next = t; break; }
    }
    if (!next) {
        ::sr_rt_store(cpu, addr, 0, 4);
        return;
    }
    bool more = false;
    for (GuestThread* t : g_mutex_waiters) {
        if (t != next && t->wait_mutex == addr) { more = true; break; }
    }
    RemoveFrom(g_mutex_waiters, next);
    next->in_mutex_queue = false;
    const u32 word = next->wait_tag | (more ? kHandleWaitMask : 0u);
    ::sr_rt_store(cpu, addr, word, 4);
    next->wake = true;
    next->wait_result = 0;
    next->cv.notify_all();
}

void CreateGuestThread(SrCpuState* cpu) {
    const u64 entry = cpu->x[1];
    const u64 arg = cpu->x[2];
    const u64 sp = cpu->x[3];
    auto t = std::make_unique<GuestThread>();
    const u32 handle = g_next_thread_handle++;
    t->handle = handle;
    t->entry = entry;
    t->arg = arg;
    auto* ncpu = new SrCpuState();
    std::memset(ncpu, 0, sizeof(SrCpuState));
    ncpu->pc = entry;
    ncpu->x[0] = arg;
    ncpu->sp = sp & ~0xFULL;
    ncpu->x[30] = 0;
    const u32 slot = g_tls_slots++;
    const u64 guest_slot = kThreadTlsBase + static_cast<u64>(slot) * kThreadTlsStride;
    unsigned char* host_slot = static_cast<unsigned char*>(std::calloc(1, static_cast<size_t>(kThreadTlsStride)));
    if (host_slot != nullptr) {
        ::sr_guest_memory_map(guest_slot, host_slot, kThreadTlsStride, 1);
        const u64 tlr = guest_slot;
        const u64 tp = guest_slot + 0x1000ULL + 0x2000ULL;
        std::memcpy(host_slot + 0x1F0, &tp, 8);
        std::memcpy(host_slot + 0x110, &handle, 4);
        ncpu->tpidr_el0 = tp;
        ncpu->tpidrro_el0 = tlr;
    }
    t->cpu = ncpu;
    {
        std::lock_guard<std::mutex> lk(g_sched_mutex);
        g_threads[handle] = std::move(t);
    }
    cpu->x[0] = 0;
    cpu->x[1] = handle;
}

void StartGuestThread(SrCpuState* cpu) {
    const u32 handle = static_cast<u32>(cpu->x[0]);
    GuestThread* t = FindThread(handle);
    if (!t) {
        cpu->x[0] = 0xE401;
        return;
    }
    if (!t->host.joinable()) {
        GuestThread* target = t;
        t->host = std::thread([target]() {
            t_current_thread = target;
            sr_thread_set_cpu_state(target->cpu);
            // Initialize the host-thread exec-lock holder identity lazily via AcquireExec.

            sr_cpu_execute(target->cpu, nullptr, target->cpu->pc);
            {
                std::lock_guard<std::mutex> lk(g_sched_mutex);
                target->exited = true;
            }
            target->cv.notify_all();
        });
        t->host.detach();
    }
    cpu->x[0] = 0;
}

void WaitSynchronization(SrCpuState* cpu) {
    const u32 count = static_cast<u32>(cpu->x[2]);
    if (count == 0 || count > 64) {
        cpu->x[0] = 0xEE01;
        cpu->x[1] = 0;
        return;
    }
    const u64 handles_ptr = cpu->x[1];
    const s64 timeout = static_cast<s64>(cpu->x[3]);
    const u32 first = static_cast<u32>(::sr_rt_load(cpu, handles_ptr, 4, 0));
    GuestThread* target = FindThread(first);
    if (target && target->handle != 1) {
        const auto deadline = timeout > 0
            ? std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout)
            : std::chrono::steady_clock::time_point::max();
        for (;;) {
            {
                std::lock_guard<std::mutex> lk(g_sched_mutex);
                if (target->exited) { cpu->x[0] = 0; cpu->x[1] = 0; return; }
            }
            if (timeout == 0 ||
                (timeout > 0 && std::chrono::steady_clock::now() >= deadline)) {
                cpu->x[0] = 0xEA01;
                cpu->x[1] = 0;
                return;
            }
            ExecPause(std::chrono::milliseconds(1));
        }
    }
    // Event handles: wait until signaled or timeout.
    if (first >= 0x5000u && first < 0x6000u) {
        auto ev = hle_find_event(first);
        const auto deadline = timeout > 0
            ? std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout)
            : std::chrono::steady_clock::time_point::max();
        for (;;) {
            if (ev && ev->signaled.load()) {
                ev->signaled.store(false);
                cpu->x[0] = 0;
                cpu->x[1] = 0;
                return;
            }
            if (timeout == 0 ||
                (timeout > 0 && std::chrono::steady_clock::now() >= deadline)) {
                cpu->x[0] = 0xEA01;
                cpu->x[1] = 0;
                return;
            }
            auto wait_ns = std::chrono::milliseconds(2);
            if (timeout > 0) {
                auto rem = deadline - std::chrono::steady_clock::now();
                if (rem < wait_ns) wait_ns = std::chrono::duration_cast<std::chrono::milliseconds>(rem);
                if (wait_ns.count() <= 0) wait_ns = std::chrono::milliseconds(1);
            }
            ExecPause(wait_ns);
        }
    }
    cpu->x[0] = 0;
    cpu->x[1] = 0;
}

void ArbitrateLock(SrCpuState* cpu) {
    const u32 owner_tag = static_cast<u32>(cpu->x[0]);
    const u64 addr = cpu->x[1];
    const u32 self_tag = static_cast<u32>(cpu->x[2]);
    GuestThread* t = CurrentThread(cpu);
    std::unique_lock<std::mutex> lk(g_sched_mutex);
    const u32 cur = static_cast<u32>(::sr_rt_load(cpu, addr, 4, 0));
    if (cur != (owner_tag | kHandleWaitMask)) {
        lk.unlock();
        cpu->x[0] = 0;
        return;
    }
    t->wake = false;
    t->wait_result = 0;
    t->wait_mutex = addr;
    t->wait_tag = self_tag;
    t->in_mutex_queue = true;
    g_mutex_waiters.push_back(t);
    lk.unlock();
    ExecUnlock();
    lk.lock();
    t->cv.wait(lk, [&] { return t->wake; });
    const u32 res = t->wait_result;
    lk.unlock();
    ExecRelock();
    cpu->x[0] = res;
}

void ArbitrateUnlock(SrCpuState* cpu) {
    const u64 addr = cpu->x[0];
    std::lock_guard<std::mutex> lk(g_sched_mutex);
    HandoffMutexLocked(cpu, addr);
    cpu->x[0] = 0;
}

void WaitProcessWideKeyAtomic(SrCpuState* cpu) {
    const u64 mutex = cpu->x[0];
    const u64 cv_key = cpu->x[1];
    const u32 tag = static_cast<u32>(cpu->x[2]);
    const s64 timeout = static_cast<s64>(cpu->x[3]);
    GuestThread* t = CurrentThread(cpu);
    std::unique_lock<std::mutex> lk(g_sched_mutex);
    t->wake = false;
    t->wait_result = 0;
    t->wait_mutex = mutex;
    t->wait_key = cv_key;
    t->wait_tag = tag;
    t->in_mutex_queue = false;
    g_cv_waiters.push_back(t);
    ::sr_rt_store(cpu, cv_key, 1, 4);
    HandoffMutexLocked(cpu, mutex);
    lk.unlock();
    ExecUnlock();
    lk.lock();
    bool ok = true;
    if (timeout == 0) {
        ok = false;
    } else if (timeout < 0) {
        t->cv.wait(lk, [&] { return t->wake; });
    } else {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::nanoseconds(timeout);
        ok = t->cv.wait_until(lk, deadline, [&] { return t->wake; });
    }
    lk.unlock();
    ExecRelock();
    lk.lock();
    if (!ok && t->wake) ok = true;
    if (!ok) {
        RemoveFrom(g_cv_waiters, t);
        if (t->in_mutex_queue) {
            RemoveFrom(g_mutex_waiters, t);
            t->in_mutex_queue = false;
        }
        bool others = false;
        for (GuestThread* w : g_cv_waiters) {
            if (w->wait_key == cv_key) { others = true; break; }
        }
        if (!others) ::sr_rt_store(cpu, cv_key, 0, 4);
        lk.unlock();
        cpu->x[0] = 0xEA01;
        return;
    }
    const u32 res = t->wait_result;
    lk.unlock();
    cpu->x[0] = res;
}

void SignalProcessWideKey(SrCpuState* cpu) {
    const u64 cv_key = cpu->x[0];
    const s32 count = static_cast<s32>(cpu->x[1]);
    std::lock_guard<std::mutex> lk(g_sched_mutex);
    int n = 0;
    while (count <= 0 || n < count) {
        GuestThread* t = nullptr;
        for (GuestThread* w : g_cv_waiters) {
            if (w->wait_key == cv_key) { t = w; break; }
        }
        if (!t) break;
        RemoveFrom(g_cv_waiters, t);
        ++n;
        const u64 mutex = t->wait_mutex;
        const u32 v = static_cast<u32>(::sr_rt_load(cpu, mutex, 4, 0));
        if (v == 0) {
            ::sr_rt_store(cpu, mutex, t->wait_tag, 4);
            t->wake = true;
            t->wait_result = 0;
            t->cv.notify_all();
        } else {
            if ((v & kHandleWaitMask) == 0) {
                ::sr_rt_store(cpu, mutex, v | kHandleWaitMask, 4);
            }
            if (!t->in_mutex_queue) {
                t->in_mutex_queue = true;
                g_mutex_waiters.push_back(t);
            }
        }
    }
    bool others = false;
    for (GuestThread* w : g_cv_waiters) {
        if (w->wait_key == cv_key) { others = true; break; }
    }
    if (!others) ::sr_rt_store(cpu, cv_key, 0, 4);
    cpu->x[0] = 0;
}

void WaitForAddress(SrCpuState* cpu) {
    const u64 addr = cpu->x[0];
    const u32 arb_type = static_cast<u32>(cpu->x[1]);
    const s32 value = static_cast<s32>(cpu->x[2]);
    const s64 timeout = static_cast<s64>(cpu->x[3]);
    if ((addr & 3) != 0) {
        cpu->x[0] = 0xCC01;
        return;
    }
    if (arb_type > 2) {
        cpu->x[0] = 0xF001;
        return;
    }
    GuestThread* t = CurrentThread(cpu);
    std::unique_lock<std::mutex> lk(g_sched_mutex);
    const s32 v = static_cast<s32>(::sr_rt_load(cpu, addr, 4, 0));
    const bool cond = (arb_type == 2) ? (v == value) : (v < value);
    if (!cond) {
        lk.unlock();
        cpu->x[0] = 0xFA01;
        return;
    }
    if (arb_type == 1) {
        ::sr_rt_store(cpu, addr, static_cast<u32>(v - 1), 4);
    }
    if (timeout == 0) {
        lk.unlock();
        cpu->x[0] = 0xEA01;
        return;
    }
    t->addr_wait_addr = addr;
    t->addr_woken = false;
    t->addr_result = 0;
    g_addr_waiters.push_back(t);
    lk.unlock();
    ExecUnlock();
    lk.lock();
    if (timeout < 0) {
        t->cv.wait(lk, [&] { return t->addr_woken; });
    } else {
        t->cv.wait_for(lk, std::chrono::nanoseconds(timeout), [&] { return t->addr_woken; });
    }
    const bool woken = t->addr_woken;
    if (!woken) RemoveFrom(g_addr_waiters, t);
    const u32 res = woken ? t->addr_result : 0xEA01u;
    lk.unlock();
    ExecRelock();
    cpu->x[0] = res;
}

void SignalToAddress(SrCpuState* cpu) {
    const u64 addr = cpu->x[0];
    const u32 type = static_cast<u32>(cpu->x[1]);
    const s32 value = static_cast<s32>(cpu->x[2]);
    const s32 count = static_cast<s32>(cpu->x[3]);
    if ((addr & 3) != 0) {
        cpu->x[0] = 0xCC01;
        return;
    }
    if (type > 2) {
        cpu->x[0] = 0xF001;
        return;
    }
    std::lock_guard<std::mutex> lk(g_sched_mutex);
    int waiters = 0;
    for (GuestThread* w : g_addr_waiters) {
        if (w->addr_wait_addr == addr) ++waiters;
    }
    u32 result = 0;
    if (type != 0) {
        const s32 cur = static_cast<s32>(::sr_rt_load(cpu, addr, 4, 0));
        if (cur != value) {
            result = 0xFA01;
        } else {
            s32 newv = value + 1;
            if (type == 2) {
                if (count <= 0) {
                    newv = waiters > 0 ? value - 1 : value + 1;
                } else if (waiters == 0) {
                    newv = value + 1;
                } else {
                    const int other = waiters - 1;
                    newv = (other < count) ? value - 1 : value;
                }
            }
            if (newv != value) {
                ::sr_rt_store(cpu, addr, static_cast<u32>(newv), 4);
            }
        }
    }
    if (result == 0) {
        int woken = 0;
        for (auto it = g_addr_waiters.begin();
             it != g_addr_waiters.end() && (count <= 0 || woken < count);) {
            GuestThread* w = *it;
            if (w->addr_wait_addr == addr) {
                it = g_addr_waiters.erase(it);
                w->addr_woken = true;
                w->addr_result = 0;
                w->cv.notify_all();
                ++woken;
            } else {
                ++it;
            }
        }
    }
    cpu->x[0] = result;
}

} // namespace GuestThreading

void sr_rt_call(SrCpuState* cpu, u64 target) {
    g_lookup_kind = "call";
    if (cpu && target == 0x7101eb5eb0ULL) {
        // GPU syncpoint wait: model immediate completion by advancing the
        // syncpoint shim value to the requested target.
        const u64 o = cpu->x[0];
        if (o >= 0x100000ULL) {
            const u32 type = static_cast<u32>(::sr_rt_load(cpu, o + 8, 4, 0));
            const u64 d19 = static_cast<u64>(::sr_rt_load(cpu, o, 8, 0));
            if (type == 2 && d19 >= 0x100000ULL) {
                const u32 idx = static_cast<u32>(::sr_rt_load(cpu, o + 0x10, 4, 0));
                const u32 tgt = static_cast<u32>(::sr_rt_load(cpu, o + 0x14, 4, 0));
                const u64 p1 = static_cast<u64>(::sr_rt_load(cpu, d19 + 0x19e8, 8, 0));
                if (p1 >= 0x100000ULL && (::sr_rt_load(cpu, p1 + 0x10, 1, 0) & 1) == 0) {
                    const u64 base = static_cast<u64>(::sr_rt_load(cpu, p1 + 0x70, 8, 0));
                    if (base >= 0x100000ULL) {
                        const u64 addr = base + static_cast<u64>(idx) * 16ULL;
                        const u32 cur = static_cast<u32>(::sr_rt_load(cpu, addr, 4, 0));
                        if (static_cast<int>(cur) < static_cast<int>(tgt)) {
                            ::sr_rt_store(cpu, addr, tgt, 4);
                        }
                    }
                }
            }
        }
    }
    GuestFunction fn = sr_rt_lookup_target(cpu, target);
    if (fn) fn(cpu);
}

void sr_rt_handle_svc(SrCpuState* cpu, u32 svc_id) {
    if (!cpu) return;
    // The custom thread HLE table used by tests uses 0x40+ IDs. Lower IDs
    // overlap real Horizon SVCs, so only dispatch the extended table here.
    if (svc_id >= 0x40 && sr_rt_dispatch_thread_svc(cpu, svc_id)) {
        return;
    }

    switch (svc_id) {
        case 0x01: {  // SetHeapSize(size=x1) -> W0=result, X1=heap base
            const u64 size = cpu->x[1];
            if (size > 0 && size > g_guest_heap_size) {
                void* host = std::calloc(1, static_cast<size_t>(size));
                if (!host) {
                    std::fprintf(stderr,
                                 "KRTDLRecomp: svcSetHeapSize failed to allocate %llu bytes\n",
                                 static_cast<unsigned long long>(size));
                    cpu->x[0] = 0xD001;  // OutOfMemory
                    break;
                }
                ::sr_guest_memory_map(kGuestHeapBase, host, size, 1);
                g_guest_heap_size = size;
            }
            cpu->x[0] = 0;
            cpu->x[1] = kGuestHeapBase;
            break;
        }
        case 0x13: {  // MapSharedMemory(handle=x0, address=x1, size=x2, perm=w3)
            const u64 addr = cpu->x[1] & ~0xFFFULL;
            const u64 map_size = (cpu->x[2] + 0xFFFULL) & ~0xFFFULL;
            if (map_size != 0 && map_size <= 0x40000000ULL) {
                void* host = std::calloc(1, static_cast<size_t>(map_size));
                if (host && g_pl_font_handle != 0 && cpu->x[0] == g_pl_font_handle) {
                    EnsurePlSharedFont();
                    const size_t n = g_pl_font_blob.size() < map_size ? g_pl_font_blob.size()
                                                                      : static_cast<size_t>(map_size);
                    if (n != 0) std::memcpy(host, g_pl_font_blob.data(), n);
                }
                if (host) {
                    ::sr_guest_memory_map(addr, host, map_size, 1);
                }
            }
            cpu->x[0] = 0;
            break;
        }
        case 0x02:  // SetMemoryPermission
        case 0x03:  // SetMemoryAttribute
        case 0x14:  // UnmapSharedMemory
        case 0x2D:  // UnmapPhysicalMemory
            cpu->x[0] = 0;
            break;
        case 0x04: {  // MapMemory(dst=x0, src=x1, size=x2): alias dst to src pages
            const u64 dst = cpu->x[0] & ~0xFFFULL;
            const u64 src = cpu->x[1] & ~0xFFFULL;
            const u64 size = (cpu->x[2] + 0xFFFULL) & ~0xFFFULL;
            void* host = size != 0
                ? sr_rt_guest_to_host(cpu, src, size, 0)
                : nullptr;
            if (host != nullptr && size <= 0x40000000ULL) {
                ::sr_guest_memory_map(dst, host, size, 1);
                cpu->x[0] = 0;
            } else {
                cpu->x[0] = 0xD401;  // InvalidAddress
            }
            break;
        }
        case 0x05:  // UnmapMemory
            cpu->x[0] = 0;
            break;
        case 0x08: {  // CreateThread(out_handle=x0, func=x1, arg=x2, sp=x3, prio=w4, core=w5)
            GuestThreading::CreateGuestThread(cpu);
            break;
        }
        case 0x09:  // StartThread(handle=x0)
            GuestThreading::StartGuestThread(cpu);
            break;
        case 0x0A:  // ExitThread
            {
                GuestThreading::GuestThread* t = GuestThreading::CurrentThread(cpu);
                std::lock_guard<std::mutex> lk(GuestThreading::g_sched_mutex);
                t->exited = true;
            }
            cpu->x[0] = 0;
            break;
        case 0x0B: {  // SleepThread(ns)
            const s64 ns = static_cast<s64>(cpu->x[0]);
            if (ns > 0) {
                const s64 capped = ns > 100000000LL ? 100000000LL : ns;
                GuestThreading::ExecPause(std::chrono::nanoseconds(capped));
            } else {
                GuestThreading::ExecPause(std::chrono::microseconds(50));
            }
            cpu->x[0] = 0;
            break;
        }
        case 0x0C:  // GetThreadPriority(out=x0, handle=x1) -> W0=result, X1=priority
            cpu->x[0] = 0;
            cpu->x[1] = 0x2C;
            break;
        case 0x0D:  // SetThreadPriority(handle=x0, priority=w1)
            cpu->x[0] = 0;
            break;
        case 0x0E:  // GetThreadCoreMask(out_core=x0, out_mask=x1, handle=x2)
            cpu->x[0] = 0;
            cpu->x[1] = 0;
            cpu->x[2] = 0x3;
            break;
        case 0x0F:  // SetThreadCoreMask(handle=x0, core=w1, mask=x2)
            cpu->x[0] = 0;
            break;
        case 0x2C: {  // MapPhysicalMemory(address=x0, size=x1)
            const u64 address = cpu->x[0];
            const u64 size = cpu->x[1];
            const u64 map_size = (size + 0xFFFULL) & ~0xFFFULL;
            bool already = false;
            {
                u64 base = 0, region_size = 0;
                u32 type = 0, perm = 0;
                if (kr::sr_rt_query_memory(address, &base, &region_size, &type, &perm) && type != 0) {
                    already = true;
                }
            }
            if (!already && map_size != 0 && map_size <= 0x40000000ULL) {
                void* host = std::calloc(1, static_cast<size_t>(map_size));
                if (host) {
                    ::sr_guest_memory_map(address, host, map_size, 1);
                }
            }
            cpu->x[0] = 0;
            break;
        }
        case 0x06: {  // QueryMemory(info=x0, pageinfo_out=x1, addr=x2)
            const u64 info = cpu->x[0];
            const u64 addr = cpu->x[2];
            u64 base = 0, size = 0;
            u32 type = 0, perm = 0;
            if (!kr::sr_rt_query_memory(addr, &base, &size, &type, &perm)) {
                cpu->x[0] = 0xD401;  // InvalidAddress
                cpu->x[1] = 0;
                break;
            }
            ::sr_rt_store(cpu, info + 0, base, 8);
            ::sr_rt_store(cpu, info + 8, size, 8);
            ::sr_rt_store(cpu, info + 16, type, 4);
            ::sr_rt_store(cpu, info + 20, 0, 4);
            ::sr_rt_store(cpu, info + 24, perm, 4);
            ::sr_rt_store(cpu, info + 28, 0, 4);
            ::sr_rt_store(cpu, info + 32, 0, 4);
            ::sr_rt_store(cpu, info + 36, 0, 4);
            cpu->x[0] = 0;
            cpu->x[1] = 0;
            break;
        }
        case 0x07:  // ExitProcess
            std::fprintf(stderr, "KRTDLRecomp: svcExitProcess (pc=0x%llx)\n",
                         static_cast<unsigned long long>(cpu->pc));
            cpu->x[0] = 0;
            break;

        case 0x10:  // GetCurrentProcessorNumber
            cpu->x[0] = 0;
            break;
        case 0x11:  // SignalEvent(handle=x0)
            hle_set_event(static_cast<u32>(cpu->x[0]), true);
            cpu->x[0] = 0;
            break;
        case 0x12:  // ClearEvent(handle=x0)
            hle_set_event(static_cast<u32>(cpu->x[0]), false);
            cpu->x[0] = 0;
            break;
        case 0x17: {  // ResetSignal(handle=x0)
            const u32 h = static_cast<u32>(cpu->x[0]);
            if (h >= 0x5000u && h < 0x6000u) {
                cpu->x[0] = hle_reset_event(h) ? 0u : 0xFA01u;
            } else {
                cpu->x[0] = 0;
            }
            break;
        }
        case 0x19:  // CancelSynchronization
            cpu->x[0] = 0;
            break;
        case 0x45: {  // CreateEvent(out_readable=x0, out_writable=x1)
            const u32 h1 = hle_new_event(false);
            auto st = hle_find_event(h1);
            const u32 h2 = g_next_event_handle++;
            {
                std::lock_guard<std::mutex> lk(g_event_mutex);
                g_events[h2] = st;
            }
            cpu->x[0] = 0;
            cpu->x[1] = h1;
            cpu->x[2] = h2;
            break;
        }
        case 0x15: {  // CreateTransferMemory(out=x0, addr=x1, size=x2, perm=w3)
            static u64 next_transfer_handle = 0x3000;
            const u64 th = next_transfer_handle++;
            cpu->x[0] = 0;
            cpu->x[1] = th;
            break;
        }
        case 0x16:  // CloseHandle
            cpu->x[0] = 0;
            break;
        case 0x1A:  // ArbitrateLock(thread_handle=w0, address=x1, tag=w2)
            GuestThreading::ArbitrateLock(cpu);
            break;
        case 0x1B:  // ArbitrateUnlock(address=x0)
            GuestThreading::ArbitrateUnlock(cpu);
            break;
        case 0x1C:  // WaitProcessWideKeyAtomic(address=x0, cv=x1, tag=w2, timeout=x3)
            GuestThreading::WaitProcessWideKeyAtomic(cpu);
            break;
        case 0x1D:  // SignalProcessWideKey(address=x0, count=w1)
            GuestThreading::SignalProcessWideKey(cpu);
            break;
        case 0x18: {  // WaitSynchronization(out_index=x0, handles=x1, count=w2, timeout=x3)
            GuestThreading::WaitSynchronization(cpu);
            break;
        }
        case 0x1E:  // GetSystemTick
            cpu->x[0] = NowTicks();
            break;
        case 0x1F: {  // ConnectToNamedPort(out=x0, name=x1) -> W0=result, X1=handle
            const u64 name_ptr = cpu->x[1];
            char name[65];
            size_t len = 0;
            while (len < 64) {
                const char c = static_cast<char>(::sr_rt_load(cpu, name_ptr + len, 1, 0));
                if (c == '\0') break;
                name[len++] = c;
            }
            name[len] = '\0';
            static u64 next_handle = 0x1000;
            const u64 handle = next_handle++;
            cpu->x[0] = 0;
            cpu->x[1] = handle;
            break;
        }
        case 0x20:  // SendSyncRequestLight
            cpu->x[0] = 0;
            break;
        case 0x21:  // SendSyncRequest(handle=x0), message at tpidrro_el0
        case 0x22: {  // SendSyncRequestWithUserBuffer(buf=x0, size=x1, handle=x2)
            const u64 buf = svc_id == 0x21 ? cpu->tpidrro_el0 : cpu->x[0];
            const u32 handle = static_cast<u32>(svc_id == 0x21 ? cpu->x[0] : cpu->x[2]);
            auto load32 = [&](u64 addr) -> u32 {
                return static_cast<u32>(::sr_rt_load(cpu, addr, 4, 0));
            };
                                auto store32 = [&](u64 addr, u32 v) {
                ::sr_rt_store(cpu, addr, v, 4);
            };
            auto load64g = [&](u64 addr) -> u64 {
                return static_cast<u64>(load32(addr)) |
                       (static_cast<u64>(load32(addr + 4)) << 32);
            };
            const u32 h0 = load32(buf);
            const u32 h1 = load32(buf + 4);
            const u32 type = h0 & 0xFFFFu;
            u64 raw = buf + 8;
            if (h1 & 0x80000000u) {
                const u32 sp = load32(buf + 8);
                raw = buf + 12;
                if (sp & 1u) raw += 8;  // ProcessId
                raw += static_cast<u64>(((sp >> 1) & 0xFu) + ((sp >> 5) & 0xFu)) * 4;
            }
            raw += static_cast<u64>((h0 >> 16) & 0xFu) * 8;
            raw += static_cast<u64>(((h0 >> 20) & 0xFu) + ((h0 >> 24) & 0xFu) +
                                    ((h0 >> 28) & 0xFu)) * 12;
            const u32 raw_words = h1 & 0x3FFu;
            if (type == 0x10) {  // TIPC RegisterClient
                store32(buf + 0, 0x10);
                store32(buf + 4, 1);  // RawCount=1, SpecialCount=0
                store32(buf + 8, 0);  // Result
                cpu->x[0] = 0;
                break;
            }
            if (type == 0x11) {  // TIPC GetServiceHandle / GetService
                char name[9];
                for (size_t k = 0; k < 8; ++k) {
                    name[k] = static_cast<char>(::sr_rt_load(cpu, raw + k, 1, 0));
                }
                name[8] = '\0';
                static u32 next_service_handle = 0x2000;
                const u32 out_handle = next_service_handle++;
                g_handle_kind[out_handle] = hle_service_kind(name);
                store32(buf + 0, 0x11);
                store32(buf + 4, 0x80000001u);  // SpecialCount + RawCount=1
                store32(buf + 8, 0x20);         // MoveHandleCount=1
                store32(buf + 12, out_handle);
                store32(buf + 16, 0);           // Result
                cpu->x[0] = 0;
                break;
            }
            if (type < 0x10) {  // CMIF request
                // Find the SFCI request header in the raw message area so we
                // can inspect the command id.
                const u32 scan_words = raw_words > 64 ? 64 : raw_words;
                u64 req_cmif = 0;
                u32 cmd_id = 0xFFFFFFFFu;
                for (u32 w = 0; w + 3 <= scan_words; ++w) {
                    const u64 addr = raw + (w * 4);
                    if (load32(addr) == 0x49434653u && load32(addr + 4) == 1u) {
                        req_cmif = addr;
                        cmd_id = load32(addr + 8);
                        break;
                    }
                }
                if (type == 0x7) {
                    // Control / manager requests (no domain header).
                    u64 ctrl_cmif = 0;
                    u32 ctrl_cmd = 0xFFFFFFFFu;
                    const u32 scan_words = raw_words > 64 ? 64 : raw_words;
                    for (u32 w = 0; w + 3 <= scan_words; ++w) {
                        const u64 addr = raw + (w * 4);
                        if (load32(addr) == 0x49434653u && load32(addr + 4) == 1u) {
                            ctrl_cmif = addr;
                            ctrl_cmd = load32(addr + 8);
                            break;
                        }
                    }
                    u32 out_value = 0;
                    u32 out_words = 0;
                    u32 move_handle = 0;
                    if (ctrl_cmd == 3u) {  // QueryPointerBufferSize (out u16)
                        out_value = 0x4000u;
                        out_words = 1;
                    } else if (ctrl_cmd == 0u) {  // ConvertCurrentObjectToDomain (out u32)
                        g_handle_domain[handle] = true;
                        auto it = g_handle_root_obj.find(handle);
                        if (it == g_handle_root_obj.end()) {
                            auto kit = g_handle_kind.find(handle);
                            const ObjKind k = kit == g_handle_kind.end() ? K_UNKNOWN : kit->second;
                            const u32 id = hle_new_object(k);
                            g_handle_root_obj[handle] = id;
                            out_value = id;
                        } else {
                            out_value = it->second;
                        }
                        out_words = 1;
                    } else if (ctrl_cmd == 2u || ctrl_cmd == 4u) {  // CloneCurrentObject(Ex)
                        auto kit = g_handle_kind.find(handle);
                        const ObjKind k = kit == g_handle_kind.end() ? K_UNKNOWN : kit->second;
                        move_handle = g_next_move_handle++;
                        g_handle_kind[move_handle] = k;
                        g_handle_domain[move_handle] = g_handle_domain[handle];
                    }
                    const u32 data_words = 6u + out_words;
                    const u32 total_words = 2u + data_words;
                    for (u64 k = buf; k < buf + total_words * 4; k += 4) {
                        store32(k, 0);
                    }
                    store32(buf + 0, 0);
                    store32(buf + 4, (move_handle ? 0x80000000u : 0u) | data_words);
                    if (move_handle) {
                        store32(buf + 8, 0x20u);  // special header: 1 move handle
                        store32(buf + 12, move_handle);
                    }
                    const u64 cmif = buf + 16;
                    store32(cmif + 0, 0x4F434653u);
                    store32(cmif + 4, 0);
                    store32(cmif + 8, 0);
                    store32(cmif + 12, 0);
                    if (out_words != 0) store32(cmif + 16, out_value);
                    cpu->x[0] = 0;
                    break;
                }
                if (type == 0x6) {
                    // CMIF request: dispatch by tracked domain object kind,
                    // or by session handle kind for non-domain services.
                    u32 obj_id = 0;
                    u32 cmd = 0xFFFFFFFFu;
                    auto dit = g_handle_domain.find(handle);
                    const bool domain_req = dit != g_handle_domain.end() && dit->second;
                    if (req_cmif != 0) {
                        if (domain_req) obj_id = load32(req_cmif - 12);
                        cmd = cmd_id;
                    }
                    ObjKind kind = hle_object_kind(obj_id);
                    if (obj_id == 0) {
                        auto hit = g_handle_kind.find(handle);
                        if (hit != g_handle_kind.end()) kind = hit->second;
                    }
                    u8 out_data[32] = {};
                    u32 out_bytes = 0;
                    u32 out_handle = 0;
                    u32 out_move_handle = 0;
                    u32 out_result = 0;
                    struct HipcBuf { u64 addr; u64 size; };
                    HipcBuf xbufs[16] = {}, abufs[16] = {}, bbufs[16] = {}, wbufs[16] = {};
                    u32 n_xbufs = 0, n_abufs = 0, n_bbufs = 0, n_wbufs = 0;
                    u64 nv_raw = 0;
                    {
                        const u32 nx = (h0 >> 16) & 0xFu;
                        const u32 na = (h0 >> 20) & 0xFu;
                        const u32 nb = (h0 >> 24) & 0xFu;
                        const u32 nw = (h0 >> 28) & 0xFu;
                        u64 p = buf + 8;
                        if (h1 & 0x80000000u) {
                            const u32 sp = load32(p);
                            p += 4;
                            if (sp & 1u) p += 8;
                            const u32 ncopy = (sp >> 1) & 0xFu;
                            const u32 nmove = (sp >> 5) & 0xFu;
                            p += static_cast<u64>(ncopy + nmove) * 4;
                        }
                        for (u32 i = 0; i < nx && i < 16; ++i) {
                            const u32 w0 = load32(p), w1 = load32(p + 4);
                            xbufs[n_xbufs].size = (w0 >> 16) & 0xFFFFu;
                            xbufs[n_xbufs].addr = static_cast<u64>(w1) |
                                (static_cast<u64>((w0 >> 12) & 0xFu) << 32) |
                                (static_cast<u64>((w0 >> 6) & 0x3Fu) << 36);
                            ++n_xbufs;
                            p += 8;
                        }
                        auto parse_map = [&](u32 count, HipcBuf* dst, u32& n) {
                            for (u32 i = 0; i < count && i < 16; ++i) {
                                const u32 w0 = load32(p), w1 = load32(p + 4), w2 = load32(p + 8);
                                dst[n].size = static_cast<u64>(w0) |
                                    (static_cast<u64>((w2 >> 24) & 0xFu) << 32);
                                dst[n].addr = static_cast<u64>(w1) |
                                    (static_cast<u64>((w2 >> 28) & 0xFu) << 32) |
                                    (static_cast<u64>((w2 >> 2) & 0x3FFFFFu) << 36);
                                ++n;
                                p += 12;
                            }
                        };
                        parse_map(na, abufs, n_abufs);
                        parse_map(nb, bbufs, n_bbufs);
                        parse_map(nw, wbufs, n_wbufs);
                        nv_raw = buf + (((p - buf) + 15u) & ~15ULL);
                    }
                    auto put_out_u32 = [&](u32 off, u32 v) {
                        out_data[off + 0] = static_cast<u8>(v);
                        out_data[off + 1] = static_cast<u8>(v >> 8);
                        out_data[off + 2] = static_cast<u8>(v >> 16);
                        out_data[off + 3] = static_cast<u8>(v >> 24);
                    };
                    auto set_out_u32 = [&](u32 v) {
                        put_out_u32(0, v);
                        out_bytes = 4;
                    };
                    auto put_out_u64 = [&](u32 off, u64 v) {
                        for (u32 i = 0; i < 8; ++i) out_data[off + i] = static_cast<u8>(v >> (i * 8));
                    };
                    auto set_out_u64 = [&](u64 v) {
                        put_out_u64(0, v);
                        out_bytes = 8;
                    };
                    auto set_out_obj = [&](ObjKind k) {
                        const u32 id = hle_new_object(k);
                        if (domain_req) set_out_u32(id);
                        else out_move_handle = id;
                    };
                    auto set_out_session = [&](ObjKind k) {
                        const u32 h = g_next_move_handle++;
                        g_handle_kind[h] = k;
                        out_move_handle = h;
                    };
                    auto set_out_handle = [&](bool signaled = false) { out_handle = hle_new_event(signaled); };
                    switch (kind) {
                        case K_APP_SERVICE:
                            if (cmd == 0u) set_out_obj(K_APP_PROXY);  // OpenApplicationProxy
                            break;
                        case K_LM_SERVICE:
                            if (cmd == 0u) set_out_obj(K_LOGGER);  // OpenLogger
                            break;
                        case K_APP_PROXY:
                            switch (cmd) {
                                case 0x00u: set_out_obj(K_COMMON); break;
                                case 0x01u: set_out_obj(K_SELF); break;
                                case 0x02u: set_out_obj(K_WINDOW); break;
                                case 0x03u: set_out_obj(K_AUDIO); break;
                                case 0x04u: set_out_obj(K_DISPLAY); break;
                                case 0x0au: set_out_obj(K_WINDING); break;
                                case 0x0bu: set_out_obj(K_LIB_CREATOR); break;
                                case 0x14u: set_out_obj(K_APP_FUNCS); break;
                                case 0x3e8u: set_out_obj(K_DEBUG_FUNCS); break;
                                default: break;
                            }
                            break;
                        case K_COMMON:
                            switch (cmd) {
                                case 0x00u: set_out_handle(true); break;  // GetEventHandle (one pending message)
                                case 0x01u: set_out_u32(0xFu); break;  // ReceiveMessage
                                case 0x02u: set_out_u32(1u); break;  // GetThisAppletKind
                                case 0x05u: out_data[0] = 1; out_bytes = 1; break;  // GetOperationMode
                                case 0x06u: set_out_u32(0u); break;  // GetPerformanceMode
                                case 0x07u: out_data[0] = 0; out_bytes = 1; break;  // GetCradleStatus
                                case 0x08u: out_data[0] = 0; out_bytes = 1; break;  // GetBootMode
                                case 0x09u: out_data[0] = 1; out_bytes = 1; break;  // GetCurrentFocusState
                                case 0x0du: set_out_handle(); break;  // GetAcquiredSleepLockEvent
                                case 0x0eu: set_out_u64(0); break;  // GetWakeupCount
                                default: break;
                            }
                            break;
                        case K_SELF:
                            switch (cmd) {
                                case 0x09u: set_out_handle(); break;  // GetLibraryAppletLaunchableEvent
                                case 0x28u: set_out_u64(1); break;  // CreateManagedDisplayLayer
                                case 0x2cu: put_out_u64(0, 1); put_out_u64(8, 2); out_bytes = 16; break;  // CreateManagedDisplaySeparableLayer
                                case 0x5au: set_out_u64(0); break;  // GetAccumulatedSuspendedTickValue
                                case 0x5bu: set_out_handle(); break;  // GetAccumulatedSuspendedTickChangedEvent
                                default: break;
                            }
                            break;
                        case K_WINDOW:
                            switch (cmd) {
                                case 0x01u: set_out_u64(1); break;  // GetAppletResourceUserId
                                case 0x02u: set_out_u64(0); break;  // GetAppletResourceUserIdOfCallerApplet
                                default: break;
                            }
                            break;
                        case K_APP_FUNCS:
                            switch (cmd) {
                                case 0x01u: out_result = 0x480u; break;  // PopLaunchParameter: none queued
                                case 0x15u: set_out_u32(0u); break;  // GetDesiredLanguage
                                case 0x82u: set_out_handle(); break;  // GetGpuErrorDetectedSystemEvent
                                default: break;
                            }
                            break;
                        case K_FS_PROXY:
                            switch (cmd) {
                                case 0x3edu: set_out_u32(0u); break;  // GetGlobalAccessLogMode
                                case 0x3f3u: set_out_u64(0); break;  // GetProgramIndexForAccessLog (u32,u32)
                                case 0xc8u:  // OpenDataStorageByCurrentProcess
                                case 0xc9u:  // OpenDataStorageByProgramId
                                case 0xcau:  // OpenDataStorageByDataId
                                case 0xcdu:  // OpenDataStorageWithProgramIndex
                                    set_out_obj(K_STORAGE);
                                    break;
                                default:
                                    break;
                            }
                            break;
                        case K_STORAGE:
                            {
                                if (cmd == 0u) {  // Read(offset, size) into B descriptor buffer
                                    const u64 off = req_cmif != 0 ? load64g(req_cmif + 16) : 0;
                                    const u64 len = req_cmif != 0 ? load64g(req_cmif + 24) : 0;
                                    u64 addr = 0, dsize = 0;
                                    const u32 desc_total = ((h0 >> 20) & 0xFu) +
                                                           ((h0 >> 24) & 0xFu) +
                                                           ((h0 >> 28) & 0xFu);
                                    if (desc_total > 0) {
                                        const u32 dw0 = load32(buf + 8);
                                        const u32 dw1 = load32(buf + 12);
                                        const u32 dw2 = load32(buf + 16);
                                        addr = static_cast<u64>(dw1) |
                                               (static_cast<u64>((dw2 >> 28) & 0xFu) << 32) |
                                               (static_cast<u64>((dw2 >> 2) & 0x3FFFFFu) << 36);
                                        dsize = static_cast<u64>(dw0) |
                                                (static_cast<u64>((dw2 >> 24) & 0xFu) << 32);
                                    }
                                    u64 want = len;
                                    if (dsize != 0 && want > dsize) want = dsize;
                                    bool read_ok = true;
                                    if (want != 0) {
                                        if (want > 0x10000000ULL) {
                                            read_ok = false;
                                        } else {
                                            VirtualRomfs& romfs = GetVirtualRomfs();
                                            std::vector<u8> tmp(static_cast<size_t>(want));
                                            if (romfs.Read(off, want, tmp.data())) {
                                                void* host = sr_rt_guest_to_host(cpu, addr, want, 1);
                                                if (host != nullptr) {
                                                    std::memcpy(host, tmp.data(), static_cast<size_t>(want));
                                                } else {
                                                    for (u64 k = 0; k < want; ++k) {
                                                        ::sr_rt_store(cpu, addr + k, tmp[static_cast<size_t>(k)], 1);
                                                    }
                                                }
                                            } else {
                                                read_ok = false;
                                            }
                                        }
                                    }
                                    if (!read_ok) out_result = 0x00000202u;
                                } else if (cmd == 4u) {  // GetSize
                                    VirtualRomfs& romfs = GetVirtualRomfs();
                                    set_out_u64(romfs.image_size);
                                }
                            }
                            break;
                        case K_TIME_SERVICE:
                            if (cmd == 0x14u) set_out_handle();  // GetSharedMemoryNativeHandle
                            break;
                        case K_PCTL_FACTORY:
                            if (cmd == 0u || cmd == 1u) set_out_obj(K_PCTL_SERVICE);  // CreateService(Ex)
                            break;
                        case K_HID_SERVER:
                            if (cmd == 0u) set_out_session(K_APPLET_RESOURCE);  // CreateAppletResource
                            else if (cmd == 0x79u) set_out_u64(0ULL);  // GetNpadJoyHoldType
                            break;
                        case K_APPLET_RESOURCE:
                            if (cmd == 0u) {  // GetSharedMemoryHandle
                                out_handle = g_next_shmem_handle++;
                            }
                            break;
                        case K_AUDIO_MANAGER:
                            switch (cmd) {
                                case 0x00u:  // OpenAudioRenderer
                                case 0x03u:  // OpenAudioRendererForApplet
                                    set_out_session(K_AUDIO_RENDERER);
                                    break;
                                case 0x01u:  // GetAudioRendererWorkBufferSize
                                    set_out_u64(0x200000ULL);
                                    break;
                                case 0x02u:  // GetAudioDeviceService
                                case 0x04u:  // GetAudioDeviceServiceWithRevisionInfo
                                    set_out_session(K_AUDIO_DEVICE);
                                    break;
                                default:
                                    break;
                            }
                            break;
                        case K_AUDIO_RENDERER: {
                            static bool audio_started = false;
                            switch (cmd) {
                                case 0x00u: set_out_u32(48000u); break;  // GetSampleRate
                                case 0x01u: set_out_u32(960u); break;    // GetSampleCount
                                case 0x02u: set_out_u32(2u); break;      // GetMixBufferCount
                                case 0x03u: set_out_u32(audio_started ? 0u : 1u); break;  // GetState
                                case 0x04u: {  // RequestUpdate: fill answer buffer
                                    auto desc = [&](u32 idx, u64& addr, u64& size) {
                                        const u64 dp = buf + 8 + static_cast<u64>(idx) * 12;
                                        const u32 dw0 = load32(dp);
                                        const u32 dw1 = load32(dp + 4);
                                        const u32 dw2 = load32(dp + 8);
                                        addr = static_cast<u64>(dw1) |
                                               (static_cast<u64>((dw2 >> 28) & 0xFu) << 32) |
                                               (static_cast<u64>((dw2 >> 2) & 0x3FFFFFu) << 36);
                                        size = static_cast<u64>(dw0) |
                                               (static_cast<u64>((dw2 >> 24) & 0xFu) << 32);
                                    };
                                    u64 in_addr = 0, in_size = 0, out_addr = 0, out_size = 0;
                                    desc(0, in_addr, in_size);
                                    desc(1, out_addr, out_size);
                                    if (in_addr != 0 && out_addr != 0 && in_size >= 0x40 && out_size >= 0x40) {
                                        const u32 rev = load32(in_addr);
                                        const u64 pool_off = 0x40u + load32(in_addr + 0x04);
                                        const u64 pools = load32(in_addr + 0x08) / 0x20u;
                                        const u64 voices = load32(in_addr + 0x0c) / 0x170u;
                                        const u64 effects = load32(in_addr + 0x14) / 0xc0u;
                                        const u64 sinks = load32(in_addr + 0x1c) / 0x140u;
                                        const u32 o_mem = static_cast<u32>(pools * 0x10u);
                                        const u32 o_voi = static_cast<u32>(voices * 0x10u);
                                        const u32 o_eff = static_cast<u32>(effects * 0x90u);
                                        const u32 o_snk = static_cast<u32>(sinks * 0x20u);
                                        const u32 total = 0x40u + 0xb0u + o_mem + o_voi +
                                                          o_eff + o_snk + 0x10u + 0x10u;
                                        void* host = sr_rt_guest_to_host(cpu, out_addr, out_size, 1);
                                        if (host != nullptr) {
                                            std::memset(host, 0, static_cast<size_t>(out_size));
                                        } else {
                                            for (u64 k = 0; k < out_size; k += 4) store32(out_addr + k, 0);
                                        }
                                        store32(out_addr + 0x00, rev);
                                        store32(out_addr + 0x04, 0xb0u);
                                        store32(out_addr + 0x08, o_mem);
                                        store32(out_addr + 0x0c, o_voi);
                                        store32(out_addr + 0x10, 0u);
                                        store32(out_addr + 0x14, o_eff);
                                        store32(out_addr + 0x18, 0u);
                                        store32(out_addr + 0x1c, o_snk);
                                        store32(out_addr + 0x20, 0x10u);
                                        store32(out_addr + 0x24, 0u);
                                        store32(out_addr + 0x28, 0x10u);
                                        store32(out_addr + 0x3c, total);
                                        for (u64 i = 0; i < pools; ++i) {
                                            const u32 in_state = load32(in_addr + pool_off + i * 0x20u + 0x10u);
                                            u32 out_state = 0;
                                            if (in_state == 4u) out_state = 5u;       // RequestAttach -> Attached
                                            else if (in_state == 2u) out_state = 3u; // RequestDetach -> Detached
                                            store32(out_addr + 0x40 + i * 0x10u, out_state);
                                        }
                                    }
                                    break;
                                }
                                case 0x05u: audio_started = true; break;   // Start
                                case 0x06u: audio_started = false; break;  // Stop
                                case 0x07u: {                              // QuerySystemEvent
                                    set_out_handle();
                                    const u32 evh = out_handle;
                                    std::thread([evh]() {
                                        for (;;) {
                                            std::this_thread::sleep_for(std::chrono::milliseconds(10));
                                            hle_set_event(evh, true);
                                        }
                                    }).detach();
                                    break;
                                }
                                case 0x09u: set_out_u32(0u); break;        // GetRenderingTimeLimit
                                default: break;
                            }
                            break;
                        }
                        case K_AUDIO_DEVICE:
                            switch (cmd) {
                                case 0x01u:  // SetAudioDeviceOutputVolume
                                    break;
                                case 0x02u:  // GetAudioDeviceOutputVolume
                                    set_out_u32(0x3F800000u);  // 1.0f
                                    break;
                                case 0x05u:  // GetActiveChannelCount
                                    set_out_u32(2u);
                                    break;
                                case 0x06u:  // ListAudioDeviceName
                                    set_out_u32(0u);
                                    break;
                                case 0x07u:  // SetAudioDeviceOutputVolume (device service)
                                    break;
                                default:
                                    break;
                            }
                            break;
                        case K_VI_MGR_ROOT:
                            if (cmd == 2u || cmd == 3u) set_out_session(K_VI_APP_DISPLAY);
                            break;
                        case K_VI_SYS_ROOT:
                        case K_VI_APP_ROOT:
                            if (cmd <= 1u) set_out_session(K_VI_APP_DISPLAY);
                            break;
                        case K_APM_MANAGER:
                            switch (cmd) {
                                case 0x00u: set_out_obj(K_APM_SESSION); break;  // OpenSession
                                case 0x01u: set_out_u32(0u); break;             // GetPerformanceMode
                                case 0x06u: out_data[0] = 0; out_bytes = 1; break;  // IsCpuOverclockEnabled
                                default: break;
                            }
                            break;
                        case K_APM_SESSION:
                        {
                            static u32 apm_configs[2] = {0u, 0u};
                            switch (cmd) {
                                case 0x00u: {  // SetPerformanceConfiguration(mode, config)
                                    if (req_cmif != 0) {
                                        const u32 mode = load32(req_cmif + 16);
                                        const u32 cfg = load32(req_cmif + 20);
                                        if (mode < 2u) apm_configs[mode] = cfg;
                                    }
                                    break;
                                }
                                case 0x01u: {  // GetPerformanceConfiguration(mode) -> u32
                                    const u32 mode = req_cmif != 0 ? load32(req_cmif + 16) : 0u;
                                    set_out_u32(mode < 2u ? apm_configs[mode] : 0u);
                                    break;
                                }
                                case 0x02u: break;  // SetCpuOverclockEnabled
                                default: break;
                            }
                            break;
                        }
                        case K_NVDRV:
                        {
                            static u32 next_nv_fd = 1;
                            static u32 next_nvmap_handle = 1;
                            static std::unordered_map<u32, u32> nvmap_sizes;
                            HipcBuf rbufs[8] = {};
                            u32 n_rbufs = 0;
                            {
                                const u32 rmode = (h1 >> 10) & 0xFu;
                                if (rmode > 2u) {
                                    const u32 nrec = rmode - 2u;
                                    const u64 rp = raw + static_cast<u64>(raw_words) * 4u;
                                    for (u32 i = 0; i < nrec && i < 8; ++i) {
                                        const u32 lo = load32(rp + i * 8u);
                                        const u32 hi = load32(rp + i * 8u + 4u);
                                        rbufs[n_rbufs].addr =
                                            (static_cast<u64>(hi & 0xFFFFu) << 32) | lo;
                                        rbufs[n_rbufs].size = static_cast<u64>(hi >> 16);
                                        ++n_rbufs;
                                    }
                                }
                            }
                            auto nv_copy_out = [&](u64 addr, const u32* words, u32 n) {
                                for (u32 i = 0; i < n; ++i) store32(addr + i * 4u, words[i]);
                            };
                            if (cmd == 0u) {  // Open(path) -> fd, err
                                const u32 fd = next_nv_fd++;
                                put_out_u32(0, fd);
                                put_out_u32(4, 0u);
                                out_bytes = 8;
                            } else if (cmd == 1u || cmd == 11u || cmd == 12u) {  // Ioctl/Ioctl2/Ioctl3
                                const u32 fd = nv_raw ? load32(nv_raw + 16) : 0;
                                const u32 iocode = nv_raw ? load32(nv_raw + 20) : 0;
                                u64 arg_addr = xbufs[0].addr;
                                u64 arg_size = xbufs[0].size;
                                if (n_rbufs > 0 && rbufs[0].addr != 0) {
                                    arg_addr = rbufs[0].addr;
                                    arg_size = rbufs[0].size != 0 ? rbufs[0].size : xbufs[0].size;
                                }
                                if (iocode == 0xc0080101u) {  // nvmap CREATE: {in u32 size; out u32 handle}
                                    const u32 h = next_nvmap_handle++;
                                    if (arg_addr && arg_size >= 8) {
                                        nvmap_sizes[h] = load32(arg_addr);
                                        store32(arg_addr + 4, h);
                                    }
                                } else if (iocode == 0xc0200104u) {  // nvmap ALLOC: no outputs
                                    // Accept alloc for the handle produced by CREATE.
                                } else if (iocode == 0xc00c0109u) {  // nvmap GET_SIZE: {in u32 handle; out u32 size at +8}
                                    const u32 h = arg_addr ? load32(arg_addr) : 0;
                                    auto it = nvmap_sizes.find(h);
                                    if (arg_addr && arg_size >= 12) {
                                        store32(arg_addr + 8, it == nvmap_sizes.end() ? 0u : it->second);
                                    }
                                } else if (iocode == 0xc0b04705u) {  // nvhost-ctrl-gpu GET_CHARACTERISTICS
                                    static const u32 gc[40] = {
                                        0x120u, 0xBu, 0xA1u, 1u,                    // arch, impl, rev, num_gpc
                                        0x40000u, 0u, 0u, 0u,                       // L2 cache, onboard video mem
                                        2u, 0x20u, 0x20000u, 0x20000u,              // tpc/gpc, bus, big/comp page
                                        0x1Bu, 0x30000u, 1u, 0x503u,                // pde bits, big pages, gpc mask, sm ver
                                        0x503u, 0x80u, 0x28u, 0u,                   // spa ver, warp count, va bits, reserved
                                        0x55u, 0u,                                  // flags (u64)
                                        0x902Du, 0xB197u, 0xB1C0u, 0xB06Fu,         // twod, threed, compute, gpfifo
                                        0xA140u, 0xB0B5u,                           // inline-to-mem, dma copy
                                        1u, 0u, 2u, 1u, 0u, 1u, 0x21D70u, 0u,      // fbps/ltc/rop masks
                                        0x6230326Du, 0x67u, 0u, 0u                  // chip name "gm20b"
                                    };
                                    if (n_rbufs > 1 && rbufs[1].addr != 0 && rbufs[1].size >= 0xA0u) {
                                        nv_copy_out(rbufs[1].addr, gc, 40u);
                                    }
                                    if (arg_addr != 0 && arg_size >= 0xB0u) {
                                        store32(arg_addr, 0xA0u);
                                        store32(arg_addr + 4, 0u);
                                        nv_copy_out(arg_addr + 0x10u, gc, 40u);
                                    }
                                } else if (iocode == 0xc0184706u) {  // nvhost-ctrl-gpu GET_TPC_MASKS
                                    if (n_rbufs > 1 && rbufs[1].addr != 0 && rbufs[1].size >= 4u) {
                                        store32(rbufs[1].addr, 3u);
                                    }
                                    if (arg_addr != 0 && arg_size >= 0x14u) {
                                        store32(arg_addr + 0x10u, 3u);
                                    }
                                } else if (iocode == 0x80044701u) {  // nvhost-ctrl-gpu ZCULL_GET_CTX_SIZE
                                    if (arg_addr != 0 && arg_size >= 4u) store32(arg_addr, 1u);
                                } else if (iocode == 0x80284702u) {  // nvhost-ctrl-gpu ZCULL_GET_INFO
                                    static const u32 zi[10] = {
                                        0x20u, 0x20u, 0x400u, 0x800u, 0x20u,
                                        0x20u, 0xC0u, 0x20u, 0x40u, 0x10u
                                    };
                                    if (arg_addr != 0 && arg_size >= 0x28u) {
                                        nv_copy_out(arg_addr, zi, 10u);
                                    }
                                }
                                set_out_u32(0u);
                            } else if (cmd == 2u) {  // Close -> err
                                set_out_u32(0u);
                            } else if (cmd == 3u) {  // Initialize -> err
                                set_out_u32(0u);
                            } else if (cmd == 4u) {  // QueryEvent -> err + copy handle
                                set_out_u32(0u);
                                set_out_handle(true);
                            } else if (cmd == 5u) {  // MapSharedMem -> err
                                set_out_u32(0u);
                            } else if (cmd == 6u) {  // GetStatus -> err?
                                set_out_u32(0u);
                            } else if (cmd == 7u || cmd == 8u || cmd == 9u || cmd == 13u) {
                                set_out_u32(0u);
                            } else {
                                set_out_u32(0u);
                            }
                            break;
                        }
                        case K_VI_APP_DISPLAY:
                            switch (cmd) {
                                case 0x3f2u:  // OpenDisplay
                                case 0x3f3u:  // OpenDefaultDisplay
                                    set_out_u64(1u);
                                    break;
                                case 0x3fcu:  // CloseDisplay
                                case 0x44du:  // SetDisplayEnabled
                                    break;
                                case 0x44eu:  // GetDisplayResolution
                                    put_out_u64(0, 1920u);
                                    put_out_u64(8, 1080u);
                                    out_bytes = 16;
                                    break;
                                case 0x64u:  // GetRelayService
                                    set_out_session(K_VI_HOSBINDER);
                                    break;
                                case 0x65u:  // GetSystemDisplayService
                                    set_out_session(K_VI_SYS_DISPLAY);
                                    break;
                                case 0x66u:  // GetManagerDisplayService
                                    set_out_session(K_VI_MGR_DISPLAY);
                                    break;
                                case 0x7e4u:  // OpenLayer
                                case 0x7eeu: {  // CreateStrayLayer
                                    u64 dst = 0, dst_size = 0;
                                    if (n_abufs >= 1 && abufs[0].size >= 0x3cu) { dst = abufs[0].addr; dst_size = abufs[0].size; }
                                    else if (n_bbufs >= 1) { dst = bbufs[0].addr; dst_size = bbufs[0].size; }
                                    if (dst != 0) {
                                        const u32 nw_words[15] = {
                                            0x28u, 0x10u, 4u, 0x38u, 2u, 1u, 0x0u, 0x0u,
                                            0u, 0u, 0x70736964u, 0x00767264u, 0u, 0u, 0u
                                        };
                                        u32 w[15];
                                        for (int i = 0; i < 15; ++i) w[i] = nw_words[i];
                                        const u64 binder = 1;
                                        w[6] = static_cast<u32>(binder);
                                        w[7] = static_cast<u32>(binder >> 32);
                                        for (int i = 0; i < 15; ++i) {
                                            const u64 off = static_cast<u64>(i) * 4;
                                            if (off + 4 <= dst_size) store32(dst + off, w[i]);
                                        }
                                    }
                                    if (cmd == 0x7eeu) {
                                        put_out_u64(0, 0x10000u);
                                        put_out_u64(8, 0x3cu);
                                        out_bytes = 16;
                                    } else {
                                        set_out_u64(0x3cu);
                                    }
                                    break;
                                }
                                case 0x7e5u:  // CloseLayer
                                case 0x7e6u:  // DestroyStrayLayer
                                    break;
                                default:
                                    break;
                            }
                            break;
                        case K_BSD:
                            switch (cmd) {
                                case 0x00u: set_out_u32(0u); break;  // Initialize -> errno/status 0
                                default: break;
                            }
                            break;
                        case K_NFP_USER:
                            if (cmd == 0x00u) set_out_obj(K_NFP_USER_OBJ);  // CreateUserInterface
                            break;
                        case K_NFP_USER_OBJ:
                            break;
                        case K_VI_HOSBINDER: {
                            if (cmd == 0x03u) {  // TransactParcel / TransactParcelAuto
                                const u64 rbase = nv_raw != 0 ? nv_raw : raw;
                                const u32 code = load32(rbase + 20);
                                u64 ob_addr = 0, ob_size = 0;
                                for (u32 w = 2; w + 1 < raw_words; ++w) {
                                    const u32 lo = load32(rbase + static_cast<u64>(w) * 4);
                                    const u32 hi = load32(rbase + static_cast<u64>(w + 1) * 4);
                                    const u64 a = (static_cast<u64>(hi & 0xFFFFu) << 32) | lo;
                                    const u64 s = static_cast<u64>(hi >> 16);
                                    if (a >= 0x100000ULL && a < 0x8000000000ULL && (a & 3u) == 0 &&
                                        s >= 0x40u && s <= 0x100000u) {
                                        ob_addr = a;
                                        ob_size = s;
                                        break;
                                    }
                                }
                                if (ob_addr != 0 && ob_size >= 0x14u) {
                                    store32(ob_addr + 0, 4u);    // dataSize
                                    store32(ob_addr + 4, 0x10u); // dataOffset
                                    store32(ob_addr + 8, 0u);    // objectsSize
                                    store32(ob_addr + 12, 0x14u);// objectsOffset
                                    store32(ob_addr + 16, 0u);   // status = 0
                                }
                            }
                            break;
                        }
                        case K_PL: {
                            if (cmd == 0x04u) {  // GetSharedMemoryHandle
                                g_pl_font_handle = g_next_shmem_handle;
                                out_handle = g_next_shmem_handle++;
                            } else if (cmd == 0x05u) {  // GetSharedFont
                                // The SDK maps the shared font region from cmd 4 and
                                // fills SharedFontData = {type, address, size} from
                                // the three output arrays: types, offsets, sizes.
                                // Report the Standard shared font from shared memory.
                                EnsurePlSharedFont();
                                const u32 count = 1;
                                const u32 font_size = g_pl_font_blob.empty()
                                    ? 0x1000u
                                    : static_cast<u32>(g_pl_font_blob.size());
                                if (n_bbufs >= 3) {
                                    if (bbufs[0].size >= 4) store32(bbufs[0].addr, 0u);
                                    if (bbufs[1].size >= 4) store32(bbufs[1].addr, 0u);
                                    if (bbufs[2].size >= 4) store32(bbufs[2].addr, font_size);
                                }
                                out_data[0] = 1;  // bool fonts_loaded=true
                                put_out_u32(4, count);
                                out_bytes = 8;
                            }
                            break;
                        }
                        default:
                            break;
                    }
                    const u32 out_words = (out_bytes + 3u) / 4u;
                    u64 cmif = 0;
                    if (domain_req) {
                        // CmifDomainProxyClientCoreProcessor: SFCO is placed one
                        // 16-byte block after the plain layout; out objects are raw u32 ids.
                        const u32 data_words = 10u + out_words;
                        const u32 total_words = 2u + data_words;
                        for (u64 k = buf; k < buf + total_words * 4; k += 4) store32(k, 0);
                        store32(buf + 0, 0);
                        store32(buf + 4, (out_handle ? 0x80000000u : 0u) | data_words);
                        if (out_handle) {
                            store32(buf + 8, 0x2u);  // special header: 1 copy handle
                            store32(buf + 12, out_handle);
                        }
                        cmif = buf + 32;
                    } else {
                        // Hipc2ClientCoreProcessor: SFCO follows the special
                        // headers; out objects are move handles (and raw copy handles).
                        const bool special = out_handle != 0 || out_move_handle != 0;
                        const u32 nhandles = (out_handle ? 1u : 0u) + (out_move_handle ? 1u : 0u);
                        const u64 raw_start = special ? buf + 12 + static_cast<u64>(nhandles) * 4 : buf + 8;
                        cmif = (raw_start + 15) & ~15ULL;
                        const u32 raw_words_count = static_cast<u32>((cmif - raw_start) / 4) + 4u + out_words;
                        for (u64 k = buf + 8; k < cmif + (4u + out_words) * 4u; k += 4) store32(k, 0);
                        if (special) {
                            const u32 sp = ((out_handle ? 1u : 0u) << 1) |
                                           ((out_move_handle ? 1u : 0u) << 5);
                            store32(buf + 8, sp);
                            u64 hp = buf + 12;
                            if (out_handle) { store32(hp, out_handle); hp += 4; }
                            if (out_move_handle) { store32(hp, out_move_handle); ++hp; }
                        }
                        store32(buf + 0, 0);
                        store32(buf + 4, (special ? 0x80000000u : 0u) | raw_words_count);
                    }
                    store32(cmif + 0, 0x4F434653u);  // "SFCO"
                    store32(cmif + 4, 0);
                    store32(cmif + 8, out_result);    // Result
                    store32(cmif + 12, 0);
                    for (u32 i = 0; i < out_words; ++i) {
                        u32 w = 0;
                        for (u32 j = 0; j < 4; ++j) {
                            const u32 idx = i * 4 + j;
                            if (idx < out_bytes) w |= static_cast<u32>(out_data[idx]) << (j * 8);
                        }
                        store32(cmif + 16 + i * 4, w);
                    }
                    cpu->x[0] = 0;
                    break;
                }
                // Other request types keep the old generic response.
                const u64 cmif = (raw + 15) & ~15ULL;
                const u32 cmif_words = static_cast<u32>(((cmif - (buf + 8)) + 16 + 4) / 4);
                store32(buf + 0, 0);  // HIPC response
                store32(buf + 4, cmif_words);
                for (u64 k = buf + 8; k < buf + 8 + cmif_words * 4; k += 4) {
                    store32(k, 0);
                }
                store32(cmif + 0, 0x4F434653u);  // "SFCO"
                store32(cmif + 4, 0);
                store32(cmif + 8, 0);            // Result
                store32(cmif + 12, 0);
                cpu->x[0] = 0;
                break;
            }
            cpu->x[0] = 0;
            break;
        }
        case 0x24:  // GetProcessId(out=x1) -> W0=result, X1=pid
            cpu->x[0] = 0;
            cpu->x[1] = 1;
            break;
        case 0x25:  // GetThreadId(out=x1) -> W0=result, X1=tid
            cpu->x[0] = 0;
            cpu->x[1] = 1;
            break;
        case 0x26: {  // Break(reason=x0, info=x1, ...)
            cpu->x[0] = 0;
            break;
        }
        case 0x27: {  // OutputDebugString(ptr=x0, len=x1)
            const u64 ptr = cpu->x[0];
            const u64 len = cpu->x[1] > 200 ? 200 : cpu->x[1];
            char buf[201];
            for (u64 k = 0; k < len; ++k) {
                buf[k] = static_cast<char>(::sr_rt_load(cpu, ptr + k, 1, 0));
            }
            buf[len] = '\0';
            std::fprintf(stderr, "KRTDLRecomp: debug: %s\n", buf);
            cpu->x[0] = 0;
            break;
        }
        case 0x29: {  // GetInfo(out=x0, id=x1, handle=x2, subtype=x3)
            const u64 id = cpu->x[1];
            const u64 subtype = cpu->x[3];
            u64 value = 0;
            switch (id) {
                case 0: value = 0x3; break;  // CoreMask
                case 1: value = ~0ULL; break;  // PriorityMask
                case 2: value = 0x2000000000ULL; break;  // AliasRegionAddress
                case 3: value = 0x1000000000ULL; break;  // AliasRegionSize (64 GiB)
                case 4: value = kGuestHeapBase; break;  // HeapRegionAddress
                case 5: value = 0x40000000ULL; break;  // HeapRegionSize (1 GiB)
                case 6: value = 0x100000000ULL; break;  // TotalMemorySize (4 GiB)
                case 7: value = 0x20000000ULL; break;  // UsedMemorySize
                case 9: value = 0x10000; break;  // ResourceLimit handle
                case 11: value = 0x9E3779B97F4A7C15ULL * (subtype + 1); break;  // RandomEntropy
                case 12: value = 0x7000000000ULL; break;  // AslrRegionAddress
                case 13: value = 0x0D00000000ULL; break;  // AslrRegionSize (52 GiB)
                case 14: value = 0x1000000000ULL; break;  // StackRegionAddress
                case 15: value = 0x80000000ULL; break;  // StackRegionSize (2 GiB)
                case 16: value = 0x80000000ULL; break;  // SystemResourceSizeTotal
                case 17: value = 0; break;  // SystemResourceSizeUsed
                case 18: value = 0x0100000000010000ULL; break;  // ProgramId
                case 21: value = 0x100000000ULL; break;  // TotalNonSystemMemorySize
                case 22: value = 0x20000000ULL; break;  // UsedNonSystemMemorySize
                case 23: value = 1; break;  // IsApplication
                case 24: value = 64; break;  // FreeThreadCount
                case 26: value = 1; break;  // IsSvcPermitted
                case 28: value = 0; break;  // AliasRegionExtraSize
                default: value = 0; break;
            }
            cpu->x[0] = 0;
            cpu->x[1] = value;
            break;
        }
        case 0x2A:  // FlushEntireDataCache
        case 0x2B:  // FlushDataCache
            cpu->x[0] = 0;
            break;
        case 0x34:  // WaitForAddress(address=x0, type=w1, value=w2, timeout=x3)
            GuestThreading::WaitForAddress(cpu);
            break;
        case 0x35:  // SignalToAddress(address=x0, type=w1, value=w2, count=w3)
            GuestThreading::SignalToAddress(cpu);
            break;
        case 0x36:  // SynchronizePreemptionState
            break;
        default:
            break;
    }
}

KRTDL_API u64 sr_rt_read_sysreg(SrCpuState* cpu, u32 reg) {
    if (!cpu) return 0;
    switch (reg) {
        case 0:  // tpidr_el0
            return cpu->tpidr_el0;
        case 1:  // tpidrro_el0
            return cpu->tpidrro_el0;
        case 2:  // cntpct_el0
            return NowTicks();
        case 3: return 0x8444C004ULL;  // ctr_el0
        case 4: return cpu->fpcr;
        case 5: return cpu->fpsr;
        case 6: return cpu->nzcv;
        default: return 0;
    }
}

KRTDL_API void sr_rt_write_sysreg(SrCpuState* cpu, u32 reg, u64 value) {
    if (!cpu) return;
    switch (reg) {
        case 0: cpu->tpidr_el0 = value; break;
        case 1: cpu->tpidrro_el0 = value; break;
        case 4: cpu->fpcr = static_cast<u32>(value); break;
        case 5: cpu->fpsr = static_cast<u32>(value); break;
        case 6:
            cpu->nzcv = static_cast<u32>(value) & 0xF0000000u;
            cpu->pstate = cpu->nzcv;
            break;
        default: break;
    }
}

KRTDL_API void sr_cpu_init(SrCpuState* cpu) {
    std::memset(cpu, 0, sizeof(SrCpuState));
    cpu->pstate = 0; // NZCV = 0
    sr_guest_memory_map(kGuestTlsCenter - kGuestTlsHalf, g_guest_tls,
                        sizeof(g_guest_tls), 1);
    unsigned char* tlr = g_guest_tls + kGuestTlsHalf;
    const u64 tp = kGuestTlsCenter + 0x1000ULL;
    const u64 thread_type = kGuestTlsCenter + 0x2000ULL;
    std::memcpy(tlr + 0x1f0, &tp, 8);
    std::memcpy(tlr + 0x1f8, &thread_type, 8);
    const u32 tid = 1;
    std::memcpy(tlr + 0x2000 + 0x1b0, &tid, 4);
    cpu->tpidr_el0 = tp;
    cpu->tpidrro_el0 = kGuestTlsCenter;
}

bool sr_memory_init(SrMemory* mem, void* base, u64 size) {
    if (!mem || !base || size == 0) {
        return false;
    }
    mem->base = base;
    mem->size = size;
    mem->page_table = nullptr;
    mem->read = nullptr;
    mem->write = nullptr;
    return true;
}

void sr_cpu_reset(SrCpuState* cpu) {
    sr_cpu_init(cpu);
}

u64 sr_cpu_execute(SrCpuState* cpu, SrMemory* mem, u64 entry_point) {
    (void)mem;
    cpu->pc = entry_point;
    GuestFunction fn = FindGuestFunction(entry_point);
    if (!fn) {
        return 1;
    }
    GuestThreading::AcquireExec();
    fn(cpu);
    GuestThreading::ReleaseExec();
    return 0;
}

// Dispatch thread-related SVCs
bool sr_rt_dispatch_thread_svc(SrCpuState* cpu, u32 svc_id) {
    return kr::dispatch_thread_svc(cpu, svc_id);
}

// Vector/SIMD helper functions implementation
// Extract 32-bit single-precision float from vector register (lower 32 bits of low)
KRTDL_API float sr_v_get_s(const void* v_reg) {
    // The vector register is { u64 low, u64 high; }
    // S register is lower 32 bits of low
    const u64* low = static_cast<const u64*>(v_reg);
    u32 bits = static_cast<u32>(*low & 0xFFFFFFFF);
    return *reinterpret_cast<const float*>(&bits);
}

// Set 32-bit single-precision float in vector register (lower 32 bits of low)
KRTDL_API void sr_v_set_s(void* v_reg, float value) {
    u64* low = static_cast<u64*>(v_reg);
    u32 bits = *reinterpret_cast<const u32*>(&value);
    *low = (*low & 0xFFFFFFFF00000000ULL) | bits;
}

// Extract 64-bit double-precision float from vector register (lower 64 bits = low)
KRTDL_API double sr_v_get_d(const void* v_reg) {
    const u64* low = static_cast<const u64*>(v_reg);
    u64 bits = *low;
    return *reinterpret_cast<const double*>(&bits);
}

// Set 64-bit double-precision float in vector register (lower 64 bits = low)
KRTDL_API void sr_v_set_d(void* v_reg, double value) {
    u64* low = static_cast<u64*>(v_reg);
    u64 bits = *reinterpret_cast<const u64*>(&value);
    *low = bits;
}

// Lane-based access implementation
// 128-bit register = 4 lanes of 32-bit floats (S)
// Lane 0: bits 0-31 of low
// Lane 1: bits 32-63 of low
// Lane 2: bits 0-31 of high
// Lane 3: bits 32-63 of high

KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane) {
    const auto* reg = static_cast<const SrCpuState*>(v_reg);
    // This is a bit tricky - the v_reg points to the vector register struct {u64 low, high}
    // But we're passed a pointer to the vector register struct, not the SrCpuState
    // The v_reg points to the {u64 low, u64 high} struct
    const u64* regs = static_cast<const u64*>(v_reg);
    u64 low = regs[0];
    u64 high = regs[1];

    u32 bits = 0;
    switch (lane) {
        case 0: bits = static_cast<u32>(low & 0xFFFFFFFF); break;
        case 1: bits = static_cast<u32>((low >> 32) & 0xFFFFFFFF); break;
        case 2: bits = static_cast<u32>(high & 0xFFFFFFFF); break;
        case 3: bits = static_cast<u32>((high >> 32) & 0xFFFFFFFF); break;
        default: bits = 0; break;
    }
    return *reinterpret_cast<const float*>(&bits);
}

KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value) {
    u64* regs = static_cast<u64*>(v_reg);
    u64 low = regs[0];
    u64 high = regs[1];
    u32 bits = *reinterpret_cast<const u32*>(&value);

    switch (lane) {
        case 0: regs[0] = (low & 0xFFFFFFFF00000000ULL) | bits; break;
        case 1: regs[0] = (low & 0x00000000FFFFFFFFULL) | (static_cast<u64>(bits) << 32); break;
        case 2: regs[1] = (high & 0xFFFFFFFF00000000ULL) | bits; break;
        case 3: regs[1] = (high & 0x00000000FFFFFFFFULL) | (static_cast<u64>(bits) << 32); break;
        default: break;
    }
}

// 64-bit lane access (2 lanes per 128-bit register)
KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane) {
    const u64* regs = static_cast<const u64*>(v_reg);
    u64 bits = (lane == 0) ? regs[0] : regs[1];
    return *reinterpret_cast<const double*>(&bits);
}

KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value) {
    u64* regs = static_cast<u64*>(v_reg);
    u64 bits = *reinterpret_cast<const u64*>(&value);
    if (lane == 0) regs[0] = bits;
    else if (lane == 1) regs[1] = bits;
}

// Bulk load/store implementation (16 bytes = 4 floats)
KRTDL_API void sr_v_load16(void* v_reg, const void* src) {
    u64* regs = static_cast<u64*>(v_reg);
    // Load 16 bytes into low and high
    regs[0] = *reinterpret_cast<const u64*>(src);
    regs[1] = *reinterpret_cast<const u64*>(static_cast<const u8*>(src) + 8);
}

KRTDL_API void sr_v_store16(const void* v_reg, float* dst) {
    const u64* regs = static_cast<const u64*>(v_reg);
    *reinterpret_cast<u64*>(dst) = regs[0];
    *reinterpret_cast<u64*>(dst + 2) = regs[1];
}

// Integer vector helpers (DUP general, NEG, USHL, AND/ORR/EOR).
// A krdtl vector register is { uint64_t low, high; } (16 little-endian
// bytes): low is bytes 0..7 (bits 0..63), high is bytes 8..15 (bits 64..127).
// These helpers work on the 16-byte lane view, so lane 0 is at the lowest
// address and the results match the scalar/lane helpers above.
KRTDL_API void sr_v_dup_gpr(void* d, uint64_t v, int esize_bits, int q) {
    uint8_t tmp[16];
    memset(tmp, 0, sizeof(tmp));
    int bytes = esize_bits / 8;
    int lanes = (q ? 16 : 8) / bytes;
    for (int i = 0; i < lanes; ++i) {
        memcpy(tmp + i * bytes, &v, static_cast<size_t>(bytes));
    }
    memcpy(d, tmp, 16);
}

KRTDL_API void sr_v_neg(void* d, const void* n, int esize_bits, int q) {
    uint8_t nb[16];
    uint8_t tmp[16];
    memcpy(nb, n, 16);
    memset(tmp, 0, sizeof(tmp));
    int bytes = esize_bits / 8;
    int lanes = (q ? 16 : 8) / bytes;
    for (int i = 0; i < lanes; ++i) {
        uint64_t v = 0;
        memcpy(&v, nb + i * bytes, static_cast<size_t>(bytes));
        uint64_t r = 0 - v;
        if (esize_bits < 64) r &= ((1ULL << esize_bits) - 1ULL);
        memcpy(tmp + i * bytes, &r, static_cast<size_t>(bytes));
    }
    memcpy(d, tmp, 16);
}

KRTDL_API void sr_v_ushl(void* d, const void* n, const void* m, int esize_bits, int q) {
    uint8_t nb[16], mb[16];
    uint8_t tmp[16];
    memcpy(nb, n, 16);
    memcpy(mb, m, 16);
    memset(tmp, 0, sizeof(tmp));
    int bytes = esize_bits / 8;
    int lanes = (q ? 16 : 8) / bytes;
    for (int i = 0; i < lanes; ++i) {
        uint64_t v = 0, s = 0;
        memcpy(&v, nb + i * bytes, static_cast<size_t>(bytes));
        memcpy(&s, mb + i * bytes, static_cast<size_t>(bytes));
        int32_t sh = static_cast<int32_t>(static_cast<int8_t>(s & 0xFF));
        uint64_t r;
        if (sh >= 0) {
            r = (sh >= esize_bits) ? 0 : (v << sh);
        } else {
            int32_t rsh = -sh;
            r = (rsh >= esize_bits) ? 0 : (v >> rsh);
        }
        if (esize_bits < 64) r &= ((1ULL << esize_bits) - 1ULL);
        memcpy(tmp + i * bytes, &r, static_cast<size_t>(bytes));
    }
    memcpy(d, tmp, 16);
}

KRTDL_API void sr_v_and(void* d, const void* n, const void* m, int q) {
    uint8_t nb[16], mb[16];
    uint8_t tmp[16];
    memcpy(nb, n, 16);
    memcpy(mb, m, 16);
    memset(tmp, 0, sizeof(tmp));
    int total = q ? 16 : 8;
    for (int i = 0; i < total; ++i) tmp[i] = static_cast<uint8_t>(nb[i] & mb[i]);
    memcpy(d, tmp, 16);
}

KRTDL_API void sr_v_orr(void* d, const void* n, const void* m, int q) {
    uint8_t nb[16], mb[16];
    uint8_t tmp[16];
    memcpy(nb, n, 16);
    memcpy(mb, m, 16);
    memset(tmp, 0, sizeof(tmp));
    int total = q ? 16 : 8;
    for (int i = 0; i < total; ++i) tmp[i] = static_cast<uint8_t>(nb[i] | mb[i]);
    memcpy(d, tmp, 16);
}

KRTDL_API void sr_v_eor(void* d, const void* n, const void* m, int q) {
    uint8_t nb[16], mb[16];
    uint8_t tmp[16];
    memcpy(nb, n, 16);
    memcpy(mb, m, 16);
    memset(tmp, 0, sizeof(tmp));
    int total = q ? 16 : 8;
    for (int i = 0; i < total; ++i) tmp[i] = static_cast<uint8_t>(nb[i] ^ mb[i]);
    memcpy(d, tmp, 16);
}

} // namespace kr

// C-compatible wrapper functions (extern "C" linkage)
extern "C" {

KRTDL_API void sr_cpu_init(GuestContext* cpu) {
    return kr::sr_cpu_init(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API bool sr_memory_init(SrMemory* mem, void* base, uint64_t size) {
    return kr::sr_memory_init(reinterpret_cast<kr::SrMemory*>(mem), base, size);
}

KRTDL_API void sr_cpu_reset(GuestContext* cpu) {
    return kr::sr_cpu_reset(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API uint64_t sr_cpu_execute(GuestContext* cpu, SrMemory* mem, uint64_t entry_point) {
    return kr::sr_cpu_execute(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), entry_point);
}

KRTDL_API bool sr_rt_dispatch_thread_svc(GuestContext* cpu, uint32_t svc_id) {
    return kr::sr_rt_dispatch_thread_svc(reinterpret_cast<kr::SrCpuState*>(cpu), svc_id);
}

KRTDL_API void sr_thread_set_cpu_state(GuestContext* cpu) {
    return kr::sr_thread_set_cpu_state(reinterpret_cast<kr::SrCpuState*>(cpu));
}

KRTDL_API GuestContext* sr_thread_get_cpu_state() {
    return reinterpret_cast<GuestContext*>(kr::sr_thread_get_cpu_state());
}

KRTDL_API uint64_t sr_ldr64(GuestContext* cpu, SrMemory* mem, uint64_t addr) {
    return kr::sr_ldr64(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), addr);
}

KRTDL_API void sr_str64(GuestContext* cpu, SrMemory* mem, uint64_t addr, uint64_t value) {
    return kr::sr_str64(reinterpret_cast<kr::SrCpuState*>(cpu), reinterpret_cast<kr::SrMemory*>(mem), addr, value);
}

// C-linkage wrappers for the vector/SIMD helpers used by generated C code.
KRTDL_API float sr_v_get_s(const void* v_reg) {
    return kr::sr_v_get_s(v_reg);
}

KRTDL_API void sr_v_set_s(void* v_reg, float value) {
    kr::sr_v_set_s(v_reg, value);
}

KRTDL_API double sr_v_get_d(const void* v_reg) {
    return kr::sr_v_get_d(v_reg);
}

KRTDL_API void sr_v_set_d(void* v_reg, double value) {
    kr::sr_v_set_d(v_reg, value);
}

KRTDL_API float sr_v_get_lane_s(const void* v_reg, int lane) {
    return kr::sr_v_get_lane_s(v_reg, lane);
}

KRTDL_API void sr_v_set_lane_s(void* v_reg, int lane, float value) {
    kr::sr_v_set_lane_s(v_reg, lane, value);
}

KRTDL_API double sr_v_get_lane_d(const void* v_reg, int lane) {
    return kr::sr_v_get_lane_d(v_reg, lane);
}

KRTDL_API void sr_v_set_lane_d(void* v_reg, int lane, double value) {
    kr::sr_v_set_lane_d(v_reg, lane, value);
}

KRTDL_API void sr_v_load16(void* v_reg, const void* src) {
    kr::sr_v_load16(v_reg, src);
}

KRTDL_API void sr_v_store16(const void* v_reg, float* dst) {
    kr::sr_v_store16(v_reg, dst);
}

KRTDL_API void sr_v_dup_gpr(void* d, uint64_t v, int esize_bits, int q) {
    kr::sr_v_dup_gpr(d, v, esize_bits, q);
}

KRTDL_API void sr_v_neg(void* d, const void* n, int esize_bits, int q) {
    kr::sr_v_neg(d, n, esize_bits, q);
}

KRTDL_API void sr_v_ushl(void* d, const void* n, const void* m, int esize_bits, int q) {
    kr::sr_v_ushl(d, n, m, esize_bits, q);
}

KRTDL_API void sr_v_and(void* d, const void* n, const void* m, int q) {
    kr::sr_v_and(d, n, m, q);
}

KRTDL_API void sr_v_orr(void* d, const void* n, const void* m, int q) {
    kr::sr_v_orr(d, n, m, q);
}

KRTDL_API void sr_v_eor(void* d, const void* n, const void* m, int q) {
    kr::sr_v_eor(d, n, m, q);
}

KRTDL_API void sr_rt_call(GuestContext* ctx, uint64_t target) {
    return kr::sr_rt_call(reinterpret_cast<kr::SrCpuState*>(ctx), target);
}

KRTDL_API SrGuestFunction sr_rt_resolve_target(GuestContext* ctx, uint64_t target) {
    kr::g_lookup_kind = "resolve";
    return kr::sr_rt_lookup_target(reinterpret_cast<kr::SrCpuState*>(ctx), target);
}

KRTDL_API void sr_rt_handle_svc(GuestContext* ctx, uint32_t svc_id) {
    return kr::sr_rt_handle_svc(reinterpret_cast<kr::SrCpuState*>(ctx), svc_id);
}

KRTDL_API uint64_t sr_rt_read_sysreg(GuestContext* ctx, uint32_t reg) {
    return kr::sr_rt_read_sysreg(reinterpret_cast<kr::SrCpuState*>(ctx), reg);
}

KRTDL_API void sr_rt_write_sysreg(GuestContext* ctx, uint32_t reg, uint64_t value) {
    kr::sr_rt_write_sysreg(reinterpret_cast<kr::SrCpuState*>(ctx), reg, value);
}

KRTDL_API void sr_rt_register_function(uint64_t guest_addr, void (*fn)(GuestContext*)) {
    RegisterGuestFunction(guest_addr, fn);
}

} // extern "C"