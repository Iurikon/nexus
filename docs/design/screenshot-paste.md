# Nexus screenshot paste

Design and implementation contract. Document path `docs/design/screenshot-paste.md`.
Profile `EXECUTOR.md`. Extends `docs/design/nexus.md` and
`docs/design/nexus-live-workspace.md` without changing their rules.

The user copies a screenshot or other image to the Windows clipboard and presses
Ctrl+V in Command > Prompt, or in the steering field while a run is active. The
image is written as a PNG under `.nexus/screenshots/` in the selected (or run)
workspace, and the prompt or steering body gets a short block telling the agents
to read those workspace-relative files.

Decisions fixed here: 8 attachments per message; 16 MiB PNG; 8192 pixels per
side; 33,554,432 pixels; retain the newest 100 generated screenshots. Demo mode
does not intercept clipboard images and writes nothing. No core changes.

## 1. Shape and seams

| Module | Interface | What it hides |
|---|---|---|
| `screenshot_paste` (`nexus_ui`, pure) | the declarations in 2.1 | caps, PNG header checks, DIB decoding, safe names, atomic storage, retention, attachment state, prompt block |
| `win_shell` (`nexus`, Windows) | `read_clipboard_image()` in 2.2 | Win32 clipboard formats, retry, DIB/PNG snapshot, WIC decode/encode, COM/HRESULT |
| `panels` (`nexus`, UI) | no test seam; 2.3 | Ctrl+V interception, chips, send/failure/workspace/steering state |

`screenshot_paste.h` and `.cpp` include no `windows.h`, no raylib and no ImGui.
`win_shell.cpp` stays the only file that includes `windows.h`. Panels calls the
two seams; it owns no image parsing, naming, file writing or prompt text.

## 2. Contracts

### 2.1 Pure module: `src/app/screenshot_paste.h`

Namespace `nexus::app`. Declarations are the test seam; tests may write against
them before the implementation exists.

```cpp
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
```

**Caps and errors.** `check_image_size` returns false with `kErrorUnsupportedImage`
for zero width or height, `kErrorTooLargeSide` if either side exceeds 8192,
`kErrorTooManyPixels` if `uint64(width) * height > 33,554,432`. `7680x4320` and
`8192x4096` pass; `8192x4097` fails pixels. On success `error` is cleared.

`png_dimensions` applies, in order: `png.size() > kMaxImageBytes` ->
`kErrorTooLargeBytes`; fewer than 33 bytes, signature not
`89 50 4E 47 0D 0A 1A 0A`, IHDR length not 13, or chunk type not `IHDR` ->
`kErrorUnsupportedImage`; then width from bytes 16..19 and height from 20..23,
both big-endian, through `check_image_size`. It does not verify CRC, IEND or
decode pixels. `validate_image` applies `png_dimensions`, then requires
`image.width == width` and `image.height == height`, else
`kErrorUnsupportedImage`; it checks `png.size()` against the byte cap before
reading the header.

**DIB decoding.** `decode_dib` accepts CF_DIB and CF_DIBV5 payloads. Header
`biSize` must be 40, 52, 56, 108 or 124. `biPlanes` must be 1; `biBitCount` 24
or 32; `biCompression` BI_RGB (0) or BI_BITFIELDS (3, 32-bit only). `biWidth`
must be positive; `biHeight` must be nonzero (negative means top-down, positive
bottom-up; reject INT32_MIN). Stride is `((width * bitCount + 31) / 32) * 4`;
all arithmetic is checked. `biSizeImage` is ignored. For header 40 with
BI_BITFIELDS, the three masks follow the header at offsets 40, 44 and 48 and
pixels start at 52; otherwise pixels start at `biSize`. For header 56, 108 or
124 the alpha mask is at offset 52; for 40 and 52 it is zero. Masks must be
nonzero where required, disjoint and within 32 bits; any other bitfield layout
is `kErrorUnsupportedImage`.

