"""Check the published guide's copyable syntax, safe rendering and page links."""

from html.parser import HTMLParser
from pathlib import Path
import sys
import tempfile
import unittest

WEBSITE = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(WEBSITE))

from tools.render_modding import PAGES, inline, markdown, render_guide


class Links(HTMLParser):
    def __init__(self):
        super().__init__()
        self.links = []
        self.headings = 0
        self.current_pages = []

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if tag == "a":
            self.links.append(attrs.get("href", ""))
            if attrs.get("aria-current") == "page":
                self.current_pages.append(attrs["href"])
        if tag == "h1":
            self.headings += 1


class ModdingGuideTests(unittest.TestCase):
    def test_code_is_literal_and_html_is_escaped(self):
        source = '```powershell\n& $runtime --hidden `\n  --frames 1\n```\n\n<script>alert(1)</script>'
        rendered = markdown(source)
        self.assertIn('&amp; $runtime --hidden `\n  --frames 1', rendered)
        self.assertIn('&lt;script&gt;alert(1)&lt;/script&gt;', rendered)
        self.assertNotIn('<script>', rendered)
        self.assertIn('<code>lod: 0</code>', inline('Use `lod: 0`.'))
        with self.assertRaises(ValueError):
            markdown('```text\nunclosed')

    def test_links_are_local_pages_or_https(self):
        self.assertIn('href="models.html#parts"', inline('[Models](models.md#parts)'))
        self.assertIn('href="https://example.org/"', inline('[Source](https://example.org/)'))
        unsafe_links = ('javascript:alert', '../private.md', 'missing.md',
                        '//example.org', 'http://example.org')
        for destination in unsafe_links:
            with self.subTest(destination=destination), self.assertRaises(ValueError):
                inline('[Link](' + destination + ')')

    def test_tables_keep_header_semantics_and_reject_ragged_rows(self):
        rendered = markdown('| Field | Value |\n| --- | --- |\n| `lod` | **0** |')
        self.assertIn('<th scope="col">Field</th>', rendered)
        self.assertIn('<td><code>lod</code></td>', rendered)
        self.assertIn('<strong>0</strong>', rendered)
        with self.assertRaises(ValueError):
            markdown('| Field | Value |\n| --- | --- |\n| missing |')

    def test_real_guide_pages_have_navigation_and_resolved_local_links(self):
        with tempfile.TemporaryDirectory() as temporary:
            out = Path(temporary)
            render_guide(WEBSITE, out, WEBSITE.parent / 'docs/modding')
            for name, _ in PAGES:
                with self.subTest(page=name):
                    page = out / 'modding' / (name + '.html')
                    text = page.read_text(encoding='utf-8')
                    parsed = Links()
                    parsed.feed(text)
                    self.assertEqual(parsed.headings, 1)
                    self.assertEqual(parsed.current_pages, [name + '.html'])
                    self.assertIn('href="../styles.css', text)
                    self.assertIn('aria-label="Guide pages"', text)
                    for href in parsed.links:
                        if href.startswith(('https://', '../', '#')):
                            continue
                        destination = page.parent / href.split('#')[0]
                        self.assertTrue(destination.is_file(), f'{page.name}: {href}')
                        self.assertFalse(href.endswith('.md'))


if __name__ == '__main__':
    unittest.main()
