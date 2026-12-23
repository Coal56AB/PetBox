"""HTTPS-сервис удалённых настроек PetBox."""

import base64
import contextlib
from datetime import datetime
import getpass
import hashlib
import hmac
import json
import re
import secrets
import sqlite3
import ssl
import sys
import time
from http.server import BaseHTTPRequestHandler
from http.cookies import CookieError, SimpleCookie
from pathlib import Path
from urllib.parse import urlsplit

from https_server import BoundedHttpServer as Server
from remote_firmware import FirmwareStore, FirmwareError, IMAGE_ROUTE


PORTAL_THEME = Path(__file__).resolve().parents[1] / "src" / "network" / "portal_theme.js"
EMOJI_DIRECTORY = Path(__file__).resolve().parents[1] / "src" / "display"
EMOJI_ATLASES = {
    "/api/device/emoji": EMOJI_DIRECTORY / "emoji18-v1.bin",
    "/api/device/emoji-v2": EMOJI_DIRECTORY / "emoji18-v2.bin",
}


SETTING_RANGES = {
    "brightness": (5, 100), "volume": (0, 100), "sensitivity": (0, 100),
    "sleep": (0, 30), "sounds": (0, 1), "dnd": (0, 1), "temperament": (0, 2),
}
PET_NAME_SETTING = "pet_name"
PET_GENDER = "pet_gender"
PET_NAME_LEGACY = re.compile(r"[A-Za-z0-9А-Яа-яЁё]+(?: [A-Za-z0-9А-Яа-яЁё]+)*")
PET_NAME = re.compile(r"[А-Яа-яЁё]+(?: [А-Яа-яЁё]+)*")
LEGACY_ALARMS = {"alarm_1", "alarm_2", "alarm_3"}
ALARM_SETTINGS = {f"alarm_{slot}" for slot in range(1, 21)}
ALARM_RANGES = {"hour": (0, 23), "minute": (0, 59), "days": (0, 127),
                "volume": (0, 100), "enabled": (0, 1)}
CLOCK_SETTING = "clock"
CLOCK_TIME = "clock_time"
CLOCK_RANGES = {"auto": (0, 1), "by_city": (0, 1), "quarters": (-48, 56)}
CLOCK_TIME_RANGES = {"year": (2000, 2099), "month": (1, 12), "day": (1, 31),
                     "hour": (0, 23), "minute": (0, 59)}
WEATHER_SETTING = "weather_place"
WEATHER_KEYS = {"lat", "lon", "name", "country"}
WEATHER_NAME_INVALID = re.compile(r"[\x00-\x1f\x7f-\x9f\ud800-\udfff]")
COUNTRY_CODE = re.compile(r"[A-Z]{2}")
FACE_BACKGROUND = "face_background"
FACE_PALETTE = "face_palette"
PALETTE_KEYS = {"eyes", "expression", "cheeks", "background", "brows"}
PET_SHAPE = "pet_shape"
OPTIONAL_SETTINGS = ALARM_SETTINGS | {PET_NAME_SETTING, WEATHER_SETTING, CLOCK_SETTING, CLOCK_TIME, FACE_PALETTE}
DEVICE_ID = re.compile(r"[A-Za-z0-9_-]{1,36}")
OWNER_NAME = re.compile(r"[A-Za-z0-9._-]{1,48}")
PASSWORD_HASH = re.compile(r"pbkdf2_sha256\$600000\$([a-f0-9]{32})\$([a-f0-9]{64})")
HASH_ROUNDS = 600_000
SAFE_ID = (1 << 53) - 1
MAX_JSON = 4096
PAIR_CODE = re.compile(r"[0-9A-HJKMNP-TV-Z]{4}(?:-[0-9A-HJKMNP-TV-Z]{4}){2}")
PAIR_SECONDS = 5 * 60
SESSION_TOKEN = re.compile(r"[A-Za-z0-9_-]{43}")
SESSION_COOKIE = "__Host-petbox"
SESSION_SECONDS = 365 * 24 * 60 * 60


class RequestError(Exception):
    def __init__(self, status, code):
        super().__init__(code)
        self.status = status
        self.code = code


def fail(status, code):
    raise RequestError(status, code)


