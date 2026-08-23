"""Structural validation for generated Commodore Installer scripts."""

from __future__ import annotations

from collections.abc import Iterator
from dataclasses import dataclass


EXPECTED_FILENAMES = (
    "Install-fatso",
    "Install-fatso-diag",
    "Install-fatso-complete",
)


@dataclass(frozen=True)
class Token:
    kind: str
    value: str
    line: int


@dataclass(frozen=True)
class Atom:
    value: str
    line: int


SExpression = Atom | list["SExpression"]


def _tokens(source: str) -> Iterator[Token]:
    index = 0
    line = 1
    length = len(source)
    while index < length:
        char = source[index]
        if char in " \t\r":
            index += 1
            continue
        if char == "\n":
            line += 1
            index += 1
            continue
        if char == ";":
            newline = source.find("\n", index)
            index = length if newline < 0 else newline
            continue
        if char == "(":
            yield Token("left", char, line)
            index += 1
            continue
        if char == ")":
            yield Token("right", char, line)
            index += 1
            continue
        if char == '"':
            start_line = line
            index += 1
            value: list[str] = []
            while index < length and source[index] != '"':
                if source[index] == "\n":
                    raise ValueError(f"line {start_line}: unterminated string")
                if source[index] == "\\" and index + 1 < length:
                    value.extend((source[index], source[index + 1]))
                    index += 2
                else:
                    value.append(source[index])
                    index += 1
            if index >= length:
                raise ValueError(f"line {start_line}: unterminated string")
            index += 1
            yield Token("string", "".join(value), start_line)
            continue
        start = index
        while index < length and source[index] not in " \t\r\n();":
            index += 1
        if start == index:
            raise ValueError(f"line {line}: unexpected character {source[index]!r}")
        yield Token("atom", source[start:index], line)


def parse(source: str) -> list[SExpression]:
    """Parse enough Installer syntax to validate form structure and parentheses."""
    roots: list[SExpression] = []
    stack: list[list[SExpression]] = []
    opening_lines: list[int] = []
    for token in _tokens(source):
        if token.kind == "left":
            form: list[SExpression] = []
            if stack:
                stack[-1].append(form)
            else:
                roots.append(form)
            stack.append(form)
            opening_lines.append(token.line)
        elif token.kind == "right":
            if not stack:
                raise ValueError(f"line {token.line}: unmatched closing parenthesis")
            _ = stack.pop()
            _ = opening_lines.pop()
        else:
            atom = Atom(token.value, token.line)
            if not stack:
                raise ValueError(f"line {token.line}: token outside a form: {token.value}")
            stack[-1].append(atom)
    if stack:
        raise ValueError(
            f"line {opening_lines[-1]}: unclosed parenthesis ({len(stack)} form(s) open)"
        )
    return roots


def _walk(expression: SExpression) -> Iterator[list[SExpression]]:
    if isinstance(expression, Atom):
        return
    yield expression
    for child in expression:
        yield from _walk(child)


def _head(form: list[SExpression]) -> Atom | None:
    return form[0] if form and isinstance(form[0], Atom) else None


def validate_script(filename: str, source: str) -> None:
    if not source.endswith("\n"):
        raise ValueError(f"{filename}: generated script must end with one newline")
    roots = parse(source)
    for root in roots:
        for form in _walk(root):
            head = _head(form)
            if head is None:
                continue
            statement = head.value.lower()
            clauses = {
                child_head.value.lower()
                for child in form[1:]
                if isinstance(child, list) and (child_head := _head(child)) is not None
            }
            if statement in {"delete", "makedir", "run"}:
                missing = {"prompt", "help"} - clauses
                if missing:
                    missing_text = " and ".join(sorted(missing))
                    raise ValueError(
                        f"{filename}:{head.line}: {head.value} lacks {missing_text} clause(s)"
                    )
            elif statement == "askdir":
                invalid = clauses - {"prompt", "help", "default", "newpath", "disk"}
                if invalid:
                    invalid_text = ", ".join(sorted(invalid))
                    raise ValueError(
                        f"{filename}:{head.line}: askdir has unsupported clause(s): {invalid_text}"
                    )
            if statement in {"copyfiles", "delete"} and "confirm" in clauses:
                raise ValueError(
                    f"{filename}:{head.line}: {statement} must not require redundant per-file confirmation"
                )


def validate_all(scripts: dict[str, str]) -> None:
    if tuple(scripts) != EXPECTED_FILENAMES:
        raise ValueError(
            f"generated filenames must be exactly {EXPECTED_FILENAMES!r}, got {tuple(scripts)!r}"
        )
    for filename, source in scripts.items():
        validate_script(filename, source)
        if '(getassign "HELP" "a")' not in source:
            raise ValueError(f"{filename} must probe HELP with getassign")
        if '(exists "HELP:")' in source:
            raise ValueError(f"{filename} must not probe HELP with exists")

    complete = scripts["Install-fatso-complete"]
    required_complete_fragments = (
        '(run "Tools/HasPCMCIA QUIET"',
        "(set #components 17)",
        "(set #components 1)",
        "(default #components)",
        "(set #cfd-cpu 0)",
        '(prompt "Which compactflash.device CPU tier should be installed?")',
        "(if (<> (BITAND #components 16) 0)\n        (set #monitor-choice",
        '"68000-compatible (A600 and all later 68k CPUs)"',
        '"68020+ optimized (A1200 and accelerators)"',
        '"Fatso AmigaGuide documentation"',
        '"Experimental fatso-test.device and NSDTEST"',
        '"Third-party compactflash.device (V1.44)"',
        "(AND (<> (BITAND #components 16) 0) (= #pcmcia-result 0))",
        "(command)",
    )
    for fragment in required_complete_fragments:
        if fragment not in complete:
            raise ValueError(f"Install-fatso-complete lacks required fragment: {fragment}")
    if complete.index('(run "Tools/HasPCMCIA QUIET"') > complete.index(
        '(prompt "Which components should be installed or updated?")'
    ):
        raise ValueError("HasPCMCIA detection must precede component selection")
    forbidden_complete_fragments = (
        "#cfd-options",
        '"Install the HasPCMCIA command in C:"',
        '"; Fatso monitor disabled"',
        '(command "")',
    )
    for fragment in forbidden_complete_fragments:
        if fragment in complete:
            raise ValueError(f"Install-fatso-complete contains obsolete fragment: {fragment}")
