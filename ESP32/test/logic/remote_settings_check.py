"""Локальная проверка границ удалённых настроек PetBox."""

import base64
import concurrent.futures
import contextlib
import hashlib
import http.client
import json
import runpy
import socket
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch
from pathlib import Path


SOURCE = Path(__file__).resolve().parents[2] / "tools" / "remote_settings.py"
sys.path.insert(0, str(SOURCE.parent))
SERVICE = runpy.run_path(str(SOURCE))
ORIGIN = "https://settings.example.net:9444"
VALUES = dict(brightness=65, volume=45, sensitivity=50, sleep=5, sounds=1, dnd=0, temperament=1)
CAPABILITIES = dict(supports_pet_name=True, supports_alarms=True, supports_weather_place=True,
                    supports_face_background=True, supports_alarm_slots=True, supports_clock=True,
                    supports_face_palette=True, supports_pet_gender=True)
SECRETS = {
    "owner-one": "local-test-owner-secret-one", "owner-two": "local-test-owner-secret-two",
    "device-one": "local-test-device-token-one", "device-two": "local-test-device-token-two",
}


class RemoteSettingsCheck(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.owners = {
            "owner-" + name: {
                "device_id": "device-" + name,
                "password_hash": SERVICE["make_hash"](SECRETS["owner-" + name]),
            }
            for name in ("one", "two")
        }
        cls.devices = {"device-" + name: {"token": SECRETS["device-" + name]} for name in ("one", "two")}
        cls.accounts = SERVICE["Accounts"](cls.owners, cls.devices)

    def setUp(self):
        directory = tempfile.TemporaryDirectory()
        self.addCleanup(directory.cleanup)
        self.directory = Path(directory.name)

    @contextlib.contextmanager
    def server(self, accounts=None, server_type=None):
        server_type = server_type or SERVICE["Server"]
        with server_type(("127.0.0.1", 0), SERVICE["Handler"]) as server:
            server.accounts = accounts if accounts is not None else self.accounts
            server.origin = ORIGIN
            server.store = SERVICE["SettingsStore"](self.directory)
            server.page = SOURCE.with_suffix(".html").read_bytes()
            server.theme = SERVICE["PORTAL_THEME"].read_bytes()
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            self.port = server.server_port
            try:
                yield server
            finally:
                server.shutdown()
                thread.join()

    def request(self, role, method, path, data=None, origin=None, content="application/json", secret=None,
                headers=None, reply_headers=None):
        authors = {"Content-Type": content}
        if role:
            password = SECRETS[role] if secret is None else secret
            token = base64.b64encode(f"{role}:{password}".encode()).decode()
            authors["Authorization"] = "Basic " + token
        if origin is not None:
            authors["Origin"] = origin
        if headers:
            authors.update(headers)
        if isinstance(data, dict):
            data = json.dumps(data).encode()
        with contextlib.closing(http.client.HTTPConnection("127.0.0.1", self.port, timeout=4)) as connection:
            connection.request(method, path, body=data, headers=authors)
            with connection.getresponse() as response:
                raw = response.read()
                self.assertEqual(response.getheader("Cache-Control"), "no-store")
                if reply_headers is not None:
                    reply_headers.update(response.headers)
                if response.getheader("Content-Type").startswith("application/json"):
                    raw = json.loads(raw)
                return response.status, raw

    def settings(self, owner):
        status, data = self.request(owner, "GET", "/api/settings")
        self.assertEqual(status, 200)
        return data

    def test_theme_script_is_served_on_the_same_origin(self):
        with self.server():
            headers = {}
            status, body = self.request(None, "GET", "/theme.js", reply_headers=headers)
            self.assertEqual(status, 200)
            self.assertEqual(body, SERVICE["PORTAL_THEME"].read_bytes())
            self.assertEqual(headers["Content-Type"], "text/javascript; charset=utf-8")
            self.assertEqual(headers["X-Content-Type-Options"], "nosniff")
            self.assertIn("script-src 'self'", headers["Content-Security-Policy"])
            self.assertIn(b'src="/theme.js"', self.request(None, "GET", "/settings")[1])
            self.assertEqual(self.request(None, "POST", "/theme.js")[0], 405)

    def test_emoji_asset_ranges_require_device_auth(self):
        route_data = {
            "/api/device/emoji": bytes(range(256)) * 300,
            "/api/device/emoji-v2": bytes(reversed(range(256))) * 320,
        }
        assets = {}
        for route, data in route_data.items():
            assets[route] = self.directory / (route.rsplit("/", 1)[1] + ".bin")
            assets[route].write_bytes(data)
        with patch.dict(SERVICE["Handler"].execute.__globals__, {"EMOJI_ATLASES": assets}), self.server():
            for route, data in route_data.items():
                with self.subTest(route=route):
                    self.assertEqual(self.request(None, "GET", route)[0], 401)
                    self.assertEqual(self.request("owner-one", "GET", route)[0], 401)
                    self.assertEqual(self.request("device-one", "GET", route, origin=ORIGIN)[0], 403)
                    self.assertEqual(self.request("device-one", "POST", route)[0], 405)
                    self.assertEqual(self.request("device-one", "GET", route), (200, data))
                    self.assertEqual(self.request("device-one", "GET", route + "?offset=123&length=32768"),
                                     (200, data[123:32891]))
                    self.assertEqual(self.request("device-one", "GET", route + "?offset=0&length=0")[0], 416)
                    self.assertEqual(self.request("device-one", "GET", route + "?offset=0&length=65537")[0], 416)
                    self.assertEqual(self.request("device-one", "GET", route + "?offset=90000&length=1")[0], 416)
                    self.assertEqual(self.request("device-one", "GET", route + "?offset=-1&length=2")[0], 400)
            self.assertEqual(self.request("device-one", "GET", "/api/device/emoji-v3")[0], 404)
            assets["/api/device/emoji-v2"].unlink()
            self.assertEqual(self.request("device-one", "GET", "/api/device/emoji-v2")[0], 503)
            self.assertEqual(self.request("device-one", "GET", "/api/device/emoji"),
                             (200, route_data["/api/device/emoji"]))

    def test_incomplete_client_does_not_create_unbounded_workers(self):
        entered = threading.Event()
        released = threading.Event()

        class SingleClientServer(SERVICE["Server"]):
            max_clients = 1

            def process_request_thread(self, request, address):
                entered.set()
                try:
                    super().process_request_thread(request, address)
                finally:
                    released.set()

        with self.server(server_type=SingleClientServer):
            with socket.create_connection(("127.0.0.1", self.port), timeout=3):
                self.assertTrue(entered.wait(3))
                with socket.create_connection(("127.0.0.1", self.port), timeout=3) as extra:
                    self.assertEqual(extra.recv(1), b"")
            self.assertTrue(released.wait(3))
            self.assertEqual(self.request(None, "GET", "/settings")[0], 200)

    def queue(self, owner, name, value):
        return self.request(owner, "POST", "/api/settings", {"setting": name, "value": value}, ORIGIN)

    def publish(self, device, values=VALUES, applied=None, saved=True):
        return self.request(device, "PUT", "/api/device/settings",
                            {"values": values, "applied": applied, "saved": saved})

    def test_role_separation_and_cross_device_ack(self):
        with self.server():
            self.assertEqual(self.request(None, "GET", "/api/settings")[0], 401)
            self.assertEqual(self.request("device-one", "GET", "/api/settings")[0], 401)
            self.assertEqual(self.request("owner-one", "GET", "/api/device/settings")[0], 401)
            self.assertEqual(self.request("owner-one", "GET", "/api/settings", secret=SECRETS["device-one"])[0], 401)
            code, page = self.request(None, "GET", "/settings")
            self.assertEqual(code, 200)
            self.assertIn(b'id="values"', page)
            self.assertIn(b'id="pair"', page)
            self.assertNotIn(SECRETS["owner-one"].encode(), page)
            one = dict(VALUES, volume=14)
            two = dict(VALUES, volume=91)
            self.assertEqual(self.publish("device-one", one)[0], 200)
            self.assertEqual(self.publish("device-two", two)[0], 200)
            self.assertEqual(self.settings("owner-one")["values"], one)
            self.assertEqual(self.settings("owner-two")["values"], two)
            _, queued = self.queue("owner-one", "volume", 35)
            job = queued["pending"]
            self.assertEqual(self.request("device-one", "GET", "/api/device/settings"),
                             (200, dict(queued, **CAPABILITIES)))
            self.assertEqual(self.request("device-two", "GET", "/api/device/settings"),
                             (200, dict(pending=None, **CAPABILITIES)))
            self.assertEqual(self.publish("device-two", dict(two, volume=35), job["id"])[0], 409)
            self.assertEqual(self.settings("owner-two")["values"], two)
            self.assertEqual(self.settings("owner-one")["pending"], job)
            self.assertEqual(self.publish("device-one", one, job["id"])[0], 409)
            self.assertEqual(self.publish("device-one", dict(one, volume=35), job["id"])[0], 200)
            self.assertEqual(self.settings("owner-one")["last_result"], {"id": job["id"], "saved": True})

    def test_sleep_can_be_disabled_and_reported(self):
        with self.server():
            self.assertEqual(self.publish("device-one", VALUES)[0], 200)
            code, queued = self.queue("owner-one", "sleep", 0)
            self.assertEqual(code, 202)
            job = queued["pending"]["id"]
            self.assertEqual(self.publish("device-one", dict(VALUES, sleep=0), job)[0], 200)
            self.assertEqual(self.settings("owner-one")["values"]["sleep"], 0)
            self.assertEqual(self.queue("owner-one", "sleep", -1)[0], 400)

    def test_origin_json_and_target_boundaries(self):
        path = "/api/settings"
        data = {"setting": "brightness", "value": 55}
        with self.server():
            for origin in (None, "null", "http://settings.example.net:9444", ORIGIN + ".evil.example"):
                self.assertEqual(self.request("owner-one", "POST", path, data, origin)[0], 403)
            self.assertEqual(self.request("owner-one", "POST", path, data, ORIGIN,
                                          content="application/x-www-form-urlencoded")[0], 415)
            for bad_data in (dict(data, device_id="device-two"), dict(data, value=True), dict(data, value=101),
                             b'{"setting":"brightness","setting":"volume","value":70}'):
                self.assertEqual(self.request("owner-one", "POST", path, bad_data, ORIGIN)[0], 400)
            for bad_path in (path + "?device=device-two", path + "?user=owner-two&password=example",
                             ORIGIN + path, "/settings#user=owner-two"):
                self.assertEqual(self.request("owner-one", "GET", bad_path)[0], 404)
            self.assertEqual(self.request("device-one", "PUT", "/api/device/settings",
                                          {"values": VALUES, "applied": None, "saved": True}, ORIGIN)[0], 403)
            self.assertIsNone(self.settings("owner-one")["pending"])
            self.assertIsNone(self.settings("owner-two")["pending"])

    def test_snapshot_and_pending_survive_restart(self):
        with self.server():
            self.assertEqual(self.publish("device-one")[0], 200)
            code, first = self.queue("owner-one", "brightness", 55)
            self.assertEqual(code, 202)
            self.assertEqual(self.queue("owner-one", "brightness", 55), (202, first))
            self.assertEqual(self.queue("owner-one", "volume", 40)[0], 409)
        with self.server():
            self.assertEqual(self.settings("owner-one")["values"], VALUES)
            self.assertEqual(self.request("device-one", "GET", "/api/device/settings"),
                             (200, dict(first, **CAPABILITIES)))
            old_id = first["pending"]["id"]
            actual = dict(VALUES, brightness=55)
            self.assertEqual(self.publish("device-one", actual, old_id)[0], 200)
            _, second = self.queue("owner-one", "volume", 40)
            new_id = second["pending"]["id"]
            self.assertGreater(new_id, old_id)
            self.assertEqual(self.publish("device-one", VALUES, old_id, False)[0], 200)
            self.assertEqual(self.settings("owner-one")["last_result"], {"id": old_id, "saved": True})
            self.assertEqual(self.settings("owner-one")["values"], actual)
            self.assertEqual(self.settings("owner-one")["pending"], second["pending"])
            self.assertEqual(self.publish("device-one", actual, new_id, False)[0], 200)
        with self.server():
            result = self.settings("owner-one")
            self.assertIsNone(result["pending"])
            self.assertEqual(result["last_result"], {"id": new_id, "saved": False})
            self.assertEqual(self.publish("device-one", actual)[0], 200)
            self.assertEqual(self.settings("owner-one")["last_result"], result["last_result"])

    def test_parallel_owner_posts_keep_one_pending(self):
        with self.server(), concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            replies = list(pool.map(lambda number: self.queue("owner-one", "volume", number), (10, 20)))
            self.assertEqual(sorted(status for status, _ in replies), [202, 409])
            self.assertIn(self.settings("owner-one")["pending"]["value"], (10, 20))
            self.assertIsNone(self.settings("owner-two")["pending"])

    def test_pet_name_requires_device_support_and_survives_restart(self):
        current = dict(VALUES, pet_name="Луна Ёж 1")
        for invalid in ("", " Имя", "Имя ", "Имя  1", "Имя\n", "НеизвестныйИмя", "A-1", "é",
                        "A😀", "A\x00B", "A\u00a0B", "Ө", "007", "Zz 19", "Луна 1", 42, False, None):
            self.assertFalse(SERVICE["valid_setting"]("pet_name", invalid), repr(invalid))
        for valid in ("Я", "Ёж", "Луна Ёж", "Я" * 12):
            self.assertTrue(SERVICE["valid_setting"]("pet_name", valid), repr(valid))

        with self.server():
            self.assertEqual(self.queue("owner-one", "pet_name", "Ёж")[0], 409)
            self.assertEqual(self.publish("device-one")[0], 200)
            self.assertEqual(self.queue("owner-one", "pet_name", "Ёж")[0], 409)
            self.assertEqual(self.publish("device-one", dict(current, pet_name="А Б "))[0], 400)
            self.assertEqual(self.publish("device-one", dict(current, extra=5))[0], 400)
            self.assertEqual(self.publish("device-one", current)[0], 200)
            self.assertEqual(self.publish("device-two")[0], 200)
            self.assertEqual(self.settings("owner-one")["values"], current)
            self.assertEqual(self.settings("owner-two")["values"], VALUES)
            self.assertEqual(self.queue("owner-two", "pet_name", "Ёж")[0], 409)
            self.assertEqual(self.queue("owner-one", "pet_name", "A-1")[0], 400)
            self.assertEqual(self.queue("owner-one", "pet_name", "007")[0], 400)
            self.assertEqual(self.queue("owner-one", "pet_name", "Luna")[0], 400)
            code, queued = self.queue("owner-one", "pet_name", "Ёж")
            self.assertEqual(code, 202)
            job = queued["pending"]["id"]
            self.assertEqual(self.queue("owner-one", "pet_name", "Ёж"), (202, queued))

        with self.server():
            code, reply = self.request("device-one", "GET", "/api/device/settings")
            self.assertEqual(code, 200)
            self.assertEqual(reply["pending"], {"id": job, "setting": "pet_name", "value": "Ёж"})
            self.assertEqual(self.publish("device-one", VALUES, job)[0], 409)
            self.assertEqual(self.publish("device-one", current, job)[0], 409)
            updated = dict(current, pet_name="Ёж")
            self.assertEqual(self.publish("device-one", updated, job)[0], 200)
            self.assertEqual(self.settings("owner-one")["values"], updated)
            self.assertEqual(self.settings("owner-one")["last_result"], {"id": job, "saved": True})
            self.assertEqual(self.publish("device-one")[0], 200)
            self.assertEqual(self.queue("owner-one", "pet_name", "Другое имя")[0], 409)

    def test_alarm_snapshot_validation_and_pending_command(self):
        first = dict(hour=0, minute=0, days=0, volume=0, enabled=0)
        third = dict(hour=23, minute=59, days=127, volume=100, enabled=1)
        changed = dict(hour=6, minute=7, days=65, volume=42, enabled=1)
        snapshot = dict(VALUES, alarm_1=first, alarm_2=first, alarm_3=third)
        for bad in ([], 0, dict(first, extra=0), {"hour": 1}, dict(first, hour=24),
                    dict(first, minute=60), dict(first, volume=-1), dict(first, volume=101),
                    dict(first, enabled=True), dict(first, enabled=2), dict(first, days=128)):
            self.assertFalse(SERVICE["valid_setting"]("alarm_1", bad), repr(bad))

        with self.server():
            self.assertEqual(self.publish("device-one")[0], 200)
            self.assertEqual(self.queue("owner-one", "alarm_2", changed)[0], 409)
            self.assertEqual(self.publish("device-one", dict(VALUES, alarm_1=first))[0], 400)
            self.assertEqual(self.publish("device-one", dict(snapshot, alarm_3=dict(third, days=-1)))[0], 400)
            self.assertEqual(self.publish("device-one", snapshot)[0], 200)
            self.assertEqual(self.publish("device-two")[0], 200)
            self.assertEqual(self.settings("owner-one")["values"], snapshot)
            self.assertEqual(self.settings("owner-two")["values"], VALUES)
            self.assertEqual(self.queue("owner-two", "alarm_2", changed)[0], 409)
            self.assertEqual(self.queue("owner-one", "alarm_2", None)[0], 409)
            self.assertEqual(self.queue("owner-one", "alarm_4", changed)[0], 400)
            self.assertEqual(self.queue("owner-one", "alarm_2", dict(changed, volume=42.5))[0], 400)
            code, queued = self.queue("owner-one", "alarm_2", changed)
            self.assertEqual(code, 202)
            self.assertEqual(self.queue("owner-one", "alarm_2", changed), (202, queued))
            job = queued["pending"]["id"]

        with self.server():
            self.assertEqual(self.request("device-one", "GET", "/api/device/settings"),
                             (200, dict(queued, **CAPABILITIES)))
            self.assertEqual(self.publish("device-one", VALUES, job)[0], 409)
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 409)
            updated = dict(snapshot, alarm_2=changed)
            self.assertEqual(self.publish("device-one", updated, job)[0], 200)
            self.assertEqual(self.settings("owner-one")["values"], updated)
            self.assertEqual(self.settings("owner-one")["last_result"], {"id": job, "saved": True})

    def test_alarm_slots_clock_and_palette(self):
        alarm = dict(hour=6, minute=30, days=0, volume=70, enabled=1, date=20270228)
        snapshot = dict(VALUES, **{f"alarm_{slot}": None for slot in range(1, 21)})
        time_value = dict(year=2027, month=2, day=28, hour=6, minute=29)
        clock = dict(auto=1, by_city=1, quarters=12)
        palette = dict(eyes=0x123456, expression=0x654321, cheeks=0xabcdef,
                       background=0x010203, brows=0x112233)
        snapshot.update(clock=clock, clock_time=time_value, face_palette=palette, pet_shape="gift", pet_gender="female")
        for bad in (dict(alarm, date=20270229), dict(alarm, enabled=0), dict(alarm, days=1)):
            self.assertFalse(SERVICE["valid_setting"]("alarm_20", bad))
        self.assertFalse(SERVICE["valid_setting"]("clock_time", dict(time_value, day=30)))
        self.assertFalse(SERVICE["valid_setting"]("clock", dict(clock, quarters=57)))
        self.assertFalse(SERVICE["valid_setting"]("face_palette", dict(palette, eyes=0x1000000)))
        self.assertFalse(SERVICE["valid_setting"]("pet_shape", "gift"))
        self.assertFalse(SERVICE["valid_setting"]("pet_gender", "female"))
        with self.server():
            self.assertEqual(self.publish("device-one", snapshot)[0], 200)
            self.assertEqual(self.queue("owner-one", "clock_time", time_value)[0], 409)
            self.assertEqual(self.queue("owner-one", "alarm_20", alarm)[0], 202)
            job = self.request("device-one", "GET", "/api/device/settings")[1]["pending"]["id"]
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 409)
            snapshot["alarm_20"] = alarm
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 200)
            self.assertEqual(self.queue("owner-one", "alarm_20", None)[0], 202)
            job = self.request("device-one", "GET", "/api/device/settings")[1]["pending"]["id"]
            snapshot["alarm_20"] = None
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 200)
            snapshot["clock"] = dict(clock, auto=0)
            self.assertEqual(self.queue("owner-one", "clock", snapshot["clock"])[0], 202)
            job = self.request("device-one", "GET", "/api/device/settings")[1]["pending"]["id"]
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 200)
            self.assertEqual(self.queue("owner-one", "clock_time", time_value)[0], 202)
            job = self.request("device-one", "GET", "/api/device/settings")[1]["pending"]["id"]
            snapshot["clock_time"] = dict(time_value, minute=31)
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 409)
            snapshot["clock_time"] = dict(time_value, minute=30)
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 200)
            snapshot["face_palette"] = dict(palette, background=0x999999)
            self.assertEqual(self.queue("owner-one", "face_palette", snapshot["face_palette"])[0], 202)
            job = self.request("device-one", "GET", "/api/device/settings")[1]["pending"]["id"]
            self.assertEqual(self.publish("device-one", snapshot, job)[0], 200)

    def test_weather_place_snapshot_bounds_and_pending_command(self):
        place = dict(lat=5974, lon=3032, name="Санкт-Петербург", country="RU")
        legacy = dict(place, name="", country="")
        for bad in (None, {}, dict(place, extra="district"), dict(place, lat=-9001), dict(place, lon=18001),
                    dict(place, lat=59.74), dict(place, lon=True), dict(place, name=""),
                    dict(place, name="Я" * 33), dict(place, name="A\nB"), dict(place, name="A\x7fB"),
                    dict(place, name="A\x85B"), dict(place, name="A\ud800B"),
                    dict(place, country="ru"), dict(place, country="RUS"), dict(place, country=False)):
            self.assertFalse(SERVICE["valid_setting"]("weather_place", bad), repr(bad))
        edge = dict(place, lat=-9000, lon=18000, name="Я" * 32, country="")
        self.assertTrue(SERVICE["valid_setting"]("weather_place", edge))

        with self.server():
            headers = {}
            self.assertEqual(self.request(None, "GET", "/settings", reply_headers=headers)[0], 200)
            self.assertIn("connect-src 'self' https://photon.komoot.io;", headers["Content-Security-Policy"])
            self.assertEqual(self.publish("device-one")[0], 200)
            self.assertEqual(self.queue("owner-one", "weather_place", place)[0], 409)
            self.assertEqual(self.publish("device-one", dict(VALUES, weather_place=None))[0], 200)
            self.assertIsNone(self.settings("owner-one")["values"]["weather_place"])
            self.assertEqual(self.publish("device-two", dict(VALUES, weather_place=legacy))[0], 200)
            self.assertEqual(self.settings("owner-two")["values"]["weather_place"], legacy)
            self.assertEqual(self.queue("owner-one", "weather_place", legacy)[0], 400)
            self.assertEqual(self.queue("owner-one", "weather_place", None)[0], 400)
            code, queued = self.queue("owner-one", "weather_place", place)
            self.assertEqual(code, 202)
            job = queued["pending"]["id"]
            self.assertEqual(self.queue("owner-one", "weather_place", place), (202, queued))
            self.assertIsNone(self.settings("owner-two")["pending"])

        with self.server():
            self.assertEqual(self.request("device-one", "GET", "/api/device/settings"),
                             (200, dict(queued, **CAPABILITIES)))
            self.assertEqual(self.publish("device-one", dict(VALUES, weather_place=legacy), job)[0], 409)
            self.assertEqual(self.publish("device-one", VALUES, job)[0], 409)
            self.assertEqual(self.publish("device-one", dict(VALUES, weather_place=place), job)[0], 200)
            self.assertEqual(self.settings("owner-one")["values"]["weather_place"], place)
            self.assertEqual(self.settings("owner-one")["last_result"], {"id": job, "saved": True})

    def test_face_background_is_optional_read_only_rgb(self):
        with self.server():
            self.assertEqual(self.publish("device-one")[0], 200)
            self.assertNotIn("face_background", self.settings("owner-one")["values"])
            for value in (0, 0x32154A, 0xFF77C8, 0xFFFFFF):
                self.assertEqual(self.publish("device-one", dict(VALUES, face_background=value))[0], 200)
                self.assertEqual(self.settings("owner-one")["values"]["face_background"], value)
                self.assertEqual(self.queue("owner-one", "face_background", value)[0], 400)
            for value in (-1, 0x1000000, True, 0.5, "16777215", None):
                self.assertEqual(self.publish("device-one", dict(VALUES, face_background=value))[0], 400)
            self.assertEqual(self.settings("owner-one")["values"]["face_background"], 0xFFFFFF)
            self.assertIsNone(self.settings("owner-one")["pending"])

    def register_pair(self, device, code, origin=None):
        return self.request(device, "POST", "/api/device/pair", {"code": code}, origin)

    def pair(self, code, origin=ORIGIN, headers=None):
        replies = {}
        status, _ = self.request(None, "POST", "/api/pair", {"code": code}, origin,
                                 headers=headers, reply_headers=replies)
        return status, replies.get("Set-Cookie")

    def test_browser_cookie_pairing_persists_and_targets_only_bound_device(self):
        code = "1234-ABCD-EFGH"
        other_code = "7890-JKMN-PQRS"
        accounts = SERVICE["Accounts"]({}, self.devices)
        with self.server(accounts):
            unknown = {}
            self.assertEqual(self.request(None, "GET", "/api/settings", reply_headers=unknown)[0], 401)
            self.assertNotIn("WWW-Authenticate", unknown)
            self.assertEqual(self.request("owner-one", "GET", "/api/settings")[0], 401)
            self.assertEqual(self.register_pair("owner-one", code)[0], 401)
            self.assertEqual(self.register_pair("device-one", code, ORIGIN)[0], 403)
            self.assertEqual(self.register_pair("device-one", code), (200, {"origin": ORIGIN}))
            self.assertEqual(self.register_pair("device-two", code)[0], 409)
            self.assertEqual(self.register_pair("device-two", other_code)[0], 200)
            self.assertEqual(self.pair(code, "https://example.net"), (403, None))
            self.assertEqual(self.request(None, "POST", "/api/pair", {"code": code, "device": "device-two"}, ORIGIN)[0], 400)
            status, cookie = self.pair(code)
            self.assertEqual(status, 200)
            for attribute in ("__Host-petbox=", "Path=/", "Max-Age=31536000", "Secure", "HttpOnly", "SameSite=Strict"):
                self.assertIn(attribute, cookie)
            self.assertNotIn("Domain=", cookie)
            self.assertEqual(self.register_pair("device-one", code)[0], 200)
            self.assertEqual(self.pair(code), (404, None))
            other_status, other_cookie = self.pair(other_code)
            self.assertEqual(other_status, 200)
            self.assertNotEqual(other_cookie, cookie)
        with self.server(accounts):
            browser = {"Cookie": cookie.split(";", 1)[0]}
            other = {"Cookie": other_cookie.split(";", 1)[0]}
            for name, headers in (("device-one", browser), ("device-two", other)):
                self.assertEqual(self.request(None, "GET", "/api/settings", headers=headers)[1]["device_id"], name)
            self.assertEqual(self.request(None, "GET", "/api/device/settings", headers=browser)[0], 401)
            self.assertEqual(self.request(None, "POST", "/api/settings", {"setting": "volume", "value": 55},
                                          ORIGIN, headers=browser)[0], 202)
            self.assertIsNotNone(self.request(None, "GET", "/api/settings", headers=browser)[1]["pending"])
            self.assertIsNone(self.request(None, "GET", "/api/settings", headers=other)[1]["pending"])

    def test_pair_status_requires_confirmed_code_and_own_device(self):
        replaced = "1234-ABCD-EFGH"
        current = "7890-JKMN-PQRS"
        def path(code):
            digest = hashlib.sha256(code.encode("ascii")).hexdigest()
            return "/api/device/pair?digest=" + digest
        with self.server() as server:
            self.assertEqual(self.register_pair("device-one", replaced)[0], 200)
            self.assertEqual(self.register_pair("device-one", current)[0], 200)
            for code in (replaced, current):
                self.assertEqual(self.request("device-one", "GET", path(code)), (200, {"bound": False}))
            self.assertEqual(self.request(None, "GET", path(current))[0], 401)
            self.assertEqual(self.request("owner-one", "GET", path(current))[0], 401)
            self.assertEqual(self.request("device-one", "GET", path(current), origin=ORIGIN)[0], 403)
            self.assertEqual(self.pair(current)[0], 200)
            self.assertEqual(self.request("device-one", "GET", path(current)), (200, {"bound": True}))
            self.assertEqual(self.request("device-two", "GET", path(current)), (200, {"bound": False}))
            self.assertEqual(self.request("device-one", "GET", path(replaced)), (200, {"bound": False}))
            with server.store.database(write=True) as db:
                db.execute("UPDATE pairing_confirmations SET expires_at=0")
            self.assertEqual(self.request("device-one", "GET", path(current)), (200, {"bound": False}))

    def test_pairing_codes_expire_replace_and_redeem_once(self):
        expired = "1234-ABCD-EFGH"
        replaced = "7890-JKMN-PQRS"
        current = "AAAA-BBBB-CCCC"
        with self.server() as server, concurrent.futures.ThreadPoolExecutor(max_workers=2) as pool:
            self.assertEqual(self.register_pair("device-one", expired)[0], 200)
            with server.store.database(write=True) as db:
                db.execute("UPDATE pairing SET expires_at=0")
            self.assertEqual(self.pair(expired), (404, None))
            self.assertEqual(self.register_pair("device-one", "IIIJ-KKLK-PQRS")[0], 400)
            self.assertEqual(self.register_pair("device-one", replaced)[0], 200)
            self.assertEqual(self.register_pair("device-one", current)[0], 200)
            self.assertEqual(self.pair(replaced), (404, None))
            results = list(pool.map(self.pair, (current, current)))
            self.assertEqual(sorted(status for status, _ in results), [200, 404])
            cookie = next(cookie for status, cookie in results if status == 200)
            with server.store.database(write=True) as db:
                db.execute("UPDATE browser_sessions SET expires_at=0")
            browser = {"Cookie": cookie.split(";", 1)[0]}
            self.assertEqual(self.request(None, "GET", "/api/settings", headers=browser)[0], 401)


if __name__ == "__main__":
    unittest.main()
