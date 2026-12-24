"""Check the generated guide at its public URL prefix."""

import json
import unittest
from html.parser import HTMLParser
from pathlib import Path
from urllib.parse import urljoin, urlsplit


SITE = Path("dist")
HOME_FILES = {
    "index.html", "404.html", "_headers", "styles.css", "txing-theme.css",
    "apple-touch-icon.png", "favicon.ico", "og-image.png", "txing-logo.png",
}
CHAPTERS = {
    "concept": ("txing", "txing"),
    "industry-standards": ("lifecycle", "lifecycle"),
    "military-readiness": ("readiness", "redcon"),
    "software-stack": ("capabilities", "capability"),
    "distributed-ai": ("agent", "capability"),
    "full-stack-coverage": ("office", "txing"),
}
ARCHITECTURE = ["/docs/", *(f"/docs/{chapter}/" for chapter in CHAPTERS)]
ONTOLOGY = "/docs/ontology/"
GRAPHS = ["full", *(graph for graph, _ in CHAPTERS.values())]
GRAPH_PAGES = {graph: f"{ONTOLOGY}{graph}/" for graph in GRAPHS}
INDEXED = [*ARCHITECTURE, ONTOLOGY]


class Page(HTMLParser):
    def __init__(self, path):
        super().__init__()
        self.path = path
        self.links = []
        self.article_links = {}
        self.in_article = False
        self.frames = []
        self.tabs = []
        self.navigation_enabled = False
        self.navigation_links = []
        self.assets = []
        self.ids = set()
        self.canonical = None
        self.feed((SITE / path.lstrip("/") / "index.html").read_text(encoding="utf-8"))

    def handle_starttag(self, tag, attrs):
        attrs = dict(attrs)
        if "id" in attrs:
            self.ids.add(attrs["id"])
        if tag == "article":
            self.in_article = True
        if attrs.get("data-md-type") == "navigation":
            self.navigation_enabled = "hidden" not in attrs
        if tag == "iframe":
            self.frames.append((urljoin(self.path, attrs["src"]), attrs.get("title")))
        if tag == "a" and "href" in attrs:
            self.links.append(urljoin(self.path, attrs["href"]))
            if self.in_article:
                self.article_links[self.links[-1]] = attrs
            classes = attrs.get("class", "").split()
            if "md-tabs__link" in classes:
                self.tabs.append(self.links[-1])
            if "md-nav__link" in classes:
                self.navigation_links.append(self.links[-1])
        if tag == "link" and attrs.get("rel") == "canonical":
            self.canonical = attrs["href"]
        if tag == "link" and attrs.get("rel") in ("stylesheet", "icon"):
            self.assets.append(urljoin(self.path, attrs["href"]))
        if tag in ("script", "img") and "src" in attrs:
            self.assets.append(urljoin(self.path, attrs["src"]))

    def handle_endtag(self, tag):
        if tag == "article":
            self.in_article = False