Order: validate the header and format, call `check_image_size` (caps before any
pixel allocation), then require the span to hold
`pixel_offset + stride * height` bytes before allocating `out.bgra`. A short or
malformed payload is `kErrorUnsupportedImage`; never read past `dib.size()`. 24-bit BI_RGB is B,G,R;
32-bit BI_RGB is B,G,R,A with alpha opaque unless header is 56/108/124 and its
alpha mask is `0xFF000000`. BI_BITFIELDS extracts channels with the masks; a
zero alpha mask means opaque. If alpha is enabled and every converted alpha
byte is zero, set all alpha bytes to 255 (opaque) so producers that leave the
high byte unset do not create invisible images. Output `out.bgra` is top-down,
`width * height * 4`, byte order B,G,R,A, straight alpha; bottom-up rows are
reversed on copy. Set `out.width`, `out.height`; clear `error` on success.

**Names and hash.** `content_hash` is FNV-1a 64-bit over `png` (`14695981039346656037`
initial, prime `1099511628211`), 16 lowercase hex digits. `screenshot_filename`
formats UTC from `now_ms / 1000` as `%Y%m%d-%H%M%S` and returns
`shot-<stamp>-<content_hash(png)>-<ordinal as 4 digits>.png`; ordinal is 1..9999.
It is ASCII lowercase letters, digits, hyphens and one dot; no spaces, `..`, or
device name. Example: `content_hash` of bytes `abc` is `e71fa2190541574b`;
`now_ms = 1798122720000` is `2026-12-24 14:32:00 UTC`, so ordinal 1 gives
`shot-20261224-143200-e71fa2190541574b-0001.png`.

**Saving.** `save_screenshot` validates the image, then returns nullopt with
`kErrorNoWorkspace` for an empty workspace; otherwise it writes
`<workspace>/.nexus/screenshots/`. A non-directory or symbolic-link `.nexus` or
`screenshots` entry, or any create/write/rename failure, gives `kErrorSave`.
It writes a complete temp file in the same directory, flushes and closes it,
then publishes with `_wrename` (MSVC CRT) which does not replace an existing
file; do not use `std::filesystem::rename`, which does. On a collision
(destination exists) try the next ordinal, from 1 to 9999. The temp name
includes the process id so two processes cannot share it. On failure remove the
temp; no `.tmp` remains when the call returns. On success return
`Attachment{".nexus/screenshots/" + filename, filename, width, height, png.size()}`
and clear `error`. The relative path is built with `/`; it is never absolute.
Files are never deleted on removal, send, workspace switch, or failure; only
retention deletes them.

After a successful save, list regular files in the screenshots folder and pass
their basenames and the new filename to `files_to_prune`; delete returned names
best-effort and ignore errors. `files_to_prune` recognises only
`shot-<8 digits>-<6 digits>-<16 lower hex>-<4 digits>.png`; it never protects
other names, directories or temp files. It always preserves `keep`. Let total be
the number of matching names plus one if `keep` matches and is absent from
`existing`; if total is over 100, return the oldest matching names other than
`keep` (ascending filename order, which is chronological because the fields are
fixed width) until total is 100. Old run history keeps the paths it was given,
but retention may later remove the images they name; that is accepted.

**Attachment state.** `Attachment` values are produced only by
`save_screenshot`; the UI does not synthesize paths. `can_add_attachment` is
`items.size() < 8`.
`add_attachment` appends when there is room and clears `error`; when full it
returns false with `kErrorTooManyAttachments` and leaves the list unchanged.
`remove_attachment` erases index if present and returns whether it did; it does
not touch disk. `clear_attachments` empties the list. `draft_sendable` is true
when the draft has any item or `typed` has a byte outside `" \t\r\n"`.

**Prompt block and composition.** For a nonempty draft the block (no trailing
newline) is exactly:

```text
[Nexus screenshot attachments]
The user attached image files to this message. Read every image file listed below with your file-reading tools before planning or acting; do not modify or delete them. They are saved in the workspace at:
- <relative_path>
```

Repeat the `- <relative_path>` line once per item, in list order. `compose_message`:
- with no items, returns `typed` unchanged;
- with items and `typed` blank (only `" \t\r\n"`), returns the block alone, no
  leading blank line;
