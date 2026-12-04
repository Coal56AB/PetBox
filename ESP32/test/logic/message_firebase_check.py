#!/usr/bin/env python3
"""Проверка правил PetBox в локальных эмуляторах Firebase Auth и RTDB."""

import base64
import hashlib
import io
import json
import urllib.error
import urllib.parse
import urllib.request
import uuid
import wave


AUTH = "http://127.0.0.1:9099"
DATABASE = "http://127.0.0.1:9000"
NAMESPACE = "demo-petbox-default-rtdb"


def request(url, method="GET", body=None, headers=None, status=200):
    headers = dict(headers or {})
    payload = None
    if method in ("PUT", "PATCH", "POST"):
        headers.setdefault("Content-Type", "application/json")
        if headers["Content-Type"] == "application/json":
            payload = json.dumps(body).encode()
        else:
            payload = urllib.parse.urlencode(body).encode()
    query = urllib.request.Request(url, data=payload, headers=headers, method=method)
    try:
        with urllib.request.urlopen(query, timeout=5) as reply:
            assert reply.status == status, (method, reply.status, status)
            return json.load(reply)
    except urllib.error.HTTPError as error:
        assert error.code == status, (method, error.code, status, error.read().decode())


def db_url(path, token=None):
    params = {"ns": NAMESPACE}
    if token and token != "owner":
        params["auth"] = token
    query = urllib.parse.urlencode(params)
    return f"{DATABASE}/{path}.json?{query}"


def db(path, token=None, method="GET", body=None, status=200):
    headers = {"Authorization": "Bearer owner"} if token == "owner" else None
    return request(db_url(path, token), method, body, headers, status)


def subscribe(path, token):
    query = urllib.request.Request(db_url(path, token), headers={"Accept": "text/event-stream"})
    return urllib.request.urlopen(query, timeout=5)


def next_event(reply):
    assert reply.headers.get_content_type() == "text/event-stream"
    fields = {}
    while True:
        raw = reply.readline()
        assert raw, "SSE disconnected"
        line = raw.decode().strip()
        if not line and fields:
            return fields["event"], json.loads(fields["data"])
        if line and not line.startswith(":"):
            field, _, value = line.partition(":")
            fields[field] = value.strip()


def sign_up():
    return request(f"{AUTH}/identitytoolkit.googleapis.com/v1/accounts:signUp?key=test", "POST", {
        "email": f"{uuid.uuid4().hex}@example.test",
        "password": uuid.uuid4().hex,
        "returnSecureToken": True
    })


def refresh(account):
    token = request(f"{AUTH}/securetoken.googleapis.com/v1/token?key=test", "POST", {
        "grant_type": "refresh_token",
        "refresh_token": account["refreshToken"]
    }, {"Content-Type": "application/x-www-form-urlencoded"})
    assert token["user_id"] == account["localId"]
    return token["id_token"]


