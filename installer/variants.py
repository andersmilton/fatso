"""Assembly of the three complete Fatso Installer-script variants."""

from __future__ import annotations

from textwrap import dedent

from .components import (
    cfd,
    diagnostics,
    documentation,
    dosdrivers,
    haspcmcia,
    production,
    startup,
    test_device,
)
from .components.forms import indent, run


OUTPUT_FILENAMES = (
    "Install-fatso",
    "Install-fatso-diag",
    "Install-fatso-complete",
)
RELEASE_DATE = "16.08.2026"


def _literal(source: str) -> str:
    return dedent(source).strip()


def _script(*parts: str) -> str:
    return "\n\n".join(part.strip("\n") for part in parts if part) + "\n"


def _if_group(condition: str, body: str) -> str:
    return f"(if {condition}\n(\n{indent(body, 2)}\n))"


def _choice_branch(condition: str, yes: str, no: str) -> str:
    return (
        f"(if {condition}\n"
        f"(\n{indent(yes, 2)}\n)\n"
        f"(\n{indent(no, 2)}\n)\n)"
    )


def render_production(version: str) -> str:
    header = _literal(
        f"""
        ; $VER: Install-fatso {version} ({RELEASE_DATE})
        ; Commodore Installer script for the Fatso production package.

        (set @default-dest "")
        (set #action 0)
        (set #options 0)
        (set #monitor-choice 0)
        (set #remove-examples 0)
        (set #remove-docs 0)
        (set #disable-monitor 1)
{indent(documentation.defaults(), 8)}

        (welcome
          "Fatso is an AmigaDOS FAT/exFAT filesystem handler. This procedure can install "
          "or remove the handler and command-line tools. DOSDriver examples are "
          "optional because device names and unit numbers are specific to each system.")

        (complete 0)

        ; Novice mode performs the safe default: install only the handler and tools.
        (if (> @user-level 0)
          (set #action
            (askchoice
              (prompt "What would you like to do?")
              (help
                "Install or update copies the Fatso handler and tools to L: and C:. "
                "Remove deletes only files with Fatso's installed names. It does not "
                "remove or alter files on FAT/exFAT volumes.")
              (choices "Install or update Fatso" "Remove Fatso")
              (default 0)))
        )
        """
    )

    action_chooser = _literal(
        """
        (if (> @user-level 0)
        (
          (set #options
            (askoptions
              (prompt "Which optional extras should be installed?")
              (help
                "Most users should leave the DOSDriver examples off and use "
                "'fatso-mount scan mbr' for MBR disks. Static DOSDrivers contain example "
                "device and unit settings that must be checked before use. Documentation "
                "can be installed independently in a drawer you choose.")
              (choices
                "Raw/superfloppy examples in DEVS:DOSDrivers"
                "MBR examples in DEVS:DOSDrivers/MBR"
                "AmigaGuide documentation")
              (default 0)))
          (set #monitor-choice
            (askchoice
              (prompt "Configure automatic CompactFlash monitoring at startup?")
              (help
                "The default leaves S:User-Startup unchanged. MBR and RDB choices add "
                "or replace Fatso's managed FATSO-MONITOR block for "
                "compactflash.device unit 0. Do not combine this with a static CF0 "
                "DOSDriver for the same writable partition. Remove deletes Fatso's "
                "entire managed section from S:User-Startup.")
              (choices
                "Do not change S:User-Startup"
                "Monitor compactflash.device unit 0 as MBR"
                "Monitor compactflash.device unit 0 as RDB"
                "Remove Fatso's managed monitor entry")
              (default 0)))
        ))
        """
    )
    action_chooser = _script(
        action_chooser,
        _if_group(
            "(AND (> @user-level 0) (<> (BITAND #options 4) 0))",
            documentation.ask_destination(),
        ),
    ).rstrip()
    handler, formatter, mount, monitor = production.install_actions(
        combined_commands=False
    )
    install_body = _script(
        action_chooser,
        '(transcript "Installing the Fatso filesystem handler and command-line tools.")\n(complete 10)',
        handler,
        "(complete 35)",
        formatter,
        "(complete 55)",
        mount,
        "(complete 70)",
        monitor,
        "(complete 78)",
        startup.configure(),
        _if_group("(<> (BITAND #options 1) 0)", dosdrivers.install_raw()),
        "(complete 88)",
        _if_group("(<> (BITAND #options 2) 0)", dosdrivers.install_mbr()),
        _if_group(
            "(<> (BITAND #options 4) 0)",
            documentation.install((("Fatso Manual", True),)),
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Fatso installation is complete. Read Fatso Manual before configuring a "
              "static mount. For most MBR media, start with 'fatso-mount scan mbr'.")
            """
        ),
    ).rstrip()

    remove_chooser = _literal(
        """
        (if (> @user-level 0)
        (
          (set #remove-examples
            (askbool
              (prompt "Also remove Fatso's installed DOSDriver examples?")
              (help
                "Choose No if you edited or repurposed any of these files. Choosing "
                "Yes removes only FAT12, FAT16, FAT32, EXFAT, and the four named MBR "
                "examples; other DOSDrivers and subdrawer contents are untouched.")
              (default 0)))
          (set #remove-docs
            (askbool
              (prompt "Also remove installed Fatso documentation?")
              (help "Choose the drawer used when the manual was installed.")
              (default 0)))
          (set #disable-monitor
            (askbool
              (prompt "Remove Fatso's managed User-Startup monitor section?")
              (help
                "Recommended. This removes the complete FATSO-MONITOR section from "
                "S:User-Startup. It does not stop a monitor that is already running.")
              (default 1)))
        ))
        """
    )
    remove_chooser = _script(
        remove_chooser,
        _if_group(
            "(AND (> @user-level 0) #remove-docs)",
            documentation.ask_destination(removing=True),
        ),
    ).rstrip()
    handler_delete, format_delete, mount_delete, monitor_delete = (
        production.remove_actions()
    )
    remove_body = _script(
        remove_chooser,
        _literal(
            """
            (transcript
              "Removing the Fatso filesystem handler and command-line tools. Stop any running "
              "fatso-monitor process first with Status and Break <process> C.")
            (complete 5)
            """
        ),
        _if_group("#disable-monitor", startup.disable_form()),
        "(complete 10)",
        handler_delete,
        "(complete 35)",
        format_delete,
        "(complete 50)",
        mount_delete,
        "(complete 65)",
        monitor_delete,
        "(complete 75)",
        _if_group("#remove-examples", dosdrivers.remove(include_references=False)),
        _if_group(
            "#remove-docs", documentation.remove((("Fatso Manual", True),))
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Fatso removal is complete. Existing mounted volumes may remain active "
              "until reboot. No data on FAT/exFAT volumes was changed.")
            """
        ),
    ).rstrip()
    return _script(header, _choice_branch("(= #action 0)", install_body, remove_body))


