"""Optional AmigaGuide documentation installation and removal forms."""

from __future__ import annotations

from collections.abc import Sequence

from .forms import indent, join_forms, quoted


def defaults() -> str:
    return """(set #docs-dest \"SYS:Documentation/Fatso\")
(if (<> (getassign "HELP" "a") "")
  (set #docs-dest "HELP:Fatso"))"""


def ask_destination(*, removing: bool = False) -> str:
    prompt = (
        "Where should the Fatso documentation be removed from?"
        if removing
        else "Where should the Fatso documentation be installed?"
    )
    return f"""(set #docs-dest
  (askdir
    (prompt \"{prompt}\")
    (help
      \"HELP: is the usual AmigaGuide search location when that assign exists. \"
      \"SYS:Documentation/Fatso is used as the fallback. You may choose another drawer. \"
      \"Workbench 2.0 requires a separate AmigaGuide viewer; MultiView is not included.\")
    (default #docs-dest)
    (newpath)))"""


def _copy(source: str, *, infos: bool) -> str:
    clauses = "\n    (infos)\n    (noposition)" if infos else ""
    return f"""(copyfiles
  (prompt \"Installing {source}.\")
  (help \"Copies the selected AmigaGuide manual to the documentation drawer.\")
  (source {quoted(source)})
  (dest #docs-dest){clauses}
  (optional \"force\" \"askuser\"))"""


def _prepare_destination() -> str:
    makedir = """(makedir #docs-dest
  (prompt \"Creating the documentation drawer.\")
  (help \"Creates the selected drawer and any missing parent drawers.\")
  (infos))"""
    return f"(if (NOT (exists #docs-dest))\n{indent(makedir, 2)}\n)"


def install(manuals: Sequence[tuple[str, bool]]) -> str:
    return join_forms(
        (_prepare_destination(), *(_copy(source, infos=infos) for source, infos in manuals))
    )


def _delete(filename: str, *, infos: bool) -> str:
    path = f"(tackon #docs-dest {quoted(filename)})"
    infos_clause = "\n    (infos)" if infos else ""
    delete = f"""(delete {path}
  (prompt \"Removing {filename} from the documentation drawer.\")
  (help \"Removes only this installed Fatso manual and its matching icon, if present.\"){infos_clause}
  (optional \"force\" \"askuser\"))"""
    return f"(if (exists {path})\n{indent(delete, 2)}\n)"


def remove(manuals: Sequence[tuple[str, bool]]) -> str:
    return join_forms(_delete(filename, infos=infos) for filename, infos in manuals)