- with items and nonblank `typed`, starts with `typed` exactly, then a separator
  (`"\n\n"` if it does not end in `\n`, one `\n` if it ends in exactly one
  newline, nothing if it already ends in `\n\n`), then the block.

The block is plain prompt text. The app does not add a steering header; core
`steering_block` adds `[Nexus steering s<N>]\n` before the composed body.

### 2.2 Windows layer: `src/app/win_shell.h` and `.cpp`

Add to `win_shell.h` (which includes `<app/screenshot_paste.h>`):

```cpp
namespace nexus::app {

enum class ClipboardReadStatus { none, image, error };

struct ClipboardReadResult {
  ClipboardReadStatus status = ClipboardReadStatus::none;
  ClipboardImage image;                 // status == image
  std::string error;                    // status == error; an exact constant above
};

ClipboardReadResult read_clipboard_image();

}
```

Existing `FolderDialog`, `program_folder` and `style_title_bar` stay unchanged.

**Format choice and precedence.** On one call, open the clipboard read-only and
walk registered `PNG` (`RegisterClipboardFormatW(L"PNG")`), `CF_DIBV5`, then
`CF_DIB`. For each, if `IsClipboardFormatAvailable` is true, call
`GetClipboardData`; a null handle is `error` with `kErrorClipboard`. The first
available accepted format is present and authoritative: malformed, unsupported
or oversized data in it is an error and does not fall back to a lower-priority
format. If none of the three is available, `CF_BITMAP` being available is
`error` with `kErrorUnsupportedImage`; otherwise return `none`. Never call
`EmptyClipboard`, `SetClipboardData` or otherwise modify the clipboard.

**Clipboard open.** `OpenClipboard(nullptr)` up to 5 attempts, 10 ms apart
(`Sleep`), then close with `CloseClipboard` on every path via a guard. If all
attempts fail return `error` with `kErrorClipboard`. Do not use a window owner.
Copy the PNG bytes or decode the DIB snapshot before closing; always close
before WIC encoding or any file work. Copy/decode only after the checks below.

**Caps before allocation.**
- Registered PNG: `GlobalSize` is the byte cap check; over `kMaxImageBytes`
  returns `kErrorTooLargeBytes` without copying. Otherwise copy the locked
  HGLOBAL to a vector, unlock and close. Call `png_dimensions` (byte cap,
  signature, IHDR, side and pixel caps) before creating a WIC decoder or
  allocating pixels. Malformed header -> `kErrorUnsupportedImage`.
- CF_DIBV5/CF_DIB: lock the HGLOBAL, build a span over `GlobalSize`, call
  `decode_dib` while the snapshot is locked (it validates the header, dimensions
  and pixel cap before allocating its BGRA output), then unlock and close. A
  decode error is returned as-is (cap error or `kErrorUnsupportedImage`). If
  `GlobalLock`/`GlobalSize` fails, `kErrorClipboard`.

**WIC.** COM/WIC calls live only in `win_shell.cpp`; use `ComPtr` and check every
HRESULT. `CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)`:
accept S_OK/S_FALSE and balance with `CoUninitialize`; on
`RPC_E_CHANGED_MODE` continue without uninitializing; any other failure is
`kErrorClipboard`. Release COM objects before uninitializing.

- PNG decode: `IWICImagingFactory` + `IWICStream` over the copied bytes +
  decoder frame; verify WIC dimensions equal the IHDR dimensions; convert to
  `GUID_WICPixelFormat32bppBGRA` and copy to `DecodedImage.bgra` with stride
  `width * 4`. Decode/conversion failures are `kErrorUnsupportedImage`.
- PNG encode (both source paths): encode one frame, `GUID_ContainerFormatPng`,
  straight-alpha 32bpp BGRA, no metadata chunks. If WIC selects another
  supported pixel format in `SetPixelFormat`, convert to it with
  `IWICFormatConverter` before writing. Write to an in-memory stream
  (`CreateStreamOnHGlobal` + `IWICStream`); after `Commit`, get the actual stream
  length (do not use capacity), copy it. If the result exceeds `kMaxImageBytes`,
  return `kErrorTooLargeBytes`. Encoder/stream/COM failures are
  `kErrorClipboard`. Return `ClipboardImage{width, height, png}`.
