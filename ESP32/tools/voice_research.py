"""Справочный поиск голосового шлюза в русской Википедии."""

from http.client import HTTPException
import json
import re
from urllib.parse import urlencode
from urllib.request import Request, urlopen


WIKI_API = "https://ru.wikipedia.org/w/api.php"
WIKI_ARTICLE = "https://ru.wikipedia.org/?curid="
USER_AGENT = "PetBox/1.0 (https://github.com/Coal56AB/PetBox)"
MAX_QUERY_CHARS = 200
MAX_EXCERPT_CHARS = 750
MAX_RESPONSE_BYTES = 16_384
MAX_RESULTS = 3
REQUEST_TIMEOUT = 3
RESEARCH_PREFIX = re.compile(
    r"(?:поищи|поищите|найди|найдите|посмотри|проверь)(?:\s+информацию)?"
    r"\s+в\s+(?:интернете|сети|википедии)(?:\s+|\s*[:,]\s*)"
    r"|погугли(?:те)?\s+",
    re.IGNORECASE,
)
RELEASE_PREFIX = re.compile(
    r"(?:(?:найди|найдите|поищи|поищите|проверь|проверьте)\s+)?"
    r"(?:дат[ау] (?:выхода|релиза)|когда (?:выйдет|выходит|вышл[аои]))\b",
    re.IGNORECASE,
)
DEFINITION_PREFIX = re.compile(r"^(?:что такое|кто такой|кто такая|кто такие)\s+", re.IGNORECASE)


def research_intent(text):
    """Тему поиска задаёт явная просьба обратиться к внешнему источнику."""
    text = " ".join(text.split())
    for prefix in ("пожалуйста, ", "пожалуйста "):
        if text.lower().startswith(prefix):
            text = text[len(prefix):]
            break
    match = RESEARCH_PREFIX.match(text)
    if not match:
        match = RELEASE_PREFIX.match(text)
    if not match:
        return None
    query = text[match.end():].strip(" ,:?!.")
    if not 0 < len(query) <= MAX_QUERY_CHARS:
        return None
    return DEFINITION_PREFIX.sub("", query, count=1)


def lookup_reference(query):
    """API возвращает короткие справки и ссылки для проверки источников."""
    if not 0 < len(query) <= MAX_QUERY_CHARS:
        return []
    params = {
        "action": "query",
        "generator": "search",
        "gsrsearch": query,
        "gsrnamespace": 0,
        "gsrlimit": MAX_RESULTS,
        "prop": "extracts|pageprops",
        "ppprop": "disambiguation",
        "exintro": 1,
        "explaintext": 1,
        "exchars": MAX_EXCERPT_CHARS,
        "format": "json",
        "formatversion": 2,
    }
    request = Request(f"{WIKI_API}?{urlencode(params)}", headers={"User-Agent": USER_AGENT})
    try:
        with urlopen(request, timeout=REQUEST_TIMEOUT) as response:
            raw = response.read(MAX_RESPONSE_BYTES + 1)
        if len(raw) > MAX_RESPONSE_BYTES:
            return []
        pages = json.loads(raw).get("query", {}).get("pages", [])
    except (OSError, HTTPException, ValueError, AttributeError):
        return []
    if not isinstance(pages, list):
        return []

    articles = []
    for page in pages[:MAX_RESULTS]:
        if not isinstance(page, dict):
            continue
        properties = page.get("pageprops")
        if isinstance(properties, dict) and "disambiguation" in properties:
            continue
        page_id, title, excerpt, rank = (page.get(name) for name in ("pageid", "title", "extract", "index"))
        if type(page_id) is not int or page_id <= 0 or type(rank) is not int or rank <= 0:
            continue
        if not isinstance(title, str) or not title.strip() or not isinstance(excerpt, str) or not excerpt.strip():
            continue
        article = {
            "title": title[:MAX_QUERY_CHARS],
            "excerpt": " ".join(excerpt.split())[:MAX_EXCERPT_CHARS],
            "url": f"{WIKI_ARTICLE}{page_id}",
        }
        articles.append((title.casefold() != query.casefold(), rank, article))
    return [article for _, _, article in sorted(articles, key=lambda item: item[:2])]
