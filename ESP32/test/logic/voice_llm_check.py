import json
import os
from pathlib import Path
import sys
import unittest
from unittest.mock import MagicMock, Mock, patch


sys.path.insert(0, str(Path(__file__).resolve().parents[3] / "Server" / "VoiceGateway"))
import voice_llm as llm


PROMPT = {
    "model": "local",
    "messages": [
        {"role": "system", "content": "Говори по-русски."},
        {"role": "user", "content": "Три варианта"},
        {"role": "assistant", "content": "Первый, второй, третий"},
        {"role": "user", "content": "Какой быстрее?"},
    ],
    "max_tokens": 128,
    "temperature": .45,
    "chat_template_kwargs": {"enable_thinking": False},
}


def entry(provider, model, key_env, url=None, free=True, **options):
    return {"provider": provider, "model": model, "key_env": key_env, "free": free,
            "url": url or f"https://{provider}.example/api/chat/completions", **options}


def connection(status=200, answer="Первый.", model=None, headers=None):
    headers = headers or {}
    reply = Mock(status=status)
    reply.getheader.side_effect = lambda name: headers.get(name.lower())
    body = {"choices": [{"message": {"content": answer}}], "model": model}
    reply.read1.side_effect = [json.dumps(body).encode(), b""]
    client = MagicMock()
    client.getresponse.return_value.__enter__.return_value = reply
    return client


