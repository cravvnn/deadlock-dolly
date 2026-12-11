// Offline Source 2 map collision extractor and 4-floor top-down grid baker.
//
// VPK v2, compiled resource, binary KV3, and Rubikon physics extraction logic
// is adapted from ValveResourceFormat (MIT License, Copyright (c) 2015
// ValveResourceFormat Contributors) and SourceMVM (MIT License,
// Copyright (c) 2021 advancedfx.org, Copyright (c) 2026 Wockstajit (SOURCE:MVM)).
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
// The above copyright notice and this permission notice shall be included in
// all copies or substantial portions of the Software.

#include "dolly_map_grid.hpp"
#include "dolly_source2_kv3.hpp"
#include "dolly_zstd_lz4.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <limits>
#include <numeric>
#include <stdexcept>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <wincodec.h>
#endif

namespace dolly::map_grid {
namespace {

using Vec3 = std::array<float, 3>;

inline Vec3 operator-(const Vec3& a, const Vec3& b) noexcept {
    return {a[0] - b[0], a[1] - b[1], a[2] - b[2]};
}

inline Vec3 cross(const Vec3& a, const Vec3& b) noexcept {
    return {a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0]};
}

inline float dot(const Vec3& a, const Vec3& b) noexcept {
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

inline bool finite_vec3(const Vec3& v) noexcept {
    return std::isfinite(v[0]) && std::isfinite(v[1]) && std::isfinite(v[2]);
}

using namespace ::dolly::source2;

// -----------------------------------------------------------------------------
// Source 2 Nav Mesh Walkable Polygon Extractor (versions 35 and 36)
// Adapted from SourceMVM EnvironmentGroundFogMath.h (MIT License).

bool parse_nav_mesh(const uint8_t* data, size_t size, std::vector<Vec3>& out_verts,
                    std::vector<uint32_t>& out_tris) {
    out_verts.clear();
    out_tris.clear();
    if (!data || size < 32 || detail::read_u32_le(data) != 0xFEEDFACEu)
        return false;

    const size_t scan_end = std::min<size_t>(8192, size - 8);
    for (size_t table = 12; table < scan_end; ++table) {
        const uint32_t vcount = detail::read_u32_le(data + table);
        if (vcount < 3 || vcount > 4000000u)
            continue;
        const size_t verts_off = table + 4;
        const size_t polys_off = verts_off + static_cast<size_t>(vcount) * 12;
        if (polys_off + 4 > size)
            continue;
        const uint32_t pcount = detail::read_u32_le(data + polys_off);
        if (pcount < 1 || pcount > vcount * 4u)
            continue;

        bool good = true;
        const uint32_t probe_v = std::min<uint32_t>(vcount, 64u);
        for (uint32_t i = 0; i < probe_v; ++i) {
            Vec3 p{};
            std::memcpy(p.data(), data + verts_off + static_cast<size_t>(i) * 12, 12);
            if (!finite_vec3(p) || std::abs(p[0]) >= 65536.0f || std::abs(p[1]) >= 65536.0f ||
                std::abs(p[2]) >= 65536.0f) {
                good = false;
                break;
            }
        }
        if (!good)
            continue;

        std::vector<Vec3> verts(vcount);
        std::memcpy(verts.data(), data + verts_off, static_cast<size_t>(vcount) * 12);
        for (const auto& p : verts) {
            if (!finite_vec3(p) || std::abs(p[0]) >= 65536.0f || std::abs(p[1]) >= 65536.0f ||
                std::abs(p[2]) >= 65536.0f) {
                good = false;
                break;
            }
        }
        if (!good)
            continue;

        std::vector<uint32_t> tris;
        tris.reserve(static_cast<size_t>(pcount) * 6);
        size_t at = polys_off + 4;
        for (uint32_t i = 0; i < pcount && good; ++i) {
            if (at >= size) {
                good = false;
                break;
            }
            const uint32_t sides = data[at++];
            if (sides < 3 || sides > 64 || at + static_cast<size_t>(sides) * 4 + 4 > size) {
                good = false;
                break;
            }
            const uint32_t first = detail::read_u32_le(data + at);
            for (uint32_t k = 0; k < sides; ++k) {
                if (detail::read_u32_le(data + at + static_cast<size_t>(k) * 4) >= vcount) {
                    good = false;
                    break;
                }
            }
            if (!good)
                break;
            for (uint32_t k = 2; k < sides; ++k) {
                tris.push_back(first);
                tris.push_back(detail::read_u32_le(data + at + static_cast<size_t>(k - 1) * 4));
                tris.push_back(detail::read_u32_le(data + at + static_cast<size_t>(k) * 4));
            }
            at += static_cast<size_t>(sides) * 4 + 4;
        }
        if (!good)
            continue;

        out_verts = std::move(verts);
        out_tris = std::move(tris);
        return true;
    }
    return false;
}

// -----------------------------------------------------------------------------
// Solid Collision Attribute Filter & Streaming Rubikon Shape Walker

struct Pose {
    float m[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
    bool identity = true;

    Vec3 apply(const Vec3& p) const noexcept {
        if (identity)
            return p;
        return {p[0] * m[0] + p[1] * m[1] + p[2] * m[2] + m[3],
                p[0] * m[4] + p[1] * m[5] + p[2] * m[6] + m[7],
                p[0] * m[8] + p[1] * m[9] + p[2] * m[10] + m[11]};
    }
};

struct HullEdge {
    uint8_t next;
    uint8_t twin;
    uint8_t origin;
    uint8_t face;
};

bool is_excluded_tag(const std::string& lower_tag) {
    static constexpr const char* kExcludedSubstrings[] = {
        "clip", "sky", "window", "foliage", "passbullets", "ladder", "trigger", "water", "glass",
    };
    for (const char* sub : kExcludedSubstrings) {
        if (lower_tag.find(sub) != std::string::npos)
            return true;
    }
    return false;
}

std::vector<uint8_t> build_solid_ca_table(const Kv3& phys_root,
                                          std::vector<uint32_t>& included_indices) {
    included_indices.clear();
    const auto& attrs = phys_root["m_collisionAttributes"].arr;
    std::vector<uint8_t> solid(attrs.size(), 0);

    for (size_t ca = 0; ca < attrs.size(); ++ca) {
        const Kv3& a = attrs[ca];
        const std::string group = to_lower(a["m_CollisionGroupString"].str());
        const Kv3* tags = a.find("m_InteractAsStrings");
        if (!tags)
            tags = a.find("m_PhysicsTagStrings");

        bool excluded = false;
        bool has_solid_tag = false;
        bool has_any_tag = false;
        if (is_excluded_tag(group))
            excluded = true;
        if (tags && tags->type == Kv3::Type::Array) {
            for (const Kv3& t : tags->arr) {
                const std::string lt = to_lower(t.str());
                if (lt.empty())
                    continue;
                has_any_tag = true;
                if (is_excluded_tag(lt))
                    excluded = true;
                if (lt == "solid")
                    has_solid_tag = true;
            }
        }

        // Include plain Default (no specialized non-solid tags) or any non-excluded
        // attribute explicitly tagged "solid" (e.g. ConditionallySolid world walls).
        const bool is_plain_default = (group == "default") && !has_any_tag;
        if (!excluded && (is_plain_default || has_solid_tag)) {
            solid[ca] = 1;
            included_indices.push_back(static_cast<uint32_t>(ca));
        }
    }
    return solid;
}

struct WalkCounters {
    uint32_t compounds_seen = 0;
    uint32_t solid_hulls = 0;
    uint32_t solid_meshes = 0;
    uint32_t skipped_shapes = 0;
    uint64_t vertices = 0;
    uint64_t triangles = 0;
};

template <class TriFn>
void emit_hull(const Kv3Doc& doc, const Kv3& hull, const Pose& pose, bool is_solid,
               WalkCounters* counters, TriFn&& on_tri) {
    // Vertices: prefer m_VertexPositions (post-2023 Rubikon hull format), else m_Vertices
    const Kv3* vp_node = hull.find("m_VertexPositions");
    if (!vp_node)
        vp_node = hull.find("m_Vertices");
    const Kv3* ed_node = hull.find("m_Edges");
    const Kv3* fc_node = hull.find("m_Faces");
    if (!vp_node || !ed_node || !fc_node)
        return;

    if (!is_solid) {
        if (counters)
            counters->skipped_shapes++;
        return;
    }

    std::vector<Vec3> verts_fallback;
    const Vec3* vptr = nullptr;
    size_t vcount = 0;
    if (vp_node->type == Kv3::Type::Blob) {
        const uint8_t* bp = doc.blob_ptr(*vp_node);
        if (!bp || vp_node->blob_length < 36)
            return;
        vcount = vp_node->blob_length / 12;
        if (pose.identity) {
            vptr = reinterpret_cast<const Vec3*>(bp);
        } else {
            verts_fallback.resize(vcount);
            std::memcpy(verts_fallback.data(), bp, vcount * 12);
            for (Vec3& v : verts_fallback)
                v = pose.apply(v);
            vptr = verts_fallback.data();
        }
    } else if (vp_node->type == Kv3::Type::Array) {
        vcount = vp_node->arr.size();
        if (vcount < 3)
            return;
        verts_fallback.resize(vcount);
        for (size_t i = 0; i < vcount; ++i) {
            const Kv3& e = vp_node->arr[i];
            verts_fallback[i] = pose.apply({static_cast<float>(e.at(0).number()),
                                            static_cast<float>(e.at(1).number()),
                                            static_cast<float>(e.at(2).number())});
        }
        vptr = verts_fallback.data();
    } else {
        return;
    }

    std::vector<HullEdge> edges_fallback;
    const HullEdge* eptr = nullptr;
    size_t ecount = 0;
    if (ed_node->type == Kv3::Type::Blob) {
        const uint8_t* bp = doc.blob_ptr(*ed_node);
        if (!bp || ed_node->blob_length < 12)
            return;
        eptr = reinterpret_cast<const HullEdge*>(bp);
        ecount = ed_node->blob_length / 4;
    } else if (ed_node->type == Kv3::Type::Array) {
        ecount = ed_node->arr.size();
        edges_fallback.reserve(ecount);
        for (const Kv3& e : ed_node->arr) {
            edges_fallback.push_back({static_cast<uint8_t>(e["m_nNext"].integer()),
                                      static_cast<uint8_t>(e["m_nTwin"].integer()),
                                      static_cast<uint8_t>(e["m_nOrigin"].integer()),
                                      static_cast<uint8_t>(e["m_nFace"].integer())});
        }
        eptr = edges_fallback.data();
    } else {
        return;
    }

    std::vector<uint8_t> faces_fallback;
    const uint8_t* fptr = nullptr;
    size_t fcount = 0;
    if (fc_node->type == Kv3::Type::Blob) {
        fptr = doc.blob_ptr(*fc_node);
        fcount = fc_node->blob_length;
        if (!fptr || fcount < 4)
            return;
    } else if (fc_node->type == Kv3::Type::Array) {
        fcount = fc_node->arr.size();
        faces_fallback.reserve(fcount);
        for (const Kv3& f : fc_node->arr)
            faces_fallback.push_back(static_cast<uint8_t>(f["m_nEdge"].integer()));
        fptr = faces_fallback.data();
    } else {
        return;
    }

    uint64_t emitted_tris = 0;
    for (size_t fi = 0; fi < fcount; ++fi) {
        const uint8_t start = fptr[fi];
        if (start >= ecount)
            continue;
        const uint8_t o0 = eptr[start].origin;
        if (o0 >= vcount)
            continue;
        uint8_t edge = eptr[start].next;
        int steps = 0;
        while (edge != start && steps < 64) {
            if (edge >= ecount)
                break;
            const uint8_t nxt = eptr[edge].next;
            if (nxt == start || nxt >= ecount)
                break;
            const uint8_t o1 = eptr[edge].origin;
            const uint8_t o2 = eptr[nxt].origin;
            if (o1 < vcount && o2 < vcount) {
                on_tri(vptr[o0], vptr[o1], vptr[o2]);
                ++emitted_tris;
            }
            edge = nxt;
            ++steps;
        }
    }

    if (emitted_tris > 0 && counters) {
        counters->solid_hulls++;
        counters->vertices += vcount;
        counters->triangles += emitted_tris;
    }
}

template <class TriFn>
void emit_mesh(const Kv3Doc& doc, const Kv3& mesh, const Pose& pose, bool is_solid,
               WalkCounters* counters, TriFn&& on_tri) {
    const Kv3* vb_node = mesh.find("m_Vertices");
    const Kv3* tb_node = mesh.find("m_Triangles");
    if (!vb_node || !tb_node)
        return;

    if (!is_solid) {
        if (counters)
            counters->skipped_shapes++;
        return;
    }

    std::vector<Vec3> verts_fallback;
    const Vec3* vptr = nullptr;
    size_t vcount = 0;
    if (vb_node->type == Kv3::Type::Blob) {
        const uint8_t* bp = doc.blob_ptr(*vb_node);
        if (!bp || vb_node->blob_length < 36)
            return;
        vcount = vb_node->blob_length / 12;
        if (pose.identity) {
            vptr = reinterpret_cast<const Vec3*>(bp);
        } else {
            verts_fallback.resize(vcount);
            std::memcpy(verts_fallback.data(), bp, vcount * 12);
            for (Vec3& v : verts_fallback)
                v = pose.apply(v);
            vptr = verts_fallback.data();
        }
    } else if (vb_node->type == Kv3::Type::Array) {
        vcount = vb_node->arr.size();
        if (vcount < 3)
            return;
        verts_fallback.resize(vcount);
        for (size_t i = 0; i < vcount; ++i) {
            const Kv3& e = vb_node->arr[i];
            verts_fallback[i] = pose.apply({static_cast<float>(e.at(0).number()),
                                            static_cast<float>(e.at(1).number()),
                                            static_cast<float>(e.at(2).number())});
        }
        vptr = verts_fallback.data();
    } else {
        return;
    }

    std::vector<std::array<int32_t, 3>> tris_fallback;
    const std::array<int32_t, 3>* tptr = nullptr;
    size_t tcount = 0;
    if (tb_node->type == Kv3::Type::Blob) {
        const uint8_t* bp = doc.blob_ptr(*tb_node);
        if (!bp || tb_node->blob_length < 12)
            return;
        tptr = reinterpret_cast<const std::array<int32_t, 3>*>(bp);
        tcount = tb_node->blob_length / 12;
    } else if (tb_node->type == Kv3::Type::Array) {
        tcount = tb_node->arr.size();
        tris_fallback.reserve(tcount);
        for (const Kv3& t : tb_node->arr) {
            const Kv3& idx = t["m_nIndex"];
            tris_fallback.push_back({static_cast<int32_t>(idx.at(0).integer()),
                                     static_cast<int32_t>(idx.at(1).integer()),
                                     static_cast<int32_t>(idx.at(2).integer())});
        }
        tptr = tris_fallback.data();
    } else {
        return;
    }

    uint64_t emitted_tris = 0;
    for (size_t i = 0; i < tcount; ++i) {
        const int32_t i0 = tptr[i][0], i1 = tptr[i][1], i2 = tptr[i][2];
        if (i0 < 0 || i1 < 0 || i2 < 0 || static_cast<size_t>(i0) >= vcount ||
            static_cast<size_t>(i1) >= vcount || static_cast<size_t>(i2) >= vcount) {
            continue;
        }
        on_tri(vptr[i0], vptr[i1], vptr[i2]);
        ++emitted_tris;
    }

    if (emitted_tris > 0 && counters) {
        counters->solid_meshes++;
        counters->vertices += vcount;
        counters->triangles += emitted_tris;
    }
}

template <class TriFn>
void stream_solid_physics(const Kv3Doc& doc, const std::vector<uint8_t>& solid_ca,
                          WalkCounters* counters, TriFn&& on_tri) {
    const Kv3& phys = doc.root;

    std::vector<Pose> bind_poses;
    for (const Kv3& m : phys["m_bindPose"].arr) {
        Pose p;
        p.identity = true;
        static constexpr float kIdent[12] = {1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0};
        for (size_t k = 0; k < 12; ++k) {
            p.m[k] = static_cast<float>(m.at(k).number(kIdent[k]));
            if (std::abs(p.m[k] - kIdent[k]) > 1e-6f)
                p.identity = false;
        }
        bind_poses.push_back(p);
    }

    const auto ca_is_solid = [&](int64_t ca) -> bool {
        return ca >= 0 && static_cast<size_t>(ca) < solid_ca.size() &&
               solid_ca[static_cast<size_t>(ca)] != 0;
    };

    const auto& parts = phys["m_parts"].arr;
    for (size_t pi = 0; pi < parts.size(); ++pi) {
        const Kv3& shape = parts[pi]["m_rnShape"];
        if (shape.is_null())
            continue;
        const Pose pose = (pi < bind_poses.size()) ? bind_poses[pi] : Pose{};

        // 1) Top-level hulls
        for (const Kv3& d : shape["m_hulls"].arr) {
            const int64_t ca = d["m_nCollisionAttributeIndex"].integer(-1);
            const Kv3* h = d.find("m_Hull");
            if (h)
                emit_hull(doc, *h, pose, ca_is_solid(ca), counters, on_tri);
        }

        // 2) Top-level meshes
        for (const Kv3& d : shape["m_meshes"].arr) {
            const int64_t ca = d["m_nCollisionAttributeIndex"].integer(-1);
            const Kv3* m = d.find("m_Mesh");
            if (m)
                emit_mesh(doc, *m, pose, ca_is_solid(ca), counters, on_tri);
        }

        // 3) Deadlock m_compounds (RnCompoundDesc_t) — 99.8% of dl_midtown geometry!
        const Kv3* comps = shape.find("m_compounds");
        if (!comps)
            comps = shape.find("m_Compounds");
        if (comps && comps->type == Kv3::Type::Array) {
            for (const Kv3& cd : comps->arr) {
                if (counters)
                    counters->compounds_seen++;
                const int64_t comp_ca = cd["m_nCollisionAttributeIndex"].integer(-1);
                const Kv3* comp = cd.find("m_Compound");
                if (!comp)
                    comp = &cd;

                const Kv3* chulls = comp->find("m_Hulls");
                if (!chulls)
                    chulls = comp->find("m_hulls");
                if (chulls && chulls->type == Kv3::Type::Array) {
                    for (const Kv3& hd : chulls->arr) {
                        const Kv3* inner = hd.find("m_Hull");
                        const Kv3* ca_node = hd.find("m_nCollisionAttributeIndex");
                        const int64_t ca = ca_node ? ca_node->integer(comp_ca) : comp_ca;
                        emit_hull(doc, inner ? *inner : hd, pose, ca_is_solid(ca), counters,
                                  on_tri);
                    }
                }

                const Kv3* cmeshes = comp->find("m_Meshes");
                if (!cmeshes)
                    cmeshes = comp->find("m_meshes");
                if (cmeshes && cmeshes->type == Kv3::Type::Array) {
                    for (const Kv3& md : cmeshes->arr) {
                        const Kv3* inner = md.find("m_Mesh");
                        const Kv3* ca_node = md.find("m_nCollisionAttributeIndex");
                        const int64_t ca = ca_node ? ca_node->integer(comp_ca) : comp_ca;
                        emit_mesh(doc, inner ? *inner : md, pose, ca_is_solid(ca), counters,
                                  on_tri);
                    }
                }
            }
        }
    }
}

// -----------------------------------------------------------------------------
// Compact Per-Cell Multi-Floor Tracker (keeps highest 3 + lowest 1 after merge)

struct ColumnFloors {
    static constexpr int kCap = 8;
    float z[kCap] = {kNoFloorZ, kNoFloorZ, kNoFloorZ, kNoFloorZ,
                     kNoFloorZ, kNoFloorZ, kNoFloorZ, kNoFloorZ};
    uint8_t count = 0;

    void insert(float h, float same_floor = 24.0f) noexcept {
        // If within same_floor of an existing entry, keep the higher top surface.
        for (int i = 0; i < count; ++i) {
            if (std::abs(z[i] - h) < same_floor) {
                if (h > z[i])
                    z[i] = h;
                return;
            }
        }
        if (count < kCap) {
            z[count++] = h;
            return;
        }
        // Evict one middle entry while preserving highest and lowest extremes.
        std::sort(z, z + count, [](float a, float b) { return a > b; });
        if (h > z[kCap - 2] || h < z[kCap - 1]) {
            z[kCap - 2] = h;
        }
    }

    std::array<float, kFloorLayers> finalize(float same_floor = 24.0f) const noexcept {
        std::array<float, kFloorLayers> out;
        out.fill(kNoFloorZ);
        if (count == 0)
            return out;
        float tmp[kCap];
        std::memcpy(tmp, z, sizeof(float) * count);
        std::sort(tmp, tmp + count, [](float a, float b) { return a > b; });

        float merged[kCap];
        int m = 0;
        float last = tmp[0];
        merged[m++] = last;
        for (int i = 1; i < count; ++i) {
            if (last - tmp[i] >= same_floor)
                merged[m++] = tmp[i];
            last = tmp[i];
        }
        if (m <= kFloorLayers) {
            for (int i = 0; i < m; ++i)
                out[i] = merged[i];
        } else {
            for (int i = 0; i < kFloorLayers - 1; ++i)
                out[i] = merged[i];
            out[kFloorLayers - 1] = merged[m - 1];
        }
        return out;
    }
};

float percentile_value(std::vector<float>& values, double p) {
    if (values.empty())
        return 0.0f;
    const double idx_f = std::clamp(p, 0.0, 1.0) * static_cast<double>(values.size() - 1);
    const size_t idx = static_cast<size_t>(idx_f);
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(idx),
                     values.end());
    return values[idx];
}

// Rasterizes a single triangle's upward/sloped XY coverage analytically.
template <class CellFn>
void rasterize_triangle_xy(const Vec3& a, const Vec3& b, const Vec3& c, float origin_x,
                           float origin_y, float cell, uint32_t grid_n, CellFn&& on_cell) noexcept {
    const float inv_cell = 1.0f / cell;
    const float min_x = std::min({a[0], b[0], c[0]});
    const float max_x = std::max({a[0], b[0], c[0]});
    const float min_y = std::min({a[1], b[1], c[1]});
    const float max_y = std::max({a[1], b[1], c[1]});

    const int i0 = std::max(0, static_cast<int>(std::floor((min_x - origin_x) * inv_cell)));
    const int i1 = std::min(static_cast<int>(grid_n) - 1,
                            static_cast<int>(std::floor((max_x - origin_x) * inv_cell)));
    const int j0 = std::max(0, static_cast<int>(std::floor((min_y - origin_y) * inv_cell)));
    const int j1 = std::min(static_cast<int>(grid_n) - 1,
                            static_cast<int>(std::floor((max_y - origin_y) * inv_cell)));
    if (i0 > i1 || j0 > j1)
        return;

    const float area2 = (b[0] - a[0]) * (c[1] - a[1]) - (b[1] - a[1]) * (c[0] - a[0]);
    bool hit_any = false;
    if (std::abs(area2) > 1e-3f) {
        const float inv_area2 = 1.0f / area2;
        for (int j = j0; j <= j1; ++j) {
            const float py = origin_y + (static_cast<float>(j) + 0.5f) * cell;
            for (int i = i0; i <= i1; ++i) {
                const float px = origin_x + (static_cast<float>(i) + 0.5f) * cell;
                const float wa =
                    ((c[0] - b[0]) * (py - b[1]) - (c[1] - b[1]) * (px - b[0])) * inv_area2;
                const float wb =
                    ((a[0] - c[0]) * (py - c[1]) - (a[1] - c[1]) * (px - c[0])) * inv_area2;
                const float wc = 1.0f - wa - wb;
                if (wa >= -1e-4f && wb >= -1e-4f && wc >= -1e-4f) {
                    const float z = wa * a[2] + wb * b[2] + wc * c[2];
                    on_cell(static_cast<uint32_t>(i), static_cast<uint32_t>(j), z);
                    hit_any = true;
                }
            }
        }
    }

    if (!hit_any) {
        const float cx = (a[0] + b[0] + c[0]) * (1.0f / 3.0f);
        const float cy = (a[1] + b[1] + c[1]) * (1.0f / 3.0f);
        const float cz = (a[2] + b[2] + c[2]) * (1.0f / 3.0f);
        const int gx = static_cast<int>(std::floor((cx - origin_x) * inv_cell));
        const int gy = static_cast<int>(std::floor((cy - origin_y) * inv_cell));
        if (gx >= 0 && gx < static_cast<int>(grid_n) && gy >= 0 && gy < static_cast<int>(grid_n))
            on_cell(static_cast<uint32_t>(gx), static_cast<uint32_t>(gy), cz);
    }
}

// Rasterizes a vertical wall triangle (|nz| < 0.55) by sampling along its XY edges/interior
// so thin vertical slabs never slip between cell centers.
template <class CellFn>
void rasterize_wall_triangle(const Vec3& a, const Vec3& b, const Vec3& c, float origin_x,
                             float origin_y, float cell, uint32_t grid_n,
                             CellFn&& on_cell) noexcept {
    const float inv_cell = 1.0f / cell;
    const auto emit_pt = [&](float x, float y, float z) {
        const int gx = static_cast<int>(std::floor((x - origin_x) * inv_cell));
        const int gy = static_cast<int>(std::floor((y - origin_y) * inv_cell));
        if (gx >= 0 && gx < static_cast<int>(grid_n) && gy >= 0 && gy < static_cast<int>(grid_n))
            on_cell(static_cast<uint32_t>(gx), static_cast<uint32_t>(gy), z);
    };

    const auto edge_len = [](const Vec3& p, const Vec3& q) {
        const float dx = p[0] - q[0], dy = p[1] - q[1], dz = p[2] - q[2];
        return std::sqrt(dx * dx + dy * dy + dz * dz);
    };
    const float max_e = std::max({edge_len(a, b), edge_len(b, c), edge_len(c, a)});

    int subdiv = 1;
    if (max_e >= cell * 18.0f)
        subdiv = 20;
    else if (max_e >= cell * 8.0f)
        subdiv = 12;
    else if (max_e >= cell * 2.5f)
        subdiv = 6;
    else if (max_e >= cell * 0.8f)
        subdiv = 3;

    if (subdiv == 1) {
        emit_pt(a[0], a[1], a[2]);
        emit_pt(b[0], b[1], b[2]);
        emit_pt(c[0], c[1], c[2]);
        emit_pt((a[0] + b[0] + c[0]) / 3.0f, (a[1] + b[1] + c[1]) / 3.0f,
                (a[2] + b[2] + c[2]) / 3.0f);
        return;
    }

    const float inv_s = 1.0f / static_cast<float>(subdiv);
    for (int i = 0; i <= subdiv; ++i) {
        const float u = static_cast<float>(i) * inv_s;
        for (int j = 0; j <= subdiv - i; ++j) {
            const float v = static_cast<float>(j) * inv_s;
            const float w = 1.0f - u - v;
            emit_pt(a[0] * u + b[0] * v + c[0] * w, a[1] * u + b[1] * v + c[1] * w,
                    a[2] * u + b[2] * v + c[2] * w);
        }
    }
}

// Runs fn(y0, y1) over [0, rows) split into contiguous row ranges on up to `threads` threads
// (0: the hardware's, at most 8). Each range writes only its own rows, so the result is the
// same for any thread count.
template <typename Fn> void for_row_ranges(uint32_t rows, unsigned threads, Fn&& fn) {
    unsigned workers = threads ? threads : std::min(8u, std::max(1u, std::thread::hardware_concurrency()));
    workers = std::max(1u, std::min<unsigned>(workers, std::max(1u, rows / 16u)));
    if (workers <= 1) {
        fn(0u, rows);
        return;
    }
    std::vector<std::thread> pool;
    std::vector<std::pair<uint32_t, uint32_t>> inline_ranges;
    const auto range = [&](unsigned i) {
        return std::make_pair(uint32_t(uint64_t(rows) * i / workers),
                              uint32_t(uint64_t(rows) * (i + 1) / workers));
    };
    for (unsigned i = 1; i < workers; ++i) {
        const auto r = range(i);
        try {
            pool.emplace_back([&fn, r] { fn(r.first, r.second); });
        } catch (...) {
            inline_ranges.push_back(r); // no thread: run it here
        }
    }
    const auto first = range(0);
    fn(first.first, first.second);
    for (const auto& r : inline_ranges)
        fn(r.first, r.second);
    for (auto& t : pool)
        t.join();
}

void refine_floors_with_nav_impl(std::vector<std::array<float, kFloorLayers>>& floors,
                                 const std::vector<std::array<float, kFloorLayers>>& nav_floors,
                                 uint32_t width, uint32_t height, float cell, unsigned threads) {
    constexpr float kNavReach = 48.0f;
    constexpr float kNavHeight = 24.0f;
    const auto is_floor = [](float h) { return h > kNoFloorZ * 0.5f; };

    struct Offset {
        int dx, dy;
        float dist;
    };
    std::vector<Offset> offsets;
    const int reach = std::max(0, static_cast<int>(std::ceil(kNavReach / cell)));
    for (int dy = -reach; dy <= reach; ++dy) {
        for (int dx = -reach; dx <= reach; ++dx) {
            const float d = std::sqrt(static_cast<float>(dx * dx + dy * dy)) * cell;
            if (d <= kNavReach)
                offsets.push_back({dx, dy, d});
        }
    }
    std::sort(offsets.begin(), offsets.end(),
              [](const Offset& a, const Offset& b) { return a.dist < b.dist; });

    std::vector<std::array<float, kFloorLayers>> out(floors.size());
    // Each cell reads only its own floors and the (read-only) nav floors around it, and
    // writes only its own output: rows split over threads give identical results.
    for_row_ranges(height, threads, [&](uint32_t y_begin, uint32_t y_end) {
    for (uint32_t y = y_begin; y < y_end; ++y) {
        for (uint32_t x = 0; x < width; ++x) {
            const size_t idx = static_cast<size_t>(y) * width + x;
            ColumnFloors col;
            for (float h : floors[idx]) {
                if (!is_floor(h))
                    continue;
                bool walked = false;
                for (const auto& o : offsets) {
                    const int nx = static_cast<int>(x) + o.dx;
                    const int ny = static_cast<int>(y) + o.dy;
                    if (nx < 0 || ny < 0 || nx >= static_cast<int>(width) ||
                        ny >= static_cast<int>(height))
                        continue;
                    for (float g : nav_floors[static_cast<size_t>(ny) * width + nx]) {
                        if (is_floor(g) && std::abs(g - h) <= kNavHeight + o.dist * 0.25f) {
                            walked = true;
                            break;
                        }
                    }
                    if (walked)
                        break;
                }
                if (walked)
                    col.insert(h, 24.0f);
            }
            for (float g : nav_floors[idx]) {
                if (!is_floor(g))
                    continue;
                bool covered = false;
                for (int k = 0; k < col.count; ++k) {
                    if (std::abs(col.z[k] - g) <= kNavHeight) {
                        covered = true;
                        break;
                    }
                }
                if (!covered)
                    col.insert(g, 24.0f);
            }
            out[idx] = col.finalize(24.0f);
        }
    }
    });
    floors.swap(out);
}

// -----------------------------------------------------------------------------
// Compact `.dmapgrid` Cache Serialization

constexpr char kCacheMagic[8] = {'D', 'M', 'A', 'P', 'G', 'R', 'D', '1'};
// Bump whenever bake output changes so stale caches are rebaked instead of reused.
constexpr uint32_t kCacheVersion = 2;

#pragma pack(push, 1)
struct CacheHeader {
    char magic[8];
    uint32_t version;
    uint32_t flags; // bit 0: 1 = float32 heights, 0 = int16 0.5u fixed-point heights
    uint64_t source_fingerprint;
    uint32_t width;
    uint32_t height;
    float origin_x;
    float origin_y;
    float span_units;
    float cell_units;
    float world_z_p05;
    float world_z_p95;
    float street_z_median;
    uint32_t reserved;
};
#pragma pack(pop)

inline int16_t pack_height_i16(float z) noexcept {
    if (z <= kNoFloorZ * 0.5f)
        return std::numeric_limits<int16_t>::min();
    const float q = std::clamp(std::round(z * 2.0f), -32767.0f, 32767.0f);
    return static_cast<int16_t>(q);
}

inline float unpack_height_i16(int16_t q) noexcept {
    if (q == std::numeric_limits<int16_t>::min())
        return kNoFloorZ;
    return static_cast<float>(q) * 0.5f;
}

// Heights within +-16000u are cached as 0.5u fixed point; larger maps keep floats.
bool cache_uses_f32(const MapGrid& grid) noexcept {
    const size_t n = static_cast<size_t>(grid.width) * static_cast<size_t>(grid.height);
    for (size_t i = 0; i < n; ++i) {
        if (std::abs(grid.tops[i]) > 16000.0f || std::abs(grid.street_z[i]) > 16000.0f)
            return true;
        for (float h : grid.floor_z[i])
            if (h > kNoFloorZ * 0.5f && std::abs(h) > 16000.0f)
                return true;
    }
    return false;
}

// Give a freshly baked grid exactly the heights a later cache load returns, so
// the first session with a map renders the same as every following one.
void quantize_like_cache(MapGrid& grid) noexcept {
    if (!grid.valid() || cache_uses_f32(grid))
        return;
    const auto round_trip = [](float& h) { h = unpack_height_i16(pack_height_i16(h)); };
    for (float& h : grid.tops)
        round_trip(h);
    for (float& h : grid.street_z)
        round_trip(h);
    for (auto& layers : grid.floor_z)
        for (float& h : layers)
            round_trip(h);
}

} // namespace

void refine_floors_with_nav(std::vector<std::array<float, kFloorLayers>>& floors,
                            const std::vector<std::array<float, kFloorLayers>>& nav_floors,
                            uint32_t width, uint32_t height, float cell, unsigned threads) {
    if (floors.size() != size_t(width) * height || nav_floors.size() != floors.size())
        return;
    refine_floors_with_nav_impl(floors, nav_floors, width, height, cell, threads);
}

uint64_t compute_vpk_fingerprint(const std::filesystem::path& vpk_path) {
    std::ifstream in(vpk_path, std::ios::binary | std::ios::ate);
    if (!in)
        return 0;
    const uint64_t file_size = static_cast<uint64_t>(in.tellg());
    in.seekg(0);
    std::vector<uint8_t> buf(static_cast<size_t>(std::min<uint64_t>(file_size, 131072u)));
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    uint64_t h = fnv1a_64(&file_size, sizeof(file_size));
    h = fnv1a_64(buf.data(), static_cast<size_t>(in.gcount()), h);
    return h;
}

bool bake_map_grid_from_vpk(const std::filesystem::path& vpk_path, const BakeOptions& opts,
                            MapGrid& out_grid, BakeStats* out_stats, std::string* out_error) {
    try {
        const auto t0 = std::chrono::steady_clock::now();
        const uint32_t grid_n = std::clamp(opts.grid_n, 64u, 2048u);

        VpkReader vpk(vpk_path);
        const std::string map_name = to_lower(vpk_path.stem().string());

        // Locate world physics resource (prefer world_physics.vmdl_c PHYS block, fallback vphys_c)
        std::vector<uint8_t> phys_res_bytes;
        std::string phys_path = "maps/" + map_name + "/world_physics.vmdl_c";
        bool is_vphys = false;
        if (!vpk.read(phys_path, phys_res_bytes)) {
            phys_path = vpk.find_first_matching("/world_physics.vmdl_c");
            if (phys_path.empty() || !vpk.read(phys_path, phys_res_bytes)) {
                phys_path = "maps/" + map_name + "/world_physics.vphys_c";
                if (!vpk.read(phys_path, phys_res_bytes)) {
                    phys_path = vpk.find_first_matching("/world_physics.vphys_c");
                    if (phys_path.empty() || !vpk.read(phys_path, phys_res_bytes))
                        throw std::runtime_error("no world_physics resource found in VPK");
                }
                is_vphys = true;
            }
        }

        CompiledResource res(std::move(phys_res_bytes));
        Kv3Doc phys_doc;
        if (is_vphys) {
            const ResourceBlock* data_blk = res.find_block("DATA");
            if (!data_blk)
                throw std::runtime_error("vphys_c has no DATA block");
            phys_doc = res.decode_kv3_block(*data_blk);
        } else {
            const ResourceBlock* phys_blk = res.find_block("PHYS");
            if (!phys_blk) {
                const ResourceBlock* ctrl_blk = res.find_block("CTRL");
                if (ctrl_blk) {
                    const Kv3Doc ctrl = res.decode_kv3_block(*ctrl_blk);
                    const int64_t idx =
                        ctrl.root["embedded_physics"]["phys_data_block"].integer(-1);
                    if (idx >= 0 && static_cast<size_t>(idx) < res.blocks().size())
                        phys_blk = &res.blocks()[static_cast<size_t>(idx)];
                }
            }
            if (!phys_blk)
                throw std::runtime_error("world_physics.vmdl_c has no PHYS block");
            phys_doc = res.decode_kv3_block(*phys_blk);
        }

        // Optional nav mesh from maps/<map>.nav
        std::vector<Vec3> nav_verts;
        std::vector<uint32_t> nav_tris;
        if (opts.use_nav_refinement) {
            std::vector<uint8_t> nav_bytes;
            std::string nav_path = "maps/" + map_name + ".nav";
            if (!vpk.read(nav_path, nav_bytes)) {
                nav_path = vpk.find_first_matching(".nav");
                if (!nav_path.empty())
                    vpk.read(nav_path, nav_bytes);
            }
            if (!nav_bytes.empty())
                parse_nav_mesh(nav_bytes.data(), nav_bytes.size(), nav_verts, nav_tris);
        }

        std::vector<uint32_t> included_ca;
        const std::vector<uint8_t> solid_ca = build_solid_ca_table(phys_doc.root, included_ca);
        if (included_ca.empty())
            throw std::runtime_error("no solid collision attributes found in world_physics");

        const auto t1 = std::chrono::steady_clock::now();

        // Pass 1: Stream all solid shapes to compute raw bounds, exact shape/vert/tri counts,
        // and subsampled centroids for playable core percentile bounds.
        WalkCounters counters;
        Vec3 raw_min = {1e30f, 1e30f, 1e30f};
        Vec3 raw_max = {-1e30f, -1e30f, -1e30f};
        std::vector<float> sample_cx, sample_cy, sample_up_z;
        sample_cx.reserve(256000);
        sample_cy.reserve(256000);
        sample_up_z.reserve(128000);
        uint64_t valid_tri_idx = 0;

        stream_solid_physics(phys_doc, solid_ca, &counters,
                             [&](const Vec3& a, const Vec3& b, const Vec3& c) {
                                 for (const Vec3& v : {a, b, c}) {
                                     raw_min[0] = std::min(raw_min[0], v[0]);
                                     raw_min[1] = std::min(raw_min[1], v[1]);
                                     raw_min[2] = std::min(raw_min[2], v[2]);
                                     raw_max[0] = std::max(raw_max[0], v[0]);
                                     raw_max[1] = std::max(raw_max[1], v[1]);
                                     raw_max[2] = std::max(raw_max[2], v[2]);
                                 }
                                 const Vec3 cr = cross(b - a, c - a);
                                 const float area2_sq = dot(cr, cr);
                                 if (area2_sq <= 1e-4f)
                                     return;
                                 const uint64_t ti = valid_tri_idx++;
                                 // Subsample every 4th triangle past 200k to keep percentile calculation < 5 ms.
                                 if (ti < 200000 || (ti & 3u) == 0) {
                                     const float cx = (a[0] + b[0] + c[0]) * (1.0f / 3.0f);
                                     const float cy = (a[1] + b[1] + c[1]) * (1.0f / 3.0f);
                                     const float cz = (a[2] + b[2] + c[2]) * (1.0f / 3.0f);
                                     sample_cx.push_back(cx);
                                     sample_cy.push_back(cy);
                                     const float nz = cr[2] / std::sqrt(area2_sq);
                                     if (nz > 0.65f)
                                         sample_up_z.push_back(cz);
                                 }
                             });

        if (valid_tri_idx == 0)
            throw std::runtime_error("no solid triangles extracted from world_physics");

        const float lo_x = percentile_value(sample_cx, 0.005) - 256.0f;
        const float hi_x = percentile_value(sample_cx, 0.995) + 256.0f;
        const float lo_y = percentile_value(sample_cy, 0.005) - 256.0f;
        const float hi_y = percentile_value(sample_cy, 0.995) + 256.0f;
        const float span = std::max({hi_x - lo_x, hi_y - lo_y, 256.0f});
        const float mid_x = 0.5f * (lo_x + hi_x);
        const float mid_y = 0.5f * (lo_y + hi_y);
        const float origin_x = mid_x - 0.5f * span;
        const float origin_y = mid_y - 0.5f * span;
        const float cell = span / static_cast<float>(grid_n);

        const float up_z_p01 =
            sample_up_z.empty() ? raw_min[2] : percentile_value(sample_up_z, 0.01);

        // Adaptive playable street-deck band:
        // Uses nav mesh main-lane elevation band (p05..p80) so high rooftop trim and
        // underground subway/pit slabs never invert building-core vs street detection.
        float street_band_lo = -64.0f;
        float street_band_hi = 620.0f;
        if (!nav_verts.empty()) {
            std::vector<float> nav_z;
            nav_z.reserve(nav_verts.size());
            for (const Vec3& v : nav_verts)
                nav_z.push_back(v[2]);
            const float np05 = percentile_value(nav_z, 0.05);
            const float np80 = percentile_value(nav_z, 0.80);
            street_band_lo = std::min(np05 - 64.0f, -64.0f);
            street_band_hi = np80 + 140.0f;
        } else if (!sample_up_z.empty()) {
            street_band_lo = percentile_value(sample_up_z, 0.08) - 64.0f;
            street_band_hi = percentile_value(sample_up_z, 0.72) + 160.0f;
        }

        // Pass 2: Stream solid triangles directly into tops, street_max, stacked slabs, and 4-floor
        // height columns.
        const size_t total_cells = static_cast<size_t>(grid_n) * static_cast<size_t>(grid_n);
        std::vector<float> tops(total_cells, -1e9f);
        std::vector<float> street_max(total_cells, -1e9f);
        std::vector<uint32_t> floor_slab_mask(total_cells, 0);
        std::vector<ColumnFloors> col_floors(total_cells);

        stream_solid_physics(
            phys_doc, solid_ca, nullptr, [&](const Vec3& a, const Vec3& b, const Vec3& c) {
                const Vec3 cr = cross(b - a, c - a);
                const float area2_sq = dot(cr, cr);
                if (area2_sq <= 1e-4f)
                    return;
                const float nz = cr[2] / std::sqrt(area2_sq);

                const auto record_cell = [&](uint32_t gx, uint32_t gy, float z) {
                    const size_t idx = static_cast<size_t>(gy) * grid_n + gx;
                    if (z > tops[idx])
                        tops[idx] = z;
                    if (nz > 0.72f && z >= street_band_lo && z <= street_band_hi) {
                        if (z > street_max[idx])
                            street_max[idx] = z;
                    }
                    if (nz > 0.65f) {
                        const int bin =
                            std::clamp(static_cast<int>(std::floor((z - up_z_p01) / 96.0f)), 0, 31);
                        floor_slab_mask[idx] |= (1u << static_cast<uint32_t>(bin));
                        col_floors[idx].insert(z, 24.0f);
                    }
                };

                if (std::abs(nz) >= 0.55f) {
                    rasterize_triangle_xy(a, b, c, origin_x, origin_y, cell, grid_n, record_cell);
                } else {
                    rasterize_wall_triangle(a, b, c, origin_x, origin_y, cell, grid_n, record_cell);
                }
            });

        // Compute tops p05/p95 and street_z_median
        std::vector<float> valid_tops, valid_streets;
        valid_tops.reserve(total_cells);
        valid_streets.reserve(total_cells);
        size_t geo_cells = 0;
        for (size_t i = 0; i < total_cells; ++i) {
            if (tops[i] > -1e8f) {
                valid_tops.push_back(tops[i]);
                ++geo_cells;
            }
            if (street_max[i] > -1e8f)
                valid_streets.push_back(street_max[i]);
        }

        const float world_z_p05 = valid_tops.empty() ? 0.0f : percentile_value(valid_tops, 0.05);
        const float world_z_p95 = valid_tops.empty() ? 512.0f : percentile_value(valid_tops, 0.95);
        const float street_med =
            valid_streets.empty() ? world_z_p05 : percentile_value(valid_streets, 0.50);

        std::vector<float> tops_filled(total_cells);
        std::vector<float> street_z(total_cells);
        for (size_t i = 0; i < total_cells; ++i) {
            tops_filled[i] = (tops[i] > -1e8f) ? tops[i] : world_z_p05;
            street_z[i] = (street_max[i] > -1e8f) ? street_max[i] : street_med;
        }

        // Skybridge-immune street deck: the highest in-band surface under a bridge or
        // overpass is the deck, not the street. Pool street_max over a ~1000u window (wider
        // than any bridge) and take a low percentile as the local street reference, so decks
        // and walkways covering most of the window still do not lift it. Each cell then takes
        // the highest floor within [ref - 120, ref + 140]; the lower bound keeps subway and
        // pit slabs below the street from being chosen.
        std::vector<float> wall_band_hi(total_cells, 0.0f);
        {
            constexpr float kRefPercentile = 0.20f;
            constexpr float kBelowRef = 120.0f;
            constexpr float kAboveRef = 140.0f;
            const uint32_t block = std::max(1u, static_cast<uint32_t>(std::lround(320.0f / cell)));
            const uint32_t nb = (grid_n + block - 1) / block;
            std::vector<float> block_ref(static_cast<size_t>(nb) * nb, -1e9f);
            std::vector<float> pool;
            for (uint32_t by = 0; by < nb; ++by) {
                for (uint32_t bx = 0; bx < nb; ++bx) {
                    pool.clear();
                    const uint32_t x0 = bx > 0 ? (bx - 1) * block : 0;
                    const uint32_t y0 = by > 0 ? (by - 1) * block : 0;
                    const uint32_t x1 = std::min(grid_n, (bx + 2) * block);
                    const uint32_t y1 = std::min(grid_n, (by + 2) * block);
                    for (uint32_t y = y0; y < y1; ++y)
                        for (uint32_t x = x0; x < x1; ++x) {
                            const float s = street_max[static_cast<size_t>(y) * grid_n + x];
                            if (s > -1e8f)
                                pool.push_back(s);
                        }
                    if (!pool.empty())
                        block_ref[static_cast<size_t>(by) * nb + bx] =
                            percentile_value(pool, kRefPercentile);
                }
            }
            for (uint32_t y = 0; y < grid_n; ++y) {
                for (uint32_t x = 0; x < grid_n; ++x) {
                    const size_t i = static_cast<size_t>(y) * grid_n + x;
                    if (street_max[i] <= -1e8f)
                        continue;
                    const float ref = block_ref[static_cast<size_t>(y / block) * nb + x / block];
                    if (ref <= -1e8f)
                        continue;
                    float best = -1e9f;
                    const ColumnFloors& cf = col_floors[i];
                    for (int k = 0; k < cf.count; ++k) {
                        const float z = cf.z[k];
                        if (z >= ref - kBelowRef && z <= ref + kAboveRef && z > best)
                            best = z;
                    }
                    if (best > -1e8f)
                        street_z[i] = best;
                }
            }
            // Wind-band ceiling per cell: stop below the next floor above the street so deck
            // railings over an open street are not taken for street-level walls. Keep at least
            // 100u of band, since wall triangles are point-sampled.
            for (size_t i = 0; i < total_cells; ++i) {
                const float sz = street_z[i];
                float ceil_z = 1e9f;
                const ColumnFloors& cf = col_floors[i];
                for (int k = 0; k < cf.count; ++k)
                    if (cf.z[k] > sz + 60.0f && cf.z[k] < ceil_z)
                        ceil_z = cf.z[k];
                wall_band_hi[i] = std::max(std::min(sz + 190.0f, ceil_z - 16.0f), sz + 100.0f);
            }
        }

        // Pass 3: Tunnel- and skybridge-immune vertical wall detection inside local playable
        // wind band [street_z + 28u, wall_band_hi], at most street_z + 190u.
        std::vector<uint8_t> wall_hit(total_cells, 0);
        stream_solid_physics(
            phys_doc, solid_ca, nullptr, [&](const Vec3& a, const Vec3& b, const Vec3& c) {
                const Vec3 cr = cross(b - a, c - a);
                const float area2_sq = dot(cr, cr);
                if (area2_sq <= 1e-4f)
                    return;
                const float nz = cr[2] / std::sqrt(area2_sq);
                if (std::abs(nz) >= 0.55f)
                    return;

                rasterize_wall_triangle(a, b, c, origin_x, origin_y, cell, grid_n,
                                        [&](uint32_t gx, uint32_t gy, float z) {
                                            const size_t idx =
                                                static_cast<size_t>(gy) * grid_n + gx;
                                            const float sz = street_z[idx];
                                            if (z >= sz + 28.0f && z <= wall_band_hi[idx])
                                                wall_hit[idx] = 1;
                                        });
            });

        // Finalize 4-layer walkable floors + optional .nav refinement
        std::vector<std::array<float, kFloorLayers>> floor_z(total_cells);
        for (size_t i = 0; i < total_cells; ++i)
            floor_z[i] = col_floors[i].finalize(24.0f);

        if (!nav_tris.empty()) {
            std::vector<ColumnFloors> nav_cols(total_cells);
            for (size_t t = 0; t + 2 < nav_tris.size(); t += 3) {
                Vec3 a = nav_verts[nav_tris[t]];
                Vec3 b = nav_verts[nav_tris[t + 1]];
                Vec3 c = nav_verts[nav_tris[t + 2]];
                Vec3 cr = cross(b - a, c - a);
                if (cr[2] < 0.0f) {
                    std::swap(b, c);
                    cr = cross(b - a, c - a);
                }
                const float len = std::sqrt(dot(cr, cr));
                if (len < 1e-5f || cr[2] < 0.02f * len)
                    continue;
                rasterize_triangle_xy(a, b, c, origin_x, origin_y, cell, grid_n,
                                      [&](uint32_t gx, uint32_t gy, float z) {
                                          nav_cols[static_cast<size_t>(gy) * grid_n + gx].insert(
                                              z, 24.0f);
                                      });
            }
            std::vector<std::array<float, kFloorLayers>> nav_floors(total_cells);
            for (size_t i = 0; i < total_cells; ++i)
                nav_floors[i] = nav_cols[i].finalize(24.0f);
            refine_floors_with_nav_impl(floor_z, nav_floors, grid_n, grid_n, cell, 0);
        }

        // Building cores, roof cover, and summed-area table openness
        const float core_threshold = std::max(street_band_hi - 60.0f, street_med + 176.0f);
        std::vector<uint8_t> solid_wall(total_cells, 0);
        std::vector<uint8_t> roof_cover(total_cells, 0);
        std::vector<uint8_t> floor_slab_count(total_cells, 0);

        size_t solid_cells = 0, roof_cells = 0;
        size_t mf2 = 0, mf3 = 0, mf4 = 0;

        for (size_t i = 0; i < total_cells; ++i) {
            const bool has_geo = tops[i] > -1e8f;
            const bool has_street = street_max[i] > -1e8f;
            const bool building_core = has_geo && !has_street && (tops_filled[i] > core_threshold);
            const bool is_solid = (wall_hit[i] != 0) || building_core;
            const bool is_roof =
                has_geo &&
                (building_core || (has_street && (tops_filled[i] - street_z[i]) > 140.0f));

            solid_wall[i] = is_solid ? 1u : 0u;
            roof_cover[i] = is_roof ? 255u : 0u;
            if (is_solid)
                ++solid_cells;
            if (is_roof)
                ++roof_cells;

            // Popcount of 96u slab mask
            uint32_t m = floor_slab_mask[i];
            uint32_t cnt = 0;
            while (m) {
                m &= (m - 1u);
                ++cnt;
            }
            floor_slab_count[i] = static_cast<uint8_t>(std::min<uint32_t>(cnt, 6u));
            if (cnt >= 2)
                ++mf2;
            if (cnt >= 3)
                ++mf3;
            if (cnt >= 4)
                ++mf4;
        }

        // Openness via 2D summed-area table of (!is_roof && !solid_wall)
        const size_t sat_stride = static_cast<size_t>(grid_n) + 1;
        std::vector<uint32_t> sat(sat_stride * sat_stride, 0);
        for (uint32_t y = 0; y < grid_n; ++y) {
            for (uint32_t x = 0; x < grid_n; ++x) {
                const size_t idx = static_cast<size_t>(y) * grid_n + x;
                const uint32_t open_cell = (solid_wall[idx] == 0 && roof_cover[idx] == 0) ? 1u : 0u;
                sat[(y + 1) * sat_stride + (x + 1)] = open_cell + sat[y * sat_stride + (x + 1)] +
                                                      sat[(y + 1) * sat_stride + x] -
                                                      sat[y * sat_stride + x];
            }
        }

        const int r_open = std::max(2, static_cast<int>(std::ceil(220.0f / cell)));
        std::vector<uint8_t> air_map(total_cells, 0);
        for (uint32_t y = 0; y < grid_n; ++y) {
            const int y0 = std::max(0, static_cast<int>(y) - r_open);
            const int y1 = std::min(static_cast<int>(grid_n), static_cast<int>(y) + r_open + 1);
            for (uint32_t x = 0; x < grid_n; ++x) {
                const size_t idx = static_cast<size_t>(y) * grid_n + x;
                if (solid_wall[idx]) {
                    air_map[idx] = 255u;
                    continue;
                }
                const int x0 = std::max(0, static_cast<int>(x) - r_open);
                const int x1 = std::min(static_cast<int>(grid_n), static_cast<int>(x) + r_open + 1);
                const uint32_t open_sum = sat[y1 * sat_stride + x1] - sat[y0 * sat_stride + x1] -
                                          sat[y1 * sat_stride + x0] + sat[y0 * sat_stride + x0];
                const float open_frac =
                    static_cast<float>(open_sum) / static_cast<float>((x1 - x0) * (y1 - y0));
                air_map[idx] =
                    static_cast<uint8_t>(std::lround(std::clamp(open_frac, 0.0f, 1.0f) * 127.0f));
            }
        }

        const auto t2 = std::chrono::steady_clock::now();

        out_grid.width = grid_n;
        out_grid.height = grid_n;
        out_grid.origin_x = origin_x;
        out_grid.origin_y = origin_y;
        out_grid.span_units = span;
        out_grid.cell_units = cell;
        out_grid.world_z_p05 = world_z_p05;
        out_grid.world_z_p95 = world_z_p95;
        out_grid.street_z_median = street_med;
        out_grid.tops = std::move(tops_filled);
        out_grid.street_z = std::move(street_z);
        out_grid.air_map = std::move(air_map);
        out_grid.roof_cover = std::move(roof_cover);
        out_grid.floor_z = std::move(floor_z);
        out_grid.floor_slab_count = std::move(floor_slab_count);

        if (out_stats) {
            const float inv_total = 100.0f / static_cast<float>(total_cells);
            out_stats->compounds_seen = counters.compounds_seen;
            out_stats->solid_hulls_extracted = counters.solid_hulls;
            out_stats->solid_meshes_extracted = counters.solid_meshes;
            out_stats->non_solid_shapes_skipped = counters.skipped_shapes;
            out_stats->vertices = counters.vertices;
            out_stats->triangles = counters.triangles;
            out_stats->nav_vertices = static_cast<uint32_t>(nav_verts.size());
            out_stats->nav_triangles = static_cast<uint32_t>(nav_tris.size() / 3);
            out_stats->included_ca_indices = std::move(included_ca);
            out_stats->raw_bounds_min = raw_min;
            out_stats->raw_bounds_max = raw_max;
            out_stats->geometry_coverage_pct = static_cast<float>(geo_cells) * inv_total;
            out_stats->street_obstacle_pct = static_cast<float>(solid_cells) * inv_total;
            out_stats->roof_cover_pct = static_cast<float>(roof_cells) * inv_total;
            out_stats->multi_floor_2plus_pct = static_cast<float>(mf2) * inv_total;
            out_stats->multi_floor_3plus_pct = static_cast<float>(mf3) * inv_total;
            out_stats->multi_floor_4plus_pct = static_cast<float>(mf4) * inv_total;
            out_stats->extract_seconds = std::chrono::duration<double>(t1 - t0).count();
            out_stats->rasterize_seconds = std::chrono::duration<double>(t2 - t1).count();
            out_stats->from_cache = false;
        }
        return true;
    } catch (const std::exception& ex) {
        if (out_error)
            *out_error = ex.what();
        return false;
    }
}

bool save_map_grid_cache(const std::filesystem::path& cache_path, const MapGrid& grid,
                         uint64_t source_fingerprint, std::string* out_error) {
    if (!grid.valid()) {
        if (out_error)
            *out_error = "cannot save invalid MapGrid";
        return false;
    }
    std::error_code ec;
    if (cache_path.has_parent_path())
        std::filesystem::create_directories(cache_path.parent_path(), ec);

    const size_t n = static_cast<size_t>(grid.width) * static_cast<size_t>(grid.height);
    const bool use_f32 = cache_uses_f32(grid);

    CacheHeader hdr{};
    std::memcpy(hdr.magic, kCacheMagic, 8);
    hdr.version = kCacheVersion;
    hdr.flags = use_f32 ? 1u : 0u;
    hdr.source_fingerprint = source_fingerprint;
    hdr.width = grid.width;
    hdr.height = grid.height;
    hdr.origin_x = grid.origin_x;
    hdr.origin_y = grid.origin_y;
    hdr.span_units = grid.span_units;
    hdr.cell_units = grid.cell_units;
    hdr.world_z_p05 = grid.world_z_p05;
    hdr.world_z_p95 = grid.world_z_p95;
    hdr.street_z_median = grid.street_z_median;

    // Written to a temporary file beside it and moved into place, so a crash mid-write
    // never leaves a truncated cache that forces a rebake.
    std::filesystem::path tmp_path = cache_path;
#ifdef _WIN32
    tmp_path += "." + std::to_string(static_cast<unsigned long>(GetCurrentProcessId())) + "." +
                std::to_string(static_cast<unsigned long>(GetCurrentThreadId())) + ".tmp";
#else
    tmp_path += ".0.0.tmp";
#endif
    std::ofstream out(tmp_path, std::ios::binary | std::ios::trunc);
    if (!out) {
        if (out_error)
            *out_error = "cannot write cache file: " + tmp_path.string();
        return false;
    }

    out.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
    out.write(reinterpret_cast<const char*>(grid.air_map.data()), static_cast<std::streamsize>(n));
    out.write(reinterpret_cast<const char*>(grid.roof_cover.data()),
              static_cast<std::streamsize>(n));
    out.write(reinterpret_cast<const char*>(grid.floor_slab_count.data()),
              static_cast<std::streamsize>(n));

    if (use_f32) {
        out.write(reinterpret_cast<const char*>(grid.tops.data()),
                  static_cast<std::streamsize>(n * sizeof(float)));
        out.write(reinterpret_cast<const char*>(grid.street_z.data()),
                  static_cast<std::streamsize>(n * sizeof(float)));
        out.write(reinterpret_cast<const char*>(grid.floor_z.data()),
                  static_cast<std::streamsize>(n * kFloorLayers * sizeof(float)));
    } else {
        std::vector<int16_t> q(n * (2 + kFloorLayers));
        size_t off = 0;
        for (size_t i = 0; i < n; ++i)
            q[off++] = pack_height_i16(grid.tops[i]);
        for (size_t i = 0; i < n; ++i)
            q[off++] = pack_height_i16(grid.street_z[i]);
        for (size_t i = 0; i < n; ++i) {
            for (int l = 0; l < kFloorLayers; ++l)
                q[off++] = pack_height_i16(grid.floor_z[i][l]);
        }
        out.write(reinterpret_cast<const char*>(q.data()),
                  static_cast<std::streamsize>(q.size() * sizeof(int16_t)));
    }

    out.flush();
    const bool written = static_cast<bool>(out);
    out.close();
    if (!written || out.fail()) {
        std::filesystem::remove(tmp_path, ec);
        if (out_error)
            *out_error = "write error saving cache file: " + cache_path.string();
        return false;
    }
#ifdef _WIN32
    const bool moved = MoveFileExW(tmp_path.c_str(), cache_path.c_str(),
                                   MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
#else
    std::filesystem::rename(tmp_path, cache_path, ec);
    const bool moved = !ec;
#endif
    if (!moved) {
        std::filesystem::remove(tmp_path, ec);
        if (out_error)
            *out_error = "cannot replace cache file: " + cache_path.string();
        return false;
    }
    return true;
}

bool load_map_grid_cache(const std::filesystem::path& cache_path, MapGrid& out_grid,
                         uint64_t* out_fingerprint, std::string* out_error) {
    std::ifstream in(cache_path, std::ios::binary);
    if (!in) {
        if (out_error)
            *out_error = "cannot open cache file: " + cache_path.string();
        return false;
    }

    CacheHeader hdr{};
    in.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!in || std::memcmp(hdr.magic, kCacheMagic, 8) != 0 || hdr.version != kCacheVersion) {
        if (out_error)
            *out_error = "invalid cache header";
        return false;
    }
    if (hdr.width < 8 || hdr.height < 8 || hdr.width > 4096 || hdr.height > 4096) {
        if (out_error)
            *out_error = "invalid cache grid dimensions";
        return false;
    }

    const size_t n = static_cast<size_t>(hdr.width) * static_cast<size_t>(hdr.height);
    MapGrid g;
    g.width = hdr.width;
    g.height = hdr.height;
    g.origin_x = hdr.origin_x;
    g.origin_y = hdr.origin_y;
    g.span_units = hdr.span_units;
    g.cell_units = hdr.cell_units;
    g.world_z_p05 = hdr.world_z_p05;
    g.world_z_p95 = hdr.world_z_p95;
    g.street_z_median = hdr.street_z_median;

    g.air_map.resize(n);
    g.roof_cover.resize(n);
    g.floor_slab_count.resize(n);
    g.tops.resize(n);
    g.street_z.resize(n);
    g.floor_z.resize(n);

    in.read(reinterpret_cast<char*>(g.air_map.data()), static_cast<std::streamsize>(n));
    in.read(reinterpret_cast<char*>(g.roof_cover.data()), static_cast<std::streamsize>(n));
    in.read(reinterpret_cast<char*>(g.floor_slab_count.data()), static_cast<std::streamsize>(n));

    if (hdr.flags & 1u) {
        in.read(reinterpret_cast<char*>(g.tops.data()),
                static_cast<std::streamsize>(n * sizeof(float)));
        in.read(reinterpret_cast<char*>(g.street_z.data()),
                static_cast<std::streamsize>(n * sizeof(float)));
        in.read(reinterpret_cast<char*>(g.floor_z.data()),
                static_cast<std::streamsize>(n * kFloorLayers * sizeof(float)));
    } else {
        std::vector<int16_t> q(n * (2 + kFloorLayers));
        in.read(reinterpret_cast<char*>(q.data()),
                static_cast<std::streamsize>(q.size() * sizeof(int16_t)));
        size_t off = 0;
        for (size_t i = 0; i < n; ++i)
            g.tops[i] = unpack_height_i16(q[off++]);
        for (size_t i = 0; i < n; ++i)
            g.street_z[i] = unpack_height_i16(q[off++]);
        for (size_t i = 0; i < n; ++i) {
            for (int l = 0; l < kFloorLayers; ++l)
                g.floor_z[i][l] = unpack_height_i16(q[off++]);
        }
    }

    if (!in) {
        if (out_error)
            *out_error = "truncated cache file";
        return false;
    }

    if (out_fingerprint)
        *out_fingerprint = hdr.source_fingerprint;
    out_grid = std::move(g);
    return true;
}

bool load_or_bake_map_grid(const std::filesystem::path& vpk_path,
                           const std::filesystem::path& cache_dir, const BakeOptions& opts,
                           MapGrid& out_grid, BakeStats* out_stats, std::string* out_error) {
    const uint64_t fp = compute_vpk_fingerprint(vpk_path);
    const std::string stem = to_lower(vpk_path.stem().string());
    const std::filesystem::path cache_path =
        cache_dir / (stem + "_" + std::to_string(opts.grid_n) + ".dmapgrid");

    if (fp != 0 && std::filesystem::is_regular_file(cache_path)) {
        const auto t0 = std::chrono::steady_clock::now();
        uint64_t cached_fp = 0;
        MapGrid cached;
        if (load_map_grid_cache(cache_path, cached, &cached_fp, nullptr) && cached_fp == fp &&
            cached.width == opts.grid_n) {
            const auto t1 = std::chrono::steady_clock::now();
            out_grid = std::move(cached);
            if (out_stats) {
                *out_stats = BakeStats{};
                out_stats->from_cache = true;
                out_stats->extract_seconds = std::chrono::duration<double>(t1 - t0).count();
                const size_t n =
                    static_cast<size_t>(out_grid.width) * static_cast<size_t>(out_grid.height);
                size_t solid = 0, roof = 0, mf2 = 0, mf3 = 0, mf4 = 0;
                for (size_t i = 0; i < n; ++i) {
                    if (out_grid.air_map[i] > 127u)
                        ++solid;
                    if (out_grid.roof_cover[i] > 127u)
                        ++roof;
                    if (out_grid.floor_slab_count[i] >= 2)
                        ++mf2;
                    if (out_grid.floor_slab_count[i] >= 3)
                        ++mf3;
                    if (out_grid.floor_slab_count[i] >= 4)
                        ++mf4;
                }
                const float inv = 100.0f / static_cast<float>(n);
                out_stats->street_obstacle_pct = static_cast<float>(solid) * inv;
                out_stats->roof_cover_pct = static_cast<float>(roof) * inv;
                out_stats->multi_floor_2plus_pct = static_cast<float>(mf2) * inv;
                out_stats->multi_floor_3plus_pct = static_cast<float>(mf3) * inv;
                out_stats->multi_floor_4plus_pct = static_cast<float>(mf4) * inv;
            }
            return true;
        }
    }

    if (!bake_map_grid_from_vpk(vpk_path, opts, out_grid, out_stats, out_error))
        return false;
    quantize_like_cache(out_grid);
    if (!cache_dir.empty())
        save_map_grid_cache(cache_path, out_grid, fp, nullptr);
    return true;
}

float cover_above(const MapGrid& g, float x, float y, float z) noexcept {
    if (!g.valid() || x < g.origin_x || y < g.origin_y ||
        x >= g.origin_x + g.width * g.cell_units || y >= g.origin_y + g.height * g.cell_units)
        return 0.0f;
    const float gx = (x - g.origin_x) / g.cell_units - 0.5f;
    const float gy = (y - g.origin_y) / g.cell_units - 0.5f;
    const int x0 = int(std::floor(gx)), y0 = int(std::floor(gy));
    const float fx = gx - float(x0), fy = gy - float(y0);
    float c[4]{};
    for (int k = 0; k < 4; ++k) {
        const int cx = std::clamp(x0 + (k & 1), 0, int(g.width) - 1);
        const int cy = std::clamp(y0 + (k >> 1), 0, int(g.height) - 1);
        c[k] = g.tops[std::size_t(cy) * g.width + std::size_t(cx)] > z + 24.0f ? 1.0f : 0.0f;
    }
    return (c[0] * (1 - fx) + c[1] * fx) * (1 - fy) + (c[2] * (1 - fx) + c[3] * fx) * fy;
}

std::vector<uint8_t> wall_reach_mask(const MapGrid& g, float reach_units) {
    if (!g.valid())
        return {};
    const int w = static_cast<int>(g.width), h = static_cast<int>(g.height);
    const int r = static_cast<int>(std::ceil(std::max(reach_units, 0.0f) / g.cell_units)) + 3;
    // Separable square dilation of the solid cells (a square covers the circle of reach).
    std::vector<uint8_t> rows(static_cast<size_t>(w) * h, 0), out(rows.size(), 0);
    for (int y = 0; y < h; ++y) {
        int last = -1000000; // last solid column seen, scanning right
        for (int x = 0; x < w; ++x) {
            if (g.air_map[static_cast<size_t>(y) * w + x] > 127u)
                last = x;
            if (x - last <= r)
                rows[static_cast<size_t>(y) * w + x] = 1;
        }
        last = 1000000;
        for (int x = w - 1; x >= 0; --x) {
            if (g.air_map[static_cast<size_t>(y) * w + x] > 127u)
                last = x;
            if (last - x <= r)
                rows[static_cast<size_t>(y) * w + x] = 1;
        }
    }
    for (int x = 0; x < w; ++x) {
        int last = -1000000;
        for (int y = 0; y < h; ++y) {
            if (rows[static_cast<size_t>(y) * w + x])
                last = y;
            if (y - last <= r)
                out[static_cast<size_t>(y) * w + x] = 1;
        }
        last = 1000000;
        for (int y = h - 1; y >= 0; --y) {
            if (rows[static_cast<size_t>(y) * w + x])
                last = y;
            if (last - y <= r)
                out[static_cast<size_t>(y) * w + x] = 1;
        }
    }
    return out;
}

std::vector<float> bake_drift_potential(const MapGrid& g, float wind_x, float wind_y,
                                        float wind_strength, uint32_t out_n, unsigned threads) {
    std::vector<float> out;
    if (!g.valid() || out_n < 8 || out_n > 4096)
        return out;
    const uint32_t n = out_n;
    const float cell = g.span_units / float(n); // world units per output cell
    const float wind_len = std::sqrt(wind_x * wind_x + wind_y * wind_y);
    const float strength = wind_len > 1e-3f ? std::clamp(wind_strength, 0.0f, 1.0f) : 0.0f;
    // Upwind: where the shelter comes from.
    const float ux = strength > 0.0f ? -wind_x / wind_len : 0.0f;
    const float uy = strength > 0.0f ? -wind_y / wind_len : 0.0f;

    auto grid_index = [&](float wx, float wy, std::size_t& index) {
        const float gx = (wx - g.origin_x) / g.cell_units;
        const float gy = (wy - g.origin_y) / g.cell_units;
        if (!(gx >= 0.0f && gy >= 0.0f && gx < float(g.width) && gy < float(g.height)))
            return false;
        index = std::size_t(gy) * g.width + std::size_t(gx);
        return true;
    };

    // Solid cells (street-deck walls and building cores) on the output grid.
    std::vector<uint8_t> solid(std::size_t(n) * n, 0);
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x) {
            std::size_t gi;
            if (grid_index(g.origin_x + (x + 0.5f) * cell, g.origin_y + (y + 0.5f) * cell, gi))
                solid[std::size_t(y) * n + x] = g.air_map[gi] > 127u ? 1 : 0;
        }

