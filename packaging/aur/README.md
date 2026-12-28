# AUR Publishing (`android-debloater`)

## Test Locally (Arch Linux)

```bash
cd packaging/aur
makepkg -si
```

## First-Time Publish to AUR

1. Create an account at https://aur.archlinux.org and add your SSH public key.
2. Clone the new package repo:
   ```bash
   git clone ssh://aur@aur.archlinux.org/android-debloater.git
   ```
3. Copy `PKGBUILD` into it, generate `.SRCINFO`, and push:
   ```bash
   cp packaging/aur/PKGBUILD android-debloater/
   cd android-debloater
   makepkg --printsrcinfo > .SRCINFO
   git add PKGBUILD .SRCINFO
   git commit -m "Initial release: 2.0.0"
   git push -u origin master
   ```

## Updating for a New Release

1. Update `pkgver=` in `PKGBUILD` (e.g. `2.1.0`) and reset `pkgrel=1`.
2. Regenerate `.SRCINFO` with `makepkg --printsrcinfo > .SRCINFO`, commit, and push.
