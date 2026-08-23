"""HasPCMCIA helper installation form."""

from __future__ import annotations

from .forms import FORCE_ASK, copyfiles


def install() -> str:
    return copyfiles(
        prompt="Installing HasPCMCIA in C:.",
        help=(
            "Installs the MIT-licensed PCMCIA capability probe alongside ",
            "compactflash.device on detected PCMCIA systems.",
        ),
        source="Tools/HasPCMCIA",
        dest="C:",
        clauses=FORCE_ASK,
    )