def json_object(pairs):
    result = {}
    for key, value in pairs:
        if key in result:
            raise ValueError("Повтор поля JSON")
        result[key] = value
    return result


def make_hash(password):
    salt = secrets.token_bytes(16)
    digest = hashlib.pbkdf2_hmac("sha256", password.encode("utf-8"), salt, HASH_ROUNDS)
    return f"pbkdf2_sha256${HASH_ROUNDS}${salt.hex()}${digest.hex()}"


def owner_hash(password, salt):
    return hashlib.pbkdf2_hmac("sha256", password, salt, HASH_ROUNDS)


def valid_integer(value, bounds):
    return type(value) is int and bounds[0] <= value <= bounds[1]


def valid_weather(value, allow_legacy):
    if value is None:
        return allow_legacy
    if not isinstance(value, dict) or value.keys() != WEATHER_KEYS:
        return False
    name, country = value["name"], value["country"]
    return (valid_integer(value["lat"], (-9000, 9000)) and valid_integer(value["lon"], (-18000, 18000)) and
            isinstance(name, str) and (allow_legacy or bool(name)) and WEATHER_NAME_INVALID.search(name) is None and
            len(name.encode("utf-8")) <= 64 and
            isinstance(country, str) and (not country or COUNTRY_CODE.fullmatch(country) is not None))