def check_delivery(pair, first, second, outsider, pair_data):
    pending = f"pending/{pair}/second"
    message = pending + "/example"
    audio = f"payload/{pair}/second/example"
    block = audio + "/2/0"
    receipt = f"receipts/{pair}/second/example"
    db(pending, second, status=401)

    db("pairs/" + pair, first, "PATCH", {"first_consent": True, "revision": 1})
    db("pairs/" + pair, first, "PATCH", {"second_consent": True, "revision": 2}, 401)
    db("pairs/" + pair, second, "PATCH", {"second_consent": True, "revision": 2})
    db("pairs/" + pair, outsider, status=401)
    db("pairs/" + pair, first, "PATCH", {"second_uid": pair_data["first_uid"], "revision": 3}, 401)
    db(pending, None, status=401)
    db(pending, outsider, status=401)

    stream = io.BytesIO()
    with wave.open(stream, "wb") as file:
        file.setparams((1, 2, 16000, 0, "NONE", "not compressed"))
        file.writeframes(b"\0" * 32000)
    wav = stream.getvalue()
    blocks = [base64.b64encode(wav[offset:offset + 24576]).decode()
              for offset in range(0, len(wav), 24576)]
    proof = hashlib.sha256(wav).hexdigest()
    db(audio + "/2/79", first, "PUT", blocks[0], 401)
    db(block, first, "PUT", "A" * 32772, 401)
    db(block, first, "PUT", blocks[0])
    db(block, second, status=401)
    db(audio, first, status=401)
    metadata = {
        "version": 1, "id": "example", "type": "wish", "sender_id": "first",
        "recipient_id": "second", "created_at": 1, "revision": 2, "audio_id": "example",
        "duration_ms": 1000, "wav_bytes": len(wav), "sha256": proof
    }
    db(message, outsider, "PUT", metadata, 401)
    db(message, first, "PUT", dict(metadata, revision=1), 401)
    db(message, first, "PUT", dict(metadata, sender_id="second"), 401)
    db(message, first, "PUT", metadata, 401)
    db(audio + "/2/1", first, "PUT", blocks[1])
    with subscribe(pending, second) as listener:
        assert next_event(listener) == ("put", {"path": "/", "data": None})
        db(message, first, "PUT", metadata)
        assert next_event(listener) == ("put", {"path": "/example", "data": metadata})
    db(block, first, "PUT", blocks[0], 401)
    db(message, first, "PUT", metadata, 401)
    assert db(message, first) == metadata
    db(message, first, "DELETE", status=401)
    db(audio, first, "DELETE", status=401)
    db(audio, second, "DELETE", status=401)
    with subscribe(pending, second) as listener:
        assert next_event(listener) == ("put", {"path": "/", "data": {"example": metadata}})
    downloaded = hashlib.sha256()
    for index in range(len(blocks)):
        encoded = db(audio + f"/2/{index}", second)
        downloaded.update(base64.b64decode(encoded, validate=True))
    assert downloaded.hexdigest() == proof
    db(receipt, first, "PUT", 2, 401)
    db(receipt, second, "PUT", 1, 401)

    abandoned = f"payload/{pair}/second/abandoned"
    db(abandoned + "/2/0", first, "PUT", blocks[0])
    with subscribe("pairs/" + pair, first) as listener:
        active = dict(pair_data, first_consent=True, second_consent=True, revision=2)
        assert next_event(listener) == ("put", {"path": "/", "data": active})
        revoked = {"second_consent": False, "revision": 3}
        db("pairs/" + pair, second, "PATCH", revoked)
        assert next_event(listener) == ("patch", {"path": "/", "data": revoked})
    db(pending, second, status=401)
    db(block, second, status=401)
    db(receipt, second, "PUT", 3, 401)
    db(abandoned, first, "DELETE")
    assert db(abandoned, "owner") is None
    db("pairs/" + pair, second, "PATCH", {"second_consent": True, "revision": 4})
    assert db(message, second) == metadata
    assert db(block, second) == blocks[0]
    db(receipt, second, "PUT", 2, 401)
    db(receipt, second, "PUT", 4)
    db(audio, second, "DELETE")
    db(message, second, "DELETE")
    assert db(pending, second) is None
    assert db(receipt, first) == 4
    db(message, first, "PUT", dict(metadata, revision=4), 401)
    db(receipt, second, "DELETE", status=401)


def main():
    pair = uuid.uuid4().hex
    first, second, outsider = sign_up(), sign_up(), sign_up()
    pair_data = {
        "first": "first", "second": "second", "first_uid": first["localId"],
        "second_uid": second["localId"], "first_consent": False, "second_consent": False, "revision": 0
    }
    db("pairs/" + pair, first["idToken"], "PUT", pair_data, 401)
    db("pairs/" + pair, "owner", "PUT", pair_data)
    try:
        check_delivery(pair, first["idToken"], refresh(second), outsider["idToken"], pair_data)
    finally:
        for prefix in ("pairs", "pending", "payload", "receipts"):
            db(f"{prefix}/{pair}", "owner", "DELETE")
    print("Firebase Auth, SSE, ревизии пары, доступ, доставка и подтверждение проверены.")


if __name__ == "__main__":
    main()
