#include <app/win_shell.h>
#include <app/palette.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <limits>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <dwmapi.h>
#include <objbase.h>
#include <objidl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <nexus/config.h>

namespace nexus::app {
namespace {

using Microsoft::WRL::ComPtr;

std::string choose_path(HWND owner, const std::string& start, DialogKind kind,
                        const std::string& file_name) {
  const bool save = kind == DialogKind::save_workspace;
  const bool file = save || kind == DialogKind::open_workspace;
  ComPtr<IFileDialog> dialog;
  if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr,
                              CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog)))) {
    return "";
  }
  FILEOPENDIALOGOPTIONS options = 0;
  dialog->GetOptions(&options);
  options |= FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST;
  if (!file) options |= FOS_PICKFOLDERS;
  else options |= save ? FOS_OVERWRITEPROMPT | FOS_STRICTFILETYPES : FOS_FILEMUSTEXIST;
  dialog->SetOptions(options);
  dialog->SetTitle(kind == DialogKind::folder         ? L"Choose a workspace folder"
                   : kind == DialogKind::add_folder   ? L"Add a folder to the workspace"
                   : kind == DialogKind::open_workspace ? L"Open a workspace file"
                                                        : L"Save the workspace as");
  if (file) {
    const COMDLG_FILTERSPEC type{L"Code workspace (*.code-workspace)", L"*.code-workspace"};
    dialog->SetFileTypes(1, &type);
    dialog->SetDefaultExtension(L"code-workspace");
    if (!file_name.empty()) dialog->SetFileName(path_from_utf8(file_name).c_str());
  }

  ComPtr<IFileDialogCustomize> customize;
  if (!save && SUCCEEDED(dialog.As(&customize))) {
    customize->AddText(
        1, file ? L"Agents read and change files in all folders of the workspace. Open only workspaces you trust."
                : L"Agents read and change files here. Choose only folders you trust.");
  }
  ComPtr<IShellItem> folder;
  if (!start.empty() &&
      SUCCEEDED(SHCreateItemFromParsingName(path_from_utf8(start).make_preferred().c_str(), nullptr,
                                            IID_PPV_ARGS(&folder)))) {
    dialog->SetFolder(folder.Get());
  }
  if (FAILED(dialog->Show(owner))) return "";   // also when cancelled

  ComPtr<IShellItem> chosen;
  PWSTR path = nullptr;
  if (FAILED(dialog->GetResult(&chosen)) ||
      FAILED(chosen->GetDisplayName(SIGDN_FILESYSPATH, &path))) {
    return "";
  }
  std::string result = path_to_utf8(path);
  CoTaskMemFree(path);
  return result;
}

COLORREF colour(unsigned rgb) { return RGB(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255); }

// --- Clipboard image capture ---------------------------------------------------

ClipboardReadResult error_result(std::string message) {
  ClipboardReadResult result;
  result.status = ClipboardReadStatus::error;
  result.error = std::move(message);
  return result;
}

ClipboardReadResult image_result(ClipboardImage image) {
  ClipboardReadResult result;
  result.status = ClipboardReadStatus::image;
  result.image = std::move(image);
  return result;
}

struct ClipboardCloser {
  bool open = false;
  ClipboardCloser() = default;
  ClipboardCloser(const ClipboardCloser&) = delete;
  ClipboardCloser& operator=(const ClipboardCloser&) = delete;
  ~ClipboardCloser() {
    if (open) CloseClipboard();
  }
  void close() {
    if (open) {
      CloseClipboard();
      open = false;
    }
  }
};

// Balances CoInitializeEx without requiring COM when a sibling library already owns it.
struct ComScope {
  bool initialized = false;
  bool ok = false;
  ComScope() {
    const HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    if (hr == S_OK || hr == S_FALSE) {
      initialized = true;
      ok = true;
    } else if (hr == RPC_E_CHANGED_MODE) {
      ok = true;
    }
  }
  ComScope(const ComScope&) = delete;
  ComScope& operator=(const ComScope&) = delete;
  ~ComScope() {
    if (initialized) CoUninitialize();
  }
};

