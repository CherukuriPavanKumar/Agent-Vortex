from html.parser import HTMLParser
from urllib.parse import parse_qs, unquote, urlparse

import httpx
from langchain.tools import tool

_UA = (
    "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36 "
    "(KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36"
)


class _DDGLiteParser(HTMLParser):
    """Extract (title, url, snippet) tuples from DuckDuckGo Lite HTML."""

    def __init__(self) -> None:
        super().__init__()
        self.results: list[dict[str, str]] = []
        self._in_link = False
        self._in_snip = False
        self._cur_url = ""
        self._buf: list[str] = []

    def handle_starttag(self, tag: str, attrs: list[tuple[str, str | None]]) -> None:
        attr_map = dict(attrs)
        cls = attr_map.get("class") or ""
        if tag == "a" and "result-link" in cls:
            self._in_link = True
            self._cur_url = attr_map.get("href") or ""
            self._buf = []
        elif tag == "td" and "result-snippet" in cls:
            self._in_snip = True
            self._buf = []

    def handle_endtag(self, tag: str) -> None:
        if tag == "a" and self._in_link:
            self._in_link = False
            title = " ".join("".join(self._buf).split())
            url = _clean_ddg_url(self._cur_url)
            if title and url:
                self.results.append({"title": title, "url": url, "snippet": ""})
        elif tag == "td" and self._in_snip:
            self._in_snip = False
            snippet = " ".join("".join(self._buf).split())
            if self.results and not self.results[-1]["snippet"]:
                self.results[-1]["snippet"] = snippet

    def handle_data(self, data: str) -> None:
        if self._in_link or self._in_snip:
            self._buf.append(data)


def _clean_ddg_url(href: str) -> str:
    if href.startswith("//"):
        href = "https:" + href
    parsed = urlparse(href)
    if "duckduckgo.com" in parsed.netloc and parsed.path.startswith("/l/"):
        qs = parse_qs(parsed.query)
        if "uddg" in qs and qs["uddg"]:
            return unquote(qs["uddg"][0])
    return href


@tool
async def web_search(query: str, max_results: int = 6) -> str:
    """
    Search the web quickly without opening a browser or hitting search-engine CAPTCHAs.

    USE THIS TOOL FIRST for:
    - Weather, temperatures, live facts, release dates, news, prices, sports, general knowledge
    - Finding the best URL before reading a specific page with browser_navigate
    - Replacing Google/Bing searches in the browser (which often trigger CAPTCHAs)

    Parameters:
    - query: Search query string (e.g. "Visakhapatnam current temperature weather")
    - max_results: Maximum results to return (default 6, max 10)
    """
    q = (query or "").strip()
    if not q:
        return "Search error: query cannot be empty."

    limit = max(1, min(int(max_results or 6), 10))
    headers = {
        "User-Agent": _UA,
        "Accept-Language": "en-US,en;q=0.9",
        "Referer": "https://lite.duckduckgo.com/",
    }

    try:
        async with httpx.AsyncClient(timeout=12.0, follow_redirects=True) as client:
            resp = await client.post(
                "https://lite.duckduckgo.com/lite/",
                data={"q": q},
                headers=headers,
            )

        if resp.status_code != 200:
            return f"Search failed with HTTP {resp.status_code}."

        lower = resp.text.lower()
        if "anomaly-modal" in lower or "bots use duckduckgo" in lower:
            return "Search temporarily rate-limited by search provider. Try rephrasing or opening a direct URL."

        parser = _DDGLiteParser()
        parser.feed(resp.text)
        items = parser.results[:limit]

        if not items:
            return f"No web results found for: {q}"

        lines = [f"Web search results for: {q}"]
        for idx, item in enumerate(items, 1):
            lines.append(f"{idx}. {item['title']}")
            lines.append(f"   URL: {item['url']}")
            if item["snippet"]:
                lines.append(f"   Snippet: {item['snippet']}")

        output = "\n".join(lines)
        return output[:3500]
    except Exception as e:
        return f"Web search error: {e}"
