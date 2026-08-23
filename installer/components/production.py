"""Production handler and command copy/delete forms."""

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


COMMANDS = ("fatso-format", "fatso-mount", "fatso-monitor")


def install_actions(*, combined_commands: bool) -> tuple[str, ...]:
    """Return production copy forms from one shared component definition."""
    handler = copyfiles(
        prompt="Installing the Fatso filehandler in L:.",
        help=(
            "L:fatso is the filesystem handler referenced by Fatso DOSDrivers and ",
            "by dynamically mounted Fatso volumes.",
        ),
        source="L/fatso",
        dest="L:",
        clauses=FORCE_ASK,
    )
    if combined_commands:
        commands = copyfiles(
            prompt="Installing the production Fatso commands in C:.",
            help=(
                "Installs fatso-format, fatso-mount, and fatso-monitor. The fatso-mount ",
                "Workbench icon is installed with the command.",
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
        return handler, commands

    command_forms = (
        copyfiles(
            prompt="Installing fatso-format in C:.",
            help=(
                "fatso-format formats FAT/exFAT media and manages Fatso hybrid layouts. ",
                "Formatting operations require explicit command-line confirmation.",
            ),
            source="C/fatso-format",
            dest="C:",
            clauses=FORCE_ASK,
        ),
        copyfiles(
            prompt="Installing fatso-mount in C:.",
            help=(
                "fatso-mount discovers and mounts FAT/exFAT media, including partitions ",
                "inside PC MBR disks. Its Workbench icon is installed with it.",
            ),
            source="C/fatso-mount",
            dest="C:",
            clauses=(
                flag("infos"),
                flag("noposition"),
                *FORCE_ASK,
            ),
        ),
        copyfiles(
            prompt="Installing fatso-monitor in C:.",
            help=(
                "fatso-monitor waits for removable media and invokes fatso-mount scan ",
                "for the selected MBR or RDB discovery mode.",
            ),
            source="C/fatso-monitor",
            dest="C:",
            clauses=FORCE_ASK,
        ),
    )
    return handler, *command_forms


def install(*, combined_commands: bool) -> str:
    return join_forms(install_actions(combined_commands=combined_commands))


def remove_actions() -> tuple[str, ...]:
    """Return production deletion forms shared by production and complete scripts."""
    specs = (
        (
            "L:fatso",
            "Removing L:fatso.",
            ("Removes the installed Fatso filehandler program.",),
            False,
        ),
        (
            "C:fatso-format",
            "Removing C:fatso-format.",
            ("Removes the installed Fatso formatting command.",),
            False,
        ),
        (
            "C:fatso-mount",
            "Removing C:fatso-mount and its icon.",
            ("Removes the installed Fatso mounting command and matching icon.",),
            True,
        ),
        (
            "C:fatso-monitor",
            "Removing C:fatso-monitor.",
            (
                "Stop every running fatso-monitor process before removal. Use Status ",
                "to find its process number, then Break <process> C.",
            ),
            False,
        ),
    )
    return tuple(
        delete_if_exists(
            path,
            prompt=prompt,
            help=help_text,
            infos=infos,
        )
        for path, prompt, help_text, infos in specs
    )


def remove() -> str:
    return join_forms(remove_actions())
