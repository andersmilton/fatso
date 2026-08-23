"""Diagnostic-command copy/delete forms."""

from __future__ import annotations

from .forms import (
    FORCE_ASK,
    copyfiles,
    delete_if_exists,
    flag,
    join_forms,
    quoted,
    words,
)


COMMANDS = (
    "fatso-diag",
    "fatso-check",
    "fatso-fstest",
    "fatso-devtest",
    "fatso-inspect",
    "fatso-wbtest",
)


def install() -> str:
    return copyfiles(
        prompt="Installing the Fatso diagnostic commands in C:.",
        help=(
            "Installs fatso-diag, fatso-check, fatso-fstest, fatso-devtest, ",
            "fatso-inspect, and fatso-wbtest. The fatso-diag icon is included. Some ",
            "tests can modify media; read fatso-diag.guide before using them.",
        ),
        source="C",
        dest="C:",
        clauses=(
            words("choices", *(quoted(name) for name in COMMANDS)),
            flag("files"),
            flag("infos"),
            flag("noposition"),
            *FORCE_ASK,
        ),
    )


def remove() -> str:
    specs = (
        (
            "C:fatso-diag",
            "Removing C:fatso-diag and its icon.",
            ("Removes the diagnostic command index and matching icon.",),
            True,
            False,
        ),
        *(
            (
                f"C:{name}",
                f"Removing C:{name}.",
                ("Removes only the named installed diagnostic command.",),
                False,
                False,
            )
            for name in COMMANDS[1:]
        ),
    )
    return join_forms(
        delete_if_exists(
            path,
            prompt=prompt,
            help=help_text,
            infos=infos,
            confirm=confirm,
        )
        for path, prompt, help_text, infos, confirm in specs
    )
