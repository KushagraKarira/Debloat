# Fedora COPR (`android-debloater`)

## Setup

1. Create an account at https://copr.fedorainfracloud.org and click **New Project** (e.g. `android-debloater`).
2. Select the current Fedora chroots for both `x86_64` and `aarch64`.
3. Under **Packages → New Package → Source Type: SCM**:
   - **Clone URL:** `https://github.com/KushagraKarira/Debloat.git`
   - **Spec File:** `packaging/copr/android-debloater.spec`
   - **Build SRPM with:** `rpkg`
   - Check **Auto-rebuild** so pushes/tags trigger cloud builds automatically.
4. Trigger a build from the **Builds** tab (or push a new release tag).

## User Install Command

```bash
sudo dnf copr enable <your-copr-username>/android-debloater
sudo dnf install android-debloater
```

## Updating for a New Release

Update `Version:` and add a `%changelog` entry in `android-debloater.spec` (reset `Release:` to `1%{?dist}`).
