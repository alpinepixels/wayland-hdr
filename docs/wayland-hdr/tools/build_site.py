#!/usr/bin/env python3
"""Build the deterministic, single-file offline Kodi documentation website.

Run from any directory:
  python3 tools/build_site.py --root /path/to/public-package

The root contains docs-manifest.json, markdown/, tools/website.css and
 tools/website.js. Build-time dependencies are Python-Markdown and Graphviz.
The generated file embeds every chapter, diagram and search section. Canonical
Markdown remains in markdown/ and explicit source links point to those files.
Optional --source-prefix and --output arguments support a convenience entry
outside the package root without changing ordinary chapter routes.
"""
from __future__ import annotations

import argparse
import json
import re
from pathlib import Path

import markdown
from bs4 import BeautifulSoup

from markdown_renderer import esc, render_mermaid

HEADING_RE = re.compile(r"<h([234])\b[^>]*\bid=\"([^\"]+)\"[^>]*>(.*?)</h\1>", re.S)
ANCHOR_RE = re.compile(r"<a\b[^>]*>.*?</a>", re.S)
HREF_RE = re.compile(r"\bhref=\"([^\"]+)\"")
DOC_LINK_RE = re.compile(r"^(?:\./)?([^/#]+)\.(md|html)(?:#(.*))?$")


def plain_text(fragment: str) -> str:
    soup = BeautifulSoup(fragment, "html.parser")
    return " ".join(soup.get_text(" ", strip=True).split())


def render_markdown(path: Path, key: str, revision: str, file_keys: dict[str, str], source_prefix: str) -> str:
    text = path.read_text(encoding="utf-8")
    text = re.sub(r"\A#\s+[^\n]+\n+", "", text, count=1)
    parts = re.split(r"(^```mermaid\n.*?^```\n?)", text, flags=re.M | re.S)
    rendered = []
    diagram_count = 0
    for part in parts:
        if part.startswith("```mermaid"):
            source = part[len("```mermaid\n"):part.rindex("```")].strip()
            diagram_count += 1
            prefix = f"{key}-d{diagram_count}"
            rendered.append("\n" + render_mermaid(source, prefix) + "\n")
        else:
            rendered.append(part)
    converter = markdown.Markdown(extensions=["tables", "fenced_code", "toc"])
    body = converter.convert("".join(rendered))
    body = body.replace("<table>", '<div class="table-wrap"><table>').replace("</table>", "</table></div>")
    body = rewrite_anchors(body, key, file_keys, source_prefix)
    body = re.sub(
        r"<pre>(.*?)</pre>",
        lambda m: '<div class="code-block"><button type="button" class="copy-button" aria-label="Copy code block">Copy</button><pre>' + m.group(1) + "</pre></div>",
        body,
        flags=re.S,
    )
    return body


ALLOWED_EXTERNAL = (
    "https://github.com/alpinepixels/wayland-hdr",
    "https://github.com/xbmc/xbmc/issues/",
    "https://github.com/xbmc/xbmc/commit/",
)


def rewrite_anchors(body: str, current_key: str, file_keys: dict[str, str], source_prefix: str) -> str:
    def rewrite_anchor(match: re.Match) -> str:
        anchor = match.group(0)
        href_match = HREF_RE.search(anchor)
        if not href_match:
            return anchor
        href = href_match.group(1)
        if href.startswith(("data:", "mailto:")):
            return anchor
        if href.startswith(("http:", "https:", "//")):
            if not href.startswith(ALLOWED_EXTERNAL):
                raise ValueError(f"External hyperlink is not permitted in the offline collection: {href}")
            if "target=" not in anchor:
                anchor = anchor[:2] + ' class="external-link" target="_blank" rel="noopener noreferrer"' + anchor[2:]
            return anchor
        source_markdown = bool(re.search(r'\bdata-source="markdown"', anchor))
        new_href = None
        if source_markdown:
            target = href.split("#", 1)[0]
            name = Path(target).name
            if name.endswith(".md") and Path(name).stem in file_keys:
                new_href = source_prefix + name
        elif href.startswith("#"):
            new_href = f"#{current_key}/{href[1:]}"
        else:
            link_match = DOC_LINK_RE.match(href)
            if link_match:
                stem, _extension, fragment = link_match.groups()
                if stem in file_keys:
                    new_href = "#" + file_keys[stem] + (f"/{fragment}" if fragment else "")
            elif href.startswith("markdown/"):
                new_href = source_prefix + href[len("markdown/"):]
            elif href.startswith("assets/"):
                new_href = href
        if new_href is not None and new_href != href:
            anchor = anchor[:href_match.start(1)] + new_href + anchor[href_match.end(1):]
        return anchor

    return ANCHOR_RE.sub(rewrite_anchor, body)


