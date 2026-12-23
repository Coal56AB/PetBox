"""Хранение заданий подписанного OTA в общей базе удалённого доступа."""

import hashlib
import re
import secrets
import struct
import time
import zlib


MAX_IMAGE = 0x780000
SECTOR = 4096
SIGNATURE_BLOCK = 1216
MAX_JOB = (1 << 32) - 1
IMAGE_ROUTE = "/api/device/firmware/image/"
CAPABILITY = re.compile(r"[A-Za-z0-9_-]{43}")
VARIANTS = {"petbox", "petbox_gift"}
ACTIVE = ("waiting", "downloading", "restarting")
REPORT_TERMINAL = ("installed", "failed", "rollback")
TERMINAL = REPORT_TERMINAL + ("canceled",)


class FirmwareError(Exception):
    def __init__(self, status, code):
        super().__init__(code)
        self.status = status
        self.code = code


def image_description(image):
    """Проверка формата ESP32-S3, описания и целостности блока RSA Secure Boot V2.

    Доверие к ключу выпуска проверяет штатный OTA на колонке.
    """
    if not 2 * SECTOR <= len(image) <= MAX_IMAGE or len(image) % SECTOR:
        raise FirmwareError(400, "bad_firmware")
    if image[0] != 0xe9 or image[12:14] != b"\x09\x00" or image[32:36] != b"\x32\x54\xcd\xab":
        raise FirmwareError(400, "bad_firmware")
    digest = hashlib.sha256(image[:-SECTOR]).digest()
    signatures = image[-SECTOR:]
    for offset in range(0, 3 * SIGNATURE_BLOCK, SIGNATURE_BLOCK):
        block = signatures[offset:offset + SIGNATURE_BLOCK]
        if (block[:2] == b"\xe7\x02" and block[4:36] == digest and
                struct.unpack_from("<I", block, 1196)[0] == zlib.crc32(block[:1196])):
            break
    else:
        raise FirmwareError(400, "bad_firmware")
    try:
        version, variant, clock, date = [image[start:end].split(b"\0", 1)[0].decode("ascii")
                                        for start, end in ((48, 80), (80, 112), (112, 128), (128, 144))]
    except UnicodeError:
        raise FirmwareError(400, "bad_firmware") from None
    if variant not in VARIANTS or not (version and clock and date) or any(
            not value.isprintable() for value in (version, clock, date)):
        raise FirmwareError(400, "bad_firmware")
    fingerprint = image[176:180].hex()
    return f"{version} ({date} {clock}, {fingerprint})", variant