- WIC failures never expose HRESULT text to the user. Decode/format failures
  map to `kErrorUnsupportedImage`; clipboard/COM/encoder operational failures
  map to `kErrorClipboard`.

**Result.** `status == image` with a complete encoded PNG that passes
`validate_image`; `status == error` with one exact string above; `status ==
none` only when no image format was present. `read_clipboard_image` does not
throw; catch allocation/COM exceptions and return `kErrorClipboard`. Panels
treats `image` and `error` as an image paste attempt and `none` as ordinary
text paste.

### 2.3 UI wiring: `src/app/panels.h` and `.cpp`

Add to `Panels`: `AttachmentDraft prompt_attachments_, steering_attachments_;`,
`std::string attachment_error_, attachment_note_;`,
`std::int64_t attachment_note_until_ms_ = 0;`, and private helpers for paste,
chip drawing and clearing. The two drafts stay separate, mirroring `prompt_` and
`steering_`. All UI work is on the UI thread.

**Ctrl+V detection and precedence.** In `prompt_field`/`prompt_tab`, only when
the Prompt or steering `InputTextMultiline` is the active item (its `ImGuiID`,
computed from `##prompt` or `##steering`, equals `ImGui::GetActiveID()`), the
exact chord Ctrl+V is pressed (no Shift/Alt; initial press), no modal is open,
and `!demo_`: before the text widget consumes the key, call
`read_clipboard_image()`.
- `none`: do nothing; do not claim the key; ImGui's normal Ctrl+V text paste
  runs, including a text-only clipboard and text alongside an unsupported
  non-image clipboard.
- `image` or `error`: claim the `V` key for the panel with a dedicated owner and
  `ImGuiInputFlags_LockThisFrame | ImGuiInputFlags_LockUntilRelease` via
  `imgui_internal.h` (already included) before drawing the field, so
  `InputTextMultiline`'s Ctrl+V shortcut does not run. Never paste or undo text
  after the fact. The typed text, selection and caret are unchanged.
- `error`: set `attachment_error_` to the exact result string, clear the note,
  and stop.
- `image`: if the owning draft is full, set `kErrorTooManyAttachments` and stop
  (no file). Otherwise call
  `save_screenshot(path_from_utf8(session_.workspace()), result.image, now_ms_, error)`.
  `session_.workspace()` is the selected workspace when idle and the run
  workspace while busy. On success `add_attachment` to that draft, clear
  `attachment_error_` and `submit_error_`, and set
  `attachment_note_ = "Screenshot attached: " + attachment.filename` until
  `now_ms_ + 4000`. On failure set `attachment_error_` to the returned string
  and clear the note. No text is pasted in either case.

Ctrl+V is scoped exactly to those two fields. Terminal paste, Code Editor paste,
workspace/settings fields and the agent panel are untouched. A modal, disabled
field or unfocused field does not intercept. Waiting on `OpenClipboard` is
bounded by the retry above; no background worker.

**Chips and feedback.** If the active draft has items, draw a wrapping row of
chips directly below its text field (and reserve its height before computing
`draft_height` so the field shrinks; no overlap or clipping). Each chip shows
`ICON_FA_IMAGE` and `filename`; tooltip is `relative_path`, `WxH`, and byte
size. Its remove button has tooltip `Remove <filename>` and is activated by
mouse or Tab+Enter. Removing calls `remove_attachment`, clears
`attachment_error_` and `attachment_note_`, does not delete the file, and does
not submit; focus returns to the owning field on the next frame when visible.
The list order is paste order; there is no reorder or drag-and-drop.

Status line priority: `submit_error_`, then `attachment_error_` (error colour),
then `workspace_error_`, then the transient `attachment_note_` while
`now_ms_ < attachment_note_until_ms_` (ivory shade), then the existing steering
receipt button. Editing either text field clears `submit_error_` and
`attachment_error_`. A successful paste or remove also clears the note. Starting
a submit or steer clears the note and `attachment_error_` before calling
Session.

