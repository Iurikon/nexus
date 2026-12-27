#include <app/screenshot_paste.h>

#include <algorithm>
#include <atomic>
#include <bit>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <limits>
#include <system_error>
#include <utility>

#include <platform.h>

namespace nexus::app {

namespace {

constexpr std::uint8_t kPngSignature[8] = {0x89, 0x50, 0x4E, 0x47, 0x0D, 0x0A, 0x1A, 0x0A};

std::uint32_t read_be32(const std::uint8_t* p) {
  return (static_cast<std::uint32_t>(p[0]) << 24) |
         (static_cast<std::uint32_t>(p[1]) << 16) |
         (static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

std::uint32_t read_le32(const std::uint8_t* p) {
  return static_cast<std::uint32_t>(p[0]) | (static_cast<std::uint32_t>(p[1]) << 8) |
         (static_cast<std::uint32_t>(p[2]) << 16) |
         (static_cast<std::uint32_t>(p[3]) << 24);
}

std::uint16_t read_le16(const std::uint8_t* p) {
  return static_cast<std::uint16_t>(p[0] | (static_cast<std::uint16_t>(p[1]) << 8));
}

std::int32_t read_le32s(const std::uint8_t* p) {
  return static_cast<std::int32_t>(read_le32(p));
}

bool is_blank(std::string_view text) {
  for (char c : text) {
    if (c != ' ' && c != '\t' && c != '\r' && c != '\n') return false;
  }
  return true;
}

bool is_contiguous_mask(std::uint32_t mask) {
  if (mask == 0) return false;
  const std::uint32_t shifted = mask >> std::countr_zero(mask);
  return (shifted & (shifted + 1)) == 0;
}

struct ChannelMask {
  std::uint32_t mask = 0;
  unsigned shift = 0;
  unsigned bits = 0;
};

ChannelMask make_channel_mask(std::uint32_t mask) {
  ChannelMask result;
  result.mask = mask;
  if (mask == 0) return result;
  result.shift = static_cast<unsigned>(std::countr_zero(mask));
  result.bits = static_cast<unsigned>(std::popcount(mask));
  return result;
}

std::uint8_t extract_channel(std::uint32_t pixel, const ChannelMask& channel) {
  if (channel.mask == 0) return 0;
  const std::uint32_t value = (pixel & channel.mask) >> channel.shift;
  if (channel.bits >= 8) return static_cast<std::uint8_t>((value >> (channel.bits - 8)) & 0xFFu);
  if (channel.bits == 0) return 0;
  const std::uint32_t max = (1u << channel.bits) - 1u;
  return static_cast<std::uint8_t>((value * 255u) / max);
}

bool masks_disjoint(std::uint32_t a, std::uint32_t b) { return (a & b) == 0; }

void set_error(std::string& error, std::string_view message) { error = std::string(message); }

bool ensure_real_directory(const std::filesystem::path& path) {
  namespace fs = std::filesystem;
  std::error_code ec;
  fs::file_status status = fs::symlink_status(path, ec);
  if (!ec && fs::exists(status)) {
    return !fs::is_symlink(status) && fs::is_directory(status);
  }
  if (ec && ec != std::errc::no_such_file_or_directory) return false;
  ec.clear();
  if (!fs::create_directory(path, ec)) return false;
  status = fs::symlink_status(path, ec);
  return !ec && !fs::is_symlink(status) && fs::is_directory(status);
}

bool matches_prune_pattern(std::string_view name) {
  if (name.size() != 46) return false;
  if (name.substr(0, 5) != "shot-") return false;
  if (name[13] != '-' || name[20] != '-' || name[37] != '-') return false;
  if (name.substr(42, 4) != ".png") return false;
  auto digits = [](char c) { return c >= '0' && c <= '9'; };
  auto hex = [&](char c) { return digits(c) || (c >= 'a' && c <= 'f'); };
  for (std::size_t i = 5; i < 13; ++i) {
    if (!digits(name[i])) return false;
  }
  for (std::size_t i = 14; i < 20; ++i) {
    if (!digits(name[i])) return false;
  }
  for (std::size_t i = 21; i < 37; ++i) {
    if (!hex(name[i])) return false;
  }
  for (std::size_t i = 38; i < 42; ++i) {
    if (!digits(name[i])) return false;
  }
  return true;
}

std::uint64_t next_temp_counter() {
  static std::atomic<std::uint64_t> counter{0};
  return counter.fetch_add(1, std::memory_order_relaxed);
}

// Gives the file its name, but never replaces another one.
bool publish(const std::filesystem::path& from, const std::filesystem::path& to) {
#if defined(_WIN32)
  return _wrename(from.c_str(), to.c_str()) == 0;
#else
  std::error_code ec;
  std::filesystem::create_hard_link(from, to, ec);   // fails if the name is taken
  if (!ec) {
    std::filesystem::remove(from, ec);
    return true;
  }
  // Some drives have no hard links. Only this program writes names like these.
  std::error_code taken;
  if (std::filesystem::symlink_status(to, taken).type() != std::filesystem::file_type::not_found) return false;
  std::filesystem::rename(from, to, ec);
  return !ec;
#endif
}

bool write_all(std::ofstream& file, std::span<const std::uint8_t> bytes) {
  if (bytes.empty()) return true;
  file.write(reinterpret_cast<const char*>(bytes.data()),
             static_cast<std::streamsize>(bytes.size()));
  return file.good();
}

}  // namespace

bool check_image_size(std::uint32_t width, std::uint32_t height, std::string& error) {
  if (width == 0 || height == 0) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (width > kMaxImageSide || height > kMaxImageSide) {
    set_error(error, kErrorTooLargeSide);
    return false;
  }
  if (static_cast<std::uint64_t>(width) * static_cast<std::uint64_t>(height) > kMaxImagePixels) {
    set_error(error, kErrorTooManyPixels);
    return false;
  }
  error.clear();
  return true;
}

bool png_dimensions(std::span<const std::uint8_t> png, std::uint32_t& width,
                    std::uint32_t& height, std::string& error) {
  if (png.size() > kMaxImageBytes) {
    set_error(error, kErrorTooLargeBytes);
    return false;
  }
  if (png.size() < 33) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  for (std::size_t i = 0; i < sizeof(kPngSignature); ++i) {
    if (png[i] != kPngSignature[i]) {
      set_error(error, kErrorUnsupportedImage);
      return false;
    }
  }
  if (read_be32(&png[8]) != 13 || png[12] != 'I' || png[13] != 'H' || png[14] != 'D' ||
      png[15] != 'R') {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  const std::uint32_t w = read_be32(&png[16]);
  const std::uint32_t h = read_be32(&png[20]);
  if (!check_image_size(w, h, error)) return false;
  width = w;
  height = h;
  error.clear();
  return true;
}

bool validate_image(const ClipboardImage& image, std::string& error) {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  if (!png_dimensions(image.png, width, height, error)) return false;
  if (image.width != width || image.height != height) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  error.clear();
  return true;
}

bool decode_dib(std::span<const std::uint8_t> dib, DecodedImage& out, std::string& error) {
  if (dib.size() < 4) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  const std::uint32_t header_size = read_le32(&dib[0]);
  if (header_size != 40 && header_size != 52 && header_size != 56 && header_size != 108 &&
      header_size != 124) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (dib.size() < header_size) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }

  const std::int32_t raw_width = read_le32s(&dib[4]);
  const std::int32_t raw_height = read_le32s(&dib[8]);
  const std::uint16_t planes = read_le16(&dib[12]);
  const std::uint16_t bit_count = read_le16(&dib[14]);
  const std::uint32_t compression = read_le32(&dib[16]);

  constexpr std::uint32_t kBiRgb = 0;
  constexpr std::uint32_t kBiBitfields = 3;

  if (planes != 1) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (bit_count != 24 && bit_count != 32) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (compression != kBiRgb && compression != kBiBitfields) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (compression == kBiBitfields && bit_count != 32) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (raw_width <= 0) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }
  if (raw_height == 0 || raw_height == std::numeric_limits<std::int32_t>::min()) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }

