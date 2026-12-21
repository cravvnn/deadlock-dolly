#pragma once
#include <cstdint>

struct ID3D11DeviceContext;

namespace dolly::classify {
// Optional per-draw observation used to design layer filters. The probe only
// reads device state; it never changes rendering. Counters and the top
// signature table are published through the renderer diagnostics block.
void probe(bool enabled) noexcept;
bool probing() noexcept;
void draw(ID3D11DeviceContext* context, unsigned method) noexcept;
void diagnostic(char* output, unsigned capacity) noexcept;
}