**Send rules.**
- `can_send = !stopping_ && !modal && !pending_workspace_ && !folder_dialog_.active() && draft_sendable(draft, attachments)`.
  An attachment-only prompt or steering draft is sendable; blank text with no
  attachments is not. Placeholder text, buttons and `Ctrl+Enter` keep their
  existing behavior otherwise.
- Non-steering `submit`: `request.prompt = compose_message(prompt_, prompt_attachments_)`.
  On success clear `prompt_`, `prompt_attachments_`, note and errors as today.
  On failure keep `prompt_`, every attachment, and their files; the existing
  `submit_error_` is shown and retry uses the same paths. `request.workspace`
  stays empty so Session uses the selected workspace.
- Steering `submit`: `session_.steer(compose_message(steering_, steering_attachments_), id, error)`.
  On success clear `steering_`, `steering_attachments_`, note and errors, set
  the receipt as today and open Activity. On any rejection (`Run is stopping`,
  `No active run`, `The steering message is empty`,
  `Steering message exceeds 16384 bytes`, `Too many steering messages queued`)
  keep the draft, all attachments and their files; display the core error.
  Core's 16384-byte limit includes the composed block.
- While busy, the steering field uses `steering_attachments_`; prompt
  attachments (normally none after a successful start) are hidden but kept.
- Idle unsent steering: show the existing `Unsent steering draft` tree when
  either `steering_` or `steering_attachments_` is nonempty. Inside it show the
  text, the same chips with remove, `Copy draft` (copies
  `compose_message(steering_, steering_attachments_)`) and `Discard draft`
  (clears both `steering_` and `steering_attachments_`).

**Workspace change.** In `commit_workspace`, after `session_.select_workspace`
succeeds and the previous selected workspace differs from the new one, clear
both attachment drafts, `attachment_error_` and `attachment_note_`; keep typed
`prompt_` and `steering_` text as today. Re-selecting the same folder keeps
attachments. Files in the old workspace are not deleted. A failed switch or a
pending dirty decision clears nothing.

**Demo and other windows.** If `demo_`, never call `read_clipboard_image`,
never show chips, never write files, and leave Ctrl+V to ordinary text paste.
Terminal and Code Editor are out of scope and unchanged. Screenshot mode has no
user input; no special path.

### 2.4 Session, history and redaction

No core changes. `Session::submit` receives the composed prompt; a nonempty
block makes an attachment-only prompt pass its blank check. `Session::steer`
receives the composed steering body; the block counts toward its 16384-byte
limit. The composed prompt is what the engine receives and what agents see;
`run_started` and saved history carry it subject to key redaction and the
existing 65,536-byte event cut, so an attachment-only run's first line is
`[Nexus screenshot attachments]`. Steering history shows the body with the
block. A prompt over 65,536 bytes can have its block cut in saved history while
agents still receive the full prompt.

Existing key redaction applies to the whole prompt and steering body in
`Session::submit` and the engine. The app adds no secret and pre-redacts
nothing; generated names contain no user data. If a configured key value happens
to be a substring of a generated path, existing redaction will replace it in
the prompt while the file keeps its name; this is accepted and does not justify
a core change. Editing or redacting typed text does not change attachment paths
on disk.

### 2.5 Testable split

Unit tests (`nexus_ui`, no clipboard, WIC, ImGui or real workspace): caps, PNG
header validation, DIB orientation/stride/alpha/bitfields, naming/hash,
storage/atomic collision/errors/retention, attachment state, sendability and
prompt composition. Manual smoke only: real clipboard formats and precedence,
OpenClipboard retry, clipboard not modified, COM/WIC on real images, Ctrl+V
interception in ImGui, chips/focus, demo, actual read-only ACLs, workspace
switching, steering and agents opening the saved PNG.

## 3. Handoff by owner

### t4 - pure screenshot module