  const bool top_down = raw_height < 0;
  const std::uint32_t width = static_cast<std::uint32_t>(raw_width);
  const std::uint32_t height =
      top_down ? static_cast<std::uint32_t>(-raw_height) : static_cast<std::uint32_t>(raw_height);

  const bool bitfields = compression == kBiBitfields;
  const bool extended_header = header_size == 56 || header_size == 108 || header_size == 124;
  const std::uint64_t pixel_offset =
      (header_size == 40 && bitfields) ? 52ull : static_cast<std::uint64_t>(header_size);

  std::uint32_t red_mask = 0;
  std::uint32_t green_mask = 0;
  std::uint32_t blue_mask = 0;
  std::uint32_t alpha_mask = 0;

  if (bitfields) {
    if (dib.size() < 52) {
      set_error(error, kErrorUnsupportedImage);
      return false;
    }
    red_mask = read_le32(&dib[40]);
    green_mask = read_le32(&dib[44]);
    blue_mask = read_le32(&dib[48]);
    if (extended_header) alpha_mask = read_le32(&dib[52]);
    if (red_mask == 0 || green_mask == 0 || blue_mask == 0 || !is_contiguous_mask(red_mask) ||
        !is_contiguous_mask(green_mask) || !is_contiguous_mask(blue_mask) ||
        (alpha_mask != 0 && !is_contiguous_mask(alpha_mask)) ||
        !masks_disjoint(red_mask, green_mask) || !masks_disjoint(red_mask, blue_mask) ||
        !masks_disjoint(green_mask, blue_mask) ||
        !masks_disjoint(alpha_mask, red_mask) || !masks_disjoint(alpha_mask, green_mask) ||
        !masks_disjoint(alpha_mask, blue_mask)) {
      set_error(error, kErrorUnsupportedImage);
      return false;
    }
  } else if (extended_header) {
    alpha_mask = read_le32(&dib[52]);
  }