def date_value(value):
    if not valid_integer(value, (20000101, 20991231)):
        return False
    try:
        datetime(value // 10000, value // 100 % 100, value % 100)
        return True
    except ValueError:
        return False


def valid_alarm(setting, value):
    if value is None:
        return True
    if not isinstance(value, dict):
        return False
    if value.keys() == ALARM_RANGES.keys():
        return setting in LEGACY_ALARMS and all(valid_integer(value[key], bounds)
                                                for key, bounds in ALARM_RANGES.items())
    if value.keys() != ALARM_RANGES.keys() | {"date"} or not all(
            valid_integer(value[key], bounds) for key, bounds in ALARM_RANGES.items()):
        return False
    date = value["date"]
    return type(date) is int and (date == 0 or value["enabled"] == 1 and value["days"] == 0 and date_value(date))


def valid_clock_time(value):
    if not isinstance(value, dict) or value.keys() != CLOCK_TIME_RANGES.keys() or not all(
            valid_integer(value[key], bounds) for key, bounds in CLOCK_TIME_RANGES.items()):
        return False
    try:
        datetime(**value)
        return True
    except ValueError:
        return False


def valid_setting(setting, value, snapshot=False):
    if not isinstance(setting, str):
        return False
    if setting == PET_NAME_SETTING:
        pattern = PET_NAME_LEGACY if snapshot else PET_NAME
        return isinstance(value, str) and len(value) <= 12 and pattern.fullmatch(value) is not None
    if setting == PET_GENDER:
        return snapshot and value in ("male", "female")
    if setting == WEATHER_SETTING:
        return valid_weather(value, snapshot)
    if setting == FACE_BACKGROUND:
        return snapshot and valid_integer(value, (0, 0xFFFFFF))
    if setting == FACE_PALETTE:
        return (isinstance(value, dict) and value.keys() == PALETTE_KEYS and
                all(valid_integer(color, (0, 0xFFFFFF)) for color in value.values()))
    if setting == PET_SHAPE:
        return snapshot and value in ("standard", "gift")
    if setting in ALARM_SETTINGS:
        return valid_alarm(setting, value)
    if setting == CLOCK_SETTING:
        return (isinstance(value, dict) and value.keys() == CLOCK_RANGES.keys() and
                all(valid_integer(value[key], bounds) for key, bounds in CLOCK_RANGES.items()))
    if setting == CLOCK_TIME:
        return (snapshot and value is None) or valid_clock_time(value)
    bounds = SETTING_RANGES.get(setting)
    return bounds is not None and valid_integer(value, bounds)


def valid_snapshot(values):
    if not isinstance(values, dict) or not SETTING_RANGES.keys() <= values.keys():
        return False
    alarms = ALARM_SETTINGS.intersection(values)
    if alarms:
        if alarms == ALARM_SETTINGS:
            if any(values[key] is not None and (not isinstance(values[key], dict) or "date" not in values[key])
                   for key in alarms):
                return False
        elif alarms != LEGACY_ALARMS or any(not isinstance(values[key], dict) or "date" in values[key]
                                            for key in alarms):
            return False
    return ((CLOCK_SETTING in values) == (CLOCK_TIME in values) and
            (FACE_PALETTE in values) == (PET_SHAPE in values) and
            all(valid_setting(key, value, snapshot=True) for key, value in values.items()))


def matches_setting(setting, value, values):
    if setting not in values:
        return False
    if setting == CLOCK_TIME and values[setting] is not None:
        return abs((datetime(**values[setting]) - datetime(**value)).total_seconds()) <= 60
    return values[setting] == value


def validate_origin(origin):
    parsed = urlsplit(origin)
    host = parsed.hostname
    if parsed.scheme != "https" or not host or parsed.username is not None:
        raise ValueError("Ожидается HTTPS origin")
    port = parsed.port
    name = f"[{host}]" if ":" in host else host
    canonical = f"https://{name}" + (f":{port}" if port not in (None, 443) else "")
    if not host.isascii() or origin != canonical:
        raise ValueError("Ожидается точный HTTPS origin без пути")
    return canonical


class Accounts:
    def __init__(self, owners, devices):
        self.tokens = {}
        self.owners = {}
        for device, device_config in devices.items():
            token = device_config["token"]
            if not DEVICE_ID.fullmatch(device) or not isinstance(token, str) or not 1 <= len(token.encode()) <= 96:
                raise ValueError("Неверная учетная запись устройства")
            self.tokens[device] = token.encode("utf-8")
        if len(set(self.tokens.values())) != len(self.tokens):
            raise ValueError("Токены устройств должны различаться")
        devices_owned = set()
        for name, owner_config in owners.items():
            device = owner_config["device_id"]
            matched = PASSWORD_HASH.fullmatch(owner_config["password_hash"])
            if (not OWNER_NAME.fullmatch(name) or name in self.tokens or not matched or
                    device not in self.tokens or device in devices_owned):
                raise ValueError("Неверная учетная запись владельца")
            salt, digest = map(bytes.fromhex, matched.groups())
            if hmac.compare_digest(owner_hash(self.tokens[device], salt), digest):
                raise ValueError("Пароль владельца и токен устройства должны различаться")
            self.owners[name] = (device, salt, digest)
            devices_owned.add(device)
        if not self.tokens:
            raise ValueError("Нужно зарегистрировать хотя бы одно устройство")

    def authenticate(self, authorization, role):
        scheme, _, encoded = authorization.partition(" ")
        if scheme.lower() != "basic" or not encoded or len(encoded) > 1024:
            return None
        try:
            name, marker, password = base64.b64decode(encoded, validate=True).partition(b":")
            name = name.decode("ascii")
        except ValueError:
            return None
        if not marker or not password:
            return None
        if role == "device":
            token = self.tokens.get(name)
            valid = hmac.compare_digest(token if token is not None else bytes(32), password)
            return name if token is not None and valid else None
        if not self.owners:
            return None
        device, salt, digest = self.owners.get(name, (None, bytes(16), bytes(32)))
        return device if hmac.compare_digest(owner_hash(password, salt), digest) else None


class SettingsStore:
    def __init__(self, directory):
        self.notify_settings = None
        directory.mkdir(parents=True, exist_ok=True)
        self.path = directory / "remote_settings.sqlite3"
        with contextlib.closing(sqlite3.connect(self.path, isolation_level=None)) as db:
            db.execute("PRAGMA journal_mode=WAL")
            db.executescript("""
                BEGIN IMMEDIATE;
                CREATE TABLE IF NOT EXISTS snapshots (
                    device TEXT PRIMARY KEY, values_json TEXT NOT NULL, updated_at INTEGER NOT NULL,
                    ack_id INTEGER, saved INTEGER
                );
                CREATE TABLE IF NOT EXISTS pending (
                    id INTEGER PRIMARY KEY AUTOINCREMENT, device TEXT NOT NULL UNIQUE,
                    setting TEXT NOT NULL, value INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS pairing (
                    code_hash TEXT PRIMARY KEY, device TEXT NOT NULL, expires_at INTEGER NOT NULL,
                    consumed INTEGER NOT NULL CHECK(consumed IN (0,1))
                );
                CREATE UNIQUE INDEX IF NOT EXISTS pairing_active_device ON pairing(device) WHERE consumed=0;
                CREATE TABLE IF NOT EXISTS pairing_confirmations (
                    code_hash TEXT PRIMARY KEY, device TEXT NOT NULL, expires_at INTEGER NOT NULL
                );
                CREATE TABLE IF NOT EXISTS browser_sessions (
                    token_hash TEXT PRIMARY KEY, device TEXT NOT NULL, expires_at INTEGER NOT NULL
                );
                COMMIT;
            """)
        self.firmware = FirmwareStore(self.database)

    @contextlib.contextmanager
    def database(self, write=False):
        with contextlib.closing(sqlite3.connect(self.path, isolation_level=None)) as db:
            db.row_factory = sqlite3.Row
            with db:
                db.execute("BEGIN IMMEDIATE" if write else "BEGIN")
                yield db

    def register_pair(self, device, code):
        digest = hashlib.sha256(code.encode("ascii")).hexdigest()
        now = int(time.time())
        with self.database(write=True) as db:
            db.execute("DELETE FROM pairing WHERE expires_at<=?", (now,))
            db.execute("DELETE FROM pairing_confirmations WHERE expires_at<=?", (now,))
            current = db.execute("SELECT device FROM pairing WHERE code_hash=?", (digest,)).fetchone()
            if current:
                if current["device"] != device:
                    fail(409, "pair_collision")
                return
            db.execute("UPDATE pairing SET consumed=1 WHERE device=? AND consumed=0", (device,))
            db.execute("DELETE FROM pairing_confirmations WHERE device=?", (device,))
            db.execute("INSERT INTO pairing(code_hash,device,expires_at,consumed) VALUES(?,?,?,0)",
                       (digest, device, now + PAIR_SECONDS))

    @staticmethod
    def confirm_pair(db, digest):
        # Подтверждение фиксируется только в транзакции успешной привязки.
        db.execute('''
            INSERT INTO pairing_confirmations(code_hash,device,expires_at)
            SELECT code_hash,device,expires_at FROM pairing WHERE code_hash=?
            ''', (digest,))
        db.execute("UPDATE pairing SET consumed=1 WHERE code_hash=?", (digest,))

    def pair_status(self, device, digest):
        with self.database() as db:
            row = db.execute(
                "SELECT 1 FROM pairing_confirmations WHERE code_hash=? AND device=? AND expires_at>?",
                (digest, device, int(time.time()))).fetchone()
            return row is not None

    def pair_browser(self, code, devices):
        digest = hashlib.sha256(code.encode("ascii")).hexdigest()
        token = secrets.token_urlsafe(32)
        token_hash = hashlib.sha256(token.encode("ascii")).hexdigest()
        now = int(time.time())
        with self.database(write=True) as db:
            current = db.execute("SELECT device FROM pairing WHERE code_hash=? AND consumed=0 AND expires_at>?",
                                 (digest, now)).fetchone()
            if current is None or current["device"] not in devices:
                fail(404, "pair_code")
            self.confirm_pair(db, digest)
            db.execute("DELETE FROM browser_sessions WHERE expires_at<=?", (now,))
            db.execute("INSERT INTO browser_sessions(token_hash,device,expires_at) VALUES(?,?,?)",
                       (token_hash, current["device"], now + SESSION_SECONDS))
        return token

    def browser_device(self, token):
        if not SESSION_TOKEN.fullmatch(token):
            return None
        digest = hashlib.sha256(token.encode("ascii")).hexdigest()
        with self.database() as db:
            row = db.execute("SELECT device FROM browser_sessions WHERE token_hash=? AND expires_at>?",
                             (digest, int(time.time()))).fetchone()
            return row["device"] if row else None

    @staticmethod
    def pending(db, device):
        row = db.execute("SELECT id,setting,value FROM pending WHERE device=?", (device,)).fetchone()
        if row is None:
            return None
        command = dict(row)
        if command["setting"] in OPTIONAL_SETTINGS:
            command["value"] = json.loads(command["value"])
        return command

    def status(self, device):
        with self.database() as db:
            row = db.execute("SELECT * FROM snapshots WHERE device=?", (device,)).fetchone()
            return {
                "device_id": device, "values": json.loads(row["values_json"]) if row else None,
                "updated_at": row["updated_at"] if row else None, "pending": self.pending(db, device),
                "last_result": {"id": row["ack_id"], "saved": bool(row["saved"])} if row and row["ack_id"] else None,
                "limits": SETTING_RANGES,
            }

    def next(self, device):
        with self.database() as db:
            return {"pending": self.pending(db, device), "supports_pet_name": True,
                    "supports_alarms": True, "supports_weather_place": True,
                    "supports_face_background": True, "supports_alarm_slots": True,
                    "supports_clock": True, "supports_face_palette": True, "supports_pet_gender": True}

    def queue(self, device, setting, value):
        with self.database(write=True) as db:
            if setting in OPTIONAL_SETTINGS:
                row = db.execute("SELECT values_json FROM snapshots WHERE device=?", (device,)).fetchone()
                snapshot = json.loads(row["values_json"]) if row else {}
                if setting not in snapshot:
                    fail(409, "unsupported_setting")
                if setting in ALARM_SETTINGS:
                    modern = ALARM_SETTINGS <= snapshot.keys()
                    if modern != (value is None or "date" in value):
                        fail(409, "unsupported_setting")
                if setting == CLOCK_TIME and snapshot[CLOCK_SETTING]["auto"]:
                    fail(409, "clock_automatic")
            current = self.pending(db, device)
            if current is not None:
                if current["setting"] == setting and current["value"] == value:
                    result = current
                else:
                    fail(409, "pending")
            else:
                # JSON сохраняет составные настройки и строковое имя в числовом столбце SQLite.
                stored_value = json.dumps(value, ensure_ascii=False) if setting in OPTIONAL_SETTINGS else value
                cursor = db.execute("INSERT INTO pending(device,setting,value) VALUES(?,?,?)",
                                    (device, setting, stored_value))
                if cursor.lastrowid > SAFE_ID:
                    fail(503, "id_exhausted")
                result = {"id": cursor.lastrowid, "setting": setting, "value": value}
        if self.notify_settings:
            self.notify_settings(device)
        return result

    def publish(self, device, values, applied, saved):
        with self.database(write=True) as db:
            previous = db.execute("SELECT ack_id,saved FROM snapshots WHERE device=?", (device,)).fetchone()
            if applied is None:
                ack = previous["ack_id"] if previous else None
                outcome = previous["saved"] if previous else None
            else:
                current = self.pending(db, device)
                if current is None or current["id"] != applied:
                    if previous and previous["ack_id"] == applied:
                        return
                    fail(409, "unknown_request")
                if saved and not matches_setting(current["setting"], current["value"], values):
                    fail(409, "value_mismatch")
                db.execute("DELETE FROM pending WHERE device=? AND id=?", (device, applied))
                ack, outcome = applied, saved
            db.execute("""
                INSERT INTO snapshots(device,values_json,updated_at,ack_id,saved) VALUES(?,?,?,?,?)
                ON CONFLICT(device) DO UPDATE SET values_json=excluded.values_json, updated_at=excluded.updated_at,
                    ack_id=excluded.ack_id, saved=excluded.saved
            """, (device, json.dumps(values), int(time.time()), ack, outcome))


class Handler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Content-Security-Policy",
                         "default-src 'none'; script-src 'self' 'unsafe-inline'; style-src 'unsafe-inline'; "
                         "connect-src 'self' https://photon.komoot.io; base-uri 'none'; frame-ancestors 'none'; form-action 'none'")
        super().end_headers()

    def respond(self, status, data, kind="application/json; charset=utf-8", role=None, session=None):
        if not isinstance(data, bytes):
            data = json.dumps(data, ensure_ascii=False, separators=(",", ":")).encode("utf-8")
        self.send_response(status)
        if status == 401 and role == "device":
            self.send_header("WWW-Authenticate", f'Basic realm="PetBox {role}", charset="UTF-8"')
        if session is not None:
            self.send_header("Set-Cookie", f"{SESSION_COOKIE}={session}; Path=/; Max-Age={SESSION_SECONDS}; "
                             "Secure; HttpOnly; SameSite=Strict")
        self.send_header("Content-Type", kind)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        if kind == "application/octet-stream":
            # Тайм-аут сокета ограничивает отдельный блок, а не передачу всего образа.
            block = 64 * 1024
            for offset in range(0, len(data), block):
                self.wfile.write(data[offset:offset + block])
        else:
            self.wfile.write(data)

    def body(self, fields):
        lengths = self.headers.get_all("Content-Length", [])
        if self.headers.get_all("Transfer-Encoding") or len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,4}", lengths[0]):
            fail(400, "bad_length")
        length = int(lengths[0])
        if length == 0 or length > MAX_JSON:
            fail(413, "body_size")
        if (len(self.headers.get_all("Content-Type", [])) != 1 or
                self.headers.get_content_type() != "application/json" or
                self.headers.get_content_charset() not in (None, "utf-8")):
            fail(415, "json_required")
        try:
            data = self.rfile.read(length)
            if len(data) != length:
                fail(400, "short_body")
            value = json.loads(data.decode("utf-8"), object_pairs_hook=json_object)
        except (ValueError, RecursionError):
            fail(400, "bad_json")
        if not isinstance(value, dict) or set(value) != fields:
            fail(400, "bad_fields")
        return value

    def execute(self, method, device):
        store = self.server.store
        route = self.path.partition("?")[0]
        if route in EMOJI_ATLASES:
            if self.headers.get_all("Origin"):
                fail(403, "device_origin")
            if method != "GET":
                fail(405, "method")
            query = self.path[len(route):]
            part = re.fullmatch(r"\?offset=([0-9]{1,10})&length=([0-9]{1,5})", query)
            if query and not part:
                fail(400, "bad_range")
            try:
                with EMOJI_ATLASES[route].open("rb") as file:
                    file.seek(0, 2)
                    size = file.tell()
                    offset, length = (int(part[1]), int(part[2])) if part else (0, size)
                    if not length or offset + length > size or part and length > 65536:
                        fail(416, "bad_range")
                    file.seek(offset)
                    data = file.read(length)
                    if len(data) != length:
                        fail(503, "asset_unavailable")
            except OSError:
                fail(503, "asset_unavailable")
            return self.respond(200, data, "application/octet-stream")
        if self.path == "/api/device/firmware":
            if self.headers.get_all("Origin"):
                fail(403, "device_origin")
            if method == "GET":
                return self.respond(200, store.firmware.next(device, self.server.origin))
            if method == "POST":
                body = self.body({"id", "status", "progress", "version", "failure", "variant"})
                store.firmware.report(device, **body)
                return self.respond(200, {})
        if self.path.startswith(IMAGE_ROUTE) and method == "GET":
            return self.respond(200, store.firmware.image(self.path[len(IMAGE_ROUTE):]), "application/octet-stream")
        if self.path == "/settings" and method == "GET":
            return self.respond(200, self.server.page, "text/html; charset=utf-8")
        if self.path == "/theme.js" and method == "GET":
            return self.respond(200, self.server.theme, "text/javascript; charset=utf-8")
        if self.path.startswith("/api/device/pair?") and method == "GET":
            if self.headers.get_all("Origin"):
                fail(403, "device_origin")
            digest = re.fullmatch(r"/api/device/pair\?digest=([a-f0-9]{64})", self.path)
            if not digest:
                fail(400, "bad_digest")
            return self.respond(200, {"bound": store.pair_status(device, digest[1])})
        if self.path in ("/api/pair", "/api/device/pair") and method == "POST":
            origins = self.headers.get_all("Origin", [])
            if self.path == "/api/device/pair":
                if origins:
                    fail(403, "device_origin")
            elif origins != [self.server.origin]:
                fail(403, "bad_origin")
            code = self.body({"code"})["code"]
            if not isinstance(code, str) or not PAIR_CODE.fullmatch(code):
                fail(400, "bad_code")
            if self.path == "/api/device/pair":
                store.register_pair(device, code)
                return self.respond(200, {"origin": self.server.origin})
            session = store.pair_browser(code, self.server.accounts.tokens)
            return self.respond(200, {}, session=session)
        if self.path == "/api/settings":
            if method == "GET":
                return self.respond(200, store.status(device))
            if method == "POST":
                if self.headers.get_all("Origin", []) != [self.server.origin]:
                    fail(403, "bad_origin")
                body = self.body({"setting", "value"})
                setting, value = body["setting"], body["value"]
                if not valid_setting(setting, value):
                    fail(400, "bad_setting")
                return self.respond(202, {"pending": store.queue(device, setting, value)})
        if self.path == "/api/device/settings":
            if method == "GET":
                return self.respond(200, store.next(device))
            if method == "PUT":
                if self.headers.get_all("Origin"):
                    fail(403, "device_origin")
                body = self.body({"values", "applied", "saved"})
                values, applied, saved = body["values"], body["applied"], body["saved"]
                if (not valid_snapshot(values) or
                        type(saved) is not bool or
                        (applied is not None and (type(applied) is not int or not 1 <= applied <= SAFE_ID))):
                    fail(400, "bad_snapshot")
                store.publish(device, values, applied, saved)
                return self.respond(200, {})
        fail(405, "method")

    def authenticate(self, role):
        authorization = self.headers.get_all("Authorization", [])
        if len(authorization) == 1:
            device = self.server.accounts.authenticate(authorization[0], role)
            if device:
                return device
        if role == "owner":
            cookies = SimpleCookie()
            try:
                cookies.load("; ".join(self.headers.get_all("Cookie", [])))
            except CookieError:
                return None
            session = cookies.get(SESSION_COOKIE)
            if session:
                device = self.server.store.browser_device(session.value)
                if device in self.server.accounts.tokens:
                    return device
        return None

    def dispatch(self, method):
        roles = {"/settings": None, "/theme.js": None, "/api/settings": "owner", "/api/device/settings": "device",
                 "/api/pair": None, "/api/device/pair": "device", "/api/device/firmware": "device"}
        roles.update(dict.fromkeys(EMOJI_ATLASES, "device"))
        path = self.path
        for route in (*EMOJI_ATLASES, "/api/device/pair"):
            if path.startswith(route + "?"):
                path = route
                break
        if path not in roles and not self.path.startswith(IMAGE_ROUTE):
            return self.respond(404, {"error": "not_found"})
        role = roles.get(path)
        try:
            device = self.authenticate(role) if role else None
            if role and device is None:
                return self.respond(401, {"error": "authorization"}, role=role)
            self.execute(method, device)
        except (RequestError, FirmwareError) as error:
            self.respond(error.status, {"error": error.code})
        except sqlite3.Error:
            self.respond(503, {"error": "storage"})

    def do_GET(self):
        self.dispatch("GET")

    def do_POST(self):
        self.dispatch("POST")

    def do_PUT(self):
        self.dispatch("PUT")