// Decodes the PNG bytes through WIC into top-down straight-alpha BGRA. The dimensions
// from the IHDR must match what WIC reports.
bool decode_png_wic(IWICImagingFactory* factory, const std::vector<std::uint8_t>& png,
                    std::uint32_t width, std::uint32_t height, DecodedImage& out,
                    std::string& error) {
  ComPtr<IWICStream> stream;
  HRESULT hr = factory->CreateStream(&stream);
  if (SUCCEEDED(hr)) {
    hr = stream->InitializeFromMemory(const_cast<BYTE*>(png.data()),
                                      static_cast<DWORD>(png.size()));
  }
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  ComPtr<IWICBitmapDecoder> decoder;
  hr = factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand,
                                        &decoder);
  if (FAILED(hr)) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }

  ComPtr<IWICBitmapFrameDecode> frame;
  hr = decoder->GetFrame(0, &frame);
  if (FAILED(hr)) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }

  UINT decoded_width = 0;
  UINT decoded_height = 0;
  hr = frame->GetSize(&decoded_width, &decoded_height);
  if (FAILED(hr) || decoded_width != width || decoded_height != height) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }

  ComPtr<IWICFormatConverter> converter;
  hr = factory->CreateFormatConverter(&converter);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone,
                             nullptr, 0.0, WICBitmapPaletteTypeCustom);
  if (FAILED(hr)) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }

  const std::uint64_t stride = static_cast<std::uint64_t>(width) * 4;
  const std::uint64_t total = stride * height;
  if (total == 0 || total > std::numeric_limits<UINT>::max()) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }
  out.width = width;
  out.height = height;
  out.bgra.resize(static_cast<std::size_t>(total));
  hr = converter->CopyPixels(nullptr, static_cast<UINT>(stride), static_cast<UINT>(total),
                             out.bgra.data());
  if (FAILED(hr)) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }
  return true;
}

// Encodes top-down straight-alpha BGRA as a PNG with no metadata chunks, and copies the
// exact stream contents. Encoder/stream failures map to kErrorClipboard; a result over
// the byte cap maps to kErrorTooLargeBytes.
bool encode_png_wic(IWICImagingFactory* factory, const DecodedImage& image,
                    std::vector<std::uint8_t>& png, std::string& error) {
  if (image.width == 0 || image.height == 0) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }
  const std::uint64_t stride64 = static_cast<std::uint64_t>(image.width) * 4;
  const std::uint64_t total64 = stride64 * image.height;
  if (total64 == 0 || total64 > std::numeric_limits<UINT>::max() ||
      image.bgra.size() != static_cast<std::size_t>(total64)) {
    error = std::string(kErrorUnsupportedImage);
    return false;
  }
  const UINT stride = static_cast<UINT>(stride64);
  const UINT total = static_cast<UINT>(total64);

  ComPtr<IStream> memory_stream;
  HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &memory_stream);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  ComPtr<IWICStream> stream;
  hr = factory->CreateStream(&stream);
  if (SUCCEEDED(hr)) hr = stream->InitializeFromIStream(memory_stream.Get());
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  ComPtr<IWICBitmapEncoder> encoder;
  hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  ComPtr<IWICBitmapFrameEncode> frame;
  ComPtr<IPropertyBag2> options;
  hr = encoder->CreateNewFrame(&frame, &options);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = frame->Initialize(options.Get());
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = frame->SetSize(image.width, image.height);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
  hr = frame->SetPixelFormat(&format);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  ComPtr<IWICBitmap> bitmap;
  hr = factory->CreateBitmapFromMemory(
      image.width, image.height, GUID_WICPixelFormat32bppBGRA, stride, total,
      const_cast<BYTE*>(image.bgra.data()), &bitmap);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  IWICBitmapSource* source = bitmap.Get();
  ComPtr<IWICFormatConverter> converter;
  if (!IsEqualGUID(format, GUID_WICPixelFormat32bppBGRA)) {
    hr = factory->CreateFormatConverter(&converter);
    if (SUCCEEDED(hr)) {
      hr = converter->Initialize(bitmap.Get(), format, WICBitmapDitherTypeNone, nullptr, 0.0,
                                 WICBitmapPaletteTypeCustom);
    }
    if (FAILED(hr)) {
      error = std::string(kErrorClipboard);
      return false;
    }
    source = converter.Get();
  }

  hr = frame->WriteSource(source, nullptr);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = frame->Commit();
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  hr = encoder->Commit();
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }

  STATSTG stat{};
  hr = memory_stream->Stat(&stat, STATFLAG_NONAME);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  const std::uint64_t length = static_cast<std::uint64_t>(stat.cbSize.QuadPart);
  if (length > kMaxImageBytes) {
    error = std::string(kErrorTooLargeBytes);
    return false;
  }
  if (length > std::numeric_limits<ULONG>::max()) {
    error = std::string(kErrorClipboard);
    return false;
  }
  png.assign(static_cast<std::size_t>(length), 0);
  LARGE_INTEGER start{};
  hr = memory_stream->Seek(start, STREAM_SEEK_SET, nullptr);
  if (FAILED(hr)) {
    error = std::string(kErrorClipboard);
    return false;
  }
  ULONG read = 0;
  hr = memory_stream->Read(png.data(), static_cast<ULONG>(length), &read);
  if (FAILED(hr) || static_cast<std::uint64_t>(read) != length) {
    error = std::string(kErrorClipboard);
    return false;
  }
  png.resize(static_cast<std::size_t>(read));
  error.clear();
  return true;
}

