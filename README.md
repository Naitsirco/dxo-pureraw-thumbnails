# DxO DNG Codec

A lightweight, standalone Windows codec and Explorer thumbnail provider for **DNG files** (including **DNG 1.7 / DxO PureRAW** files) that contain an embedded JPEG preview.

> **Disclaimer:** I am **not a programmer**. This project was created with **Google Antigravity**. It is shared as-is in the hope that it may be useful, with **no warranty** and **no official support**. Please do not expect bug fixes, updates, or troubleshooting assistance.

## What It Does

- **Windows Explorer Thumbnails** — Registers a native `IThumbnailProvider` shell extension so `.dng` files show thumbnails in File Explorer without needing SageThumbs or other third-party tools.
- **WIC Decoder** — Registers a Windows Imaging Component (`IWICBitmapDecoder`) decoder that exposes the embedded high-resolution JPEG preview.
- **Windows Photos App Support** — Allows `.dng` files to open directly in the **Windows Photos** app by displaying the embedded JPEG preview, making it very handy for a quick first review of your photos.
- **Self-Contained Installer** — Includes a single `DxO_DNG_Codec_Setup.exe` that installs `DxODNGCodec.dll` and `Uninstall.exe` to `C:\Program Files\DxO DNG Codec\`, with no external runtime dependencies (no JPEG XL extension, Visual C++ redistributables, or extra DLLs required).
- **Clean Uninstall** — Available from **Windows Settings → Apps → Installed apps** or via the Start Menu shortcut.

## How It Works

Instead of decoding compressed RAW sensor data (such as JPEG XL in DNG 1.7), the codec locates the largest standard JPEG preview embedded inside the DNG/TIFF structure and decodes it using Windows' built-in JPEG decoder (`CLSID_WICJpegDecoder`).

## Installation

1. Download `DxO_DNG_Codec_Setup.exe` from the **Releases** page.
2. Run it (administrator privileges are required).
3. Click **Install**.
4. Refresh File Explorer (or restart `explorer.exe`) if thumbnails do not appear immediately.

## Uninstallation

- Open **Windows Settings → Apps → Installed apps**, find **DxO DNG Codec**, and click **Uninstall**, or
- Use the **Uninstall DxO DNG Codec** shortcut in the Start Menu.

## Building from Source

Requires **MinGW-w64** (`g++` and `windres`) on Windows.

```bat
build.bat
```

The installer will be output to `build\DxO_DNG_Codec_Setup.exe`.

## Repository Structure

- `src/DNGParser.h` — Dependency-free TIFF/BigTIFF/DNG parser that locates the largest embedded JPEG preview.
- `src/DxODNGCodec.cpp` / `src/DxODNGCodec.def` — COM DLL implementing `IWICBitmapDecoder` and `IThumbnailProvider`.
- `src/Setup.cpp` — Unified Win32 GUI installer and uninstaller using Windows SetupAPI (`SetupIterateCabinetW`) and native Win32 Registry/ACL APIs.
- `res/` — Icon, Windows UAC manifest, GCC spec file, and version resource files.
- `build.bat` — One-click MinGW-w64 + Microsoft `MakeCab` build script.

## Security & Windows SmartScreen

Because this installer is not signed with a paid code-signing certificate, Windows may show a **Windows protected your PC** (SmartScreen) warning on first run.

You can review the antivirus scan report for `DxO_DNG_Codec_Setup.exe` (v1.3.0.0) on [VirusTotal](https://www.virustotal.com/gui/file/d8970bb7c262ee01b955a2b0d4e335b9bb7fedac58a563693e2fe4c9643dc80f). Major engines such as Microsoft, Kaspersky, and Elastic do not flag it; only a single generic detection (Rising) appears, which is typically a false positive on unsigned installers. If you prefer, you can inspect and build the source code directly from this repository (`src/`, `res/`, `build.bat`).

## Changelog

### v1.3.0
- Fixed high CPU usage in `dllhost.exe` on portrait/vertical DNG photos (caches scaled frames in memory before 90°/270° WIC rotation).
- Fixed portrait photo orientation in both `DNGParser` (prefers root IFD `Orientation` over unrotated preview SubIFD) and `DxODNGDecoder::GetFrame` (for Windows Photos and other WIC apps).

### v1.2.0
- Rewritten with zero `libstdc++` / `libwinpthread` dependencies and Microsoft Cabinet (`.cab`) packaging to minimize antivirus false positives.
- Removed the custom local `.dxt` disk cache — now relies solely on Windows' native thumbnail cache (`thumbcache_*.db`).
- Unified installer and uninstaller using native Win32 APIs (no hidden shell commands).

## Notes & Limitations

- Only **64-bit Windows** is supported.
- Files without a standard embedded JPEG preview are not decoded.
- Some packaged Windows apps may still display an error when attempting to decode the underlying DNG 1.7 RAW stream.
- Use at your own risk.

## Credits

- Built with **Google Antigravity**.
- Not affiliated with or endorsed by DxO or Adobe.
