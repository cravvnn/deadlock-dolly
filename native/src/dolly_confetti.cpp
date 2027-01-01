#include "dolly_confetti.hpp"
#include "dolly_stage_fx.hpp"

#include <Windows.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <mutex>
#include <vector>

namespace dolly::confetti {
namespace {

using Vec3 = Camera::Vec3;
using Angles = Camera::Angles;
constexpr float kPi = 3.14159265358979323846f;
constexpr double kRewindTolerance = 0.5;
struct Preset {
    const char* id;
    std::array<const char*, 6> persistent;
    std::array<const char*, 6> contact;
    std::size_t persistent_count;
    std::size_t contact_count;
    float close_depth, close_spread, close_emission, close_duration, close_size, close_drop;
    float far_depth, far_spread, far_emission, far_duration, far_size, far_drop;
};
constexpr std::array<Preset, kPresetCount> kPresets{{
    {"confetti",
     {"particles/deadlock_cine/confetti_red.vpcf", "particles/deadlock_cine/confetti_orange.vpcf",
      "particles/deadlock_cine/confetti_yellow.vpcf", "particles/deadlock_cine/confetti_green.vpcf",
      "particles/deadlock_cine/confetti_blue.vpcf", "particles/deadlock_cine/confetti_purple.vpcf"},
     {"particles/deadlock_cine/confetti_red_contact.vpcf",
      "particles/deadlock_cine/confetti_orange_contact.vpcf",
      "particles/deadlock_cine/confetti_yellow_contact.vpcf",
      "particles/deadlock_cine/confetti_green_contact.vpcf",
      "particles/deadlock_cine/confetti_blue_contact.vpcf",
      "particles/deadlock_cine/confetti_purple_contact.vpcf"},
     6,
     6,
     720.0f,
     600.0f,
     720.0f,
     8.0f,
     7.0f,
     0.4f,
     1200.0f,
     900.0f,
     600.0f,
     12.0f,
     5.0f,
     0.0f},
    {"snow_flakes",
     {"particles/deadlock_cine/snow_light.vpcf"},
     {"particles/deadlock_cine/snow_light_contact.vpcf"},
     1,
     1,
     720.0f,
     600.0f,
     480.0f,
     8.0f,
     6.0f,
     0.3f,
     1200.0f,
     900.0f,
     360.0f,
     12.0f,
     5.0f,
     0.0f},
    {"snow_long_fall",
     {"particles/deadlock_cine/snow_long_fall.vpcf"},
     {"particles/deadlock_cine/snow_long_fall_contact.vpcf"},
     1,
     1,
     720.0f,
     600.0f,
     260.0f,
     10.0f,
     6.0f,
     0.3f,
     1200.0f,
     900.0f,
     200.0f,
     14.0f,
     5.0f,
     0.0f},
    {"snow_heavy",
     {"particles/deadlock_cine/snow_heavy.vpcf"},
     {"particles/deadlock_cine/snow_heavy_contact.vpcf"},
     1,
     1,
     900.0f,
     750.0f,
     640.0f,
     10.0f,
     7.0f,
     0.3f,
     1400.0f,
     1000.0f,
     480.0f,
     14.0f,
     6.0f,
     0.0f},
    {"snow_machine",
     {"particles/deadlock_cine/snow_machine.vpcf"},
     {"particles/deadlock_cine/snow_machine_contact.vpcf"},
     1,
     1,
     600.0f,
     500.0f,
     360.0f,
     8.0f,
     5.0f,
     0.2f,
     1000.0f,
     800.0f,
     300.0f,
     10.0f,
     4.0f,
     0.0f},
    {"frozen_flakes",
     {"particles/deadlock_cine/frozen_flakes.vpcf"},
     {"particles/deadlock_cine/frozen_flakes_contact.vpcf"},
     1,
     1,
     600.0f,
     500.0f,
     260.0f,
     8.0f,
     5.0f,
     0.2f,
     1000.0f,
     800.0f,
     200.0f,
     10.0f,
     4.0f,
     0.0f},
    {"rain",
     {"particles/deadlock_cine/rain.vpcf"},
     {"particles/deadlock_cine/rain_contact.vpcf"},
     1,
     1,
     720.0f,
     600.0f,
     600.0f,
     8.0f,
     5.0f,
     0.35f,
     1200.0f,
     900.0f,
     500.0f,
     12.0f,
     4.0f,
     0.0f},
    {"frozen_classic",
     {"particles/deadlock_cine/frozen_classic.vpcf"},
     {"particles/deadlock_cine/frozen_classic_contact.vpcf"},
     1,
     1,
     600.0f,
     500.0f,
     260.0f,
     8.0f,
     5.0f,
     0.2f,
     1000.0f,
     800.0f,
     200.0f,
     10.0f,
     4.0f,
     0.0f},
}};

struct BuildOffsets {
    std::uintptr_t manager, create, control, transform, destroy, release;
    std::array<unsigned char, 8> manager_bytes;
    std::array<unsigned char, 16> release_bytes;
};
constexpr std::array<BuildOffsets, 76> kBuilds{{
    {0x1491620,
     0xb047f0,
     0xb3a4b0,
     0xb3a650,
     0xb054b0,
     0xb2baf0,
     {0x48, 0x8b, 0x05, 0xe9, 0x6b, 0xa5, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x23, 0x5b, 0x96, 0x00, 0x48, 0x85,
      0xc0}},
    {0x148cec0,
     0xb04830,
     0xb3a4f0,
     0xb3a690,
     0xb054f0,
     0xb2bb30,
     {0x48, 0x8b, 0x05, 0x59, 0x62, 0xa5, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x23, 0x5b, 0x96, 0x00, 0x48, 0x85,
      0xc0}},
    {0x1494580,
     0xb07340,
     0xb3d000,
     0xb3d1a0,
     0xb08000,
     0xb2e640,
     {0x48, 0x8b, 0x05, 0x09, 0x90, 0xa5, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x33, 0x5f, 0x96, 0x00, 0x48, 0x85,
      0xc0}},
    {0x14945c0,
     0xb07400,
     0xb3d0c0,
     0xb3d260,
     0xb080c0,
     0xb2e700,
     {0x48, 0x8b, 0x05, 0x19, 0x8f, 0xa5, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xb3, 0x5e, 0x96, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6712: reviewed complete API wrappers retain Dolly's argument ABI.
    // The game constructs its expanded create descriptor inside the wrapper.
    {0x1658dd0,
     0xbed040,
     0xc252e0,
     0xc25480,
     0xbed9a0,
     0xc16470,
     {0x48, 0x8b, 0x05, 0x41, 0xf8, 0xbc, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x29, 0xa4, 0x00, 0x48, 0x85,
      0xc0}},
    // Version 6722: same wrapper ABI, reviewed relocated calls/globals.
    {0x1658e50,
     0xbed0b0,
     0xc25350,
     0xc254f0,
     0xbeda10,
     0xc164e0,
     {0x48, 0x8b, 0x05, 0xc1, 0xf7, 0xbc, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0x29, 0xa4, 0x00, 0x48, 0x85,
      0xc0}},
    // Version6723: reviewed identical particle wrapper ABI.
    {0x16590e0,
     0xbed1b0,
     0xc25450,
     0xc255f0,
     0xbedb10,
     0xc165e0,
     {0x48, 0x8b, 0x05, 0x41, 0xf5, 0xbc, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xf3, 0x2a, 0xa4, 0x00, 0x48, 0x85,
      0xc0}},
    {0x165c0c0,
     0xbf02a0,
     0xc28540,
     0xc286e0,
     0xbf0c00,
     0xc196d0,
     {0x48, 0x8b, 0x05, 0xf1, 0xf7, 0xbc, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0x29, 0xa4, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6731: relocated particle wrappers only; normalized instructions
    // match the reviewed 6723/6730 versions and the shared ABI prefixes.
    {0x165d530,
     0xbf1320,
     0xc295c0,
     0xc29760,
     0xbf1c80,
     0xc1a750,
     {0x48, 0x8b, 0x05, 0xe1, 0x14, 0xbd, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xd3, 0x2d, 0xa4, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6739: relocated particle wrappers only; the reviewed signatures
    // match the shared ABI prefixes and the 6731 wrapper bodies.
    {0x1683130,
     0xbf3010,
     0xc2b2b0,
     0xc2b450,
     0xbf3970,
     0xc1c440,
     {0x48, 0x8b, 0x05, 0xc1, 0x73, 0xbe, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0x6c, 0xa6, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6742: the October 2 hotfix relocates the manager wrapper only; the
    // reviewed signatures match the shared ABI prefixes and 6739 bodies.
    {0x1683190,
     0xbf3010,
     0xc2b2b0,
     0xc2b450,
     0xbf3970,
     0xc1c440,
     {0x48, 0x8b, 0x05, 0x41, 0x73, 0xbe, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0x6d, 0xa6, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6745: manager wrapper relocates again; the release thunk target
    // shifts too. The reviewed signatures match the shared ABI prefixes.
    {0x16831b0,
     0xbf3010,
     0xc2b2b0,
     0xc2b450,
     0xbf3970,
     0xc1c440,
     {0x48, 0x8b, 0x05, 0x41, 0x73, 0xbe, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0x6d, 0xa6, 0x00, 0x48, 0x85,
      0xc0}},
    // Build 6774: the October 9 update relocates the whole particle wrapper
    // cluster. Found offline with analysis/object-picker-20261010/ghidra/
    // find_confetti_offsets.py (create/destroy +0x9070, control/transform/
    // release +0x90a0, manager +0x6c5f0 from the 6745 row); the reviewed
    // signatures match the shared ABI prefixes and the 6745 wrapper bodies.
    {0x16ef7a0,
      0xbfc080,
      0xc34350,
      0xc344f0,
      0xbfc9e0,
      0xc254e0,
      {0x48, 0x8b, 0x05, 0x11, 0x83, 0xc1, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xb3, 0xa2, 0xac, 0x00, 0x48, 0x85,
       0xc0}},
    {0x1724460,
      0xbfe1b0,
      0xc36480,
      0xc36620,
      0xbfeb10,
      0xc27610,
      {0x48, 0x8b, 0x05, 0x91, 0xc4, 0xc2, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0xce, 0xaf, 0x00, 0x48, 0x85, 0xc0}},
    {0x1724440,
      0xbfe1c0,
      0xc36490,
      0xc36630,
      0xbfeb20,
      0xc27620,
      {0x48, 0x8b, 0x05, 0x81, 0xc4, 0xc2, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x13, 0xce, 0xaf, 0x00, 0x48, 0x85, 0xc0}},
    {0x1724c00,
      0xbfe1e0,
      0xc364b0,
      0xc36650,
      0xbfeb40,
      0xc27640,
      {0x48, 0x8b, 0x05, 0x21, 0xcd, 0xc2, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xb3, 0xd5, 0xaf, 0x00, 0x48, 0x85, 0xc0}},
    {0x178abf0,
      0xc07090,
      0xc3f360,
      0xc3f500,
      0xc079f0,
      0xc304f0,
      {0x48, 0x8b, 0x05, 0x51, 0x60, 0xc6, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xf3, 0xa6, 0xb5, 0x00, 0x48, 0x85, 0xc0}},
    {0x17a9d50,
     0xc07800,
     0xc3fad0,
     0xc3fc70,
     0xc08160,
     0xc30c60,
     {0x48, 0x8b, 0x05, 0x91, 0xf0, 0xc7, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0x90, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17a9cd0, 0xc07780, 0xc3fa50, 0xc3fbf0, 0xc080e0, 0xc30be0,
     {0x48, 0x8b, 0x05, 0x11, 0xf1, 0xc7, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0x90, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17a9ce0, 0xc07780, 0xc3fa50, 0xc3fbf0, 0xc080e0, 0xc30be0,
     {0x48, 0x8b, 0x05, 0xc1, 0xf0, 0xc7, 0x01, 0xc3},
     {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xf3, 0x90, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17a9cc0,
      0xc07780,
      0xc3fa50,
      0xc3fbf0,
      0xc080e0,
      0xc30be0,
      {0x48, 0x8b, 0x05, 0x81, 0xf0, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xd3, 0x90, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17ab830,
      0xc07780,
      0xc3fa50,
      0xc3fbf0,
      0xc080e0,
      0xc30be0,
      {0x48, 0x8b, 0x05, 0x21, 0xe5, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0xac, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17ab8d0,
      0xc07820,
      0xc3faf0,
      0xc3fc90,
      0xc08180,
      0xc30c80,
      {0x48, 0x8b, 0x05, 0xa1, 0xe4, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0xac, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    // Build6817: manager wrapper relocated +0x30; remaining wrappers unchanged.
    {0x17ab900,
      0xc07820,
      0xc3faf0,
      0xc3fc90,
      0xc08180,
      0xc30c80,
      {0x48, 0x8b, 0x05, 0x81, 0xe4, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x73, 0xac, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    // Build6819: manager wrapper relocated +0xA0; remaining wrappers unchanged.
    {0x17ab9a0,
      0xc07820,
      0xc3faf0,
      0xc3fc90,
      0xc08180,
      0xc30c80,
      {0x48, 0x8b, 0x05, 0xf1, 0xe3, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x13, 0xad, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17ab9b0,
      0xc077e0,
      0xc3fab0,
      0xc3fc50,
      0xc08140,
      0xc30c40,
      {0x48, 0x8b, 0x05, 0x81, 0xe3, 0xc7, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0xad, 0xb7, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cf520,
      0xc1c560,
      0xc54830,
      0xc549d0,
      0xc1cec0,
      0xc459c0,
      {0x48, 0x8b, 0x05, 0x01, 0x3d, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cf920,
      0xc1c970,
      0xc54c40,
      0xc54de0,
      0xc1d2d0,
      0xc45dd0,
      {0x48, 0x8b, 0x05, 0x01, 0x5a, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfa90,
      0xc1cae0,
      0xc54db0,
      0xc54f50,
      0xc1d440,
      0xc45f40,
      {0x48, 0x8b, 0x05, 0x91, 0x58, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfab0,
      0xc1cb00,
      0xc54dd0,
      0xc54f70,
      0xc1d460,
      0xc45f60,
      {0x48, 0x8b, 0x05, 0x71, 0x58, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cf980,
      0xc1c9c0,
      0xc54c90,
      0xc54e30,
      0xc1d320,
      0xc45e20,
      {0x48, 0x8b, 0x05, 0x61, 0x5a, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cf9f0,
      0xc1ca30,
      0xc54d00,
      0xc54ea0,
      0xc1d390,
      0xc45e90,
      {0x48, 0x8b, 0x05, 0xc1, 0x59, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfad0,
      0xc1cae0,
      0xc54db0,
      0xc54f50,
      0xc1d440,
      0xc45f40,
      {0x48, 0x8b, 0x05, 0x51, 0x59, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfb30,
      0xc1cac0,
      0xc54d90,
      0xc54f30,
      0xc1d420,
      0xc45f20,
      {0x48, 0x8b, 0x05, 0x01, 0x59, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x9c, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfac0, 0xc1cac0, 0xc54d90, 0xc54f30, 0xc1d420, 0xc45f20,
      {0x48, 0x8b, 0x05, 0x31, 0x69, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x93, 0x9b, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17cfde0, 0xc1cad0, 0xc54da0, 0xc54f40, 0xc1d430, 0xc45f30,
        {0x48, 0x8b, 0x05, 0x51, 0x66, 0xc9, 0x01, 0xc3},
        {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xa3, 0x9e, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d02b0,
      0xc1cfa0,
      0xc55270,
      0xc55410,
      0xc1d900,
      0xc46400,
      {0x48, 0x8b, 0x05, 0xe1, 0x62, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xa3, 0x9e, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d6100,
      0xc22790,
      0xc5aa60,
      0xc5ac00,
      0xc230f0,
      0xc4bbf0,
      {0x48, 0x8b, 0x05, 0x11, 0xd8, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0xa5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d6180,
      0xc22790,
      0xc5aa60,
      0xc5ac00,
      0xc230f0,
      0xc4bbf0,
      {0x48, 0x8b, 0x05, 0x91, 0xd7, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0xa5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d64e0,
      0xc22790,
      0xc5aa60,
      0xc5ac00,
      0xc230f0,
      0xc4bbf0,
      {0x48, 0x8b, 0x05, 0x61, 0xd4, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0xa8, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d63a0,
      0xc226d0,
      0xc5a990,
      0xc5ab30,
      0xc23030,
      0xc4bb20,
      {0x48, 0x8b, 0x05, 0xc1, 0x35, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x73, 0xa8, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d6420,
      0xc226b0,
      0xc5a970,
      0xc5ab10,
      0xc23010,
      0xc4bb00,
      {0x48, 0x8b, 0x05, 0x31, 0x25, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x13, 0xa9, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d6410,
      0xc226a0,
      0xc5a960,
      0xc5ab00,
      0xc23000,
      0xc4baf0,
      {0x48, 0x8b, 0x05, 0x51, 0x25, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x13, 0xa9, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17d4b50,
      0xc20dd0,
      0xc59090,
      0xc59230,
      0xc21730,
      0xc4a220,
      {0x48, 0x8b, 0x05, 0x11, 0xfb, 0xc8, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x23, 0xa9, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e7690,
      0xc2ed30,
      0xc66ff0,
      0xc67190,
      0xc2f690,
      0xc58180,
      {0x48, 0x8b, 0x05, 0x61, 0xff, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e76e0,
      0xc2ed80,
      0xc67040,
      0xc671e0,
      0xc2f6e0,
      0xc581d0,
      {0x48, 0x8b, 0x05, 0x21, 0xff, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e7740,
      0xc2ed80,
      0xc67040,
      0xc671e0,
      0xc2f6e0,
      0xc581d0,
      {0x48, 0x8b, 0x05, 0xc1, 0xfe, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e7760,
      0xc2eda0,
      0xc67060,
      0xc67200,
      0xc2f700,
      0xc581f0,
      {0x48, 0x8b, 0x05, 0x91, 0xfe, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e7830,
      0xc2ee10,
      0xc670d0,
      0xc67270,
      0xc2f770,
      0xc58260,
      {0x48, 0x8b, 0x05, 0x91, 0xfd, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xc3, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e78a0,
      0xc2ee60,
      0xc67120,
      0xc672c0,
      0xc2f7c0,
      0xc582b0,
      {0x48, 0x8b, 0x05, 0xe1, 0xfc, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xe3, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e7890,
      0xc2ee60,
      0xc67120,
      0xc672c0,
      0xc2f7c0,
      0xc582b0,
      {0x48, 0x8b, 0x05, 0xf1, 0xfc, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xd3, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e9800,
      0xc30e10,
      0xc690d0,
      0xc69270,
      0xc31770,
      0xc5a260,
      {0x48, 0x8b, 0x05, 0x61, 0xff, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x93, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e6db0,
      0xc2e3a0,
      0xc66660,
      0xc66800,
      0xc2ed00,
      0xc577f0,
      {0x48, 0x8b, 0x05, 0x91, 0xf6, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xb3, 0xf5, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e67e0,
      0xc2e060,
      0xc66320,
      0xc664c0,
      0xc2e9c0,
      0xc574b0,
      {0x48, 0x8b, 0x05, 0x81, 0xfc, 0xc9, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x23, 0xf3, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e67b0,
      0xc2dff0,
      0xc662b0,
      0xc66450,
      0xc2e950,
      0xc57440,
      {0x48, 0x8b, 0x05, 0x71, 0x0c, 0xca, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x63, 0xf3, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e6e00,
      0xc2e600,
      0xc668c0,
      0xc66a60,
      0xc2ef60,
      0xc57a50,
      {0x48, 0x8b, 0x05, 0xb1, 0x05, 0xca, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xa3, 0xf3, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x17e5530,
      0xc2d590,
      0xc65850,
      0xc659f0,
      0xc2def0,
      0xc569e0,
      {0x48, 0x8b, 0x05, 0x51, 0x0e, 0xca, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x43, 0xeb, 0xb8, 0x00, 0x48, 0x85, 0xc0}},
    {0x1806c70,
      0xc49810,
      0xc81ad0,
      0xc81c70,
      0xc4a170,
      0xc72c60,
      {0x48, 0x8b, 0x05, 0x51, 0xbd, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x40, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x1806cf0,
      0xc49890,
      0xc81b50,
      0xc81cf0,
      0xc4a1f0,
      0xc72ce0,
      {0x48, 0x8b, 0x05, 0xa1, 0xbc, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x40, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x1806d20,
      0xc498c0,
      0xc81b80,
      0xc81d20,
      0xc4a220,
      0xc72d10,
      {0x48, 0x8b, 0x05, 0x71, 0xbc, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x40, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x1806f00,
      0xc49aa0,
      0xc81d60,
      0xc81f00,
      0xc4a400,
      0xc72ef0,
      {0x48, 0x8b, 0x05, 0xb1, 0xba, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x40, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x1807070,
      0xc49c10,
      0xc81ed0,
      0xc82070,
      0xc4a570,
      0xc73060,
      {0x48, 0x8b, 0x05, 0x21, 0xb9, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x40, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x1806e20,
      0xc499d0,
      0xc81c90,
      0xc81e30,
      0xc4a330,
      0xc72e20,
      {0x48, 0x8b, 0x05, 0x81, 0xab, 0xcb, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xf3, 0x3f, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a3830,
      0xce5030,
      0xd1d2f0,
      0xd1d490,
      0xce5990,
      0xd0e480,
      {0x48, 0x8b, 0x05, 0x01, 0x6e, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xa3, 0x53, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a3840,
      0xce5040,
      0xd1d300,
      0xd1d4a0,
      0xce59a0,
      0xd0e490,
      {0x48, 0x8b, 0x05, 0x01, 0x6e, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xa3, 0x53, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a38b0,
      0xce5040,
      0xd1d300,
      0xd1d4a0,
      0xce59a0,
      0xd0e490,
      {0x48, 0x8b, 0x05, 0x91, 0x6d, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x13, 0x54, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a4000,
      0xce57a0,
      0xd1da60,
      0xd1dc00,
      0xce6100,
      0xd0ebf0,
      {0x48, 0x8b, 0x05, 0xd1, 0x75, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x03, 0x54, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a55c0,
      0xce6d10,
      0xd1efd0,
      0xd1f170,
      0xce7670,
      0xd10160,
      {0x48, 0x8b, 0x05, 0x71, 0x80, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x54, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a5a20,
      0xce7170,
      0xd1f430,
      0xd1f5d0,
      0xce7ad0,
      0xd105c0,
      {0x48, 0x8b, 0x05, 0xd1, 0x8b, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x53, 0x54, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a5b70,
      0xce7150,
      0xd1f410,
      0xd1f5b0,
      0xce7ab0,
      0xd105a0,
      {0x48, 0x8b, 0x05, 0xf1, 0x89, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0xc3, 0x55, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a5ef0,
      0xce7210,
      0xd1f4d0,
      0xd1f670,
      0xce7b70,
      0xd10660,
      {0x48, 0x8b, 0x05, 0xe1, 0x85, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0x58, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18a5ed0,
      0xce71f0,
      0xd1f4b0,
      0xd1f650,
      0xce7b50,
      0xd10640,
      {0x48, 0x8b, 0x05, 0x21, 0x86, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0x58, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18aa2c0,
      0xceb5e0,
      0xd238a0,
      0xd23a40,
      0xcebf40,
      0xd14a30,
      {0x48, 0x8b, 0x05, 0x41, 0xa8, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0x58, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18aa4a0,
      0xceb7c0,
      0xd23a80,
      0xd23c20,
      0xcec120,
      0xd14c10,
      {0x48, 0x8b, 0x05, 0x71, 0xa6, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x83, 0x58, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18aa630,
      0xceb940,
      0xd23c00,
      0xd23da0,
      0xcec2a0,
      0xd14d90,
      {0x48, 0x8b, 0x05, 0x71, 0xb5, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x93, 0x58, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
    {0x18ad410,
      0xcee690,
      0xd26950,
      0xd26af0,
      0xceeff0,
      0xd17ae0,
      {0x48, 0x8b, 0x05, 0x71, 0xba, 0xd4, 0x01, 0xc3},
      {0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x23, 0x59, 0xb9, 0x00, 0x48, 0x85, 0xc0}},
}};
constexpr std::array<unsigned char, 16> kCreateBytes{
    0x40, 0x57, 0x41, 0x56, 0x41, 0x57, 0x48, 0x81, 0xec, 0x90, 0x00, 0x00, 0x00, 0x45, 0x8b, 0xf1};
constexpr std::array<unsigned char, 16> kControlBytes{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x30, 0x49};
constexpr std::array<unsigned char, 16> kTransformBytes{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x48, 0x89, 0x74, 0x24, 0x10, 0x57, 0x48, 0x83, 0xec, 0x50, 0x49};
constexpr std::array<unsigned char, 16> kDestroyBytes{
    0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x41, 0x0f, 0xb6, 0xf8, 0x8b, 0xda};

enum class State {
    unavailable,
    ready,
    configured,
    running,
    waiting,
    seeking,
    manager_unavailable,
    create_failed
};
enum class StopReason {
    disabled,
    reconfigured,
    seek,
    backward,
    invalid_config,
    shutdown,
    create_failed
};
struct StopCounts {
    std::uint32_t disabled{}, reconfigured{}, seek{}, backward{}, invalid_config{}, shutdown{},
        create_failed{};
};
struct Counts {
    StopCounts stops;
    std::uint32_t starts{}, start_failures{}, frames{}, running_frames{}, resets{}, state_changes{};
    double max_backward_delta{};
};
std::mutex mutex;
std::uintptr_t client{}, manager_offset{}, create_offset{}, control_offset{};
std::uintptr_t transform_offset{}, destroy_offset{}, release_offset{};

struct PausedSimOffsets {
    bool ready{};
    std::uintptr_t client_size{};
    std::uintptr_t particles_base{};
    std::uintptr_t particles_size{};
    std::uint32_t count_off{};
    std::uint32_t base_off{};
    std::uint8_t handle_off{};
    std::uint8_t effect_off{};
    std::uint8_t coll_off{0x20};
    std::uintptr_t verified_effect_vtable{};
    std::uintptr_t verified_coll_vtable{};
};
PausedSimOffsets paused_sim{};
std::array<int, 6> particles{-1, -1, -1, -1, -1, -1};
bool active{}, despawn{}, have_time{};
float height{250.0f};
int preset_index{0};
float intensity{1.0f};
double last_time{};
State state{State::unavailable};
Counts counts;

std::uint32_t& stopCount(StopReason reason) {
    switch (reason) {
    case StopReason::disabled:
        return counts.stops.disabled;
    case StopReason::reconfigured:
        return counts.stops.reconfigured;
    case StopReason::seek:
        return counts.stops.seek;
    case StopReason::backward:
        return counts.stops.backward;
    case StopReason::invalid_config:
        return counts.stops.invalid_config;
    case StopReason::shutdown:
        return counts.stops.shutdown;
    case StopReason::create_failed:
        return counts.stops.create_failed;
    }
    return counts.stops.disabled;
}
void setStateLocked(State next) {
    if (state == next)
        return;
    state = next;
    ++counts.state_changes;
}

template <std::size_t N>
bool matches(std::uintptr_t address, const std::array<unsigned char, N>& expected) {
    std::array<unsigned char, N> actual{};
    SIZE_T read{};
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address),
                             actual.data(), N, &read) &&
           read == N && actual == expected;
}
template <typename T>
bool readMem(std::uintptr_t address, T& out) noexcept {
    SIZE_T read{};
    return address != 0 &&
           ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), &out,
                             sizeof(T), &read) &&
           read == sizeof(T);
}
std::uintptr_t moduleImageSize(std::uintptr_t base) noexcept {
    if (!base)
        return 0;
    IMAGE_DOS_HEADER dos{};
    if (!readMem(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 0x4000)
        return 0;
    IMAGE_NT_HEADERS64 nt{};
    if (!readMem(base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE)
        return 0;
    return static_cast<std::uintptr_t>(nt.OptionalHeader.SizeOfImage);
}
bool inRange(std::uintptr_t addr, std::uintptr_t base, std::uintptr_t size) noexcept {
    return base != 0 && size != 0 && addr >= base && addr < base + size;
}
void resolvePausedSimLocked() noexcept {
    paused_sim = PausedSimOffsets{};
    const std::uintptr_t csize = moduleImageSize(client);
    if (!csize)
        return;
    std::array<unsigned char, 72> ctrl{};
    if (!readMem(client + control_offset, ctrl) || ctrl[0x3a] != 0xe8)
        return;
    std::int32_t disp1 = 0;
    std::memcpy(&disp1, ctrl.data() + 0x3b, sizeof(disp1));
    const std::uintptr_t set_cp =
        static_cast<std::uintptr_t>(static_cast<std::intptr_t>(client + control_offset + 0x3f) +
                                    disp1);
    if (!inRange(set_cp, client, csize))
        return;
    std::array<unsigned char, 96> cp_fn{};
    if (!readMem(set_cp, cp_fn))
        return;
    constexpr std::array<unsigned char, 6> kInnerCallPat{0x8b, 0xd3, 0x48, 0x8b, 0xce, 0xe8};
    std::size_t call_pos = cp_fn.size();
    for (std::size_t i = 0; i + kInnerCallPat.size() + 4 <= cp_fn.size(); ++i) {
        if (std::memcmp(cp_fn.data() + i, kInnerCallPat.data(), kInnerCallPat.size()) == 0) {
            call_pos = i + 5;
            break;
        }
    }
    if (call_pos >= cp_fn.size())
        return;
    std::int32_t disp2 = 0;
    std::memcpy(&disp2, cp_fn.data() + call_pos + 1, sizeof(disp2));
    const std::uintptr_t inner =
        static_cast<std::uintptr_t>(static_cast<std::intptr_t>(set_cp + call_pos + 5) + disp2);
    if (!inRange(inner, client, csize))
        return;
    std::array<unsigned char, 144> body{};
    if (!readMem(inner, body))
        return;
    auto find_seq = [&](const unsigned char* pat, std::size_t len, std::size_t extra) -> std::size_t {
        for (std::size_t i = 0; i + len + extra <= body.size(); ++i)
            if (std::memcmp(body.data() + i, pat, len) == 0)
                return i;
        return body.size();
    };
    const unsigned char pat_cnt[3]{0x48, 0x63, 0x87};
    const unsigned char pat_bas[3]{0x48, 0x8b, 0x9f};
    const unsigned char pat_hdl[5]{0x49, 0x8b, 0x00, 0x39, 0x50};
    const unsigned char pat_eff[3]{0x48, 0x8b, 0x43};
    const std::size_t p_cnt = find_seq(pat_cnt, 3, 4);
    const std::size_t p_bas = find_seq(pat_bas, 3, 4);
    const std::size_t p_hdl = find_seq(pat_hdl, 5, 1);
    const std::size_t p_eff = find_seq(pat_eff, 3, 1);
    if (p_cnt >= body.size() || p_bas >= body.size() || p_hdl >= body.size() ||
        p_eff >= body.size() || !(p_cnt < p_bas && p_bas < p_hdl && p_hdl < p_eff))
        return;
    std::uint32_t count_off = 0, base_off = 0;
    std::memcpy(&count_off, body.data() + p_cnt + 3, sizeof(count_off));
    std::memcpy(&base_off, body.data() + p_bas + 3, sizeof(base_off));
    if (count_off == 0 || count_off > 0x400 || base_off != count_off + 8)
        return;
    paused_sim.client_size = csize;
    paused_sim.count_off = count_off;
    paused_sim.base_off = base_off;
    paused_sim.handle_off = body[p_hdl + 5];
    paused_sim.effect_off = body[p_eff + 3];
    if (HMODULE pmod = GetModuleHandleW(L"particles.dll")) {
        paused_sim.particles_base = reinterpret_cast<std::uintptr_t>(pmod);
        paused_sim.particles_size = moduleImageSize(paused_sim.particles_base);
    }
    paused_sim.ready = true;
}
bool verifyPausedVtablesLocked(std::uintptr_t effect_vt, std::uintptr_t coll_vt) noexcept {
    if (!paused_sim.particles_base || !paused_sim.particles_size) {
        if (HMODULE pmod = GetModuleHandleW(L"particles.dll")) {
            paused_sim.particles_base = reinterpret_cast<std::uintptr_t>(pmod);
            paused_sim.particles_size = moduleImageSize(paused_sim.particles_base);
        }
    }
    if (!inRange(effect_vt, client, paused_sim.client_size) ||
        !inRange(coll_vt, paused_sim.particles_base, paused_sim.particles_size))
        return false;
    if (effect_vt == paused_sim.verified_effect_vtable &&
        coll_vt == paused_sim.verified_coll_vtable)
        return true;
    std::uintptr_t eff_sim{}, coll_sim{}, coll_setflag{}, coll_needs{}, coll_clear{}, coll_upd{};
    if (!readMem(effect_vt + 0x10, eff_sim) || !readMem(coll_vt + 0x108, coll_sim) ||
        !readMem(coll_vt + 0x360, coll_setflag) || !readMem(coll_vt + 0x298, coll_needs) ||
        !readMem(coll_vt + 0x290, coll_clear) || !readMem(coll_vt + 0x200, coll_upd))
        return false;
    if (!inRange(eff_sim, client, paused_sim.client_size) ||
        !inRange(coll_sim, paused_sim.particles_base, paused_sim.particles_size) ||
        !inRange(coll_setflag, paused_sim.particles_base, paused_sim.particles_size) ||
        !inRange(coll_needs, paused_sim.particles_base, paused_sim.particles_size) ||
        !inRange(coll_clear, paused_sim.particles_base, paused_sim.particles_size) ||
        !inRange(coll_upd, paused_sim.particles_base, paused_sim.particles_size))
        return false;
    constexpr std::array<unsigned char, 6> kEffSimPrefix{0x40, 0x53, 0x48, 0x83, 0xec, 0x30};
    constexpr std::array<unsigned char, 10> kCollSimPrefix{0x40, 0x53, 0x48, 0x83, 0xec,
                                                           0x20, 0x48, 0x8b, 0xd9, 0xe8};
    constexpr std::array<unsigned char, 12> kCollSetFlagPrefix{
        0x48, 0x89, 0x5c, 0x24, 0x08, 0x57, 0x48, 0x83, 0xec, 0x20, 0x09, 0x91};
    constexpr std::array<unsigned char, 3> kCollFlagBitPrefix{0x0f, 0xb6, 0x81};
    constexpr std::array<unsigned char, 7> kCollUpdPrefix{0x48, 0x89, 0x7c, 0x24, 0x20, 0x41, 0x56};
    if (!matches(eff_sim, kEffSimPrefix) || !matches(coll_sim, kCollSimPrefix) ||
        !matches(coll_setflag, kCollSetFlagPrefix) || !matches(coll_needs, kCollFlagBitPrefix) ||
        !matches(coll_clear, kCollFlagBitPrefix) || !matches(coll_upd, kCollUpdPrefix))
        return false;
    // Confirm m_pParticles offset in CNewParticleEffect::Simulate prologue.
    std::array<unsigned char, 24> eff_head{};
    if (!readMem(eff_sim, eff_head) || eff_head[14] != 0x48 || eff_head[15] != 0x8b ||
        eff_head[16] != 0x49 || eff_head[17] != paused_sim.coll_off)
        return false;
    paused_sim.verified_effect_vtable = effect_vt;
    paused_sim.verified_coll_vtable = coll_vt;
    return true;
}
bool matches(const BuildOffsets& build) {
    return matches(client + build.manager, build.manager_bytes) &&
           matches(client + build.create, kCreateBytes) &&
           matches(client + build.control, kControlBytes) &&
           matches(client + build.transform, kTransformBytes) &&
           matches(client + build.destroy, kDestroyBytes) &&
           matches(client + build.release, build.release_bytes);
}
const BuildOffsets* scanRuntimeBuildLocked(std::uintptr_t client_base) noexcept {
    if (!client_base)
        return nullptr;
    IMAGE_DOS_HEADER dos{};
    if (!readMem(client_base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
        dos.e_lfanew > 0x4000)
        return nullptr;
    IMAGE_NT_HEADERS64 nt{};
    if (!readMem(client_base + static_cast<std::uintptr_t>(dos.e_lfanew), nt) ||
        nt.Signature != IMAGE_NT_SIGNATURE || nt.FileHeader.Machine != IMAGE_FILE_MACHINE_AMD64 ||
        nt.FileHeader.NumberOfSections == 0 || nt.FileHeader.NumberOfSections > 128)
        return nullptr;
    const std::uintptr_t image_size = static_cast<std::uintptr_t>(nt.OptionalHeader.SizeOfImage);
    const std::uintptr_t sec_base = client_base + static_cast<std::uintptr_t>(dos.e_lfanew) + 4u +
                                    sizeof(IMAGE_FILE_HEADER) +
                                    nt.FileHeader.SizeOfOptionalHeader;
    std::uintptr_t text_rva = 0;
    std::size_t text_size = 0;
    for (unsigned i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER sec{};
        if (!readMem(sec_base + static_cast<std::uintptr_t>(i) * sizeof(sec), sec))
            return nullptr;
        char name[9]{};
        std::memcpy(name, sec.Name, 8);
        if (std::strcmp(name, ".text") != 0)
            continue;
        text_rva = static_cast<std::uintptr_t>(sec.VirtualAddress);
        const std::size_t vsize = static_cast<std::size_t>(sec.Misc.VirtualSize);
        const std::size_t rsize = static_cast<std::size_t>(sec.SizeOfRawData);
        text_size = (vsize && rsize) ? std::min(vsize, rsize) : (vsize ? vsize : rsize);
        break;
    }
    if (!text_rva || text_size < 64 || text_size > 0x08000000u ||
        (image_size && text_rva + text_size > image_size))
        return nullptr;

    std::vector<unsigned char> text;
    try {
        text.resize(text_size);
    } catch (...) {
        return nullptr;
    }
    SIZE_T got = 0;
    if (!ReadProcessMemory(GetCurrentProcess(),
                           reinterpret_cast<const void*>(client_base + text_rva), text.data(),
                           text_size, &got) ||
        got != text_size)
        return nullptr;

    auto calls_target_in = [&](std::uintptr_t fn_rva, std::uintptr_t target_rva) -> bool {
        if (fn_rva < text_rva || fn_rva >= text_rva + text_size)
            return false;
        const std::size_t start = static_cast<std::size_t>(fn_rva - text_rva);
        const std::size_t end =
            std::min<std::size_t>(start + 0x50, text_size >= 5 ? text_size - 4 : 0);
        for (std::size_t pos = start; pos < end; ++pos) {
            if (text[pos] != 0xE8)
                continue;
            std::int32_t rel = 0;
            std::memcpy(&rel, text.data() + pos + 1, sizeof(rel));
            const std::int64_t dest =
                static_cast<std::int64_t>(text_rva + pos + 5) + static_cast<std::int64_t>(rel);
            if (dest >= 0 && static_cast<std::uintptr_t>(dest) == target_rva)
                return true;
        }
        return false;
    };

    // 1. Unique kCreateBytes (16 bytes) in .text.
    std::uintptr_t create_rva = 0;
    std::size_t create_count = 0;
    for (std::size_t i = 0; i + kCreateBytes.size() <= text_size; ++i) {
        if (text[i] != kCreateBytes[0])
            continue;
        if (std::memcmp(text.data() + i, kCreateBytes.data(), kCreateBytes.size()) == 0) {
            create_rva = text_rva + i;
            if (++create_count > 1)
                return nullptr;
        }
    }
    if (create_count != 1)
        return nullptr;

    // 2. First E8 rel32 call within 0x50 bytes of create_rva targeting a manager getter
    //    whose first 8 bytes match: 48 8B 05 ?? ?? ?? ?? C3.
    std::uintptr_t manager_rva = 0;
    {
        const std::size_t start = static_cast<std::size_t>(create_rva - text_rva);
        const std::size_t end =
            std::min<std::size_t>(start + 0x50, text_size >= 5 ? text_size - 4 : 0);
        for (std::size_t pos = start; pos < end; ++pos) {
            if (text[pos] != 0xE8)
                continue;
            std::int32_t rel = 0;
            std::memcpy(&rel, text.data() + pos + 1, sizeof(rel));
            const std::int64_t dest =
                static_cast<std::int64_t>(text_rva + pos + 5) + static_cast<std::int64_t>(rel);
            if (dest < static_cast<std::int64_t>(text_rva))
                continue;
            const std::uintptr_t cand = static_cast<std::uintptr_t>(dest);
            if (cand + 8 > text_rva + text_size)
                continue;
            const unsigned char* head = text.data() + (cand - text_rva);
            if (head[0] == 0x48 && head[1] == 0x8B && head[2] == 0x05 && head[7] == 0xC3) {
                manager_rva = cand;
                break;
            }
        }
    }
    if (!manager_rva)
        return nullptr;

    auto find_unique_exact_calling_manager = [&](const std::array<unsigned char, 16>& pat)
        -> std::uintptr_t {
        std::uintptr_t found = 0;
        std::size_t count = 0;
        for (std::size_t i = 0; i + pat.size() <= text_size; ++i) {
            if (text[i] != pat[0])
                continue;
            if (std::memcmp(text.data() + i, pat.data(), pat.size()) != 0)
                continue;
            const std::uintptr_t cand = text_rva + i;
            if (!calls_target_in(cand, manager_rva))
                continue;
            found = cand;
            if (++count > 1)
                return 0;
        }
        return count == 1 ? found : 0;
    };

    // 3. Unique transform, destroy, and masked release wrappers calling manager_rva.
    const std::uintptr_t transform_rva = find_unique_exact_calling_manager(kTransformBytes);
    const std::uintptr_t destroy_rva = find_unique_exact_calling_manager(kDestroyBytes);
    if (!transform_rva || !destroy_rva)
        return nullptr;

    constexpr std::array<unsigned char, 31> kReleaseSig{
        0x40, 0x53, 0x48, 0x83, 0xec, 0x20, 0x8b, 0xda, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x48, 0x85,
        0xc0, 0x74, 0x00, 0xe8, 0x00, 0x00, 0x00, 0x00, 0x8b, 0xd3, 0x48, 0x8b, 0xc8, 0x4c, 0x8b,
        0x00};
    constexpr std::array<unsigned char, 31> kReleaseMask{
        1, 1, 1, 1, 1, 1, 1, 1, 1, 0, 0, 0, 0, 1, 1, 1, 1, 0, 1, 0, 0, 0, 0, 1, 1, 1, 1, 1, 1, 1,
        1};
    std::uintptr_t release_rva = 0;
    std::size_t release_count = 0;
    for (std::size_t i = 0; i + kReleaseSig.size() <= text_size; ++i) {
        if (text[i] != kReleaseSig[0] ||
            std::memcmp(text.data() + i, kReleaseSig.data(), 9) != 0)
            continue;
        bool ok = true;
        for (std::size_t j = 9; j < kReleaseSig.size(); ++j) {
            if (kReleaseMask[j] && text[i + j] != kReleaseSig[j]) {
                ok = false;
                break;
            }
        }
        if (!ok)
            continue;
        const std::uintptr_t cand = text_rva + i;
        if (!calls_target_in(cand, manager_rva))
            continue;
        release_rva = cand;
        if (++release_count > 1)
            return nullptr;
    }
    if (release_count != 1)
        return nullptr;

    // 4. Derive control = transform - 0x1A0 and verify kControlBytes (16 bytes).
    constexpr std::uintptr_t kControlStride = 0x1A0;
    if (transform_rva < text_rva + kControlStride)
        return nullptr;
    const std::uintptr_t control_rva = transform_rva - kControlStride;
    if (control_rva + kControlBytes.size() > text_rva + text_size)
        return nullptr;
    if (std::memcmp(text.data() + (control_rva - text_rva), kControlBytes.data(),
                    kControlBytes.size()) != 0)
        return nullptr;

    static BuildOffsets runtime_build{};
    runtime_build = BuildOffsets{};
    runtime_build.manager = manager_rva;
    runtime_build.create = create_rva;
    runtime_build.control = control_rva;
    runtime_build.transform = transform_rva;
    runtime_build.destroy = destroy_rva;
    runtime_build.release = release_rva;
    std::memcpy(runtime_build.manager_bytes.data(), text.data() + (manager_rva - text_rva),
                runtime_build.manager_bytes.size());
    std::memcpy(runtime_build.release_bytes.data(), text.data() + (release_rva - text_rva),
                runtime_build.release_bytes.size());
    return matches(runtime_build) ? &runtime_build : nullptr;
}
void* manager() {
    using Fn = void*(__fastcall*)();
    return reinterpret_cast<Fn>(client + manager_offset)();
}
int create(const char* effect) {
    using Fn = int*(__fastcall*)(void*, int*, const char*, int, void*);
    int particle = -1;
    reinterpret_cast<Fn>(client + create_offset)(nullptr, &particle, effect, 8, nullptr);
    return particle;
}
void setControl(int particle, int control, const Vec3& value) {
    using Fn = void(__fastcall*)(void*, int, int, const Vec3*);
    reinterpret_cast<Fn>(client + control_offset)(nullptr, particle, control, &value);
}
void setTransform(int particle, const Vec3& origin, const Angles& angles) {
    using Fn = void(__fastcall*)(void*, int, int, const Vec3*, const Angles*);
    reinterpret_cast<Fn>(client + transform_offset)(nullptr, particle, 0, &origin, &angles);
}
bool stopLocked(StopReason reason) {
    using Destroy = void(__fastcall*)(void*, int, bool);
    using Release = void(__fastcall*)(void*, int);
    bool released = false;
    for (int& particle : particles) {
        if (particle < 0)
            continue;
        reinterpret_cast<Destroy>(client + destroy_offset)(nullptr, particle, true);
        reinterpret_cast<Release>(client + release_offset)(nullptr, particle);
        particle = -1;
        released = true;
    }
    if (released) {
        ++counts.resets;
        ++stopCount(reason);
    }
    return released;
}
float seededUnit(std::uint32_t& value) {
    value = value * 1664525u + 1013904223u;
    return static_cast<float>(value >> 8) / 16777216.0f;
}
void updateVolumeLocked(const Camera& camera) {
    const Preset& preset = kPresets[preset_index];
    const bool close = height <= 250.0f;
    const float duration = close ? preset.close_duration : preset.far_duration;
    const float depth = close ? preset.close_depth : preset.far_depth;
    const float spread = close ? preset.close_spread : preset.far_spread;
    constexpr float overscan = 64.0f;
    const float half_fov = std::clamp(camera.fov, 1.0f, 120.0f) * kPi / 360.0f;
    const Vec3 extent{depth + overscan, std::max(spread, depth * std::tan(half_fov)) + overscan,
                      height};
    const Angles orientation{0.0f, camera.angles.yaw, 0.0f};
    std::uint32_t random = 42u ^ 0x9e3779b9u;
    const float forward_phase = (seededUnit(random) - 0.5f) * overscan;
    const float right_phase = (seededUnit(random) - 0.5f) * overscan;
    const float yaw = camera.angles.yaw * kPi / 180.0f;
    const Vec3 forward{std::cos(yaw), std::sin(yaw), 0.0f};
    const Vec3 right{-std::sin(yaw), std::cos(yaw), 0.0f};
    Vec3 origin{camera.origin.x + forward.x * forward_phase + right.x * right_phase,
                camera.origin.y + forward.y * forward_phase + right.y * right_phase,
                camera.origin.z};
    if (close)
        origin.z -= height * preset.close_drop;
    origin.x -= forward.x * (depth + overscan) * 0.5f;
    origin.y -= forward.y * (depth + overscan) * 0.5f;
    for (int particle : particles) {
        if (particle < 0)
            continue;
        setTransform(particle, origin, orientation);
        setControl(particle, 2, extent);
        setControl(particle, 3, {duration, 0.0f, 0.0f});
    }
}
bool startLocked() {
    const Preset& preset = kPresets[preset_index];
    const bool close = height <= 250.0f;
    const bool contact = despawn && preset.contact_count > 0;
    const auto& effects = contact ? preset.contact : preset.persistent;
    const std::size_t count = contact ? preset.contact_count : preset.persistent_count;
    const float emission = (close ? preset.close_emission : preset.far_emission) * intensity;
    const Vec3 parameters{0.0f, emission / static_cast<float>(count),
                          close ? preset.close_size : preset.far_size};
    for (std::size_t index = 0; index < count; ++index) {
        particles[index] = create(effects[index]);
        if (particles[index] < 0) {
            stopLocked(StopReason::create_failed);
            ++counts.start_failures;
            return false;
        }
        setControl(particles[index], 1, parameters);
    }
    ++counts.starts;
    return true;
}
const char* stateText(State value) {
    switch (value) {
    case State::ready:
        return "native Source 2 confetti ready";
    case State::configured:
        return "native Source 2 confetti configured";
    case State::running:
        return "native Source 2 confetti active with scene occlusion";
    case State::waiting:
        return "native Source 2 confetti waiting for replay view";
    case State::seeking:
        return "native Source 2 confetti reset for replay seek";
    case State::manager_unavailable:
        return "Source 2 particle manager unavailable";
    case State::create_failed:
        return "Source 2 rejected the packaged confetti effect";
    default:
        return "native Source 2 confetti unavailable for this game build";
    }
}
}

bool initialize(std::uintptr_t client_base) noexcept {
    std::scoped_lock lock(mutex);
    client = client_base;
    auto adopt = [](const BuildOffsets& build) {
        manager_offset = build.manager;
        create_offset = build.create;
        control_offset = build.control;
        transform_offset = build.transform;
        destroy_offset = build.destroy;
        release_offset = build.release;
        resolvePausedSimLocked();
        setStateLocked(State::ready);
    };
    if (client) {
        for (const auto& build : kBuilds) {
            if (!matches(build))
                continue;
            adopt(build);
            return true;
        }
        if (const BuildOffsets* runtime = scanRuntimeBuildLocked(client)) {
            adopt(*runtime);
            return true;
        }
    }
    client = 0;
    paused_sim = PausedSimOffsets{};
    setStateLocked(State::unavailable);
    return false;
}
void disable() noexcept {
    std::scoped_lock lock(mutex);
    if (client)
        stopLocked(StopReason::shutdown);
    active = have_time = false;
    setStateLocked(client ? State::ready : State::unavailable);
}
void on_frame(double replay_time, bool replay_active, bool seeking, const Camera* camera,
              bool requested, float requested_height, bool requested_despawn, int requested_preset,
              float requested_intensity) noexcept {
    std::scoped_lock lock(mutex);
    ++counts.frames;
    if (!client) {
        setStateLocked(State::unavailable);
        return;
    }
    if (!requested) {
        if (active)
            stopLocked(StopReason::disabled);
        active = have_time = false;
        setStateLocked(State::ready);
        return;
    }
    if (!std::isfinite(requested_height) || requested_height < 100.0f ||
        requested_height > 1500.0f || requested_preset < 0 ||
        requested_preset >= static_cast<int>(kPresets.size()) ||
        !std::isfinite(requested_intensity) || requested_intensity < 0.1f ||
        requested_intensity > 4.0f) {
        stopLocked(StopReason::invalid_config);
        active = have_time = false;
        setStateLocked(State::unavailable);
        return;
    }
    if (!active || height != requested_height || despawn != requested_despawn ||
        preset_index != requested_preset || intensity != requested_intensity) {
        stopLocked(StopReason::reconfigured);
        active = true;
        height = requested_height;
        despawn = requested_despawn;
        preset_index = requested_preset;
        intensity = requested_intensity;
        have_time = false;
        setStateLocked(State::configured);
    }
    const bool valid_time = std::isfinite(replay_time) && replay_time >= 0.0;
    if (have_time && valid_time) {
        const double backward = last_time - replay_time;
        if (backward > counts.max_backward_delta)
            counts.max_backward_delta = backward;
        if (backward > kRewindTolerance)
            stopLocked(StopReason::backward);
    }
    if (valid_time) {
        last_time = replay_time;
        have_time = true;
    }
    if (seeking) {
        stopLocked(StopReason::seek);
        setStateLocked(State::seeking);
        return;
    }
    if (!valid_time || !replay_active || !camera) {
        setStateLocked(State::waiting);
        return;
    }
    if (!manager()) {
        setStateLocked(State::manager_unavailable);
        return;
    }
    if (particles[0] < 0 && !startLocked()) {
        setStateLocked(State::create_failed);
        return;
    }
    updateVolumeLocked(*camera);
    ++counts.running_frames;
    setStateLocked(State::running);
}
const char* status() noexcept {
    std::scoped_lock lock(mutex);
    return stateText(state);
}
bool api_available() noexcept {
    std::scoped_lock lock(mutex);
    return client != 0;
}
bool api_manager_ready() noexcept {
    std::scoped_lock lock(mutex);
    return client && manager();
}
std::uintptr_t api_manager_token() noexcept {
    std::scoped_lock lock(mutex);
    return client ? reinterpret_cast<std::uintptr_t>(manager()) : 0;
}
int api_create(const char* vpcf_path) noexcept {
    if (!stage_fx::valid_path(vpcf_path))
        return -1;
    std::scoped_lock lock(mutex);
    if (!client || !manager())
        return -1;
    return create(vpcf_path);
}
void api_set_control(int handle, int cp, const Camera::Vec3& value) noexcept {
    std::scoped_lock lock(mutex);
    if (!client || handle < 0 || !manager())
        return;
    setControl(handle, cp, value);
}
void api_set_transform(int handle, const Camera::Vec3& origin,
                       const Camera::Angles& angles) noexcept {
    std::scoped_lock lock(mutex);
    if (!client || handle < 0 || !manager())
        return;
    setTransform(handle, origin, angles);
}
void api_destroy_and_release(int handle, bool immediate) noexcept {
    using Destroy = void(__fastcall*)(void*, int, bool);
    using Release = void(__fastcall*)(void*, int);
    std::scoped_lock lock(mutex);
    if (!client || handle < 0 || !manager())
        return;
    reinterpret_cast<Destroy>(client + destroy_offset)(nullptr, handle, immediate);
    reinterpret_cast<Release>(client + release_offset)(nullptr, handle);
}
bool api_paused_simulate_available() noexcept {
    std::scoped_lock lock(mutex);
    return client != 0 && paused_sim.ready;
}
bool api_simulate_paused(int handle, float dt) noexcept {
    std::scoped_lock lock(mutex);
    if (!client || !paused_sim.ready || handle < 0 || !std::isfinite(dt) || dt <= 0.0f)
        return false;
    void* mgr = manager();
    if (!mgr)
        return false;
    const auto mgr_addr = reinterpret_cast<std::uintptr_t>(mgr);
    std::int32_t count = 0;
    std::uintptr_t base = 0;
    if (!readMem(mgr_addr + paused_sim.count_off, count) || count <= 0 || count > 65536 ||
        !readMem(mgr_addr + paused_sim.base_off, base) || !base)
        return false;
    std::uintptr_t effect_addr = 0;
    for (std::int32_t i = 0; i < count; ++i) {
        std::uintptr_t entry = 0;
        if (!readMem(base + static_cast<std::uintptr_t>(i) * sizeof(void*), entry) || !entry)
            continue;
        std::int32_t entry_handle = -1;
        if (!readMem(entry + paused_sim.handle_off, entry_handle) || entry_handle != handle)
            continue;
        if (!readMem(entry + paused_sim.effect_off, effect_addr))
            return false;
        break;
    }
    if (!effect_addr)
        return false;
    std::uint8_t flags30 = 0, flags31 = 0;
    std::uintptr_t eff_vt = 0, coll_addr = 0, coll_vt = 0;
    if (!readMem(effect_addr, eff_vt) || !readMem(effect_addr + 0x30, flags30) ||
        !readMem(effect_addr + 0x31, flags31) ||
        !readMem(effect_addr + paused_sim.coll_off, coll_addr) || !coll_addr ||
        !readMem(coll_addr, coll_vt))
        return false;
    if (!(flags30 & 0x20) || (flags30 & 0x02) || (flags31 & 0x20))
        return false;
    if (!verifyPausedVtablesLocked(eff_vt, coll_vt))
        return false;
    const float step = std::clamp(dt, 1.0f / 240.0f, 0.05f);
    auto* eff_bytes = reinterpret_cast<std::uint8_t*>(effect_addr);
    eff_bytes[0x31] |= 0x08;
    eff_bytes[0x30] |= 0x04;
    using SetFlagFn = void(__fastcall*)(void*, std::uint32_t);
    using EffSimFn = void(__fastcall*)(void*, float);
    using NeedsUpdFn = bool(__fastcall*)(void*);
    using ClearUpdFn = void(__fastcall*)(void*, bool);
    using CollSimFn = void(__fastcall*)(void*, float);
    void* eff_ptr = reinterpret_cast<void*>(effect_addr);
    void* coll_ptr = reinterpret_cast<void*>(coll_addr);
    auto* eff_v = reinterpret_cast<std::uintptr_t*>(eff_vt);
    auto* coll_v = reinterpret_cast<std::uintptr_t*>(coll_vt);
    // ALWAYS_SIMULATE (0x20) | SIMULATE_DURING_GAME_PAUSED (0x80) recursively.
    reinterpret_cast<SetFlagFn>(coll_v[0x360 / 8])(coll_ptr, 0x20u | 0x80u);
    reinterpret_cast<EffSimFn>(eff_v[0x10 / 8])(eff_ptr, step);
    if (reinterpret_cast<NeedsUpdFn>(coll_v[0x298 / 8])(coll_ptr)) {
        reinterpret_cast<ClearUpdFn>(coll_v[0x290 / 8])(coll_ptr, false);
        reinterpret_cast<ClearUpdFn>(coll_v[0x200 / 8])(coll_ptr, false);
    }
    reinterpret_cast<CollSimFn>(coll_v[0x108 / 8])(coll_ptr, step);
    eff_bytes[0x30] &= static_cast<std::uint8_t>(~0x08u);
    return true;
}
std::size_t api_snapshot_active_effects(ActiveEffect* out, std::size_t max_out,
                                        std::uintptr_t* particles_base,
                                        std::uintptr_t* particles_size) noexcept {
    if (!out || max_out == 0)
        return 0;
    std::scoped_lock lock(mutex);
    if (!client || !paused_sim.ready)
        return 0;
    void* mgr = manager();
    if (!mgr)
        return 0;
    const auto mgr_addr = reinterpret_cast<std::uintptr_t>(mgr);
    std::int32_t count = 0;
    std::uintptr_t base = 0;
    if (!readMem(mgr_addr + paused_sim.count_off, count) || count <= 0 || count > 65536 ||
        !readMem(mgr_addr + paused_sim.base_off, base) || !base)
        return 0;
    std::size_t written = 0;
    for (std::int32_t i = 0; i < count && written < max_out; ++i) {
        std::uintptr_t entry = 0;
        if (!readMem(base + static_cast<std::uintptr_t>(i) * sizeof(void*), entry) || !entry)
            continue;
        std::uintptr_t effect_addr = 0;
        if (!readMem(entry + paused_sim.effect_off, effect_addr) || effect_addr < 0x10000)
            continue;
        std::uint8_t flags30 = 0, flags31 = 0;
        std::uintptr_t eff_vt = 0, coll_addr = 0, coll_vt = 0;
        if (!readMem(effect_addr, eff_vt) || !readMem(effect_addr + 0x30, flags30) ||
            !readMem(effect_addr + 0x31, flags31) ||
            !readMem(effect_addr + paused_sim.coll_off, coll_addr) || coll_addr < 0x10000 ||
            !readMem(coll_addr, coll_vt))
            continue;
        if (!(flags30 & 0x20) || (flags30 & 0x02) || (flags31 & 0x20))
            continue;
        if (!verifyPausedVtablesLocked(eff_vt, coll_vt))
            continue;
        out[written++] = {effect_addr, coll_addr};
    }
    if (particles_base)
        *particles_base = paused_sim.particles_base;
    if (particles_size)
        *particles_size = paused_sim.particles_size;
    return written;
}
Diagnostics diagnostics() noexcept {
    std::scoped_lock lock(mutex);
    Diagnostics result;
    result.state = static_cast<std::uint32_t>(state);
    result.handles = static_cast<std::uint32_t>(std::count_if(
        particles.begin(), particles.end(), [](int particle) { return particle >= 0; }));
    result.starts = counts.starts;
    result.start_failures = counts.start_failures;
    result.frames = counts.frames;
    result.running_frames = counts.running_frames;
    result.resets = counts.resets;
    result.stop_disabled = counts.stops.disabled;
    result.stop_reconfigured = counts.stops.reconfigured;
    result.stop_seek = counts.stops.seek;
    result.stop_backward = counts.stops.backward;
    result.stop_invalid = counts.stops.invalid_config;
    result.stop_shutdown = counts.stops.shutdown;
    result.stop_create_failed = counts.stops.create_failed;
    result.state_changes = counts.state_changes;
    result.max_backward_delta = counts.max_backward_delta;
    return result;
}

}
