"""Maintained compactflash.device copy forms."""

from __future__ import annotations

from .forms import copylib, indent, join_forms


def install(cpu_variable: str = "#cfd-cpu") -> str:
    tiers = (
        (
            0,
            "Installing compactflash.device 1.44 for 68000+ in DEVS:.",
            (
                "Installs the 68000-compatible build. Version checking ",
                "preserves a newer installed driver. Reboot before relying on it.",
            ),
            "Drivers/cfd/68000/compactflash.device",
        ),
        (
            1,
            "Installing compactflash.device 1.44 for 68020+ in DEVS:.",
            (
                "Installs the 68020+ build for A1200 and accelerated ",
                "A600 systems. Version checking preserves a newer installed driver. Reboot ",
                "before relying on it.",
            ),
            "Drivers/cfd/68020/compactflash.device",
        ),
    )
    forms = []
    for choice, prompt, help_text, source in tiers:
        copy = copylib(prompt=prompt, help=help_text, source=source, dest="DEVS:")
        forms.append(f"(if (= {cpu_variable} {choice})\n{indent(copy, 2)}\n)")
    return join_forms(forms)
