"""Deterministically render the Markdown source blocks into the existing HTML shell.

The source-block extractor preserves Markdown text verbatim. This helper only
converts that text into equivalent semantic HTML for the DOCX engine; it does
not rewrite, add, or remove source text.
"""
from __future__ import annotations

import html
import json
import re
from pathlib import Path

REQUEST_DIR = Path(r"D:/esp doc/sample_project/output/bfe3e599-faf7-419c-b312-2133ed5c9646")
BLOCKS_PATH = REQUEST_DIR / "sources" / "source_blocks.json"
TEMPLATE_PATH = REQUEST_DIR / "stage2" / "typeset-优化清单与项目总结.html"
OUT_PATH = REQUEST_DIR / "stage2" / "formatted-优化清单与项目总结.html"

TABLE_SEP = re.compile(r"^\s*\|?\s*:?-{3,}:?\s*(\|\s*:?-{3,}:?\s*)+\|?\s*$")


def inline_markdown(text: str) -> str:
    """Convert the inline Markdown subset used by the source document."""
    text = html.escape(text, quote=False)
    tokens: list[str] = []

    def hold(fragment: str) -> str:
        tokens.append(fragment)
        return f"\x00TOKEN{len(tokens) - 1}\x00"

    text = re.sub(
        r"`([^`\n]+)`",
        lambda m: hold(f"<code>{m.group(1)}</code>"),
        text,
    )
    text = re.sub(
        r"\[([^\]]+)\]\((https?://[^)]+)\)",
        lambda m: hold(f'<a href="{html.escape(m.group(2), quote=True)}">{m.group(1)}</a>'),
        text,
    )
    text = re.sub(r"\*\*([^*\n]+)\*\*", r"<strong>\1</strong>", text)
    text = re.sub(r"(?<![\w*])\*([^*\n]+)\*(?![\w*])", r"<em>\1</em>", text)

    for index, fragment in enumerate(tokens):
        text = text.replace(f"\x00TOKEN{index}\x00", fragment)
    return text


def split_table_row(line: str) -> list[str]:
    line = line.strip()
    if line.startswith("|"):
        line = line[1:]
    if line.endswith("|"):
        line = line[:-1]
    return [cell.strip() for cell in re.split(r"(?<!\\)\|", line)]


def render_table(lines: list[str]) -> str:
    headers = split_table_row(lines[0])
    rows = [split_table_row(line) for line in lines[2:]]
    out = ["<table>", "<thead>", "<tr>"]
    out.extend(f"<th>{inline_markdown(cell)}</th>" for cell in headers)
    out.extend(["</tr>", "</thead>", "<tbody>"])
    for row in rows:
        if len(row) < len(headers):
            row += [""] * (len(headers) - len(row))
        elif len(row) > len(headers):
            row = row[: len(headers) - 1] + [" | ".join(row[len(headers) - 1 :])]
        out.append("<tr>")
        out.extend(f"<td>{inline_markdown(cell)}</td>" for cell in row)
        out.append("</tr>")
    out.extend(["</tbody>", "</table>"])
    return "\n".join(out)


def render_list(lines: list[str]) -> str:
    ordered = all(re.match(r"^\s*\d+\.\s+", line) for line in lines)
    tag = "ol" if ordered else "ul"
    pattern = r"^\s*\d+\.\s+(.*)$" if ordered else r"^\s*-\s+(.*)$"
    items = []
    for line in lines:
        match = re.match(pattern, line)
        if match:
            items.append(f"<li>{inline_markdown(match.group(1).strip())}</li>")
        elif items:
            items[-1] = items[-1][:-5] + " " + inline_markdown(line.strip()) + "</li>"
    return f"<{tag}>\n" + "\n".join(items) + f"\n</{tag}>"


def render_blockquote(lines: list[str]) -> str:
    paragraphs = []
    for line in lines:
        clean = re.sub(r"^\s*>\s?", "", line).rstrip()
        clean = re.sub(r"\s{2,}$", "", clean)
        if clean:
            paragraphs.append(f"<p>{inline_markdown(clean)}</p>")
    return "<blockquote>\n" + "\n".join(paragraphs) + "\n</blockquote>"


def render_paragraph(text: str) -> str:
    stripped = text.strip()
    if stripped == "---":
        return "<hr>"

    lines = [line for line in text.splitlines() if line.strip()]
    if lines and lines[0].lstrip().startswith("|") and len(lines) >= 2 and TABLE_SEP.match(lines[1]):
        return render_table(lines)
    if lines and all(re.match(r"^\s*-\s+", line) for line in lines):
        return render_list(lines)
    if lines and all(re.match(r"^\s*\d+\.\s+", line) for line in lines):
        return render_list(lines)
    if lines and all(re.match(r"^\s*>", line) for line in lines):
        return render_blockquote(lines)

    normalized = text.replace("  \n", "\n\n")
    paragraphs = [p.strip() for p in re.split(r"\n\s*\n", normalized) if p.strip()]
    if not paragraphs:
        return ""
    if len(paragraphs) == 1:
        paragraphs = [re.sub(r"\s*\n\s*", " ", paragraphs[0])]
    return "\n".join(f"<p>{inline_markdown(paragraph)}</p>" for paragraph in paragraphs)


def main() -> None:
    blocks = json.loads(BLOCKS_PATH.read_text(encoding="utf-8"))
    rendered = []
    for block in blocks:
        if block["type"] == "heading":
            level = int(block["level"])
            if level <= 2:
                rendered.append(f"<h{level}>{inline_markdown(block['text'].strip())}</h{level}>")
            else:
                rendered.append(
                    f'<p class="heading-level-{level}">{inline_markdown(block["text"].strip())}</p>'
                )
        else:
            fragment = render_paragraph(block["text"])
            if fragment:
                rendered.append(fragment)

    body = "\n".join(rendered)
    shell = TEMPLATE_PATH.read_text(encoding="utf-8")
    pattern = re.compile(
        r'(<section role="body" data-page-restart="1">).*?(</section>)',
        re.DOTALL,
    )
    output, count = pattern.subn(lambda m: m.group(1) + "\n" + body + "\n" + m.group(2), shell, count=1)
    if count != 1:
        raise RuntimeError("Could not locate body section in HTML shell")
    OUT_PATH.write_text(output, encoding="utf-8")
    print(json.dumps({"success": True, "blocks": len(blocks), "output": str(OUT_PATH)}, ensure_ascii=False))


if __name__ == "__main__":
    main()
