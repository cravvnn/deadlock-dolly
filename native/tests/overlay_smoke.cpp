// Windows CI exercises the real DX11 overlay on WARP with synthetic editor
// state. No Deadlock modules, private addresses, injection, or console needed.
#include "dolly_overlay.hpp"
#include "dolly_editor.hpp"
#include "dolly_lite.hpp"
#include "dolly_replay_events.hpp"
#include "../src/dolly_ui_tokens_generated.hpp"
#include "dolly_bone_picker.hpp"
#include "dolly_object_picker.hpp"
#include "dolly_renderer_diagnostics.hpp"
#include "dolly_visualization_runtime.hpp"
#include "dolly_scene_sandbox_runtime.hpp"
#include "dolly_reshade.hpp"
#include "dolly_media.hpp"
#include "dolly_video.hpp"
#include "MinHook.h"
#include "imgui.h"
#include "imgui_internal.h"
#include "../src/dolly_overlay_panel.hpp"
#include "../src/dolly_anim_keys.hpp"
#include "../src/dolly_retry_backoff.hpp"
#include "../src/dolly_ui_storage.hpp"
#include <d3d11.h>
#include <dxgi.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <vector>
#include <string>
#include <fstream>
#include <algorithm>
#include <cmath>
#include <utility>
#include <iterator>
#include <functional>

namespace dolly { extern video::Status recording_status_stub; }

static ImGuiContext* screenshot_context = nullptr;
namespace {
bool available = false;
bool shader_loading_stub = false;
bool replay_info_known_stub = true;
std::uint32_t camera_revision_stub = 7;
double camera_time_bias_stub = 0;
double observed_framing_factor = 0;
bool curve_camera_rows_stub = false;
unsigned camera_first_stub = 0;
HWND attached = nullptr;
dolly::EditorSnapshot snapshot;
bool observed_mouse_down[5]{};
bool observed_key_w = false, observed_key_s = false, observed_left_alt = false;
bool observed_focus_lost = false;
bool present_keeps_os_cursor = false;
struct ObservedAction {
    dolly::EditorAction action;
    double value, revision, time;
    dolly::CameraPose pose{};
};
std::vector<ObservedAction> observed_actions;
std::vector<ObservedAction> observed_previews;
void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}
std::wstring layout_test_directory() {
    wchar_t temporary[MAX_PATH]{};
    require(GetTempPathW(MAX_PATH,temporary)>0,"Layout test temporary directory unavailable");
    const auto directory=std::wstring(temporary)+L"DollyUi-\u00dc-\u6d4b\u8bd5-"+
        std::to_wstring(GetCurrentProcessId())+L"-"+std::to_wstring(GetTickCount64());
    require(CreateDirectoryW(directory.c_str(),nullptr)!=FALSE,"Cannot create isolated Unicode layout directory");
    return directory;
}
void write_layout_fixture(const std::wstring& path,const std::string& bytes) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"Cannot open isolated layout fixture for writing");
    DWORD written=0;
    const bool okay=WriteFile(file,bytes.data(),DWORD(bytes.size()),&written,nullptr) &&
        written==bytes.size() && FlushFileBuffers(file);
    CloseHandle(file);require(okay,"Cannot write isolated layout fixture bytes");
}
std::string read_layout_fixture(const std::wstring& path) {
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                            nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(file!=INVALID_HANDLE_VALUE,"Cannot open isolated layout fixture for reading");
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(file,&size) || size.QuadPart<0 || size.QuadPart>2*1024*1024) {
        CloseHandle(file);require(false,"Isolated layout fixture has an unexpected size");
    }
    std::string bytes(std::size_t(size.QuadPart),'\0');DWORD count=0;
    const bool okay=ReadFile(file,bytes.data(),DWORD(bytes.size()),&count,nullptr) && count==bytes.size();
    CloseHandle(file);require(okay,"Cannot read isolated layout fixture bytes");return bytes;
}
// Expensive Present-thread retries (overlay init, layout saves) back off and
// reset on success or a new identity instead of repeating every few seconds.
void retry_backoff_regressions() {
    dolly::RetryBackoff backoff{2, 60};
    require(backoff.due(0, 7), "A fresh retry backoff blocks the first attempt");
    double now = 0, expected = 2;
    for (int failure = 0; failure < 8; ++failure) {
        backoff.failed(now);
        require(backoff.delay == expected && !backoff.due(now + expected - .5, 7) &&
                    backoff.due(now + expected, 7),
                "Retry backoff does not double up to its limit");
        now += expected;
        expected = std::min(expected * 2, 60.0);
    }
    require(backoff.delay == 60, "Retry backoff exceeded its limit");
    backoff.failed(now);
    require(!backoff.due(now + 1, 7) && backoff.due(now + 1, 8),
            "A new identity still waits out the old backoff");
    backoff.failed(now);
    require(backoff.delay == 2, "A new identity kept the old backoff");
    backoff.defer(now, 2);
    require(backoff.delay == 2 && !backoff.due(now + 1, 8) && backoff.due(now + 2, 8),
            "A deferred retry changed the backoff");
    backoff.failed(now);
    backoff.clear();
    require(backoff.due(now, 8) && backoff.delay == 0, "Success did not clear the retry backoff");
    std::puts("Retry backoff doubles to its limit and resets on success or a new identity.");
    // The rail and both rail pickers share one clamped layout scale.
    require(dolly::rail_layout_scale(ImVec2(1920, 1080)) == 1 &&
                dolly::rail_layout_scale(ImVec2(3840, 1080)) == 1 &&
                dolly::rail_layout_scale(ImVec2(960, 1080)) == .5f &&
                dolly::rail_layout_scale(ImVec2(320, 200)) == .25f,
            "Rail layout scale is not the clamped 1920x1080 ratio");
}

void ui_storage_regressions() {
    const auto directory=layout_test_directory(),path=directory+L"\\layout.ini",backup=path+L".bak",orphan=path+L".tmp";
    const std::string a="[Window][Deadlock Dolly]\nPos=140,90\nSize=700,400\nCollapsed=0\n\n"
        "[DollyUI][Preferences]\nCustom=1\nEditorCustom=1\nReducedMotion=1\nSections0=1,0,2,3\n\n";
    const std::string b="[Window][Deadlock Dolly]\nPos=220,130\nSize=720,420\nCollapsed=0\n\n"
        "[DollyUI][Preferences]\nCustom=1\nEditorCustom=1\nReducedMotion=0\nSections0=0,1,2,3\n\n";
    std::string payload;bool recovered=false;
    require(dolly::save_ui_layout(path,a),"First managed layout save failed on a Unicode path");
    require(read_layout_fixture(path)==read_layout_fixture(backup),"First layout save did not create a valid redundant copy");
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==a && !recovered,
            "A saved primary layout did not round-trip exactly");
    require(dolly::save_ui_layout(path,b),"Second managed layout save failed");
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==b && !recovered,
            "A valid primary did not win over its older backup");
    const auto primary_bytes=read_layout_fixture(path);
    HANDLE locked=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,nullptr);
    require(locked!=INVALID_HANDLE_VALUE,"Cannot lock the isolated primary against atomic replacement");
    const bool replaced=dolly::save_ui_layout(path,a);
    const auto locked_bytes=read_layout_fixture(path);CloseHandle(locked);
    require(!replaced && locked_bytes==primary_bytes,
            "A failed atomic replacement truncated or changed the previous primary");
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==b && !recovered,
            "The prior primary became unusable after a failed save");
    std::string backup_payload;
    require(dolly::load_ui_layout(backup,backup_payload,&recovered) && !recovered &&
                (backup_payload==a || backup_payload==b),
            "A failed save left no independently valid backup generation");
    std::string corrupt=primary_bytes;const auto position_digit=corrupt.find("Pos=220");
    require(position_digit!=std::string::npos,"Checksum fixture has no printable payload position");
    corrupt[position_digit+4]='3';write_layout_fixture(path,corrupt);
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==backup_payload && recovered,
            "Checksum-corrupt primary did not recover the last validated backup");
    write_layout_fixture(path,"");
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==backup_payload && recovered,
            "An empty primary did not recover the validated backup");
    require(DeleteFileW(path.c_str()),"Cannot simulate a missing primary layout");
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==backup_payload && recovered,
            "A missing primary did not recover the validated backup");
    write_layout_fixture(path,a);
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==a && !recovered,
            "A valid legacy layout was discarded or lost to a stale backup");
    const auto legacy_bytes=read_layout_fixture(path);
    require(!dolly::save_ui_layout(path,a+";"+std::string(dolly::kUiLayoutMaxFileBytes,'x')+"\n") &&
                read_layout_fixture(path)==legacy_bytes,
            "An oversized save replaced a valid legacy layout");
    write_layout_fixture(path,"truncated");write_layout_fixture(backup,"truncated");
    require(!dolly::load_ui_layout(path,payload,&recovered),"Invalid primary and backup were accepted as a layout");
    require(DeleteFileW(path.c_str()) && DeleteFileW(backup.c_str()),"Cannot prepare orphan-temporary layout check");
    write_layout_fixture(orphan,a);
    require(!dolly::load_ui_layout(path,payload,&recovered),"An uncommitted temporary file was treated as saved layout data");
    // Crash-orphaned save temporaries: an exited owner's and a day-old one are
    // removed on load; a live owner's in-flight file and other names are kept.
    STARTUPINFOW startup{};startup.cb=sizeof(startup);PROCESS_INFORMATION exited{};
    wchar_t exit_command[]=L"cmd.exe /c exit 0";
    require(CreateProcessW(nullptr,exit_command,nullptr,nullptr,FALSE,CREATE_NO_WINDOW,nullptr,nullptr,
                           &startup,&exited),"Cannot start a short-lived temporary owner");
    CloseHandle(exited.hThread);
    require(WaitForSingleObject(exited.hProcess,10000)==WAIT_OBJECT_0,"Temporary owner did not exit");
    // The open handle keeps the exited process id from being reused meanwhile.
    const auto dead_id=std::to_wstring(exited.dwProcessId),own_id=std::to_wstring(GetCurrentProcessId());
    const auto dead=path+L".tmp."+dead_id+L".1.1",dead_backup=backup+L".tmp."+dead_id+L".1.2",
               live=path+L".tmp."+own_id+L".1.3",aged=path+L".tmp."+own_id+L".1.4",
               foreign=path+L".tmp."+dead_id+L".x.5";
    for(const auto* name:{&dead,&dead_backup,&live,&aged,&foreign}) write_layout_fixture(*name,a);
    HANDLE aging=CreateFileW(aged.c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ,nullptr,OPEN_EXISTING,
                             FILE_ATTRIBUTE_NORMAL,nullptr);
    require(aging!=INVALID_HANDLE_VALUE,"Cannot open the aged temporary fixture");
    FILETIME now{};GetSystemTimeAsFileTime(&now);
    ULARGE_INTEGER stamp{};stamp.LowPart=now.dwLowDateTime;stamp.HighPart=now.dwHighDateTime;
    stamp.QuadPart-=2ull*24*60*60*10000000;
    FILETIME old{stamp.LowPart,stamp.HighPart};
    const bool aged_set=SetFileTime(aging,nullptr,nullptr,&old)!=0;CloseHandle(aging);
    require(aged_set,"Cannot age the temporary fixture");
    write_layout_fixture(path,a);
    require(dolly::load_ui_layout(path,payload,&recovered) && payload==a && !recovered,
            "Stale temporary cleanup changed the loaded layout");
    CloseHandle(exited.hProcess);
    const auto present=[](const std::wstring& name){return GetFileAttributesW(name.c_str())!=INVALID_FILE_ATTRIBUTES;};
    require(!present(dead) && !present(dead_backup),"An exited process's save temporaries were kept");
    require(!present(aged),"A save temporary older than a day was kept");
    require(present(live),"A live process's in-flight save temporary was removed");
    require(present(foreign),"A file outside the temporary name shape was removed");
    require(DeleteFileW(live.c_str()) && DeleteFileW(foreign.c_str()) && DeleteFileW(path.c_str()),
            "Cannot clean stale temporary fixtures");
    require(DeleteFileW(orphan.c_str()) && RemoveDirectoryW(directory.c_str()),"Cannot clean isolated layout storage fixtures");
    std::puts("Managed layout storage: Unicode, atomic replacement failure, checksum/backup recovery, legacy data and orphan exclusion passed.");
}

void append_u32(std::vector<unsigned char>& out, std::uint32_t value) {
    for (unsigned i = 0; i < 4; ++i)
        out.push_back(static_cast<unsigned char>(value >> (8 * i)));
}
void append_double(std::vector<unsigned char>& out, double value) {
    std::uint64_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    for (unsigned i = 0; i < 8; ++i)
        out.push_back(static_cast<unsigned char>(bits >> (8 * i)));
}
void append_u64(std::vector<unsigned char>& out, std::uint64_t value) {
    for (unsigned i = 0; i < 8; ++i)
        out.push_back(static_cast<unsigned char>(value >> (8 * i)));
}
// Real optional viewer wire, with authoring metadata for the entire shot. This
// deliberately exceeds the camera-list page in the graph selection regression.
std::vector<unsigned char> curve_packet(unsigned count = 10, unsigned revision = 7,
                                        std::uint64_t session = 0x12345678abcdef01ULL,
                                        double change = 0, bool step_x = false, unsigned selected = 0,
                                        double yaw_offset = 0, bool unwrapped = false, bool position_only_change = false,
                                        double key_step = 3, double key_start = 0,
                                        const std::vector<dolly::CameraPose>* explicit_keys = nullptr,
                                        const std::vector<dolly::CameraPose>* authored_keys = nullptr,
                                        bool tangents = false, unsigned tangent_mode = 0, double tangent_value = 5) {
    require(count >= 1 && key_step>0 && key_start>=0, "Curve fixture needs ordered camera times");
    // Screenshot-only input can come from the real Python compiler so the
    // displayed Hermite curve and its published handle slopes share one source.
    // Ordinary regression fixtures never read external packets.
    if(std::getenv("DOLLY_UI_TEST_LAYOUT")) if(const auto* file=std::getenv("DOLLY_UI_TEST_CAPTURE_PACKET")) {
        std::ifstream input(file,std::ios::binary|std::ios::ate);
        require(input.good(),"Cannot open compiled screenshot viewer packet");
        const auto size=static_cast<std::streamoff>(input.tellg());
        require(size>=std::streamoff(dolly::kVisualizationHeaderBytes) &&
                size<=std::streamoff(dolly::kVisualizationMappingBytes),"Compiled screenshot packet exceeds viewer bounds");
        std::vector<unsigned char> packet(static_cast<std::size_t>(size));input.seekg(0);
        input.read(reinterpret_cast<char*>(packet.data()),size);
        require(input.good(),"Cannot read complete compiled screenshot viewer packet");
        dolly::VisualizationPath path;std::string error;
        require(path.load(packet.data(),packet.size(),error),"Compiled screenshot viewer packet failed normal parser");
        require(path.enabled() && path.camera_count()==count && path.selected_camera()==selected &&
                path.project_revision()==revision && path.session_id()==session &&
                path.graph_keys().front().time==key_start &&
                path.graph_keys().back().time==key_start+(count-1)*key_step,
                "Compiled screenshot packet differs from the requested scene identity/times");
        return packet;
    }
    std::vector<dolly::CameraPose> keys;
    const double other_change=position_only_change ? 0 : change;
    for (unsigned i = 0; i < count; ++i)
        keys.push_back({100.12345678901234 + 20 * std::sin(i * .6) + change,
                        -50 + 12 * std::cos(i * .4) - other_change * .6,
                        30 + 10 * std::sin(i * .7) + other_change * .4,
                        5 + 3 * std::sin(i * .5) + other_change * .1,
                        10 + 18 * std::sin(i * .4) + i * 4.0 + other_change * .2 + yaw_offset,
                        5 * std::sin(i * .3) - other_change * .1,
                        16.0 / 9 + .4 * std::sin(i * .6) + other_change * .01});
    if(explicit_keys) {
        require(explicit_keys->size()==count,"Explicit curve fixture key count differs");
        keys=*explicit_keys;
    }
    require(!authored_keys || authored_keys->size()==count,"Authored curve fixture key count differs");
    const double end = key_start+(count-1)*key_step;
    std::vector<unsigned char> path{'D', 'L', 'Y', 'P', 'A', 'T', 'H', 0};
    append_u32(path, 1);
    append_u32(path, count - 1);
    append_u32(path, 7);
    append_u32(path, 0);
    append_double(path, end);
    append_double(path, key_start);
    append_double(path, end);
    for (double value : keys.front()) append_double(path, value);
    for (double value : keys.back()) append_double(path, value);
    for (unsigned key = 1; key < count; ++key) {
        append_double(path, key_start+(key-1)*key_step);
        append_double(path, key_start+key*key_step);
        for (unsigned channel = 0; channel < 7; ++channel) {
            append_u32(path, step_x && channel==0 ? 0 : 1);
            append_u32(path, channel >= 3 ? 1 : 0);
            append_double(path, keys[key - 1][channel]);
            append_double(path, keys[key][channel]);
            append_double(path, 0);
            append_double(path, 0);
        }
    }
    std::vector<unsigned char> packet{'D', 'L', 'Y', 'V', 'I', 'S', '0', '1'};
    append_u32(packet, 2); // Complete, even mapping sequence.
    append_u32(packet, tangents ? 4 : 3);
    append_u32(packet, 1);
    append_u32(packet, selected);
    append_u32(packet, count);
    append_u32(packet, static_cast<std::uint32_t>(path.size()));
    append_u32(packet, 128);
    append_u32(packet, 8);
    append_u32(packet, revision);
    append_u64(packet, session);
    append_u32(packet, count * (tangents ? 136 : 64));
    append_u32(packet, (unwrapped ? 1 : 0) | (tangents ? 2 : 0));
    append_u32(packet, 0);
    require(packet.size() == dolly::kVisualizationHeaderBytes, "Curve fixture header size drifted");
    for (unsigned key = 0; key < count; ++key) append_double(packet, key_start+key*key_step);
    for (unsigned key = 0; key < count; ++key) {
        for (double value : authored_keys ? (*authored_keys)[key] : keys[key]) append_double(packet, value);
        append_u32(packet, key == 1 ? 1 : 0); // One attached key exercises read-only UI.
        append_u32(packet, 0);
        if(tangents) for(unsigned axis=0;axis<3;++axis) {
            append_u32(packet,tangent_mode);append_u32(packet,0);
            append_double(packet,tangent_mode==1 ? 0 : tangent_value);append_double(packet,tangent_mode==1 ? 0 : tangent_value);
        }
    }
    packet.insert(packet.end(), path.begin(), path.end());
    return packet;
}
std::vector<unsigned char> viewer_packet(double first_x = 100, std::uint32_t revision = 0) {
    // These two synthetic cameras project to the right of the panel. Their
    // connecting segment and glyphs must remain visible in paused flight.
    const dolly::CameraPose a{first_x, -60, 0, 0, 0, 0, 4.0 / 3.0};
    const dolly::CameraPose b{100, -90, 15, 0, 0, 0, 4.0 / 3.0};
    std::vector<unsigned char> path{'D', 'L', 'Y', 'P', 'A', 'T', 'H', 0};
    append_u32(path, 1);
    append_u32(path, 1);
    append_u32(path, 7);
    append_u32(path, 0);
    append_double(path, 3);
    append_double(path, 0);
    append_double(path, 3);
    for (double value : a)
        append_double(path, value);
    for (double value : b)
        append_double(path, value);
    append_double(path, 0);
    append_double(path, 3);
    for (unsigned i = 0; i < 7; ++i) {
        append_u32(path, 1);
        append_u32(path, i >= 3 ? 1 : 0);
        append_double(path, a[i]);
        append_double(path, b[i]);
        append_double(path, 0);
        append_double(path, 0);
    }
    std::vector<unsigned char> packet{'D', 'L', 'Y', 'V', 'I', 'S', '0', '1'};
    append_u32(packet, 2);
    append_u32(packet, 1);
    append_u32(packet, 1);
    append_u32(packet, 1);
    append_u32(packet, 2);
    append_u32(packet, static_cast<std::uint32_t>(path.size()));
    append_u32(packet, 128);
    append_u32(packet, 8);
    if (revision) {
        // ABI 2 carries the project revision the guides were compiled from.
        packet[12] = 2;
        append_u32(packet, revision);
    }
    packet.resize(dolly::kVisualizationHeaderBytes);
    append_double(packet, 0);
    append_double(packet, 3);
    packet.insert(packet.end(), path.begin(), path.end());
    return packet;
}
class SyntheticViewer {
    HANDLE mapping = nullptr;
    unsigned char* memory = nullptr;
    HANDLE preview_mapping=nullptr;
    unsigned char* preview_memory=nullptr;
    std::uint32_t preview_sequence=0;
    std::wstring name, viewer_name;
    std::uint32_t sequence = 0;

public:
    SyntheticViewer() {
        name = L"Local\\Dolly.Overlay.Smoke." + std::to_wstring(GetCurrentProcessId()) + L"." +
               std::to_wstring(GetTickCount64());
        viewer_name = name + L".viewer";
        dolly::visualization_worker_tick(name.c_str(), true);
        require(dolly::visualization_runtime_state() == dolly::VisualizationRuntimeState::Waiting &&
                    !dolly::visualization_snapshot(),
                "Missing optional viewer mapping must not publish guides");
        dolly::visualization_worker_tick(name.c_str(), false);
        mapping = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                     static_cast<DWORD>(dolly::kVisualizationMappingBytes),
                                     viewer_name.c_str());
        require(mapping != nullptr, "Could not create synthetic viewer mapping");
        memory = static_cast<unsigned char*>(
            MapViewOfFile(mapping, FILE_MAP_ALL_ACCESS, 0, 0, dolly::kVisualizationMappingBytes));
        if (!memory) {
            CloseHandle(mapping);
            mapping = nullptr;
            throw std::runtime_error("Could not map synthetic viewer packet");
        }
        publish(viewer_packet());
        dolly::visualization_worker_tick(name.c_str(), true);
        const auto path = dolly::visualization_snapshot();
        require(dolly::visualization_runtime_state() == dolly::VisualizationRuntimeState::Ready &&
                    path && path->enabled() && path->camera_count() == 2,
                "Valid optional viewer mapping did not publish cameras");
    }
    ~SyntheticViewer() { close(); }
    void close() noexcept {
        dolly::visualization_worker_tick(name.c_str(), false);
        if(preview_memory) {UnmapViewOfFile(preview_memory);preview_memory=nullptr;}
        if(preview_mapping) {CloseHandle(preview_mapping);preview_mapping=nullptr;}
        if (memory) {
            UnmapViewOfFile(memory);
            memory = nullptr;
        }
        if (mapping) {
            CloseHandle(mapping);
            mapping = nullptr;
        }
    }
    void publish(const std::vector<unsigned char>& packet) {
        require(packet.size() >= 12 && packet.size() <= dolly::kVisualizationMappingBytes,
                "Invalid synthetic viewer packet size");
        sequence += 2;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(memory + 8),
                            static_cast<LONG>(sequence - 1));
        std::memcpy(memory, packet.data(), 8);
        std::memcpy(memory + 12, packet.data() + 12, packet.size() - 12);
        MemoryBarrier();
        InterlockedExchange(reinterpret_cast<volatile LONG*>(memory + 8),
                            static_cast<LONG>(sequence));
    }
    void publish_preview(const std::vector<unsigned char>& packet) {
        require(packet.size()>=64 && packet.size()<=dolly::kVisualizationMappingBytes,"Invalid synthetic preview length");
        if(!preview_memory) {
            const auto requested=viewer_name+L".preview";
            preview_mapping=CreateFileMappingW(INVALID_HANDLE_VALUE,nullptr,PAGE_READWRITE,0,
                DWORD(dolly::kVisualizationMappingBytes),requested.c_str());
            require(preview_mapping!=nullptr,"Cannot create synthetic preview mapping");
            preview_memory=static_cast<unsigned char*>(MapViewOfFile(preview_mapping,FILE_MAP_ALL_ACCESS,0,0,dolly::kVisualizationMappingBytes));
            require(preview_memory!=nullptr,"Cannot map synthetic preview packet");
        }
        preview_sequence+=2;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(preview_memory+8),LONG(preview_sequence-1));
        std::memcpy(preview_memory,packet.data(),8);std::memcpy(preview_memory+12,packet.data()+12,packet.size()-12);
        MemoryBarrier();InterlockedExchange(reinterpret_cast<volatile LONG*>(preview_memory+8),LONG(preview_sequence));
    }
    void tick() {
        Sleep(110);
        dolly::visualization_worker_tick(name.c_str(), true);
    }
    void check_lifecycle() {
        const auto before = dolly::visualization_snapshot();
        InterlockedExchange(reinterpret_cast<volatile LONG*>(memory + 8),
                            static_cast<LONG>(sequence + 1));
        tick();
        require(dolly::visualization_runtime_state() ==
                        dolly::VisualizationRuntimeState::Updating &&
                    dolly::visualization_snapshot() == before,
                "In-progress viewer write must retain the last complete snapshot");
        auto invalid = viewer_packet();
        invalid[0] = 'X';
        publish(invalid);
        tick();
        require(dolly::visualization_runtime_state() == dolly::VisualizationRuntimeState::Invalid &&
                    !dolly::visualization_snapshot(),
                "Invalid viewer packet left stale guides active");
        publish(viewer_packet());
        tick();
        require(dolly::visualization_runtime_state() == dolly::VisualizationRuntimeState::Ready &&
                    dolly::visualization_snapshot(),
                "Viewer did not recover after a valid replacement packet");
        close();
        require(dolly::visualization_runtime_state() ==
                        dolly::VisualizationRuntimeState::Disconnected &&
                    !dolly::visualization_snapshot(),
                "Disconnected editor left guides active");
        HANDLE remaining = OpenFileMappingW(FILE_MAP_READ, FALSE, viewer_name.c_str());
        if (remaining)
            CloseHandle(remaining);
        require(remaining == nullptr, "Viewer retained its mapping after disconnect");
    }
};