ClipboardReadResult read_clipboard_image_impl() {
  ClipboardCloser clipboard;
  for (int attempt = 0; attempt < 5; ++attempt) {
    if (OpenClipboard(nullptr)) {
      clipboard.open = true;
      break;
    }
    if (attempt < 4) Sleep(10);
  }
  if (!clipboard.open) return error_result(std::string(kErrorClipboard));

  // First available accepted format is authoritative; a failure in it does not fall back.
  const UINT png_format = RegisterClipboardFormatW(L"PNG");
  bool have_png = false;
  UINT format = 0;
  if (png_format != 0 && IsClipboardFormatAvailable(png_format)) {
    format = png_format;
    have_png = true;
  } else if (IsClipboardFormatAvailable(CF_DIBV5)) {
    format = CF_DIBV5;
  } else if (IsClipboardFormatAvailable(CF_DIB)) {
    format = CF_DIB;
  } else {
    if (IsClipboardFormatAvailable(CF_BITMAP)) {
      return error_result(std::string(kErrorUnsupportedImage));
    }
    return ClipboardReadResult{};
  }

  HANDLE handle = GetClipboardData(format);
  if (handle == nullptr) return error_result(std::string(kErrorClipboard));

  std::vector<std::uint8_t> png_bytes;
  std::uint32_t png_width = 0;
  std::uint32_t png_height = 0;
  DecodedImage decoded;

  if (have_png) {
    SetLastError(0);
    const SIZE_T size = GlobalSize(handle);
    if (size == 0 && GetLastError() != 0) return error_result(std::string(kErrorClipboard));
    if (static_cast<std::uintmax_t>(size) > kMaxImageBytes) {
      return error_result(std::string(kErrorTooLargeBytes));
    }
    void* locked = GlobalLock(handle);
    if (locked == nullptr && size != 0) return error_result(std::string(kErrorClipboard));
    if (locked != nullptr && size != 0) {
      const auto* bytes = static_cast<const std::uint8_t*>(locked);
      png_bytes.assign(bytes, bytes + size);
    }
    if (locked != nullptr) GlobalUnlock(handle);
    clipboard.close();

    std::string error;
    if (!png_dimensions(png_bytes, png_width, png_height, error)) {
      return error_result(std::move(error));
    }
  } else {
    void* locked = GlobalLock(handle);
    if (locked == nullptr) return error_result(std::string(kErrorClipboard));
    SetLastError(0);
    const SIZE_T size = GlobalSize(handle);
    if (size == 0 && GetLastError() != 0) {
      GlobalUnlock(handle);
      return error_result(std::string(kErrorClipboard));
    }
    std::span<const std::uint8_t> dib;
    if (size != 0) {
      dib = std::span<const std::uint8_t>(static_cast<const std::uint8_t*>(locked), size);
    }
    std::string error;
    const bool ok = decode_dib(dib, decoded, error);
    GlobalUnlock(handle);
    clipboard.close();
    if (!ok) return error_result(std::move(error));
  }

  ComScope com;
  if (!com.ok) return error_result(std::string(kErrorClipboard));

  std::vector<std::uint8_t> encoded;
  ClipboardImage image;
  {
    ComPtr<IWICImagingFactory> factory;
    const HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER,
                                        IID_PPV_ARGS(&factory));
    if (FAILED(hr)) return error_result(std::string(kErrorClipboard));

    if (have_png) {
      std::string error;
      if (!decode_png_wic(factory.Get(), png_bytes, png_width, png_height, decoded, error)) {
        return error_result(std::move(error));
      }
    }

    std::string error;
    if (!encode_png_wic(factory.Get(), decoded, encoded, error)) {
      return error_result(std::move(error));
    }
    image.width = decoded.width;
    image.height = decoded.height;
    image.png = std::move(encoded);
  }

  std::string validation_error;
  if (!validate_image(image, validation_error)) {
    if (validation_error.empty()) validation_error = std::string(kErrorClipboard);
    return error_result(std::move(validation_error));
  }
  return image_result(std::move(image));
}

}  // namespace

struct FolderDialog::State {
  std::string chosen;                 // written before `finished`
  std::atomic<bool> finished = false;
};

void FolderDialog::open(void* owner, const std::string& start, DialogKind kind,
                        const std::string& file_name) {
  if (active()) return;
  kind_ = kind;
  state_ = std::make_shared<State>();
  // Detached: the thread owns its share of the state, and an open dialog must not
  // keep the program from closing.
  std::thread([state = state_, window = static_cast<HWND>(owner), start, kind, file_name] {
    if (SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE))) {
      try {
        state->chosen = choose_path(window, start, kind, file_name);
      } catch (const std::exception&) {
        // A start folder that is not valid text. The same as cancelling.
      }
      CoUninitialize();
    }
    state->finished = true;
  }).detach();
}

