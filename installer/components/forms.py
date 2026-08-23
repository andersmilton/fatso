"""Small deterministic renderer for the Installer forms shared by components."""

from __future__ import annotations

from collections.abc import Iterable, Sequence


Clause = tuple[str, Sequence[str], bool]


def indent(text: str, spaces: int = 2) -> str:
    prefix = " " * spaces
    return "\n".join(prefix + line if line else line for line in text.splitlines())


def join_forms(forms: Iterable[str]) -> str:
    return "\n".join(form for form in forms if form)


def quoted(value: str) -> str:
    if '"' in value or "\n" in value:
        raise ValueError(f"Installer string must be a single quote-free line: {value!r}")
    return f'"{value}"'


def text(name: str, *parts: str) -> Clause:
    if not parts:
        raise ValueError(f"{name} requires text")
    return name, parts, True


def words(name: str, *values: str) -> Clause:
    return name, values, False


def flag(name: str) -> Clause:
    return name, (), False


def render_clause(clause: Clause) -> str:
    name, values, quote_values = clause
    rendered = [quoted(value) if quote_values else value for value in values]
    if not rendered:
        return f"({name})"
    if not quote_values or len(rendered) == 1:
        return f"({name} {' '.join(rendered)})"
    body = "\n".join(indent(value, 2) for value in rendered)
    return f"({name}\n{body})"


def action(name: str, arguments: Sequence[str], clauses: Sequence[Clause]) -> str:
    first_line = "(" + " ".join((name, *arguments))
    body = "\n".join(indent(render_clause(clause), 2) for clause in clauses)
    return f"{first_line}\n{body})" if body else f"{first_line})"


def copyfiles(
    *,
    prompt: str,
    help: Sequence[str],
    source: str,
    dest: str,
    clauses: Sequence[Clause] = (),
) -> str:
    return action(
        "copyfiles",
        (),
        (
            text("prompt", prompt),
            text("help", *help),
            text("source", source),
            text("dest", dest),
            *clauses,
        ),
    )


def copylib(
    *, prompt: str, help: Sequence[str], source: str, dest: str
) -> str:
    return action(
        "copylib",
        (),
        (
            text("prompt", prompt),
            text("help", *help),
            text("source", source),
            text("dest", dest),
            words("optional", quoted("force"), quoted("askuser")),
        ),
    )


def delete_if_exists(
    path: str,
    *,
    prompt: str,
    help: Sequence[str],
    infos: bool = False,
    confirm: bool = False,
) -> str:
    clauses: list[Clause] = [text("prompt", prompt), text("help", *help)]
    if infos:
        clauses.append(flag("infos"))
    clauses.append(words("optional", quoted("force"), quoted("askuser")))
    if confirm:
        clauses.append(words("confirm", "2"))
    delete_form = action("delete", (quoted(path),), clauses)
    return f'(if (exists {quoted(path)})\n{indent(delete_form, 2)}\n)'


def run(*, command: str, prompt: str, help: Sequence[str]) -> str:
    """Render a run expression with clauses required by Installer 43.3."""
    return action(
        "run",
        (quoted(command),),
        (text("prompt", prompt), text("help", *help), flag("safe")),
    )


FORCE_ASK = (words("optional", quoted("force"), quoted("askuser")),)