std::vector<unsigned char> preview_packet(const std::vector<unsigned char>& inner,unsigned source,unsigned token,
                                         unsigned index,unsigned channel,double time,unsigned revision=7,
                                         std::uint64_t session=0x12345678abcdef01ULL) {
    std::vector<unsigned char> packet{'D','L','Y','P','R','V','0','1'};
    append_u32(packet,2);append_u32(packet,1);append_u32(packet,inner.empty() ? 0 : 1);
    append_u32(packet,source);append_u32(packet,token);append_u32(packet,revision);append_u64(packet,session);
    append_u32(packet,index);append_u32(packet,channel);append_double(packet,time);
    append_u32(packet,unsigned(inner.size()));append_u32(packet,0);
    require(packet.size()==64,"Synthetic preview envelope size drifted");
    packet.insert(packet.end(),inner.begin(),inner.end());return packet;
}

static void preview_runtime_regressions(SyntheticViewer& viewer) {
    auto base_bytes=curve_packet(10,7,0x12345678abcdef01ULL,0,false,4,0,false,false,3,0,nullptr,nullptr,true,3);
    auto draft_bytes=curve_packet(10,7,0x12345678abcdef01ULL,10,false,4,0,false,true,3,0,nullptr,nullptr,true,3);
    viewer.publish(base_bytes);viewer.tick();const auto base=dolly::visualization_snapshot();
    auto packet=preview_packet(draft_bytes,1,6001,4,0,12);
    viewer.publish_preview(packet);viewer.tick();auto preview=dolly::visualization_preview_snapshot();
    require(preview && preview->path->points().front()[0]==base->points().front()[0]+10 &&
            dolly::visualization_snapshot()==base,"Render-only mapping replaced or failed to preview the committed path");
    dolly::VisualizationView view;view.pose={0,0,0,0,0,0,16./9};view.horizontal_fov=90;view.width=1920;view.height=1080;
    dolly::VisualizationGeometry before,after;
    require(dolly::project_visualization(*base,view,before) && dolly::project_visualization(*preview->path,view,after) &&
            before.line_count && after.line_count && before.lines[0].a.x!=after.lines[0].a.x,
            "Preview did not deform the scene projection at a fixed camera viewpoint");
    dolly::OverlayPanel policy;dolly::EditorSnapshot state{};
    state.enabled=state.ready=state.paused=state.manual_active=true;state.owner=dolly::EditorOwner::Flight;
    state.view_width=1920;state.view_height=1080;state.focused=false;
    require(policy.preview_guides_visible(state,*preview) && policy.guides_visible(state),
            "Desktop editing cannot retain preview and committed fallback without focus");
    state.playing=true;require(!policy.preview_guides_visible(state,*preview),"Playback renders a draft preview");state.playing=false;
    const auto recording=dolly::recording_status_stub.state;
    dolly::recording_status_stub.state=dolly::video::State::starting;
    require(!policy.preview_guides_visible(state,*preview),"Recording renders a draft preview");
    dolly::recording_status_stub.state=recording;
    // The lease is 750 ms and is compared against GetTickCount64, which advances
    // in ~15.6 ms system-tick steps. Sleeping only just past the lease made the
    // quantised difference land on exactly 750 every so often, failing the strict
    // ">" comparison. Sleep well past one tick so the check measures the lease
    // rather than the clock's resolution.
    Sleep(900);
    require(!dolly::visualization_preview_snapshot(),
            "Unrefreshed preview survived its lease");
    require(dolly::visualization_snapshot()==base,
            "An unrefreshed preview discarded the saved graph");
    viewer.publish_preview(packet);viewer.tick();require(bool(dolly::visualization_preview_snapshot()),"Fresh heartbeat did not renew preview");
    auto empty=preview_packet({},0,0,0,0,0,0,0);viewer.publish_preview(empty);viewer.tick();
    require(!dolly::visualization_preview_snapshot(),"Empty invalid-draft clear left preview visible");
    viewer.publish_preview(packet);viewer.tick();require(bool(dolly::visualization_preview_snapshot()),"Invalid draft could not recover within its gesture");
    viewer.publish_preview(preview_packet({},1,6001,4,0,12));viewer.tick();
    viewer.publish_preview(packet);viewer.tick();
    require(!dolly::visualization_preview_snapshot(),"A terminal desktop token revived from a late packet");
    const auto token=dolly::visualization_begin_native_preview(*base,4,0);
    packet=preview_packet(draft_bytes,2,token,4,0,12);viewer.publish_preview(packet);viewer.tick();
    require(bool(dolly::visualization_preview_snapshot()),"Current native gesture could not render its draft");
    dolly::visualization_end_native_preview(token);
    require(!dolly::visualization_preview_snapshot(),"Native cancellation waited for Python before hiding preview");
    viewer.publish_preview(packet);viewer.tick();require(!dolly::visualization_preview_snapshot(),"Late native packet revived a cancelled gesture");
    packet=preview_packet(draft_bytes,1,6002,4,0,12);viewer.publish_preview(packet);viewer.tick();
    auto invalid=packet;invalid[0]='X';viewer.publish_preview(invalid);viewer.tick();
    require(!dolly::visualization_preview_snapshot() && dolly::visualization_snapshot()==base &&
            dolly::visualization_runtime_state()==dolly::VisualizationRuntimeState::Ready,
            "Invalid optional preview damaged the authoritative viewer boundary");
    viewer.publish_preview(packet);viewer.tick();
    viewer.publish(curve_packet(10,8,0x12345678abcdef01ULL,0,false,4,0,false,false,3,0,nullptr,nullptr,true,3));viewer.tick();
    require(!dolly::visualization_preview_snapshot(),"Changed committed revision retained an old preview");
    viewer.publish(viewer_packet());viewer.tick();
}

struct DrawRegions {
    std::size_t panel = 0, guides = 0;
};
DrawRegions render_regions(IDXGISwapChain* chain, ID3D11Device* device,
                           ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                           ID3D11Texture2D* backbuffer) {
    // Compare broad regions rather than exact antialiased pixels or UI text
    // positions. Clear each frame so hidden guides cannot pass with old pixels.
    const FLOAT clear[4] = {.04f, .08f, .95f, 1};
    context->ClearRenderTargetView(target, clear);
    context->OMSetRenderTargets(1, &target, nullptr);
    require(SUCCEEDED(chain->Present(0, 0)), "Viewer visibility Present failed");
    D3D11_TEXTURE2D_DESC desc{};
    backbuffer->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = 0;
    desc.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &staging)),
            "Viewer readback texture creation failed");
    context->CopyResource(staging, backbuffer);
    D3D11_MAPPED_SUBRESOURCE pixels{};
    if (FAILED(context->Map(staging, 0, D3D11_MAP_READ, 0, &pixels))) {
        staging->Release();
        throw std::runtime_error("Viewer backbuffer readback failed");
    }
    DrawRegions result;
    ImGui::SetCurrentContext(screenshot_context);
    const float sx = desc.Width / ImGui::GetIO().DisplaySize.x;
    const float sy = desc.Height / ImGui::GetIO().DisplaySize.y;
    for (UINT y = 0; y < desc.Height; ++y) {
        const auto* row = static_cast<const unsigned char*>(pixels.pData) + y * pixels.RowPitch;
        for (UINT x = 0; x < desc.Width; ++x) {
            const auto* pixel = row + x * 4;
            const bool changed = pixel[0] < 7 || pixel[0] > 13 || pixel[1] < 17 || pixel[1] > 23 ||
                                 pixel[2] < 239 || pixel[2] > 245;
            if (!changed)
                continue;
            bool over_ui = false;
            for (const auto* item : screenshot_context->Windows)
                if (item->Active && x / sx >= item->Pos.x - 16 && x / sx < item->Pos.x + item->Size.x + 16 &&
                    y / sy >= item->Pos.y - 16 && y / sy < item->Pos.y + item->Size.y + 16) {
                    over_ui = true;
                    break;
                }
            if (over_ui)
                ++result.panel;
            else
                ++result.guides;
        }
    }
    context->Unmap(staging, 0);
    staging->Release();
    return result;
}
void check_guide_visibility(IDXGISwapChain* chain, ID3D11Device* device,
                            ID3D11DeviceContext* context, ID3D11RenderTargetView* target,
                            ID3D11Texture2D* backbuffer) {
    const auto original = snapshot;
    snapshot.owner = dolly::EditorOwner::Flight;
    const auto flight = snapshot;
    auto draw = [&]() { return render_regions(chain, device, context, target, backbuffer); };
    const auto counters_before = dolly::overlay_diagnostics();
    auto pixels = draw();
    const auto counters_flight = dolly::overlay_diagnostics();
    require(counters_flight.draw_frames == counters_before.draw_frames + 1 &&
                counters_flight.guide_frames == counters_before.guide_frames + 1 &&
                counters_flight.panel_frames == counters_before.panel_frames,
            "Guide-only drawing must have its own counter without counting a panel frame");
    require(counters_flight.guide_lines > 0 && counters_flight.guide_labels > 0,
            "Guide diagnostics omitted the projected geometry");
    require(!counters_flight.overlay_active_since_ms && !counters_flight.present_active_since_ms,
            "Completed Present left an active rendering timer");
    require(counters_flight.overlay_max_us >= counters_flight.overlay_last_us &&
                counters_flight.present_max_us >= counters_flight.present_last_us,
            "Overlay and original-Present timings are inconsistent");
    require(pixels.guides > 30 && pixels.panel == 0,
            "Paused flight must retain camera guides without leaving editor panels visible");
    // Exercise the supported narrow layout here so the centered editor leaves
    // room for the synthetic world-space guide fixture on the right.
    snapshot.owner = dolly::EditorOwner::Panel;
    draw();
    ImGui::SetCurrentContext(screenshot_context);
    if (auto* panel = ImGui::FindWindowByName("Deadlock Dolly")) {
        screenshot_context->NavNextActivateId=panel->GetID("Layout");draw();draw();
        auto* layout=screenshot_context->OpenPopupStack.back().Window;
        screenshot_context->NavNextActivateId=layout->GetID("Arrange panels");draw();draw();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape,true);draw();
        ImGui::GetIO().AddKeyEvent(ImGuiKey_Escape,false);draw();
        ImGui::SetWindowSize(panel,ImVec2(520,panel->Size.y));
        ImGui::SetWindowPos(panel,ImVec2(20,20));
        draw();draw();
    }
    pixels = draw();
    require(pixels.panel > 100 && pixels.guides > 30,
            "Opening the panel hid the paused camera guides");
    snapshot.playing = true;
    const auto guides_before_playback = dolly::overlay_diagnostics().guide_frames;
    pixels = draw();
    require(dolly::overlay_diagnostics().guide_frames == guides_before_playback,
            "Playback without guides incorrectly counted a guide frame");
    if (!(pixels.panel > 100 && pixels.guides == 0))
        std::fprintf(stderr,"Playback pixel regions panel=%llu guides=%llu\n",pixels.panel,pixels.guides);
    require(pixels.panel > 100 && pixels.guides == 0,
            "Playback must hide guides while keeping the open panel visible");
    struct HiddenCase {
        const char* reason;
        unsigned field;
    };
    const HiddenCase cases[] = {
        {"Shot playback", 0},     {"Running replay", 1},         {"Game UI", 2},
        {"Console", 3},           {"Unfocused owner", 4},        {"Lost game focus", 5},
        {"Unready replay", 6},    {"Native flight inactive", 7}, {"Busy editor", 8},
        {"Unknown viewport", 9},  {"Disabled editor", 10},       {"Camera facing away", 11},
        {"Unknown view lens", 12}};
    for (const auto& test : cases) {
        snapshot = flight;
        switch (test.field) {
        case 0:
            snapshot.playing = true;
            break;
        case 1:
            snapshot.paused = false;
            break;
        case 2:
            snapshot.owner = dolly::EditorOwner::GameUI;
            break;
        case 3:
            snapshot.owner = dolly::EditorOwner::Console;
            break;
        case 4:
            snapshot.owner = dolly::EditorOwner::Unfocused;
            break;
        case 5:
            snapshot.focused = false;
            break;
        case 6:
            snapshot.ready = false;
            break;
        case 7:
            snapshot.manual_active = false;
            break;
        case 8:
            snapshot.busy = true;
            break;
        case 9:
            snapshot.view_width = 0;
            break;
        case 10:
            snapshot.enabled = false;
            break;
        case 11:
            snapshot.pose[4] = 180;
            break;
        case 12:
            snapshot.horizontal_fov = 0;
            break;
        }
        pixels = draw();
        if(test.field==4 || test.field==5) {
            require(pixels.guides>30 && pixels.panel==0,"Desktop focus must retain only paused render-only guides");
            continue;
        }
        if (pixels.guides || pixels.panel) {
            char message[128]{};
            std::snprintf(message, sizeof(message), "%s left editing graphics visible",
                          test.reason);
            throw std::runtime_error(message);
        }
    }
    snapshot = original;
    std::puts(
        "DX11 WARP viewer: guides without closed panels and playback/UI/focus visibility gates passed.");
}

