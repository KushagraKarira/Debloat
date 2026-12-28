# Flatpak / Flathub

## Local Build & Test

```bash
flatpak-builder --user --install --force-clean build-dir packaging/flatpak/com.KushagraKarira.Debloat.yml
flatpak run com.KushagraKarira.Debloat
```

## Flathub Submission Checklist

1. Lint locally (optional but recommended before opening a PR on `flathub/flathub`):
   ```bash
   flatpak run --command=flatpak-builder-lint org.flatpak.Builder manifest packaging/flatpak/com.KushagraKarira.Debloat.yml
   ```
2. Fork `flathub/flathub`, branch from `new-pr`, and copy `com.KushagraKarira.Debloat.yml` + `flathub.json` into the repo root.
3. Open a PR against `flathub/flathub` (`new-pr` branch) and follow reviewer feedback.

Notes:
- Uses `org.gnome.Platform//51` and bundles `adb` (`platform-tools_r34.0.5-linux.zip`) on `x86_64`, so `--talk-name=org.freedesktop.Flatpak` is **not** required.
- Screenshots from the Experimental tab save to `~/Pictures` via `--filesystem=xdg-pictures:rw`.
- When updating versions, bump `tag`, `commit`, and `APP_VERSION` in `com.KushagraKarira.Debloat.yml`.
- To add `aarch64` later, build `android-tools` from source for `only-arches: [aarch64]` (Google only ships `x86_64` Linux `platform-tools` binaries) and remove `flathub.json`.
