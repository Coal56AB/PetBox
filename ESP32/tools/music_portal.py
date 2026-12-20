"""Веб-плеер владельца и HTTPS-очередь выбора композиции для PetBox."""

import argparse
import base64
import hmac
from http.server import BaseHTTPRequestHandler
import json
import logging
import os
from pathlib import Path
import re
import secrets
import ssl
import threading
import time
import warnings
from urllib.parse import parse_qs, urlsplit

from https_server import BoundedHttpServer
from music_assistant_login import MusicAssistantYandex
from music_cover import cover_url, fetch_cover
from music_resolve import match_artist_tracks, match_playlist, match_track, normalize
from music_vk import TRACK_ID as VK_ID, VKMusic, open_vk_mp3
from music_vk_relay import VKRelay
from music_vkapi import VKAPI
from music_yandex import MusicError, WARM_STREAM_SECONDS, YandexMusic, open_yandex_mp3, write_session, yandex_mp3_url


TOKEN = re.compile(r"[A-Za-z0-9._~-]{32,128}")
MAX_REVISION = (1 << 53) - 1
SELECTION_SECONDS = 120
DEVICE_CATALOG_SIZE = 100
DEVICE_PAGE_SIZE = 4
DEVICE_CATALOG_SECONDS = 60
DEVICE_COMMAND_HISTORY = 8
RESOLVE_TICKET_SECONDS = 120
RESOLVE_TICKET_LIMIT = 32


def basic(user, token):
    return b"Basic " + base64.b64encode(f"{user}:{token}".encode("ascii"))


def argument(params, name, maximum, default):
    values = params.get(name, [str(default)])
    if len(values) != 1 or not re.fullmatch(r"[0-9]{1,16}", values[0]) or int(values[0]) > maximum:
        raise MusicError(400, "invalid_query")
    return int(values[0])


def track_title(track):
    artist = " ".join((track.get("artist") or "").replace("\0", " ").split())
    title = " ".join((track.get("title") or "").replace("\0", " ").split()) or "Без названия"
    artist = artist.encode("utf-8")[:44].decode("utf-8", "ignore").rstrip()
    return " - ".join(filter(None, (artist, title))).encode("utf-8")[:95].decode("utf-8", "ignore")


def load_last_track(path, provider):
    if path is None:
        return None
    try:
        with path.open(encoding="utf-8") as file:
            data = json.loads(file.read(4096))
    except (OSError, ValueError):
        return None
    if not isinstance(data, dict):
        return None
    track_id, title, revision = (data.get(key) for key in ("track_id", "title", "revision"))
    playlist_id, duration = data.get("playlist_id"), data.get("duration_s")
    try:
        title_bytes = title.encode("utf-8") if isinstance(title, str) else b""
    except UnicodeError:
        return None
    track_pattern = VK_ID if provider == "vk" else re.compile(r"[0-9]{1,14}(?::[0-9]{1,14})?")
    playlist_pattern = VK_ID if provider == "vk" else re.compile(r"[0-9]{1,20}")
    if (not isinstance(track_id, str) or not track_pattern.fullmatch(track_id) or
            not 1 <= len(title_bytes) <= 95 or b"\0" in title_bytes or
            type(revision) is not int or not 1 <= revision <= MAX_REVISION or
            (playlist_id is not None and (not isinstance(playlist_id, str) or
                                          not playlist_pattern.fullmatch(playlist_id))) or
            (duration is not None and (type(duration) is not int or not 0 < duration <= 0xFFFFFFFF))):
        return None
    result = {"track_id": track_id, "title": title, "revision": revision,
              "playlist_id": playlist_id, "duration_s": duration}
    if "cover_source" in data:
        source = cover_url(data["cover_source"])
        image = data.get("cover_revision")
        result["cover_source"] = source
        result["cover_revision"] = (image if type(image) is int and 1 <= image <= revision else revision) if source else None
    return result


