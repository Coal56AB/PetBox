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

    def test_empty_completion_does_not_delay_the_next_question(self):
        pool = llm.LlmPool([self.groq])
        trace = {}
        with patch.object(llm, "CloudConnection", side_effect=[connection(answer=""), connection()]) as transport, \
                patch.object(llm.time, "monotonic", return_value=100):
            with self.assertRaisesRegex(llm.RequestError, "llm_unavailable"):
                pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_attempts"][0]["reason"], "empty_completion")
            self.assertNotIn("retry_after_s", trace["llm_attempts"][0])
            self.assertEqual(json.loads(pool.chat(PROMPT, trace))["choices"][0]["message"]["content"], "Первый.")
            self.assertEqual(transport.call_count, 2)

    def test_bad_request_does_not_disable_primary_for_the_next_question(self):
        pool = llm.LlmPool([self.groq, self.gemini])
        trace = {}
        with patch.object(llm, "CloudConnection", side_effect=[connection(400), connection(), connection()]), \
                patch.object(llm.time, "monotonic", return_value=100):
            pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_provider"], "gemini")
            self.assertNotIn("retry_after_s", trace["llm_attempts"][0])
            pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_provider"], "groq")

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

    def test_gigachat_oauth_keeps_key_off_completion_and_refreshes_rejected_token(self):
        config = entry("gigachat", "GigaChat-2", "TEST_GROQ", llm.GIGACHAT_URL, ca_file="trusted.pem")
        certificate = Mock()
        def oauth(token):
            client = connection()
            client.getresponse.return_value.__enter__.return_value.read1.side_effect = [
                json.dumps({"access_token": token, "expires_at": 1_800_000}).encode(), b"",
            ]
            return client

        first_token, second_token = oauth("token-one"), oauth("token-two")
        first_answer = connection(answer="Первый.")
        rejected, later = connection(401), connection()
        trace = {}
        with patch.object(llm.ssl, "create_default_context", return_value=certificate) as tls, \
                patch.object(llm, "CloudConnection", side_effect=[
                    first_token, first_answer, rejected, second_token, later,
                ]) as transport, patch.object(llm.time, "time", return_value=100):
            pool = llm.LlmPool([config])
            prompt = dict(PROMPT, messages=[{"role": "user", "content": "расскажи что-нибудь интересное"}],
                          response_format={"type": "json_schema"})
            result = json.loads(pool.chat(prompt, trace))
            self.assertEqual(json.loads(result["choices"][0]["message"]["content"]),
                             {"steps": [], "answer": "Первый."})
            self.assertEqual(trace["llm_attempts"][0]["oauth_http"], 200)
            with self.assertRaisesRegex(llm.RequestError, "llm_unavailable"):
                pool.chat(PROMPT, trace)
            self.assertEqual(trace["llm_attempts"][0]["reason"], "oauth_expired")
            pool.chat(PROMPT, trace)
            self.assertEqual(transport.call_count, 5)
            self.assertTrue(all(call.kwargs["context"] is certificate for call in transport.call_args_list))
        tls.assert_called_once_with(cafile="trusted.pem")
        self.assertEqual(first_token.request.call_args.args[2], "scope=GIGACHAT_API_PERS")
        self.assertEqual(first_token.request.call_args.args[3]["Authorization"], "Basic fake-secret-1")
        self.assertEqual(first_answer.request.call_args.args[3]["Authorization"], "Bearer token-one")
        self.assertEqual(later.request.call_args.args[3]["Authorization"], "Bearer token-two")
        self.assertNotIn("response_format", json.loads(first_answer.request.call_args.args[2]))
        self.assertNotIn("token-two", str(trace))
        for invalid in (dict(config, url="https://elsewhere.test/chat"), dict(config, free=False)):
            with self.assertRaises(ValueError):
                llm.LlmPool([invalid])


if __name__ == "__main__":
    unittest.main()
