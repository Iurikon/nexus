// Pure screenshot-paste module. Spec: docs/design/screenshot-paste.md,
// section 2.1 and done checks U1-U13 in section 5.1.
#include <doctest/doctest.h>

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include <app/screenshot_paste.h>

namespace fs = std::filesystem;
using namespace nexus::app;

namespace {

// Complete, valid 1x1 RGBA PNG (pixel 1,2,3,255). 70 bytes.
const std::vector<std::uint8_t> kPng1x1 = {
    0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A, 0x00, 0x00, 0x00, 0x0D,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x01, 0x00, 0x00, 0x00, 0x01,
    0x08, 0x06, 0x00, 0x00, 0x00, 0x1F, 0x15, 0xC4, 0x89, 0x00, 0x00, 0x00,
    0x0D, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9C, 0x63, 0x60, 0x64, 0x62, 0xFE,
    0x0F, 0x00, 0x01, 0x14, 0x01, 0x06, 0xD6, 0xB9, 0xA6, 0x45, 0x00, 0x00,
    0x00, 0x00, 0x49, 0x45, 0x4E, 0x44, 0xAE, 0x42, 0x60, 0x82};

constexpr std::int64_t kExampleNowMs = 1798122720000;  // 2026-12-24 14:32:00 UTC
const std::string kPng1x1Hash = "401d035faecd9544";
const std::string kPng1x1Name =
    "shot-20261224-143200-401d035faecd9544-0001.png";

void put_le16(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint16_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
}

void put_le32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>(value & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[offset + 2] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[offset + 3] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
}

void put_be32(std::vector<std::uint8_t>& bytes, std::size_t offset,
              std::uint32_t value) {
  bytes[offset] = static_cast<std::uint8_t>((value >> 24) & 0xFF);
  bytes[offset + 1] = static_cast<std::uint8_t>((value >> 16) & 0xFF);
  bytes[offset + 2] = static_cast<std::uint8_t>((value >> 8) & 0xFF);
  bytes[offset + 3] = static_cast<std::uint8_t>(value & 0xFF);
}

// 33-byte PNG signature + IHDR chunk header (without CRC verification).
std::vector<std::uint8_t> png_header(std::uint32_t width, std::uint32_t height,
                                     std::uint32_t ihdr_length = 13,
                                     std::string_view chunk_type = "IHDR") {
  std::vector<std::uint8_t> header(33, 0);
  const std::uint8_t signature[8] = {0x89, 0x50, 0x4E, 0x47,
                                     0x0D, 0x0A, 0x1A, 0x0A};
  std::copy(std::begin(signature), std::end(signature), header.begin());
  put_be32(header, 8, ihdr_length);
  std::copy(chunk_type.begin(), chunk_type.begin() + 4, header.begin() + 12);
  put_be32(header, 16, width);
  put_be32(header, 20, height);
  header[24] = 8;  // bit depth
  header[25] = 6;  // colour type
  return header;
}

std::span<const std::uint8_t> bytes_of(std::string_view text) {
  return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}

struct DibSpec {
  std::uint32_t header_size = 40;
  std::int32_t width = 1;
  std::int32_t height = 1;
  std::uint16_t planes = 1;
  std::uint16_t bit_count = 24;
  std::uint32_t compression = 0;
  std::uint32_t size_image = 0;
  std::uint32_t red = 0;
  std::uint32_t green = 0;
  std::uint32_t blue = 0;
  std::uint32_t alpha = 0;
};

std::vector<std::uint8_t> make_dib(
    const DibSpec& spec, std::span<const std::uint8_t> pixels = {}) {
  // A 40-byte BITMAPINFOHEADER with BI_BITFIELDS carries its three masks
  // after the header; pixels start at 52.
  const bool external_masks = spec.header_size == 40 && spec.compression == 3;
  const std::size_t header_end =
      external_masks ? 52 : static_cast<std::size_t>(spec.header_size);
  std::vector<std::uint8_t> dib(header_end, 0);
  put_le32(dib, 0, spec.header_size);
  put_le32(dib, 4, static_cast<std::uint32_t>(spec.width));
  put_le32(dib, 8, static_cast<std::uint32_t>(spec.height));
  put_le16(dib, 12, spec.planes);
  put_le16(dib, 14, spec.bit_count);
  put_le32(dib, 16, spec.compression);
  put_le32(dib, 20, spec.size_image);
  if (spec.header_size >= 52 || external_masks) {
    put_le32(dib, 40, spec.red);
    put_le32(dib, 44, spec.green);
    put_le32(dib, 48, spec.blue);
  }
  if (spec.header_size >= 56) {
    put_le32(dib, 52, spec.alpha);
  }
  dib.insert(dib.end(), pixels.begin(), pixels.end());
  return dib;
}

std::string read_bytes(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

std::vector<std::uint8_t> read_uint8(const fs::path& path) {
  std::ifstream in(path, std::ios::binary);
  return {std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>()};
}

void write_bytes(const fs::path& path, std::string_view bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
}

void write_bytes(const fs::path& path, const std::vector<std::uint8_t>& bytes) {
  fs::create_directories(path.parent_path());
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

bool has_tmp_under(const fs::path& root) {
  std::error_code ec;
  if (!fs::exists(root, ec)) return false;
  fs::recursive_directory_iterator it(
      root, fs::directory_options::skip_permission_denied, ec), end;
  for (; !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (name.size() >= 4 &&
        name.compare(name.size() - 4, 4, ".tmp") == 0) {
      return true;
    }
  }
  return false;
}

std::vector<std::string> files_in_dir(const fs::path& dir) {
  std::vector<std::string> names;
  std::error_code ec;
  if (!fs::is_directory(dir, ec)) return names;
  for (const auto& entry : fs::directory_iterator(dir, ec)) {
    std::error_code type_error;
    if (entry.is_regular_file(type_error)) {
      names.push_back(entry.path().filename().string());
    }
  }
  std::sort(names.begin(), names.end());
  return names;
}

std::vector<std::string> screenshot_files(const fs::path& workspace) {
  return files_in_dir(workspace / ".nexus" / "screenshots");
}

Attachment make_attachment(std::string relative_path,
                           std::uint32_t width = 10,
                           std::uint32_t height = 20,
                           std::uint64_t bytes = 123) {
  Attachment attachment;
  attachment.relative_path = std::move(relative_path);
  const std::size_t slash = attachment.relative_path.find_last_of('/');
  attachment.filename = slash == std::string::npos
                            ? attachment.relative_path
                            : attachment.relative_path.substr(slash + 1);
  attachment.width = width;
  attachment.height = height;
  attachment.bytes = bytes;
  return attachment;
}

std::string matching_name(unsigned index) {
  char buffer[80];
  std::snprintf(buffer, sizeof buffer,
                "shot-20260101-000000-%016llx-%04u.png",
                static_cast<unsigned long long>(index), 1u);
  return buffer;
}

std::vector<std::string> matching_names(unsigned first, unsigned last) {
  std::vector<std::string> names;
  for (unsigned i = first; i <= last; ++i) names.push_back(matching_name(i));
  return names;
}

struct Scratch {
  fs::path root;
  fs::path ws;

  Scratch() {
    static int count = 0;
    const auto stamp =
        std::chrono::steady_clock::now().time_since_epoch().count();
    root = fs::temp_directory_path() /
           ("nexus-screenshot-" + std::to_string(stamp) + "-" +
            std::to_string(++count));
    ws = root / "ws";
    fs::create_directories(ws);
  }

  ~Scratch() {
    std::error_code ignored;
    fs::remove_all(root, ignored);
  }
};

}  // namespace

TEST_CASE("U1: check_image_size accepts valid caps and rejects zero, side and pixel overflow") {
  std::string error = "stale";
  CHECK(check_image_size(7680, 4320, error));
  CHECK(error.empty());

  error = "stale";
  CHECK(check_image_size(8192, 4096, error));  // exactly 33,554,432 pixels
  CHECK(error.empty());

  error = "stale";
  CHECK_FALSE(check_image_size(8192, 4097, error));
  CHECK(error == kErrorTooManyPixels);

  error = "stale";
  CHECK_FALSE(check_image_size(8193, 1, error));
  CHECK(error == kErrorTooLargeSide);

  error = "stale";
  CHECK_FALSE(check_image_size(0, 1, error));
  CHECK(error == kErrorUnsupportedImage);

  error = "stale";
  CHECK_FALSE(check_image_size(1, 0, error));
  CHECK(error == kErrorUnsupportedImage);

  // Both sides over the limit and pixels over the limit: side is checked first.
  error = "stale";
  CHECK_FALSE(check_image_size(9000, 9000, error));
  CHECK(error == kErrorTooLargeSide);
}

TEST_CASE("U2: png_dimensions and validate_image validate signature, IHDR and metadata") {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::string error;

  REQUIRE(png_dimensions(kPng1x1, width, height, error));
  CHECK(width == 1);
  CHECK(height == 1);

  // Big-endian IHDR width/height; CRC and IEND are not required.
  auto header = png_header(258, 515);
  error.clear();
  REQUIRE(png_dimensions(header, width, height, error));
  CHECK(width == 258);
  CHECK(height == 515);

  auto bad_signature = png_header(1, 1);
  bad_signature[0] = 0x88;
  error.clear();
  CHECK_FALSE(png_dimensions(bad_signature, width, height, error));
  CHECK(error == kErrorUnsupportedImage);

  auto short_input = png_header(1, 1);
  short_input.resize(32);
  error.clear();
  CHECK_FALSE(png_dimensions(short_input, width, height, error));
  CHECK(error == kErrorUnsupportedImage);

  auto non_ihdr = png_header(1, 1, 13, "IDAT");
  error.clear();
  CHECK_FALSE(png_dimensions(non_ihdr, width, height, error));
  CHECK(error == kErrorUnsupportedImage);

  auto bad_ihdr_length = png_header(1, 1, 12, "IHDR");
  error.clear();
  CHECK_FALSE(png_dimensions(bad_ihdr_length, width, height, error));
  CHECK(error == kErrorUnsupportedImage);

  auto wide = png_header(9000, 1);
  error.clear();
  CHECK_FALSE(png_dimensions(wide, width, height, error));
  CHECK(error == kErrorTooLargeSide);

  // The byte cap is checked before the header.
  std::vector<std::uint8_t> too_many_bytes(kMaxImageBytes + 1, 0);
  error.clear();
  CHECK_FALSE(png_dimensions(too_many_bytes, width, height, error));
  CHECK(error == kErrorTooLargeBytes);

  auto zero_width = png_header(0, 1);
  error.clear();
  CHECK_FALSE(png_dimensions(zero_width, width, height, error));
  CHECK(error == kErrorUnsupportedImage);

  // validate_image: matching metadata passes; mismatching metadata fails.
  ClipboardImage image{1, 1, kPng1x1};
  error.clear();
  CHECK(validate_image(image, error));

  ClipboardImage bad_width{2, 1, kPng1x1};
  error.clear();
  CHECK_FALSE(validate_image(bad_width, error));
  CHECK(error == kErrorUnsupportedImage);

  ClipboardImage bad_height{1, 2, kPng1x1};
  error.clear();
  CHECK_FALSE(validate_image(bad_height, error));
  CHECK(error == kErrorUnsupportedImage);

  ClipboardImage huge{1, 1, std::vector<std::uint8_t>(kMaxImageBytes + 1, 0)};
  error.clear();
  CHECK_FALSE(validate_image(huge, error));
  CHECK(error == kErrorTooLargeBytes);
}

TEST_CASE("U3: decode_dib decodes 24-bit bottom-up rows with 8-byte stride padding") {
  DibSpec spec;
  spec.header_size = 40;
  spec.width = 2;
  spec.height = 2;
  spec.planes = 1;
  spec.bit_count = 24;
  spec.compression = 0;
  spec.size_image = 0xFFFFFFFF;  // ignored

  // Bottom-up: stored row 0 is output row 1 (bottom), row 1 is output row 0.
  // Each row has 6 pixel bytes plus 2 padding bytes.
  std::vector<std::uint8_t> pixels = {
      0x07, 0x08, 0x09, 0x0A, 0x0B, 0x0C, 0xEE, 0xDD,  // bottom row C, D
      0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0xCC, 0xBB,  // top row A, B
  };
  const auto dib = make_dib(spec, pixels);

  DecodedImage out;
  out.width = 99;
  out.height = 99;
  std::string error = "stale";
  REQUIRE(decode_dib(dib, out, error));
  CHECK(error.empty());
  CHECK(out.width == 2);
  CHECK(out.height == 2);
  const std::vector<std::uint8_t> expected = {
      0x01, 0x02, 0x03, 0xFF, 0x04, 0x05, 0x06, 0xFF,
      0x07, 0x08, 0x09, 0xFF, 0x0A, 0x0B, 0x0C, 0xFF,
  };
  CHECK(out.bgra == expected);
}

TEST_CASE("U4: decode_dib 32-bit alpha, top-down rows and opaque fallbacks") {
  // 32-bit top-down (negative height) with alpha mask: alpha is preserved
  // and rows are not reversed.
  DibSpec top_down;
  top_down.header_size = 56;
  top_down.width = 2;
  top_down.height = -2;
  top_down.planes = 1;
  top_down.bit_count = 32;
  top_down.compression = 0;
  top_down.alpha = 0xFF000000;
  std::vector<std::uint8_t> top_down_pixels = {
      0x10, 0x11, 0x12, 0x20, 0x30, 0x31, 0x32, 0x40,
      0x50, 0x51, 0x52, 0x80, 0x70, 0x71, 0x72, 0xFE,
  };
  {
    DecodedImage out;
    std::string error = "stale";
    REQUIRE(decode_dib(make_dib(top_down, top_down_pixels), out, error));
    CHECK(error.empty());
    CHECK(out.width == 2);
    CHECK(out.height == 2);
    CHECK(out.bgra == top_down_pixels);
  }

  // The same alpha-enabled image with every alpha zero becomes fully opaque.
  {
    std::vector<std::uint8_t> zero_alpha = {
        0x10, 0x11, 0x12, 0x00, 0x30, 0x31, 0x32, 0x00,
        0x50, 0x51, 0x52, 0x00, 0x70, 0x71, 0x72, 0x00,
    };
    DecodedImage out;
    std::string error = "stale";
    REQUIRE(decode_dib(make_dib(top_down, zero_alpha), out, error));
    CHECK(error.empty());
    const std::vector<std::uint8_t> expected = {
        0x10, 0x11, 0x12, 0xFF, 0x30, 0x31, 0x32, 0xFF,
        0x50, 0x51, 0x52, 0xFF, 0x70, 0x71, 0x72, 0xFF,
    };
    CHECK(out.bgra == expected);
  }

  // 40-byte BI_RGB 32-bit: the high byte is ignored and alpha is opaque.
  {
    DibSpec rgb40;
    rgb40.header_size = 40;
    rgb40.width = 2;
    rgb40.height = 1;
    rgb40.bit_count = 32;
    rgb40.compression = 0;
    std::vector<std::uint8_t> pixels = {
        0x01, 0x02, 0x03, 0x00, 0x04, 0x05, 0x06, 0xA5,
    };
    DecodedImage out;
    std::string error = "stale";
    REQUIRE(decode_dib(make_dib(rgb40, pixels), out, error));
    CHECK(error.empty());
    const std::vector<std::uint8_t> expected = {
        0x01, 0x02, 0x03, 0xFF, 0x04, 0x05, 0x06, 0xFF,
    };
    CHECK(out.bgra == expected);
  }

  // 40-byte BI_RGB 32-bit bottom-up: rows are reversed and alpha is opaque.
  {
    DibSpec bottom_up;
    bottom_up.header_size = 40;
    bottom_up.width = 1;
    bottom_up.height = 2;
    bottom_up.bit_count = 32;
    bottom_up.compression = 0;
    std::vector<std::uint8_t> pixels = {
        0x01, 0x02, 0x03, 0x77,  // bottom
        0x04, 0x05, 0x06, 0x88,  // top
    };
    DecodedImage out;
    std::string error;
    REQUIRE(decode_dib(make_dib(bottom_up, pixels), out, error));
    CHECK(out.width == 1);
    CHECK(out.height == 2);
    const std::vector<std::uint8_t> expected = {
        0x04, 0x05, 0x06, 0xFF, 0x01, 0x02, 0x03, 0xFF,
    };
    CHECK(out.bgra == expected);
  }

  // Header 52 has no alpha mask; 56/108/124 read the alpha mask at offset 52.
  {
    std::vector<std::uint8_t> pixels = {0x11, 0x22, 0x33, 0x00};
    DecodedImage out;
    std::string error;
    DibSpec h52;
    h52.header_size = 52;
    h52.width = 1;
    h52.height = 1;
    h52.bit_count = 32;
    h52.compression = 0;
    REQUIRE(decode_dib(make_dib(h52, pixels), out, error));
    const std::vector<std::uint8_t> opaque = {0x11, 0x22, 0x33, 0xFF};
    CHECK(out.bgra == opaque);

    for (const std::uint32_t header_size : {56u, 108u, 124u}) {
      DibSpec spec;
      spec.header_size = header_size;
      spec.width = 1;
      spec.height = 1;
      spec.bit_count = 32;
      spec.compression = 0;
      spec.alpha = 0xFF000000;
      std::vector<std::uint8_t> alpha_pixels = {0x11, 0x22, 0x33, 0x44};
      DecodedImage decoded;
      std::string err = "stale";
      REQUIRE(decode_dib(make_dib(spec, alpha_pixels), decoded, err));
      CHECK(err.empty());
      CHECK(decoded.bgra == alpha_pixels);
    }
  }
}

TEST_CASE("U5: decode_dib BI_BITFIELDS masks, alpha, truncation and cap errors") {
  // 40-byte header with standard BI_BITFIELDS masks; alpha mask zero is opaque.
  {
    DibSpec spec;
    spec.header_size = 40;
    spec.width = 1;
    spec.height = 1;
    spec.bit_count = 32;
    spec.compression = 3;
    spec.red = 0x00FF0000;
    spec.green = 0x0000FF00;
    spec.blue = 0x000000FF;
    std::vector<std::uint8_t> pixels = {0x11, 0x22, 0x33, 0x44};
    DecodedImage out;
    std::string error = "stale";
    REQUIRE(decode_dib(make_dib(spec, pixels), out, error));
    CHECK(error.empty());
    CHECK(out.width == 1);
    CHECK(out.height == 1);
    const std::vector<std::uint8_t> expected = {0x11, 0x22, 0x33, 0xFF};
    CHECK(out.bgra == expected);
  }

  // Nonstandard but valid disjoint masks: channels come from the mask bits.
  {
    DibSpec spec;
    spec.header_size = 40;
    spec.width = 1;
    spec.height = 1;
    spec.bit_count = 32;
    spec.compression = 3;
    spec.red = 0xFF000000;
    spec.green = 0x00FF0000;
    spec.blue = 0x0000FF00;
    std::vector<std::uint8_t> pixels = {0x99, 0x11, 0x22, 0x33};
    DecodedImage out;
    std::string error;
    REQUIRE(decode_dib(make_dib(spec, pixels), out, error));
    const std::vector<std::uint8_t> expected = {0x11, 0x22, 0x33, 0xFF};
    CHECK(out.bgra == expected);
  }

  // Header 56 with an alpha mask: the alpha channel is honoured.
  {
    DibSpec spec;
    spec.header_size = 56;
    spec.width = 1;
    spec.height = 1;
    spec.bit_count = 32;
    spec.compression = 3;
    spec.red = 0x00FF0000;
    spec.green = 0x0000FF00;
    spec.blue = 0x000000FF;
    spec.alpha = 0xFF000000;
    std::vector<std::uint8_t> pixels = {0x0A, 0x0B, 0x0C, 0x7F};
    DecodedImage out;
    std::string error;
    REQUIRE(decode_dib(make_dib(spec, pixels), out, error));
    const std::vector<std::uint8_t> expected = {0x0A, 0x0B, 0x0C, 0x7F};
    CHECK(out.bgra == expected);
  }

  // BI_BITFIELDS with alpha enabled and every alpha zero becomes opaque.
  {
    DibSpec spec;
    spec.header_size = 56;
    spec.width = 1;
    spec.height = 1;
    spec.bit_count = 32;
    spec.compression = 3;
    spec.red = 0x00FF0000;
    spec.green = 0x0000FF00;
    spec.blue = 0x000000FF;
    spec.alpha = 0xFF000000;
    std::vector<std::uint8_t> pixels = {0x0A, 0x0B, 0x0C, 0x00};
    DecodedImage out;
    std::string error;
    REQUIRE(decode_dib(make_dib(spec, pixels), out, error));
    const std::vector<std::uint8_t> expected = {0x0A, 0x0B, 0x0C, 0xFF};
    CHECK(out.bgra == expected);
  }

  // Invalid formats, masks, headers and payload lengths.
  {
    std::string error;
    DecodedImage out;

    DibSpec base;
    base.header_size = 40;
    base.width = 1;
    base.height = 1;
    base.bit_count = 24;
    base.compression = 3;
    base.red = 0x00FF0000;
    base.green = 0x0000FF00;
    base.blue = 0x000000FF;
    std::vector<std::uint8_t> four = {0, 0, 0, 0};

    error.clear();
    CHECK_FALSE(decode_dib(make_dib(base, four), out, error));
    CHECK(error == kErrorUnsupportedImage);  // 24-bit BI_BITFIELDS

    DibSpec sixteen = base;
    sixteen.bit_count = 16;
    sixteen.compression = 0;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(sixteen, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec jpeg = base;
    jpeg.bit_count = 24;
    jpeg.compression = 4;  // BI_JPEG
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(jpeg, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec overlap = base;
    overlap.bit_count = 32;
    overlap.red = 0x00FF0000;
    overlap.green = 0x00FF0000;
    overlap.blue = 0x000000FF;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(overlap, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec zero_mask = base;
    zero_mask.bit_count = 32;
    zero_mask.red = 0;
    zero_mask.green = 0x0000FF00;
    zero_mask.blue = 0x000000FF;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(zero_mask, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    // Truncated pixel data and missing masks.
    DibSpec valid32 = base;
    valid32.bit_count = 32;
    std::vector<std::uint8_t> truncated = {0x11, 0x22, 0x33};  // needs 4
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(valid32, truncated), out, error));
    CHECK(error == kErrorUnsupportedImage);

    auto no_pixels = make_dib(valid32, {});
    error.clear();
    CHECK_FALSE(decode_dib(no_pixels, out, error));
    CHECK(error == kErrorUnsupportedImage);

    auto missing_masks = make_dib(valid32, {});
    missing_masks.resize(40);
    error.clear();
    CHECK_FALSE(decode_dib(missing_masks, out, error));
    CHECK(error == kErrorUnsupportedImage);

    auto short_header = std::vector<std::uint8_t>(20, 0);
    put_le32(short_header, 0, 40);
    error.clear();
    CHECK_FALSE(decode_dib(short_header, out, error));
    CHECK(error == kErrorUnsupportedImage);

    // Invalid biSize, planes, dimensions.
    DibSpec bad_size;
    bad_size.header_size = 41;
    bad_size.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(bad_size, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec bad_planes;
    bad_planes.bit_count = 24;
    bad_planes.planes = 2;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(bad_planes, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec zero_width;
    zero_width.width = 0;
    zero_width.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(zero_width, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec negative_width;
    negative_width.width = -1;
    negative_width.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(negative_width, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec zero_height;
    zero_height.height = 0;
    zero_height.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(zero_height, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    DibSpec min_height;
    min_height.height = std::numeric_limits<std::int32_t>::min();
    min_height.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(min_height, four), out, error));
    CHECK(error == kErrorUnsupportedImage);

    // Caps are applied before pixel payload is required.
    DibSpec wide;
    wide.width = 9000;
    wide.height = 1;
    wide.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(wide, {}), out, error));
    CHECK(error == kErrorTooLargeSide);

    DibSpec huge;
    huge.width = 6000;
    huge.height = 6000;
    huge.bit_count = 24;
    error.clear();
    CHECK_FALSE(decode_dib(make_dib(huge, {}), out, error));
    CHECK(error == kErrorTooManyPixels);
  }
}

TEST_CASE("U6: content_hash and screenshot_filename use FNV-1a and UTC stamps") {
  CHECK(content_hash(bytes_of("abc")) == "e71fa2190541574b");
  CHECK(content_hash(bytes_of("")) == "cbf29ce484222325");
  CHECK(content_hash(bytes_of("abc")).size() == 16);

  CHECK(screenshot_filename(kExampleNowMs, bytes_of("abc"), 1) ==
        "shot-20261224-143200-e71fa2190541574b-0001.png");
  CHECK(screenshot_filename(kExampleNowMs, bytes_of("abc"), 42) ==
        "shot-20261224-143200-e71fa2190541574b-0042.png");
  CHECK(screenshot_filename(kExampleNowMs, bytes_of("abc"), 9999) ==
        "shot-20261224-143200-e71fa2190541574b-9999.png");

  // UTC epoch and millisecond truncation.
  CHECK(screenshot_filename(0, bytes_of("abc"), 1) ==
        "shot-19700101-000000-e71fa2190541574b-0001.png");
  CHECK(screenshot_filename(kExampleNowMs + 999, bytes_of("abc"), 1) ==
        "shot-20261224-143200-e71fa2190541574b-0001.png");

  const std::string name =
      screenshot_filename(kExampleNowMs, bytes_of("abc"), 7);
  CHECK(name.find('\\') == std::string::npos);
  CHECK(name.find('/') == std::string::npos);
  CHECK(name.find(' ') == std::string::npos);
  CHECK(name.find("..") == std::string::npos);
  CHECK(name.find(':') == std::string::npos);
}

TEST_CASE("U7: save_screenshot writes exact PNG bytes and returns a safe relative path") {
  Scratch scratch;
  ClipboardImage image{1, 1, kPng1x1};
  std::string error = "stale";

  const auto saved =
      save_screenshot(scratch.ws, image, kExampleNowMs, error);
  REQUIRE(saved.has_value());
  CHECK(error.empty());
  CHECK(saved->filename == kPng1x1Name);
  CHECK(saved->relative_path == ".nexus/screenshots/" + kPng1x1Name);
  CHECK(saved->width == 1);
  CHECK(saved->height == 1);
  CHECK(saved->bytes == kPng1x1.size());

  CHECK(saved->relative_path.find('\\') == std::string::npos);
  CHECK(saved->relative_path.find(':') == std::string::npos);
  CHECK(saved->relative_path.rfind("/", 0) != 0);
  CHECK(fs::path(saved->relative_path).is_relative());
  CHECK(saved->filename.find('/') == std::string::npos);
  CHECK(saved->filename.find('\\') == std::string::npos);

  const fs::path final_path =
      scratch.ws / ".nexus" / "screenshots" / saved->filename;
  REQUIRE(fs::is_regular_file(final_path));
  CHECK(read_uint8(final_path) == kPng1x1);
  CHECK(screenshot_files(scratch.ws) ==
        std::vector<std::string>{kPng1x1Name});
  CHECK_FALSE(has_tmp_under(scratch.ws));
}

TEST_CASE("U8: save_screenshot never replaces an existing ordinal and tries the next") {
  Scratch scratch;
  const fs::path directory = scratch.ws / ".nexus" / "screenshots";
  fs::create_directories(directory);
  const std::vector<std::uint8_t> sentinel = {'S', 'E', 'N', 'T', 'I', 'N',
                                              'E', 'L'};
  write_bytes(directory / kPng1x1Name, sentinel);

  ClipboardImage image{1, 1, kPng1x1};
  std::string error;
  const auto saved =
      save_screenshot(scratch.ws, image, kExampleNowMs, error);
  REQUIRE(saved.has_value());
  CHECK(error.empty());

  const std::string second_name =
      "shot-20261224-143200-" + kPng1x1Hash + "-0002.png";
  CHECK(saved->filename == second_name);
  CHECK(saved->relative_path == ".nexus/screenshots/" + second_name);
  CHECK(read_uint8(directory / kPng1x1Name) == sentinel);
  CHECK(read_uint8(directory / second_name) == kPng1x1);
  CHECK_FALSE(has_tmp_under(scratch.ws));
}

TEST_CASE("U9: save_screenshot rejects missing workspace, unsafe entries and oversized images") {
  ClipboardImage image{1, 1, kPng1x1};

  // Empty workspace.
  {
    std::string error = "stale";
    const auto saved = save_screenshot(fs::path{}, image, kExampleNowMs, error);
    CHECK_FALSE(saved.has_value());
    CHECK(error == kErrorNoWorkspace);

    // Image validation happens before the workspace check.
    ClipboardImage mismatched{2, 1, kPng1x1};
    error = "stale";
    const auto invalid =
        save_screenshot(fs::path{}, mismatched, kExampleNowMs, error);
    CHECK_FALSE(invalid.has_value());
    CHECK(error == kErrorUnsupportedImage);
  }

  // .nexus is a regular file.
  {
    Scratch scratch;
    write_bytes(scratch.ws / ".nexus", "sentinel");
    std::string error = "stale";
    const auto saved =
        save_screenshot(scratch.ws, image, kExampleNowMs, error);
    CHECK_FALSE(saved.has_value());
    CHECK(error == kErrorSave);
    CHECK(read_bytes(scratch.ws / ".nexus") == "sentinel");
    CHECK_FALSE(fs::exists(scratch.ws / ".nexus" / "screenshots"));
    CHECK_FALSE(has_tmp_under(scratch.ws));
  }

  // .nexus/screenshots is a regular file.
  {
    Scratch scratch;
    write_bytes(scratch.ws / ".nexus" / "screenshots", "sentinel");
    std::string error = "stale";
    const auto saved =
        save_screenshot(scratch.ws, image, kExampleNowMs, error);
    CHECK_FALSE(saved.has_value());
    CHECK(error == kErrorSave);
    CHECK(read_bytes(scratch.ws / ".nexus" / "screenshots") == "sentinel");
    CHECK_FALSE(has_tmp_under(scratch.ws));
  }

  // PNG over 16 MiB.
  {
    Scratch scratch;
    ClipboardImage oversized;
    oversized.width = 1;
    oversized.height = 1;
    oversized.png.assign(kMaxImageBytes + 1, 0);
    std::string error = "stale";
    const auto saved =
        save_screenshot(scratch.ws, oversized, kExampleNowMs, error);
    CHECK_FALSE(saved.has_value());
    CHECK(error == kErrorTooLargeBytes);
    CHECK(screenshot_files(scratch.ws).empty());
    CHECK_FALSE(has_tmp_under(scratch.ws));
  }

  // A side over 8192 pixels.
  {
    Scratch scratch;
    ClipboardImage wide{8193, 1, png_header(8193, 1)};
    std::string error = "stale";
    const auto saved =
        save_screenshot(scratch.ws, wide, kExampleNowMs, error);
    CHECK_FALSE(saved.has_value());
    CHECK(error == kErrorTooLargeSide);
    CHECK(screenshot_files(scratch.ws).empty());
    CHECK_FALSE(has_tmp_under(scratch.ws));
  }
}

TEST_CASE("U10: files_to_prune implements the 100-file retention rule") {
  const std::vector<std::string> nonmatching = {
      "notes.txt",
      "shot-20260101-000000-0123456789ABCDEF-0001.png",  // uppercase hex
      "shot-20260101-000000-0123456789abcde-0001.png",   // 15 hex
      "shot-20260101-000000-0123456789abcdefg-0001.png", // 17 hex
      "shot-20260101-00000-0123456789abcdef-0001.png",   // 5 time digits
      "shot-20260101-000000-0123456789abcdef-00001.png", // 5 ordinal digits
      "shot-20260101-000000-0123456789abcdef-0001.png.tmp",
      "shot-20260101-000000-0123456789abcdef-0001.PNG",
      "xshot-20260101-000000-0123456789abcdef-0001.png",
      "shot-20260101-000000-0123456789abcdef-0001.png/",
  };

  // 101 matching old names (keep is newest, present), unsorted plus nonmatching.
  {
    std::vector<std::string> existing;
    for (unsigned i = 101; i >= 1; --i) {
      existing.push_back(matching_name(i));
      if ((i % 10) == 0) existing.push_back(nonmatching[i % nonmatching.size()]);
    }
    existing.push_back(nonmatching[0]);
    const auto pruned = files_to_prune(existing, matching_name(101));
    CHECK(pruned == std::vector<std::string>{matching_name(1)});
  }

  // 102 matching old names: the two oldest are returned in ascending order.
  {
    std::vector<std::string> existing;
    for (unsigned i = 102; i >= 1; --i) existing.push_back(matching_name(i));
    const auto pruned = files_to_prune(existing, matching_name(102));
    CHECK(pruned ==
          std::vector<std::string>{matching_name(1), matching_name(2)});
  }

  // keep is the oldest existing name: preserve it and prune the next oldest.
  {
    const auto existing = matching_names(1, 101);
    const auto pruned = files_to_prune(existing, matching_name(1));
    CHECK(pruned == std::vector<std::string>{matching_name(2)});
  }

  // 100 matching names including keep: nothing is pruned.
  {
    const auto existing = matching_names(1, 100);
    CHECK(files_to_prune(existing, matching_name(100)).empty());
  }

  // keep matches but is absent from existing: it is counted.
  {
    const auto existing = matching_names(1, 99);
    CHECK(files_to_prune(existing, matching_name(100)).empty());

    const auto hundred = matching_names(1, 100);
    CHECK(files_to_prune(hundred, matching_name(101)) ==
          std::vector<std::string>{matching_name(1)});
  }

  // A nonmatching keep is not counted as a matching file.
  {
    const auto existing = matching_names(1, 101);
    CHECK(files_to_prune(existing, "notes.txt") ==
          std::vector<std::string>{matching_name(1)});
  }

  // Many nonmatching names never increase the count.
  {
    std::vector<std::string> existing = matching_names(1, 100);
    existing.insert(existing.end(), nonmatching.begin(), nonmatching.end());
    CHECK(files_to_prune(existing, matching_name(100)).empty());
  }
}

TEST_CASE("Saving: a successful save prunes the oldest generated screenshot") {
  Scratch scratch;
  const fs::path directory = scratch.ws / ".nexus" / "screenshots";
  fs::create_directories(directory);
  for (unsigned i = 1; i <= 100; ++i) {
    write_bytes(directory / matching_name(i), "old");
  }
  write_bytes(directory / "notes.txt", "keep me");

  ClipboardImage image{1, 1, kPng1x1};
  std::string error;
  const auto saved =
      save_screenshot(scratch.ws, image, kExampleNowMs, error);
  REQUIRE(saved.has_value());
  CHECK(error.empty());
  CHECK(saved->filename == kPng1x1Name);
  CHECK_FALSE(fs::exists(directory / matching_name(1)));
  for (unsigned i = 2; i <= 100; ++i) {
    CHECK(fs::exists(directory / matching_name(i)));
  }
  CHECK(fs::exists(directory / "notes.txt"));
  CHECK(fs::exists(directory / kPng1x1Name));
  CHECK_FALSE(has_tmp_under(scratch.ws));
}

TEST_CASE("U11: attachment add, remove, clear and draft_sendable") {
  AttachmentDraft draft;
  CHECK(can_add_attachment(draft));
  std::string error = "stale";

  for (std::size_t i = 0; i < kMaxAttachments; ++i) {
    const std::string path = ".nexus/screenshots/p" + std::to_string(i) + ".png";
    error = "stale";
    CHECK(add_attachment(draft, make_attachment(path), error));
    CHECK(error.empty());
    CHECK(draft.items.size() == i + 1);
    CHECK(can_add_attachment(draft) == (i + 1 < kMaxAttachments));
  }
  REQUIRE(draft.items.size() == 8);
  CHECK(draft.items.front().relative_path == ".nexus/screenshots/p0.png");
  CHECK(draft.items.back().relative_path == ".nexus/screenshots/p7.png");

  error = "stale";
  CHECK_FALSE(add_attachment(draft, make_attachment("ninth"), error));
  CHECK(error == kErrorTooManyAttachments);
  CHECK(draft.items.size() == 8);
  CHECK(draft.items.front().relative_path == ".nexus/screenshots/p0.png");
  CHECK(draft.items.back().relative_path == ".nexus/screenshots/p7.png");

  // remove_attachment erases an existing index and reports out-of-range misses.
  AttachmentDraft three;
  error.clear();
  REQUIRE(add_attachment(three, make_attachment("a"), error));
  REQUIRE(add_attachment(three, make_attachment("b"), error));
  REQUIRE(add_attachment(three, make_attachment("c"), error));
  CHECK(remove_attachment(three, 1));
  REQUIRE(three.items.size() == 2);
  CHECK(three.items[0].relative_path == "a");
  CHECK(three.items[1].relative_path == "c");
  CHECK_FALSE(remove_attachment(three, 2));
  CHECK_FALSE(remove_attachment(three, 99));
  CHECK(three.items.size() == 2);

  AttachmentDraft empty;
  CHECK_FALSE(remove_attachment(empty, 0));

  clear_attachments(three);
  CHECK(three.items.empty());
  clear_attachments(three);
  CHECK(three.items.empty());

  // draft_sendable: attachments count, and any byte outside " \t\r\n" counts.
  AttachmentDraft no_items;
  CHECK_FALSE(draft_sendable("", no_items));
  CHECK_FALSE(draft_sendable(" \n", no_items));
  CHECK_FALSE(draft_sendable(" \t\r\n", no_items));
  CHECK(draft_sendable("x", no_items));
  CHECK(draft_sendable("  x ", no_items));
  CHECK(draft_sendable(std::string_view("\0", 1), no_items));

  AttachmentDraft one_item;
  error.clear();
  REQUIRE(add_attachment(one_item, make_attachment("a"), error));
  CHECK(draft_sendable("", one_item));
  CHECK(draft_sendable(" \n", one_item));
  CHECK(draft_sendable("x", one_item));

  // Removing/clearing attachments never deletes the saved file.
  Scratch scratch;
  const auto saved = save_screenshot(scratch.ws, ClipboardImage{1, 1, kPng1x1},
                                     kExampleNowMs, error);
  REQUIRE(saved.has_value());
  AttachmentDraft saved_draft;
  error.clear();
  REQUIRE(add_attachment(saved_draft, *saved, error));
  CHECK(remove_attachment(saved_draft, 0));
  CHECK(fs::exists(scratch.ws / fs::path(saved->relative_path)));
  error.clear();
  REQUIRE(add_attachment(saved_draft, *saved, error));
  clear_attachments(saved_draft);
  CHECK(fs::exists(scratch.ws / fs::path(saved->relative_path)));
}

TEST_CASE("U12: compose_message builds the exact attachment block") {
  const Attachment a = make_attachment(".nexus/screenshots/a.png");
  const Attachment b = make_attachment(".nexus/screenshots/b.png");

  const std::string block_a =
      "[Nexus screenshot attachments]\n"
      "The user attached image files to this message. Read every image file "
      "listed below with your file-reading tools before planning or acting; "
      "do not modify or delete them. They are saved in the workspace at:\n"
      "- .nexus/screenshots/a.png";
  const std::string block_ab =
      "[Nexus screenshot attachments]\n"
      "The user attached image files to this message. Read every image file "
      "listed below with your file-reading tools before planning or acting; "
      "do not modify or delete them. They are saved in the workspace at:\n"
      "- .nexus/screenshots/a.png\n"
      "- .nexus/screenshots/b.png";

  CHECK_FALSE(block_a.ends_with('\n'));
  CHECK_FALSE(block_ab.ends_with('\n'));

  AttachmentDraft none;
  AttachmentDraft one;
  one.items.push_back(a);
  AttachmentDraft two;
  two.items.push_back(a);
  two.items.push_back(b);

  CHECK(compose_message("Fix.", one) == "Fix.\n\n" + block_a);
  CHECK(compose_message("Fix.\n", one) == "Fix.\n\n" + block_a);
  CHECK(compose_message("Fix.\n\n", one) == "Fix.\n\n" + block_a);
  CHECK(compose_message("  \n", one) == block_a);
  CHECK(compose_message("", one) == block_a);
  CHECK(compose_message("\t \r\n", one) == block_a);

  CHECK(compose_message("  x ", none) == "  x ");
  CHECK(compose_message("", none) == "");
  CHECK(compose_message("Fix.\n", none) == "Fix.\n");

  CHECK(compose_message("Fix.", two) == "Fix.\n\n" + block_ab);
  CHECK(compose_message("", two) == block_ab);
  CHECK(compose_message("Fix.\n", two).back() != '\n');
  CHECK(compose_message("Fix.", two).find("[Nexus steering") ==
        std::string::npos);
}

TEST_CASE("U13: caps, error constants and returned error strings are exact") {
  CHECK(kMaxAttachments == 8);
  CHECK(kMaxImageBytes == 16ull * 1024 * 1024);
  CHECK(kMaxImageSide == 8192);
  CHECK(kMaxImagePixels == 33'554'432);
  CHECK(kMaxRetainedScreenshots == 100);
  CHECK(kScreenshotsFolder == ".nexus/screenshots");

  CHECK(kErrorClipboard == "Could not read the clipboard. Try again.");
  CHECK(kErrorUnsupportedImage == "Unsupported clipboard image.");
  CHECK(kErrorTooLargeBytes == "Screenshot is too large: maximum 16 MiB.");
  CHECK(kErrorTooLargeSide ==
        "Screenshot is too large: maximum 8192 pixels per side.");
  CHECK(kErrorTooManyPixels ==
        "Screenshot is too large: maximum 32 megapixels.");
  CHECK(kErrorTooManyAttachments ==
        "You can attach up to 8 screenshots to one message.");
  CHECK(kErrorNoWorkspace == "Choose a workspace folder");
  CHECK(kErrorSave ==
        "Could not save the screenshot. Check that the workspace is writable.");

  AttachmentDraft draft;
  std::string error;
  for (std::size_t i = 0; i < kMaxAttachments; ++i) {
    REQUIRE(add_attachment(draft, make_attachment("a"), error));
  }
  error.clear();
  CHECK_FALSE(add_attachment(draft, make_attachment("a"), error));
  CHECK(error == kErrorTooManyAttachments);

  error.clear();
  const auto no_workspace =
      save_screenshot(fs::path{}, ClipboardImage{1, 1, kPng1x1},
                      kExampleNowMs, error);
  CHECK_FALSE(no_workspace.has_value());
  CHECK(error == kErrorNoWorkspace);

  Scratch scratch;
  write_bytes(scratch.ws / ".nexus", "file");
  error.clear();
  const auto save_error =
      save_screenshot(scratch.ws, ClipboardImage{1, 1, kPng1x1},
                      kExampleNowMs, error);
  CHECK_FALSE(save_error.has_value());
  CHECK(error == kErrorSave);
}

TEST_CASE("multi-root C2 screenshot messaging uses an absolute path when supplied") {
  AttachmentDraft draft;
  draft.items.push_back(make_attachment(".nexus/screenshots/a.png"));
  const std::string prefix =
      "Fix.\n\n[Nexus screenshot attachments]\n"
      "The user attached image files to this message. Read every image file "
      "listed below with your file-reading tools before planning or acting; "
      "do not modify or delete them. They are saved in the workspace at:\n- ";
  CHECK(compose_message("Fix.", draft) == prefix + ".nexus/screenshots/a.png");
  draft.items.front().absolute_path = "C:/w/app/.nexus/screenshots/a.png";
  CHECK(compose_message("Fix.", draft) == prefix + "C:/w/app/.nexus/screenshots/a.png");
}
