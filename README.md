<div align="center">
  <img src="ProjectLogo.svg" alt="Android Debloater Logo" width="120" />
  <h1>Android Debloater</h1>
  <p><strong>Remove ads, bloatware, and unwanted system apps to free up storage, memory, and speed up your Android device.</strong></p>

  <p>
    <a href="https://github.com/KushagraKarira/Debloat/blob/master/LICENSE"><img src="https://img.shields.io/github/license/KushagraKarira/Debloat?style=flat-square" alt="GPL-3.0 License" /></a>
    <a href="https://github.com/KushagraKarira/Debloat/releases"><img src="https://img.shields.io/github/v/release/KushagraKarira/Debloat?style=flat-square" alt="Latest Release" /></a>
    <a href="https://github.com/KushagraKarira/Debloat/stargazers"><img src="https://img.shields.io/github/stars/KushagraKarira/Debloat?style=flat-square" alt="GitHub Stars" /></a>
  </p>
  <p>Created by <a href="https://kushagrakarira.com"><strong>Kushagra Karira</strong></a></p>
</div>

Android Debloater is a native Linux desktop **and headless terminal (CLI)** app built in C with **GTK4** and **Libadwaita** that uses **ADB (Android Debug Bridge)** to safely uninstall or disable pre-installed bloatware without requiring root access.

## Features

- **Modern GNOME HIG / Libadwaita UI:** Adaptive `AdwNavigationSplitView`, `AdwViewStack` + `AdwViewSwitcher`, `AdwActionRow`, `AdwStatusPage` empty states, `AdwToastOverlay`, and responsive narrow-window layout.
- **All Bloat Smart View:** Scans all **3,877 deduplicated packages** across 32 OEM, tablet, Android TV, chipset, carrier, and third-party categories against your connected phone, tablet, or TV, with live `installed / total` counts in the sidebar.
- **Filter Chips & Live Search:** One-click chips (`All`, `Safe`, `Ads`, `Telemetry`, `Store`, `Carrier`, `AI`, `Cloud`, `Gaming`, `Social`, `Tablet`, `Legacy`) combined with live search across names, packages, descriptions, and tags.
- **Respects `disable-only`:** Packages tagged `disable-only` automatically use `pm disable-user --user 0` instead of uninstalling; an optional **Disable Only** batch mode is also available.
- **Wireless ADB (Android 11+):** Built-in **Pair / Connect** dialog for debugging over Wi-Fi without a USB cable.
- **Automatic `packages.ini` Updates:** Non-blocking startup auto-fetch (via `curl`/`wget`) saves validated updates to `~/.local/share/android-debloater/packages.ini` with silent offline fallback (disable with `--no-update`).
- **Headless CLI Mode:** Full scriptable terminal interface with `--json`, `--dry-run`, wireless ADB, and shared undo history — works over SSH with no display required.
- **Experimental Tweaks Tab _(pre-release `v2.1.0`)_:** Rootless ADB tweaks including animation scales, custom DPI/refresh rate, status bar icon blacklist, Demo Mode, Private DNS (AdGuard/Quad9/Cloudflare/Custom), Phantom Process Killer disable, `WRITE_SECURE_SETTINGS` presets, hidden menus (`RadioInfo`, System UI Tuner, Notification History), ART optimization, screenshot capture, and confirmed reboot/reset controls.
- **Persistent Per-Device Undo & Restore All:** Remove/disable history is saved per device in `~/.local/share/android-debloater/` and shared between GUI and CLI.
- **Multi-Arch Linux Releases:** Built and tested on both `x86_64` and `aarch64` (ARM64), with a Flatpak manifest, portable tarball installer, and standalone binaries.

## Prerequisites

1. **Android Device:** Enable **Developer Options** and **USB Debugging** (or **Wireless Debugging** on Android 11+).
2. **ADB (`android-tools`):** Ensure `adb` is installed and available in your `PATH`.
3. **Linux Desktop Libraries (GUI mode):** GTK4 (`gtk4`) and Libadwaita (`libadwaita-1`) runtime libraries.

## Installation

> **Note:** `v2.0.0` is the latest **stable** release; `v2.1.0` (which adds the Experimental tab) is published as a **pre-release** for testing.

### Prebuilt Multi-Arch Linux Release (`x86_64` & `aarch64`)

