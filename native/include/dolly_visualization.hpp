#pragma once

#include "dolly_path.hpp"
#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>
#include <memory>

namespace dolly {

constexpr std::size_t kVisualizationMappingBytes = 2 * 1024 * 1024;
constexpr std::size_t kVisualizationHeaderBytes = 64;
constexpr std::size_t kVisualizationMaxSamples = 4096;
constexpr std::size_t kVisualizationMaxMarkers = 128;
constexpr std::uint32_t kVisualizationAbi = 6;
constexpr std::uint32_t kVisualizationFlagMaster = 4u;
constexpr std::uint32_t kVisualizationFlagMultiCam = 8u;
constexpr std::size_t kVisualizationMaxCameraTracks = 8;

// Header offsets match dolly.visualization_wire. The caller checks its
// seqlock, then passes precisely header + times + metadata + camera-path bytes.
// ABI3 adds full-shot authoring/source metadata and an opened-shot identity.
// ABI4 adds saved/effective XYZ slope modes/pairs and the Smooth-position flag.
// ABI5 (only a shot with camera cut strips) appends the cut-assembled camera
// path after the edited camera's: flag bit 2 marks it, the last header word
// holds its byte length.
// ABI6 (only a multi-camera shot whose other cameras have keys) appends a
// multi-camera tail instead: flag bit 3 marks it and the last header word
// holds the whole tail's byte length. The tail is a VisualizationMultiCamHeader,
// the master path (master_bytes, flag bit 2), then for every camera in
// camera_mask its key times (cam_key_counts[id] doubles), its key sources
// (cam_key_counts[id] bytes: 0 manual, 1 Attach) and its own compiled path
// (cam_bytes[id]). Single-camera shots keep ABI 4 / 5 bytes exactly.
#pragma pack(push, 1)
struct VisualizationHeader {
    char magic[8];
    std::uint32_t sequence, abi, enabled, selected_camera, camera_count;
    std::uint32_t path_bytes, sample_budget, marker_budget;
    std::uint32_t project_revision;
    std::uint64_t session_id;
    std::uint32_t key_metadata_bytes, flags, reserved;
};
#pragma pack(pop)
static_assert(sizeof(VisualizationHeader) == kVisualizationHeaderBytes, "Viewer header layout");
#pragma pack(push, 1)
struct VisualizationMultiCamHeader {
    std::uint32_t master_bytes;      // 0 without cut strips (matches flag bit 2)
    std::uint32_t active_cam_id;     // the edited camera (its path is the main path)
    std::uint32_t camera_mask;       // cameras with a compiled path below (never the active one)
    std::uint32_t reserved;          // 0
    std::uint32_t cam_bytes[8];      // each camera's path bytes (0 when absent / active)
    std::uint32_t cam_key_counts[8]; // authored keys per camera (the active one's too)
};
#pragma pack(pop)
static_assert(sizeof(VisualizationMultiCamHeader) == 80, "ABI 6 multicam header");

// Validates a DLYVIS01 header (ABI 1..kVisualizationAbi) and computes the total
// packet size in bytes (including ABI 5's trailing master camera path).
bool visualization_header_packet_bytes(const VisualizationHeader& header,
                                       std::size_t& bytes) noexcept;

struct VisualizationCamera {
    CameraPose pose{};
    double time = 0;
    std::uint32_t index = 0;
    CameraPose authored_pose{};
    std::uint32_t source = 0;
    // The key's outgoing segment ease word (dolly_path.hpp kCameraEase*; 0
    // when the shot's interpolation applies).
    std::uint32_t ease = 0;
    struct Tangent { std::uint32_t mode = 0; double incoming = 0, outgoing = 0; };
    std::array<Tangent, 3> tangents{};
};

class VisualizationPath {
public:
    // Parse/sample only on the worker. Failed loads preserve the prior object.
    // Publish successful objects immutably; the draw callback never resamples.
    bool load(const void* data, std::size_t bytes, std::string& error);
    bool enabled() const noexcept { return enabled_; }
    std::uint32_t selected_camera() const noexcept { return selected_camera_; }
    std::size_t camera_count() const noexcept { return camera_count_; }
    std::uint32_t project_revision() const noexcept { return project_revision_; }
    std::uint64_t session_id() const noexcept { return session_id_; }
    bool unwrapped_rotation() const noexcept { return unwrapped_rotation_; }
    bool smooth_position() const noexcept { return smooth_position_; }
    // Evaluate the exact compiled camera path retained from load(). Zero keys
    // fail; one key returns that pose; two or more keys clamp time to the
    // authored [first, last] key range. The result is always finite with a
    // supported aspect/framing channel. Lock-free and allocation-free.
    bool evaluate_pose(double time, CameraPose& out,
                       double* lens_scale = nullptr) const noexcept;
    // Camera cut strips: the cut-assembled camera (every camera, switching
    // instantly at each cut), evaluated like evaluate_pose. False without it.
    bool has_master() const noexcept { return has_master_; }
    bool evaluate_master(double time, CameraPose& out,
                         double* lens_scale = nullptr) const noexcept;
    // evaluate_master when present (and `solo` is off), else evaluate_pose.
    bool evaluate_playback(double time, CameraPose& out, double* lens_scale = nullptr,
                           bool solo = false) const noexcept {
        return has_master_ && !solo ? evaluate_master(time, out, lens_scale)
                                    : evaluate_pose(time, out, lens_scale);
    }
    // ABI 6: another camera (Cam A..H) of a multi-camera shot, evaluated like
    // evaluate_pose (clamped to its own key range). The edited camera is
    // evaluate_pose; has_camera_track is false for it and for keyless cameras.
    bool has_camera_track(std::uint32_t cam_id) const noexcept {
        return cam_id < kVisualizationMaxCameraTracks && (track_mask_ >> cam_id & 1u);
    }
    bool evaluate_camera_track(std::uint32_t cam_id, double time, CameraPose& out,
                               double* lens_scale = nullptr) const noexcept;
    // That camera's authored key times (empty when it has no track).
    const std::vector<double>& camera_track_key_times(std::uint32_t cam_id) const noexcept;
    // That camera's per-key source (0 manual, 1 Attach), parallel to its key
    // times (empty when it has no track).
    const std::vector<std::uint32_t>& camera_track_key_sources(std::uint32_t cam_id) const noexcept;
    // The edited camera's id (ABI 6; 0 for an older or single-camera packet).
    std::uint32_t active_camera_id() const noexcept { return active_camera_id_; }
    bool multicam() const noexcept { return track_mask_ != 0; }
    const std::vector<CameraPose>& points() const noexcept { return points_; }
    const std::vector<double>& point_times() const noexcept { return point_times_; }
    // Every authored key, independent of the world-guide marker budget.
    const std::vector<VisualizationCamera>& graph_keys() const noexcept { return graph_keys_; }
    const std::vector<VisualizationCamera>& cameras() const noexcept { return cameras_; }
    const std::vector<std::uint8_t>& breaks() const noexcept { return breaks_; }
    const std::vector<std::uint8_t>& channel_breaks() const noexcept { return channel_breaks_; }
    // Entry i marks a discontinuity between points i-1 and i for that channel.
    bool channel_breaks(std::size_t i, unsigned channel) const noexcept {
        return i < channel_breaks_.size() && channel < 7 && (channel_breaks_[i] & (1u << channel));
    }

private:
    bool enabled_ = false;
    std::uint32_t selected_camera_ = 0;
    std::size_t camera_count_ = 0;
    std::uint32_t project_revision_ = 0;
    std::uint64_t session_id_ = 0;
    bool unwrapped_rotation_ = false;
    bool smooth_position_ = false;
    std::vector<CameraPose> points_;
    std::vector<double> point_times_;
    std::vector<VisualizationCamera> graph_keys_;
    std::vector<std::uint8_t> breaks_;
    std::vector<std::uint8_t> channel_breaks_;
    std::vector<VisualizationCamera> cameras_;
    NativePath path_;
    NativePath master_;
    bool has_master_ = false;
    std::array<NativePath, kVisualizationMaxCameraTracks> tracks_{};
    std::array<std::vector<double>, kVisualizationMaxCameraTracks> track_times_{};
    std::array<std::vector<std::uint32_t>, kVisualizationMaxCameraTracks> track_sources_{};
    std::uint32_t track_mask_ = 0;
    std::uint32_t active_camera_id_ = 0;
};

// Full-shot graph actions use viewer metadata rather than weakening the
// separate 32-row camera-list page validation.
bool valid_visualization_curve_action(const VisualizationPath& path, double index,
                                      const CameraPose& request, bool select) noexcept;
// value packs index*12 + XYZ-axis*4 + Auto/Flat/Linked/Broken. The seven
// request fields retain revision, atomic slope pair, key time and session.
bool valid_visualization_tangent_action(const VisualizationPath& path, double value,
                                        const CameraPose& request) noexcept;
// SetCameraEase: value is the key index (any key with an outgoing segment);
// the request is a curve request (revision, 0, ease word, key time, session)
// whose word is valid_camera_ease_word.
bool valid_visualization_ease_action(const VisualizationPath& path, double value,
                                     const CameraPose& request) noexcept;

constexpr std::size_t kVisualizationPreviewHeaderBytes = 64;
struct VisualizationPreview {
    std::uint32_t source = 0, token = 0, revision = 0, index = 0, channel = 0;
    std::uint64_t session = 0, received_ms = 0;
    double time = 0;
    std::shared_ptr<const VisualizationPath> path;
    std::shared_ptr<const VisualizationPath> base;
    // A separate render-only envelope; invalid drafts never replace the
    // authoritative editor/path snapshot. A disabled envelope has no path.
    bool load(const void* data, std::size_t bytes, const VisualizationPath& committed,
              std::string& error);
};

struct VisualizationView {
    // Final applied Source pose and horizontal FOV from the verified main
    // view callback. pose[6] is the framing control; viewport dimensions
    // describe the rendered image containing the overlay.
    CameraPose pose{};
    double horizontal_fov = 0;
    double width = 0, height = 0;
    double near_plane = 1;
};
enum class VisualizationKind : std::uint32_t { Path = 0, Camera = 1, SelectedCamera = 2 };
struct VisualizationPoint {
    float x = 0, y = 0;
};
struct VisualizationLine {
    VisualizationPoint a{}, b{};
    VisualizationKind kind = VisualizationKind::Path;
};
struct VisualizationLabel {
    VisualizationPoint point{};
    std::uint32_t camera_index = 0;
    bool selected = false;
};
constexpr std::size_t kVisualizationMaxLines =
    kVisualizationMaxSamples - 1 + kVisualizationMaxMarkers * 8;
struct VisualizationGeometry {
    std::array<VisualizationLine, kVisualizationMaxLines> lines{};
    std::array<VisualizationLabel, kVisualizationMaxMarkers> labels{};
    std::size_t line_count = 0, label_count = 0;
};

// Pure projection into bounded caller-owned storage. No allocation, IPC,
// clocks, engine calls, or D3D work. Segments are clipped against the near
// plane and all four viewport planes. Guides intentionally have no occlusion.
bool project_visualization(const VisualizationPath& path, const VisualizationView& view,
                           VisualizationGeometry& out) noexcept;
bool project_visualization_point(const VisualizationView& view, const std::array<double, 3>& point,
                                 VisualizationPoint& out) noexcept;
bool project_visualization_line(const VisualizationView& view, const std::array<double, 3>& a,
                                const std::array<double, 3>& b, VisualizationPoint& screen_a,
                                VisualizationPoint& screen_b) noexcept;

// Free-cam view of the Anim camera: the lens the camera owner renders for an
// evaluated camera-path pose, as half-angle tangents of the visible frame.
// `lens_scale` is VisualizationPath::evaluate_pose's lens (tan of the vertical
// half angle, scaled by the framing aspect; 0 keeps the live lens), `framing`
// the pose's aspect channel, `fallback_horizontal_fov` the live view's lens,
// `view_aspect` the rendered image and `matte_aspect` an aspect matte (0 off)
// that crops the frame. False on any non-finite or degenerate input.
struct VisualizationFrustumLens {
    double tan_x = 0, tan_y = 0;
};
bool visualization_frustum_lens(double lens_scale, double framing, double fallback_horizontal_fov,
                                double view_aspect, double matte_aspect,
                                VisualizationFrustumLens& out) noexcept;
// World-space wireframe of a camera frustum `depth` units deep: the apex, the
// focal-plane corners (top-left, top-right, bottom-right, bottom-left, honouring
// roll) and the up-indicator triangle above the top edge.
struct VisualizationFrustumWorld {
    std::array<double, 3> apex{};
    std::array<std::array<double, 3>, 4> corners{};
    std::array<std::array<double, 3>, 3> up{};  // left base, apex, right base
};
bool visualization_frustum_world(const CameraPose& pose, const VisualizationFrustumLens& lens,
                                 double depth, VisualizationFrustumWorld& out) noexcept;
// Projected frustum: four apex edges, four focal-plane edges and the three up
// triangle edges, each clipped like every other guide; `tag` anchors the CAM
// label above the up triangle when that point is on screen.
constexpr std::size_t kVisualizationFrustumLines = 11;
struct VisualizationFrustum {
    std::array<VisualizationLine, kVisualizationFrustumLines> lines{};
    std::size_t line_count = 0;
    VisualizationPoint tag{};
    bool tag_visible = false;
};
bool project_visualization_frustum(const CameraPose& pose, const VisualizationFrustumLens& lens,
                                   double depth, const VisualizationView& view,
                                   VisualizationFrustum& out) noexcept;

} // namespace dolly
