#!/usr/bin/env python3
"""Generate and structurally validate Fatso Commodore Installer scripts."""

from __future__ import annotations

import argparse
import sys
from pathlib import Path


REPOSITORY_ROOT = Path(__file__).resolve().parents[1]
if str(REPOSITORY_ROOT) not in sys.path:
    sys.path.insert(0, str(REPOSITORY_ROOT))

from installer.validate import EXPECTED_FILENAMES, validate_all  # noqa: E402
from installer.variants import render_all  # noqa: E402


def _arguments() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output_dir",
        nargs="?",
        type=Path,
        default=Path("installer/generated"),
        help="output directory (default: installer/generated)",
    )
    parser.add_argument(
        "--target",
        choices=EXPECTED_FILENAMES,
        help="generate only the named Installer script",
    )
    parser.add_argument(
        "--validate-only",
        action="store_true",
        help="render and validate in memory without writing files",
    )
    return parser.parse_args()


def main() -> int:
    args = _arguments()
    version = (REPOSITORY_ROOT / "VERSION").read_text(encoding="ascii").strip()
    if not version or "\n" in version or "\r" in version:
        raise ValueError("VERSION must contain one non-empty line")

    scripts = render_all(version)
    validate_all(scripts)

    # Catch accidental nondeterminism (timestamps, unordered iteration, and similar)
    # before any generated artifact is replaced.
    if scripts != render_all(version):
        raise AssertionError("Installer generation is not byte-stable")

    selected = (
        ((args.target, scripts[args.target]),)
        if args.target is not None
        else tuple(scripts.items())
    )
    if args.validate_only:
        print(f"validated {len(selected)} Installer script(s)")
        return 0

    output_dir = args.output_dir
    output_dir.mkdir(parents=True, exist_ok=True)
    for filename, source in selected:
        destination = output_dir / filename
        generated = source.encode("ascii")
        if not destination.exists() or destination.read_bytes() != generated:
            destination.write_bytes(generated)
        print(destination)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