struct BufferLifetime {
    std::atomic<bool> retired{false};
};
// SetPrivateDataInterface holds one COM reference until the owning device
// child is destroyed. Observe that lifetime instead of relying on a driver's
// implementation-specific AddRef/Release return values.
// https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicechild-setprivatedatainterface
class BufferSentinel final : public IUnknown {
    std::atomic<ULONG> references{1};
    std::shared_ptr<BufferLifetime> lifetime;
    ~BufferSentinel() { lifetime->retired.store(true, std::memory_order_release); }

public:
    explicit BufferSentinel(std::shared_ptr<BufferLifetime> value) : lifetime(std::move(value)) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override {
        if (!result)
            return E_POINTER;
        *result = nullptr;
        if (!IsEqualIID(iid, __uuidof(IUnknown)))
            return E_NOINTERFACE;
        *result = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override {
        return references.fetch_add(1, std::memory_order_relaxed) + 1;
    }
    ULONG STDMETHODCALLTYPE Release() override {
        const auto remaining = references.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (!remaining)
            delete this;
        return remaining;
    }
};

std::shared_ptr<BufferLifetime> watch_buffer(ID3D11Buffer* buffer) {
    static const GUID sentinel_id = {
        0x1622bc48, 0x49b1, 0x466a, {0x95, 0xb3, 0xa4, 0x3b, 0xe0, 0x34, 0x11, 0x8f}};
    auto lifetime = std::make_shared<BufferLifetime>();
    auto* sentinel = new BufferSentinel(lifetime);
    const auto result = buffer->SetPrivateDataInterface(sentinel_id, sentinel);
    sentinel->Release();
    require(SUCCEEDED(result), "Could not attach buffer lifetime sentinel");
    require(!lifetime->retired.load(std::memory_order_acquire),
            "Buffer did not retain its lifetime sentinel");
    return lifetime;
}

void retire_game_buffers(ID3D11DeviceContext* context, ID3D11Query* completed,
                         const std::vector<std::shared_ptr<BufferLifetime>>& lifetimes) {
    // D3D11 may defer destruction. Release game bindings, submit pending work,
    // and wait for it before checking lifetime flags; a live overlay must not
    // retain earlier game vertex/index buffers in its private context state.
    // https://learn.microsoft.com/en-us/windows/win32/api/d3d11/nf-d3d11-id3d11devicecontext-flush
    context->ClearState();
    context->End(completed);
    context->Flush();
    const auto deadline = GetTickCount64() + 3000;
    for (;;) {
        BOOL ready = FALSE;
        const auto result =
            context->GetData(completed, &ready, sizeof(ready), D3D11_ASYNC_GETDATA_DONOTFLUSH);
        require(SUCCEEDED(result), "GPU completion query failed during buffer-retirement check");
        if (result == S_OK && ready)
            break;
        require(GetTickCount64() < deadline,
                "GPU completion timed out during buffer-retirement check");
        Sleep(1);
    }
    context->Flush();
    for (std::size_t i = 0; i < lifetimes.size(); ++i) {
        if (!lifetimes[i]->retired.load(std::memory_order_acquire)) {
            char message[128]{};
            std::snprintf(message, sizeof(message),
                          "Overlay retained retired game %s buffer at frame %zu",
                          i % 2 ? "index" : "vertex", i / 2);
            throw std::runtime_error(message);
        }
    }
}

void stress_game_buffer_lifetimes(IDXGISwapChain* chain, ID3D11Device* device,
                                  ID3D11DeviceContext* context, ID3D11RenderTargetView* target) {
    constexpr int frames = 384;
    constexpr dolly::EditorOwner owners[] = {dolly::EditorOwner::Panel, dolly::EditorOwner::Flight,
                                             dolly::EditorOwner::GameUI};
    std::vector<std::shared_ptr<BufferLifetime>> lifetimes;
    lifetimes.reserve(frames * 2);
    D3D11_QUERY_DESC query_desc{D3D11_QUERY_EVENT, 0};
    ID3D11Query* completed = nullptr;
    require(SUCCEEDED(device->CreateQuery(&query_desc, &completed)),
            "Could not create buffer-retirement query");
    try {
        for (int frame = 0; frame < frames; ++frame) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            snapshot.owner = owners[(frame / 4) % 3];
            require(dolly::visualization_snapshot() != nullptr,
                    "Buffer lifetime stress lost its camera guides");
            D3D11_BUFFER_DESC buffer_desc{};
            buffer_desc.ByteWidth = 1024;
            buffer_desc.Usage = D3D11_USAGE_DEFAULT;
            buffer_desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            ID3D11Buffer* vertex = nullptr;
            ID3D11Buffer* index = nullptr;
            require(SUCCEEDED(device->CreateBuffer(&buffer_desc, nullptr, &vertex)),
                    "Synthetic game vertex-buffer creation failed");
            buffer_desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
            const auto index_result = device->CreateBuffer(&buffer_desc, nullptr, &index);
            if (FAILED(index_result)) {
                vertex->Release();
                throw std::runtime_error("Synthetic game index-buffer creation failed");
            }
            lifetimes.push_back(watch_buffer(vertex));
            lifetimes.push_back(watch_buffer(index));
            const UINT stride = 16u * (1u + static_cast<UINT>(frame % 2));
            const UINT vertex_offset = 16u * static_cast<UINT>(frame % 4);
            const UINT index_offset = 4u * static_cast<UINT>(frame % 8);
            const auto index_format = frame % 2 ? DXGI_FORMAT_R32_UINT : DXGI_FORMAT_R16_UINT;
            context->IASetVertexBuffers(0, 1, &vertex, &stride, &vertex_offset);
            context->IASetIndexBuffer(index, index_format, index_offset);
            context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            context->OMSetRenderTargets(1, &target, nullptr);
            const auto presented = chain->Present(0, 0);
            ID3D11Buffer* after_vertex = nullptr;
            ID3D11Buffer* after_index = nullptr;
            UINT after_stride = 0, after_vertex_offset = 0, after_index_offset = 0;
            DXGI_FORMAT after_index_format{};
            context->IAGetVertexBuffers(0, 1, &after_vertex, &after_stride, &after_vertex_offset);
            context->IAGetIndexBuffer(&after_index, &after_index_format, &after_index_offset);
            const bool restored = after_vertex == vertex && after_index == index &&
                                  after_stride == stride && after_vertex_offset == vertex_offset &&
                                  after_index_format == index_format &&
                                  after_index_offset == index_offset;
            if (after_vertex)
                after_vertex->Release();
            if (after_index)
                after_index->Release();
            vertex->Release();
            index->Release();
            require(SUCCEEDED(presented), "Present failed during game-buffer lifetime stress");
            require(restored, "Overlay did not restore the game's vertex/index-buffer bindings");
            if ((frame + 1) % 32 == 0)
                retire_game_buffers(context, completed, lifetimes);
        }
    } catch (...) {
        completed->Release();
        throw;
    }
    completed->Release();
    snapshot.owner = dolly::EditorOwner::Panel;
    std::puts(
        "DX11 WARP lifetime stress: 384 panel/guide/game-UI frames, 768 game buffers retired.");
}
}
static bool framebuffer_scale_probe = false;
namespace dolly {
bool framing_grid_enabled_stub = false;
video::Status recording_status_stub{};
video::Status editor_recording_status() noexcept {
    return recording_status_stub;
}
EditorCinematicStatus cinematic_status_stub{};
bool editor_cinematic_status(EditorCinematicStatus& out) noexcept {
    out = cinematic_status_stub;
    return out.token != 0;
}
EditorSnapshot editor_snapshot() noexcept {
    return snapshot;
}
// Extended guide flags (cinema::encode_framing_flags); 0 keeps the legacy
// stub switch in charge.
std::uint32_t framing_grid_flags_stub = 0;
std::uint32_t editor_framing_grid_flags() noexcept {
    return framing_grid_flags_stub ? framing_grid_flags_stub : (framing_grid_enabled_stub ? 1u : 0u);
}
bool editor_framing_grid_enabled() noexcept {
    return cinema::decode_framing_flags(editor_framing_grid_flags()).active();
}
cinema::Settings cinema_stub{};
bool cinema_stub_published = false;
bool editor_cinema_config(cinema::Settings& out) noexcept {
    out = cinema_stub;
    return cinema_stub_published;
}
std::function<void(EditorAction, double, const CameraPose*)> preview_action_hook;
std::function<void(const CameraPose&)> preview_pip_jump_hook;
std::function<void(double)> preview_framing_hook;
std::function<bool(EditorReplayEvents&)> preview_replay_events_hook;
std::function<bool(EditorLiteReplayInfo&)> preview_lite_info_hook;
std::function<bool(EditorRoster&)> preview_roster_hook;
bool editor_request_framing_factor(double factor) noexcept {
    observed_framing_factor=factor;
    if (preview_framing_hook && std::isfinite(factor) && factor > 0)
        preview_framing_hook(factor);
    return std::isfinite(factor) && factor > 0;
}
double follow_fov_override_stub = 0.0;
double editor_follow_fov_override() noexcept {
    return follow_fov_override_stub;
}
bool editor_set_follow_fov_override(double fov_deg) noexcept {
    if (fov_deg == 0.0) {
        follow_fov_override_stub = 0.0;
        return true;
    }
    if (!std::isfinite(fov_deg))
        return false;
    follow_fov_override_stub = std::clamp(fov_deg, 10.0, 170.0);
    return true;
}
bool dolly_zoom_enabled_stub = false;
double dolly_zoom_distance_stub = 300.0;
double dolly_zoom_factor_stub = 1.0;
bool editor_dolly_zoom_enabled() noexcept {
    return dolly_zoom_enabled_stub;
}
double editor_dolly_zoom_distance() noexcept {
    return dolly_zoom_distance_stub;
}
void editor_set_dolly_zoom(bool enabled, double distance) noexcept {
    dolly_zoom_enabled_stub = enabled;
    if (std::isfinite(distance))
        dolly_zoom_distance_stub = std::clamp(distance, 20.0, 20000.0);
}
void editor_request_dolly_zoom_factor(double factor) noexcept {
    if (std::isfinite(factor) && factor > 0.0)
        dolly_zoom_factor_stub *= factor;
}
// Shift + Scroll flight steps (factor, locked distance), and a refusal switch.
std::vector<std::pair<double, double>> dolly_zoom_steps_stub;
bool dolly_zoom_step_refused = false;
bool editor_request_dolly_zoom_step(double factor, double distance) noexcept {
    if (dolly_zoom_step_refused || !std::isfinite(factor) || factor <= 0.0 ||
        !std::isfinite(distance))
        return false;
    try {
        dolly_zoom_steps_stub.emplace_back(factor, distance);
    } catch (...) {
        return false;
    }
    return true;
}
double dolly_zoom_target_stub = 0.0;
void editor_request_dolly_zoom_target(double target_zoom) noexcept {
    if (std::isfinite(target_zoom) && target_zoom > 0.0)
        dolly_zoom_target_stub = std::clamp(target_zoom, 0.5, 4.0);
}
bool replay_third_player_stub = false;
unsigned replay_events_status_stub = 2;
bool editor_replay_events(EditorReplayEvents& out) noexcept {
    if (preview_replay_events_hook)
        return preview_replay_events_hook(out);
    out={}; std::memcpy(out.magic,"DLYKILL1",8);out.abi=1;out.status=replay_events_status_stub;out.total_ticks=146926;
    out.player_count=2;out.players[0].id=1;out.players[1].id=2;
    std::strcpy(out.players[0].name,"Ivy player");std::strcpy(out.players[1].name,"Haze player");
    if(replay_third_player_stub) {
        out.player_count=3;out.players[2].id=3;
        std::strcpy(out.players[2].name,"Unrelated player");
    }
    out.count=4;out.kills[0]={4000,1,2};out.kills[1]={5000,2,1};out.kills[2]={6000,1,2};out.kills[3]={8000,2,1};
    std::strcpy(out.message,"4 kills in this replay");return true;
}
bool editor_lite_replay_info(EditorLiteReplayInfo& out) noexcept {
    if (preview_lite_info_hook)
        return preview_lite_info_hook(out);
    out = {};std::memcpy(out.magic,"DLYLITE1",8);out.abi=1;out.revision=camera_revision_stub;
    out.first=camera_first_stub;out.count=std::min(snapshot.camera_count-camera_first_stub,32u);out.flags=(replay_info_known_stub ? 3 : 1) | (shader_loading_stub ? 4 : 0);out.start_tick=3389;out.total_ticks=replay_info_known_stub ? 146926 : -1;out.tick_rate=64;
    for(unsigned i=0;i<out.count;i++)out.ticks[i]=3389+192*(out.first+i);
    return true;
}
CaptureReplacePrompt capture_prompt_stub{};
bool editor_capture_replace_prompt(CaptureReplacePrompt& out) noexcept {
    if (!capture_prompt_stub.active) {
        out = {};
        return false;
    }
    out = capture_prompt_stub;
    return true;
}
void editor_clear_capture_replace_prompt() noexcept {
    capture_prompt_stub = {};
}
void editor_set_capture_replace_prompt_for_test(const CaptureReplacePrompt& prompt) noexcept {
    capture_prompt_stub = prompt;
}
bool editor_confirm_capture_replace_prompt() noexcept {
    if (!capture_prompt_stub.active)
        return false;
    const auto p = capture_prompt_stub;
    capture_prompt_stub = {};
    const CameraPose sel_pose{double(p.revision), 0.0, 1.0, p.camera_time,
                              kEditorFullShotCameraTarget, 0.0, 0.0};
    editor_enqueue(EditorAction::SelectCamera, double(p.camera_index), &sel_pose);
    editor_enqueue(EditorAction::Replace, p.horizontal_fov, nullptr);
    return true;
}
bool editor_camera_list(EditorCameraList& out) noexcept {
    out = {};
    std::memcpy(out.magic, "DLYCAMS1", 8);
    out.abi = 1;
    out.revision = camera_revision_stub;
    out.total = snapshot.camera_count;
    out.first = camera_first_stub;
    out.count = std::min<std::uint32_t>(out.total-out.first, kEditorCameraListCount);
    out.flags = 3;
    for (std::uint32_t i = 0; i < out.count; ++i) {
        out.rows[i] = {double(out.first+i) * 3 + camera_time_bias_stub, 16.0 / 9, double(out.first+i) * 4, i % 2, 0};
        const auto graph=dolly::visualization_snapshot();
        if(curve_camera_rows_stub && graph && out.first+i<graph->graph_keys().size()) {
            const auto& key=graph->graph_keys()[out.first+i];
            out.rows[i]={key.time,key.authored_pose[6],key.authored_pose[5],key.source,0};
        }
    }
    return true;
}
EditorBinding editor_binding_snapshot(EditorAction action) noexcept {
    EditorBinding binding{};
    // A representative default so the key-cap hints render in the smoke test.
    if (action == EditorAction::Capture) {
        binding.vk = 'K';
        binding.modifiers = 0;
    } else if (action == EditorAction::PlayPath) {
        binding.vk = 0x74; // F5
    } else if (action == EditorAction::PlayPause) {
        binding.vk = 'P';
    } else if (action == EditorAction::Stop) {
        binding.vk = 0x08; // Backspace
    } else if (action == EditorAction::Flight) {
        binding.vk = 0x79; // F10
    } else if (action == EditorAction::GameUI) {
        binding.vk = 0x78; // F9
    } else if (action == EditorAction::SeekBack) {
        binding.vk = 0xBC; // Comma
    } else if (action == EditorAction::SeekForward) {
        binding.vk = 0xBE; // Period
    } else if (action == EditorAction::PreviousView) {
        binding.vk = 0x21; // PageUp
    } else if (action == EditorAction::NextView) {
        binding.vk = 0x22; // PageDown
    } else if (action == EditorAction::StartVideo || action == EditorAction::StopVideo) {
        binding.vk = 0x73; // F4
    } else if (action == EditorAction::ClearCameraPath) {
        binding.vk = 0x08; // Backspace
        binding.modifiers = 3; // Ctrl+Alt
    }
    return binding;
}
// Scene Builder viewport & studio chords (DLYSCNK1): defaults unless rebound.
EditorBinding scene_keys_stub[kSceneKeyCount]{
    {'G', 0}, {'R', 0}, {'S', 0}, {'X', 0}, {'Y', 0}, {'Z', 0},
    {'O', 0}, {'T', 0}, {'K', 3}, {'D', 4}, {'U', 0}, {0, 0},
    {'V', 0},
};
EditorBinding editor_scene_key(SceneKey key) noexcept {
    return unsigned(key) < kSceneKeyCount ? scene_keys_stub[unsigned(key)] : EditorBinding{};
}
bool editor_scene_key_matches(unsigned vk, unsigned modifiers, std::uint32_t mask) noexcept {
    for (unsigned index = 0; index < kSceneKeyCount; ++index) {
        if (!(mask & (1u << index)))
            continue;
        const auto& binding = scene_keys_stub[index];
        if (!binding.vk || binding.vk != vk)
            continue;
        if (binding.modifiers == modifiers ||
            (index >= 3 && index <= 5 && binding.modifiers == 0))
            return true;
    }
    return false;
}
bool editor_roster_snapshot(EditorRoster& out) noexcept {
    if (preview_roster_hook)
        return preview_roster_hook(out);
    out = EditorRoster{};
    if (!snapshot.attach_available)
        return false;
    out.count = 1;
    std::snprintf(out.players[0].model_path, sizeof(out.players[0].model_path),
                  "models/heroes_staging/astro/astro.vmdl");
    out.players[0].handle = 19464268;
    out.players[0].entity_index = 76;
    return true;
}
std::unordered_map<std::uint32_t, std::string> player_hero_models_stub;
void editor_record_player_hero(std::uint32_t controller_index, const char* model_path) noexcept {
    if (controller_index && controller_index <= 64 && model_path && *model_path)
        player_hero_models_stub[controller_index] = model_path;
}
void editor_clear_player_heroes() noexcept {
    player_hero_models_stub.clear();
}
bool editor_player_hero_model(std::uint32_t controller_index, char* out,
                              std::size_t capacity) noexcept {
    if (!out || !capacity)
        return false;
    out[0] = '\0';
    const auto it = player_hero_models_stub.find(controller_index);
    if (it == player_hero_models_stub.end() || it->second.empty())
        return false;
    std::snprintf(out, capacity, "%s", it->second.c_str());
    return true;
}
bool editor_has_hero_portrait(const char*) noexcept { return true; }
void editor_store_hero_portrait(const char*, std::shared_ptr<const HeroPortrait>) noexcept {}
std::shared_ptr<const HeroPortrait> editor_hero_portrait(const char*) noexcept { return {}; }
void editor_set_engine_paused(bool, bool) noexcept {}
// Scene sandbox publication used by the Scene drawer's Objects and lights page.
SceneSandboxConfig scene_sandbox_stub{};
bool editor_scene_sandbox(SceneSandboxConfig& out) noexcept {
    out = scene_sandbox_stub;
    return scene_sandbox_stub.count != 0 || scene_sandbox_stub.flags != 0 ||
           scene_sandbox_stub.sequence != 0;
}
std::shared_ptr<const SceneSandboxConfig> editor_scene_sandbox_snapshot() noexcept {
    if (scene_sandbox_stub.count == 0 && scene_sandbox_stub.flags == 0 &&
        scene_sandbox_stub.sequence == 0)
        return {};
    return std::shared_ptr<const SceneSandboxConfig>(&scene_sandbox_stub, [](const SceneSandboxConfig*) {});
}
SceneSandboxRuntimeStatus editor_scene_sandbox_status() noexcept {
    return SceneSandboxRuntimeStatus{};
}
// DLYRIG01 poses the Pose / Rig disclosure reads back (empty unless a test sets it).
std::shared_ptr<const rig::PoseConfig> rig_pose_stub;
std::shared_ptr<const rig::PoseConfig> editor_scene_rig_snapshot() noexcept {
    return rig_pose_stub;
}
// DLYANM01 timeline the Anim dock reads back (empty unless a test sets it).
std::shared_ptr<const anim::Timeline> anim_timeline_stub;
std::shared_ptr<const anim::Timeline> editor_scene_anim_snapshot() noexcept {
    return anim_timeline_stub;
}
std::shared_ptr<const stage_fx::Config> stage_fx_stub;
std::shared_ptr<const stage_fx::Config> editor_stage_fx_snapshot() noexcept {
    return stage_fx_stub;
}
std::shared_ptr<const stage_fx::CpConfig> stage_fx_cp_stub;
std::shared_ptr<const stage_fx::CpConfig> editor_stage_fx_cp_snapshot() noexcept {
    return stage_fx_cp_stub;
}
std::shared_ptr<const stage_constraints::Config> stage_constraints_stub;
std::shared_ptr<const stage_constraints::Config> editor_stage_constraints_snapshot() noexcept {
    return stage_constraints_stub;
}
std::shared_ptr<const wave2::PostFxExt> wave2_post_fx_stub;
std::shared_ptr<const wave2::PostFxExt> editor_wave2_post_fx() noexcept { return wave2_post_fx_stub; }
std::shared_ptr<const wave2::CameraExt> wave2_camera_stub;
std::shared_ptr<const wave2::CameraExt> editor_wave2_camera() noexcept { return wave2_camera_stub; }
std::shared_ptr<const wave2::ShaderCurvesWire> wave2_shader_curves_stub;
std::shared_ptr<const wave2::ShaderCurvesWire> editor_wave2_shader_curves() noexcept {
    return wave2_shader_curves_stub;
}
std::shared_ptr<const wave2::CutAttachBlockWire> wave2_cut_attach_stub;
std::shared_ptr<const wave2::CutAttachBlockWire> editor_wave2_cut_attach() noexcept {
    return wave2_cut_attach_stub;
}
// F8 middle-mouse orbit: every queued step, merged exactly as the camera owner
// would see it, so the rail regression can check orbit, pan and wheel dolly.
std::vector<OrbitStep> orbit_steps;
bool orbit_refused = false;
// The Anim dock's Camera Lock, as dolly_editor_win.cpp keeps it: Panel only,
// and an accepted orbit / pan / dolly step clears it.
bool anim_camera_lock_stub = false;
void editor_set_anim_camera_lock(bool locked) noexcept {
    anim_camera_lock_stub = locked && snapshot.owner == EditorOwner::Panel;
}
bool editor_anim_camera_lock() noexcept {
    return anim_camera_lock_stub;
}
// DLYCUT01 cameras and cuts the Anim dock reads back (empty unless a test sets it).
std::shared_ptr<const camera_cuts::Config> camera_cuts_stub;
std::shared_ptr<const camera_cuts::Config> editor_camera_cuts_snapshot() noexcept {
    return camera_cuts_stub;
}
// DLYTME01 cut blends and speed keys (empty unless a test sets it).
std::shared_ptr<const shot_timing::Config> shot_timing_stub;
std::shared_ptr<const shot_timing::Config> editor_shot_timing_snapshot() noexcept {
    return shot_timing_stub;
}
void editor_set_shot_timing_snapshot_for_test(
    std::shared_ptr<const shot_timing::Config> snapshot) noexcept {
    shot_timing_stub = std::move(snapshot);
}
// DLYAUD01 Anim audio the dock reads back (empty unless a test sets it).
std::shared_ptr<const EditorAnimAudioConfig> anim_audio_stub;
std::shared_ptr<const EditorAnimAudioConfig> editor_anim_audio_snapshot() noexcept {
    return anim_audio_stub;
}
// DLYWAV01 high-resolution waveform (empty unless a test sets it).
std::shared_ptr<const EditorAnimWaveConfig> anim_wave_stub;
std::shared_ptr<const EditorAnimWaveConfig> editor_anim_wave_snapshot() noexcept {
    return anim_wave_stub;
}
std::shared_ptr<const EditorAnimBusConfig> anim_bus_stub;
std::shared_ptr<const EditorAnimBusConfig> editor_anim_bus_snapshot() noexcept {
    return anim_bus_stub;
}
// DLYPER01 Stage Collab presence (empty unless a test sets it).
std::shared_ptr<const CollabSnapshot> collab_stub;
std::shared_ptr<const CollabSnapshot> editor_collab_snapshot() noexcept {
    return collab_stub;
}
void editor_set_collab_snapshot_for_test(std::shared_ptr<const CollabSnapshot> value) noexcept {
    collab_stub = std::move(value);
}
// DLYFXF01 Live FX filter list (empty unless a test sets it).
std::shared_ptr<const fx_filter::Snapshot> fx_filter_stub;
std::shared_ptr<const fx_filter::Snapshot> editor_fx_filter_snapshot() noexcept {
    return fx_filter_stub;
}
void editor_set_fx_filter_snapshot_for_test(
    std::shared_ptr<const fx_filter::Snapshot> snapshot) noexcept {
    fx_filter_stub = std::move(snapshot);
}
std::uint64_t fx_hover_blink_stub = 0;
void editor_set_fx_hover_blink(std::uint64_t hash, const char*) noexcept {
    fx_hover_blink_stub = hash;
}
bool editor_fx_hover_blink_active() noexcept {
    return fx_hover_blink_stub != 0;
}
bool editor_fx_hover_suppressed(const char*) noexcept {
    return false;
}
// DLYDWS01 replay loop region and bookmarks (none unless a test sets it).
std::shared_ptr<const demo_workspace_wire::Snapshot> demo_workspace_stub;
std::shared_ptr<const demo_workspace_wire::Snapshot> editor_demo_workspace_snapshot() noexcept {
    return demo_workspace_stub;
}
void editor_set_demo_workspace_snapshot_for_test(
    std::shared_ptr<const demo_workspace_wire::Snapshot> snapshot) noexcept {
    demo_workspace_stub = std::move(snapshot);
}
killfeed_wire::Config killfeed_config_stub{};
killfeed_wire::Config editor_killfeed_config() noexcept {
    return killfeed_config_stub;
}
void editor_set_killfeed_config_for_test(const killfeed_wire::Config* cfg) noexcept {
    killfeed_config_stub = cfg ? *cfg : killfeed_wire::Config{};
}
render_queue_wire::Snapshot render_queue_stub{};
render_queue_wire::Snapshot editor_render_queue_snapshot() noexcept {
    return render_queue_stub;
}
void editor_set_render_queue_snapshot_for_test(const render_queue_wire::Snapshot* snap) noexcept {
    render_queue_stub = snap ? *snap : render_queue_wire::Snapshot{};
}
std::shared_ptr<const custom_mesh_wire::Config> custom_mesh_stub;
std::shared_ptr<const custom_mesh_wire::Config> editor_custom_mesh_snapshot() noexcept {
    return custom_mesh_stub;
}
film_wire::Snapshot film_strip_stub{};
film_wire::Snapshot editor_film_strip_snapshot() noexcept {
    return film_strip_stub;
}
void editor_set_film_strip_snapshot_for_test(const film_wire::Snapshot* snap) noexcept {
    film_strip_stub = snap ? *snap : film_wire::Snapshot{};
}
std::shared_ptr<const stage_fx::ExtConfig> stage_fx_ext_stub;
std::shared_ptr<const stage_fx::ExtConfig> editor_stage_fx_ext_snapshot() noexcept {
    return stage_fx_ext_stub;
}
void editor_set_custom_mesh_snapshot_for_test(
    std::shared_ptr<const custom_mesh_wire::Config> snap) noexcept {
    custom_mesh_stub = std::move(snap);
}
EditorBinding editor_replay_key(ReplayKey key) noexcept {
    const unsigned index = unsigned(key);
    if (index >= kReplayKeyCount)
        return EditorBinding{};
    const std::uint32_t packed = demo_workspace_stub ? demo_workspace_stub->keys[index]
                                                     : demo_workspace_wire::kDefaultKeys[index];
    return EditorBinding{std::uint16_t(packed & 0xFFFFu), std::uint16_t(packed >> 16)};
}
bool anim_camera_solo_stub = false;
void editor_set_anim_camera_solo(bool solo) noexcept {
    anim_camera_solo_stub = solo;
}
bool editor_anim_camera_solo() noexcept {
    return anim_camera_solo_stub;
}
// Camera-preview PiP / boundless look stubs: no window thread, so the look
// never engages and every gesture falls back to the pointer's motion.
std::vector<CameraPose> pip_jump_requests;
bool editor_request_pip_jump(const CameraPose& pose, double) noexcept {
    try {
        pip_jump_requests.push_back(pose);
        if (preview_pip_jump_hook)
            preview_pip_jump_hook(pose);
    } catch (...) {
        return false;
    }
    return true;
}
bool boundless_look_wanted_stub = false;
void editor_set_boundless_rmb_look(bool on) noexcept {
    boundless_look_wanted_stub = on;
}
bool editor_consume_boundless_look_delta(double& dx, double& dy) noexcept {
    dx = dy = 0;
    return false;
}
bool editor_boundless_look_engaged() noexcept {
    return false;
}
bool editor_force_release_boundless_rmb_look() noexcept {
    boundless_look_wanted_stub = false;
    return false;
}
bool editor_boundless_look_window_tick(unsigned) noexcept {
    return false;
}
bool editor_request_orbit(const OrbitStep& step) noexcept {
    if (orbit_refused || step.empty())
        return false;
    anim_camera_lock_stub = false;
    try {
        orbit_steps.push_back(step);
    } catch (...) {
        return false;
    }
    return true;
}
} // namespace dolly

