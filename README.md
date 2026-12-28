<div align="center">
  <img src="ProjectLogo.svg" alt="Android Debloater Logo" width="120" />
  <h1>Android Debloater</h1>
  <p><strong>Remove ads, bloatware, and unwanted system apps to free up storage, memory, and speed up your Android device.</strong></p>

  <p>
    <a href="https://github.com/KushagraKarira/Debloat/blob/master/LICENSE"><img src="https://img.shields.io/github/license/KushagraKarira/Debloat?style=flat-square" alt="GPL-3.0 License" /></a>
    <a href="https://github.com/KushagraKarira/Debloat/releases"><img src="https://img.shields.io/github/v/release/KushagraKarira/Debloat?style=flat-square" alt="Latest Release" /></a>
    <a href="https://github.com/KushagraKarira/Debloat/stargazers"><img src="https://img.shields.io/github/stars/KushagraKarira/Debloat?style=flat-square" alt="GitHub Stars" /></a>
  </p>
</div>

Android Debloater is a native Linux desktop **and headless terminal (CLI)** app built in C with **GTK4** and **Libadwaita** that uses **ADB (Android Debug Bridge)** to safely uninstall or disable pre-installed bloatware without requiring root access.

## Features

- **Modern GNOME HIG / Libadwaita UI:** Adaptive `AdwNavigationSplitView`, `AdwViewStack` + `AdwViewSwitcher`, `AdwActionRow`, `AdwStatusPage` empty states, `AdwToastOverlay`, and responsive narrow-window layout.
- **All Bloat Smart View:** Scans all **829 deduplicated packages** across 21 OEM/carrier/third-party categories against your connected phone, with live `installed / total` counts in the sidebar.
- **Filter Chips & Live Search:** One-click chips (`All`, `Safe`, `Ads`, `Telemetry`, `Store`, `Carrier`, `AI`, `Cloud`, `Gaming`, `Social`, `Legacy`) combined with live search across names, packages, descriptions, and tags.
- **Respects `disable-only`:** Packages tagged `disable-only` automatically use `pm disable-user --user 0` instead of uninstalling; an optional **Disable Only** batch mode is also available.
- **Wireless ADB (Android 11+):** Built-in **Pair / Connect** dialog for debugging over Wi-Fi without a USB cable.
- **Automatic `packages.ini` Updates:** Non-blocking startup auto-fetch (via `curl`/`wget`) saves validated updates to `~/.local/share/android-debloater/packages.ini` with silent offline fallback (disable with `--no-update`).
- **Headless CLI Mode:** Full scriptable terminal interface with `--json`, `--dry-run`, wireless ADB, and shared undo history — works over SSH with no display required.
- **Experimental Tweaks Tab:** Rootless ADB tweaks including animation scales, custom DPI/refresh rate, status bar icon blacklist, Demo Mode, Private DNS (AdGuard/Quad9/Cloudflare/Custom), Phantom Process Killer disable, `WRITE_SECURE_SETTINGS` presets, hidden menus (`RadioInfo`, System UI Tuner, Notification History), ART optimization, screenshot capture, and confirmed reboot/reset controls.
- **Persistent Per-Device Undo & Restore All:** Remove/disable history is saved per device and shared between GUI and CLI.
- **Multi-Arch Linux Releases:** Built and tested on both `x86_64` and `aarch64` (ARM64), with a Flatpak manifest and portable tarball installer.

## Prerequisites

1. **Android Device:** Enable **Developer Options** and **USB Debugging** (or **Wireless Debugging** on Android 11+).
2. **ADB (`android-tools`):** Ensure `adb` is installed and available in your `PATH`.
3. **Linux Desktop Libraries (GUI mode):** GTK4 (`gtk4`) and Libadwaita (`libadwaita-1`) runtime libraries.

## Installation

### Prebuilt Multi-Arch Tarball (`x86_64` & `aarch64`)