    // Shelter is measured in world units, so the march reaches the same distance at any
    // output size: lee zones run several times an obstacle's height downwind.
    constexpr int kSteps = 14;
    const float step = std::max(cell, 24.0f);
    constexpr int kBankReach = 2; // output cells
    std::vector<float> raw(std::size_t(n) * n, 1.0f);
    // Each cell writes only its own value from the read-only grid and solid mask, so rows
    // split over threads give identical results.
    for_row_ranges(n, threads, [&](uint32_t y_begin, uint32_t y_end) {
    for (uint32_t y = y_begin; y < y_end; ++y) {
        for (uint32_t x = 0; x < n; ++x) {
            const std::size_t oi = std::size_t(y) * n + x;
            if (solid[oi])
                continue; // roofs and wall tops coat like open ground
            const float wx = g.origin_x + (x + 0.5f) * cell;
            const float wy = g.origin_y + (y + 0.5f) * cell;
            std::size_t here;
            if (!grid_index(wx, wy, here))
                continue;
            const float street = g.street_z[here];
            float lee = 0.0f;
            if (strength > 0.0f) {
                for (int k = 1; k <= kSteps; ++k) {
                    const float dist = step * float(k);
                    std::size_t gi;
                    if (!grid_index(wx + ux * dist, wy + uy * dist, gi))
                        break;
                    if (g.air_map[gi] <= 127u)
                        continue;
                    const float h = std::clamp(g.tops[gi] - street, 0.0f, 600.0f);
                    lee = std::max(lee, std::clamp(h / (dist * 0.6f) - 0.15f, 0.0f, 1.0f));
                }
            }
            // Banks against any nearby wall, strongest right at its foot.
            float bank = 0.0f;
            for (int dy = -kBankReach; dy <= kBankReach; ++dy)
                for (int dx = -kBankReach; dx <= kBankReach; ++dx) {
                    const int sx = int(x) + dx, sy = int(y) + dy;
                    if (sx < 0 || sy < 0 || sx >= int(n) || sy >= int(n) ||
                        !solid[std::size_t(sy) * n + std::size_t(sx)])
                        continue;
                    const float d = std::sqrt(float(dx * dx + dy * dy));
                    bank = std::max(bank, 1.0f - d / (kBankReach + 0.5f));
                }
            const float shaped = 0.9f * lee - 0.55f * (1.0f - lee);
            raw[oi] = std::clamp(1.0f + strength * shaped + 0.35f * bank, 0.0f, 2.0f);
        }
    }
    });

