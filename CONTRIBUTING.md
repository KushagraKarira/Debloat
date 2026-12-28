# Contributing to Android Debloater

Thank you for contributing to [Android Debloater](https://github.com/KushagraKarira/Debloat)! Please read our [Code of Conduct](https://github.com/KushagraKarira/Debloat/blob/master/CODE_OF_CONDUCT.md) before participating.

## Project Architecture

The codebase is split into small, focused C modules so it is easy to navigate and test:

| File | Responsibility | GTK Required? |
| :--- | :--- | :---: |
| `src/types.h` | Shared enums, structs, and constants (`RiskLevel`, `DebloatMode`, `PackageEntry`, `AdbResult`, etc.) | No |
| `src/adb.h`, `src/adb.c` | Sync & async `adb` subprocess runners, output parsers, OEM/brand matching, Wireless ADB helpers | No |
| `src/packages.h`, `src/packages.c` | `packages.ini` loader, `[Shared]`/`@shared` resolver, flag helpers, and background auto-fetch updater | No |
| `src/undo.h`, `src/undo.c` | Per-device undo history persistence shared between GUI and CLI | No |
| `src/cli.h`, `src/cli.c` | Headless terminal mode (`GOptionContext`), `--json`, `--dry-run`, wireless pairing, and batch actions | No |
| `src/ui.h`, `src/ui.c` | Modern GTK4 / Libadwaita 1.7+ desktop UI (AdwWrapBox filter chips, All Bloat view, Wireless ADB dialog, Debug tab) | Yes |
| `src/experimental.h`, `src/experimental.c` | Experimental tab (animations, Private DNS, Phantom Process Killer, permission grants, hidden menus, maintenance, screenshot, reboot) | Yes |
| `src/main.c` | Entry point — dispatches CLI mode when action flags are provided, otherwise launches the GUI | Yes |
| `tests/test_core.c` | Headless GLib unit tests for ADB parsers, `packages.ini` resolution, validation, and undo persistence | No |
| `scripts/validate_packages.py` | CI validator ensuring `packages.ini` format integrity, deduplication, and valid `@shared` references | No |
| `data/` | Desktop entry (`.desktop`) and AppStream metadata (`.metainfo.xml`) | No |
| `packaging/` | Portable tarball builder (`build-tarball.sh`) and Flatpak manifest | No |

> Android Debloater targets **Linux (`x86_64` and `aarch64`)** only.

## Ways to Contribute

### 1. Add or Refine Packages (`packages.ini`)

Format:

```ini
# Unique to one OEM/category:
[ManufacturerID]
package.name = Display Name|risk|short description|comma,separated,flags

# Used in 2+ categories: define ONCE in [Shared] and reference with @shared:
[Shared]
com.example.bloat = Example Bloat|safe|What it does|ads,telemetry

[ManufacturerA]
com.example.bloat = @shared
```

- `risk`: `safe` or `caution`.
- Common flags: `ads`, `telemetry`, `store`, `browser`, `cloud`, `social`, `ai`, `assistant`, `ar`, `gaming`, `carrier`, `media`, `utility`, `installer`, `setup`, `legacy`, `wallpaper`, `support`, `testing`, `overlay`, `wallet`, `security`, `ota`, `disable-only`.
- Run `make validate` before opening a Pull Request to confirm there are no duplicates or formatting errors.

### 2. Submit Code Changes

1. Fork the repository and create a branch from `master`:
   ```bash
   git checkout -b feat/your-change
   ```
2. Make your edits in the relevant module under `src/`.
3. Verify locally:
   ```bash
   make validate
   make
   make test
   make tarball   # optional: build portable release tarball
   ```
4. Open a Pull Request against `master`. CI will automatically validate `packages.ini` / XML metadata and build/test Linux `x86_64` and `aarch64`.

### 3. Report Bugs or Request Features

Open an [Issue](https://github.com/KushagraKarira/Debloat/issues) with your Linux distro/arch, `adb` version, Android device model/version, and steps to reproduce (or output from `debloater --devices` / the **Debug** tab).

## License

By contributing, you agree that your contributions are licensed under the [GNU General Public License v3.0](https://github.com/KushagraKarira/Debloat/blob/master/LICENSE).