def render_diagnostics(version: str) -> str:
    header = _literal(
        f"""
        ; $VER: Install-fatso-diag {version} ({RELEASE_DATE})
        ; Commodore Installer script for the separate Fatso diagnostic package.

        (set @default-dest "")
        (set #action 0)
        (set #install-proxy 0)
        (set #install-docs 0)
        (set #remove-proxy 0)
        (set #remove-docs 0)
{indent(documentation.defaults(), 8)}

        (welcome
          "This package contains Fatso diagnostic and regression-test commands. "
          "The normal installation copies only commands to C:. The test-only block "
          "device and its mount entry require a separate explicit choice.")

        (complete 0)

        ; Novice mode performs the safe default: install only diagnostic commands.
        (if (> @user-level 0)
          (set #action
            (askchoice
              (prompt "What would you like to do?")
              (help
                "Install or update copies the diagnostic commands to C:. Remove deletes "
                "only the installed diagnostic files. The production Fatso handler and "
                "tools are managed by the production package's Installer script.")
              (choices "Install or update Fatso diagnostics" "Remove Fatso diagnostics")
              (default 0)))
        )
        """
    )
    install_body = _script(
        _literal(
            """
            (if (> @user-level 0)
              (set #install-proxy
                (askbool
                  (prompt "Install the experimental fatso-test.device proxy too?")
                  (help
                    "This is test infrastructure, not a production storage driver. If "
                    "selected, fatso-test.device is copied to DEVS: and NSDTEST is copied "
                    "to DEVS:DOSDrivers/Experimental. The subdrawer prevents automatic "
                    "mounting; use it only with controlled disposable test media.")
                  (default 0)))
              (set #install-docs
                (askbool
                  (prompt "Install the Fatso diagnostic manual?")
                  (help "Copies Fatso Diag. Manual to a documentation drawer you choose.")
                  (default 0)))
            )

            (transcript "Installing Fatso diagnostic commands.")
            (complete 10)
            """
        ),
        _if_group(
            "(AND (> @user-level 0) #install-docs)",
            documentation.ask_destination(),
        ),
        diagnostics.install(),
        "(complete 75)",
        _if_group("#install-proxy", test_device.install()),
        _if_group(
            "#install-docs",
            documentation.install((("Fatso Diag. Manual", True),))
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Fatso diagnostics are installed. Start with 'fatso-check <volume:>'. "
              "The production handler must be installed separately.")
            """
        ),
    ).rstrip()
    remove_body = _script(
        _literal(
            """
            (if (> @user-level 0)
              (set #remove-proxy
                (askbool
                  (prompt "Also remove fatso-test.device and the NSDTEST entry?")
                  (help
                    "Choose No if another test setup uses these files or if you edited "
                    "the NSDTEST entry. Choosing Yes does not remove the Experimental "
                    "drawer or any other files inside it.")
                  (default 1)))
              (set #remove-docs
                (askbool
                  (prompt "Also remove the installed diagnostic manual?")
                  (help "Choose the drawer used when Fatso Diag. Manual was installed.")
                  (default 0)))
            )

            (transcript "Removing Fatso diagnostic commands.")
            (complete 10)
            """
        ),
        _if_group(
            "(AND (> @user-level 0) #remove-docs)",
            documentation.ask_destination(removing=True),
        ),
        diagnostics.remove(),
        "(complete 75)",
        _if_group("#remove-proxy", test_device.remove()),
        _if_group(
            "#remove-docs",
            documentation.remove((("Fatso Diag. Manual", True),))
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Fatso diagnostic removal is complete. The production Fatso installation "
              "was not changed.")
            """
        ),
    ).rstrip()
    return _script(header, _choice_branch("(= #action 0)", install_body, remove_body))