bool FolderDialog::active() const { return state_ && !state_->finished; }

std::optional<std::string> FolderDialog::take() {
  if (!state_ || !state_->finished) return std::nullopt;
  std::string chosen = std::move(state_->chosen);
  state_.reset();
  if (chosen.empty()) return std::nullopt;
  return chosen;
}

std::string FolderDialog::take_error() { return {}; }   // Windows always has its dialog

std::filesystem::path program_folder() {
  std::wstring path(MAX_PATH, L'\0');
  for (;;) {
    const DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (size == 0) return {};
    if (size < path.size()) {
      path.resize(size);
      return std::filesystem::path(path).parent_path();
    }
    path.resize(path.size() * 2);
  }
}

void open_link(const std::string& url) {
  ShellExecuteW(nullptr, L"open", path_from_utf8(url).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void ask_attention(void* window) {
  const HWND target = static_cast<HWND>(window);
  if (!target || GetForegroundWindow() == target) return;
  FLASHWINFO info{sizeof info, target, FLASHW_TRAY | FLASHW_TIMERNOFG, 3, 0};
  FlashWindowEx(&info);
}

void style_title_bar(void* window) {
  const auto set = [window](DWORD attribute, auto value) {
    DwmSetWindowAttribute(static_cast<HWND>(window), attribute, &value, sizeof value);
  };
  set(DWMWA_USE_IMMERSIVE_DARK_MODE, BOOL{TRUE});
  set(DWMWA_CAPTION_COLOR, colour(palette::void_blue));   // Windows 11; ignored before
  set(DWMWA_TEXT_COLOR, colour(palette::gold));
  set(DWMWA_BORDER_COLOR, colour(palette::gold_deep));
}

struct LiveMoveLoop::Impl {
  static constexpr wchar_t kProp[] = L"NexusLiveMoveLoop";
  static constexpr UINT_PTR kTimerId = 0x4E584D56;   // "NXMV"

  HWND hwnd = nullptr;
  WNDPROC old_proc = nullptr;
  std::function<void()> tick;
  bool in_size_move = false;
  bool ticking = false;

  void uninstall() {
    if (!hwnd || !old_proc) return;
    if (in_size_move) {
      KillTimer(hwnd, kTimerId);
      in_size_move = false;
    }
    if (reinterpret_cast<WNDPROC>(GetWindowLongPtrW(hwnd, GWLP_WNDPROC)) == &wnd_proc) {
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(old_proc));
    }
    RemovePropW(hwnd, kProp);
    hwnd = nullptr;
    old_proc = nullptr;
  }

  static LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* const self = static_cast<Impl*>(GetPropW(hwnd, kProp));
    if (!self) return DefWindowProcW(hwnd, msg, wp, lp);
    WNDPROC const prev = self->old_proc;
    if (msg == WM_ENTERSIZEMOVE) {
      self->in_size_move = true;
      SetTimer(hwnd, kTimerId, 16, nullptr);
    } else if (msg == WM_EXITSIZEMOVE) {
      if (self->in_size_move) {
        KillTimer(hwnd, kTimerId);
        self->in_size_move = false;
      }
    } else if (msg == WM_TIMER && wp == kTimerId) {
      if (self->in_size_move && !self->ticking && self->tick) {
        self->ticking = true;
        try {
          self->tick();
        } catch (...) {
          self->ticking = false;
          throw;
        }
        self->ticking = false;
      }
      return 0;
    } else if (msg == WM_NCDESTROY) {
      self->uninstall();
    }
    return prev ? CallWindowProcW(prev, hwnd, msg, wp, lp) : DefWindowProcW(hwnd, msg, wp, lp);
  }
};

LiveMoveLoop::LiveMoveLoop(void* window, std::function<void()> tick)
    : impl_(std::make_unique<Impl>()) {
  const HWND hwnd = static_cast<HWND>(window);
  if (!hwnd || !tick) return;
  impl_->hwnd = hwnd;
  impl_->tick = std::move(tick);
  SetPropW(hwnd, Impl::kProp, impl_.get());
  impl_->old_proc = reinterpret_cast<WNDPROC>(
      SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&Impl::wnd_proc)));
  if (!impl_->old_proc) {
    RemovePropW(hwnd, Impl::kProp);
    impl_->hwnd = nullptr;
  }
}

LiveMoveLoop::~LiveMoveLoop() {
  if (impl_) impl_->uninstall();
}

ClipboardReadResult read_clipboard_image() {
  try {
    return read_clipboard_image_impl();
  } catch (const std::exception&) {
    return error_result(std::string(kErrorClipboard));
  } catch (...) {
    return error_result(std::string(kErrorClipboard));
  }
}

}  // namespace nexus::app
