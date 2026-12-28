[简体中文](README_CN.md) · [![Release](https://img.shields.io/github/v/release/andandroidor/yoink-for-windows)](https://github.com/andandroidor/yoink-for-windows/releases/latest)

![show](show.gif)

# Yoink For Windows

A native file-shelf utility for Windows: drag a file anywhere and a slim shelf slides in at the screen edge to hold it temporarily until you drop it onto its final destination. Written in Win32 C++17 with no .NET or third-party runtime dependencies.

---

## Overview & Features

Yoink For Windows is a Win32 C++17 file shelf: detect an OS drag operation, pop up a slim shelf at the screen edge, hold the files, and drag them out to their destination with native Shell feedback.

- **Show on drag**: polls OLE drag state via `CLIPBRDWNDCLASS` capture; follows the monitor under the cursor on multi-display setups; auto-hides 2 seconds after the shelf becomes empty and the cursor leaves.
- **Web image staging**: dragging an image from a browser extracts its URL from `HTML Format` / `text/html` / `text/uri-list` / direct image links and downloads it asynchronously (inline `data:image` supported; falls back to `CF_DIBV5` / `CF_DIB` / `CF_BITMAP` encoded as PNG when no URL is available). A "Downloading…" placeholder card appears immediately on drop and is replaced in place once the download finishes, so network latency never blocks feedback. Saved under `%LOCALAPPDATA%\YoinkForWindows\Images\` as regular file items so thumbnails, copy, rename, and drag-out work out of the box; multiple images are grouped into one item. Falls back to a URL text card if the download fails.
- **Plain text snippets**: drag plain text from browsers, editors or Office into text cards (`CF_UNICODETEXT` / `CF_TEXT`, HTML/RTF ignored) without creating temp files; copy the text or drag it back out to editors/web pages.
- **High-DPI thumbnails**: background STA thread using `IShellItemImageFactory` (256px) with GDI+ scaling, `SHIL_JUMBO` icon fallback, and transparent-padding crop for sparse icons.
- **Native drag-out**: `SHCreateDataObject` + `SHDoDragDrop` with the built-in Shell drop source for "Copy to / Move to ..." feedback. When "Keep item after dragging out" is unchecked, the card stays visible while dragging and is removed only after a successful drop outside the shelf (on mouse release); cancelling or dropping back onto the shelf keeps it.
- **Item actions**: Open containing folder, Copy, Copy full path, Rename, Remove; multi-file grouping and mouse-wheel scrolling.
- **Hover tooltip**: full path with adaptive size and screen-edge avoidance.
- **Appearance**: Light / Dark / System theme, anti-aliased rounded corners, six dock edges, three height modes (full work area / 3 items / 1 item).
- **Auto-prune**: missing files are removed from the shelf on startup and during periodic checks.

## What's New in v1.0.6

- **Web image staging**: drag images from Chrome/Edge/Firefox directly into the shelf; an instant "Downloading…" placeholder is replaced in place with the real image once downloaded, with `CF_DIB` / `CF_BITMAP` fallback and offline-safe `Images\` cache.
- **Image cache management**: Settings → Shelf shows the total `Images\` cache size and a **Clear cache** button that safely deletes only files not referenced by current shelf items.
- **Multi-monitor shelf**: starting a drag on a different display immediately relocates the visible shelf to the active monitor.
- **Drag-out timing**: with "Keep item after dragging out" unchecked, items are removed only after a successful drop outside the shelf on mouse release, not when the drag begins.

## Project Structure

```
YoinkForWindows/
  build.bat             # MSVC x64 build script
  app.rc                # Resource script (icons, PNGs, manifest)
  resource.h            # Resource IDs
  app.manifest          # DPI awareness and Win7+ compatibility manifest
  Assets/               # App icon, developer donation QR code, top bar / delete icons
  src/
    app.h / app.cpp           # Entry point, global state, settings & item persistence, tray
    drag_watcher.cpp          # System drag detection
    shelf_window.cpp          # Shelf window, rendering, hit testing, drag in/out, context menu, tooltip
    settings_window.cpp       # Settings window, About page
    thumbnail.cpp             # Background async thumbnail loading and HiDPI icon drawing
    web_image.h / web_image.cpp # Web image URL parsing, async download, DIB to PNG
    json.h                    # Lightweight JSON parser / emitter
```

## Build

Requires Visual Studio 2022 BuildTools (MSVC x64) and Windows SDK. `build.bat` auto-detects the latest MSVC toolset and Windows SDK via `vswhere`, so no manual path setup is needed. Run `build.bat` from the project root to produce `YoinkForWindows-V<version>.exe` (version from `APP_VERSION` in `src/app.h`, currently [![Release](https://img.shields.io/github/v/release/andandroidor/yoink-for-windows)](https://github.com/andandroidor/yoink-for-windows/releases/latest)).

Optional flags: `--preview` (load sample items without writing user data), `--dark` (force dark theme in preview), `--settings` (open settings on launch), `--log` (write diagnostics to `%TEMP%\YoinkForWindows_debug.log`).

## Settings & Data

Settings are grouped into three tabs: **General**, **Shelf**, **About**; changes take effect immediately and are saved automatically. The **Shelf** tab shows the total size of the `Images\` cache and offers a **Clear cache** button that removes image files not referenced by current shelf items. Data lives in `%LOCALAPPDATA%\YoinkForWindows\` (`settings.json`, `YoinkForWindows.json`, and `Images\` for staged web images), with the Run key `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\YoinkForWindows`. Text items are stored with `"Kind": "Text"` and `"Text"` fields; entries without `Kind` are treated as file items for backward compatibility.

## Credits

This is an independent native Win32 implementation inspired by Yoink for macOS and the open-source project Woink (`volkov-danil/woink`); it is not affiliated with either project.

*If you are able to do so, please consider supporting the developer via a donation through Alipay.*

![qr](Assets/donate.png)