namespace dolly::scene_sandbox_runtime {
// Anim dock transport: the overlay's playback and scrub overrides, observable
// so the rail regression can check scrub, release and Escape.
AnimClock anim_clock_stub{};
std::uint32_t anim_scrub_sets = 0, anim_scrub_clears = 0, anim_override_clears = 0;
void submit_timeline(std::shared_ptr<const anim::Timeline>) noexcept {}
void submit_speed_curve(std::shared_ptr<const speed_curve::Map>) noexcept {}
void set_shot_clock(double) noexcept {}
bool anim_loop_range_active_stub = false;
double anim_loop_in_stub = 0.0, anim_loop_out_stub = 0.0;
void set_anim_playing(bool playing) noexcept {
    anim_clock_stub.playing = playing;
    anim_clock_stub.fx_active = playing || anim_clock_stub.shot || anim_clock_stub.replay;
}
void set_anim_loop_range(bool active, double start, double end) noexcept {
    anim_loop_range_active_stub = active;
    anim_loop_in_stub = start;
    anim_loop_out_stub = end;
}
void set_anim_scrub(double time, double duration_override, bool fx_active) noexcept {
    ++anim_scrub_sets;
    anim_clock_stub.scrubbing = true;
    anim_clock_stub.fx_active = anim_clock_stub.playing || fx_active || anim_clock_stub.shot ||
                                anim_clock_stub.replay;
    anim_clock_stub.time = time;
    if (duration_override > 0.0)
        anim_clock_stub.duration = duration_override;
}
void clear_anim_scrub() noexcept {
    ++anim_scrub_clears;
    anim_clock_stub.scrubbing = false;
    anim_clock_stub.fx_active = anim_clock_stub.playing || anim_clock_stub.shot ||
                                anim_clock_stub.replay;
}
void clear_anim_overrides() noexcept {
    ++anim_override_clears;
    anim_clock_stub.playing = anim_clock_stub.scrubbing = anim_clock_stub.fx_active = false;
}
AnimClock anim_clock() noexcept { return anim_clock_stub; }
// Onion-skin ghosts the overlay reads back (null unless a test sets them) and
// the character it last asked for.
std::shared_ptr<const OnionSkinSnapshot> onion_skin_stub;
std::uint32_t onion_skin_target_stub = 0;
void set_onion_skin_target(std::uint32_t uid) noexcept { onion_skin_target_stub = uid; }
std::shared_ptr<const OnionSkinSnapshot> onion_skin() noexcept { return onion_skin_stub; }
// Live gizmo drag override: the overlay's real calls are observable so the rail
// regression can assert the engine pose follows the cursor and is cleared.
std::uint32_t drag_override_uid = 0;
std::uint32_t drag_override_sets = 0, drag_override_clears = 0;
float drag_override_position[3]{};
float drag_override_angles[3]{};
float drag_override_scale = 1;
void set_drag_override(std::uint32_t uid, const float position[3], const float angles[3],
                       float scale) noexcept {
    drag_override_uid = uid;
    ++drag_override_sets;
    for (int axis = 0; axis < 3; ++axis) {
        drag_override_position[axis] = position[axis];
        drag_override_angles[axis] = angles[axis];
    }
    drag_override_scale = scale;
}
void clear_drag_override() noexcept {
    drag_override_uid = 0;
    ++drag_override_clears;
}
std::uint64_t live_drag_fingerprint() noexcept {
    return std::uint64_t(drag_override_sets) << 32 ^ drag_override_clears;
}
// Scene drawer tile drag preview: observable so the rail regression can check
// the live 3D preview starts, follows the pointer, hands off on a drop and is
// removed on Escape, a cancel or a release over the drawer.
bool drag_preview_active = false, drag_preview_holding = false, drag_preview_character = false;
std::uint32_t drag_preview_sets = 0, drag_preview_holds = 0, drag_preview_clears = 0;
std::string drag_preview_model;
float drag_preview_position[3]{};
float drag_preview_angles[3]{};
void set_drag_preview(const char* model_path, bool is_character, const float position[3],
                      const float angles[3], float) noexcept {
    ++drag_preview_sets;
    drag_preview_active = true;
    drag_preview_holding = false;
    drag_preview_character = is_character;
    drag_preview_model = model_path ? model_path : "";
    for (int axis = 0; axis < 3; ++axis) {
        drag_preview_position[axis] = position[axis];
        drag_preview_angles[axis] = angles[axis];
    }
}
void hold_drag_preview_for_handoff() noexcept {
    if (!drag_preview_active || drag_preview_holding)
        return;
    ++drag_preview_holds;
    drag_preview_holding = true;
}
void clear_drag_preview() noexcept {
    ++drag_preview_clears;
    drag_preview_active = drag_preview_holding = false;
}
// Live bone-ring drag override (Rig drawer): observable like the gizmo one.
std::uint32_t bone_override_uid = 0, bone_override_key = 0;
std::uint32_t bone_override_sets = 0, bone_override_clears = 0;
float bone_override_angles[3]{};
void set_bone_drag_override(std::uint32_t uid, std::uint32_t key,
                            const float angles[3]) noexcept {
    bone_override_uid = uid;
    bone_override_key = key;
    ++bone_override_sets;
    for (int axis = 0; axis < 3; ++axis)
        bone_override_angles[axis] = angles[axis];
}
void clear_bone_drag_override() noexcept {
    bone_override_uid = bone_override_key = 0;
    ++bone_override_clears;
}
// Live Limb IK diamond drag override (Rig drawer): observable the same way.
std::uint32_t ik_override_uid = 0, ik_override_sets = 0, ik_override_clears = 0;
int ik_override_limb = -1;
float ik_override_target[3]{}, ik_override_roll = 0.0f;
void set_ik_drag_override(std::uint32_t uid, rig::Limb limb, const float target[3],
                          float roll) noexcept {
    ik_override_uid = uid;
    ik_override_limb = int(limb);
    ++ik_override_sets;
    for (int axis = 0; axis < 3; ++axis)
        ik_override_target[axis] = target[axis];
    ik_override_roll = roll;
}
void set_ik_pole_drag_override(std::uint32_t uid, rig::Limb limb, const float pole[3]) noexcept {
    ik_override_uid = uid;
    ik_override_limb = int(limb);
    ++ik_override_sets;
    for (int axis = 0; axis < 3; ++axis)
        ik_override_target[axis] = pole[axis];
}
// Viewport modal pelvis move (G on the pelvis bone): observable like the limb.
std::uint32_t ik_pelvis_override_sets = 0;
float ik_pelvis_override_z = 0.0f;
void set_ik_pelvis_drag_override(std::uint32_t uid, float pelvis_z) noexcept {
    ik_override_uid = uid;
    ik_override_limb = -1;
    ik_pelvis_override_z = pelvis_z;
    ++ik_pelvis_override_sets;
}
void clear_ik_drag_override() noexcept {
    ik_override_uid = 0;
    ik_override_limb = -1;
    ++ik_override_clears;
}
std::uint32_t face_override_uid = 0, face_override_sets = 0, face_override_clears = 0;
void set_face_drag_override(std::uint32_t uid,
                            const std::array<std::int8_t, rig::kDetailCount>&) noexcept {
    face_override_uid = uid;
    ++face_override_sets;
}
void clear_face_drag_override() noexcept {
    face_override_uid = 0;
    ++face_override_clears;
}
// Live skeleton of a spawned character (none unless a test sets it).
SceneSandboxRuntimeStatus status() noexcept { return {}; }
std::shared_ptr<const RigInfo> rig_info_stub;
std::shared_ptr<const RigInfo> rig_info(std::uint32_t uid) noexcept {
    return rig_info_stub && rig_info_stub->uid == uid ? rig_info_stub : nullptr;
}
// Clips page: a catalog the test installs, and every preview / freeze call the
// overlay makes, observable like the drag overrides.
std::shared_ptr<const ClipCatalog> clip_catalog_stub, clip_catalog_shared_stub;
std::string clip_catalog_model;
bool clip_catalog_shared_asked = false;
std::shared_ptr<const ClipCatalog> clip_catalog(const char* model, bool shared,
                                                const char*) noexcept {
    clip_catalog_model = model ? model : "";
    clip_catalog_shared_asked = clip_catalog_shared_asked || shared;
    return shared ? clip_catalog_shared_stub : clip_catalog_stub;
}
std::uint32_t clip_preview_uid = 0, clip_preview_id = 0;
float clip_preview_time = -1;
int clip_preview_in_place = -1;
std::uint32_t clip_preview_sets = 0, clip_preview_clears = 0;
void set_clip_preview(std::uint32_t uid, std::uint32_t id, float time, int in_place) noexcept {
    clip_preview_uid = uid;
    clip_preview_id = id;
    clip_preview_time = time;
    clip_preview_in_place = in_place;
    ++clip_preview_sets;
}
void clear_clip_preview() noexcept {
    if (clip_preview_id)
        ++clip_preview_clears;
    clip_preview_uid = clip_preview_id = 0;
    clip_preview_time = -1;
}
bool clip_status_live = false;
ClipStatus clip_status_stub{};
bool clip_status(std::uint32_t uid, ClipStatus& out) noexcept {
    if (!clip_status_live || clip_status_stub.uid != uid)
        return false;
    out = clip_status_stub;
    return true;
}
// The clip whose loop seam the Seamless badge shows (others are undecoded).
std::uint32_t clip_seamless_id = 0;
int clip_seamless_state(std::uint32_t clip_id) noexcept {
    return clip_seamless_id && clip_id == clip_seamless_id ? 1 : -1;
}
// The clip that bakes no root motion (the dim note); others are undecoded.
std::uint32_t clip_static_id = 0;
std::uint32_t clip_motion_stub_id = 0;
ClipMotionInfo clip_motion_stub_val{};
ClipMotionInfo clip_motion_info(std::uint32_t clip_id) noexcept {
    if (clip_motion_stub_id && clip_id == clip_motion_stub_id)
        return clip_motion_stub_val;
    if (clip_static_id && clip_id == clip_static_id)
        return ClipMotionInfo{0, 0.0f, false};
    return {};
}
int clip_root_motion_state(std::uint32_t clip_id) noexcept {
    return clip_static_id && clip_id == clip_static_id ? 0 : -1;
}
// Browse clips stick figure: the installed rig_info_stub's pose taken back into
// model space (+X forward, +Y left, +Z up from its first bone), with a stride
// whose arm and leg swing depends on the clip and the time, and root travel
// unless in place. `clip_pose_loading_id` answers Loading, `clip_pose_failed_id`
// Failed; `clip_pose_retargeted` marks clips matched by bone name.
std::uint32_t clip_pose_loading_id = 0, clip_pose_failed_id = 0;
std::uint32_t clip_pose_calls = 0, clip_pose_last_id = 0;
double clip_pose_last_time = -1;
bool clip_pose_last_in_place = true;
float clip_pose_duration = 1.0f;
std::vector<std::uint32_t> clip_pose_retargeted;
ClipPoseState sample_clip_pose(std::uint32_t uid, std::uint32_t id, double time, bool loop,
                               bool in_place, ClipPose& out) noexcept {
    ++clip_pose_calls;
    clip_pose_last_id = id;
    clip_pose_last_time = time;
    clip_pose_last_in_place = in_place;
    const auto info = rig_info_stub;
    if (!info || info->uid != uid || !id || !std::isfinite(time) || id == clip_pose_failed_id)
        return ClipPoseState::Failed;
    if (id == clip_pose_loading_id)
        return ClipPoseState::Loading;
    const std::size_t bones = std::min(info->names.size(), info->world_origins.size() / 3);
    if (!bones)
        return ClipPoseState::Failed;
    const float duration = std::max(clip_pose_duration, 0.05f);
    const double local = loop ? std::fmod(std::max(time, 0.0), double(duration))
                              : std::clamp(time, 0.0, double(duration));
    const float phase = float(6.283185307179586 * local / duration);
    const float amount = 0.6f + float(id % 5u) * 0.25f;
    const float* origin = &info->world_origins[0];
    out.positions.resize(bones * 3);
    const float travel = in_place ? 0.0f : float(time) * 90.0f;
    for (std::size_t bone = 0; bone < bones; ++bone) {
        const float* w = &info->world_origins[bone * 3];
        float x = origin[0] - w[0], y = origin[1] - w[1], z = w[2] - origin[2];
        const std::string& name = info->names[bone];
        const bool left = !name.empty() && name.back() == 'L';
        const float sign = left ? 1.0f : -1.0f;
        if (name.rfind("arm_lower", 0) == 0 || name.rfind("hand", 0) == 0) {
            const float reach = name.rfind("hand", 0) == 0 ? 16.0f : 8.0f;
            x += std::sin(phase) * reach * amount * sign;
            z += (1.0f - std::cos(phase)) * 2.0f * amount;
        }
        if (name.rfind("leg_lower", 0) == 0 || name.rfind("ankle", 0) == 0 ||
            name.rfind("ball", 0) == 0) {
            const float reach = name.rfind("leg_lower", 0) == 0 ? 7.0f : 14.0f;
            x -= std::sin(phase) * reach * amount * sign;
            z += std::max(0.0f, std::sin(phase) * sign) * 6.0f * amount;
        }
        if (name.rfind("spine", 0) == 0 || name.rfind("neck", 0) == 0 || name == "head")
            x += std::sin(phase * 2.0f) * 1.2f * amount;
        if (bone)
            x += travel;
        out.positions[bone * 3] = x;
        out.positions[bone * 3 + 1] = y;
        out.positions[bone * 3 + 2] = z;
    }
    out.time = float(local);
    out.duration = duration;
    out.frames = std::uint32_t(duration * 30.0f) + 1;
    out.bones = std::uint32_t(bones);
    const bool retargeted = std::find(clip_pose_retargeted.begin(), clip_pose_retargeted.end(),
                                      id) != clip_pose_retargeted.end();
    out.matched = retargeted ? std::uint32_t(bones) - 3 : std::uint32_t(bones);
    out.retargeted = retargeted;
    return ClipPoseState::Ready;
}
std::uint32_t cloth_reset_requested = 0;
void reset_cloth(std::uint32_t uid) noexcept { cloth_reset_requested = uid; }
std::uint32_t clip_freeze_requested = 0;
std::vector<rig::BoneOverride> clip_freeze_stub;
bool clip_freeze_ready = false;
void request_clip_freeze(std::uint32_t uid) noexcept { clip_freeze_requested = uid; }
bool take_clip_freeze(std::uint32_t uid, std::vector<rig::BoneOverride>& out) noexcept {
    if (!clip_freeze_ready || uid != clip_freeze_requested)
        return false;
    clip_freeze_ready = false;
    out = clip_freeze_stub;
    return true;
}
} // namespace dolly::scene_sandbox_runtime

// The FX menu's Size slider asks the clip worker for an effect's size spec;
// the stub answers fixed size unless a test sets one.
namespace dolly::stage_fx_runtime {
stage_fx::SpecState size_spec_state_stub = stage_fx::SpecState::Ready;
stage_fx::SizeSpec size_spec_stub;
stage_fx::PreviewRequest preview_stub;
stage_fx::SpecState size_spec(const char*, stage_fx::SizeSpec& out) noexcept {
    out = size_spec_stub;
    return size_spec_state_stub;
}
void set_preview(const char* path, const float origin[3], const float angles[3]) noexcept {
    if (!path || !origin || !angles) {
        preview_stub = stage_fx::PreviewRequest{};
        return;
    }
    preview_stub.active = true;
    for (int i = 0; i < 3; ++i) {
        preview_stub.origin[i] = origin[i];
        preview_stub.angles[i] = angles[i];
    }
    std::snprintf(preview_stub.path, sizeof(preview_stub.path), "%s", path);
}
void clear_preview() noexcept { preview_stub = stage_fx::PreviewRequest{}; }
stage_fx::PreviewDiagnostics preview_diagnostics() noexcept {
    stage_fx::PreviewDiagnostics diag;
    diag.active = preview_stub.active;
    return diag;
}
bool paused_preview_available() noexcept { return true; }
} // namespace dolly::stage_fx_runtime

