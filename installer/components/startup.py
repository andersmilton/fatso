"""Managed S:User-Startup forms."""

from __future__ import annotations

from .forms import action, indent, join_forms, text, words


def _startup(prompt: str, help: tuple[str, ...], command: str) -> str:
    command_clause = words("command") if not command else text("command", command)
    return action(
        "startup",
        ('"FATSO-MONITOR"',),
        (
            text("prompt", prompt),
            text("help", *help),
            command_clause,
            words("confirm"),
        ),
    )


def configure(choice_variable: str = "#monitor-choice") -> str:
    choices = (
        (
            1,
            _startup(
                "Adding automatic MBR CompactFlash monitoring.",
                (
                    "Adds an asynchronous fatso-monitor command to S:User-Startup. It scans ",
                    "compactflash.device unit 0 as MBR at boot and after media insertion.",
                ),
                "Run >NIL: C:fatso-monitor mbr compactflash.device 0",
            ),
        ),
        (
            2,
            _startup(
                "Adding automatic RDB CompactFlash monitoring.",
                (
                    "Adds an asynchronous fatso-monitor command to S:User-Startup. RDB mode ",
                    "imports filesystem metadata and code from media; use only trusted cards.",
                ),
                "Run >NIL: C:fatso-monitor rdb compactflash.device 0",
            ),
        ),
        (3, disable_form()),
    )
    return join_forms(
        f"(if (= {choice_variable} {choice})\n{indent(form, 2)}\n)"
        for choice, form in choices
    )


def disable_form() -> str:
    return _startup(
        "Removing automatic Fatso monitoring from User-Startup.",
        (
            "Removes Fatso's entire managed FATSO-MONITOR section from S:User-Startup. ",
            "It does not stop a fatso-monitor process that is already running.",
        ),
        "",
    )
