#pragma once
// Offline Source 2 map collision extractor and 4-floor top-down grid baker.
//
// VPK v2, compiled resource, and binary KV3 parsing rules are adapted from
// ValveResourceFormat (MIT License, Copyright (c) 2015 ValveResourceFormat
// Contributors) and SourceMVM (MIT License, Copyright (c) 2021 advancedfx.org,
// Copyright (c) 2026 Wockstajit (SOURCE:MVM)).
//
// Deadlock stores 99.8% of solid world geometry inside RnCompoundDesc_t
// (`m_compounds`) rather than top-level `m_meshes`. This baker streams shapes
// directly into a top-down grid without an intermediate CS2 vertex cap and
// separates street-deck wind obstacles from roof cover and multi-floor layers.

#include <array>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace dolly::map_grid {

inline constexpr int kFloorLayers = 4;
inline constexpr float kNoFloorZ = -1.0e6f;

struct MapGrid {
    uint32_t width = 0;
    uint32_t height = 0;
    float origin_x = 0.0f;
    float origin_y = 0.0f;
    float span_units = 0.0f;
    float cell_units = 0.0f;
    float world_z_p05 = 0.0f;
    float world_z_p95 = 0.0f;
    float street_z_median = 0.0f;

    // Topmost solid surface height per cell (filled with p05 where empty).
    std::vector<float> tops;
    std::vector<float> street_z;
    std::vector<uint8_t> air_map;
    std::vector<uint8_t> roof_cover;
    std::vector<std::array<float, kFloorLayers>> floor_z;
    std::vector<uint8_t> floor_slab_count;

    bool valid() const noexcept {
        const size_t n = static_cast<size_t>(width) * static_cast<size_t>(height);
        return width >= 8 && height >= 8 && cell_units > 0.0f && tops.size() == n &&
               street_z.size() == n && air_map.size() == n && roof_cover.size() == n &&
               floor_z.size() == n && floor_slab_count.size() == n;
    }

    float cell_center_x(uint32_t x) const noexcept {
        return origin_x + (static_cast<float>(x) + 0.5f) * cell_units;
    }

    float cell_center_y(uint32_t y) const noexcept {
        return origin_y + (static_cast<float>(y) + 0.5f) * cell_units;
    }

    bool is_solid(uint32_t x, uint32_t y) const noexcept {
        return air_map[static_cast<size_t>(y) * width + x] > 127u;
    }

    float openness_at(uint32_t x, uint32_t y) const noexcept {
        const uint8_t m = air_map[static_cast<size_t>(y) * width + x];
        return m > 127u ? 0.0f : static_cast<float>(m) / 127.0f;
    }
};

struct BakeStats {
    uint32_t compounds_seen = 0;
    uint32_t solid_hulls_extracted = 0;
    uint32_t solid_meshes_extracted = 0;
    uint32_t non_solid_shapes_skipped = 0;
    uint64_t vertices = 0;
    uint64_t triangles = 0;
    uint32_t nav_vertices = 0;
    uint32_t nav_triangles = 0;
    std::vector<uint32_t> included_ca_indices;
    std::array<float, 3> raw_bounds_min{};
    std::array<float, 3> raw_bounds_max{};
    float geometry_coverage_pct = 0.0f;
    float street_obstacle_pct = 0.0f;
    float roof_cover_pct = 0.0f;
    float multi_floor_2plus_pct = 0.0f;
    float multi_floor_3plus_pct = 0.0f;
    float multi_floor_4plus_pct = 0.0f;
    double extract_seconds = 0.0;
    double rasterize_seconds = 0.0;
    bool from_cache = false;
};

struct BakeOptions {
    uint32_t grid_n = 512;
    bool use_nav_refinement = true;
};

uint64_t compute_vpk_fingerprint(const std::filesystem::path& vpk_path);

bool bake_map_grid_from_vpk(const std::filesystem::path& vpk_path, const BakeOptions& opts,
                            MapGrid& out_grid, BakeStats* out_stats = nullptr,
                            std::string* out_error = nullptr);

bool save_map_grid_cache(const std::filesystem::path& cache_path, const MapGrid& grid,
                         uint64_t source_fingerprint, std::string* out_error = nullptr);

bool load_map_grid_cache(const std::filesystem::path& cache_path, MapGrid& out_grid,
                         uint64_t* out_fingerprint = nullptr, std::string* out_error = nullptr);

bool load_or_bake_map_grid(const std::filesystem::path& vpk_path,
                           const std::filesystem::path& cache_dir, const BakeOptions& opts,
                           MapGrid& out_grid, BakeStats* out_stats = nullptr,
                           std::string* out_error = nullptr);

float cover_above(const MapGrid& grid, float x, float y, float z) noexcept;

std::vector<float> bake_drift_potential(const MapGrid& grid, float wind_x, float wind_y,
                                        float wind_strength, uint32_t out_n,
                                        unsigned threads = 0);

void refine_floors_with_nav(std::vector<std::array<float, kFloorLayers>>& floors,
                            const std::vector<std::array<float, kFloorLayers>>& nav_floors,
                            uint32_t width, uint32_t height, float cell, unsigned threads = 0);

std::vector<uint8_t> wall_reach_mask(const MapGrid& grid, float reach_units);

bool write_map_grid_diagnostic_png(const std::filesystem::path& png_path, const MapGrid& grid,
                                   const BakeStats* stats = nullptr,
                                   std::string* out_error = nullptr);

bool write_png_rgba8(const std::filesystem::path& png_path, uint32_t width, uint32_t height,
                     const uint8_t* rgba, std::string* out_error = nullptr);

}