def make_sections(body: str, key: str, title: str) -> list[dict]:
    soup = BeautifulSoup(body, "html.parser")
    headings = soup.find_all(["h2", "h3", "h4"], id=True)
    sections = []
    first = headings[0] if headings else None
    if first is not None:
        prefix = []
        for element in soup.contents:
            if element is first:
                break
            prefix.append(str(element))
        initial_text = plain_text("".join(prefix))
        if initial_text:
            sections.append({"id": "", "title": title, "text": initial_text})
    for heading in headings:
        fragments = [str(heading)]
        for sibling in heading.next_siblings:
            if getattr(sibling, "name", None) in ("h2", "h3", "h4"):
                break
            fragments.append(str(sibling))
        sections.append({
            "id": heading["id"],
            "title": heading.get_text(" ", strip=True),
            "text": plain_text("".join(fragments)),
        })
    if not sections:
        sections.append({"id": "", "title": title, "text": plain_text(body)})
    for section in sections:
        section["route"] = "#" + key + (f"/{section['id']}" if section["id"] else "")
    return sections


def load_manifest(root: Path) -> tuple[dict, list[dict], dict[str, str]]:
    manifest = json.loads((root / "docs-manifest.json").read_text(encoding="utf-8"))
    docs = []
    file_keys = {}
    keys = set()
    for group in manifest["groups"]:
        for doc in group["docs"]:
            key = doc["key"]
            if key in keys:
                raise ValueError(f"Duplicate chapter key: {key}")
            keys.add(key)
            path = Path(doc["file"])
            if path.name != doc["file"] or path.suffix != ".md":
                raise ValueError(f"Invalid canonical Markdown filename: {doc['file']}")
            if path.stem in file_keys:
                raise ValueError(f"Duplicate Markdown stem: {path.stem}")
            file_keys[path.stem] = key
            enriched = dict(doc)
            enriched["group"] = group["title"]
            docs.append(enriched)
    if not docs or docs[0]["key"] != "home":
        raise ValueError("The first chapter must have key 'home'")
    return manifest, docs, file_keys


IMAGE_TYPES = {".jpg": "image/jpeg", ".jpeg": "image/jpeg", ".png": "image/png", ".webp": "image/webp"}


def embed_images(body: str, root: Path) -> str:
    """Build each screenshot into the page, so the single HTML file still works offline."""
    import base64

    def replace(match: re.Match) -> str:
        name = match.group(2)
        path = (root / "images" / name).resolve()
        if path.parent != (root / "images").resolve() or not path.is_file():
            raise FileNotFoundError(f"Image not found in images/: {name}")
        mime = IMAGE_TYPES.get(path.suffix.lower())
        if mime is None:
            raise ValueError(f"Unsupported image type: {name}")
        data = base64.b64encode(path.read_bytes()).decode("ascii")
        return f'{match.group(1)}data:{mime};base64,{data}" loading="lazy'

    body = re.sub(r'(<img\b[^>]*?\bsrc=")\.\./images/([^"/]+)', replace, body)
    if re.search(r'<img\b[^>]*\bsrc="(?!data:)', body):
        raise ValueError("Images must live in images/ and be referenced as ../images/NAME")
    return body