Owns `src/app/screenshot_paste.h` and `.cpp`. Implement exactly section 2.1 in
namespace `nexus::app`; include no `windows.h`, raylib or ImGui. Tests are the
test-writer's `tests/test_screenshot_paste.cpp`; do not edit it. Scratch files
used by tests are outside the repo. Use `_wrename` and a same-directory temp
file; no file operations outside `.nexus/screenshots`; no deletion except
retention. Write the header first so t5/t6 can compile against it.

### t5 - Windows clipboard capture and build wiring

Owns `src/app/win_shell.h`, `src/app/win_shell.cpp` and `CMakeLists.txt`.
Implement section 2.2. Add `src/app/screenshot_paste.cpp` and
`src/app/screenshot_paste.h` to the `nexus_ui` source list. Link `nexus` with
`windowscodecs` and `ole32` in addition to its current libraries; `win_shell.cpp`
already links into `nexus`. Do not add `win_shell` to `nexus_ui` and do not
change `nexus_core`, presets or test targets. `test_screenshot_paste` comes from
the existing test glob and links `nexus_ui`; it needs no WIC link. Include
WIC/COM headers only in `win_shell.cpp`; no Win32 in `screenshot_paste.*`. Tests
for the Windows layer are manual (`tests/nexus-screenshot-paste-smoke.md`);
unit tests are t2's.

### t6 - prompt UI wiring

Owns `src/app/panels.h` and `src/app/panels.cpp`. Implement section 2.3 against
`screenshot_paste.h` and `win_shell.h`. Keep `Terminal` untouched. Do not edit
core, tests, CMake or win_shell. Its checks are manual in section 5.3 and
`tests/nexus-screenshot-paste-smoke.md`; there is no unit test target for UI.

### t2 - unit tests

Owns `tests/test_screenshot_paste.cpp` (doctest, auto-globbed; no CMake edit).
Cover section 5.1 against the declarations in 2.1 before implementation exists.
Use temporary directories, no real clipboard, no registry/network, no real
provider, no Windows UI. Delete temporary workspaces; keep each test program
under the project limit.

### t3 - manual smoke checklist

Owns `tests/nexus-screenshot-paste-smoke.md`. Turn section 5.2 and 5.3 into the
steps and expected observations; include all named cases: Snipping Tool,
PrintScreen, text+image clipboard, huge image, read-only workspace, workspace
switch during a draft, steering while busy, and agents opening a saved PNG.

## 4. Behaviour that changes

- Ctrl+V in Prompt or the steering field now attaches an image instead of
  pasting clipboard text; with both image and text, only the image is attached.
  Text-only paste is unchanged.
- Attachment-only messages can be sent; Start/Send and Ctrl+Enter are enabled
  when there is at least one attachment.
- Prompt and steering drafts gain attachment chips and state; attachments clear
  on successful send and on workspace change, and survive failed sends and
  removal (removal only detaches).
- Pasting creates files under `<workspace>/.nexus/screenshots/`; files remain
  after send, removal and workspace switch, and retention prunes generated
  files beyond the newest 100. Prompt/steering text gains the block in 2.1.
- Demo mode does not read clipboard images or write files.
- Build adds the pure module to `nexus_ui` and WIC/COM libraries to `nexus`.
- Core, Terminal, Code Editor and other text fields have no behavior change.

## 5. Done checks

### 5.1 Unit tests (test-writer)