def main(path):
    path = Path(path).resolve()
    config = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=json_object)
    listen = config["listen"]
    origin = validate_origin(config["origin"])
    accounts = Accounts(config.get("owners", {}), config["devices"])
    store = SettingsStore(path.parent / config["data_dir"])
    tls = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    tls.minimum_version = ssl.TLSVersion.TLSv1_2
    tls.load_cert_chain(path.parent / listen["cert"], path.parent / listen["key"])
    with Server((listen.get("host", "127.0.0.1"), int(listen.get("port", 9444))), Handler) as server:
        server.accounts = accounts
        server.store = store
        server.origin = origin
        server.page = Path(__file__).with_suffix(".html").read_bytes()
        server.theme = PORTAL_THEME.read_bytes()
        server.socket = tls.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        try:
            server.serve_forever()
        except KeyboardInterrupt:
            pass


if __name__ == "__main__":
    if len(sys.argv) != 2:
        raise SystemExit("Использование: remote_settings.py <конфигурация.json> | --hash-password")
    if sys.argv[1] == "--hash-password":
        password = getpass.getpass("Пароль владельца: ")
        if not password or password != getpass.getpass("Повтор пароля: "):
            raise SystemExit("Пароли должны совпадать")
        print(make_hash(password))
    else:
        main(sys.argv[1])