class Guide(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.pages = {path: Page(path) for path in [*INDEXED, *GRAPH_PAGES.values()]}

    def test_homepage(self):
        home = Page("/")
        self.assertIn("https://github.com/mparkachov/txing", home.links)
        self.assertIn("https://office.txing.dev/?signin=1", home.links)
        self.assertEqual([url for url in home.links if url.startswith("/docs/")], ARCHITECTURE)

    def test_navigation_and_assets(self):
        for path, page in self.pages.items():
            with self.subTest(path=path):
                self.assertEqual(page.canonical, "https://txing.dev" + path)
                self.assertEqual(page.tabs, ["/docs/", ONTOLOGY])
                self.assertIn("/", page.links)
                self.assertIn("/docs/assets/txing-logo.png", page.assets)
                self.assertIn("/docs/assets/favicon.ico", page.assets)
                if path in ARCHITECTURE:
                    self.assertFalse(set(ARCHITECTURE) - set(page.links))
                for url in page.links + page.assets:
                    target = urlsplit(url)
                    if target.netloc:
                        continue
                    asset = SITE / target.path.lstrip("/")
                    if target.path.endswith("/"):
                        asset /= "index.html"
                    self.assertTrue(asset.is_file(), url)
                    if target.fragment and target.path in self.pages:
                        self.assertIn(target.fragment, self.pages[target.path].ids, url)

    def test_chapter_sources(self):
        for chapter, (graph, module) in CHAPTERS.items():
            with self.subTest(chapter=chapter):
                page = self.pages[f"/docs/{chapter}/"]
                self.assertIn(GRAPH_PAGES[graph], page.article_links)
                self.assertIn(f"/ontology/{module}.ttl", page.links)
                repo = "https://github.com/mparkachov/txing/"
                self.assertTrue(any(link.startswith(repo) for link in page.links))

    def test_ontology_resources(self):
        links = self.pages[ONTOLOGY].article_links
        for path in GRAPH_PAGES.values():
            self.assertIn(path, links)
        for module in Path("ontology").glob("*.ttl"):
            self.assertIn("/" + module.as_posix(), links)
        self.assertIn("/ontology/shapes/capability.ttl", links)

    def test_graph_pages(self):
        for graph, path in GRAPH_PAGES.items():
            with self.subTest(graph=graph):
                page = self.pages[path]
                viewer = f"/docs/maps/{graph}.html"
                self.assertEqual(len(page.frames), 1)
                self.assertEqual(page.frames[0][0], viewer)
                self.assertTrue(page.frames[0][1])
                self.assertTrue(page.navigation_enabled)
                self.assertEqual(
                    [url for url in page.navigation_links if url.startswith(ONTOLOGY)],
                    [ONTOLOGY, *GRAPH_PAGES.values()],
                )
                self.assertNotIn(ONTOLOGY, page.article_links)
                link = page.article_links[viewer]
                self.assertEqual(link.get("target"), "_blank")
                self.assertIn("noopener", link.get("rel", "").split())

    def test_public_files_only(self):
        self.assertEqual({p.name for p in SITE.iterdir()}, HOME_FILES | {"_redirects", "docs", "ontology"})
        docs = SITE / "docs"
        self.assertEqual(
            {p.name for p in docs.iterdir()},
            set(CHAPTERS) | {"ontology", "index.html", "404.html", "assets", "maps", "search.json", "sitemap.xml"},
        )
        self.assertEqual(
            {p.name for p in (docs / "maps").iterdir()},
            {graph + ".html" for graph in GRAPHS},
        )
        self.assertEqual({p.name for p in (docs / "ontology").iterdir()}, set(GRAPHS) | {"index.html"})
        for path in [*ARCHITECTURE[1:], *GRAPH_PAGES.values()]:
            folder = SITE / path.lstrip("/")
            self.assertEqual(list(folder.iterdir()), [folder / "index.html"])
        self.assertEqual(
            {p.relative_to(SITE) for p in (SITE / "ontology").rglob("*") if p.is_file()},
            set(Path("ontology").glob("*.ttl")) | {Path("ontology/shapes/capability.ttl")},
        )
        for path in SITE.rglob("*"):
            self.assertFalse(path.is_symlink() or path.name.startswith("."), str(path))
            self.assertNotIn(path.suffix, {".md", ".py", ".pyc", ".toml"}, str(path))

    def test_published_copies(self):
        for folder, sources in (
            ("", [Path("www") / name for name in HOME_FILES]),
            ("docs/assets", [Path("www/txing-logo.png"), Path("www/favicon.ico")]),
            ("docs/maps", Path("tmp/www/maps").glob("*.html")),
            ("ontology", Path("ontology").glob("*.ttl")),
            ("ontology/shapes", [Path("ontology/shapes/capability.ttl")]),
        ):
            for source in sources:
                target = SITE / folder / source.name
                self.assertTrue(source.read_bytes() == target.read_bytes(), str(target))

    def test_local_search(self):
        items = json.loads((SITE / "docs/search.json").read_text(encoding="utf-8"))["items"]
        locations = [urlsplit(urljoin("/docs/", item["location"])) for item in items]
        self.assertEqual({loc.path for loc in locations}, set(INDEXED))
        for loc in locations:
            if loc.fragment:
                self.assertIn(loc.fragment, self.pages[loc.path].ids, loc.path)
        for term in ("DCMD", "capability.agent", "Ember Watch"):
            self.assertTrue(any(term in item["text"] for item in items), term)


if __name__ == "__main__":
    unittest.main()