class MusicPortal(BoundedHttpServer):
    def __init__(self, address, provider, owner_token, device_token, vk=None, vk_relay=None,
                 last_yandex_path=None, last_vk_path=None):
        if not TOKEN.fullmatch(owner_token) or not TOKEN.fullmatch(device_token) or owner_token == device_token:
            raise ValueError("Music portal needs distinct owner and device tokens (32–128 URL-safe characters)")
        self.providers = {"yandex": provider}
        if vk is not None:
            self.providers["vk"] = vk
        self.vk_relay = vk_relay
        self.owner_auth = basic("owner", owner_token)
        self.device_auth = basic("petbox", device_token)
        self.page = Path(__file__).with_suffix(".html").read_bytes()
        self.lock = threading.Lock()
        self.last_track_paths = {"yandex": last_yandex_path, "vk": last_vk_path}
        self.last_tracks = {name: load_last_track(self.last_track_paths[name], name)
                            for name, source in self.providers.items()
                            if isinstance(source, VKAPI) or getattr(source, "session", None)}
        self.revision = max((track["revision"] for track in self.last_tracks.values() if track), default=0)
        self.selection = None
        self.expires = 0
        self.selection_provider = None
        self.selection_track_id = None
        self.selection_playlist = None
        self.relay_access = None
        self.cover_source = None
        self.cover_revision = None
        self.cover_cache = None
        self.cover_lock = threading.Lock()
        self.command_lock = threading.Lock()
        self.catalog_lock = threading.Lock()
        self.catalog = {}
        self.playlists = {}
        self.device_pending = False
        self.device_command = 0
        self.device_commands = {}
        self.resolve_tickets = {}
        self.provider_generation = dict.fromkeys(self.providers, 0)
        super().__init__(address, MusicHandler)

    def _resolve_track(self, track_id, provider):
        return self.providers[provider].stream(track_id)

    def _seek_track(self, track_id, provider, position_s):
        if self.vk_relay is None:
            raise MusicError(409, "seek_unavailable")
        if provider == "yandex" and isinstance(self.providers[provider], YandexMusic):
            self.providers[provider].discard_warmed_stream()
        track = self._resolve_track(track_id, provider)
        duration = track.get("duration_s")
        if (type(duration) is not int or not 0 < duration <= 0xFFFFFFFF or
                provider == "yandex" and not yandex_mp3_url(track["url"])):
            raise MusicError(409, "seek_unavailable")
        return dict(track, position_s=min(position_s, duration - 1))

    def _save_last_track(self, provider, selection):
        self.last_tracks[provider] = selection
        path = self.last_track_paths[provider]
        if path is not None:
            try:
                write_session(path, selection)
            except OSError:
                warnings.warn("Последний трек не записан на диск", RuntimeWarning)

    def select(self, track_id, provider="yandex", *, preserve_state=False, expected_revision=None,
               position_s=None, playlist=None, queue_total=None, restore_revision=None):
        with self.command_lock:
            with self.lock:
                if expected_revision is not None and self.revision != expected_revision:
                    raise MusicError(409, "selection_changed")
                remembered = self.last_tracks.get(provider) if restore_revision is not None else None
                restoring = (self.selection is None and remembered is not None and
                             remembered["track_id"] == track_id and remembered["revision"] == restore_revision and
                             remembered["duration_s"] is not None)
                if restore_revision is not None and not restoring:
                    raise MusicError(409, "selection_changed")
                if position_s is not None and not restoring:
                    if (not self.selection or not self.selection.get("seekable") or self.selection.get("queue_reset") or
                            self.selection_provider != provider or self.selection_track_id != track_id):
                        raise MusicError(409, "seek_unavailable")
            track = (self._resolve_track(track_id, provider) if position_s is None
                     else self._seek_track(track_id, provider, position_s))
            return self._publish_selection(track_id, provider, track, preserve_state=preserve_state,
                                           position_s=position_s, playlist=playlist, queue_total=queue_total,
                                           remembered=remembered if restoring else None)

    def _publish_selection(self, track_id, provider, track, *, preserve_state=False, position_s=None,
                           playlist=None, queue_total=None, remembered=None, prepared_revision=None):
        # Вызывается владельцем command_lock; до смены ревизии готовы URL и номер списка.
        if track.get("hls") and self.vk_relay is None:
            raise MusicError(503, "vk_hls_not_configured")
        yandex_mp3 = provider == "yandex" and yandex_mp3_url(track["url"])
        yandex_relay = yandex_mp3 and (track.get("yandex_mp3_relay") is True or bool(track.get("position_s")))
        if yandex_relay and self.vk_relay is None:
            raise MusicError(503, "yandex_relay_not_configured")
        title = track_title(track)
        playlist_id = None
        if playlist:
            with self.catalog_lock:
                items = self._playlist_items(provider)
                if playlist <= len(items):
                    playlist_id = items[playlist - 1][0]
        with self.lock:
            if prepared_revision is not None and (self.device_pending or self.revision != prepared_revision):
                raise MusicError(409, "selection_changed")
            self.revision = max(self.revision + 1, time.time_ns() // 1_000_000)
            self.selection = {"revision": self.revision, "url": track["url"], "title": title}
            if prepared_revision is not None:
                self.selection["prepared"] = True
            if queue_total:
                self.selection["queue_total"] = queue_total
            if preserve_state or position_s is not None:
                self.selection["preserve_state"] = True
            duration = track.get("duration_s")
            valid_duration = type(duration) is int and 0 < duration <= 0xFFFFFFFF
            if track.get("seekable") is True or (self.vk_relay and valid_duration and
                                                 (provider == "vk" or yandex_mp3)):
                self.selection["seekable"] = True
            if position_s is not None:
                resolved = track.get("position_s", position_s)
                if type(resolved) is not int or not 0 <= resolved <= 0xFFFFFFFF:
                    resolved = position_s
                self.selection["position_s"] = resolved
            source = cover_url(track.get("cover_url"))
            same_cover = (position_s is not None or prepared_revision is not None) and self.cover_source == source
            self.cover_source = source
            if remembered and source and remembered.get("cover_source") == source:
                self.cover_revision = remembered.get("cover_revision", remembered["revision"])
            elif not same_cover:
                self.cover_revision = self.revision if source else None
            if self.cover_source:
                self.selection["has_cover"] = True
            if valid_duration:
                self.selection["duration_s"] = duration
            self.selection_provider = provider
            self.selection_track_id = track_id
            self.selection_playlist = playlist
            relay_position = self.selection.get("position_s", 0) if provider == "vk" or yandex_relay else 0
            self.relay_access = None
            if track.get("hls") or relay_position or yandex_relay or (provider == "vk" and self.vk_relay):
                self.relay_access = {"code": secrets.token_urlsafe(32), "client": None,
                                     "position_s": relay_position, "hls": bool(track.get("hls")),
                                     "yandex": yandex_relay}
            self.expires = time.monotonic() + (WARM_STREAM_SECONDS if prepared_revision is not None else SELECTION_SECONDS)
            self._save_last_track(provider, {"track_id": track_id, "title": title, "revision": self.revision,
                                             "playlist_id": playlist_id, "duration_s": self.selection.get("duration_s"),
                                             "cover_source": source, "cover_revision": self.cover_revision})
            return {"revision": self.revision, "title": title}

    def _catalog(self, provider, playlist=None, *, missing_is_empty=False):
        with self.catalog_lock:
            try:
                if playlist is not None:
                    items = self._playlist_items(provider)
                    if playlist > len(items):
                        raise MusicError(404, "playlist_not_found")
                    playlist = items[playlist - 1][0]
                return self._load_catalog(provider, playlist)
            except MusicError as error:
                if missing_is_empty and error.status == 401:
                    return []
                raise

    def _load_catalog(self, provider, playlist):
        key = provider, playlist
        cached = self.catalog.get(key)
        if cached and cached[0] > time.monotonic():
            return cached[1]
        library = self.providers[provider].library(playlist, 0, DEVICE_CATALOG_SIZE)
        if playlist is None and provider not in self.playlists:
            self.playlists[provider] = [
                (item["id"], item["title"])
                for item in library["playlists"][:DEVICE_CATALOG_SIZE]
            ]
        tracks = [(track["id"], track_title(track)) for track in library["tracks"][:DEVICE_CATALOG_SIZE]]
        self.catalog[key] = time.monotonic() + DEVICE_CATALOG_SECONDS, tracks, library["tracks"]
        return tracks

    def _playlist_items(self, provider):
        # Номера списков остаются стабильными на протяжении сеанса аккаунта.
        if provider not in self.playlists:
            self._load_catalog(provider, None)
        return self.playlists[provider]

    @staticmethod
    def _selected_index(tracks, track_id):
        return next((index for index, (item_id, _title) in enumerate(tracks, 1)
                     if item_id == track_id), 0)

    def _device_provider(self, provider, require_session=False):
        source = self.providers.get(provider)
        if source is None or (require_session and not getattr(source, "session", None)):
            raise MusicError(401, "provider_login_required")
        return provider

    def device_providers(self):
        source = self.providers.get("vk")
        if isinstance(source, VKAPI):
            try:
                source.status()
            except MusicError:
                return {"yandex": bool(getattr(self.providers.get("yandex"), "session", None))}
            if source.session is None:
                return {"yandex": bool(getattr(self.providers.get("yandex"), "session", None))}
        return {name: bool(getattr(self.providers.get(name), "session", None))
                for name in ("yandex", "vk")}

    def device_disconnect(self, provider):
        self.disconnect(self._device_provider(provider))
        return {"state": "disconnected"}

    def device_login(self, name, begin):
        source = self.providers.get(name)
        if source is None:
            return {"state": "unavailable"}
        if name == "vk" and not isinstance(source, VKAPI):
            # Подключение токеном доступно для прежней конфигурации.
            return {"state": "connected" if source.status()["state"] == "connected" else "unavailable"}
        try:
            if begin:
                try:
                    return source.begin_login()
                except MusicError as error:
                    if error.code != "already_connected":
                        raise
            result = source.status()
        except MusicError as error:
            state = "unavailable" if error.code == "yandex_oauth_not_configured" else "failed"
            return {"state": state}
        if result["state"] == "pending" or (name == "vk" and result["state"] in
                                              ("failed", "loading", "code_required", "code_submitted")):
            return result
        return {"state": "connected" if result["state"] == "connected" else "expired"}

    def device_cancel_login(self, provider):
        source = self.providers.get(provider)
        if isinstance(source, (VKAPI, MusicAssistantYandex)):
            source.cancel_login()

    def device_submit_login_code(self, code):
        source = self.providers.get("vk")
        if not isinstance(source, VKAPI):
            return {"state": "unavailable"}
        return source.submit_code(code)

    @staticmethod
    def _device_page(items, first, selected):
        return {"first": first, "total": len(items), "selected": selected,
                "titles": [title for _item_id, title in items[first - 1:first - 1 + DEVICE_PAGE_SIZE]]}

    def device_playlists(self, first, provider):
        with self.lock:
            provider = self._device_provider(provider, require_session=True)
            selected = self.selection_playlist if self.selection_provider == provider else None
        with self.catalog_lock:
            items = self._playlist_items(provider)
        page = self._device_page(items, first, selected or 0)
        page["titles"] = [title.encode("utf-8")[:95].decode("utf-8", "ignore") for title in page["titles"]]
        return page

    def device_tracks(self, first, provider=None, playlist=None, *, warm=False):
        legacy = provider is None
        with self.lock:
            provider = self._device_provider(provider or self.selection_provider or "yandex",
                                             require_session=not legacy)
            track_id = (self.selection_track_id
                        if self.selection_provider == provider and self.selection_playlist == playlist else None)
            generation = self.provider_generation[provider]
        tracks = self._catalog(provider, playlist, missing_is_empty=legacy)
        source = self.providers[provider]
        warm_ready = prepared_ready = False
        if warm and isinstance(source, YandexMusic) and self.command_lock.acquire(blocking=False):
            try:
                with self.lock:
                    remembered = self.last_tracks.get(provider)
                    track = (self.selection_track_id if self.selection_provider == provider else
                             remembered["track_id"] if remembered else tracks[0][0] if tracks else None)
                    available = not self.device_pending and self.provider_generation[provider] == generation
                    prepared_ready = bool(available and self.selection_provider == provider and self.selection and
                                          self.selection.get("prepared") and self.expires > time.monotonic())
                if track is not None and available and not prepared_ready:
                    warm_ready = source.warm_stream(track)
                    if warm_ready:
                        warm_ready, prepared_ready = self._prepare_warmed_selection(provider, track)
            finally:
                self.command_lock.release()
        page = self._device_page(tracks, first, self._selected_index(tracks, track_id))
        if warm:
            page["warm_ready"] = warm_ready
            page["prepared_ready"] = prepared_ready
        return page

    def _prepare_warmed_selection(self, provider, track_id):
        with self.lock:
            if self.device_pending or self.selection_provider not in (None, provider):
                return True, False
            remembered = self.last_tracks.get(provider)
            current = self.selection if self.selection_provider == provider else None
            if not remembered or remembered["track_id"] != track_id:
                return True, False
            if current and (current.get("failed") or self.selection_track_id != track_id):
                return True, False
            if current and current.get("prepared") and self.expires > time.monotonic():
                return True, True
            revision = self.revision
            playlist = self.selection_playlist if current else None
            queue_total = current.get("queue_total") if current else None
        if remembered["playlist_id"] is not None:
            try:
                with self.catalog_lock:
                    items = self._playlist_items(provider)
                    playlist = self._selected_index(items, remembered["playlist_id"])
            except MusicError:
                return True, False
            if not playlist:
                return True, False
        track = self.providers[provider].take_warmed_stream(track_id)
        if track is None:
            return False, False
        try:
            self._publish_selection(track_id, provider, track, preserve_state=True,
                                    playlist=playlist, queue_total=queue_total, remembered=remembered,
                                    prepared_revision=revision)
            return False, True
        except MusicError:
            # Каталог сохраняется даже при отказе реле или более новой команде.
            return False, False

    def current_track(self, provider, revision):
        with self.lock:
            self._device_provider(provider, require_session=True)
            selected = self.selection if self.selection_provider == provider and self.selection else None
            if selected is None or selected.get("failed") or selected["revision"] != revision:
                selected = self.last_tracks.get(provider)
            if selected is not None and selected["revision"] != revision:
                selected = None
            return ({key: selected[key] for key in ("title", "duration_s")
                     if selected.get(key) is not None} if selected else None)

    def resolve_device_track(self, provider, query, kind="track"):
        normalized = query if kind == "playlist_id" else normalize(query)
        if not normalized:
            raise MusicError(400, "invalid_query")
        source = self.providers[provider]
        if isinstance(source, VKAPI) and not source.session:
            source.status()
        with self.lock:
            self._device_provider(provider, require_session=True)
            generation = self.provider_generation.get(provider, 0)
        playlist = None
        playlist_title = None
        if kind in ("playlist", "playlist_id"):
            state, track, playlist, playlist_title = self._resolve_playlist(provider, normalized, exact_id=kind == "playlist_id")
        else:
            state, track = self._resolve_track_query(provider, query, normalized)
        if state not in ("ready", "suggestion"):
            return {"state": state}
        with self.lock:
            if generation != self.provider_generation.get(provider, 0):
                raise MusicError(409, "provider_changed")
            now = time.monotonic()
            self.resolve_tickets = {ticket: entry for ticket, entry in self.resolve_tickets.items()
                                    if entry[0] > now}
            if len(self.resolve_tickets) >= RESOLVE_TICKET_LIMIT:
                del self.resolve_tickets[next(iter(self.resolve_tickets))]
            ticket = secrets.token_hex(16)
            self.resolve_tickets[ticket] = now + RESOLVE_TICKET_SECONDS, track["id"], playlist, provider
        result = {"state": state, "ticket": ticket, "artist": track["artist"], "title": track["title"]}
        if playlist_title is not None:
            result["playlist_title"] = playlist_title
        return result

    def _resolve_playlist(self, provider, query, *, exact_id=False):
        with self.catalog_lock:
            items = self._playlist_items(provider)
            if exact_id:
                ordinal = next((index for index, (playlist_id, _) in enumerate(items, 1)
                                if playlist_id == query), None)
                state = "ready" if ordinal is not None else "missing"
            else:
                state, ordinal = match_playlist(query, items)
            if ordinal is None:
                return state, None, None, None
            playlist_id, title = items[ordinal - 1]
            try:
                self._load_catalog(provider, playlist_id)
            except MusicError as error:
                if error.code == "playlist_not_found":
                    return "missing", None, None, None
                raise
            tracks = self.catalog[provider, playlist_id][2]
        if not tracks:
            return "missing", None, None, None
        return state, tracks[0], ordinal, title

    def _resolve_track_query(self, provider, query, normalized):
        with self.catalog_lock:
            self._load_catalog(provider, None)
            saved = self.catalog[provider, None][2]
        state, track = match_track(normalized, saved)
        if state == "missing":
            state, track = match_artist_tracks(normalized, saved)
        if state == "missing":
            source = self.providers[provider]
            remote = source.search(query, 0) if provider == "yandex" else source.library(None, 0, 20, query=query)
            state, track = match_track(normalized, remote["tracks"], artist_fallback=True)
            if provider == "yandex" and state in ("missing", "ambiguous_title"):
                artist_state, track = source.search_artist_track(query)
                state = "ambiguous" if artist_state == "missing" and state == "ambiguous_title" else artist_state
            elif state == "ambiguous_title":
                state = "ambiguous"
        return state, track

    def device_play(self, index=None, step=None, seek=None, shuffle=False, provider=None, playlist=None,
                    resolve_ticket=None, idle=False):
        explicit = provider is not None
        with self.lock:
            source = self.providers.get(provider)
            awaiting_vk = isinstance(source, VKAPI) and source.session is None
            provider = self._device_provider(provider or self.selection_provider or "yandex",
                                             require_session=explicit and not awaiting_vk)
            if self.device_pending:
                raise MusicError(409, "selection_pending")
            current = self.selection_track_id if self.selection_provider == provider else None
            remembered_playlist = None
            restore_revision = None
            if index is None and current is not None:
                playlist = self.selection_playlist
            last = self.last_tracks.get(provider)
            if current is None and step == 0 and last:
                current = last["track_id"]
                remembered_playlist = last["playlist_id"]
            if seek is not None:
                if explicit and self.selection is None and last and last["duration_s"] is not None:
                    current = last["track_id"]
                    remembered_playlist = last["playlist_id"]
                    restore_revision = last["revision"]
                elif (current is None or not self.selection or not self.selection.get("seekable") or
                      self.selection.get("queue_reset")):
                    raise MusicError(409, "seek_unavailable")
            if explicit and step == 0 and current is None:
                raise MusicError(409, "track_not_selected")
            track_id = None
            if resolve_ticket is not None:
                entry = self.resolve_tickets.get(resolve_ticket)
                if entry is None or entry[0] <= time.monotonic() or entry[3] != provider:
                    raise MusicError(404, "ticket_not_found")
                del self.resolve_tickets[resolve_ticket]
                track_id, playlist = entry[1:3]
            self.device_pending = True
            self.device_command += 1
            command = self.device_command
            self.device_commands[command] = {"state": "pending"}
            self.device_commands.pop(command - DEVICE_COMMAND_HISTORY, None)
            revision = self.revision
        worker = threading.Thread(target=self._device_play,
                                  args=(command, provider, current, revision, index, step, seek, shuffle,
                                        playlist, track_id, remembered_playlist, idle, restore_revision),
                                  daemon=True)
        try:
            worker.start()
        except RuntimeError:
            with self.lock:
                self.device_pending = False
                self.device_commands.pop(command, None)
            raise MusicError(503, "selection_unavailable") from None
        return command

    def device_play_status(self, command):
        with self.lock:
            status = self.device_commands.get(command)
        if status is None:
            raise MusicError(404, "command_not_found")
        return status

    def _device_play(self, command, provider, current, revision, index, step, seek, shuffle, playlist, track_id,
                     remembered_playlist, idle, restore_revision=None):
        status = {"state": "error", "error": "request_failed"}
        try:
            source = self.providers[provider]
            if isinstance(source, VKAPI):
                if source.session is None:
                    source.status()
                self._device_provider(provider, require_session=True)
            if remembered_playlist is not None:
                with self.catalog_lock:
                    items = self._playlist_items(provider)
                    playlist = next((number for number, (item_id, _) in enumerate(items, 1)
                                     if item_id == remembered_playlist), None)
            if track_id is None:
                selection = self._apply_device_play(provider, current, revision, index, step, seek, shuffle,
                                                    playlist, idle, restore_revision)
            else:
                selection = self.select(track_id, provider, expected_revision=revision, playlist=playlist)
            status = {"state": "ready", "revision": selection["revision"]}
        except MusicError as error:
            status = {"state": "error", "error": error.code}
        except (OSError, ValueError):
            pass
        finally:
            with self.lock:
                self.device_commands[command] = status
                self.device_pending = False

    def _select_device_track(self, track_id, title, provider, revision, playlist, queue_total=None,
                             preserve_state=False):
        try:
            return self.select(track_id, provider, expected_revision=revision, playlist=playlist,
                               queue_total=queue_total, preserve_state=preserve_state)
        except MusicError as error:
            logging.getLogger(__name__).warning("Track preparation failed: provider=%s status=%d code=%s",
                                                provider, error.status, error.code)
            if error.status != 404 and error.code != "full_mp3_not_available":
                raise
            with self.command_lock, self.lock:
                if self.revision != revision or not getattr(self.providers[provider], "session", None):
                    raise MusicError(409, "selection_changed") from None
                self.revision = max(self.revision + 1, time.time_ns() // 1_000_000)
                self.selection = {"revision": self.revision, "title": title, "failed": True}
                if queue_total:
                    self.selection["queue_total"] = queue_total
                self.selection_provider = provider
                self.selection_track_id = track_id
                self.selection_playlist = playlist
                self.relay_access = None
                self.cover_source = None
                self.cover_revision = None
                self.expires = time.monotonic() + SELECTION_SECONDS
                return {"revision": self.revision}

    def _prepare_queue_start(self, provider, revision, playlist, track_id, title):
        playlist_id = None
        if playlist is not None:
            with self.catalog_lock:
                playlist_id = self._playlist_items(provider)[playlist - 1][0]
        with self.command_lock, self.lock:
            if self.revision != revision or not getattr(self.providers[provider], "session", None):
                raise MusicError(409, "selection_changed")
            self._clear_selection(self.selection_provider or provider)
            self.revision = max(self.revision + 1, time.time_ns() // 1_000_000)
            self.selection = {"revision": self.revision, "title": title, "remembered": True, "queue_reset": True}
            self.selection_provider = provider
            self.selection_track_id = track_id
            self.selection_playlist = playlist
            self.expires = time.monotonic() + SELECTION_SECONDS
            self._save_last_track(provider, {"revision": self.revision, "track_id": track_id, "title": title,
                                             "playlist_id": playlist_id, "duration_s": None, "cover_source": None})
            return {"revision": self.revision}

    def _apply_device_play(self, provider, current, revision, index, step, seek, shuffle, playlist, idle,
                           restore_revision=None):
        if seek is not None:
            return self.select(current, provider, expected_revision=revision, position_s=seek, playlist=playlist,
                               restore_revision=restore_revision)
        if step == 0:
            if current is None:
                raise MusicError(409, "track_not_selected")
            with self.lock:
                selected = self.selection if self.selection_provider == provider else self.last_tracks.get(provider)
                title = selected["title"] if selected else "Без названия"
                queue_total = selected.get("queue_total") if selected else None
            return self._select_device_track(current, title, provider, revision, playlist,
                                             queue_total, preserve_state=True)
        tracks = self._catalog(provider, playlist)
        if shuffle and tracks:
            choices = [number for number, (item_id, _title) in enumerate(tracks, 1) if item_id != current]
            index = secrets.choice(choices) if choices else 1
        if step is not None:
            selected = self._selected_index(tracks, current)
            if not selected:
                index = 1 if step > 0 else len(tracks)
            else:
                index = (selected - 1 + step) % len(tracks) + 1
        if index is None or not 1 <= index <= len(tracks):
            raise MusicError(404, "track_not_found")
        track_id, title = tracks[index - 1]
        if idle:
            return self._prepare_queue_start(provider, revision, playlist, track_id, title)
        return self._select_device_track(track_id, title, provider, revision, playlist, len(tracks),
                                         preserve_state=step is not None or shuffle)

    def device_selection(self, after, client=None, provider=None, pending=False):
        with self.lock:
            now = time.monotonic()
            expired = self.expires <= now
            failed = self.selection is not None and self.selection.get("failed")
            if expired or self.selection_provider != provider or (failed and not pending):
                last = self.last_tracks.get(provider)
                if last and last["revision"] > after and getattr(self.providers[provider], "session", None):
                    result = {key: last[key] for key in ("revision", "title", "duration_s") if last[key] is not None}
                    if self.selection_provider == provider and self.selection_playlist is not None:
                        result["playlist"] = self.selection_playlist
                    if "cover_source" not in last or last["cover_source"]:
                        result.update(has_cover=True, cover_revision=last.get("cover_revision", last["revision"]))
                    return dict(result, provider=provider, remembered=True)
            if expired or self.revision <= after:
                return None
            if provider not in (None, "all", self.selection_provider):
                return None
            if (failed and (not pending or provider in (None, "all"))) or (
                    self.selection.get("queue_reset") and provider in (None, "all")):
                return None
            selection = self.selection if provider is None else dict(self.selection, provider=self.selection_provider)
            if selection.get("prepared"):
                # Возвращается остаток действующего срока, а не новый срок после опроса.
                remaining = max(1, min(WARM_STREAM_SECONDS, int(self.expires - now)))
                selection = dict(selection, prepared_ttl_s=remaining)
            if provider is not None and self.selection_playlist is not None:
                selection["playlist"] = self.selection_playlist
            if provider is not None and self.cover_revision is not None:
                selection["cover_revision"] = self.cover_revision
            if self.relay_access is None:
                return selection
            if self.relay_access["client"] is None:
                self.relay_access["client"] = client
            if client != self.relay_access["client"]:
                return None
            route = "yandex-audio" if self.relay_access["yandex"] else "vk-audio"
            url = f"{self.vk_relay.origin}/device/{route}/" + self.relay_access["code"]
            return dict(selection, url=url)

    def _cover_target(self, revision):
        if self.cover_source and revision in (self.revision, self.cover_revision) and self.expires > time.monotonic():
            return self.cover_source, None
        for provider, last in self.last_tracks.items():
            if (not last or revision not in (last["revision"], last.get("cover_revision")) or
                    not getattr(self.providers[provider], "session", None)):
                continue
            if "cover_source" not in last:
                return (None, last["track_id"]) if provider == "yandex" else None
            return (last["cover_source"], None) if last["cover_source"] else None
        return None

    def device_cover(self, revision):
        with self.cover_lock:
            with self.lock:
                target = self._cover_target(revision)
            if target is None:
                return None
            source, legacy_track = target
            if legacy_track is not None:
                try:
                    metadata = self.providers["yandex"].playback_metadata(legacy_track)
                    source = cover_url(metadata.get("cover_url"))
                except MusicError as error:
                    if error.status != 404:
                        raise MusicError(503, "cover_unavailable") from None
                with self.lock:
                    if self._cover_target(revision) != target:
                        return None
                    self._save_last_track("yandex", dict(self.last_tracks["yandex"], cover_source=source,
                                                         cover_revision=revision if source else None))
                    target = self._cover_target(revision)
                if target is None:
                    return None
            with self.lock:
                cached = self.cover_cache
                if cached is not None and cached[0] == source and self._cover_target(revision) == target:
                    return cached[1]
            cover = fetch_cover(source)
            with self.lock:
                if self._cover_target(revision) != target:
                    return None
                if cover:
                    self.cover_cache = source, cover
                    return cover
            raise MusicError(503, "cover_unavailable")

    def relay_source(self, code, client, *, yandex=False):
        with self.lock:
            access = self.relay_access
            if (self.expires <= time.monotonic() or access is None or access["client"] != client or
                    access["yandex"] != yandex or
                    not hmac.compare_digest(code, access["code"])):
                raise MusicError(404, "not_found")
            return self.selection["url"], access["position_s"], access["hls"]

    def _clear_selection(self, provider):
        if self.selection_provider is None or self.selection_provider == provider:
            self.revision += 1
        if self.selection_provider == provider:
            self.selection = None
            self.selection_provider = None
            self.selection_track_id = None
            self.selection_playlist = None
            self.relay_access = None
            self.cover_source = None
            self.cover_revision = None
            self.cover_cache = None
            self.expires = 0

    def disconnect(self, provider="yandex"):
        with self.command_lock:
            self.providers[provider].disconnect()
            self._invalidate_provider(provider)

    def import_token(self, token, provider="yandex"):
        with self.command_lock:
            account = self.providers[provider].import_token(token)
            self._invalidate_provider(provider)
            return account

    def _invalidate_provider(self, provider):
        with self.catalog_lock:
            for key in list(self.catalog):
                if key[0] == provider:
                    del self.catalog[key]
            self.playlists.pop(provider, None)
        with self.lock:
            self.provider_generation[provider] = self.provider_generation.get(provider, 0) + 1
            self.resolve_tickets = {ticket: entry for ticket, entry in self.resolve_tickets.items()
                                    if entry[3] != provider}
            self._save_last_track(provider, None)
            self._clear_selection(provider)


class MusicHandler(BaseHTTPRequestHandler):
    def log_message(self, _format, *_args):
        pass

    def _send(self, status, data=b"", media="application/json", challenge=False):
        self.send_response(status)
        self.send_header("Content-Type", media)
        self.send_header("Content-Length", str(len(data)))
        self.send_header("Cache-Control", "no-store")
        self.send_header("X-Content-Type-Options", "nosniff")
        self.send_header("Referrer-Policy", "no-referrer")
        self.send_header("X-Frame-Options", "DENY")
        self.send_header("Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; "
                         "style-src 'unsafe-inline'; connect-src 'self'; base-uri 'none'; frame-ancestors 'none'")
        if challenge:
            self.send_header("WWW-Authenticate", 'Basic realm="PetBox Music"')
        self.end_headers()
        if data:
            self.wfile.write(data)

    def _json(self, data, status=200):
        self._send(status, json.dumps(data, ensure_ascii=False).encode("utf-8"))

    def _authorized(self, device):
        expected = self.server.device_auth if device else self.server.owner_auth
        values = self.headers.get_all("Authorization", [])
        if len(values) != 1 or not hmac.compare_digest(values[0].encode("latin1"), expected):
            self._send(401, challenge=not device)
            return False
        return True

    def _query(self, query, allowed):
        if not query:
            return {}
        try:
            params = parse_qs(query, keep_blank_values=True, strict_parsing=True, max_num_fields=len(allowed))
        except ValueError:
            raise MusicError(400, "invalid_query") from None
        if set(params) - allowed or any(len(values) != 1 for values in params.values()):
            raise MusicError(400, "invalid_query")
        return params

    @staticmethod
    def _provider(name, allow_all=False):
        if name is None or name in ("yandex", "vk") or (allow_all and name == "all"):
            return name
        raise MusicError(400, "invalid_provider")

    def _body(self):
        lengths = self.headers.get_all("Content-Length", [])
        if (len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,3}", lengths[0]) or
                self.headers.get("Transfer-Encoding") or self.headers.get_content_type() != "application/json"):
            raise MusicError(400, "invalid_json_body")
        try:
            self.body_read = True
            obj = json.loads(self.rfile.read(int(lengths[0])))
        except (ValueError, UnicodeDecodeError):
            raise MusicError(400, "invalid_json_body") from None
        if not isinstance(obj, dict):
            raise MusicError(400, "invalid_json_body")
        return obj

    def _handle(self, post):
        route = urlsplit(self.path)
        media = re.fullmatch(r"/device/vk-audio/([A-Za-z0-9_-]{43})", route.path)
        if not post and media and not route.query:
            return self._audio(*self.server.relay_source(media[1], self.client_address[0]))
        media = re.fullmatch(r"/device/yandex-audio/([A-Za-z0-9_-]{43})", route.path)
        if not post and media and not route.query:
            source, position_s, _ = self.server.relay_source(media[1], self.client_address[0], yandex=True)
            audio = (self.server.vk_relay.seek_yandex_stream(source, position_s) if position_s
                     else open_yandex_mp3(source))
            return self._send_mp3_audio(audio, "yandex_stream_failed")
        device = route.path in ("/device/selection", "/device/cover", "/device/tracks", "/device/play",
                                "/device/providers", "/device/playlists", "/device/login", "/device/disconnect",
                                "/device/logincancel", "/device/logincode")
        if not self._authorized(device):
            return
        if not post and route.path == "/device/cover":
            query = self._query(route.query, {"revision"})
            cover = self.server.device_cover(argument(query, "revision", MAX_REVISION, 0))
            if cover:
                self._send(200, cover, "application/octet-stream")
            else:
                self._send(404)
        elif not post and route.path == "/device/selection":
            query = self._query(route.query, {"after", "provider", "pending"})
            provider = self._provider(query.get("provider", [None])[0], allow_all=True)
            selection = self.server.device_selection(argument(query, "after", MAX_REVISION, 0),
                                                     self.client_address[0], provider,
                                                     bool(argument(query, "pending", 1, 0)))
            self._json(selection) if selection is not None else self._send(204)
        elif post and route.path == "/device/logincode":
            body = self._body()
            code = body.get("code")
            if (route.query or set(body) != {"provider", "code"} or body["provider"] != "vk" or
                    not isinstance(code, str) or not re.fullmatch(r"[0-9]{6}", code)):
                raise MusicError(400, "invalid_login_code")
            self._json(self.server.device_submit_login_code(code))
        elif route.path == "/device/login" or (post and route.path in ("/device/disconnect", "/device/logincancel")):
            if post:
                body = self._body()
                if route.query or set(body) != {"provider"}:
                    raise MusicError(400, "invalid_query")
                provider = self._provider(body["provider"])
            else:
                query = self._query(route.query, {"provider"})
                provider = self._provider(query.get("provider", [None])[0])
            if provider is None:
                raise MusicError(400, "invalid_provider")
            if route.path == "/device/disconnect":
                self._json(self.server.device_disconnect(provider))
            elif route.path == "/device/logincancel":
                self.server.device_cancel_login(provider)
                self._send(204)
            else:
                self._json(self.server.device_login(provider, begin=post))
        elif not post and route.path == "/device/providers" and not route.query:
            self._json(self.server.device_providers())
        elif not post and route.path == "/device/playlists":
            query = self._query(route.query, {"first", "provider"})
            first = argument(query, "first", DEVICE_CATALOG_SIZE, 1)
            provider = self._provider(query.get("provider", [None])[0])
            if not first or provider is None:
                raise MusicError(400, "invalid_query")
            self._json(self.server.device_playlists(first, provider))
        elif not post and route.path == "/device/tracks":
            query = self._query(route.query, {"first", "provider", "playlist", "warm"})
            first = argument(query, "first", DEVICE_CATALOG_SIZE, 1)
            if not first:
                raise MusicError(400, "invalid_query")
            provider = self._provider(query.get("provider", [None])[0])
            playlist = argument(query, "playlist", DEVICE_CATALOG_SIZE, 0) if "playlist" in query else None
            if playlist is not None and (not playlist or provider is None):
                raise MusicError(400, "invalid_query")
            warm = argument(query, "warm", 1, 0)
            if "warm" in query and (warm != 1 or provider != "yandex" or first != 1 or playlist is not None):
                raise MusicError(400, "invalid_query")
            self._json(self.server.device_tracks(first, provider, playlist, warm=bool(warm)))
        elif not post and route.path == "/device/play":
            query = self._query(route.query, {"command"})
            command = argument(query, "command", MAX_REVISION, 0)
            if not command:
                raise MusicError(400, "invalid_query")
            self._json(self.server.device_play_status(command))
        elif post and route.path == "/device/play" and not route.query:
            command = self._body()
            if "provider" in command and command["provider"] is None:
                raise MusicError(400, "invalid_provider")
            provider = self._provider(command.pop("provider", None))
            index, step, seek = command.get("index"), command.get("step"), command.get("seek")
            playlist = command.get("playlist")
            if set(command) == {"index"} and type(index) is int and 1 <= index <= DEVICE_CATALOG_SIZE:
                ticket = self.server.device_play(index=index, provider=provider)
            elif provider is not None and set(command) == {"index", "playlist"}:
                if (type(index) is not int or not 1 <= index <= DEVICE_CATALOG_SIZE or
                        type(playlist) is not int or not 1 <= playlist <= DEVICE_CATALOG_SIZE):
                    raise MusicError(400, "invalid_track_command")
                ticket = self.server.device_play(index=index, provider=provider, playlist=playlist)
            elif (provider is not None and set(command) in ({"index", "idle"}, {"index", "idle", "playlist"})
                  and type(index) is int and index == 1 and command["idle"] is True
                  and ("playlist" not in command or (type(playlist) is int and 1 <= playlist <= DEVICE_CATALOG_SIZE))):
                ticket = self.server.device_play(index=index, provider=provider, playlist=playlist, idle=True)
            elif set(command) == {"step"} and type(step) is int and step in (-1, 0, 1):
                ticket = self.server.device_play(step=step, provider=provider)
            elif set(command) == {"seek"} and type(seek) is int and 0 <= seek <= 0xFFFFFFFF:
                ticket = self.server.device_play(seek=seek, provider=provider)
            elif provider is not None and set(command) == {"shuffle"} and command["shuffle"] is True:
                ticket = self.server.device_play(shuffle=True, provider=provider)
            elif provider is not None and set(command) == {"ticket"}:
                resolved = command["ticket"]
                if not isinstance(resolved, str) or not re.fullmatch(r"[a-f0-9]{32}", resolved):
                    raise MusicError(400, "invalid_track_command")
                ticket = self.server.device_play(provider=provider, resolve_ticket=resolved)
            else:
                raise MusicError(400, "invalid_track_command")
            self._send(202) if provider is None else self._json({"command": ticket}, 202)
        elif not post and route.path == "/":
            self._send(200, self.server.page, "text/html; charset=utf-8")
        elif not post and route.path == "/api/providers":
            self._json(list(self.server.providers))
        else:
            provider_route = re.fullmatch(r"/api/(yandex|vk)/([a-z]+)", route.path)
            if not provider_route or provider_route[1] not in self.server.providers:
                raise MusicError(404, "not_found")
            self._music(post, provider_route[1], provider_route[2], route.query)

    def _music(self, post, name, action, query_string):
        provider = self.server.providers[name]
        if not post and action == "status":
            self._json(provider.status())
        elif not post and action == "current":
            query = self._query(query_string, {"revision"})
            self._json(self.server.current_track(name, argument(query, "revision", MAX_REVISION, 0)))
        elif not post and action == "search":
            query = self._query(query_string, {"q", "page"})
            search = query.get("q", [""])[0].strip()
            if not 0 < len(search) <= 160:
                raise MusicError(400, "invalid_query")
            page = argument(query, "page", 100000 if name == "yandex" else 5000, 0)
            self._json(provider.search(search, page) if name == "yandex" else
                       provider.library(None, page * 20, 20, query=search))
        elif not post and action == "library":
            allowed = {"playlist", "offset", "limit"}
            if name == "vk":
                allowed.add("q")
            query = self._query(query_string, allowed)
            args = (query.get("playlist", [None])[0], argument(query, "offset", 100000, 0),
                    argument(query, "limit", 100, 50))
            search = query.get("q", [""])[0].strip()
            if len(search) > 160:
                raise MusicError(400, "invalid_query")
            self._json(provider.library(*args, query=search) if name == "vk" else provider.library(*args))
        elif post and action == "resolve" and not query_string:
            body = self._body()
            if set(body) == {"playlist_id"}:
                playlist_id = body["playlist_id"]
                ids = r"[0-9]{1,20}" if name == "yandex" else r"(?:-?[1-9][0-9]{0,18}_)?[1-9][0-9]{0,18}"
                if not isinstance(playlist_id, str) or not re.fullmatch(ids, playlist_id):
                    raise MusicError(400, "invalid_query")
                self._json(self.server.resolve_device_track(name, playlist_id, "playlist_id"))
            else:
                query = body.get("query")
                kind = body.get("kind", "track")
                if (set(body) - {"query", "kind"} or kind not in ("track", "playlist") or
                        not isinstance(query, str) or not 0 < len(query.strip()) <= 160):
                    raise MusicError(400, "invalid_query")
                self._json(self.server.resolve_device_track(name, query.strip(), kind))
        elif post and action == "login" and name == "yandex" and self._body() == {}:
            self._json(provider.begin_login())
        elif post and action == "import":
            self._json(self.server.import_token(self._body().get("token"), name))
        elif post and action == "disconnect" and self._body() == {}:
            self.server.disconnect(name)
            self._send(204)
        elif post and action == "play":
            self._json(self.server.select(self._body().get("id"), name))
        else:
            raise MusicError(404, "not_found")

    def _audio(self, source, position_s, hls):
        if not hls and not position_s:
            return self._send_mp3_audio(open_vk_mp3(source), "vk_track_unavailable")
        relay = self.server.vk_relay
        audio = relay.seek_stream(source, hls, position_s) if position_s else relay.stream(source)
        with audio as stream:
            block = stream.read1(8192)
            if not block:
                raise MusicError(502, "vk_track_unavailable")
            self.protocol_version = "HTTP/1.1"
            self.send_response(200)
            self.send_header("Content-Type", "audio/mpeg")
            self.send_header("Transfer-Encoding", "chunked")
            self.send_header("Connection", "close")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while block:
                    self.wfile.write(f"{len(block):x}\r\n".encode("ascii") + block + b"\r\n")
                    block = stream.read1(8192)
                # Последний чанк подтверждает штатный выход FFmpeg.
                self.wfile.write(b"0\r\n\r\n")
            except (MusicError, OSError):
                self.close_connection = True

    def _send_mp3_audio(self, audio, error_code):
        with audio as stream:
            block = stream.read(8192)
            if not (block.startswith(b"ID3") or len(block) > 1 and block[0] == 0xff and block[1] & 0xe0 == 0xe0):
                raise MusicError(502, error_code)
            self.send_response(200)
            self.send_header("Content-Type", "audio/mpeg")
            self.send_header("Connection", "close")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while block:
                    self.wfile.write(block)
                    block = stream.read1(8192)
            except OSError:
                self.close_connection = True

    def _serve(self, post):
        self.body_read = False
        try:
            self._handle(post)
        except MusicError as error:
            self._json({"error": error.code}, error.status)
        except (OSError, ValueError):
            self._json({"error": "request_failed"}, 502)
        finally:
            if post and not self.body_read:
                self._discard_small_body()

    def _discard_small_body(self):
        lengths = self.headers.get_all("Content-Length", [])
        if (len(lengths) != 1 or not re.fullmatch(r"[0-9]{1,3}", lengths[0]) or
                "Transfer-Encoding" in self.headers):
            return
        # Ответ успевает дойти до клиента до закрытия сокета с непрочитанным телом.
        self.connection.settimeout(0.2)
        try:
            self.rfile.read(int(lengths[0]))
        except OSError:
            pass

    def do_GET(self):
        self._serve(False)

    def do_POST(self):
        self._serve(True)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0")
    parser.add_argument("--port", type=int, default=9445)
    parser.add_argument("--cert", required=True)
    parser.add_argument("--key", required=True)
    parser.add_argument("--session", type=Path, required=True)
    parser.add_argument("--yandex-assistant-url")
    parser.add_argument("--yandex-assistant-settings", type=Path)
    vk_options = parser.add_mutually_exclusive_group()
    vk_options.add_argument("--vk-session", type=Path)
    vk_options.add_argument("--vkapi-origin")
    parser.add_argument("--media-origin")
    parser.add_argument("--ffmpeg", default="ffmpeg")
    args = parser.parse_args()
    if bool(args.yandex_assistant_url) != (args.yandex_assistant_settings is not None):
        parser.error("--yandex-assistant-url and --yandex-assistant-settings are required together")
    if (args.yandex_assistant_settings is not None and
            args.yandex_assistant_settings.resolve() == args.session.resolve()):
        parser.error("--session and --yandex-assistant-settings must use different files")
    yandex = (args.session, os.environ.get("YANDEX_MUSIC_CLIENT_ID"),
              os.environ.get("YANDEX_MUSIC_CLIENT_SECRET"))
    if args.vk_session is not None and args.vk_session.resolve() == args.session.resolve():
        parser.error("--session and --vk-session must use different files")
    try:
        if args.yandex_assistant_url:
            provider = MusicAssistantYandex(*yandex, base_url=args.yandex_assistant_url,
                bearer=os.environ.get("PETBOX_YANDEX_ASSISTANT_BEARER"), settings_path=args.yandex_assistant_settings)
        else:
            provider = YandexMusic(*yandex)
        if args.vkapi_origin:
            vk = VKAPI(args.vkapi_origin, os.environ.get("PETBOX_VKAPI_TOKEN"))
        else:
            vk = VKMusic(args.vk_session) if args.vk_session is not None else None
    except ValueError as error:
        parser.error(str(error))
    relay = VKRelay(args.media_origin, args.ffmpeg) if args.media_origin else None
    context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
    context.minimum_version = ssl.TLSVersion.TLSv1_2
    context.load_cert_chain(args.cert, args.key)
    with MusicPortal((args.bind, args.port), provider, os.environ["PETBOX_MUSIC_OWNER_TOKEN"],
                     os.environ["PETBOX_MUSIC_DEVICE_TOKEN"], vk, relay,
                     args.session.with_name(args.session.name + ".last-track"),
                     args.session.with_name(args.session.name + ".vk-last-track") if vk is not None else None) as server:
        # Рукопожатие TLS обслуживает обычный клиентский слот.
        server.socket = context.wrap_socket(server.socket, server_side=True, do_handshake_on_connect=False)
        server.serve_forever()


if __name__ == "__main__":
    main()