def render_complete(version: str) -> str:
    pcmcia_probe = run(
        command="Tools/HasPCMCIA QUIET",
        prompt="Checking whether this Amiga has a PCMCIA slot.",
        help=(
            "Runs HasPCMCIA from the distribution media. A detected PCMCIA slot ",
            "selects compactflash.device by default and installs the probe with it.",
        ),
    )
    header = _script(
        _literal(
            f"""
            ; $VER: Install-fatso-complete {version} ({RELEASE_DATE})
            ; Commodore Installer script for the combined Fatso distribution ADF.

            (set @default-dest "")
            (set #action 0)
            (set #components 1)
            (set #cfd-cpu 0)
            (set #examples 0)
            (set #monitor-choice 0)
            (set #remove-components 1)
            (set #disable-monitor 1)
{indent(documentation.defaults(), 12)}

            (welcome
              "This disk contains the Fatso filesystem handler, its diagnostic commands, optional "
              "test infrastructure, and the third-party compactflash.device 1.44. "
              "Safe defaults install production Fatso without changing startup. On PCMCIA "
              "systems the CompactFlash driver and helper are also selected automatically.")

            (complete 0)
            """
        ),
        f"(set #pcmcia-result\n{indent(pcmcia_probe, 2)})",
        _literal(
            """
            (if (= #pcmcia-result 0)
              (set #components 17)
              (set #components 1))

            (if (> @user-level 0)
              (set #action
                (askchoice
                  (prompt "What would you like to do?")
                  (help
                    "Install or update lets you select production, diagnostic, and optional "
                    "components. Remove deletes selected Fatso-owned files. The third-party "
                    "compactflash.device is never removed automatically.")
                  (choices "Install or update components" "Remove Fatso components")
                  (default 0)))
            )
            """
        ),
    ).rstrip()

    component_chooser = _literal(
        """
        (if (> @user-level 0)
          (set #components
            (askoptions
              (prompt "Which components should be installed or updated?")
              (help
                "The Fatso filesystem handler is selected by default; diagnostics, test infrastructure, "
                "and documentation are optional. compactflash.device 1.44 is also selected "
                "when this Amiga has a PCMCIA slot. Its CPU tier is chosen on the next page; "
                "HasPCMCIA is installed automatically with it on detected PCMCIA systems.")
              (choices
                "Fatso filesystem handler and tools"
                "Fatso diagnostic commands"
                "Fatso AmigaGuide documentation"
                "Experimental fatso-test.device and NSDTEST"
                "Third-party compactflash.device (V1.44)")
              (default #components)))
        )

        (if (<> (BITAND #components 16) 0)
          (if (> @user-level 0)
            (set #cfd-cpu
              (askchoice
                (prompt "Which compactflash.device CPU tier should be installed?")
                (help
                  "The 68000 build runs on stock A600 systems and all later 68k CPUs. It's a safe choice. "
                  "The 68020+ build is optimized for stock A1200 and accelerated "
                  "A600's. Both are the full debug-capable 1.44 build; serial output "
                  "is enabled only when the DOSDriver uses Flags=8.")
                (choices
                  "68000-compatible (Stock A600)"
                  "68020+ optimized (A1200 and accelerated A600)")
                (default 0)))
          )
        )
        """
    )
    component_chooser = _script(
        component_chooser,
        _if_group(
            "(AND (> @user-level 0) (<> (BITAND #components 4) 0))",
            documentation.ask_destination(),
        ),
    ).rstrip()
    production_options = _literal(
        """
        (if (> @user-level 0)
        (
          (set #examples
            (askoptions
              (prompt "Which optional DOSDriver examples should be installed?")
              (help
                "Most users should leave these choices off. Static DOSDrivers must be "
                "checked for the target device and unit before use. Subdrawer entries "
                "are not mounted automatically.")
              (choices
                "Raw/superfloppy examples in DEVS:DOSDrivers"
                "Fixed-offset MBR examples in DEVS:DOSDrivers/MBR"
                "Reference configurations in DEVS:DOSDrivers/Examples")
              (default 0)))
          (if (<> (BITAND #components 16) 0)
            (set #monitor-choice
              (askchoice
                (prompt "Configure automatic CompactFlash monitoring at startup?")
                (help
                  "The default leaves S:User-Startup unchanged. MBR and RDB choices add "
                  "or replace Fatso's managed FATSO-MONITOR block for "
                  "compactflash.device unit 0. Do not also enable a static CF0 entry for "
                  "the same writable partition. Remove deletes Fatso's entire managed section.")
                (choices
                  "Do not change S:User-Startup"
                  "Monitor compactflash.device unit 0 as MBR"
                  "Monitor compactflash.device unit 0 as RDB"
                  "Remove Fatso's managed monitor entry")
                (default 0)))
          )
        ))
        """
    )
    production_install = _script(
        production_options,
        '(transcript "Installing the Fatso filesystem handler and tools.")\n(complete 10)',
        production.install(combined_commands=True),
        startup.configure(),
        _if_group("(<> (BITAND #examples 1) 0)", dosdrivers.install_raw()),
        _if_group("(<> (BITAND #examples 2) 0)", dosdrivers.install_mbr()),
        _if_group("(<> (BITAND #examples 4) 0)", dosdrivers.install_references()),
    ).rstrip()
    install_body = _script(
        component_chooser,
        _if_group("(<> (BITAND #components 1) 0)", production_install),
        _if_group(
            "(<> (BITAND #components 2) 0)",
            "(complete 45)\n" + diagnostics.install(),
        ),
        _if_group(
            "(<> (BITAND #components 16) 0)",
            "(complete 65)\n" + cfd.install(),
        ),
        _if_group(
            "(AND (<> (BITAND #components 16) 0) (= #pcmcia-result 0))",
            "(complete 70)\n" + haspcmcia.install(),
        ),
        _if_group(
            "(<> (BITAND #components 8) 0)",
            "(complete 75)\n" + test_device.install(),
        ),
        _if_group(
            "(<> (BITAND #components 4) 0)",
            documentation.install(
                (("Fatso Manual", True), ("Fatso Diag. Manual", True))
            ),
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Selected components are installed. Startup changes apply after reboot. "
              "Read Fatso Manual and Fatso Diag. Manual before configuring media or tests.")
            """
        ),
    ).rstrip()

    remove_chooser = _literal(
        """
        (if (> @user-level 0)
        (
          (set #remove-components
            (askoptions
              (prompt "Which Fatso components should be removed?")
              (help
                "Filesystem handler and tools are selected by default. Diagnostics, test infrastructure, "
                "and examples are separate. compactflash.device and its HasPCMCIA helper "
                "are always left installed.")
              (choices
                "Fatso filesystem handler and tools"
                "Fatso diagnostic commands"
                "Experimental fatso-test.device and NSDTEST"
                "Known Fatso DOSDriver example files"
                "Installed AmigaGuide documentation")
              (default 1)))
          (set #disable-monitor
            (askbool
              (prompt "Remove Fatso's managed User-Startup monitor section?")
              (help
                "Recommended. This removes the complete FATSO-MONITOR section from "
                "S:User-Startup. It does not stop a running monitor.")
              (default 1)))
        ))

        (transcript
          "Removing selected Fatso components. Stop running fatso-monitor processes "
          "first with Status and Break <process> C.")
        (complete 5)
        """
    )
    remove_chooser = _script(
        remove_chooser,
        _if_group(
            "(AND (> @user-level 0) (<> (BITAND #remove-components 16) 0))",
            documentation.ask_destination(removing=True),
        ),
    ).rstrip()
    remove_body = _script(
        remove_chooser,
        _if_group("#disable-monitor", startup.disable_form()),
        _if_group("(<> (BITAND #remove-components 1) 0)", production.remove()),
        "(complete 40)",
        _if_group("(<> (BITAND #remove-components 2) 0)", diagnostics.remove()),
        "(complete 65)",
        _if_group("(<> (BITAND #remove-components 4) 0)", test_device.remove()),
        _if_group(
            "(<> (BITAND #remove-components 8) 0)",
            dosdrivers.remove(include_references=True),
        ),
        _if_group(
            "(<> (BITAND #remove-components 16) 0)",
            documentation.remove(
                (("Fatso Manual", True), ("Fatso Diag. Manual", True))
            ),
        ),
        _literal(
            """
            (complete 100)
            (exit
              "Selected Fatso components were removed. DEVS:compactflash.device and "
              "C:HasPCMCIA were left installed for independent use.")
            """
        ),
    ).rstrip()
    return _script(header, _choice_branch("(= #action 0)", install_body, remove_body))


def render_all(version: str) -> dict[str, str]:
    """Render all outputs in stable filename order."""
    renderers = (render_production, render_diagnostics, render_complete)
    return {
        filename: renderer(version)
        for filename, renderer in zip(OUTPUT_FILENAMES, renderers, strict=True)
    }
