# ConcertAmi Stream

ConcertAmi Stream adds chat and transmission docks to OBS Studio and connects them to the ConcertAmi Stream service. The plugin and the service have separate release cycles.

## Installation

The plugin is currently built against OBS Studio 33.0.2 for Apple Silicon macOS (13 or later) and Windows x64. Close OBS before installing the package. Reopen OBS, choose **Docks → ConcertAmi Stream**, and sign in with your ConcertAmi account. Your organization controls access to the service.

Public packages are listed in [Releases](https://github.com/erbek/concertami-stream-plugin/releases) when available. Choose the `macOS-arm64.pkg` or `Windows-x64.msi` for your computer.

## Build from source

On Windows, run `./Build-Windows.ps1` from PowerShell with Visual Studio C++ Build Tools, CMake and Git for Windows installed. It builds the x64 DLL into `dist/concertami-stream/`.

On an Apple Silicon Mac, install OBS Studio 33.0.2. Obtain the [matching OBS source](https://github.com/obsproject/obs-studio/tree/33.0.2), [Qt from OBS Deps 2026-10-23](https://github.com/obsproject/obs-deps/releases/tag/2026-10-23), [SIMDe 0.8.2](https://github.com/simd-everywhere/simde/tree/v0.8.2) and the [matching browser-panel.hpp](https://github.com/obsproject/obs-browser/blob/08a0ada1d77b7003735823ff07cf1be1fb427ac1/panel/browser-panel.hpp). Use the four paths below with CMake.

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_OSX_ARCHITECTURES=arm64 -DCMAKE_OSX_DEPLOYMENT_TARGET=13.0 \
  -DCMAKE_PREFIX_PATH=/path/to/qt -DOBS_SOURCE=/path/to/obs-studio \
  -DOBS_BROWSER_HEADERS=/path/to/browser-panel-header \
  -DSIMDE_HEADERS=/path/to/simde -DOBS_LIBRARIES=/Applications/OBS.app/Contents/Frameworks
cmake --build build
cmake --install build --prefix dist/macos-payload
```

## Build signed installers

- macOS. Set `MAC_APPLICATION_IDENTITY` and `MAC_INSTALLER_IDENTITY` to Developer ID identities available in your keychain. Set `MAC_NOTARY_PROFILE` to a local `notarytool` profile. Run `./packaging/build-macos-package.sh dist/macos-payload/concertami-stream.plugin dist/ConcertAmi-Stream-macOS-arm64.pkg`.
- Windows. Install WiX 5 and put WiX and Microsoft SignTool on your PATH. With your Authenticode certificate available in the signing user’s certificate store, run `./packaging/Build-WindowsInstaller.ps1 -PluginDll ./dist/concertami-stream/concertami-stream.dll -Output ./dist/ConcertAmi-Stream-Windows-x64.msi -SignerThumbprint <thumbprint>`.

The scripts verify production signatures before writing an installer to the requested output path. Test builds have an explicitly unsigned filename.

## Source and support

The plugin source is licensed under GPL-2.0-or-later. See [LICENSE](LICENSE). Codex assisted in developing the plugin and its packaging. Report plugin issues in [GitHub Issues](https://github.com/erbek/concertami-stream-plugin/issues).