1. Download the tarball for your architecture from [Releases](https://github.com/KushagraKarira/Debloat/releases).
2. Extract and run the included installer (installs binary, desktop launcher, icon, metainfo, and `packages.ini` to `~/.local`):
   ```bash
   tar -xzf debloater-*-linux-*.tar.gz
   cd debloater-*-linux-*
   ./install.sh
   ```
   Or just run `./debloater` directly (`packages.ini` is embedded in the binary).

### Building from Source (Any Linux Distro / Architecture)

Install `gcc`, `make`, `pkg-config`, `glib-compile-resources` (`libglib2.0-dev-bin`), `gtk4`, and `libadwaita-1` development headers, then run:

```bash
git clone https://github.com/KushagraKarira/Debloat.git
cd Debloat
make
make test       # run headless unit tests
make validate   # validate packages.ini
sudo make install
```

### Flatpak (Linux)

A Flatpak manifest is included at [`packaging/flatpak/com.KushagraKarira.Debloat.yml`](https://github.com/KushagraKarira/Debloat/blob/master/packaging/flatpak/com.KushagraKarira.Debloat.yml):

```bash
flatpak-builder --user --install --force-clean build-dir packaging/flatpak/com.KushagraKarira.Debloat.yml
flatpak run com.KushagraKarira.Debloat
```

### Windows (`x86_64`)

1. Download **`debloater-*-windows-x86_64-setup.exe`** (single-file installer) or **`debloater-*-windows-x86_64.zip`** (portable) from [Releases](https://github.com/KushagraKarira/Debloat/releases).
2. Install Android Platform Tools (`adb.exe`) and add it to your `PATH` (or drop `adb.exe`, `AdbWinApi.dll`, and `AdbWinUsbApi.dll` right next to `debloater.exe`).
3. Launch `debloater.exe` for the GUI, or run `debloater-cli.exe --help` in PowerShell/CMD for terminal mode.

> **Note:** Unsigned Windows executables may trigger a SmartScreen warning — click **More info → Run anyway**.

### macOS (Apple Silicon `arm64`)

1. Download **`debloater-*-macos-arm64.dmg`** from [Releases](https://github.com/KushagraKarira/Debloat/releases) and drag **Android Debloater.app** into **Applications**.
2. Install `adb` via Homebrew:
   ```bash
   brew install --cask android-platform-tools
   ```
3. On first launch (unsigned bundle), clear the quarantine flag once if macOS Gatekeeper blocks it:
   ```bash
   xattr -cr "/Applications/Android Debloater.app"
   ```

A Homebrew formula template is also included at [`packaging/homebrew/android-debloater.rb`](https://github.com/KushagraKarira/Debloat/blob/master/packaging/homebrew/android-debloater.rb).

## Terminal (CLI) Usage

The same `debloater` binary supports headless CLI flags for scripting and SSH sessions:

```bash
# List connected devices (with model & Android version)
debloater --devices

# List all categories and package counts
debloater --categories

# List installed adware packages as JSON
debloater --list --installed --tag ads --json

# Preview removing/disabling packages without making changes
debloater --remove com.miui.msa.global,com.miui.analytics --dry-run

# Uninstall/disable (respects disable-only flag automatically)
debloater --remove com.miui.msa.global --yes

# Force disable-only mode or restore a package
debloater --disable com.heytap.market --yes
debloater --restore com.miui.msa.global --yes

# Wireless ADB (Android 11+)
debloater --pair 192.168.1.10:37123:482910
debloater --connect 192.168.1.10:41235

# Update packages.ini cache manually / disable auto-fetch in GUI
debloater --update-db
debloater --no-update
```

Run `debloater --help` to see all options.

## Supported Categories

| | | | |
| :--- | :--- | :--- | :--- |
| Asus | Carriers | Google | Honor |
| Huawei | Jio (incl. Jio STB) | Lenovo | Motorola |
| Nokia | Nothing | OnePlus | Oppo |
| RealMe | Samsung | Sony | TCL |
| ThirdParty | Transsion | Vivo | Xiaomi |
| ZTE | | | |

Shared cross-OEM packages live once under `[Shared]` and are referenced via `@shared` in each category section.

## Screenshots

<p align="center">
  <img src="About.png" alt="Welcome to Android Debloater Dialog" width="48%" />
  <img src="Screenshot.png" alt="Android Debloater Main Window" width="48%" />
</p>

## Contributing

Contributions are welcome! Check out [CONTRIBUTING.md](https://github.com/KushagraKarira/Debloat/blob/master/CONTRIBUTING.md) for the modular `src/` architecture guide and our [Code of Conduct](https://github.com/KushagraKarira/Debloat/blob/master/CODE_OF_CONDUCT.md).

## License

Licensed under the **GNU General Public License v3.0** — see [LICENSE](https://github.com/KushagraKarira/Debloat/blob/master/LICENSE) for details.

## Contributors

<a href="https://github.com/KushagraKarira/Debloat/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=KushagraKarira/Debloat" alt="Contributors" />
</a>