  if (!check_image_size(width, height, error)) return false;

  const std::uint64_t stride =
      ((static_cast<std::uint64_t>(width) * bit_count + 31ull) / 32ull) * 4ull;
  const std::uint64_t pixel_bytes = stride * static_cast<std::uint64_t>(height);
  if (pixel_offset > std::numeric_limits<std::uint64_t>::max() - pixel_bytes ||
      pixel_offset + pixel_bytes > static_cast<std::uint64_t>(dib.size())) {
    set_error(error, kErrorUnsupportedImage);
    return false;
  }

  bool alpha_enabled = false;
  if (bitfields) {
    alpha_enabled = alpha_mask != 0;
  } else if (bit_count == 32 && extended_header && alpha_mask == 0xFF000000u) {
    alpha_enabled = true;
  }

  const ChannelMask red = make_channel_mask(red_mask);
  const ChannelMask green = make_channel_mask(green_mask);
  const ChannelMask blue = make_channel_mask(blue_mask);
  const ChannelMask alpha = make_channel_mask(alpha_mask);

  const std::size_t pixel_base = static_cast<std::size_t>(pixel_offset);
  const std::size_t row_stride = static_cast<std::size_t>(stride);
  const std::size_t row_bytes = static_cast<std::size_t>(width) * 4u;

  DecodedImage decoded;
  decoded.width = width;
  decoded.height = height;
  decoded.bgra.resize(static_cast<std::size_t>(width) * height * 4u);

  bool any_alpha_nonzero = false;

  for (std::uint32_t y = 0; y < height; ++y) {
    const std::uint32_t source_row = top_down ? y : (height - 1u - y);
    const std::uint8_t* src = dib.data() + pixel_base + static_cast<std::size_t>(source_row) * row_stride;
    std::uint8_t* dst = decoded.bgra.data() + static_cast<std::size_t>(y) * row_bytes;
    for (std::uint32_t x = 0; x < width; ++x) {
      std::uint8_t b = 0;
      std::uint8_t g = 0;
      std::uint8_t r = 0;
      std::uint8_t a = 255;
      if (bit_count == 24) {
        const std::uint8_t* px = src + static_cast<std::size_t>(x) * 3u;
        b = px[0];
        g = px[1];
        r = px[2];
      } else if (bitfields) {
        const std::uint32_t px = read_le32(src + static_cast<std::size_t>(x) * 4u);
        r = extract_channel(px, red);
        g = extract_channel(px, green);
        b = extract_channel(px, blue);
        a = alpha_enabled ? extract_channel(px, alpha) : static_cast<std::uint8_t>(255);
      } else {
        const std::uint8_t* px = src + static_cast<std::size_t>(x) * 4u;
        b = px[0];
        g = px[1];
        r = px[2];
        a = alpha_enabled ? px[3] : static_cast<std::uint8_t>(255);
      }
      std::uint8_t* out_px = dst + static_cast<std::size_t>(x) * 4u;
      out_px[0] = b;
      out_px[1] = g;
      out_px[2] = r;
      out_px[3] = a;
      if (a != 0) any_alpha_nonzero = true;
    }
  }

