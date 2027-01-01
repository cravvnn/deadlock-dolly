#pragma once
#include "dolly_depth_readback.hpp"
#include <memory>

struct ID3D11DepthStencilView;
struct ID3D11CommandList;

namespace dolly::depth {
struct SceneResources;
enum class SceneResult {
    ready,
    missing,
    cleared,
    ambiguous,
    incompatible_view,
    untracked_commands,
    failed
};
struct SceneFrame {
    SceneResult result = SceneResult::missing;
    std::shared_ptr<SceneResources> resources;
    std::uint32_t width = 0, height = 0;
    DepthViewportRect viewport{};
    DepthViewportRect calibration_viewport{};
    ID3D11Texture2D* depth_override = nullptr;
    ID3D11Texture2D* texture() const noexcept;
    std::size_t calibration(ProjectionBuffer* output, std::size_t capacity) const noexcept;
    DepthViewportRect view_viewport() const noexcept {
        return calibration_viewport.valid() ? calibration_viewport : viewport;
    }
};
class SceneTracker {
public:
    SceneTracker(ID3D11Device* device, std::uint32_t width, std::uint32_t height);
    ~SceneTracker();
    SceneTracker(const SceneTracker&) = delete;
    SceneTracker& operator=(const SceneTracker&) = delete;
    void draw(ID3D11DeviceContext* context) noexcept;
    void clear(ID3D11DeviceContext* context, ID3D11DepthStencilView* depth,
               unsigned flags) noexcept;
    void finish(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept;
    void execute(ID3D11DeviceContext* context, ID3D11CommandList* list) noexcept;
    SceneFrame consume(ID3D11DeviceContext* immediate) noexcept;

private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
// Hook code stays resident. Null disables observation without changing the
// game's graphics state. Call install only after the existing native gates.
bool install_scene_hooks(ID3D11Device* device, ID3D11DeviceContext* immediate) noexcept;
// Best-effort vendor MultiDraw indirect hooks (NVIDIA NvAPI and AMD AGS) used
// only while Cryptomatte recording captures static-world clusters. Installed on
// demand when Cryptomatte starts so normal editing, ReShade, and non-crypto
// passes never hook vendor MultiDraw or pay per-draw observation cost.
void install_crypto_multidraw_hooks() noexcept;
void set_scene_tracker(std::shared_ptr<SceneTracker> tracker) noexcept;
void set_white_clear(bool enabled) noexcept;

// Compact, single-line diagnostic for the last observation: draws seen, how
// many matched the reviewed scene target, hook installation state and the most
// recent rejected texture name. Diagnostic only; never changes behavior.
const char* scene_diagnostic() noexcept;
// Stable, counter-free status summary (result, failure reason, last event,
// hook state) suitable for deduplicated Present-path status text without
// per-frame counter churn.
const char* scene_status_reason() noexcept;
void scene_note_hooks(bool installed) noexcept;
void scene_note_buffer_upload() noexcept;

bool scene_target_name(const char* name, std::uint32_t width, std::uint32_t height) noexcept;
}
