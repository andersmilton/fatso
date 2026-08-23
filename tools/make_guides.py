#!/usr/bin/env python3
"""Render and validate the Fatso AmigaGuide manuals."""

import argparse
import os
import re
import sys
from pathlib import Path


REPO_ROOT = Path(__file__).resolve().parent.parent
SOURCE_ROOT = REPO_ROOT / "guide" / "src"
DEFAULT_OUTPUT_DIR = REPO_ROOT / "guide" / "generated"
TARGETS = {
    "fatso.guide": SOURCE_ROOT / "fatso.guide.in",
    "fatso-diag.guide": SOURCE_ROOT / "fatso-diag.guide.in",
}

INCLUDE_RE = re.compile(r"^\{\{include ([A-Za-z0-9_./-]+)\}\}$")
NODE_RE = re.compile(r'^\s*@NODE\s+(?:"([^"]+)"|([^\s]+))', re.IGNORECASE)
ENDNODE_RE = re.compile(r"^\s*@ENDNODE(?:\s|$)", re.IGNORECASE)
LINK_RE = re.compile(
    r'\bLINK\s+(?:"([^"]+)"|\'([^\']+)\'|([^\s}]+))', re.IGNORECASE
)
NAV_RE = re.compile(
    r'^\s*@(INDEX|NEXT|PREV|TOC)\s+(?:"([^"]+)"|([^\s]+))', re.IGNORECASE
)
NODE_IDENTIFIER_RE = re.compile(r"^[A-Za-z_][A-Za-z0-9_.+-]*$")


class GuideError(Exception):
    """A source expansion or AmigaGuide validation error."""


def _read_utf8(path):
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as error:
        raise GuideError("cannot read {}: {}".format(path, error)) from error
    return text.replace("\r\n", "\n").replace("\r", "\n")


def _inside_source_root(path):
    try:
        return os.path.commonpath((str(SOURCE_ROOT), str(path))) == str(SOURCE_ROOT)
    except ValueError:
        return False


def expand_source(path, stack=()):
    path = path.resolve()
    if not _inside_source_root(path):
        raise GuideError("include escapes guide source directory: {}".format(path))
    if path in stack:
        chain = " -> ".join(item.name for item in stack + (path,))
        raise GuideError("include cycle: {}".format(chain))

    output = []
    for line_number, line in enumerate(_read_utf8(path).splitlines(keepends=True), 1):
        marker = line[:-1] if line.endswith("\n") else line
        match = INCLUDE_RE.fullmatch(marker)
        if match:
            include_path = (SOURCE_ROOT / match.group(1)).resolve()
            try:
                output.append(expand_source(include_path, stack + (path,)))
            except GuideError as error:
                raise GuideError("{}:{}: {}".format(path, line_number, error)) from error
        else:
            if "{{include" in line:
                raise GuideError(
                    "{}:{}: malformed include directive".format(path, line_number)
                )
            output.append(line)
    return "".join(output)


def _is_static_internal_link(target, quoted, node_names):
    folded = target.casefold()
    if folded in node_names:
        return True
    if quoted:
        return False
    if not NODE_IDENTIFIER_RE.fullmatch(target):
        return False
    if target.lower().endswith((".guide", ".html", ".htm")):
        return False
    return True


def validate_guide(name, text):
    errors = []
    nodes = {}
    open_node = None
    links = []
    navigation = []

    for line_number, line in enumerate(text.splitlines(), 1):
        node_match = NODE_RE.match(line)
        if node_match:
            node_name = node_match.group(1) or node_match.group(2)
            folded = node_name.casefold()
            if open_node is not None:
                errors.append(
                    "line {}: @NODE {} starts before @NODE {} is closed".format(
                        line_number, node_name, open_node[0]
                    )
                )
            if folded in nodes:
                errors.append(
                    "line {}: duplicate node {} (first defined on line {})".format(
                        line_number, node_name, nodes[folded][1]
                    )
                )
            else:
                nodes[folded] = (node_name, line_number)
            open_node = (node_name, line_number)
            continue

        if ENDNODE_RE.match(line):
            if open_node is None:
                errors.append("line {}: @ENDNODE has no matching @NODE".format(line_number))
            else:
                open_node = None
            continue

        for match in LINK_RE.finditer(line):
            quoted_target = match.group(1) or match.group(2)
            target = quoted_target or match.group(3)
            links.append((target, quoted_target is not None, line_number))

        nav_match = NAV_RE.match(line)
        if nav_match:
            target = nav_match.group(2) or nav_match.group(3)
            navigation.append((nav_match.group(1).upper(), target, line_number))

    if open_node is not None:
        errors.append(
            "line {}: @NODE {} has no matching @ENDNODE".format(
                open_node[1], open_node[0]
            )
        )
    if "main" not in nodes:
        errors.append("required MAIN node is missing")

    for target, quoted, line_number in links:
        if _is_static_internal_link(target, quoted, nodes) and target.casefold() not in nodes:
            errors.append(
                "line {}: internal LINK target {} is not a node".format(
                    line_number, target
                )
            )

    for directive, target, line_number in navigation:
        if _is_static_internal_link(target, False, nodes) and target.casefold() not in nodes:
            errors.append(
                "line {}: @{} target {} is not a node".format(
                    line_number, directive, target
                )
            )

    if errors:
        raise GuideError("{}:\n  {}".format(name, "\n  ".join(errors)))

    try:
        encoded = text.encode("latin-1")
    except UnicodeEncodeError as error:
        raise GuideError(
            "{} contains text that cannot be encoded as Latin-1: {}".format(name, error)
        ) from error

    return encoded, len(nodes), len(links)


def render_target(target):
    text = expand_source(TARGETS[target])
    if not text.endswith("\n"):
        text += "\n"
    return validate_guide(target, text)


def parse_args(argv):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "output_directory",
        nargs="?",
        help="output directory (default: guide/generated)",
    )
    parser.add_argument(
        "-o",
        "--output-dir",
        dest="named_output_directory",
        help="output directory; an alternative to the positional argument",
    )
    parser.add_argument(
        "--target",
        choices=tuple(TARGETS),
        help="render only one manual (default: render both)",
    )
    parser.add_argument(
        "--validate-only",
        action="store_true",
        help="render and validate in memory without writing output files",
    )
    args = parser.parse_args(argv)
    if args.output_directory and args.named_output_directory:
        parser.error("output directory may be given either positionally or with --output-dir")
    return args


def main(argv=None):
    args = parse_args(argv)
    selected = (args.target,) if args.target else tuple(TARGETS)
    rendered = {}

    try:
        for target in selected:
            encoded, node_count, link_count = render_target(target)
            rendered[target] = encoded
            print(
                "validated {} ({} nodes, {} internal link expressions)".format(
                    target, node_count, link_count
                )
            )
    except GuideError as error:
        print("make_guides.py: {}".format(error), file=sys.stderr)
        return 1

    if args.validate_only:
        return 0

    requested_output = args.named_output_directory or args.output_directory
    output_dir = Path(requested_output) if requested_output else DEFAULT_OUTPUT_DIR
    try:
        output_dir.mkdir(parents=True, exist_ok=True)
        for target in selected:
            destination = output_dir / target
            temporary = output_dir / ("." + target + ".tmp")
            temporary.write_bytes(rendered[target])
            os.replace(str(temporary), str(destination))
            print("wrote {}".format(destination))
    except OSError as error:
        print("make_guides.py: cannot write output: {}".format(error), file=sys.stderr)
        return 1

    return 0


if __name__ == "__main__":
    sys.exit(main())
