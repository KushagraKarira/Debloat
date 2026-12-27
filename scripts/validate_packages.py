#!/usr/bin/env python3
"""Validate packages.ini structure, deduplication, and @shared references."""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
INI_PATH = Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT / "packages.ini"


def validate(path: Path) -> int:
    if not path.is_file():
        print(f"ERROR: {path} not found", file=sys.stderr)
        return 1

    sections = {}
    canonical_defs = {}  # pkg -> (section, line_no)
    shared_refs = []     # (pkg, section, line_no)
    errors = []
    current = None

    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.strip()
        if not line or line.startswith("#"):
            continue

        m = re.match(r"^\[([^\]]+)\]$", line)
        if m:
            current = m.group(1).strip()
            if current in sections:
                errors.append(f"Line {lineno}: duplicate section [{current}]")
            sections[current] = set()
            continue

        if current is None:
            errors.append(f"Line {lineno}: entry outside section: {line}")
            continue

        if "=" not in line:
            errors.append(f"Line {lineno}: missing '=' in [{current}]: {line}")
            continue

        pkg, val = [x.strip() for x in line.split("=", 1)]
        if not pkg or " " in pkg:
            errors.append(f"Line {lineno}: invalid package name '{pkg}' in [{current}]")
            continue

        if pkg in sections[current]:
            errors.append(f"Line {lineno}: duplicate package '{pkg}' in [{current}]")
            continue
        sections[current].add(pkg)

        if val == "@shared":
            if current == "Shared":
                errors.append(f"Line {lineno}: '@shared' cannot be used inside [Shared]: {pkg}")
            shared_refs.append((pkg, current, lineno))
            continue

        if pkg in canonical_defs:
            prev_sec, prev_line = canonical_defs[pkg]
            errors.append(
                f"Line {lineno}: duplicate definition of '{pkg}' in [{current}] "
                f"(already defined in [{prev_sec}] at line {prev_line}); move to [Shared] and use '@shared'"
            )
            continue
        canonical_defs[pkg] = (current, lineno)

        parts = val.split("|")
        if len(parts) < 2 or len(parts) > 4:
            errors.append(f"Line {lineno}: expected 2..4 '|' fields in [{current}] {pkg}: {val}")
            continue

        name = parts[0].strip()
        risk = parts[1].strip().lower()
        if not name:
            errors.append(f"Line {lineno}: empty display name for '{pkg}' in [{current}]")
        if risk not in ("safe", "caution"):
            errors.append(f"Line {lineno}: invalid risk '{parts[1]}' for '{pkg}' in [{current}]")

        for bad in ("adb shell", "adbcom.", "WTF", "[MORE INFO NEEDED]", "????", "id=adb"):
            if bad in val:
                errors.append(f"Line {lineno}: malformed text '{bad}' in '{pkg}'")

        if len(parts) >= 4:
            flags = [f.strip() for f in parts[3].split(",") if f.strip()]
            for fl in flags:
                if not re.match(r"^[a-z0-9-]+$", fl):
                    errors.append(f"Line {lineno}: invalid flag '{fl}' for '{pkg}'")

    shared_keys = sections.get("Shared", set())
    for pkg, sec, lineno in shared_refs:
        if pkg not in shared_keys:
            errors.append(f"Line {lineno}: '{pkg}' in [{sec}] references @shared, missing from [Shared]")

    if errors:
        print(f"Validation FAILED ({len(errors)} error(s)):", file=sys.stderr)
        for err in errors[:50]:
            print(f"  - {err}", file=sys.stderr)
        return 1

    oem_sections = [s for s in sections if s != "Shared"]
    print(
        f"Validation PASSED: {len(oem_sections)} OEM/category sections + "
        f"{len(shared_keys)} [Shared] canonical entries, "
        f"{len(canonical_defs)} unique packages, {len(shared_refs)} @shared refs."
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(validate(INI_PATH))
