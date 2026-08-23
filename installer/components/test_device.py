"""Experimental test-device and NSDTEST copy/delete forms."""

from __future__ import annotations

from .forms import FORCE_ASK, copyfiles, delete_if_exists, join_forms


def install() -> str:
    return join_forms(
        (
            copyfiles(
                prompt="Installing the experimental Fatso test device in DEVS:.",
                help=(
                    "fatso-test.device emulates selected NSD64 and ETD64 behaviors for ",
                    "controlled regression tests. It must not be used as a production ",
                    "storage driver.",
                ),
                source="DEVS/fatso-test.device",
                dest="DEVS:",
                clauses=FORCE_ASK,
            ),
            copyfiles(
                prompt="Installing the NSDTEST mount entry in an Experimental subdrawer.",
                help=(
                    "NSDTEST is deliberately placed below DEVS:DOSDrivers/Experimental, ",
                    "where normal startup mounting does not scan it. Inspect and invoke it ",
                    "manually only when running the documented proxy tests.",
                ),
                source="DOSDrivers/Experimental/NSDTEST",
                dest="DEVS:DOSDrivers/Experimental",
                clauses=FORCE_ASK,
            ),
        )
    )


def remove() -> str:
    return join_forms(
        (
            delete_if_exists(
                "DEVS:fatso-test.device",
                prompt="Removing the experimental Fatso test device.",
                help=("Removes only DEVS:fatso-test.device.",),
            ),
            delete_if_exists(
                "DEVS:DOSDrivers/Experimental/NSDTEST",
                prompt="Removing the experimental NSDTEST entry.",
                help=(
                    "Removes only the named NSDTEST file, not its containing drawer.",
                ),
            ),
        )
    )