def build(root: Path, source_prefix: str = "markdown/", output: Path | None = None) -> Path:
    root = root.resolve()
    if not source_prefix.endswith("/") or source_prefix.startswith(("/", "\\")) or ".." in Path(source_prefix).parts:
        raise ValueError(f"Invalid source prefix: {source_prefix}")
    manifest, chapters, file_keys = load_manifest(root)
    revision = manifest["sourceRevision"]
    docs = []
    for chapter in chapters:
        source = root / "markdown" / chapter["file"]
        if not source.is_file():
            raise FileNotFoundError(source)
        body = render_markdown(source, chapter["key"], revision, file_keys, source_prefix)
        docs.append({
            "key": chapter["key"],
            "title": chapter["title"],
            "desc": chapter["desc"],
            "level": chapter["level"],
            "group": chapter["group"],
            "file": chapter["file"],
            "source": source_prefix + chapter["file"],
            "html": embed_images(body, root).replace("<th>", "<th scope=\"col\">"),
            "sections": make_sections(body, chapter["key"], chapter["title"]),
        })
    groups = [{"title": group["title"], "keys": [doc["key"] for doc in group["docs"]]} for group in manifest["groups"]]
    payload = {
        "title": manifest["title"],
        "subtitle": manifest["subtitle"],
        "sourceRevision": revision,
        "branch": manifest["branch"],
        "docs": docs,
        "groups": groups,
    }
    css = (root / "tools" / "website.css").read_text(encoding="utf-8")
    js = (root / "tools" / "website.js").read_text(encoding="utf-8")
    data = json.dumps(payload, ensure_ascii=False, separators=(",", ":"))
    data = data.replace("&", "\\u0026").replace("<", "\\u003c").replace(">", "\\u003e")
    data = data.replace("\u2028", "\\u2028").replace("\u2029", "\\u2029")
    html = (
        "<!doctype html>\n<html lang=\"en-GB\"><head><meta charset=\"utf-8\">"
        "<meta name=\"viewport\" content=\"width=device-width,initial-scale=1\">"
        f"<title>{esc(manifest['title'])}</title><style>{css}</style></head><body><noscript><p>These pages need JavaScript. The same chapters are in the <code>markdown</code> folder next to this file.</p></noscript>"
        "<a class=\"skip-link\" href=\"#page\">Skip to content</a>"
        "<header class=\"topbar\">"
        "<button class=\"mobile-nav\" id=\"toggleNav\" aria-controls=\"sidebar\" aria-label=\"Toggle chapter navigation\" aria-expanded=\"false\">Menu</button>"
        "<a class=\"brand\" href=\"#home\"><span class=\"brand-mark\" aria-hidden=\"true\">K</span>"
        f"<span>{esc(manifest['title'])}<small>{esc(manifest['subtitle'])}</small></span></a>"
        "<button class=\"search-launch\" id=\"openSearch\" aria-label=\"Search all documentation\">"
        "<span aria-hidden=\"true\">⌕</span><span>Search documentation</span><kbd>Ctrl K</kbd></button>"
        "</header>"
        "<div class=\"layout\"><aside class=\"sidebar\" id=\"sidebar\">"
        "<nav id=\"chapters\" aria-label=\"Documentation chapters\"></nav>"
        f"<div class=\"side-note\">Describes source revision<br><code>{esc(revision[:12])}</code></div>"
        "</aside><main class=\"page\" id=\"page\" tabindex=\"-1\"></main>"
        "<aside class=\"rightbar\" id=\"rightbar\"><div class=\"contents-title\">On this page</div>"
        "<nav id=\"contents\" aria-label=\"Section contents\"></nav></aside></div>"
        "<dialog id=\"searchDialog\" aria-label=\"Search all documentation\">"
        "<div class=\"dialog-top\"><input id=\"query\" type=\"search\" placeholder=\"Search the documentation\" "
        "aria-label=\"Full-text search\" autocomplete=\"off\"><button id=\"closeSearch\" type=\"button\">Close</button></div>"
        "<div class=\"search-info\" id=\"searchInfo\" aria-live=\"polite\"></div>"
        "<div class=\"results\" id=\"results\"></div></dialog>"
        f"<script>const DOCS={data};</script><script>{js}</script></body></html>\n"
    )
    if output is None:
        output = root / "Kodi-Technical-Documentation.html"
    elif not output.is_absolute():
        output = root / output
    output = output.resolve()
    output.write_text(html, encoding="utf-8")
    return output


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--source-prefix", default="markdown/", help="Relative prefix for explicit Markdown source links")
    parser.add_argument("--output", type=Path, default=None, help="Output HTML path; relative paths resolve from --root")
    args = parser.parse_args()
    output = build(args.root, args.source_prefix, args.output)
    print(f"Built {output} ({output.stat().st_size} bytes)")


if __name__ == "__main__":
    main()