  if (alpha_enabled && !any_alpha_nonzero) {
    for (std::size_t i = 3; i < decoded.bgra.size(); i += 4) decoded.bgra[i] = 255;
  }

  out = std::move(decoded);
  error.clear();
  return true;
}

std::string content_hash(std::span<const std::uint8_t> png) {
  std::uint64_t hash = 14695981039346656037ull;
  for (std::uint8_t byte : png) {
    hash ^= static_cast<std::uint64_t>(byte);
    hash *= 1099511628211ull;
  }
  static constexpr char kHex[] = "0123456789abcdef";
  std::string result(16, '0');
  for (int i = 15; i >= 0; --i) {
    result[static_cast<std::size_t>(i)] = kHex[hash & 0xFu];
    hash >>= 4;
  }
  return result;
}

std::string screenshot_filename(std::int64_t now_ms, std::span<const std::uint8_t> png,
                                std::uint32_t ordinal) {
  std::int64_t seconds = now_ms / 1000;
  if (now_ms % 1000 < 0) --seconds;
  std::time_t time = static_cast<std::time_t>(seconds);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &time);
#else
  gmtime_r(&time, &utc);
#endif
  char stamp[32] = {};
  std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d-%02d%02d%02d", utc.tm_year + 1900,
                utc.tm_mon + 1, utc.tm_mday, utc.tm_hour, utc.tm_min, utc.tm_sec);

  std::uint32_t bounded_ordinal = ordinal;
  if (bounded_ordinal < 1) bounded_ordinal = 1;
  if (bounded_ordinal > 9999) bounded_ordinal = 9999;

  char suffix[16] = {};
  std::snprintf(suffix, sizeof(suffix), "%04u", static_cast<unsigned>(bounded_ordinal));

  std::string filename = "shot-";
  filename += stamp;
  filename += '-';
  filename += content_hash(png);
  filename += '-';
  filename += suffix;
  filename += ".png";
  return filename;
}

bool can_add_attachment(const AttachmentDraft& draft) {
  return draft.items.size() < kMaxAttachments;
}

bool add_attachment(AttachmentDraft& draft, Attachment attachment, std::string& error) {
  if (!can_add_attachment(draft)) {
    set_error(error, kErrorTooManyAttachments);
    return false;
  }
  draft.items.push_back(std::move(attachment));
  error.clear();
  return true;
}

bool remove_attachment(AttachmentDraft& draft, std::size_t index) {
  if (index >= draft.items.size()) return false;
  draft.items.erase(draft.items.begin() + static_cast<std::ptrdiff_t>(index));
  return true;
}

void clear_attachments(AttachmentDraft& draft) { draft.items.clear(); }

bool draft_sendable(std::string_view typed, const AttachmentDraft& draft) {
  return !draft.items.empty() || !is_blank(typed);
}

std::string compose_message(std::string_view typed, const AttachmentDraft& draft) {
  if (draft.items.empty()) return std::string(typed);

  std::string block =
      "[Nexus screenshot attachments]\n"
      "The user attached image files to this message. Read every image file listed below with "
      "your file-reading tools before planning or acting; do not modify or delete them. They are "
      "saved in the workspace at:";
  for (const Attachment& item : draft.items) {
    block += "\n- ";
    block += item.absolute_path.empty() ? item.relative_path : item.absolute_path;
  }

  if (is_blank(typed)) return block;

  std::string message(typed);
  if (typed.size() >= 2 && typed.substr(typed.size() - 2) == "\n\n") {
    // Already separated by a blank line.
  } else if (!typed.empty() && typed.back() == '\n') {
    message += '\n';
  } else {
    message += "\n\n";
  }
  message += block;
  return message;
}

