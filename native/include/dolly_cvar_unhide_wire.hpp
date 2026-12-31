#pragma once
// Shared-memory request/status blocks for built-in native cvar_unhide.
// Placed in the unused tail of the DLYCON01 page strictly after DLYPOVS1 so no
// existing shared-memory offset shifts.

#include "dolly_pov_smooth_wire.hpp"
#include "dolly_protocol.hpp"

#include <cstddef>
#include <cstdint>

namespace dolly::cvar_unhide_wire {

constexpr char kRequestMagic[8] = {'D', 'L', 'Y', 'U', 'N', 'H', 'R', '1'};
constexpr char kStatusMagic[8] = {'D', 'L', 'Y', 'U', 'N', 'H', 'D', '1'};
constexpr std::uint32_t kAbi = 1;

constexpr std::uint32_t kStatusFlagReady = 1u << 0;
constexpr std::uint32_t kStatusFlagDirectServer = 1u << 1;
constexpr std::uint32_t kStatusFlagLegacyUnlocker = 1u << 2;

constexpr std::size_t kRequestOffset = kEditorStageConstraintsOffset + 14592;
constexpr std::size_t kStatusOffset = kEditorStageConstraintsOffset + 14656;

#pragma pack(push, 1)
struct Request {
    char magic[8];
    std::uint32_t request_seq;
    std::uint32_t flags;
};

struct Status {
    char magic[8];
    std::uint32_t sequence;
    std::uint32_t abi;
    std::uint32_t flags;
    std::uint32_t ack_seq;
    std::uint32_t cvars_unhidden;
    std::uint32_t concommands_unhidden;
    std::uint32_t total_cvars;
    std::uint32_t total_concommands;
    std::uint32_t sweeps;
    std::uint32_t error;
};
#pragma pack(pop)

static_assert(sizeof(Request) == 16, "DLYUNHR1 request size");
static_assert(sizeof(Status) == 48, "DLYUNHD1 status size");
static_assert(kRequestOffset == 2328832, "DLYUNHR1 offset");
static_assert(kStatusOffset == 2328896, "DLYUNHD1 offset");
static_assert(kRequestOffset >= pov_smooth_wire::kOffset + sizeof(pov_smooth_wire::Wire),
              "DLYUNHR1 sits after DLYPOVS1");
static_assert(kStatusOffset >= kRequestOffset + sizeof(Request),
              "DLYUNHD1 sits after DLYUNHR1");
static_assert(kStatusOffset + sizeof(Status) <=
                  kEditorStageConstraintsOffset + kEditorStageConstraintsPageBytes,
              "DLYUNHD1 fits inside DLYCON01 page");

}  // namespace dolly::cvar_unhide_wire