namespace dolly {
std::size_t event_ring_free_stub = kEditorEventCount;
std::size_t editor_event_ring_free() noexcept {
    return event_ring_free_stub;
}
bool editor_enqueue(EditorAction action, double value, const CameraPose* pose) noexcept {
    // The real enqueue drops a pose on any action outside the shared list;
    // mirror it so a rail gesture the bridge would discard fails here too.
    if (pose && !editor_action_accepts_pose(action))
        return false;
    try {
        const bool preview = action >= EditorAction::PreviewCameraCurveValue &&
                             action <= EditorAction::ClearCameraCurvePreview;
        auto& events = preview ? observed_previews : observed_actions;
        events.push_back({action, value, pose ? (*pose)[0] : 0,
                                    pose ? (*pose)[1] : 0, pose ? *pose : CameraPose{}});
        if (preview_action_hook)
            preview_action_hook(action, value, pose);
    } catch (...) {
        return false;
    }
    return true;
}
bool editor_bones_snapshot(EditorBones& out) noexcept {
    out = EditorBones{};
    out.count = out.total = 3;
    std::snprintf(out.names[0], 64, "head");
    std::snprintf(out.names[1], 64, "hand_R");
    std::snprintf(out.names[2], 64, "weapon_bone_R");
    return snapshot.attach_available;
}
// The real editor_panel_visible() also needs the game window in the
// foreground; Windows moves it away before dispatching a focus loss.
bool editor_foreground_stub = true;
bool editor_panel_visible() noexcept {
    return snapshot.owner == EditorOwner::Panel && editor_foreground_stub;
}
bool editor_game_menu_stub = false;
bool editor_game_menu_open() noexcept {
    return editor_game_menu_stub;
}
EditorOwner editor_owner() noexcept {
    return snapshot.owner;
}
void editor_set_owner(EditorOwner value) noexcept {
    snapshot.owner = value;
}
void editor_overlay_available(bool value) noexcept {
    available = value;
}
void editor_text_input_active(bool) noexcept {
    if (ImGui::GetCurrentContext()) {
        screenshot_context = ImGui::GetCurrentContext();
        const auto& io = ImGui::GetIO();
        for (int i = 0; i < 5; ++i)
            observed_mouse_down[i] = io.MouseDown[i];
        observed_key_w = ImGui::IsKeyDown(ImGuiKey_W);
        observed_key_s = ImGui::IsKeyDown(ImGuiKey_S);
        observed_left_alt = ImGui::IsKeyDown(ImGuiKey_LeftAlt) || io.KeyAlt;
        observed_focus_lost = io.AppFocusLost;
        present_keeps_os_cursor = (io.ConfigFlags & ImGuiConfigFlags_NoMouseCursorChange) != 0;
        if (framebuffer_scale_probe && ImGui::GetCurrentContext()->WithinFrameScope) {
            // Use client-coordinate geometry and a tight clip near the bottom
            // right. A smaller swapchain must scale BOTH viewport and scissors.
            auto* draw = ImGui::GetForegroundDrawList();
            const ImVec2 low(io.DisplaySize.x * .88f, io.DisplaySize.y * .88f);
            const ImVec2 high(io.DisplaySize.x * .98f, io.DisplaySize.y * .98f);
            draw->PushClipRect(low, ImVec2(io.DisplaySize.x * .93f, high.y));
            draw->AddRectFilled(low, high, IM_COL32(255, 0, 255, 255));
            draw->PopClipRect();
        }
    }
}
void editor_attach_window(HWND value) noexcept {
    attached = value;
}
bool editor_window_message(HWND, UINT, WPARAM, LPARAM, LRESULT&) noexcept {
    return false;
}
}
// The live overlay draws the camera-preview PiP after draw_rail has returned,
// so no Kara kit scope is active then. Opening the PiP must not need one: its
// k::TextWidth / k::PaintText calls read the kit's fonts and scale, and a
// missing scope dereferenced a null kit on the first frame (live crash).
static void camera_pip_kit_scope_regressions() {
    auto* previous_context = ImGui::GetCurrentContext();
    const auto previous_snapshot = snapshot;
    for (const auto viewport : {ImVec2(1920, 1080), ImVec2(2560, 1440)}) {
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = viewport;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        dolly::OverlayPanel panel;
        panel.style_panel();
        panel.load_panel_fonts(1);
        io.Fonts->Build();
        snapshot = dolly::EditorSnapshot{};
        snapshot.ready = snapshot.focused = snapshot.stage = snapshot.manual_active = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.pose = {0, 0, 0, 0, 0, 0, 16.0 / 9.0};
        snapshot.horizontal_fov = 90;
        snapshot.view_width = unsigned(viewport.x);
        snapshot.view_height = unsigned(viewport.y);
        panel.set_pip_open(true);
        for (int i = 0; i < 4; ++i) {
            ImGui::NewFrame();
            panel.draw_camera_pip(snapshot);
            ImGui::Render();
        }
        const ImVec4 rect = panel.pip_window_rect();
        auto* window = ImGui::FindWindowByName("##dolly_camera_pip");
        require(panel.pip_open() && rect.z - rect.x > 64 && rect.w - rect.y > 64 && window &&
                    window->DrawList->VtxBuffer.Size > 0,
                "Camera-preview PiP did not draw outside the rail's kit scope");
        require(rect.x >= 0 && rect.y >= 0 && rect.z <= viewport.x + 1 && rect.w <= viewport.y + 1,
                "Camera-preview PiP window left the display");
        // Right-click the raw 16:9 PiP to open the Kara-styled ##pip_source_menu popup
        // and confirm it renders cleanly inside the display.
        io.AddMousePosEvent((rect.x + rect.z) * 0.5f, (rect.y + rect.w) * 0.5f);
        io.AddMouseButtonEvent(1, true);
        ImGui::NewFrame();
        panel.draw_camera_pip(snapshot);
        ImGui::Render();
        io.AddMouseButtonEvent(1, false);
        ImGui::NewFrame();
        panel.draw_camera_pip(snapshot);
        ImGui::Render();
        ImGui::NewFrame();
        panel.draw_camera_pip(snapshot);
        const bool menu_open =
            ImGui::IsPopupOpen("##pip_source_menu", ImGuiPopupFlags_AnyPopupId);
        ImGui::Render();
        require(menu_open, "Camera-preview PiP source menu popup did not open");
        panel.set_pip_open(false);
        ImGui::NewFrame();
        panel.draw_camera_pip(snapshot);
        ImGui::Render();
        require(!panel.pip_open() && panel.pip_window_rect().z == 0,
                "Closing the camera-preview PiP left a window rect");
        ImGui::DestroyContext(ctx);
    }
    ImGui::SetCurrentContext(previous_context);
    snapshot = previous_snapshot;
    observed_actions.clear();
    std::puts("Camera-preview PiP kit-scope regression passed.");
}

