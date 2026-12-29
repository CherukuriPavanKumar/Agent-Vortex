"""
Files the agent generates (PDF, Excel) and how clients refer to them.

A file is identified by its kind and bare filename, never by a path, so
clients can only reach the two output folders.
"""

import re
from pathlib import Path

from tools.generate_excel import EXCEL_OUTPUT_DIR
from tools.generate_pdf import PDF_OUTPUT_DIR

# kind -> (folder, extension, media type)
FILE_KINDS: dict[str, tuple[Path, str, str]] = {
    "pdf": (PDF_OUTPUT_DIR, ".pdf", "application/pdf"),
    "excel": (
        EXCEL_OUTPUT_DIR,
        ".xlsx",
        "application/vnd.openxmlformats-officedocument.spreadsheetml.sheet",
    ),
}

_TOOL_KINDS = {"generate_pdf": "pdf", "generate_excel": "excel"}
_LOCATION = re.compile(r"^Location: (.+)$", re.MULTILINE)


def generated_file(tool_name: str, output: str) -> dict | None:
    """{"kind", "name"} of the file a successful tool call produced."""
    kind = _TOOL_KINDS.get(tool_name)
    if not kind or not output.startswith("Successfully generated"):
        return None
    match = _LOCATION.search(output)
    return {"kind": kind, "name": Path(match.group(1).strip()).name} if match else None


def resolve_generated_file(kind: str, name: str) -> tuple[Path, str] | None:
    """(path, media type) of an existing generated file, or None."""
    if kind not in FILE_KINDS:
        return None
    folder, extension, media_type = FILE_KINDS[kind]
    if Path(name).name != name or not name.lower().endswith(extension):
        return None
    root = folder.resolve()
    path = (root / name).resolve()  # also resolves symlinks out of the folder
    if path.parent != root or not path.is_file():
        return None
    return path, media_type
