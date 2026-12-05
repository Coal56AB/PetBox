"""Подбор композиции по распознанному голосовому запросу."""

import re
import unicodedata

RUSSIAN = "абвгдежзийклмнопрстуфхцчшщъыьэюя"
LATIN = ("a", "b", "v", "g", "d", "e", "zh", "z", "i", "i", "k", "l", "m", "n", "o", "p",
         "r", "s", "t", "u", "f", "kh", "ts", "ch", "sh", "shch", "", "y", "", "e", "yu", "ya")
TRANSLITERATION = str.maketrans(dict(zip(RUSSIAN, LATIN)))
ARTIST_ENDINGS = ("ами", "ями", "ом", "ем", "ам", "ям", "а", "я", "у", "ю", "е", "ы", "и")


def normalize(text):
    text = unicodedata.normalize("NFKC", text).casefold().replace("ё", "е").replace("\u0301", "")
    return " ".join(re.findall(r"[^\W_]+", text))


def artist_query_forms(query):
    yield query
    if not any(char in RUSSIAN for char in query):
        return
    for ending in ARTIST_ENDINGS:
        if query.endswith(ending) and len(query) - len(ending) >= 7:
            yield query[:-len(ending)]


def artist_search_spelling(query):
    name = normalize(query)
    if re.fullmatch(r"[а-я]{3,} ?икс", name):
        return name.removesuffix("икс").strip().translate(TRANSLITERATION) + " x"
    stem = min(artist_query_forms(name), key=len)
    if len(stem) < 7 or not any(char in RUSSIAN for char in stem):
        return None
    return stem.translate(TRANSLITERATION)


def _phonetic(text):
    text = text.translate(TRANSLITERATION)
    text = re.sub(r"^([a-z]{3,}) ?(?:iks|ics|x)$", r" x", text)
    return text.replace("ph", "f").replace("ck", "k").replace("y", "i").replace("z", "s")


def _edit_distance(left, right):
    previous_previous = None
    previous = list(range(len(right) + 1))
    for i, first in enumerate(left, 1):
        current = [i]
        for j, second in enumerate(right, 1):
            distance = min(current[j - 1] + 1, previous[j] + 1, previous[j - 1] + (first != second))
            if i > 1 and j > 1 and first == right[j - 2] and left[i - 2] == second:
                distance = min(distance, previous_previous[j - 2] + 1)
            current.append(distance)
        previous_previous, previous = previous, current
    return previous[-1]


def artist_match_rank(query, artist):
    name = normalize(artist)
    if name == query:
        return 0
    sound = _phonetic(name)
    forms = [_phonetic(form) for form in artist_query_forms(query)]
    if len(query) >= 5 and sound in forms:
        return 0
    if len(sound) < 9 or " " in sound:
        return None
    distances = [_edit_distance(form, sound) for form in forms
                 if len(form) >= 9 and abs(len(form) - len(sound)) <= 2 and form[0] == sound[0] and " " not in form]
    best = min(distances, default=3)
    return best if best <= 2 else None


def match_artist_tracks(query, tracks):
    candidates = {}
    for track in tracks:
        for name in track["artist"].split(", "):
            rank = artist_match_rank(query, name)
            if rank is not None:
                candidates.setdefault(normalize(name), (rank, dict(track, artist=name)))
    if not candidates:
        return "missing", None
    best = min(rank for rank, _ in candidates.values())
    matches = [track for rank, track in candidates.values() if rank == best]
    if len(matches) > 1:
        return "ambiguous", None
    return ("ready" if best == 0 else "suggestion"), matches[0]


def _playlist_rank(query, title):
    rank = artist_match_rank(query, title)
    if rank is not None:
        return rank
    requested = _phonetic(query).split()
    existing = _phonetic(normalize(title)).split()
    if len(requested) != len(existing) or len(requested) < 2 or len(query) < 9:
        return None
    changed = [(left, right) for left, right in zip(requested, existing) if left != right]
    if len(changed) != 1:
        return None
    left, right = changed[0]
    if min(len(left), len(right)) < 4 or abs(len(left) - len(right)) > 2:
        return None
    distance = _edit_distance(left, right)
    return distance if distance <= 2 else None


def match_playlist(query, items):
    exact = [index for index, (_, title) in enumerate(items, 1) if normalize(title) == query]
    if exact:
        return ("ready", exact[0]) if len(exact) == 1 else ("ambiguous", None)
    ranked = [(_playlist_rank(query, title), index) for index, (_, title) in enumerate(items, 1)]
    candidates = [(rank, index) for rank, index in ranked if rank is not None]
    if not candidates:
        return "missing", None
    best = min(rank for rank, _ in candidates)
    matches = [index for rank, index in candidates if rank == best]
    if len(matches) != 1:
        return "ambiguous", None
    return "suggestion", matches[0]


def match_track(query, tracks, *, artist_fallback=False):
    combined, titles, artists = {}, {}, {}
    for track in tracks:
        title = normalize(track["title"])
        names = {normalize(track["artist"])}
        names.update(normalize(name) for name in track["artist"].split(", "))
        names.discard("")
        track_id = track["id"]
        if any(query in (f"{name} {title}", f"{title} {name}") for name in names):
            combined.setdefault(track_id, track)
        if query == title:
            titles.setdefault(track_id, track)
        if query in names:
            artists.setdefault(track_id, track)

    if combined:
        if len(combined) == 1:
            return "ready", next(iter(combined.values()))
        return "ambiguous", None
    if titles:
        if len(titles) != 1 or any(track_id not in titles for track_id in artists):
            return ("ambiguous_title" if artist_fallback else "ambiguous"), None
        return "ready", next(iter(titles.values()))
    if artists:
        return "ready", next(iter(artists.values()))
    return "missing", None
