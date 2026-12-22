#pragma once
// Clean C++17 wrapper over pure-C OpenEXRCore + libdeflate for Deadlock Dolly:
// scene-linear HDR RGBA16F, multi-part AOVs, ZIP16/ZIPS/PIZ compression,
// Rec.709 chromaticities metadata, and streaming Tiled OpenEXR output.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace dolly::exr {

enum class Compression : std::uint8_t {
    None = 0,
    Zip = 1,   // ZIP16 (16-scanline lossless deflate via libdeflate)
    Zips = 2,  // ZIPS (1-scanline lossless deflate via libdeflate)
    Piz = 3,   // PIZ wavelet lossless
};

enum class PixelType : std::uint8_t {
    Uint = 0,
    Half = 1,
    Float = 2,
};

struct ChannelInput {
    std::string name;
    PixelType type = PixelType::Half;
    const void* data = nullptr;
    std::size_t x_stride = 0;  // Bytes between adjacent pixels in X.
    std::size_t y_stride = 0;  // Bytes between adjacent scanlines in Y.
    bool perceptual_linear = false;
};

struct PartSpec {
    std::string name;  // Required when writing >1 part; optional for single-part EXR.
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    Compression compression = Compression::Zip;
    std::vector<ChannelInput> channels;
    std::vector<std::pair<std::string, std::string>> string_attrs;
    std::vector<std::pair<std::string, float>> float_attrs;
    std::vector<std::pair<std::string, double>> double_attrs;
    bool write_rec709_chromaticities = true;
};

struct Chromaticities {
    float red_x = 0.64f;
    float red_y = 0.33f;
    float green_x = 0.30f;
    float green_y = 0.60f;
    float blue_x = 0.15f;
    float blue_y = 0.06f;
    float white_x = 0.3127f;
    float white_y = 0.3290f;
};

struct ReadChannel {
    std::string name;
    PixelType type = PixelType::Float;
    std::vector<std::uint16_t> half_pixels;
    std::vector<float> float_pixels;
    std::vector<std::uint32_t> uint_pixels;
};

struct ReadPart {
    std::string name;
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    Compression compression = Compression::None;
    bool tiled = false;
    bool has_chromaticities = false;
    Chromaticities chromaticities{};
    std::vector<ReadChannel> channels;
    std::vector<std::pair<std::string, std::string>> string_attrs;
    std::vector<std::pair<std::string, float>> float_attrs;
    std::vector<std::pair<std::string, double>> double_attrs;

    const ReadChannel* find_channel(const std::string& channel_name) const noexcept;
    bool find_string_attr(const std::string& attr_name, std::string& out) const;
    bool find_float_attr(const std::string& attr_name, float& out) const;
    bool find_double_attr(const std::string& attr_name, double& out) const;
};

// Write a single-part or multi-part scanline OpenEXR file atomically.
bool write_exr_file(const std::string& utf8_path,
                    const std::vector<PartSpec>& parts,
                    std::string* error_out = nullptr,
                    bool allow_overwrite = true);

// Convenience writer for interleaved R16G16B16A16_FLOAT images (Beauty, Players, Normals, Emission, Shadows).
bool write_rgba16f_exr(const std::string& utf8_path,
                       std::uint32_t width,
                       std::uint32_t height,
                       const std::uint16_t* rgba16f,
                       std::size_t row_pitch_bytes,
                       bool include_alpha,
                       Compression compression = Compression::Zip,
                       const std::vector<std::pair<std::string, std::string>>& string_attrs = {},
                       const std::vector<std::pair<std::string, float>>& float_attrs = {},
                       std::string* error_out = nullptr);

// Streaming tiled OpenEXR writer for bounded-RAM high-resolution output (8K-16K stills).
class TiledExrWriter {
  public:
    TiledExrWriter();
    ~TiledExrWriter();
    TiledExrWriter(const TiledExrWriter&) = delete;
    TiledExrWriter& operator=(const TiledExrWriter&) = delete;

    struct TileChannelDesc {
        std::string name;
        PixelType type = PixelType::Half;
        bool perceptual_linear = false;
    };

    bool open(const std::string& utf8_path,
              std::uint32_t width,
              std::uint32_t height,
              std::uint32_t tile_width,
              std::uint32_t tile_height,
              Compression compression,
              const std::vector<TileChannelDesc>& channels,
              const std::vector<std::pair<std::string, std::string>>& string_attrs = {},
              const std::vector<std::pair<std::string, float>>& float_attrs = {},
              bool write_rec709_chromaticities = true,
              std::string* error_out = nullptr);

    // Write one tile at (tile_x, tile_y). Each ChannelInput points to pixel (0, 0) of that tile
    // with dimensions matching the clipped tile extent (min(tile_w, width - tile_x * tile_w), etc.).
    bool write_tile(std::uint32_t tile_x,
                    std::uint32_t tile_y,
                    const std::vector<ChannelInput>& tile_channels,
                    std::string* error_out = nullptr);

    bool finish(std::string* error_out = nullptr);
    void abort() noexcept;

    std::uint32_t tile_count_x() const noexcept;
    std::uint32_t tile_count_y() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Query number of parts in an OpenEXR file.
bool query_exr_part_count(const std::string& utf8_path,
                          int& part_count,
                          std::string* error_out = nullptr);

// Read and decode one scanline or tiled part from an OpenEXR file.
bool read_exr_part(const std::string& utf8_path,
                   int part_index,
                   ReadPart& out,
                   std::string* error_out = nullptr);

// IEEE-754 binary16 <-> binary32 helpers for tests and CPU verification.
std::uint16_t float_to_half(float value) noexcept;
float half_to_float(std::uint16_t bits) noexcept;

}  // namespace dolly::exr
