#pragma once
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace nexus::app {

inline constexpr std::size_t kMaxAttachments = 8;
inline constexpr std::uintmax_t kMaxImageBytes = 16ull * 1024 * 1024;
inline constexpr std::uint32_t kMaxImageSide = 8192;
inline constexpr std::uint64_t kMaxImagePixels = 33'554'432;
inline constexpr std::size_t kMaxRetainedScreenshots = 100;
inline constexpr std::string_view kScreenshotsFolder = ".nexus/screenshots";

inline constexpr std::string_view kErrorClipboard = "Could not read the clipboard. Try again.";
inline constexpr std::string_view kErrorUnsupportedImage = "Unsupported clipboard image.";
inline constexpr std::string_view kErrorTooLargeBytes = "Screenshot is too large: maximum 16 MiB.";
inline constexpr std::string_view kErrorTooLargeSide =
    "Screenshot is too large: maximum 8192 pixels per side.";
inline constexpr std::string_view kErrorTooManyPixels =
    "Screenshot is too large: maximum 32 megapixels.";
inline constexpr std::string_view kErrorTooManyAttachments =
    "You can attach up to 8 screenshots to one message.";
inline constexpr std::string_view kErrorNoWorkspace = "Choose a workspace folder";
inline constexpr std::string_view kErrorSave =
    "Could not save the screenshot. Check that the workspace is writable.";

struct ClipboardImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> png;       // complete PNG bytes
};

struct DecodedImage {
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::vector<std::uint8_t> bgra;      // top-down rows, width*height*4, straight alpha
};

struct Attachment {
  std::string relative_path;           // ".nexus/screenshots/<filename>", '/' separators
  std::string filename;                // basename only
  std::uint32_t width = 0;
  std::uint32_t height = 0;
  std::uint64_t bytes = 0;             // PNG byte count
  std::string absolute_path;           // with '/'; set if the workspace has several folders
};

struct AttachmentDraft {
  std::vector<Attachment> items;
};

bool check_image_size(std::uint32_t width, std::uint32_t height, std::string& error);
bool png_dimensions(std::span<const std::uint8_t> png, std::uint32_t& width,
                    std::uint32_t& height, std::string& error);
bool validate_image(const ClipboardImage& image, std::string& error);
bool decode_dib(std::span<const std::uint8_t> dib, DecodedImage& out, std::string& error);

std::string content_hash(std::span<const std::uint8_t> png);
std::string screenshot_filename(std::int64_t now_ms,
                                std::span<const std::uint8_t> png,
                                std::uint32_t ordinal);

bool can_add_attachment(const AttachmentDraft& draft);
bool add_attachment(AttachmentDraft& draft, Attachment attachment, std::string& error);
bool remove_attachment(AttachmentDraft& draft, std::size_t index);
void clear_attachments(AttachmentDraft& draft);
bool draft_sendable(std::string_view typed, const AttachmentDraft& draft);

std::string compose_message(std::string_view typed, const AttachmentDraft& draft);

std::optional<Attachment> save_screenshot(const std::filesystem::path& workspace,
                                          const ClipboardImage& image,
                                          std::int64_t now_ms,
                                          std::string& error);

std::vector<std::string> files_to_prune(std::span<const std::string> existing,
                                        std::string_view keep);

}