std::optional<Attachment> save_screenshot(const std::filesystem::path& workspace,
                                          const ClipboardImage& image, std::int64_t now_ms,
                                          std::string& error) {
  namespace fs = std::filesystem;

  if (!validate_image(image, error)) return std::nullopt;
  if (workspace.empty()) {
    set_error(error, kErrorNoWorkspace);
    return std::nullopt;
  }

  const fs::path nexus_dir = workspace / ".nexus";
  const fs::path screenshots_dir = nexus_dir / "screenshots";
  if (!ensure_real_directory(nexus_dir) || !ensure_real_directory(screenshots_dir)) {
    set_error(error, kErrorSave);
    return std::nullopt;
  }

  const std::string temp_name = ".shot-tmp-" + std::to_string(process_id()) + "-" +
                                std::to_string(next_temp_counter()) + ".tmp";
  const fs::path temp_path = screenshots_dir / temp_name;

  auto cleanup_temp = [](const fs::path& path) {
    std::error_code ec;
    fs::remove(path, ec);
  };

  {
    std::ofstream file(temp_path, std::ios::binary | std::ios::trunc);
    if (!file.is_open()) {
      cleanup_temp(temp_path);
      set_error(error, kErrorSave);
      return std::nullopt;
    }
    if (!write_all(file, image.png)) {
      file.close();
      cleanup_temp(temp_path);
      set_error(error, kErrorSave);
      return std::nullopt;
    }
    file.flush();
    if (!file.good()) {
      file.close();
      cleanup_temp(temp_path);
      set_error(error, kErrorSave);
      return std::nullopt;
    }
    file.close();
    if (file.fail()) {
      cleanup_temp(temp_path);
      set_error(error, kErrorSave);
      return std::nullopt;
    }
  }

  std::string published;
  for (std::uint32_t ordinal = 1; ordinal <= 9999; ++ordinal) {
    const std::string name = screenshot_filename(now_ms, image.png, ordinal);
    const fs::path destination = screenshots_dir / name;
    if (publish(temp_path, destination)) {
      published = name;
      break;
    }
    std::error_code status_ec;
    const fs::file_status status = fs::symlink_status(destination, status_ec);
    if (!status_ec && fs::exists(status)) {
      continue;
    }
    cleanup_temp(temp_path);
    set_error(error, kErrorSave);
    return std::nullopt;
  }

  if (published.empty()) {
    cleanup_temp(temp_path);
    set_error(error, kErrorSave);
    return std::nullopt;
  }

  Attachment attachment;
  attachment.filename = published;
  attachment.relative_path = std::string(kScreenshotsFolder) + "/" + published;
  attachment.width = image.width;
  attachment.height = image.height;
  attachment.bytes = static_cast<std::uint64_t>(image.png.size());

  std::vector<std::string> existing;
  std::error_code list_ec;
  for (fs::directory_iterator it(screenshots_dir, list_ec), end; !list_ec && it != end;
       it.increment(list_ec)) {
    std::error_code entry_ec;
    const fs::file_status status = fs::symlink_status(it->path(), entry_ec);
    if (entry_ec || fs::is_symlink(status) || !fs::is_regular_file(status)) continue;
    const std::string name = it->path().filename().string();
    if (!name.empty()) existing.push_back(name);
  }

  const std::vector<std::string> prune = files_to_prune(existing, published);
  for (const std::string& name : prune) {
    std::error_code remove_ec;
    fs::remove(screenshots_dir / name, remove_ec);
  }

  error.clear();
  return attachment;
}

std::vector<std::string> files_to_prune(std::span<const std::string> existing,
                                        std::string_view keep) {
  std::size_t matching_count = 0;
  bool keep_present = false;
  std::vector<std::string> candidates;
  for (const std::string& name : existing) {
    if (name == keep) keep_present = true;
    if (!matches_prune_pattern(name)) continue;
    ++matching_count;
    if (name != keep) candidates.push_back(name);
  }

  const bool keep_matches = matches_prune_pattern(keep);
  const std::size_t total = matching_count + ((keep_matches && !keep_present) ? 1u : 0u);
  if (total <= kMaxRetainedScreenshots) return {};

  const std::size_t excess = total - kMaxRetainedScreenshots;
  std::sort(candidates.begin(), candidates.end());
  if (candidates.size() > excess) candidates.resize(excess);
  return candidates;
}

}  // namespace nexus::app