class FirmwareStore:
    def __init__(self, database):
        self.database = database
        with self.database(write=True) as db:
            db.execute("""
                CREATE TABLE IF NOT EXISTS firmware_devices (
                    device TEXT PRIMARY KEY, version TEXT NOT NULL, variant TEXT NOT NULL,
                    reported_at INTEGER NOT NULL
                )""")
            db.execute("""
                CREATE TABLE IF NOT EXISTS firmware_jobs (
                    id INTEGER PRIMARY KEY AUTOINCREMENT, device TEXT NOT NULL UNIQUE,
                    capability TEXT NOT NULL UNIQUE, version TEXT NOT NULL, variant TEXT NOT NULL,
                    size INTEGER NOT NULL, image BLOB, requested_at INTEGER NOT NULL,
                    status TEXT NOT NULL, progress INTEGER NOT NULL,
                    failure TEXT NOT NULL, reported_at INTEGER
                )""")

    def view(self, device):
        with self.database() as db:
            current = db.execute("SELECT version,variant,reported_at FROM firmware_devices WHERE device=?",
                                 (device,)).fetchone()
            job = db.execute("""
                SELECT id,version,variant,size,requested_at,status,progress,failure,reported_at
                FROM firmware_jobs WHERE device=?""", (device,)).fetchone()
            return {"current": dict(current) if current else None, "job": dict(job) if job else None}

    def queue(self, device, image):
        version, variant = image_description(image)
        with self.database(write=True) as db:
            current = db.execute("SELECT variant FROM firmware_devices WHERE device=?", (device,)).fetchone()
            if current and current["variant"] != variant:
                raise FirmwareError(400, "firmware_variant")
            job = db.execute("SELECT status FROM firmware_jobs WHERE device=?", (device,)).fetchone()
            if job and job["status"] in ACTIVE:
                raise FirmwareError(409, "firmware_pending")
            db.execute("DELETE FROM firmware_jobs WHERE device=?", (device,))
            cursor = db.execute("""
                INSERT INTO firmware_jobs(device,capability,version,variant,size,image,requested_at,status,progress,failure)
                VALUES(?,?,?,?,?,?,?,'waiting',0,'')""",
                (device, secrets.token_urlsafe(32), version, variant, len(image), image, int(time.time())))
            if cursor.lastrowid > MAX_JOB:
                raise FirmwareError(503, "unavailable")

    def next(self, device, origin):
        with self.database() as db:
            job = db.execute("SELECT id,capability,status FROM firmware_jobs WHERE device=?", (device,)).fetchone()
            if not job or job["status"] not in ACTIVE:
                return {"id": 0}
            return {"id": job["id"], "url": origin + IMAGE_ROUTE + job["capability"]}

    def cancel(self, device, id):
        if type(id) is not int or not 1 <= id <= MAX_JOB:
            raise FirmwareError(400, "bad_firmware_job")
        # Отмена и начало отдачи образа имеют одну транзакционную границу.
        with self.database(write=True) as db:
            cursor = db.execute("""
                UPDATE firmware_jobs SET status='canceled',image=NULL
                WHERE device=? AND id=? AND status='waiting'""", (device, id))
            if cursor.rowcount != 1:
                raise FirmwareError(409, "firmware_cancel_unavailable")

    def image(self, capability):
        if not CAPABILITY.fullmatch(capability):
            raise FirmwareError(404, "not_found")
        with self.database(write=True) as db:
            row = db.execute("SELECT image,status FROM firmware_jobs WHERE capability=?", (capability,)).fetchone()
            if not row or row["status"] not in ACTIVE or row["image"] is None:
                raise FirmwareError(404, "not_found")
            # После выдачи первых байтов отмена уже недоступна, даже до отчёта колонки.
            if row["status"] == "waiting":
                db.execute("UPDATE firmware_jobs SET status='downloading' WHERE capability=?", (capability,))
            return row["image"]

    def report(self, device, id, status, progress, version, failure, variant):
        if (type(id) is not int or not 0 <= id <= MAX_JOB or status not in ACTIVE + REPORT_TERMINAL or
                type(progress) is not int or not 0 <= progress <= 100 or
                not isinstance(version, str) or not 0 < len(version) <= 96 or not version.isascii() or
                not version.isprintable() or not isinstance(variant, str) or variant not in VARIANTS or
                not isinstance(failure, str) or len(failure) > 96 or
                (failure and (not failure.isascii() or not failure.isprintable())) or
                (id == 0 and status != "waiting")):
            raise FirmwareError(400, "bad_firmware_report")
        now = int(time.time())
        with self.database(write=True) as db:
            job = db.execute("SELECT id,status,progress,version,variant FROM firmware_jobs WHERE device=?",
                             (device,)).fetchone()
            # Запоздавший отчёт предыдущего задания не меняет ни новое задание, ни версию устройства.
            if id and (not job or job["id"] != id):
                return
            keep_installed = False
            if id:
                previous = job["status"]
                # Повторный отчёт после обрыва допустим. Подтверждённая установка может позднее откатиться.
                if previous in TERMINAL and not (previous == status or previous == "installed" and status == "rollback"):
                    return
                if previous in ACTIVE and status in ACTIVE and (
                        ACTIVE.index(status) < ACTIVE.index(previous) or
                        status == previous and progress < job["progress"]):
                    return
                if previous == status == "installed":
                    if progress != 100:
                        return
                    # Отчёт сохранённого идентификатора после USB сообщает текущую версию устройства.
                    keep_installed = True
                if status == "installed" and not keep_installed and (version, variant) != (job["version"], job["variant"]):
                    status, failure = "failed", "version_mismatch"
            db.execute("""
                INSERT INTO firmware_devices(device,version,variant,reported_at) VALUES(?,?,?,?)
                ON CONFLICT(device) DO UPDATE SET version=excluded.version,variant=excluded.variant,
                    reported_at=excluded.reported_at""", (device, version, variant, now))
            if not id or keep_installed:
                return
            db.execute("""
                UPDATE firmware_jobs SET status=?,progress=?,failure=?,reported_at=?,
                    image=CASE WHEN ? THEN NULL ELSE image END WHERE id=?""",
                (status, progress, failure, now, status in TERMINAL, id))