    // A 3 x 3 box blur so cell steps never read as edges (the shader adds the detail).
    out.assign(std::size_t(n) * n, 1.0f);
    for (uint32_t y = 0; y < n; ++y)
        for (uint32_t x = 0; x < n; ++x) {
            float sum = 0.0f;
            int count = 0;
            for (int dy = -1; dy <= 1; ++dy)
                for (int dx = -1; dx <= 1; ++dx) {
                    const int sx = std::clamp(int(x) + dx, 0, int(n) - 1);
                    const int sy = std::clamp(int(y) + dy, 0, int(n) - 1);
                    sum += raw[std::size_t(sy) * n + std::size_t(sx)];
                    ++count;
                }
            out[std::size_t(y) * n + x] = sum / float(count);
        }
    return out;
}

bool write_png_rgba8(const std::filesystem::path& png_path, uint32_t width, uint32_t height,
                     const uint8_t* rgba, std::string* out_error) {
    if (!rgba || width == 0 || height == 0) {
        if (out_error)
            *out_error = "invalid image dimensions";
        return false;
    }
    std::error_code ec;
    if (png_path.has_parent_path())
        std::filesystem::create_directories(png_path.parent_path(), ec);

#ifdef _WIN32
    const HRESULT co_hr = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    if (FAILED(co_hr) && co_hr != RPC_E_CHANGED_MODE) {
        if (out_error)
            *out_error = "CoInitializeEx failed";
        return false;
    }
    struct WicGuard {
        bool uninit = false;
        IWICImagingFactory* factory = nullptr;
        IWICStream* stream = nullptr;
        IWICBitmapEncoder* encoder = nullptr;
        IWICBitmapFrameEncode* frame = nullptr;
        ~WicGuard() {
            if (frame)
                frame->Release();
            if (encoder)
                encoder->Release();
            if (stream)
                stream->Release();
            if (factory)
                factory->Release();
            if (uninit)
                CoUninitialize();
        }
    } g{SUCCEEDED(co_hr)};

    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                IID_PPV_ARGS(&g.factory))) ||
        FAILED(g.factory->CreateStream(&g.stream)) ||
        FAILED(g.stream->InitializeFromFilename(png_path.wstring().c_str(), GENERIC_WRITE)) ||
        FAILED(g.factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &g.encoder)) ||
        FAILED(g.encoder->Initialize(g.stream, WICBitmapEncoderNoCache)) ||
        FAILED(g.encoder->CreateNewFrame(&g.frame, nullptr)) ||
        FAILED(g.frame->Initialize(nullptr)) || FAILED(g.frame->SetSize(width, height))) {
        if (out_error)
            *out_error = "WIC PNG initialization failed";
        return false;
    }

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(g.frame->SetPixelFormat(&fmt))) {
        if (out_error)
            *out_error = "WIC SetPixelFormat failed";
        return false;
    }

    // Convert RGBA -> BGRA for WIC
    const size_t pixels = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> bgra(pixels * 4);
    for (size_t i = 0; i < pixels; ++i) {
        bgra[i * 4 + 0] = rgba[i * 4 + 2];
        bgra[i * 4 + 1] = rgba[i * 4 + 1];
        bgra[i * 4 + 2] = rgba[i * 4 + 0];
        bgra[i * 4 + 3] = rgba[i * 4 + 3];
    }

    if (FAILED(
            g.frame->WritePixels(height, width * 4, static_cast<UINT>(bgra.size()), bgra.data())) ||
        FAILED(g.frame->Commit()) || FAILED(g.encoder->Commit())) {
        if (out_error)
            *out_error = "WIC PNG write failed";
        return false;
    }
    return true;