| # | Input | Expected |
|---|---|---|
| U1 | `check_image_size(7680,4320)`, `(8192,4096)`, `(8192,4097)`, `(8193,1)`, `(0,1)` | true, true; then `kErrorTooManyPixels`, `kErrorTooLargeSide`, `kErrorUnsupportedImage` |
| U2 | `png_dimensions` on a valid tiny PNG; bad signature; 32-byte input; non-IHDR chunk; a 33-byte header with width 9000; 16 MiB+1 bytes; `validate_image` with matching/mismatched metadata | dimensions; `kErrorUnsupportedImage` (three times); `kErrorTooLargeSide`; `kErrorTooLargeBytes`; true / `kErrorUnsupportedImage` |
| U3 | `decode_dib` 24-bit 2x2 bottom-up with 8-byte stride and row padding | 2x2 top-down BGRA, padded bytes skipped, alpha 255 |
| U4 | `decode_dib` 32-bit top-down (negative height) with alpha mask and varied alpha; the same with all alpha zero; 40-byte BI_RGB 32-bit with garbage high bytes | alpha preserved; all alpha 255; all alpha 255 |
| U5 | `decode_dib` 32-bit BI_BITFIELDS with standard masks and 40-byte header; with header 56 and alpha mask; truncated pixel data; 16-bit; BI_JPEG; width 9000; 6000x6000 | correct channels, alpha 255; alpha mask honoured; `kErrorUnsupportedImage`; `kErrorUnsupportedImage`; `kErrorUnsupportedImage`; `kErrorTooLargeSide`; `kErrorTooManyPixels` |
| U6 | `content_hash` of `abc`; `screenshot_filename(1798122720000, "abc", 1)`, ordinal 42 | `e71fa2190541574b`; `shot-20261224-143200-e71fa2190541574b-0001.png`; `...-0042.png` |
| U7 | `save_screenshot` with a tiny valid 1x1 PNG in an empty temp workspace | file exists with those exact bytes; returned relative path `.nexus/screenshots/<filename>`, filename, width, height, bytes; no backslash, leading `/` or `:` in `relative_path`; no `.tmp` remains |
| U8 | Pre-create the ordinal-0001 target with sentinel bytes, then save the same image/time | new ordinal 0002; sentinel unchanged; no `.tmp` |
| U9 | Empty workspace; `.nexus` as a regular file; image over 16 MiB; image with 8193 side | `kErrorNoWorkspace`; `kErrorSave`; `kErrorTooLargeBytes`; `kErrorTooLargeSide`; no partial final and no `.tmp` |
| U10 | `files_to_prune` with 101 matching old names and some nonmatching names, `keep` newest; with 100 matching; `keep` absent from `existing` | one oldest matching name, nonmatching untouched; none; keep counted and oldest others pruned |
| U11 | `add_attachment` eight times, ninth; `remove_attachment` valid/out of range; `clear_attachments`; `draft_sendable` for `""`/`" \n"`/`"x"` with empty and nonempty draft | ninth false + `kErrorTooManyAttachments` and list size 8; true/false; empty; false/false/true and true/true/true |
| U12 | `compose_message("Fix.", draft with one item A)`; `"Fix.\n"`; `"Fix.\n\n"`; `"  \n"`; no items with `"  x "`; two items A then B | `Fix.\n\n<B>`; same; same; `<B>`; `"  x "`; block bullets A then B, no trailing newline |
| U13 | each error constant and `add_attachment`/`save_screenshot` errors | exact strings of 2.1 |

Here `<B>` is the exact block of 2.1 with the item path(s). U8 must verify the
pre-existing file was not replaced, not merely that the returned name differs.

### 5.2 Manual Windows/clipboard smoke (inspect, t3)

| # | Case | Expected |
|---|---|---|
| W1 | **inspect**: Snipping Tool snip -> Ctrl+V in Prompt | chip appears with `shot-...png`; file exists under `.nexus/screenshots/`; opening it shows the correct image, orientation and colours; no text is inserted |
| W2 | **inspect**: PrintScreen full screen -> Ctrl+V | same, image upright (CF_DIB bottom-up path), opaque, no black/transparent regions |
| W3 | **inspect**: clipboard containing image and text (e.g. copy a selected picture from a browser/Word) -> Ctrl+V in a field with `hello` | image chip only; `hello` and caret/selection unchanged; no pasted text |
| W4 | **inspect**: text-only clipboard -> Ctrl+V | normal text paste; no chip and no `.nexus` write |
| W5 | **inspect**: huge image (>8192 side or >32 M pixels; or >16 MiB PNG) -> Ctrl+V | exact cap error in the status line; no file and no long allocation/freeze; original field unchanged |
| W6 | **inspect**: after an image paste, paste again into Paint/Word/another app | original clipboard image still available; the Nexus never replaced or emptied it |
| W7 | **inspect**: clipboard with CF_BITMAP only, and a clipboard with no image | CF_BITMAP gives `Unsupported clipboard image.` and consumes Ctrl+V; no-image behaves as W4 |
| W8 | **inspect**: workspace folder with write permission denied (ACL or read-only medium), image paste | `Could not save the screenshot. Check that the workspace is writable.`; no file or `.tmp`; draft unchanged |
| W9 | **inspect**: no workspace selected, image paste | `Choose a workspace folder`; no file; field unchanged |
| W10 | **inspect**: another utility holds the clipboard open past the retry window, then releases it; repeat with a release inside the window | after the retries, `Could not read the clipboard. Try again.`; when released in time, paste succeeds; no crash in either case |

