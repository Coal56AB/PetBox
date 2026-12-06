from http.client import IncompleteRead
import io
import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, patch
from urllib.parse import parse_qs, urlsplit

sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server" / "VoiceGateway"))
import voice_research as research


class VoiceResearchTest(unittest.TestCase):
    def test_tavily_uses_basic_credits_and_keeps_safe_sources(self):
        source = {"title": "Источник", "content": "  Два\nслова.", "url": "https://example.org/article"}
        client = MagicMock()
        reply = client.getresponse.return_value.__enter__.return_value
        reply.status = 200
        reply.read.return_value = json.dumps({"results": [
            source, dict(source, url="javascript:alert(1)"), dict(source, url="https://user@example.org"),
        ]}).encode()
        with patch.dict(os.environ, {"SEARCH_TEST_KEY": "test-key"}), \
                patch.object(research, "HTTPSConnection", return_value=client):
            search = research.TavilySearch("SEARCH_TEST_KEY")
            self.assertEqual(search.lookup("Байкал"), [
                {"title": source["title"], "excerpt": "Два слова.", "url": source["url"]},
            ])
            method, path, body = client.request.call_args.args[:3]
            self.assertEqual((method, path), ("POST", "/search"))
            payload = json.loads(body)
            self.assertEqual(payload["query"], "Байкал")
            self.assertEqual(payload["search_depth"], "basic")
            self.assertFalse(payload["auto_parameters"])
            reply.status = 429
            with self.assertRaisesRegex(research.RequestError, "web_search_http_429"):
                search.lookup("Байкал")

    def test_only_explicit_online_requests_have_a_query(self):
        self.assertEqual(research.research_intent("Поищи в интернете Байкал!"), "Байкал")
        self.assertEqual(research.research_intent("Пожалуйста, найди в Википедии, что такое экзопланета"),
                         "экзопланета")
        self.assertEqual(research.research_intent("Погугли Спутник-1"), "Спутник-1")
        for phrase in ("что такое экзопланета", "найди песню Байкал", "не ищи в интернете ничего",
                       "поищи в интернете", "погугли " + "т" * (research.MAX_QUERY_CHARS + 1)):
            self.assertIsNone(research.research_intent(phrase), phrase)

    def test_lookup_prefers_exact_title_and_supplies_fixed_source(self):
        pages = [
            {"pageid": 71, "index": 1, "title": "Лесное озеро", "extract": "Первый результат"},
            {"pageid": 72, "index": 2, "title": "Байкал", "extract": "Байкал\n— озеро."},
            {"pageid": 73, "index": 3, "title": "Озеро", "extract": "Значения",
             "pageprops": {"disambiguation": ""}},
        ]
        reply = io.BytesIO(json.dumps({"query": {"pages": pages}}).encode())
        with patch.object(research, "urlopen", return_value=reply) as request:
            articles = research.lookup_reference("байкал")
        self.assertEqual([article["title"] for article in articles], ["Байкал", "Лесное озеро"])
        self.assertEqual(articles[0]["excerpt"], "Байкал — озеро.")
        self.assertEqual(articles[0]["url"], "https://ru.wikipedia.org/?curid=72")
        call = request.call_args
        url = urlsplit(call.args[0].full_url)
        self.assertEqual((url.scheme, url.netloc, url.path), ("https", "ru.wikipedia.org", "/w/api.php"))
        self.assertEqual(parse_qs(url.query)["gsrsearch"], ["байкал"])
        self.assertEqual(call.kwargs["timeout"], research.REQUEST_TIMEOUT)

    def test_failure_empty_or_invalid_response_returns_no_sources(self):
        bad_replies = (
            b"not json", b"{}", b'{"query":{"pages":42}}',
            b'{"query":{"pages":[false,{},null]}}', b" " * (research.MAX_RESPONSE_BYTES + 1),
        )
        for payload in bad_replies:
            with patch.object(research, "urlopen", return_value=io.BytesIO(payload)):
                self.assertEqual(research.lookup_reference("Байкал"), [])
        with patch.object(research, "urlopen", side_effect=TimeoutError):
            self.assertEqual(research.lookup_reference("Байкал"), [])
        interrupted = unittest.mock.MagicMock()
        interrupted.__enter__.return_value.read.side_effect = IncompleteRead(b"{}")
        with patch.object(research, "urlopen", return_value=interrupted):
            self.assertEqual(research.lookup_reference("Байкал"), [])


if __name__ == "__main__":
    unittest.main()