#else
    (void)png_path;
    if (out_error)
        *out_error = "PNG output requires Windows WIC";
    return false;
#endif
}

bool write_map_grid_diagnostic_png(const std::filesystem::path& png_path, const MapGrid& grid,
                                   const BakeStats* /*stats*/, std::string* out_error) {
    if (!grid.valid()) {
        if (out_error)
            *out_error = "invalid MapGrid";
        return false;
    }

    const uint32_t n = grid.width;
    const uint32_t pad = 12;
    const uint32_t w = n * 3 + pad * 4;
    const uint32_t h = n + pad * 2;
    std::vector<uint8_t> img(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 255u);
    for (size_t i = 0; i < static_cast<size_t>(w) * h; ++i) {
        img[i * 4 + 0] = 16;
        img[i * 4 + 1] = 18;
        img[i * 4 + 2] = 24;
        img[i * 4 + 3] = 255;
    }

    const float lo = grid.world_z_p05;
    const float hi = std::max(grid.world_z_p95, lo + 1.0f);
    const float inv_range = 1.0f / (hi - lo);

    static constexpr uint8_t kFloorPalette[7][3] = {
        {18, 22, 30},  {62, 82, 108},   {74, 198, 192},  {238, 188, 76},
        {235, 96, 86}, {245, 130, 180}, {255, 220, 240},
    };

    const auto put_px = [&](uint32_t x, uint32_t y, uint8_t r, uint8_t g, uint8_t b) {
        const size_t o = (static_cast<size_t>(y) * w + x) * 4;
        img[o + 0] = r;
        img[o + 1] = g;
        img[o + 2] = b;
        img[o + 3] = 255;
    };

    for (uint32_t gy = 0; gy < n; ++gy) {
        // Flip Y so North (+Y) is up
        const uint32_t py = pad + (n - 1 - gy);
        for (uint32_t gx = 0; gx < n; ++gx) {
            const size_t idx = static_cast<size_t>(gy) * n + gx;

            // Panel 1: Top height (tops)
            const float norm = std::clamp((grid.tops[idx] - lo) * inv_range, 0.0f, 1.0f);
            const uint8_t p1r = static_cast<uint8_t>(22.0f + norm * 222.0f);
            const uint8_t p1g = static_cast<uint8_t>(30.0f + std::pow(norm, 0.85f) * 190.0f);
            const uint8_t p1b = static_cast<uint8_t>(46.0f + (1.0f - norm) * 90.0f + norm * 60.0f);
            put_px(pad + gx, py, p1r, p1g, p1b);

            // Panel 2: Street Obstacles (coral) / Roofs (dark slate) / Open Lanes (warm gold)
            const bool solid = grid.air_map[idx] > 127u;
            const bool roof = grid.roof_cover[idx] > 127u;
            const float op = solid ? 0.0f : static_cast<float>(grid.air_map[idx]) / 127.0f;
            uint8_t p2r, p2g, p2b;
            if (solid) {
                p2r = 196;
                p2g = 92;
                p2b = 88;
            } else if (roof) {
                p2r = 34;
                p2g = 38;
                p2b = 52;
            } else {
                p2r = static_cast<uint8_t>(36.0f + op * 195.0f);
                p2g = static_cast<uint8_t>(54.0f + op * 155.0f);
                p2b = static_cast<uint8_t>(70.0f + op * 70.0f);
            }
            put_px(pad * 2 + n + gx, py, p2r, p2g, p2b);

            // Panel 3: Stacked Floor Layers
            const uint8_t fl = std::min<uint8_t>(grid.floor_slab_count[idx], 6u);
            put_px(pad * 3 + n * 2 + gx, py, kFloorPalette[fl][0], kFloorPalette[fl][1],
                   kFloorPalette[fl][2]);
        }
    }

    return write_png_rgba8(png_path, w, h, img.data(), out_error);
}

} // namespace dolly::map_grid