class LlmPoolTest(unittest.TestCase):
    def setUp(self):
        self.addCleanup(patch.stopall)
        patch.dict(os.environ, {"TEST_GROQ": "fake-secret-1", "TEST_GEMINI": "fake-secret-2",
                               "TEST_ROUTER": "fake-secret-3", "TEST_PAID": "fake-paid"}, clear=True).start()
        self.groq = entry("groq", "test-groq-model", "TEST_GROQ")
        self.gemini = entry("gemini", "test-gemini-model", "TEST_GEMINI", reasoning_effort="none")
        self.openrouter = entry("openrouter", "openrouter/free", "TEST_ROUTER",
                                "https://openrouter.ai/api/v1/chat/completions")

    def test_rate_limit_fallback_keeps_messages_and_recovers_primary(self):
        rejected = connection(429, headers={"retry-after": "42", "x-ratelimit-remaining-requests": "0"})
        fallback, later, primary = [connection(model=name) for name in
                                    ("actual-gemini", "actual-gemini", "actual-groq")]
        pool = llm.LlmPool([self.groq, self.gemini])
        trace = {}
        with patch.object(llm, "CloudConnection", side_effect=[rejected, fallback, later, primary]) as transport, \
                patch.object(llm.time, "monotonic", return_value=100) as now:
            answer = pool.chat(PROMPT, trace)
            self.assertEqual(json.loads(answer)["choices"][0]["message"]["content"], "Первый.")
            self.assertEqual(trace["llm_provider"], "gemini")
            self.assertEqual(trace["llm_model"], "actual-gemini")
            attempts = trace["llm_attempts"]
            self.assertEqual(attempts[0]["reason"], "rate_limit")
            self.assertEqual(attempts[0]["retry_after_s"], 42)
            self.assertEqual(attempts[0]["limits"], {"remaining_requests": 0})
            self.assertNotIn("fake-secret", str(trace))
            for client in (rejected, fallback):
                payload = json.loads(client.request.call_args.args[2])
                self.assertEqual(payload["messages"], PROMPT["messages"])
                self.assertNotIn("chat_template_kwargs", payload)
            self.assertEqual(json.loads(rejected.request.call_args.args[2])["max_completion_tokens"], 128)
            self.assertEqual(json.loads(fallback.request.call_args.args[2])["reasoning_effort"], "none")
            now.return_value = 110
            pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_attempts"][0]["reason"], "cooldown")
            self.assertEqual(trace["llm_attempts"][0]["requests"], 1)
            now.return_value = 142
            pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_provider"], "groq")
            self.assertEqual(trace["llm_attempts"][0]["requests"], 2)
            self.assertEqual(transport.call_count, 4)

    def test_no_paid_automatic_route_or_provider(self):
        paid = entry("openai", "some-paid-model", "TEST_PAID", "https://api.openai.com/v1/chat/completions",
                     free=False)
        with self.assertRaises(ValueError):
            llm.LlmPool([paid])
        with self.assertRaises(ValueError):
            llm.LlmPool([dict(paid, free=True)])
        with self.assertRaises(ValueError):
            llm.LlmPool([dict(self.openrouter, model="some-paid-model")])
        with self.assertRaises(ValueError):
            llm.LlmPool([dict(self.openrouter, model="some-paid-model", provider="any")])
        router = connection(answer='{"steps":[],"answer":"Первый."}', model="google/model:free")
        trace = {}
        prompt = dict(PROMPT, response_format={"type": "json_schema"}, route="fallback",
                      models=["paid"], plugins=[{"id": "web"}])
        with patch.object(llm, "CloudConnection", return_value=router) as transport:
            llm.LlmPool([paid, self.openrouter]).chat(prompt, trace)
        transport.assert_called_once()
        payload = json.loads(router.request.call_args.args[2])
        self.assertEqual(payload["provider"]["max_price"], {"prompt": 0, "completion": 0, "request": 0})
        self.assertEqual(payload["response_format"], {"type": "json_object"})
        self.assertTrue({"route", "models", "plugins"}.isdisjoint(payload))
        self.assertEqual(trace["llm_model"], "google/model:free")
        self.assertEqual(llm.LlmPool([paid], allow_paid=True).label, "openai")

    def test_missing_key_and_invalid_answer_are_bounded(self):
        pool = llm.LlmPool([dict(self.groq, key_env="ABSENT"), self.gemini, self.openrouter], timeout=4)
        failed = connection(503, headers={"retry-after": "Wed, 21 Oct 2015 07:28:00 GMT"})
        non_json = connection(answer="Я не уверена")
        trace = {}
        with patch.object(llm, "CloudConnection", side_effect=[failed, non_json]) as transport, \
                patch.object(llm.time, "time", return_value=1445412471):
            with self.assertRaisesRegex(llm.RequestError, "llm_unavailable"):
                pool.chat(dict(PROMPT, response_format={}), trace)
        self.assertEqual([item["reason"] for item in trace["llm_attempts"]],
                         ["missing_key", "temporary_http", "invalid_response"])
        self.assertEqual(trace["llm_attempts"][1]["retry_after_s"], 9)
        self.assertEqual(transport.call_count, 2)
        self.assertNotIn("llm_provider", trace)

    def test_total_deadline_prevents_sending_after_timeout(self):
        pool = llm.LlmPool([self.groq, self.gemini], timeout=2)
        first = connection()
        trace = {}
        with patch.object(llm, "CloudConnection", return_value=first) as transport, \
                patch.object(llm.time, "monotonic", return_value=100) as now:
            def timeout(*_args):
                now.return_value = 102
                raise TimeoutError
            first.request.side_effect = timeout
            with self.assertRaisesRegex(llm.RequestError, "llm_unavailable"):
                pool.chat(PROMPT, trace)
        self.assertEqual(trace["llm_attempts"][0]["reason"], "timeout")
        transport.assert_called_once()
        self.assertLessEqual(transport.call_args.kwargs["timeout"], 2)

    def test_config_excludes_plaintext_secrets_and_unsafe_urls(self):
        for invalid in ("http://example.org/chat", "https://bearer@example.org/chat",
                        "https://example.org/chat?key=secret", "https://example.org/chat\n"):
            with self.subTest(invalid=invalid), self.assertRaises(ValueError):
                llm.LlmPool([dict(self.groq, url=invalid)])
        with self.assertRaises(ValueError):
            llm.LlmPool([dict(self.groq, key="plaintext")])
        self.assertNotIn("fake-secret", repr(llm.LlmPool([self.groq]).endpoints))


if __name__ == "__main__":
    unittest.main()
