#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <limits>
#include <vector>
#include "dolly_renderer_diagnostics.hpp"
#include "dolly_overlay.hpp"
#include "dolly_render_class.hpp"
#include "dolly_seqlock_win.hpp"
namespace dolly {
namespace {
constexpr std::uintptr_t kRetirementContext = 0x40;
const RendererDiagnosticLayout* layout = nullptr;
RendererDiagnosticLayout runtime_layout{};
std::uintptr_t renderer = 0;
bool verified = false;
char observed_hash[65]{};
std::uint32_t image_size = 0;
std::uint64_t samples = 0;
ULONGLONG next_sample = 0;
#pragma pack(push, 1)
struct QueueHeader {
    std::uint16_t allocated, capacity_flags;
    std::uint32_t padding;
    std::uint64_t storage;
    std::uint16_t head, tail, free_head, count;
};
struct QueueNode {
    std::uint64_t buffer;
    std::uint16_t previous, next;
    std::uint32_t padding;
};
#pragma pack(pop)
static_assert(sizeof(QueueHeader) == 24 && sizeof(QueueNode) == 16, "Reviewed render queue layout");
bool read_bytes(std::uintptr_t from, void* destination, std::size_t size) noexcept {
    if (from < 0x10000 || size > std::numeric_limits<std::uintptr_t>::max() - from)
        return false;
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(from), destination,
                             size, &got) &&
           got == size;
}
template <class T> bool read(std::uintptr_t from, T& destination) noexcept {
    return read_bytes(from, &destination, sizeof(destination));
}
bool headers(std::uintptr_t base, IMAGE_NT_HEADERS64& nt) noexcept {
    IMAGE_DOS_HEADER dos{};
    return read(base, dos) && dos.e_magic == IMAGE_DOS_SIGNATURE && dos.e_lfanew > 0 &&
           dos.e_lfanew < 4096 && read(base + dos.e_lfanew, nt) &&
           nt.Signature == IMAGE_NT_SIGNATURE && nt.FileHeader.Machine == IMAGE_FILE_MACHINE_AMD64;
}
struct SectionSlice {
    std::uintptr_t rva = 0;
    std::size_t vsize = 0;
    std::size_t rsize = 0;
};
bool find_sections(std::uintptr_t base, const IMAGE_NT_HEADERS64& nt, SectionSlice& text,
                   SectionSlice& rdata, SectionSlice& data_sec) noexcept {
    IMAGE_DOS_HEADER dos{};
    if (!read(base, dos) || nt.FileHeader.NumberOfSections == 0 ||
        nt.FileHeader.NumberOfSections > 128)
        return false;
    const std::uintptr_t sec_base = base + static_cast<std::uintptr_t>(dos.e_lfanew) + 4u +
                                    sizeof(IMAGE_FILE_HEADER) +
                                    nt.FileHeader.SizeOfOptionalHeader;
    const std::size_t img_size = nt.OptionalHeader.SizeOfImage;
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sec{};
        if (!read(sec_base + static_cast<std::uintptr_t>(i) * sizeof(sec), sec))
            return false;
        char name[9]{};
        std::memcpy(name, sec.Name, 8);
        SectionSlice slice{sec.VirtualAddress, sec.Misc.VirtualSize, sec.SizeOfRawData};
        const std::size_t bound = slice.vsize ? slice.vsize : slice.rsize;
        if (!bound || (img_size && (slice.rva > img_size || bound > img_size - slice.rva)))
            continue;
        if (std::strcmp(name, ".text") == 0)
            text = slice;
        else if (std::strcmp(name, ".rdata") == 0)
            rdata = slice;
        else if (std::strcmp(name, ".data") == 0)
            data_sec = slice;
    }
    return text.rva != 0 && rdata.rva != 0 && data_sec.rva != 0;
}
std::uintptr_t locate_rtti_vtable_rva(std::uintptr_t base, std::uintptr_t rdata_rva,
                                      const std::vector<unsigned char>& rdata_buf,
                                      std::uintptr_t data_rva,
                                      const std::vector<unsigned char>& data_buf,
                                      const char* class_name) noexcept {
    char needle[64]{};
    const std::size_t class_len = std::strlen(class_name);
    if (class_len + 7 > sizeof(needle))
        return 0;
    std::memcpy(needle, ".?AV", 4);
    std::memcpy(needle + 4, class_name, class_len);
    std::memcpy(needle + 4 + class_len, "@@", 3); // includes trailing NUL
    const std::size_t needle_size = class_len + 7;

    const std::vector<unsigned char>* bufs[2] = {&rdata_buf, &data_buf};
    const std::uintptr_t rvas[2] = {rdata_rva, data_rva};
    std::uintptr_t name_rva = 0;
    for (int r = 0; r < 2 && !name_rva; ++r) {
        const auto& b = *bufs[r];
        if (b.size() < needle_size)
            continue;
        for (std::size_t i = 0; i + needle_size <= b.size(); ++i) {
            if (b[i] == '.' && std::memcmp(b.data() + i, needle, needle_size) == 0) {
                name_rva = rvas[r] + i;
                break;
            }
        }
    }
    if (name_rva < 0x10)
        return 0;
    const std::uint32_t td_rva = static_cast<std::uint32_t>(name_rva - 0x10);

    std::uintptr_t found_vt = 0;
    std::size_t found_count = 0;
    for (int r = 0; r < 2; ++r) {
        const auto& b = *bufs[r];
        for (std::size_t i = 0; i + 0x10 <= b.size(); i += 4) {
            std::uint32_t sig = 0, off = 0, cd_off = 0, desc = 0;
            std::memcpy(&sig, b.data() + i, 4);
            if (sig != 1u)
                continue;
            std::memcpy(&off, b.data() + i + 4, 4);
            std::memcpy(&cd_off, b.data() + i + 8, 4);
            std::memcpy(&desc, b.data() + i + 0x0C, 4);
            if (off != 0u || cd_off != 0u || desc != td_rva)
                continue;
            const std::uint64_t col_va = static_cast<std::uint64_t>(base + rvas[r] + i);
            for (int sr = 0; sr < 2; ++sr) {
                const auto& sb = *bufs[sr];
                for (std::size_t j = 0; j + 8 <= sb.size(); j += 8) {
                    std::uint64_t q = 0;
                    std::memcpy(&q, sb.data() + j, 8);
                    if (q == col_va) {
                        found_vt = rvas[sr] + j + 8;
                        if (++found_count > 1)
                            return 0;
                    }
                }
            }
        }
    }
    return found_count == 1 ? found_vt : 0;
}
bool resolve_runtime_layout(std::uintptr_t module, const IMAGE_NT_HEADERS64& nt,
                            RendererDiagnosticLayout& out) noexcept {
    out = RendererDiagnosticLayout{};
    SectionSlice text{}, rdata{}, data_sec{};
    if (!find_sections(module, nt, text, rdata, data_sec))
        return false;
    const std::size_t text_size =
        (text.vsize && text.rsize) ? std::min(text.vsize, text.rsize)
                                   : (text.vsize ? text.vsize : text.rsize);
    const std::size_t rdata_size = rdata.vsize ? rdata.vsize : rdata.rsize;
    const std::size_t data_size = data_sec.vsize ? data_sec.vsize : data_sec.rsize;
    if (text_size < 64 || rdata_size < 64 || data_size < 64 || text_size > 0x04000000u ||
        rdata_size > 0x04000000u || data_size > 0x04000000u)
        return false;

    std::vector<unsigned char> rdata_buf;
    std::vector<unsigned char> data_buf;
    std::vector<unsigned char> text_buf;
    try {
        rdata_buf.resize(rdata_size);
        data_buf.resize(data_size);
    } catch (...) {
        return false;
    }
    if (!read_bytes(module + rdata.rva, rdata_buf.data(), rdata_size) ||
        !read_bytes(module + data_sec.rva, data_buf.data(), data_size))
        return false;

    const std::uintptr_t device_vt = locate_rtti_vtable_rva(
        module, rdata.rva, rdata_buf, data_sec.rva, data_buf, "CRenderDeviceDx11");
    const std::uintptr_t buffer_vt = locate_rtti_vtable_rva(
        module, rdata.rva, rdata_buf, data_sec.rva, data_buf, "CVertexBufferDx11");
    if (!device_vt || !buffer_vt)
        return false;

    try {
        text_buf.resize(text_size);
    } catch (...) {
        return false;
    }
    if (!read_bytes(module + text.rva, text_buf.data(), text_size))
        return false;

    // 1. Locate static CRenderDeviceDx11 singleton (system_object) from its ctor
    //    store: lea rax, [rip + device_vt]; ... mov [rip + system_object], rax.
    std::uintptr_t sys_obj = 0;
    std::size_t sys_obj_count = 0;
    for (std::size_t i = 0; i + 7 <= text_size; ++i) {
        if (text_buf[i] != 0x48 || text_buf[i + 1] != 0x8D || text_buf[i + 2] != 0x05)
            continue;
        std::int32_t disp = 0;
        std::memcpy(&disp, text_buf.data() + i + 3, 4);
        const std::int64_t tgt = static_cast<std::int64_t>(text.rva + i + 7) + disp;
        if (tgt < 0 || static_cast<std::uintptr_t>(tgt) != device_vt)
            continue;
        const std::size_t end = std::min<std::size_t>(i + 0x28, text_size - 7);
        for (std::size_t j = i + 7; j <= end; ++j) {
            if (text_buf[j] != 0x48 || text_buf[j + 1] != 0x89 || text_buf[j + 2] != 0x05)
                continue;
            std::int32_t d2 = 0;
            std::memcpy(&d2, text_buf.data() + j + 3, 4);
            const std::int64_t cand = static_cast<std::int64_t>(text.rva + j + 7) + d2;
            if (cand >= static_cast<std::int64_t>(data_sec.rva) &&
                static_cast<std::uintptr_t>(cand) < data_sec.rva + data_size) {
                sys_obj = static_cast<std::uintptr_t>(cand);
                if (++sys_obj_count > 1)
                    return false;
                break;
            }
        }
    }
    std::uintptr_t live_vt = 0;
    if (sys_obj_count != 1 || !read(module + sys_obj, live_vt) || live_vt != module + device_vt)
        return false;

    // 2. Locate unique system_pointer in .data pointing to module + system_object.
    const std::uint64_t sys_obj_va = static_cast<std::uint64_t>(module + sys_obj);
    std::uintptr_t sys_ptr = 0;
    std::size_t sys_ptr_count = 0;
    for (std::size_t i = 0; i + 8 <= data_size; i += 8) {
        std::uint64_t q = 0;
        std::memcpy(&q, data_buf.data() + i, 8);
        if (q == sys_obj_va) {
            sys_ptr = data_sec.rva + i;
            if (++sys_ptr_count > 1)
                return false;
        }
    }
    std::uintptr_t live_sys = 0;
    if (sys_ptr_count != 1 || !read(module + sys_ptr, live_sys) || live_sys != module + sys_obj)
        return false;

    // 3. Locate execution_context paired with kRetirementContext (+0x40):
    //    mov [reg + disp32], rax; mov [reg + 0x40], rax.
    std::uintptr_t exec_ctx = 0;
    bool exec_found = false;
    for (std::size_t i = 0; i + 11 <= text_size; ++i) {
        if (text_buf[i] != 0x48 || text_buf[i + 1] != 0x89)
            continue;
        const unsigned char modrm = text_buf[i + 2];
        if (modrm != 0x81 && modrm != 0x83 && modrm != 0x86 && modrm != 0x87)
            continue;
        const unsigned char reg = static_cast<unsigned char>(modrm - 0x80u);
        if (text_buf[i + 7] != 0x48 || text_buf[i + 8] != 0x89 ||
            text_buf[i + 9] != static_cast<unsigned char>(0x40u | reg) ||
            text_buf[i + 10] != static_cast<unsigned char>(kRetirementContext))
            continue;
        std::int32_t disp = 0;
        std::memcpy(&disp, text_buf.data() + i + 3, 4);
        if (disp <= static_cast<std::int32_t>(kRetirementContext) || disp >= 0x40000)
            continue;
        const std::uintptr_t cand = static_cast<std::uintptr_t>(disp);
        if (!exec_found) {
            exec_ctx = cand;
            exec_found = true;
        } else if (exec_ctx != cand) {
            return false;
        }
    }
    if (!exec_found)
        return false;

    // 4. Locate pending vertex-buffer retirement queue offset via retirement loop
    //    and/or CRenderDeviceDx11 constructor CUtlLinkedList initialization.
    std::uintptr_t queue_retire = 0;
    std::size_t queue_retire_count = 0;
    static constexpr unsigned char kRetireCmpSig[] = {
        0x48, 0x8b, 0x5f, 0x40, 0x48, 0x85, 0xdb, 0x74,
        0x03, 0x8b, 0x5b, 0x10, 0x41, 0x39, 0x5d, 0x08};
    for (std::size_t i = 0; i + sizeof(kRetireCmpSig) <= text_size; ++i) {
        if (text_buf[i] != 0x48 ||
            std::memcmp(text_buf.data() + i, kRetireCmpSig, sizeof(kRetireCmpSig)) != 0)
            continue;
        const std::size_t back_min = i > 0x30 ? i - 0x30 : 0;
        for (std::size_t b = back_min; b + 7 <= i; ++b) {
            if (text_buf[b] == 0x48 && text_buf[b + 1] == 0x8D && text_buf[b + 2] == 0x97) {
                std::int32_t disp = 0;
                std::memcpy(&disp, text_buf.data() + b + 3, 4);
                if (disp > 0x48 && disp < 0x40000) {
                    queue_retire = static_cast<std::uintptr_t>(disp - 8);
                    ++queue_retire_count;
                }
            }
        }
    }

    std::uintptr_t queue_ctor = 0;
    std::size_t queue_ctor_count = 0;
    for (std::size_t i = 0; i + 20 <= text_size; ++i) {
        if (text_buf[i] != 0xC7 || text_buf[i + 1] != 0x05 || text_buf[i + 6] != 0xFF ||
            text_buf[i + 7] != 0xFF || text_buf[i + 8] != 0xFF || text_buf[i + 9] != 0xFF ||
            text_buf[i + 10] != 0xC7 || text_buf[i + 11] != 0x05 || text_buf[i + 16] != 0xFF ||
            text_buf[i + 17] != 0xFF || text_buf[i + 18] != 0x00 || text_buf[i + 19] != 0x00)
            continue;
        std::int32_t d1 = 0, d2 = 0;
        std::memcpy(&d1, text_buf.data() + i + 2, 4);
        std::memcpy(&d2, text_buf.data() + i + 12, 4);
        const std::int64_t a1 = static_cast<std::int64_t>(text.rva + i + 10) + d1;
        const std::int64_t a2 = static_cast<std::int64_t>(text.rva + i + 20) + d2;
        if (a2 != a1 + 4 || a1 < static_cast<std::int64_t>(sys_obj + 0x50) ||
            a1 >= static_cast<std::int64_t>(sys_obj + 0x40000))
            continue;
        queue_ctor = static_cast<std::uintptr_t>(a1 - 0x10 - static_cast<std::int64_t>(sys_obj));
        ++queue_ctor_count;
    }

    std::uintptr_t queue_off = 0;
    if (queue_retire_count == 1 && queue_ctor_count == 1) {
        if (queue_retire != queue_ctor)
            return false;
        queue_off = queue_retire;
    } else if (queue_retire_count == 1 && queue_ctor_count == 0) {
        queue_off = queue_retire;
    } else if (queue_ctor_count == 1 && queue_retire_count == 0) {
        queue_off = queue_ctor;
    } else {
        return false;
    }

    out.hash = observed_hash;
    out.image_size = nt.OptionalHeader.SizeOfImage;
    out.timestamp = nt.FileHeader.TimeDateStamp;
    out.system_pointer = sys_ptr;
    out.system_object = sys_obj;
    out.queue = queue_off;
    out.execution_context = exec_ctx;
    out.buffer_table = buffer_vt;
    out.table_begin = rdata.rva;
    out.table_end = rdata.rva + rdata_size;
    return true;
}
bool frame_at(std::uintptr_t system, std::uintptr_t offset, std::uint32_t& frame) noexcept {
    std::uintptr_t context = 0, table = 0;
    return layout && read(system + offset, context) && read(context, table) &&
           table >= renderer + layout->table_begin && table < renderer + layout->table_end &&
           read(context + 0x10, frame);
}
bool node_sample(const QueueHeader& header, std::uint16_t index, QueueNode& node,
                 std::uint32_t& stamp) noexcept {
    if (index == 0xffff || index >= header.allocated)
        return false;
    std::uintptr_t table = 0;
    return read(std::uintptr_t(header.storage) + std::uintptr_t(index) * sizeof(QueueNode), node) &&
           read(std::uintptr_t(node.buffer), table) && layout && table == renderer + layout->buffer_table &&
           read(std::uintptr_t(node.buffer) + 8, stamp);
}
bool node_unchanged(const QueueHeader& header, std::uint16_t index,
                    const QueueNode& before) noexcept {
    QueueNode after{};
    return read(std::uintptr_t(header.storage) + std::uintptr_t(index) * sizeof(QueueNode),
                after) &&
           std::memcmp(&before, &after, sizeof(after)) == 0;
}
void publish(unsigned char* memory, RendererDiagnostics& result) noexcept {
    publish_seqlocked(memory + kRendererDiagnosticsOffset, result);
}
void sample_queue(RendererDiagnostics& result) noexcept {
    auto finish = [&](RendererProbeState state, const char* message) {
        result.state = std::uint32_t(state);
        std::snprintf(result.message, sizeof(result.message), "%s", message);
    };
    if (!renderer) {
        finish(RendererProbeState::Waiting, "Waiting for the DirectX 11 renderer module.");
        return;
    }
    if (!verified || !layout) {
        finish(
            RendererProbeState::Unsupported,
            "Renderer fingerprint is not covered by this optional read-only probe. Camera support is unchanged.");
        return;
    }
    IMAGE_NT_HEADERS64 nt{};
    if (reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"rendersystemdx11.dll")) != renderer ||
        !headers(renderer, nt) || nt.FileHeader.TimeDateStamp != layout->timestamp ||
        nt.OptionalHeader.SizeOfImage != layout->image_size) {
        finish(RendererProbeState::Unreadable,
               "Renderer module changed or became unavailable; private diagnostic reads stopped.");
        return;
    }
    std::uintptr_t system = 0;
    QueueHeader before{}, after{};
    if (!read(renderer + layout->system_pointer, system) || system != renderer + layout->system_object ||
        !read(system + layout->queue, before)) {
        finish(RendererProbeState::Unreadable, "Renderer queue header is unavailable.");
        return;
    }
    result.flags |= 1;
    result.pending_count = before.count;
    result.capacity = before.capacity_flags & 0x7fff;
    result.allocated_slots = before.allocated;
    result.head_index = before.head;
    result.tail_index = before.tail;
    if (before.allocated > result.capacity || before.count > before.allocated ||
        (before.count && (before.storage < 0x10000 || before.storage > 0x00007fffffff0000ULL ||
                          before.head >= before.allocated || before.tail >= before.allocated))) {
        finish(RendererProbeState::Racing,
               "Queue metadata changed while sampled; this observation is incomplete.");
        return;
    }
    // Safety valve: the engine's queue capacity is 32767 and overflowing it is
    // fatal. Ask Dolly's overlay to stop optional rendering well before that so
    // the engine can drain. Hysteresis prevents flapping near the threshold.
    constexpr std::uint32_t kPressureHigh = 20000, kPressureLow = 8000;
    static bool pressure = false;
    if (!pressure && result.pending_count >= kPressureHigh)
        pressure = true;
    else if (pressure && result.pending_count <= kPressureLow)
        pressure = false;
    overlay_set_renderer_pressure(pressure);
    if (frame_at(system, kRetirementContext, result.retirement_frame))
        result.flags |= 4;
    if (frame_at(system, layout->execution_context, result.execution_frame))
        result.flags |= 8;
    QueueNode head{}, tail{};
    const bool head_ok =
        before.count && node_sample(before, before.head, head, result.head_buffer_frame);
    const bool tail_ok =
        before.count && node_sample(before, before.tail, tail, result.tail_buffer_frame);
    if (head_ok)
        result.flags |= 16;
    if (tail_ok)
        result.flags |= 32;
    // At most two nodes are observed; never traverse the engine's large queue
    // or acquire its lock. Equality is a best-effort consistency check, not a
    // guarantee of atomicity across separate renderer threads or reused slots.
    const bool stable = read(system + layout->queue, after) &&
                        std::memcmp(&before, &after, sizeof(before)) == 0 &&
                        (!head_ok || node_unchanged(before, before.head, head)) &&
                        (!tail_ok || node_unchanged(before, before.tail, tail));
    if (!stable) {
        result.flags &= ~(16u | 32u);
        finish(RendererProbeState::Racing,
               "Renderer queue changed during this bounded read-only sample.");
        return;
    }
    result.flags |= 2;
    finish(
        RendererProbeState::Supported,
        pressure
            ? "Renderer vertex-buffer queue is near capacity; Dolly paused its in-game drawing so the engine can recover. Stop replay skipping if the game remains slow."
            : "Read-only queue observation. Head/tail frame stamps are samples, not queue-wide minimum/maximum values.");
}
}
void renderer_diagnostics_probe(std::uintptr_t module, const char* sha256) noexcept {
    renderer = module;
    verified = false;
    layout = nullptr;
    image_size = 0;
    std::snprintf(observed_hash, sizeof(observed_hash), "%s", sha256 ? sha256 : "");
    IMAGE_NT_HEADERS64 nt{};
    if (module && headers(module, nt)) {
        image_size = nt.OptionalHeader.SizeOfImage;
        layout = renderer_diagnostic_layout(observed_hash, image_size, nt.FileHeader.TimeDateStamp);
        if (!layout && resolve_runtime_layout(module, nt, runtime_layout))
            layout = &runtime_layout;
        verified = layout != nullptr;
    }
}
void renderer_diagnostics_tick(unsigned char* memory) noexcept {
    if (!memory)
        return;
    auto now = GetTickCount64();
    if (now < next_sample)
        return;
    // Twice a second so the renderer-pressure safety valve can react before
    // the engine's 16-bit vertex-buffer queue overflows.
    next_sample = now + 500;
    RendererDiagnostics result{};
    std::memcpy(result.magic, "DLYGFX01", 8);
    result.abi = kRendererDiagnosticsAbi;
    result.sample = ++samples;
    result.uptime_ms = now;
    result.image_size = image_size;
    std::memcpy(result.renderer_hash, observed_hash, sizeof(observed_hash));
    const auto overlay = overlay_diagnostics();
    result.present_calls = overlay.present_calls;
    result.panel_frames = overlay.panel_frames;
    result.init_attempts = overlay.init_attempts;
    result.init_successes = overlay.init_successes;
    result.release_calls = overlay.release_calls;
    result.resize_calls = overlay.resize_calls;
    result.overlay_draw_frames = overlay.draw_frames;
    result.guide_frames = overlay.guide_frames;
    result.overlay_last_us = overlay.overlay_last_us;
    result.overlay_max_us = overlay.overlay_max_us;
    result.present_last_us = overlay.present_last_us;
    result.present_max_us = overlay.present_max_us;
    result.overlay_lock_skips = overlay.lock_skips;
    result.overlay_active_since_ms = overlay.overlay_active_since_ms;
    result.present_active_since_ms = overlay.present_active_since_ms;
    result.guide_lines = overlay.guide_lines;
    result.guide_labels = overlay.guide_labels;
    classify::diagnostic(result.layers, sizeof(result.layers));
    auto status = memory + kControlBytes;
    auto sequence = reinterpret_cast<volatile LONG*>(status + 8);
    LONG before = InterlockedCompareExchange(sequence, 0, 0);
    if (!(before & 1)) {
        std::memcpy(&result.main_view_frames, status + offsetof(Status, frame_count),
                    sizeof(result.main_view_frames));
        MemoryBarrier();
        if (before == InterlockedCompareExchange(sequence, 0, 0))
            result.flags |= 64;
    }
    sample_queue(result);
    publish(memory, result);
}
}