### 5.3 Manual UI/session smoke (inspect, t3)

| # | Case | Expected |
|---|---|---|
| M1 | **inspect**: paste two images, click a chip remove, Tab to another chip and press Enter | chips reduce in order; removed file stays on disk; remaining paths only in the sent block; focus returns to the field; no submit |
| M2 | **inspect**: paste an image with no typed text; press Start or Ctrl+Enter | send is enabled; run starts; lead receives the exact block with the path; history first line is `[Nexus screenshot attachments]` |
| M3 | **inspect**: force `No provider is available` (or another submit error) with text and an attachment; fix it and retry | error shown; prompt, chip and file kept; retry sends the same path; on success draft and chips clear |
| M4 | **inspect**: paste in workspace A, switch to workspace B, switch back to A | chips clear on the successful switch; A's file remains; typed text remains; no file in B; same-folder reselect keeps chips |
| M5 | **inspect**: start a run, paste an image in steering, Send to lead; then a rejected steer (`Run is stopping` or an over-16384 body) | accepted: receipt appears and steering text/chips clear; rejected: text/chips/files retained and core error shown; chips use the run workspace |
| M6 | **inspect**: paste a ninth image; paste an attachment while idle and then switch workspace during a dirty-editor guard | ninth gives `You can attach up to 8 screenshots to one message.`; Cancel keeps chips; Discard/Save-success clears them |
| M7 | **inspect**: `--demo`, copy an image, Ctrl+V in Prompt and steering | no image clipboard read, no chip, no folder/file under `C:/Demo/aurora`; text-only paste unchanged |
| M8 | **inspect**: Ctrl+V in Terminal, Code Editor, workspace field and Agent panel with an image clipboard | no attachment, no file, no new steering entry; each existing paste behavior is unchanged |
| M9 | **inspect**: paste an image while busy, then let the run end without sending the steering | tree `Unsent steering draft` shows text/chips; Copy draft copies the composed block; Discard clears text/chips; files remain |
| M10 | **inspect**: send an image-only prompt with a key in typed text; reopen history; have an agent read the path | key is `[redacted]`, block path intact; history shows composed prompt; agent opens the PNG by the relative path and reports on it |
| M11 | **inspect**: create 101 generated files, paste one more | oldest generated file removed; current kept; non-generated files kept; prompt still references current |

## 6. Order

All five implementation/test writers can start at once against this document:
t4 writes the pure header first; t5 and t6 compile against the declarations in
2.1/2.2, and t2 writes tests against 2.1 before code exists. t3 writes the
checklist immediately. Integration waits only for t4's header and t5's CMake
update, then `cmake --preset msvc` (new test source) and the debug/release
builds. Reviews then run against sections 2, 4 and 5. No agent edits another
agent's files.

## 7. Out of scope and open questions

Out of scope: Terminal and Code Editor paste, drag-and-drop, pasting file paths
or CF_HDROP, image formats other than PNG/DIB (CF_BITMAP, JPEG, GIF, SVG),
thumbnails, editing/annotating/OCR, deleting files on remove or workspace
switch, persisting attachments across app restarts, reordering chips, core API
changes, and automatic cleanup of orphan `.tmp` files after a crash.

Open questions for the user: none blocking. The caps, 8-attachment limit and
100-file retention are the defaults above; they are single constants if you
want different values. Demo mode's no-interception rule is deliberate so the
demo touches no file and keeps existing text paste behavior.
