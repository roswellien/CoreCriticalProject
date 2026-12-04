"""Copy the portable site into dist; keep design notes and tools private."""
from pathlib import Path
import re
import shutil
from tools.render_mechlab import render_site
from tools.render_media import render_media
from tools.render_modding import render_guide
from tools.social_meta import add_social_tags
from tools.sync_mechlab import read_notes

ROOT = Path(__file__).resolve().parent
OUT = ROOT / "dist"
OUT.mkdir(exist_ok=True)
for name in ("index.html", "styles.css", "site.js", "news.html", "media.html", "about.html", "native.html", "vulkan.html", "tools.html", "studio-tour.html", "mw3-re.html", "404.html"):
    source = ROOT / name
    if source.is_file():
        shutil.copy2(source, OUT / name)
shutil.copytree(ROOT / "assets", OUT / "assets", dirs_exist_ok=True)
repository_root = ROOT.parent
notes = read_notes(repository_root / "docs" / "mechlab", repository_root)
render_site(ROOT, OUT, notes)
render_media(ROOT, OUT)
render_guide(ROOT, OUT, repository_root / "docs" / "modding")
# Alias /studio/ to studio-tour.html as well for direct access
studio_dir = OUT / "studio"
studio_dir.mkdir(exist_ok=True)
tour_file = OUT / "studio-tour.html"
if tour_file.is_file():
    # The copy sits one folder deeper, so its relative links and assets need a "../" prefix.
    tour_html = tour_file.read_text(encoding="utf-8")
    tour_html = re.sub(r'(href|src)="(?!https?://|#|/|mailto:)([^"]+)"', r'\1="../\2"', tour_html)
    (studio_dir / "index.html").write_text(tour_html, encoding="utf-8")
tagged_pages = add_social_tags(OUT)
print(f"Added link-preview tags to {tagged_pages} pages")
print(f"Static preview ready: {OUT}")