1. Download the tarball (`debloater-*-linux-*.tar.gz`) or standalone binary (`debloater-linux-*`, with `packages.ini` embedded) for your architecture from [Releases](https://github.com/KushagraKarira/Debloat/releases).
2. For the tarball, extract and run the included installer (installs binary, desktop launcher, icon, metainfo, and `packages.ini` to `~/.local`):
   ```bash
   tar -xzf debloater-*-linux-*.tar.gz
   cd debloater-*-linux-*
   ./install.sh
   ```
   Or just run `./debloater` directly. Verify downloads against `SHA256SUMS.txt` if desired.

### Building from Source (Any Linux Distro / Architecture)

Install `gcc`, `make`, `pkg-config`, `glib-compile-resources`, `gtk4`, and `libadwaita-1` development headers:

- **Debian / Ubuntu:** `sudo apt install libgtk-4-dev libadwaita-1-dev libglib2.0-dev-bin gcc make pkg-config`
- **Fedora:** `sudo dnf install gtk4-devel libadwaita-devel glib2-devel gcc make pkgconf-pkg-config`
- **Arch Linux:** `sudo pacman -S gtk4 libadwaita glib2 gcc make pkgconf`

Then clone, build, test, and install:

```bash
git clone https://github.com/KushagraKarira/Debloat.git
cd Debloat
make
make test       # run headless unit tests
make validate   # validate packages.ini
sudo make install
```

### Flatpak

A Flatpak manifest is included at [`packaging/flatpak/com.KushagraKarira.Debloat.yml`](https://github.com/KushagraKarira/Debloat/blob/master/packaging/flatpak/com.KushagraKarira.Debloat.yml):

```bash
flatpak-builder --user --install --force-clean build-dir packaging/flatpak/com.KushagraKarira.Debloat.yml
flatpak run com.KushagraKarira.Debloat
```

## Terminal (CLI) Usage

The same `debloater` binary supports headless CLI flags for scripting and SSH sessions:

```bash
# List connected devices (with model & Android version)
debloater --devices

# List all categories and package counts
debloater --categories

# List installed adware packages as JSON (also supports --category / -c and --risk safe|caution)
debloater --list --installed --tag ads --json

# Preview removing/disabling packages without making changes
debloater --remove com.miui.msa.global,com.miui.analytics --dry-run

# Uninstall/disable (respects disable-only flag automatically; use --device / -s with multiple phones)
debloater --remove com.miui.msa.global --yes

# Force disable-only mode or restore a package
debloater --disable com.heytap.market --yes
debloater --restore com.miui.msa.global --yes

# Wireless ADB (Android 11+)
debloater --pair 192.168.1.10:37123:482910
debloater --connect 192.168.1.10:41235

# Update packages.ini cache manually / override file path / disable auto-fetch in GUI
debloater --update-db
debloater --packages ./custom-packages.ini --list
debloater --no-update
```

Run `debloater --help` (or `debloater --version`) to see all options.

## Supported Categories

| | | | |
| :--- | :--- | :--- | :--- |
| Amazon (Fire Tablets / Fire OS) | AndroidTV (Google TV / Shield) | Asus | Bigme (E-Ink) |
| Blackview | Carriers | Chipsets (QTI / MTK / Unisoc) | Fairphone |
| Google (Pixel / Tablet / AOSP) | Honor | Huawei (EMUI / MatePad) | Jio (incl. Jio STB) |
| Lenovo (Tablets / ZUI / ZUXOS) | LG (Phones / G Pad) | Meizu | Motorola |
| Nokia | Nothing | OnePlus | Onyx (BOOX E-Ink) |
| Oppo | RealMe | Samsung (Phones / Galaxy Tab) | Sony |
| TCL | ThirdParty | Transsion | Unihertz |
| Vivo | Wiko | Xiaomi | ZTE |

Shared cross-OEM packages live once under `[Shared]` and are referenced via `@shared` in each category section, with functional subgroupings inside each section.

## Screenshots

<p align="center">
  <img src="1.png" alt="Welcome to Android Debloater Dialog" width="48%" />
  <img src="2.png" alt="Android Debloater Main Window" width="48%" />
</p>

## Contributing

Contributions are welcome! Check out [CONTRIBUTING.md](https://github.com/KushagraKarira/Debloat/blob/master/CONTRIBUTING.md) for the modular `src/` architecture guide and our [Code of Conduct](https://github.com/KushagraKarira/Debloat/blob/master/CODE_OF_CONDUCT.md).

## License

Licensed under the **GNU General Public License v3.0** — see [LICENSE](https://github.com/KushagraKarira/Debloat/blob/master/LICENSE) for details.

## Contributors

<a href="https://github.com/KushagraKarira/Debloat/graphs/contributors">
  <img src="https://contrib.rocks/image?repo=KushagraKarira/Debloat" alt="Contributors" />
</a>
