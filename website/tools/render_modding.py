"""Publish the mech guide from Markdown, using the site's existing reading frame.

The guide uses a deliberately small Markdown subset: paragraphs, headings, flat
lists, fenced code, tables, code spans, bold text and links. Raw HTML is escaped.
Only guide-local Markdown links and HTTPS links are accepted. No game assets or
authoring outputs are copied to the site.
"""

from html import escape
from pathlib import PurePosixPath
import re

from tools.render_mechlab import frame


PAGES = (
    ("index", "Start here"),
    ("build", "Build an example"),
    ("models", "Models"),
    ("textures", "Textures and skins"),
    ("gameplay", "Gameplay"),
    ("testing", "Install and test"),
    ("troubleshooting", "Troubleshooting"),
    ("reference", "Reference and asset rules"),
    ("limits", "Not supported yet"),
)
PAGE_NAMES = frozenset(name for name, _ in PAGES)
INLINE_TOKEN = re.compile(r"`[^`\n]+`|\*\*[^*\n]+\*\*|\[[^\]\n]+\]\([^\s)]+\)")


def guide_link(destination):
    """Resolve guide links on disk without exposing private repository URLs."""
    if destination.startswith("https://"):
        return destination
    path, separator, fragment = destination.partition("#")
    relative = PurePosixPath(path)
    if relative.name != path or relative.suffix != ".md" or relative.stem not in PAGE_NAMES:
        raise ValueError(f"Unsupported guide link: {destination}")
    return relative.stem + ".html" + (separator + fragment if separator else "")


def inline(text):
    output = []
    position = 0
    for match in INLINE_TOKEN.finditer(text):
        output.append(escape(text[position:match.start()]))
        token = match.group()
        if token.startswith("`"):
            output.append("<code>" + escape(token[1:-1]) + "</code>")
        elif token.startswith("**"):
            output.append("<strong>" + escape(token[2:-2]) + "</strong>")
        else:
            label, destination = token[1:-1].split("](", 1)
            output.append('<a href="' + escape(guide_link(destination), quote=True)
                          + '">' + escape(label) + '</a>')
        position = match.end()
    output.append(escape(text[position:]))
    return "".join(output)


def table_cells(line):
    return [cell.strip() for cell in line.strip().strip("|").split("|")]


def markdown(text):
    """Render the guide's block syntax; refuse incomplete code or malformed tables."""
    lines = text.splitlines()
    output = []
    index = 0
    heading_ids = set()
    while index < len(lines):
        line = lines[index]
        if not line.strip():
            index += 1
            continue
        if line.startswith("```"):
            code = []
            index += 1
            while index < len(lines) and lines[index] != "```":
                code.append(lines[index])
                index += 1
            if index == len(lines):
                raise ValueError("Unclosed guide code fence")
            # Preserve literal PowerShell backticks and line breaks for copying.
            output.append('<pre tabindex="0"><code>' + escape("\n".join(code)) + '</code></pre>')
            index += 1
        elif line.startswith("|"):
            headers = table_cells(line)
            index += 1
            if index == len(lines) or not all(
                re.fullmatch(r":?-{3,}:?", cell) for cell in table_cells(lines[index])
            ) or len(table_cells(lines[index])) != len(headers):
                raise ValueError("Guide table needs a matching separator row")
            index += 1
            rows = []
            while index < len(lines) and lines[index].startswith("|"):
                cells = table_cells(lines[index])
                if len(cells) != len(headers):
                    raise ValueError("Guide table row has the wrong column count")
                row = "".join("<td>" + inline(cell) + "</td>" for cell in cells)
                rows.append("<tr>" + row + "</tr>")
                index += 1
            output.append('<div class="guide-table" role="region" '
                          'aria-label="Reference table" tabindex="0"><table><thead><tr>'
                          + "".join('<th scope="col">' + inline(cell) + '</th>' for cell in headers)
                          + "</tr></thead><tbody>" + "".join(rows) + "</tbody></table></div>")
        elif line.startswith("- "):
            items = []
            while index < len(lines) and lines[index].startswith("- "):
                item = [lines[index][2:]]
                index += 1
                while index < len(lines) and lines[index].startswith("  "):
                    item.append(lines[index].strip())
                    index += 1
                items.append("<li>" + inline(" ".join(item)) + "</li>")
            output.append("<ul>" + "".join(items) + "</ul>")
        elif line.startswith(("## ", "### ")):
            level = 3 if line.startswith("### ") else 2
            title = line[level + 1:]
            anchor = re.sub(r"[^a-z0-9]+", "-", title.lower()).strip("-")
            if anchor in heading_ids:
                raise ValueError(f"Repeated guide heading: {title}")
            heading_ids.add(anchor)
            output.append(f'<h{level} id="{anchor}">' + inline(title) + f'</h{level}>')
            index += 1
        else:
            paragraph = []
            while index < len(lines) and lines[index].strip():
                if lines[index].startswith(("#", "```", "|", "- ")):
                    raise ValueError("Separate guide blocks with a blank line")
                paragraph.append(lines[index].strip())
                index += 1
            output.append("<p>" + inline(" ".join(paragraph)) + "</p>")
    return "\n".join(output)


def render_guide(root, out, source):
    directory = out / "modding"
    directory.mkdir(exist_ok=True)
    for index, (name, label) in enumerate(PAGES):
        text = (source / (name + ".md")).read_text(encoding="utf-8")
        title, body = text.split("\n", 1)
        if not title.startswith("# "):
            raise ValueError(f"Guide page needs a title: {name}")
        title = title[2:]
        navigation = []
        for other, other_label in PAGES:
            current = ' aria-current="page"' if other == name else ""
            navigation.append(f'<a href="{other}.html"{current}>' + escape(other_label) + '</a>')
        adjacent = []
        if index > 0:
            previous, previous_label = PAGES[index - 1]
            adjacent.append(f'<a rel="prev" href="{previous}.html">'
                            f'Previous: {escape(previous_label)}</a>')
        if index + 1 < len(PAGES):
            following, following_label = PAGES[index + 1]
            adjacent.append(f'<a rel="next" href="{following}.html">'
                            f'Next: {escape(following_label)}</a>')
        content = ('<section class="page-banner"><p>Core Critical: MW3 · Modder guide</p><h1>'
                   + escape(title) + '</h1></section><div class="section-shell overview-layout">'
                   + '<nav class="page-index guide-index" aria-label="Modder guide">'
                   + "".join(navigation) + '</nav><div class="overview-body">'
                   + '<article class="content-section guide-article">' + markdown(body)
                   + '</article><nav class="guide-pagination" aria-label="Guide pages">'
                   + "".join(adjacent) + '</nav></div></div>')
        description = "Mech asset-pack authoring: requirements, working example and current limits."
        html = frame(root, title, description, content, nested=True)
        html = html.replace('class="interior overview"',
                            'class="interior overview modder-guide"', 1)
        (directory / (name + ".html")).write_text(html, encoding="utf-8")