static void shader_notice_regressions(float scale) {
    auto* previous = ImGui::GetCurrentContext();
    const auto original = snapshot;
    const bool original_loading = shader_loading_stub;
    const auto original_first = camera_first_stub;
    for (const auto viewport : {ImVec2(640, 480), ImVec2(1280, 720), ImVec2(2560, 1440)}) {
        auto* ctx = ImGui::CreateContext();
        ImGui::SetCurrentContext(ctx);
        auto& io = ImGui::GetIO();
        io.DisplaySize = viewport;
        io.DeltaTime = 1.f / 60;
        io.IniFilename = nullptr;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
        dolly::OverlayPanel panel;
        panel.style_panel();
        panel.load_panel_fonts(scale);
        ImGui::GetStyle().ScaleAllSizes(scale);
        io.Fonts->Build();
        snapshot.focused = true;
        snapshot.enabled = false;
        snapshot.owner = dolly::EditorOwner::Disabled;
        snapshot.camera_count = 2;
        camera_first_stub = 0;
        shader_loading_stub = true;
        ImGuiWindow* sentinel = nullptr;
        auto frame = [&] {
            io.AddMousePosEvent(viewport.x * .5f, viewport.y * .7f);
            ImGui::NewFrame();
            ImGui::SetNextWindowPos(ImVec2(4 * scale, 4 * scale), ImGuiCond_Always);
            ImGui::SetNextWindowSize(ImVec2(100 * scale, 50 * scale), ImGuiCond_Always);
            ImGui::Begin("##shader-notice-focus-sentinel", nullptr,
                         ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                             ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize);
            sentinel = ImGui::GetCurrentWindow();
            ImGui::TextUnformatted("Focus owner");
            ImGui::End();
            ImGui::FocusWindow(sentinel);
            const auto colors = ctx->ColorStack.Size, vars = ctx->StyleVarStack.Size,
                       fonts = ctx->FontStack.Size;
            const auto font = ImGui::GetFont();
            const float font_size = ImGui::GetFontSize();
            if (panel.shader_notice_visible(snapshot))
                panel.draw_shader_notice();
            require(ctx->ColorStack.Size == colors && ctx->StyleVarStack.Size == vars &&
                        ctx->FontStack.Size == fonts && ImGui::GetFont() == font &&
                        ImGui::GetFontSize() == font_size,
                    "Shader notice leaks theme or font state into the next UI");
            ImGui::Render();
        };
        for (unsigned i = 0; i < 5; ++i)
            frame();
        auto* notice = ImGui::FindWindowByName("##shader-loading");
        require(panel.shader_notice_visible(snapshot) && notice && notice->Active,
                "Shader preload notice disappears with the Dolly menu disabled");
        require((notice->Flags & ImGuiWindowFlags_NoInputs) == ImGuiWindowFlags_NoInputs &&
                    (notice->Flags & ImGuiWindowFlags_NoSavedSettings) &&
                    (notice->Flags & ImGuiWindowFlags_NoFocusOnAppearing) &&
                    ctx->NavWindow == sentinel && ctx->HoveredWindow != notice &&
                    ctx->ActiveIdWindow != notice && !io.WantCaptureMouse,
                "Shader notice takes focus, pointer input, or persistent workspace state");
        require(notice->Pos.x >= 0 && notice->Pos.y >= 0 &&
                    notice->Pos.x + notice->Size.x <= viewport.x + 1 &&
                    notice->Pos.y + notice->Size.y <= viewport.y + 1 &&
                    notice->DrawList->VtxBuffer.Size > 0,
                "Shader notice is clipped or empty at a supported viewport/DPI");
        const float card_scale = std::min(viewport.x / 1920.f, viewport.y / 1080.f);
        require(std::abs(notice->Pos.x + notice->Size.x * .5f - viewport.x * .5f) <= 1.5f &&
                    std::abs(notice->Pos.y - viewport.y * .16f) <= 1.5f &&
                    std::abs(notice->Size.x - 420.f * card_scale) <= 1.5f &&
                    std::abs(notice->Size.y - 112.f * card_scale) <= 1.5f,
                "Shader notice no longer matches Kara's 420x112 16%-top centered anchor");
        const auto notice_size = notice->Size;
        for (unsigned i = 0; i < 10; ++i)
            frame();
        require(notice->Size.x == notice_size.x && notice->Size.y == notice_size.y,
                "Static shader notice layout changes as time elapses");
        snapshot.focused = false;
        require(panel.shader_notice_visible(snapshot),
                "Unfocused game hides the shader loading notice");
        frame();
        require(notice->Active, "Loading notice disappears while game window is unfocused");
        snapshot.focused = true;
        frame();
        require(notice->Active && ctx->NavWindow == sentinel,
                "Loading notice steals focus when window regains focus");
        shader_loading_stub = false;
        require(!panel.shader_notice_visible(snapshot), "Finished preload retains the loading notice gate");
        frame();
        require(!notice->Active, "Loading notice survives completed preload while menu stays disabled");
        snapshot.enabled = true;
        snapshot.owner = dolly::EditorOwner::Panel;
        frame();
        require(!notice->Active && !panel.shader_notice_visible(snapshot),
                "Opening the Dolly menu invents a new shader-loading phase");
        const char* saved = ImGui::SaveIniSettingsToMemory();
        require(std::strstr(saved, "shader-loading") == nullptr && io.IniFilename == nullptr,
                "Loading notice becomes a saved user workspace window");
        ImGui::DestroyContext(ctx);
    }
    ImGui::SetCurrentContext(previous);
    snapshot = original;
    shader_loading_stub = original_loading;
    camera_first_stub = original_first;
    std::printf("Shader notice scale %.2f: Kara 420x112 16%%-top card, unfocused visibility, no input/focus/persistence passed.\n", scale);
}
#include "rail_regressions.hpp"
#include "anim_dock_regressions.hpp"
#include "stage_dock_regressions.hpp"
#include "stage_ui_regressions.hpp"
#include "studio_ui_regressions.hpp"
#include "collab_ui_regressions.hpp"
#include "kara_overlay_preview.hpp"
#include "kara_overlay_regressions.hpp"
static void shader_notice_warp_preview(const char* ppm_out, const char* vpk_arg) {
    auto* previous = ImGui::GetCurrentContext();
    const auto original = snapshot;
    const bool original_loading = shader_loading_stub;
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60.f;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level{};
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                        D3D11_SDK_VERSION, &device, &level, &context)),
            "Shader notice WARP preview: D3D11CreateDevice failed");
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = 1920;
    desc.Height = 1080;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ID3D11Texture2D* target = nullptr;
    ID3D11RenderTargetView* view = nullptr;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
            "Shader notice WARP preview: render target creation failed");
    D3D11_VIEWPORT vp{0.f, 0.f, 1920.f, 1080.f, 0.f, 1.f};
    context->RSSetViewports(1, &vp);
    require(ImGui_ImplDX11_Init(device, context), "Shader notice WARP preview: ImGui DX11 init failed");
    ID3D11ShaderResourceView* icon_srv = nullptr;
    ID3D11ShaderResourceView* chalk_srv = nullptr;
    const std::filesystem::path vpk_path = vpk_arg && *vpk_arg ? std::filesystem::u8path(vpk_arg) : std::filesystem::path{};
    dolly::load_shader_notice_art(device, &icon_srv, &chalk_srv, vpk_path);
    panel.set_shader_notice_art(reinterpret_cast<ImTextureID>(icon_srv),
                                reinterpret_cast<ImTextureID>(chalk_srv));
    snapshot.focused = false;
    snapshot.enabled = false;
    shader_loading_stub = true;

    for (int i = 0; i < 3; ++i) {
        ImGui_ImplDX11_NewFrame();
        ImGui::NewFrame();
        auto* bg = ImGui::GetBackgroundDrawList();
        bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                    IM_COL32(24, 28, 36, 255), IM_COL32(18, 22, 28, 255),
                                    IM_COL32(12, 14, 18, 255), IM_COL32(16, 18, 24, 255));
        panel.draw_shader_notice(false);
        ImGui::Render();
    }
    const float clear[] = {0.07f, 0.08f, 0.10f, 1.f};
    context->ClearRenderTargetView(view, clear);
    context->OMSetRenderTargets(1, &view, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());

    desc.BindFlags = 0;
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ID3D11Texture2D* readback = nullptr;
    require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)),
            "Shader notice WARP preview: staging creation failed");
    context->CopyResource(readback, target);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &mapped)),
            "Shader notice WARP preview: map failed");
    std::ofstream out(ppm_out, std::ios::binary);
    out << "P6\n1920 1080\n255\n";
    for (unsigned y = 0; y < 1080; ++y) {
        const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
        for (unsigned x = 0; x < 1920; ++x)
            out.write(reinterpret_cast<const char*>(row + x * 4), 3);
    }
    out.close();
    context->Unmap(readback, 0);
    readback->Release();
    if (icon_srv) icon_srv->Release();
    if (chalk_srv) chalk_srv->Release();
    ImGui_ImplDX11_Shutdown();
    view->Release();
    target->Release();
    context->Release();
    device->Release();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = original;
    shader_loading_stub = original_loading;
    std::printf("Shader notice WARP preview written to %s (icon=%d chalk=%d).\n", ppm_out,
                icon_srv ? 1 : 0, chalk_srv ? 1 : 0);
}
static void capture_replace_prompt_regression(const char* ppm_out) {
    auto* previous = ImGui::GetCurrentContext();
    const auto original = snapshot;
    const auto old_actions = observed_actions;
    auto* ctx = ImGui::CreateContext();
    ImGui::SetCurrentContext(ctx);
    auto& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(1920, 1080);
    io.DeltaTime = 1.f / 60.f;
    io.IniFilename = nullptr;
    dolly::OverlayPanel panel;
    panel.style_panel();
    panel.load_panel_fonts(1.0f);
    io.Fonts->Build();

    snapshot = {};
    snapshot.enabled = true;
    snapshot.ready = true;
    snapshot.focused = true;
    snapshot.paused = true;
    snapshot.stage = false;
    snapshot.owner = dolly::EditorOwner::Panel;
    snapshot.camera_count = 3;
    snapshot.selected_camera = 1;
    snapshot.tick = 12480;

    dolly::CaptureReplacePrompt p{};
    p.active = true;
    p.camera_index = 1;
    p.camera_time = 3.0;
    p.tick = 12480;
    p.revision = camera_revision_stub;
    p.horizontal_fov = 90.0;
    p.pose = {120.0, -450.0, 220.0, 5.0, 88.0, 0.0, 16.0 / 9.0};
    dolly::editor_set_capture_replace_prompt_for_test(p);

    require(panel.capture_replace_prompt_visible(snapshot),
            "Capture replace prompt must be visible in Replay mode");
    snapshot.stage = true;
    require(!panel.capture_replace_prompt_visible(snapshot),
            "Capture replace prompt must hide in Stage mode");
    snapshot.stage = false;
    snapshot.playing = true;
    require(!panel.capture_replace_prompt_visible(snapshot),
            "Capture replace prompt must hide while playing");
    snapshot.playing = false;

    if (ppm_out && *ppm_out) {
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        D3D_FEATURE_LEVEL level{};
        require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
                                            D3D11_SDK_VERSION, &device, &level, &context)),
                "Capture prompt WARP: D3D11CreateDevice failed");
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = 1920;
        desc.Height = 1080;
        desc.MipLevels = desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_RENDER_TARGET;
        ID3D11Texture2D* target = nullptr;
        ID3D11RenderTargetView* view = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &target)) &&
                    SUCCEEDED(device->CreateRenderTargetView(target, nullptr, &view)),
                "Capture prompt WARP: RT failed");
        D3D11_VIEWPORT vp{0.f, 0.f, 1920.f, 1080.f, 0.f, 1.f};
        context->RSSetViewports(1, &vp);
        require(ImGui_ImplDX11_Init(device, context), "Capture prompt WARP: ImGui DX11 init failed");
        for (int i = 0; i < 3; ++i) {
            ImGui_ImplDX11_NewFrame();
            ImGui::NewFrame();
            auto* bg = ImGui::GetBackgroundDrawList();
            bg->AddRectFilledMultiColor(ImVec2(0, 0), ImVec2(1920, 1080),
                                        IM_COL32(28, 34, 46, 255), IM_COL32(22, 26, 36, 255),
                                        IM_COL32(14, 16, 22, 255), IM_COL32(18, 22, 28, 255));
            panel.draw_rail(snapshot, 0);
            panel.draw_capture_replace_prompt(snapshot);
            ImGui::Render();
        }
        const float clear[] = {0.07f, 0.08f, 0.10f, 1.f};
        context->ClearRenderTargetView(view, clear);
        context->OMSetRenderTargets(1, &view, nullptr);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        desc.BindFlags = 0;
        desc.Usage = D3D11_USAGE_STAGING;
        desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        ID3D11Texture2D* readback = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&desc, nullptr, &readback)),
                "Capture prompt WARP: staging failed");
        context->CopyResource(readback, target);
        D3D11_MAPPED_SUBRESOURCE mapped{};
        require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &mapped)),
                "Capture prompt WARP: map failed");
        std::ofstream out(ppm_out, std::ios::binary);
        out << "P6\n1920 1080\n255\n";
        for (unsigned y = 0; y < 1080; ++y) {
            const auto* row = static_cast<const unsigned char*>(mapped.pData) + y * mapped.RowPitch;
            for (unsigned x = 0; x < 1920; ++x)
                out.write(reinterpret_cast<const char*>(row + x * 4), 3);
        }
        out.close();
        context->Unmap(readback, 0);
        readback->Release();
        ImGui_ImplDX11_Shutdown();
        view->Release();
        target->Release();
        context->Release();
        device->Release();
    } else {
        ImGui::NewFrame();
        panel.draw_capture_replace_prompt(snapshot);
        ImGui::Render();
    }
    const ImVec4 rc = panel.capture_prompt_rect();
    require(rc.z - rc.x >= 418.f && rc.z - rc.x <= 422.f &&
                rc.w - rc.y >= 120.f && rc.w - rc.y <= 124.f &&
                rc.x >= 0.f && rc.z <= 1920.f && rc.y >= 0.f && rc.w <= 1080.f,
            "Capture replace prompt rect must fit 420x122 cleanly inside 1920x1080");

    observed_actions.clear();
    require(dolly::editor_confirm_capture_replace_prompt(),
            "Confirming capture replace prompt must emit paired SelectCamera + Replace");
    require(observed_actions.size() == 2 &&
                observed_actions[0].action == dolly::EditorAction::SelectCamera &&
                observed_actions[0].value == 1.0 &&
                observed_actions[0].pose[4] == dolly::kEditorFullShotCameraTarget &&
                observed_actions[1].action == dolly::EditorAction::Replace &&
                observed_actions[1].value == 90.0,
            "Capture replace confirmation did not emit paired full-shot SelectCamera + Replace");
    require(!panel.capture_replace_prompt_visible(snapshot),
            "Capture replace prompt must clear after confirmation");

    dolly::editor_clear_capture_replace_prompt();
    ImGui::DestroyContext(ctx);
    ImGui::SetCurrentContext(previous);
    snapshot = original;
    observed_actions = old_actions;
    std::printf("Capture replace prompt regression passed (420x122 Kara card, paired Replace).\n");
}
// The drag-start surface snapshot (no GPU): every depth format decodes row by
// row with its real pitch and texel stride, sky and invalid texels read as
// empty, a Ready snapshot answers O(1) lookups, a session without scene depth
// gives up after four Presents, and clearing frees the CPU array.
static void surface_snapshot_regressions() {
    namespace wr = dolly::weather_runtime;
    namespace sd = dolly::weather_runtime::snapshot_detail;
    wr::clear_surface_snapshot();
    auto put32 = [](std::vector<unsigned char>& bytes, std::size_t at, std::uint32_t value) {
        std::memcpy(bytes.data() + at, &value, 4);
    };
    auto putf = [](std::vector<unsigned char>& bytes, std::size_t at, float value) {
        std::memcpy(bytes.data() + at, &value, 4);
    };
    constexpr std::uint32_t kW = 3, kH = 2;
    const float expected[kH][kW]{{0.25f, 0.5f, 0.0f}, {1.0f, 0.75f, 0.125f}};
    // Row pitches wider than the texels, padded with garbage that must be skipped.
    {
        // R24G8: 4 bytes, 24-bit unorm depth, stencil in the high byte.
        const std::size_t pitch = kW * 4 + 4;
        std::vector<unsigned char> bytes(pitch * kH, 0xCD);
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x) {
                const auto unorm = std::uint32_t(std::lround(double(expected[y][x]) * 16777215.0));
                put32(bytes, y * pitch + x * 4, unorm | 0xAB000000u);
            }
        std::vector<float> out;
        require(sd::decode_depth_texels(bytes.data(), pitch, kW, kH, DXGI_FORMAT_R24G8_TYPELESS, out) &&
                    out.size() == kW * kH,
                "Snapshot decode: R24G8 failed");
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x) {
                const float value = out[y * kW + x];
                if (expected[y][x] == 0.0f)
                    require(std::isnan(value), "Snapshot decode: R24G8 sky is not empty");
                else
                    require(std::abs(value - expected[y][x]) < 1e-6f,
                            "Snapshot decode: R24G8 texel or stencil mask is wrong");
            }
    }
    {
        // R32 float: 4 bytes per texel.
        const std::size_t pitch = kW * 4 + 12;
        std::vector<unsigned char> bytes(pitch * kH, 0x7F);
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x)
                putf(bytes, y * pitch + x * 4, expected[y][x]);
        std::vector<float> out;
        require(sd::decode_depth_texels(bytes.data(), pitch, kW, kH, DXGI_FORMAT_R32_TYPELESS, out),
                "Snapshot decode: R32 failed");
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x)
                require(expected[y][x] == 0.0f ? std::isnan(out[y * kW + x])
                                               : out[y * kW + x] == expected[y][x],
                        "Snapshot decode: R32 texel or row pitch is wrong");
    }
    {
        // R32G8X24: 8 bytes per texel, float depth first, stencil + unused after.
        const std::size_t pitch = kW * 8 + 8;
        std::vector<unsigned char> bytes(pitch * kH, 0xEE);
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x) {
                putf(bytes, y * pitch + x * 8, expected[y][x]);
                put32(bytes, y * pitch + x * 8 + 4, 0xFFFFFFFFu);
            }
        std::vector<float> out;
        require(sd::decode_depth_texels(bytes.data(), pitch, kW, kH,
                                        DXGI_FORMAT_R32G8X24_TYPELESS, out),
                "Snapshot decode: R32G8X24 failed");
        for (std::uint32_t y = 0; y < kH; ++y)
            for (std::uint32_t x = 0; x < kW; ++x)
                require(expected[y][x] == 0.0f ? std::isnan(out[y * kW + x])
                                               : out[y * kW + x] == expected[y][x],
                        "Snapshot decode: R32G8X24 texel stride is wrong");
        // A pitch shorter than one row of 8-byte texels is refused.
        require(!sd::decode_depth_texels(bytes.data(), kW * 4, kW, kH,
                                         DXGI_FORMAT_R32G8X24_TYPELESS, out),
                "Snapshot decode: a short R32G8X24 pitch was accepted");
    }
    {
        // Invalid floats and depths past 1 read as empty; unknown formats fail.
        std::vector<unsigned char> bytes(12, 0);
        putf(bytes, 0, std::numeric_limits<float>::quiet_NaN());
        putf(bytes, 4, 1.5f);
        putf(bytes, 8, 1.0e-7f);
        std::vector<float> out;
        require(sd::decode_depth_texels(bytes.data(), 12, 3, 1, DXGI_FORMAT_R32_TYPELESS, out) &&
                    std::isnan(out[0]) && std::isnan(out[1]) && std::isnan(out[2]),
                "Snapshot decode: invalid depth was not empty");
        require(!sd::decode_depth_texels(bytes.data(), 12, 3, 1, DXGI_FORMAT_R16_TYPELESS, out),
                "Snapshot decode: an unknown format was accepted");
    }
    // Lookups: a camera at the origin looking down +X, a wall 100 u away at the
    // centre texel, sky elsewhere.
    {
        dolly::depth::Projection projection{};
        projection.inverse_z = {0.0, -4.0, 1.0, 0.0};
        projection.viewport_min = 0;
        projection.viewport_max = 1;
        projection.forward = {1, 0, 0};
        projection.up = {0, 0, 1};
        projection.position = {0, 0, 0};
        projection.projection_matrix[0] = 1;  // 90 degrees across
        projection.projection_matrix[5] = 1;
        projection.view_valid = true;
        const double pose[7]{0, 0, 0, 0, 0, 0, 90};
        std::vector<float> depth(25, std::numeric_limits<float>::quiet_NaN());
        depth[2 * 5 + 2] = 4.0f / 100.0f;
        float world[3]{};
        require(!wr::sample_surface_snapshot(50, 50, 100, 100, world),
                "Snapshot: a lookup answered with no snapshot");
        sd::install_surface_snapshot(pose, 5, 5, std::move(depth), projection);
        require(sd::surface_snapshot_resident() && !wr::surface_snapshot_pending(),
                "Snapshot: an installed snapshot is not Ready");
        require(wr::sample_surface_snapshot(50, 50, 100, 100, world) &&
                    std::abs(world[0] - 100.0f) < 1e-3f && std::abs(world[1]) < 1e-3f &&
                    std::abs(world[2]) < 1e-3f,
                "Snapshot: the centre texel is not the wall 100 u ahead");
        require(!wr::sample_surface_snapshot(5, 5, 100, 100, world),
                "Snapshot: a sky texel answered");
        {
            const double elsewhere[7]{0, 0, 0, 0, 12, 0, 90};
            require(wr::surface_snapshot_matches(pose) && !wr::surface_snapshot_matches(elsewhere) &&
                        !wr::surface_snapshot_matches(nullptr),
                    "Snapshot: the pose guard does not tell this view from a moved camera");
        }
        // The same view keeps the Ready snapshot; a new one re-captures.
        wr::begin_surface_snapshot(pose);
        require(!wr::surface_snapshot_pending() && wr::sample_surface_snapshot(50, 50, 100, 100, world),
                "Snapshot: the same view threw the snapshot away");
        const double near_pose[7]{0.05, 0, 0, 0.05, 0, 0, 90.05};
        wr::begin_surface_snapshot(near_pose);
        require(!wr::surface_snapshot_pending(), "Snapshot: a 0.05 change re-captured");
        const double moved[7]{0, 0, 0, 0, 1, 0, 90};
        wr::begin_surface_snapshot(moved);
        require(wr::surface_snapshot_pending() && wr::wants_scene_depth() &&
                    !wr::sample_surface_snapshot(50, 50, 100, 100, world) &&
                    !sd::surface_snapshot_resident(),
                "Snapshot: a new view did not re-capture");
        // No scene depth (WARP, depth off): unavailable after the settle and
        // four Presents, never stalling the drag.
        int presents = 0;
        while (wr::surface_snapshot_pending() && presents < 12) {
            wr::surface_snapshot_present(nullptr, nullptr, nullptr);
            ++presents;
        }
        require(!wr::surface_snapshot_pending() && presents == 6 && !wr::wants_scene_depth(),
                "Snapshot: a session with no depth did not give up after four Presents");
        wr::begin_surface_snapshot(moved);
        require(!wr::surface_snapshot_pending(), "Snapshot: an unavailable view retried every frame");
        wr::clear_surface_snapshot();
        wr::begin_surface_snapshot(moved);
        int fresh = 0;
        while (wr::surface_snapshot_pending() && fresh < 12) {
            wr::surface_snapshot_present(nullptr, nullptr, nullptr);
            ++fresh;
        }
        require(fresh == 4, "Snapshot: a fresh drag did not give up after exactly four Presents");
        // A frozen secondary view (preview picture-in-picture) services nothing: a pending
        // snapshot stays pending however often it draws, the status line stays as it was,
        // and the main viewport's next four Presents still give up exactly as before.
        wr::clear_surface_snapshot();
        wr::begin_surface_snapshot(moved);
        const std::string status_before = wr::status();
        wr::RenderOptions frozen;
        frozen.freeze_simulation = true;
        for (int i = 0; i < 12; ++i)
            wr::render(nullptr, nullptr, nullptr, nullptr, nullptr, frozen);
        require(wr::surface_snapshot_pending() && status_before == wr::status(),
                "Snapshot: a frozen view serviced the main viewport's snapshot");
        int main_presents = 0;
        while (wr::surface_snapshot_pending() && main_presents < 12) {
            wr::render(nullptr, nullptr, nullptr, nullptr, nullptr);
            ++main_presents;
        }
        require(main_presents == 4, "Snapshot: frozen views changed the main viewport's give-up");
        wr::clear_surface_snapshot();
        require(!sd::surface_snapshot_resident() && !wr::surface_snapshot_pending() &&
                    !wr::sample_surface_snapshot(50, 50, 100, 100, world) &&
                    !wr::surface_snapshot_matches(moved),
                "Snapshot: clearing kept the snapshot");
    }
    require(!dolly::overlay_anim_dock_open(),
            "Overlay: the Anim dock reads open with no drawn panel");
    std::printf("Surface snapshot: R24G8 / R32 / R32G8X24 pitch and stride decode, Ready "
                "lookups, pose re-capture, four-Present give-up, frozen-view isolation and "
                "release passed.\n");
}
int main(int argc, char** argv) {
    std::setvbuf(stdout,nullptr,_IONBF,0);
    try {
#ifdef DOLLY_PREVIEW_DEFAULT
        if (argc <= 1)
            return kara_overlay_preview_window();
#endif
        if (argc == 2 && std::strcmp(argv[1], "--interactive") == 0) {
            return kara_overlay_preview_window();
        }
        if (argc>=2 && std::strcmp(argv[1],"--rail-check")==0) {
            surface_snapshot_regressions();
            rail_regressions(argc==3 ? argv[2] : nullptr);
            scene_gizmo_regressions(nullptr);
            stage_dock_regressions();
            stage_ui_captures(nullptr);
            shift_scroll_dolly_zoom_checks();
            kara_modal_regressions(ImVec2(1280, 720), 1.0f, "720p");
            kara_modal_regressions(ImVec2(1920, 1080), 1.0f, "1080p");
            kara_modal_regressions(ImVec2(2560, 1440), 1.0f, "1440p");
            kara_modal_regressions(ImVec2(3840, 2160), 1.5f, "2160p");
            replay_fx_rail_regressions();
            replay_loop_rail_regressions();
            capture_replace_prompt_regression(nullptr);
            kara_overlay_spec_regressions(nullptr);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--capture-prompt-preview") == 0) {
            capture_replace_prompt_regression(argv[2]);
            return 0;
        }
        if (argc == 2 && std::strcmp(argv[1], "--kara-check") == 0) {
            kara_overlay_spec_regressions(nullptr);
            return 0;
        }
        if ((argc == 3 || argc == 4) && std::strcmp(argv[1], "--shader-notice-preview") == 0) {
            shader_notice_warp_preview(argv[2], argc == 4 ? argv[3] : nullptr);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--kara-preview") == 0) {
            kara_overlay_spec_regressions(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-stage") == 0) {
            stage_ui_captures(argv[2]);
            return 0;
        }
        if (argc == 2 && std::strcmp(argv[1], "--collab-check") == 0) {
            collab_ui_regressions(nullptr);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--collab-preview") == 0) {
            collab_ui_regressions(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--wave1-preview") == 0) {
            wave1_ui_previews(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-motion") == 0) {
            rail_regressions(argv[2], true);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-ui-fixes") == 0) {
            rail_ui_fix_regressions(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-left") == 0) {
            rail_left_captures(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-rig") == 0) {
            rig_tab_regressions(argv[2]);
            anim_dock_regressions(argv[2]);
            scene_gizmo_regressions(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-gizmo") == 0) {
            scene_gizmo_regressions(argv[2]);
            return 0;
        }
        if (argc == 3 && std::strcmp(argv[1], "--rail-anim") == 0) {
            anim_dock_regressions(argv[2]);
            return 0;
        }
        const bool rail_hook = argc == 2 && std::strcmp(argv[1], "--rail-hook-check") == 0;
        SetEnvironmentVariableA("DOLLY_UI_LAYOUT_FILE", "none");
        const unsigned render_width = rail_hook ? 1920 : 800;
        const unsigned render_height = rail_hook ? 1080 : 600;
        {
            // Every function key binds (F1-F24); its chip names it exactly.
            char cap[32]{};
            for (unsigned vk = 0x70; vk <= 0x87; ++vk) {
                char expected[8]{};
                std::snprintf(expected, sizeof(expected), "F%u", vk - 0x6f);
                require(dolly::key_cap_label(std::uint16_t(vk), 0, cap, sizeof(cap)) &&
                            std::strcmp(cap, expected) == 0,
                        "Function key chip text is wrong");
            }
            require(dolly::key_cap_label(0x7a, 5, cap, sizeof(cap)) &&
                        std::strcmp(cap, "CTRL+SHIFT+F11") == 0,
                    "Modified F11 chip text is wrong");
            require(dolly::key_cap_label('Q', 2, cap, sizeof(cap)) &&
                        std::strcmp(cap, "ALT+Q") == 0 &&
                        !dolly::key_cap_label(0x2d, 0, cap, sizeof(cap)),
                    "Key chip text regressed");
            // The Anim camera hints name the live Capture binding and fall
            // back to the right-click menu while it is unbound.
            char hint[160]{};
            dolly::anim_capture_hint(dolly::CaptureHint::EmptyLane, "Cam B", 'K', 3, hint,
                                     sizeof(hint));
            require(std::strcmp(hint, "Press CTRL+ALT+K to capture Cam B's first angle") == 0,
                    "Empty-camera hint ignores the Capture binding");
            dolly::anim_capture_hint(dolly::CaptureHint::EmptyLane, "Cam B", 0x75, 0, hint,
                                     sizeof(hint));
            require(std::strcmp(hint, "Press F6 to capture Cam B's first angle") == 0,
                    "Empty-camera hint ignores a rebound Capture key");
            dolly::anim_capture_hint(dolly::CaptureHint::EmptyLane, "Cam B", 0, 0, hint,
                                     sizeof(hint));
            require(std::strcmp(hint, "Right-click to capture Cam B's first angle") == 0,
                    "Unbound Capture does not fall back to right-click");
            dolly::anim_capture_hint(dolly::CaptureHint::LockEmpty, nullptr, 'J', 4, hint,
                                     sizeof(hint));
            require(std::strcmp(hint, "Capture a camera (SHIFT+J) first.") == 0,
                    "Camera lock tip ignores the Capture binding");
            dolly::anim_capture_hint(dolly::CaptureHint::CameraPill, nullptr, 0, 0, hint,
                                     sizeof(hint));
            require(std::strstr(hint, " K ") == nullptr && std::strstr(hint, "Cameras:") == hint,
                    "Camera pill tip hardcodes K while Capture is unbound");
        }
        dolly::reshade_set_enabled(false);
        require(!dolly::reshade_overlay_pending() && !dolly::reshade_overlay_open() &&
                    !dolly::reshade_available(),
                "An unconfigured optional ReShade runtime must not hide the editor");
        require(!dolly::reshade_request_overlay(true),
                "Opening absent ReShade must leave ordinary editor input available");
        {
            require(!dolly::reshade_needs_69x_runtime_compat(nullptr) &&
                        !dolly::reshade_needs_69x_runtime_compat("") &&
                        !dolly::reshade_needs_69x_runtime_compat("6.0.0") &&
                        !dolly::reshade_needs_69x_runtime_compat("6.8.0") &&
                        !dolly::reshade_needs_69x_runtime_compat("6.9.2") &&
                        !dolly::reshade_needs_69x_runtime_compat("6.10.0"),
                    "ReShade 6.9.0/6.9.1 compat gate triggered for unaffected versions");
            require(dolly::reshade_needs_69x_runtime_compat("6.9.0") &&
                        dolly::reshade_needs_69x_runtime_compat("6.9.1"),
                    "ReShade 6.9.0/6.9.1 compat gate missed affected versions");

            // Build a minimal 64-bit PE image mirroring ReShade 6.9.0/6.9.1's
            // PostMessageW -> is_blocking_any_mouse_input layout and verify both
            // exact resolution and fail-closed mutation checks.
            std::vector<std::uint8_t> img(0x4000, 0xCC);
            auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(img.data());
            dos->e_magic = IMAGE_DOS_SIGNATURE;
            dos->e_lfanew = 0x80;
            auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(img.data() + 0x80);
            nt->Signature = IMAGE_NT_SIGNATURE;
            nt->FileHeader.Machine = IMAGE_FILE_MACHINE_AMD64;
            nt->FileHeader.NumberOfSections = 3;
            nt->FileHeader.SizeOfOptionalHeader = sizeof(IMAGE_OPTIONAL_HEADER64);
            nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR64_MAGIC;
            nt->OptionalHeader.SizeOfHeaders = 0x400;
            nt->OptionalHeader.SizeOfImage = static_cast<DWORD>(img.size());
            auto* secs = reinterpret_cast<IMAGE_SECTION_HEADER*>(
                img.data() + 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                sizeof(IMAGE_OPTIONAL_HEADER64));
            std::memcpy(secs[0].Name, ".text\0\0\0", 8);
            secs[0].VirtualAddress = 0x1000;
            secs[0].Misc.VirtualSize = 0x1000;
            secs[0].SizeOfRawData = 0x1000;
            secs[0].Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_EXECUTE;
            std::memcpy(secs[1].Name, ".rdata\0\0", 8);
            secs[1].VirtualAddress = 0x2000;
            secs[1].Misc.VirtualSize = 0x1000;
            secs[1].SizeOfRawData = 0x1000;
            secs[1].Characteristics = IMAGE_SCN_MEM_READ;
            std::memcpy(secs[2].Name, ".data\0\0\0", 8);
            secs[2].VirtualAddress = 0x3000;
            secs[2].Misc.VirtualSize = 0x1000;
            secs[2].SizeOfRawData = 0x1000;
            secs[2].Characteristics = IMAGE_SCN_MEM_READ | IMAGE_SCN_MEM_WRITE;

            const auto write_rel32 = [&](std::size_t at, std::size_t next_ip, std::size_t target) {
                const auto disp = static_cast<std::int32_t>(
                    static_cast<std::intptr_t>(target) - static_cast<std::intptr_t>(next_ip));
                std::memcpy(img.data() + at, &disp, 4);
            };
            int acq_sentinel = 0, rel_sentinel = 0, wrong_sentinel = 0;
            const std::size_t kIatAcq = 0x2010;
            const std::size_t kIatRel = 0x2018;
            const void* acq_ptr = &acq_sentinel;
            const void* rel_ptr = &rel_sentinel;
            std::memcpy(img.data() + kIatAcq, &acq_ptr, sizeof(void*));
            std::memcpy(img.data() + kIatRel, &rel_ptr, sizeof(void*));

            const std::size_t kMutexOff = 0x3040;
            const std::size_t kVecOff = 0x3080;
            const std::size_t kThunkAcq = 0x1300;
            const std::size_t kThunkRel = 0x1320;
            img[kThunkAcq] = 0x48;
            img[kThunkAcq + 1] = 0xFF;
            img[kThunkAcq + 2] = 0x25;
            write_rel32(kThunkAcq + 3, kThunkAcq + 7, kIatAcq);
            img[kThunkRel] = 0x48;
            img[kThunkRel + 1] = 0xFF;
            img[kThunkRel + 2] = 0x25;
            write_rel32(kThunkRel + 3, kThunkRel + 7, kIatRel);

            const std::size_t kHelper = 0x1100;
            // lea rcx, [g_runtimes_mutex]
            img[kHelper + 0x2C] = 0x48;
            img[kHelper + 0x2D] = 0x8D;
            img[kHelper + 0x2E] = 0x0D;
            write_rel32(kHelper + 0x2F, kHelper + 0x33, kMutexOff);
            // call AcquireSRWLockShared thunk
            img[kHelper + 0x3D] = 0xE8;
            write_rel32(kHelper + 0x3E, kHelper + 0x42, kThunkAcq);
            // mov rbx, [g_runtimes._Myfirst] ; mov rsi, [g_runtimes._Mylast]
            img[kHelper + 0x42] = 0x48;
            img[kHelper + 0x43] = 0x8B;
            img[kHelper + 0x44] = 0x1D;
            write_rel32(kHelper + 0x45, kHelper + 0x49, kVecOff);
            img[kHelper + 0x49] = 0x48;
            img[kHelper + 0x4A] = 0x8B;
            img[kHelper + 0x4B] = 0x35;
            write_rel32(kHelper + 0x4C, kHelper + 0x50, kVecOff + 8);
            // lea rcx, [g_runtimes_mutex] ; call ReleaseSRWLockShared thunk
            img[kHelper + 0x86] = 0x48;
            img[kHelper + 0x87] = 0x8D;
            img[kHelper + 0x88] = 0x0D;
            write_rel32(kHelper + 0x89, kHelper + 0x8D, kMutexOff);
            img[kHelper + 0x8D] = 0xE8;
            write_rel32(kHelper + 0x8E, kHelper + 0x92, kThunkRel);

            const std::size_t kPostMsg = 0x1020;
            const std::uint8_t cmp_jne[] = {0x81, 0xFA, 0x00, 0x02, 0x00, 0x00, 0x75, 0x20, 0xE8};
            std::memcpy(img.data() + kPostMsg + 0x19, cmp_jne, sizeof(cmp_jne));
            write_rel32(kPostMsg + 0x22, kPostMsg + 0x26, kHelper);

            void* got_mutex = nullptr;
            void* got_runtimes = nullptr;
            require(dolly::reshade_resolve_69x_runtime_registry_for_test(
                        img.data(), img.size(), img.data() + kPostMsg, &acq_sentinel, &rel_sentinel,
                        &got_mutex, &got_runtimes) &&
                        got_mutex == img.data() + kMutexOff &&
                        got_runtimes == img.data() + kVecOff,
                    "Synthetic ReShade 6.9.x runtime registry did not resolve exact globals");

            // Negative fail-closed checks: wrong import, mismatched unlock mutex,
            // overlapping mutex/vector spans, non-adjacent vector fields, read-only
            // targets, discardable/unreadable sections, and PE bounds must fail.
            require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                        img.data(), img.size(), img.data() + kPostMsg, &wrong_sentinel,
                        &rel_sentinel, &got_mutex, &got_runtimes) &&
                        got_mutex == nullptr && got_runtimes == nullptr,
                    "Resolver accepted wrong AcquireSRWLockShared import");
            require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                        img.data(), img.size(), img.data() + kPostMsg, &acq_sentinel,
                        &wrong_sentinel, &got_mutex, &got_runtimes),
                    "Resolver accepted wrong ReleaseSRWLockShared import");
            auto write_rel32_buf = [](std::vector<std::uint8_t>& buf, std::size_t at,
                                      std::size_t next_ip, std::size_t target) {
                const auto disp = static_cast<std::int32_t>(
                    static_cast<std::intptr_t>(target) - static_cast<std::intptr_t>(next_ip));
                std::memcpy(buf.data() + at, &disp, 4);
            };
            {
                auto bad_unlock = img;
                write_rel32_buf(bad_unlock, kHelper + 0x89, kHelper + 0x8D, kMutexOff + 8);
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            bad_unlock.data(), bad_unlock.size(), bad_unlock.data() + kPostMsg,
                            &acq_sentinel, &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted mismatched unlock mutex address");
            }
            {
                auto overlap_mid = img;
                write_rel32_buf(overlap_mid, kHelper + 0x2F, kHelper + 0x33, kVecOff + 8);
                write_rel32_buf(overlap_mid, kHelper + 0x89, kHelper + 0x8D, kVecOff + 8);
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            overlap_mid.data(), overlap_mid.size(), overlap_mid.data() + kPostMsg,
                            &acq_sentinel, &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted mutex overlapping g_runtimes._Mylast");
            }
            {
                auto bad_vec = img;
                write_rel32_buf(bad_vec, kHelper + 0x4C, kHelper + 0x50, kVecOff + 16);
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            bad_vec.data(), bad_vec.size(), bad_vec.data() + kPostMsg,
                            &acq_sentinel, &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted non-adjacent vector first/last fields");
            }
            {
                auto ro_target = img;
                write_rel32_buf(ro_target, kHelper + 0x45, kHelper + 0x49, 0x2080);
                write_rel32_buf(ro_target, kHelper + 0x4C, kHelper + 0x50, 0x2088);
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            ro_target.data(), ro_target.size(), ro_target.data() + kPostMsg,
                            &acq_sentinel, &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted read-only .rdata target for g_runtimes");
            }
            {
                auto ro_mutex = img;
                write_rel32_buf(ro_mutex, kHelper + 0x2F, kHelper + 0x33, 0x2090);
                write_rel32_buf(ro_mutex, kHelper + 0x89, kHelper + 0x8D, 0x2090);
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            ro_mutex.data(), ro_mutex.size(), ro_mutex.data() + kPostMsg,
                            &acq_sentinel, &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted read-only .rdata target for g_runtimes_mutex");
            }
            {
                // Earlier decoy lea rcx before the real mutex load must NOT shadow the real mutex.
                auto decoy = img;
                decoy[kHelper + 0x20] = 0x48;
                decoy[kHelper + 0x21] = 0x8D;
                decoy[kHelper + 0x22] = 0x0D;
                write_rel32_buf(decoy, kHelper + 0x23, kHelper + 0x27, 0x30C0);
                require(dolly::reshade_resolve_69x_runtime_registry_for_test(
                            decoy.data(), decoy.size(), decoy.data() + kPostMsg, &acq_sentinel,
                            &rel_sentinel, &got_mutex, &got_runtimes) &&
                            got_mutex == decoy.data() + kMutexOff &&
                            got_runtimes == decoy.data() + kVecOff,
                        "Earlier decoy lea rcx shadowed the real mutex load");
            }
            {
                // 6-byte FF 25 thunk and direct FF 15 IAT call must both resolve cleanly.
                auto ff25 = img;
                ff25[kThunkAcq] = 0xFF;
                ff25[kThunkAcq + 1] = 0x25;
                write_rel32_buf(ff25, kThunkAcq + 2, kThunkAcq + 6, kIatAcq);
                ff25[kHelper + 0x8D] = 0xFF;
                ff25[kHelper + 0x8E] = 0x15;
                write_rel32_buf(ff25, kHelper + 0x8F, kHelper + 0x93, kIatRel);
                require(dolly::reshade_resolve_69x_runtime_registry_for_test(
                            ff25.data(), ff25.size(), ff25.data() + kPostMsg, &acq_sentinel,
                            &rel_sentinel, &got_mutex, &got_runtimes) &&
                            got_mutex == ff25.data() + kMutexOff &&
                            got_runtimes == ff25.data() + kVecOff,
                        "Resolver rejected valid 6-byte FF 25 thunk / direct FF 15 IAT call");
            }
            {
                // Discardable or unreadable .data section and malformed PE headers must fail closed.
                auto disc = img;
                auto* dsecs = reinterpret_cast<IMAGE_SECTION_HEADER*>(
                    disc.data() + 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                    sizeof(IMAGE_OPTIONAL_HEADER64));
                dsecs[2].Characteristics |= IMAGE_SCN_MEM_DISCARDABLE;
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            disc.data(), disc.size(), disc.data() + kPostMsg, &acq_sentinel,
                            &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted discardable .data section");

                auto noread = img;
                auto* rsecs = reinterpret_cast<IMAGE_SECTION_HEADER*>(
                    noread.data() + 0x80 + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) +
                    sizeof(IMAGE_OPTIONAL_HEADER64));
                rsecs[2].Characteristics &= ~IMAGE_SCN_MEM_READ;
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            noread.data(), noread.size(), noread.data() + kPostMsg, &acq_sentinel,
                            &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted unreadable .data section");

                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            img.data(), 0x40, img.data() + kPostMsg, &acq_sentinel, &rel_sentinel,
                            &got_mutex, &got_runtimes),
                        "Resolver accepted truncated PE image");
                require(!dolly::reshade_resolve_69x_runtime_registry_for_test(
                            img.data(), img.size(), img.data() + 0x1FE0, &acq_sentinel,
                            &rel_sentinel, &got_mutex, &got_runtimes),
                        "Resolver accepted PostMessageW too close to end of .text");
            }

            // Lifecycle tests for compat register/unregister: empty -> register ->
            // unregister -> re-register, already-registered (5810f2f2), foreign/invalid,
            // and reallocated-vector UAF-safe erasure.
            struct TestVec {
                void** first;
                void** last;
                void** end;
            };
            SRWLOCK test_lock = SRWLOCK_INIT;
            TestVec test_vec{nullptr, nullptr, nullptr};
            int rt_a = 1, rt_b = 2;
            require(dolly::reshade_compat_register_for_test(&test_lock, &test_vec, &rt_a) == 2 &&
                        test_vec.first != nullptr && test_vec.last == test_vec.first + 1 &&
                        test_vec.end == test_vec.first + 1 && test_vec.first[0] == &rt_a,
                    "Compat register did not populate empty g_runtimes");
            dolly::reshade_compat_unregister_for_test(&rt_a);
            require(test_vec.first == nullptr && test_vec.last == nullptr &&
                        test_vec.end == nullptr,
                    "Compat unregister did not reset g_runtimes cleanly");
            // Re-register after release (resize/reload cycle) + external reallocation path.
            require(dolly::reshade_compat_register_for_test(&test_lock, &test_vec, &rt_a) == 2,
                    "Compat re-register after unregister failed");
            void** old_slot = test_vec.first;
            void* reallocated[2] = {&rt_b, &rt_a};
            test_vec.first = reallocated;
            test_vec.last = reallocated + 2;
            test_vec.end = reallocated + 2;
            dolly::reshade_compat_unregister_for_test(&rt_a);
            HeapFree(GetProcessHeap(), 0, old_slot);
            require(test_vec.first == reallocated && test_vec.last == reallocated + 1 &&
                        test_vec.first[0] == &rt_b,
                    "Compat unregister left dangling runtime in reallocated g_runtimes");
            // Already-registered (upstream 5810f2f2) returns AlreadyRegistered (1) untouched.
            require(dolly::reshade_compat_register_for_test(&test_lock, &test_vec, &rt_b) == 1 &&
                        test_vec.first == reallocated && test_vec.last == reallocated + 1,
                    "Compat register mutated already-registered g_runtimes");
            // Foreign non-empty vector and unaligned bogus pointers fail closed (Unresolved == 3).
            require(dolly::reshade_compat_register_for_test(&test_lock, &test_vec, &rt_a) == 3,
                    "Compat register did not fail closed on foreign non-empty g_runtimes");
            TestVec bogus_vec{reinterpret_cast<void**>(std::uintptr_t(0x1)),
                              reinterpret_cast<void**>(std::uintptr_t(0x9)),
                              reinterpret_cast<void**>(std::uintptr_t(0x9))};
            require(dolly::reshade_compat_register_for_test(&test_lock, &bogus_vec, &rt_a) == 3,
                    "Compat register did not fail closed on unaligned/invalid vector pointers");
        }
        const auto instance = GetModuleHandleW(nullptr);
        WNDCLASSW wc{};
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = instance;
        wc.lpszClassName = L"Dolly.Overlay.Smoke";
        require(RegisterClassW(&wc) != 0, "Could not register synthetic window");
        // Keep the synthetic DX11 smoke window off-screen by default so automated
        // test runs never flash a window on the desktop (set DOLLY_UI_TEST_SHOW=1 to view).
        const bool show_window = GetEnvironmentVariableA("DOLLY_UI_TEST_SHOW", nullptr, 0) != 0;
        RECT r{0, 0, LONG(render_width), LONG(render_height)};
        AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
        HWND window = CreateWindowExW(
            WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName, L"Dolly graphics smoke",
            WS_OVERLAPPEDWINDOW, show_window ? 32 : -32000, show_window ? 32 : -32000,
            r.right - r.left, r.bottom - r.top, nullptr, nullptr, instance, nullptr);
        require(window != nullptr, "Could not create synthetic window");
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        const auto before_proc = GetWindowLongPtrW(window, GWLP_WNDPROC);
        DXGI_SWAP_CHAIN_DESC desc{};
        desc.BufferCount = 1;
        desc.BufferDesc.Width = render_width;
        desc.BufferDesc.Height = render_height;
        desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        desc.OutputWindow = window;
        desc.SampleDesc.Count = 1;
        desc.Windowed = TRUE;
        desc.SwapEffect = DXGI_SWAP_EFFECT_SEQUENTIAL;
        IDXGISwapChain* chain = nullptr;
        ID3D11Device* device = nullptr;
        ID3D11DeviceContext* context = nullptr;
        const D3D_FEATURE_LEVEL feature = D3D_FEATURE_LEVEL_11_0;
        require(SUCCEEDED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0,
                                                        &feature, 1, D3D11_SDK_VERSION, &desc,
                                                        &chain, &device, nullptr, &context)),
                "WARP DX11 device creation failed");
        // The scene depth hand-off runs on the Present thread; it writes no file.
        {
            wchar_t temp[MAX_PATH]{};
            require(GetTempPathW(MAX_PATH, temp) != 0, "Temp path unavailable");
            const std::wstring log = std::wstring(temp) + L"dolly_depth_debug.log";
            WIN32_FILE_ATTRIBUTE_DATA before{}, after{};
            const bool existed =
                GetFileAttributesExW(log.c_str(), GetFileExInfoStandard, &before) != 0;
            D3D11_TEXTURE2D_DESC depth_desc{};
            depth_desc.Width = depth_desc.Height = 4;
            depth_desc.MipLevels = depth_desc.ArraySize = 1;
            depth_desc.Format = DXGI_FORMAT_R24G8_TYPELESS;
            depth_desc.SampleDesc.Count = 1;
            depth_desc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
            ID3D11Texture2D* depth_texture = nullptr;
            require(SUCCEEDED(device->CreateTexture2D(&depth_desc, nullptr, &depth_texture)),
                    "Could not create a synthetic scene depth texture");
            dolly::reshade_set_scene_depth(depth_texture);
            dolly::reshade_set_scene_depth(nullptr);
            depth_texture->Release();
            const bool exists =
                GetFileAttributesExW(log.c_str(), GetFileExInfoStandard, &after) != 0;
            require(exists == existed &&
                        (!exists || (before.nFileSizeLow == after.nFileSizeLow &&
                                     before.nFileSizeHigh == after.nFileSizeHigh)),
                    "Scene depth hand-off wrote a diagnostic file");
        }
        // Optional graphics diagnostics must stay inside their unused block and
        // fail closed on an unrecognized renderer, without changing camera state.
        std::vector<unsigned char> diagnostic_memory(dolly::kMappingBytes, 0xa5);
        for (const auto& profile : dolly::kRendererDiagnosticLayouts) {
            require(dolly::renderer_diagnostic_layout(profile.hash, profile.image_size,
                                                      profile.timestamp) == &profile,
                    "Reviewed renderer diagnostic layout did not resolve");
            require(!dolly::renderer_diagnostic_layout(profile.hash, profile.image_size + 1,
                                                       profile.timestamp) &&
                        !dolly::renderer_diagnostic_layout(profile.hash, profile.image_size,
                                                           profile.timestamp + 1) &&
                        !dolly::renderer_diagnostic_layout("unknown", profile.image_size,
                                                           profile.timestamp),
                    "Renderer diagnostic layout accepted changed identity metadata");
        }
        dolly::renderer_diagnostics_probe(0, "");
        dolly::renderer_diagnostics_tick(diagnostic_memory.data());
        dolly::RendererDiagnostics diagnostic{};
        std::memcpy(&diagnostic, diagnostic_memory.data() + dolly::kRendererDiagnosticsOffset,
                    sizeof(diagnostic));
        require(std::memcmp(diagnostic.magic, "DLYGFX01", 8) == 0 &&
                    diagnostic.abi == dolly::kRendererDiagnosticsAbi && !(diagnostic.sequence & 1),
                "Optional renderer diagnostic header is invalid");
        require(diagnostic.state == std::uint32_t(dolly::RendererProbeState::Waiting),
                "Missing renderer should leave the optional probe waiting");
        for (std::size_t i = 0; i < diagnostic_memory.size(); ++i)
            if (i < dolly::kRendererDiagnosticsOffset ||
                i >= dolly::kRendererDiagnosticsOffset + sizeof(diagnostic))
                require(diagnostic_memory[i] == 0xa5,
                        "Graphics diagnostics overwrote camera/editor mapping data");
        dolly::renderer_diagnostics_probe(
            reinterpret_cast<std::uintptr_t>(GetModuleHandleW(L"kernel32.dll")), "unknown");
        Sleep(1050); // one bounded sample interval; the probe never polls per frame
        dolly::renderer_diagnostics_tick(diagnostic_memory.data());
        std::memcpy(&diagnostic, diagnostic_memory.data() + dolly::kRendererDiagnosticsOffset,
                    sizeof(diagnostic));
        require(diagnostic.state == std::uint32_t(dolly::RendererProbeState::Unsupported) &&
                    diagnostic.sample == 2,
                "Unrecognized module must not permit private renderer reads");
        require(MH_Initialize() == MH_OK, "MinHook initialization failed");
        require(dolly::install_overlay_hooks(), "DXGI public-method hook installation failed");
        snapshot.enabled = true;
        snapshot.focused = true;
        snapshot.ready = true;
        snapshot.paused = true;
        snapshot.manual_active = true;
        snapshot.horizontal_fov = 90;
        snapshot.view_width = 800;
        snapshot.view_height = 600;
        snapshot.pose = {0, 0, 0, 0, 0, 0, 4.0 / 3.0};
        SyntheticViewer viewer;
        snapshot.owner = dolly::EditorOwner::Panel;
        snapshot.camera_count = 2;
        snapshot.view_width = render_width;
        snapshot.view_height = render_height;
        snapshot.pose = {0, 0, 0, 0, 0, 0, double(render_width) / double(render_height)};
        snapshot.duration = 3;
        std::snprintf(snapshot.shot_name, sizeof(snapshot.shot_name), "Synthetic editor smoke");
        ID3D11Texture2D* backbuffer = nullptr;
        ID3D11RenderTargetView* target = nullptr;
        require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                           reinterpret_cast<void**>(&backbuffer))),
                "Backbuffer unavailable");
        require(SUCCEEDED(device->CreateRenderTargetView(backbuffer, nullptr, &target)),
                "Render target creation failed");
        const FLOAT clear[4] = {.04f, .08f, .95f, 1};
        D3D11_VIEWPORT original_viewport{7, 9, 113, 127, .1f, .8f};
        for (int i = 0; i < 3; ++i) {
            MSG message{};
            while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&message);
                DispatchMessageW(&message);
            }
            context->ClearRenderTargetView(target, clear);
            context->OMSetRenderTargets(1, &target, nullptr);
            context->RSSetViewports(1, &original_viewport);
            require(SUCCEEDED(chain->Present(0, 0)), "Synthetic Present failed");
        }
        if (rail_hook) {
            ImGui::SetCurrentContext(screenshot_context);
            require(ImGui::FindWindowByName("##lite-timeline") && ImGui::FindWindowByName("##kara-bar-tab"),
                "Real rail hook lost transport card or tab");
            require(!dolly::overlay_close_drawers_on_escape(), "Closed rail consumed Escape");
            auto* tab = ImGui::FindWindowByName("##rail-tab2");
            require(tab != nullptr, "Real rail tab missing");
            screenshot_context->NavNextActivateId = tab->GetID("##rail-button");
            for (int n = 0; n < 3; ++n) require(SUCCEEDED(chain->Present(0, 0)), "Rail activation Present failed");
            require(dolly::overlay_close_drawers_on_escape(), "First Escape did not close real rail drawer");
            require(SUCCEEDED(chain->Present(0, 0)), "Rail Escape Present failed");
            require(!dolly::overlay_close_drawers_on_escape(), "Second Escape must reach the editor's flight action");
            auto* drawer = ImGui::FindWindowByName("##rail-drawer");
            require(!drawer || !drawer->Active, "Escape left a live rail drawer");
            snapshot.owner = dolly::EditorOwner::Flight;
            require(SUCCEEDED(chain->Present(0, 0)), "Rail flight Present failed");
            require(!ImGui::FindWindowByName("##lite-timeline")->Active &&
                    !ImGui::FindWindowByName("##kara-bar-tab")->Active,
                    "Flight failed to hide the rail");
            dolly::shutdown_overlay();
            target->Release(); backbuffer->Release(); context->Release(); device->Release(); chain->Release();
            DestroyWindow(window); UnregisterClassW(wc.lpszClassName, instance);
            std::puts("Real WARP rail hook: embedded assets, first/second Escape and flight ownership passed.");
            return 0;
        }
        ID3D11RenderTargetView* after_target = nullptr;
        context->OMGetRenderTargets(1, &after_target, nullptr);
        require(after_target == target, "Overlay did not restore the game's output target");
        if (after_target) after_target->Release();
        D3D11_VIEWPORT after_viewport{};
        UINT count = 1;
        context->RSGetViewports(&count, &after_viewport);
        require(count == 1 && std::memcmp(&after_viewport, &original_viewport, sizeof(after_viewport)) == 0,
                "Overlay did not restore the game's viewport");
        D3D11_TEXTURE2D_DESC texture{};
        backbuffer->GetDesc(&texture);
        texture.Usage = D3D11_USAGE_STAGING;
        texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        texture.BindFlags = 0;
        texture.MiscFlags = 0;
        ID3D11Texture2D* staging = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&texture, nullptr, &staging)), "Readback texture creation failed");
        context->CopyResource(staging, backbuffer);
        D3D11_MAPPED_SUBRESOURCE pixels{};
        require(SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &pixels)), "Rendered panel readback failed");
        ImGui::SetCurrentContext(screenshot_context);
        const auto* rendered_dock = ImGui::FindWindowByName("##lite-timeline");
        require(rendered_dock != nullptr, "Live Kara transport dock missing");
        const ImVec2 fb_scale = ImGui::GetIO().DisplayFramebufferScale;
        const float sx = fb_scale.x > 0.f ? fb_scale.x : 1.f;
        const float sy = fb_scale.y > 0.f ? fb_scale.y : 1.f;
        const unsigned sample_x =
            unsigned(std::max(0.f, (rendered_dock->Pos.x + rendered_dock->Size.x * .5f) * sx));
        const unsigned sample_y =
            unsigned(std::max(0.f, (rendered_dock->Pos.y + rendered_dock->Size.y * .5f) * sy));
        const auto* sample = static_cast<const unsigned char*>(pixels.pData) +
            std::min(sample_y, texture.Height - 1) * pixels.RowPitch +
            std::min(sample_x, texture.Width - 1) * 4;
        const bool drawn = sample[2] < 180;
        context->Unmap(staging, 0);
        staging->Release();
        require(drawn, "Present ran but the live Kara overlay did not change the backbuffer");
        ui_storage_regressions();
        retry_backoff_regressions();
        shader_notice_regressions(1.f);
        shader_notice_regressions(1.5f);
        camera_pip_kit_scope_regressions();
        preview_runtime_regressions(viewer);
        check_guide_visibility(chain, device, context, target, backbuffer);
        stress_game_buffer_lifetimes(chain, device, context, target);
        viewer.check_lifecycle();
        // F9 gives Deadlock its own mouse capture for hero/replay UI interaction.
        // A hidden ImGui backend used to receive every mouse-up and ReleaseCapture
        // even when Dolly did not own the click. Do not touch that capture.
        SetCapture(window);
        require(GetCapture() == window, "Could not establish game mouse capture");
        snapshot.owner = dolly::EditorOwner::GameUI;
        SendMessageW(window, WM_LBUTTONUP, 0, 0);
        require(GetCapture() == window, "Hidden overlay released the game's mouse capture");
        require(SUCCEEDED(chain->Present(0, 0)), "Hidden-overlay Present failed");
        require(GetCapture() == window, "Hidden-overlay Present changed game mouse capture");
        snapshot.owner = dolly::EditorOwner::Panel;
        SendMessageW(window, WM_LBUTTONDOWN, MK_LBUTTON, MAKELPARAM(30, 30));
        require(SUCCEEDED(chain->Present(0, 0)), "Panel Present for legacy mouse-down failed");
        require(observed_mouse_down[0], "Legacy mouse-down did not reach the panel");
        SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(30, 30));
        require(GetCapture() == window, "Panel input changed an existing game mouse capture");
        require(SUCCEEDED(chain->Present(0, 0)), "Panel Present after UI handoff failed");
        require(!observed_mouse_down[0], "Legacy mouse-up did not reach the panel");
        require(GetCapture() == window, "Panel Present changed game mouse capture");
        dolly::overlay_raw_mouse_button(0, true);
        require(SUCCEEDED(chain->Present(0, 0)) && observed_mouse_down[0],
                "Raw-only mouse-down did not reach the panel");
        dolly::overlay_raw_mouse_button(0, false);
        require(SUCCEEDED(chain->Present(0, 0)) && !observed_mouse_down[0],
                "Raw-only mouse-up did not reach the panel");
        require(GetCapture() == window, "Raw-only input changed game mouse capture");
        // Alt+Tab: W / S / Alt held in the panel are released on every focus
        // loss message, the regain resets once (a W pressed between the
        // regain messages stays down), and a lost regain never leaves ImGui
        // believing the app is unfocused (which wiped keys every frame).
        {
            SendMessageW(window, WM_KEYDOWN, 'W', 0);
            SendMessageW(window, WM_KEYDOWN, 'S', 0);
            SendMessageW(window, WM_SYSKEYDOWN, VK_MENU, LPARAM(1) << 29);
            require(SUCCEEDED(chain->Present(0, 0)), "Alt+Tab hold Present failed");
            require(observed_key_w && observed_key_s && observed_left_alt,
                    "Alt+Tab fixture keys did not reach the panel");
            SendMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
            SendMessageW(window, WM_ACTIVATEAPP, FALSE, 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Alt+Tab loss Present failed");
            require(!observed_key_w && !observed_key_s && !observed_left_alt,
                    "W / S / Alt stuck in the panel across Alt+Tab focus loss");
            // DefWindowProc's WA_ACTIVATE handling re-focuses the window
            // itself; the W press follows it, ahead of the last WM_SETFOCUS.
            SendMessageW(window, WM_ACTIVATEAPP, TRUE, 0);
            SendMessageW(window, WM_ACTIVATE, WA_ACTIVE, 0);
            SendMessageW(window, WM_KEYDOWN, 'W', 0);
            SendMessageW(window, WM_SETFOCUS, 0, 0);
            for (int n = 0; n < 3; ++n)
                require(SUCCEEDED(chain->Present(0, 0)), "Alt+Tab regain Present failed");
            require(!observed_focus_lost, "ImGui stayed unfocused after Alt+Tab regain");
            require(!observed_left_alt, "Alt stuck in the panel after Alt+Tab regain");
            require(observed_key_w, "W pressed right after Alt+Tab was dropped by a repeated focus reset");
            SendMessageW(window, WM_KEYUP, 'W', 0);
            require(SUCCEEDED(chain->Present(0, 0)) && !observed_key_w,
                    "W release after Alt+Tab did not reach the panel");
            // A lost regain (only the loss reached ImGui).
            SendMessageW(window, WM_KILLFOCUS, 0, 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Lost-regain Present failed");
            SendMessageW(window, WM_KEYDOWN, 'S', 0);
            for (int n = 0; n < 3; ++n)
                require(SUCCEEDED(chain->Present(0, 0)), "Lost-regain heal Present failed");
            require(!observed_focus_lost && observed_key_s,
                    "A lost focus-regain message left the panel ignoring keys");
            SendMessageW(window, WM_KEYUP, 'S', 0);
            SendMessageW(window, WM_KEYUP, VK_MENU, 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Alt+Tab cleanup Present failed");
            // A real Alt+Tab moves the foreground first: focused() (and with it
            // editor_panel_visible()) is already false when WM_ACTIVATE
            // (WA_INACTIVE), WM_ACTIVATEAPP(0) and WM_KILLFOCUS arrive. The
            // loss must still reach ImGui and release the held keys.
            SendMessageW(window, WM_KEYDOWN, 'W', 0);
            SendMessageW(window, WM_SYSKEYDOWN, VK_MENU, LPARAM(1) << 29);
            require(SUCCEEDED(chain->Present(0, 0)) && observed_key_w && observed_left_alt,
                    "Foreground-first fixture keys did not reach the panel");
            dolly::editor_foreground_stub = false;
            SendMessageW(window, WM_ACTIVATE, WA_INACTIVE, 0);
            SendMessageW(window, WM_ACTIVATEAPP, FALSE, 0);
            SendMessageW(window, WM_KILLFOCUS, 0, 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Foreground-first loss Present failed");
            // Back (the regain message itself lost): the healed panel shows
            // nothing still held from before the switch.
            dolly::editor_foreground_stub = true;
            for (int n = 0; n < 3; ++n)
                require(SUCCEEDED(chain->Present(0, 0)), "Foreground-first heal Present failed");
            require(!observed_key_w && !observed_left_alt && !observed_focus_lost,
                    "A focus loss dispatched after the foreground moved left W / Alt stuck");
            // Minimizing sends WM_ACTIVATE with WA_ACTIVE / WA_CLICKACTIVE in
            // the low word and a non-zero high word: that is a loss too.
            SendMessageW(window, WM_KEYDOWN, 'S', 0);
            require(SUCCEEDED(chain->Present(0, 0)) && observed_key_s,
                    "Minimize fixture key did not reach the panel");
            SendMessageW(window, WM_ACTIVATE, MAKEWPARAM(WA_ACTIVE, TRUE), 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Minimized WM_ACTIVATE Present failed");
            require(!observed_key_s, "A minimized WM_ACTIVATE did not release S");
            SendMessageW(window, WM_SETFOCUS, 0, 0);
            for (int n = 0; n < 3; ++n)
                require(SUCCEEDED(chain->Present(0, 0)), "Minimize regain Present failed");
            require(!observed_focus_lost, "ImGui stayed unfocused after the minimize regain");
            SendMessageW(window, WM_KEYUP, 'W', 0);
            SendMessageW(window, WM_KEYUP, 'S', 0);
            SendMessageW(window, WM_KEYUP, VK_MENU, 0);
            require(SUCCEEDED(chain->Present(0, 0)), "Foreground-first cleanup Present failed");
        }
        require(present_keeps_os_cursor, "Present is allowed to change the OS mouse cursor");
        ReleaseCapture();
        // Exercise the real transparent picker canvas, not merely the pure
        // selection helpers. The original implementation drew circles but
        // provided no ImGui surface that could own a scene click.
        {
            auto catalog = std::make_shared<dolly::PickerCatalog>();
            catalog->sequence = 42;
            catalog->total = 4;
            catalog->portrait.width = catalog->portrait.height = 2;
            catalog->portrait.bgra = {11, 22, 33, 255, 11, 22, 33, 255,
                                      11, 22, 33, 255, 11, 22, 33, 255};
            dolly::PickerSample sample{};
            sample.count = 4;
            const char* names[] = {"head", "pelvis", "hand_R", "ankle_L"};
            for (unsigned i = 0; i < 4; ++i) {
                dolly::PickerBone bone{};
                bone.source_index = i;
                std::strcpy(bone.name, names[i]);
                catalog->bones.push_back(bone);
                sample.transforms[i][2] = 90 - 25 * float(i);
            }
            sample.transforms[2][1] = -35;
            dolly::picker_publish(catalog);
            auto pose = snapshot.pose;
            snapshot.bone_picker = true;
            auto sample_picker = [&] {
                dolly::picker_camera(
                    catalog->sequence, 10, true, true, pose, 90, {},
                    [](void* p, dolly::PickerSample& out, const char*&) noexcept {
                        out = *static_cast<dolly::PickerSample*>(p);
                        return true;
                    },
                    &sample);
            };
            auto render_picker = [&] {
                sample_picker();
                require(SUCCEEDED(chain->Present(0, 0)), "Picker Present failed");
            };
            render_picker();
            render_picker();
            // The UI borrows the renderer's portrait; validate the actual GPU
            // pixels and request-change clearing, not an implementation mock.
            auto portrait_view = [&]() -> ID3D11ShaderResourceView* {
                auto* picker = ImGui::FindWindowByName("Bone Picker");
                require(picker != nullptr, "Picker panel missing");
                for (const auto& command : picker->DrawList->CmdBuffer)
                    if (command.GetTexID() && command.GetTexID() != ImGui::GetIO().Fonts->TexID)
                        return reinterpret_cast<ID3D11ShaderResourceView*>(command.GetTexID());
                return nullptr;
            };
            auto check_portrait = [&](unsigned char expected_blue) {
                auto* view = portrait_view();
                require(view != nullptr, "Portrait image missing from picker draw data");
                ID3D11Resource* resource = nullptr;
                view->GetResource(&resource);
                ID3D11Texture2D* image = nullptr;
                require(SUCCEEDED(resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                                           reinterpret_cast<void**>(&image))),
                        "Portrait is not a texture");
                resource->Release();
                D3D11_TEXTURE2D_DESC description{};
                image->GetDesc(&description);
                require(description.Width == 2 && description.Height == 2 &&
                            description.Format == DXGI_FORMAT_B8G8R8A8_UNORM,
                        "Portrait texture dimensions/format changed");
                description.Usage = D3D11_USAGE_STAGING;
                description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                description.BindFlags = description.MiscFlags = 0;
                ID3D11Texture2D* readback = nullptr;
                require(SUCCEEDED(device->CreateTexture2D(&description, nullptr, &readback)),
                        "Portrait readback creation failed");
                context->CopyResource(readback, image);
                D3D11_MAPPED_SUBRESOURCE pixels{};
                require(SUCCEEDED(context->Map(readback, 0, D3D11_MAP_READ, 0, &pixels)),
                        "Portrait readback failed");
                const auto* pixel = static_cast<const unsigned char*>(pixels.pData);
                const bool matches = pixel[0] == expected_blue && pixel[1] == 22 &&
                                     pixel[2] == 33 && pixel[3] == 255;
                context->Unmap(readback, 0);
                readback->Release();
                image->Release();
                require(matches, "Picker displayed stale or altered portrait pixels");
            };
            check_portrait(11);
            // WARP Present + staging Map readback can exceed the 250 ms picker
            // freshness window under parallel CI load; refresh the synthetic sample
            // before querying the snapshot.
            sample_picker();
            dolly::PickerFrame frame{};
            require(dolly::picker_snapshot(frame) && frame.ready, "Synthetic picker not ready");
            ImGui::SetCurrentContext(screenshot_context);
            const auto size = ImGui::GetIO().DisplaySize;
            dolly::VisualizationView view{frame.view, frame.fov, size.x, size.y, 1};
            std::array<double, 3> point{};
            dolly::VisualizationPoint screen{};
            require(dolly::picker_position(frame.sample, catalog->bones[2], point) &&
                        dolly::project_visualization_point(view, point, screen),
                    "Synthetic hand not visible");
            auto mouse = [&](bool down) {
                ImGui::SetCurrentContext(screenshot_context);
                ImGui::GetIO().AddMousePosEvent(float(screen.x), float(screen.y));
                ImGui::GetIO().AddMouseButtonEvent(0, down);
                render_picker();
            };
            mouse(false);
            mouse(true);
            mouse(false);
            require(dolly::picker_snapshot(frame) && frame.selected == 2,
                    "Clicking the visible hand marker did not select its source bone");
            const auto before_orbit = frame.view;
            dolly::overlay_raw_mouse_button(2, true);
            render_picker();
            ImGui::GetIO().AddMousePosEvent(float(screen.x) + 100, float(screen.y) + 20);
            render_picker();
            render_picker();
            require(dolly::picker_snapshot(frame) && frame.view != before_orbit &&
                        frame.selected == 2,
                    "Middle drag must orbit the real canvas without selecting a new bone");
            dolly::overlay_raw_mouse_button(2, false);
            render_picker();
            render_picker();
            require(dolly::picker_snapshot(frame), "Read released orbit");
            const auto stopped_view = frame.view;
            ImGui::GetIO().AddMousePosEvent(float(screen.x) + 150, float(screen.y) + 25);
            render_picker();
            render_picker();
            require(dolly::picker_snapshot(frame) && frame.view == stopped_view,
                    "Mouse motion after release cannot orbit");
            view.pose = frame.view;
            require(dolly::project_visualization_point(view, point, screen),
                    "Hand visible after orbit");
            sample_picker();
            require(dolly::picker_select(42, 0),
                    "Select different bone before checking rotated hand");
            mouse(false);
            mouse(true);
            mouse(false);
            require(dolly::picker_snapshot(frame) && frame.selected == 2,
                    "Rotated marker hit target must follow the applied camera immediately");
            const auto before_panel_drag = frame.view;
            auto* picker_win = ImGui::FindWindowByName("Bone Picker");
            require(picker_win != nullptr, "Bone Picker panel missing before middle drag");
            ImGui::GetIO().AddMousePosEvent(picker_win->Pos.x + picker_win->Size.x * .5f,
                                            picker_win->Pos.y + picker_win->Size.y * .5f);
            render_picker();
            dolly::overlay_raw_mouse_button(2, true);
            render_picker();
            ImGui::GetIO().AddMousePosEvent(float(screen.x), float(screen.y));
            render_picker();
            render_picker();
            require(dolly::picker_snapshot(frame) && frame.view == before_panel_drag,
                    "Middle drag starting on the panel must not become a scene orbit");
            dolly::overlay_raw_mouse_button(2, false);
            render_picker();
            render_picker();
            dolly::overlay_raw_mouse_button(2, true);
            render_picker();
            ImGui::GetIO().AddFocusEvent(false);
            render_picker();
            ImGui::GetIO().AddFocusEvent(true);
            ImGui::GetIO().AddMousePosEvent(float(screen.x) + 50, float(screen.y));
            render_picker();
            render_picker();
            require(dolly::picker_snapshot(frame) && frame.view == before_panel_drag,
                    "Losing focus must cancel a held middle drag");
            dolly::picker_camera(42, 10, false, true, pose, 90, {}, nullptr, nullptr);
            // A new request without artwork must not retain the old hero image.
            catalog = std::make_shared<dolly::PickerCatalog>(*catalog);
            catalog->sequence = 43;
            catalog->portrait = {};
            dolly::picker_publish(catalog);
            render_picker();
            render_picker();
            require(portrait_view() == nullptr, "New empty portrait retained the previous image");
            catalog = std::make_shared<dolly::PickerCatalog>(*catalog);
            dolly::picker_camera(43, 10, false, true, pose, 90, {}, nullptr, nullptr);
            catalog->sequence = 44;
            catalog->portrait.width = catalog->portrait.height = 2;
            catalog->portrait.bgra = {99, 22, 33, 255, 99, 22, 33, 255,
                                      99, 22, 33, 255, 99, 22, 33, 255};
            dolly::picker_publish(catalog);
            render_picker();
            render_picker();
            check_portrait(99);
            std::puts("Picker portrait: GPU pixels and request-change clearing/replacement passed.");
            dolly::picker_camera(44, 10, false, true, pose, 90, {}, nullptr, nullptr);
            snapshot.bone_picker = false;
            require(SUCCEEDED(chain->Present(0, 0)), "Picker cleanup Present failed");
        }
        // Renderer pressure suspends media and skips the editor frame; the
        // overlay resumes on the same device once pressure clears.
        {
            const int frames = ImGui::GetFrameCount();
            dolly::overlay_set_renderer_pressure(true);
            require(SUCCEEDED(chain->Present(0, 0)) && SUCCEEDED(chain->Present(0, 0)),
                    "Renderer pressure Present failed");
            require(ImGui::GetFrameCount() == frames, "Renderer pressure still drew the editor");
            dolly::overlay_set_renderer_pressure(false);
            require(SUCCEEDED(chain->Present(0, 0)) && ImGui::GetFrameCount() > frames && available,
                    "The editor did not resume after renderer pressure cleared");
        }
        // Exercise the real Present capture across the editor-to-path handoff.
        // A valid session starts without focus (desktop export), then survives
        // loss of manual input, pose readiness and later focus changes.
        wchar_t temporary[MAX_PATH]{};
        require(GetTempPathW(MAX_PATH, temporary) != 0, "Video temporary directory unavailable");
        const auto movie = std::wstring(temporary) + L"DollyHandoff-" +
                           std::to_wstring(GetCurrentProcessId()) + L".mp4";
        require(GetFileAttributesW(movie.c_str()) == INVALID_FILE_ATTRIBUTES,
                "Handoff output already exists");
        const auto saved_snapshot = snapshot;
        snapshot.focused = false;
        require(dolly::video::start(movie.c_str(), 30, 2000000), "Handoff recording start failed");
        for (unsigned stage = 0; stage < 3; ++stage) {
            if (stage == 1) {
                snapshot.focused = true;
                snapshot.enabled = false;
                snapshot.ready = false;
            }
            if (stage == 2)
                snapshot.focused = false;
            const auto goal = dolly::video::status().frames_written + 3;
            const auto deadline = GetTickCount64() + 10000;
            while (dolly::video::status().frames_written < goal && GetTickCount64() < deadline) {
                dolly::media_worker_tick(L"Local\\DollyHandoffSmoke", true);
                const float color[] = {0.2f, 0.5f, 0.8f, 1.0f};
                context->ClearRenderTargetView(target, color);
                require(SUCCEEDED(chain->Present(0, 0)), "Handoff recording Present failed");
                const auto video = dolly::video::status();
                require(video.state == dolly::video::State::starting ||
                            video.state == dolly::video::State::recording,
                        "Camera handoff or focus change stopped the recorder");
                Sleep(10);
            }
            require(dolly::video::status().frames_written >= goal,
                    stage == 0 ? "Unfocused recording never received its first game frame"
                               : "Recording stopped producing frames during camera handoff");
        }
        dolly::media_worker_tick(nullptr, false);
        require(!dolly::media_session_active(), "Disconnected media session remained active");
        dolly::video::shutdown();
        require(dolly::video::status().state == dolly::video::State::completed,
                "Disconnect did not finalize the recording");
        DeleteFileW(movie.c_str());
        snapshot = saved_snapshot;
        context->OMSetRenderTargets(0, nullptr, nullptr);
        target->Release();
        backbuffer->Release();
        require(SUCCEEDED(chain->ResizeBuffers(1, 720, 480, DXGI_FORMAT_UNKNOWN, 0)),
                "Overlay retained a backbuffer reference across ResizeBuffers");
        require(SUCCEEDED(chain->Present(0, 0)) && available,
                "Overlay did not recover after resize");
        framebuffer_scale_probe = true;
        require(SUCCEEDED(chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                           reinterpret_cast<void**>(&backbuffer))),
                "Resized backbuffer unavailable");
        require(SUCCEEDED(device->CreateRenderTargetView(backbuffer, nullptr, &target)),
                "Resized render target unavailable");
        const float black[] = {0, 0, 0, 1};
        context->ClearRenderTargetView(target, black);
        require(SUCCEEDED(chain->Present(0, 0)), "Scaled panel Present failed");
        backbuffer->GetDesc(&texture);
        texture.Usage = D3D11_USAGE_STAGING;
        texture.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        texture.BindFlags = texture.MiscFlags = 0;
        staging = nullptr;
        require(SUCCEEDED(device->CreateTexture2D(&texture, nullptr, &staging)),
                "Scaled panel readback texture failed");
        context->CopyResource(staging, backbuffer);
        require(SUCCEEDED(context->Map(staging, 0, D3D11_MAP_READ, 0, &pixels)),
                "Scaled panel readback failed");
        const auto* inside = static_cast<const unsigned char*>(pixels.pData) +
                             UINT(texture.Height * .94f) * pixels.RowPitch +
                             UINT(texture.Width * .90f) * 4;
        const auto* clipped = static_cast<const unsigned char*>(pixels.pData) +
                              UINT(texture.Height * .94f) * pixels.RowPitch +
                              UINT(texture.Width * .96f) * 4;
        const bool fitted = inside[0] > 240 && inside[1] < 8 && inside[2] > 240;
        // Persistent transport can legitimately draw below the clipped probe.
        // Its magenta pixels must not escape the requested clip rectangle.
        const bool scissors = !(clipped[0] > 240 && clipped[1] < 8 && clipped[2] > 240);
        context->Unmap(staging, 0);
        staging->Release();
        target->Release();
        backbuffer->Release();
        framebuffer_scale_probe = false;
        require(fitted, "Client-sized panel was clipped by a smaller render buffer");
        require(scissors, "Panel clip rectangles did not scale with the render buffer");
        dolly::shutdown_overlay();
        require(!available && attached == nullptr, "Shutdown did not release editor ownership");
        require(GetWindowLongPtrW(window, GWLP_WNDPROC) == before_proc,
                "Shutdown did not restore the original window callback");
        context->Release();
        device->Release();
        chain->Release();
        DestroyWindow(window);
        UnregisterClassW(wc.lpszClassName, instance);
        std::puts(
            "DX11 WARP overlay: panel/guides, mapping lifecycle, state restoration, buffer retirement, resize and UI mouse ownership passed.");
        return 0;
    } catch (const std::exception& error) {
        dolly::shutdown_overlay();
        std::fprintf(stderr, "Overlay smoke failed: %s\n", error.what());
        return 1;
    }
}
