#!/usr/bin/env python3
"""
coal-clipper: Coal's AI clip engine (v0.1).

Finds hype moments in a stream recording and turns them into vertical
shorts with a layout (webcam on top / gameplay only / webcam corner) and
optional burned-in captions.

Pipeline (all local, free to run):
  1. Audio loudness curve, compared against a rolling baseline
  2. Speech segments + transcript with word timing (Parakeet, or Whisper, via sherpa-onnx)
  3. Hype scoring: loudness spikes, hype phrases, laughter
     + chat reactions (LMAO / KEKW / OMG / clip it from many different people).
       A chat burst the streamer didn't react to triggers a look at the video.
  4. Pick the best non-overlapping moments, snap to natural speech gaps
  5. Render 1080x1920 shorts with ffmpeg (layout + captions)

Cloud ranking (Gemini / Claude / GPT double-checking the top picks) plugs
into Ranker below; only the local ranker is implemented in v0.1.

Usage:
  coal_clipper.py analyze VOD [--json out.json] [--chat chat.json]
  coal_clipper.py make VOD --start S --end E --out short.mp4 [layout options]
  coal_clipper.py auto VOD --outdir DIR [--top 5] [layout options]

Layout options:
  --layout webcam_top|gameplay_only|webcam_corner
  --cam X,Y,W,H         webcam rectangle in the source video (from Coal's scene)
  --captions bold|clean|off
  --caption-pos top|middle|bottom

Licensed GPL-2.0-or-later, like the rest of Coal.
"""

from __future__ import annotations

import argparse
import json
import math
import os
import re
import shutil
import subprocess
import sys
import tempfile
from dataclasses import asdict, dataclass, field

import numpy as np

SR = 16000          # analysis sample rate
HOP = 0.25          # seconds per loudness frame
FFMPEG = os.environ.get("COAL_FFMPEG", shutil.which("ffmpeg") or "ffmpeg")
FFPROBE = os.environ.get("COAL_FFPROBE", shutil.which("ffprobe") or "ffprobe")

HYPE_PHRASES = [
    "oh my god", "omg", "no way", "let's go", "lets go", "clip that", "clip it",
    "are you kidding", "what the", "insane", "holy", "oh no", "no no no",
    "triple kill", "quad kill", "ace", "did you see", "watch out", "we did it",
    "actually did it", "unbelievable", "crazy", "behind you", "let's goo",
]
LAUGH_RE = re.compile(r"\b(ha\s*){2,}|\bhaha+|\blol\b|\blmao\b|\blaugh(ing|s|ter)?\b", re.IGNORECASE)


# --------------------------------------------------------------------------
# Data types
# --------------------------------------------------------------------------

@dataclass
class Word:
    text: str
    start: float
    end: float
    speaker: int = -1   # 0 = whoever talks most (usually the streamer)


@dataclass
class Segment:
    start: float
    end: float
    text: str = ""
    words: list[Word] = field(default_factory=list)
    peak_db: float = -99.0
    excite_db: float = 0.0
    game_db: float = 0.0   # how much the game/desktop track spiked here (Coal recordings)
    others_text: str = ""  # what friends said here (game track); counts for scoring, not titles


@dataclass
class Moment:
    start: float
    end: float
    peak: float
    score: float
    reasons: list[str]
    text: str
    title: str


# --------------------------------------------------------------------------
# Audio
# --------------------------------------------------------------------------

def probe_duration(path: str) -> float:
    out = subprocess.run([FFPROBE, "-v", "error", "-show_entries", "format=duration",
                          "-of", "csv=p=0", path], capture_output=True, text=True, check=True)
    return float(out.stdout.strip())


def count_audio_tracks(path: str) -> int:
    out = subprocess.run([FFPROBE, "-v", "error", "-select_streams", "a", "-show_entries", "stream=index",
                          "-of", "csv=p=0", path], capture_output=True, text=True)
    return len([x for x in out.stdout.split() if x.strip()])


# Coal recordings: track 1 = full mix, track 2 = microphone only, track 3 = game & desktop
COAL_MIX, COAL_VOICE, COAL_GAME = 0, 1, 2


def load_audio(path: str, track: int = 0) -> np.ndarray:
    """Decode one audio track to 16 kHz mono float32. Coal records the mic on its
    own track, so pointing this at the mic gives a much cleaner transcript."""
    proc = subprocess.run([FFMPEG, "-v", "error", "-i", path, "-map", f"0:a:{track}", "-vn", "-ac", "1", "-ar", str(SR),
                           "-f", "f32le", "-"], capture_output=True, check=True)
    return np.frombuffer(proc.stdout, dtype=np.float32)


def loudness_curve(audio: np.ndarray) -> np.ndarray:
    """RMS level in dBFS for each HOP-second frame."""
    hop = int(SR * HOP)
    n = len(audio) // hop
    frames = audio[: n * hop].reshape(n, hop)
    rms = np.sqrt(np.mean(frames.astype(np.float64) ** 2, axis=1) + 1e-12)
    return 20 * np.log10(rms + 1e-9)


def rolling_baseline(db: np.ndarray, window_s: float = 60.0) -> np.ndarray:
    """Rolling median of the louder half of frames (speech level, ignoring silence)."""
    w = max(1, int(window_s / HOP))
    base = np.empty_like(db)
    for i in range(len(db)):
        lo, hi = max(0, i - w // 2), min(len(db), i + w // 2 + 1)
        chunk = db[lo:hi]
        base[i] = np.median(chunk[chunk >= np.median(chunk)])
    return base


def speech_segments(db: np.ndarray, floor_margin: float = 9.0, min_gap: float = 0.6,
                    max_len: float = 9.0) -> list[tuple[float, float]]:
    """Find stretches of audio clearly above the noise floor."""
    floor = np.percentile(db, 15)
    active = db > floor + floor_margin
    segs: list[list[float]] = []
    for i, on in enumerate(active):
        t = i * HOP
        if on:
            if segs and t - segs[-1][1] <= min_gap:
                segs[-1][1] = t + HOP
            else:
                segs.append([t, t + HOP])
    out: list[tuple[float, float]] = []
    for s, e in segs:
        if e - s < 0.5:
            continue
        while e - s > max_len:
            out.append((s, s + max_len))
            s += max_len
        out.append((s, e))
    return out


# --------------------------------------------------------------------------
# Speech to text
# --------------------------------------------------------------------------

class Transcriber:
    """Whisper (sherpa-onnx). Word times are spread across each segment by length,
    which is accurate enough for 2-3 word caption chunks."""

    def __init__(self, model_dir: str):
        import sherpa_onnx  # noqa: imported lazily so 'make --captions off' works without it

        def pick(name: str) -> str:
            for cand in (f"{name}.int8.onnx", f"{name}.onnx"):
                hits = [f for f in os.listdir(model_dir) if f.endswith(cand)]
                if hits:
                    return os.path.join(model_dir, hits[0])
            raise FileNotFoundError(f"{name} model not found in {model_dir}")

        tokens = [f for f in os.listdir(model_dir) if f.endswith("tokens.txt")][0]
        self.rec = sherpa_onnx.OfflineRecognizer.from_whisper(
            encoder=pick("encoder"), decoder=pick("decoder"),
            tokens=os.path.join(model_dir, tokens), language="en", task="transcribe",
            num_threads=max(1, (os.cpu_count() or 2) - 1))

    def transcribe(self, audio: np.ndarray, seg: Segment) -> None:
        a = audio[int(seg.start * SR): int(seg.end * SR)]
        if len(a) < SR * 0.3:
            return
        stream = self.rec.create_stream()
        try:  # allow fast talkers and long laughs without truncation
            stream.set_option("max_tokens_per_second", "14")
        except Exception:
            pass
        stream.accept_waveform(SR, a)
        self.rec.decode_stream(stream)
        text = stream.result.text.strip()
        # Whisper can loop on laughter ("ha ha ha ..." until the token limit); collapse long repeats
        text = re.sub(r"(?i)\b(\w+)([\s,!]+\1\b){3,}", lambda m: " ".join([m.group(1)] * 3) + "!", text)
        seg.text = text
        spoken = re.sub(r"[\(\[][^\)\]]*[\)\]]", " ", text)  # drop "(laughing)", "[INAUDIBLE]" from captions
        tokens = re.findall(r"[\w']+[!?.,]?|[!?.,]", spoken)
        tokens = [t for t in tokens if re.search(r"\w", t)]
        if not tokens:
            return
        weights = np.array([len(t) + 2 for t in tokens], dtype=float)
        bounds = np.concatenate([[0], np.cumsum(weights)]) / weights.sum()
        dur = seg.end - seg.start
        seg.words = [Word(tok, seg.start + bounds[i] * dur, seg.start + bounds[i + 1] * dur)
                     for i, tok in enumerate(tokens)]



# --------------------------------------------------------------------------
# Chat
# --------------------------------------------------------------------------
# Chat is the audience's reaction. A burst of "LMAO", "KEKW", "OMG", "clip it"
# from many different people is one of the best hype signals there is, and it
# catches moments the streamer didn't react to out loud. Chat lags the stream
# by a few seconds, so reactions are matched to the video a little earlier.

CHAT_LAUGH_RE = re.compile(
    r"(?i)(\blo+l+\b|\blmf?a+o+\b|\bha(ha)+\w*|\bkekw\b|\bomegalul\b|\blul\b|\bicant\b|\bdead\b|funny|"
    r"😂|🤣|💀)")
CHAT_HYPE_RE = re.compile(
    r"(?i)(\bomg\b|oh my god|\bno way\b|\bwtf\b|\bholy\b|\bpog\w*|\blets? go+\b|\binsane\b|clip (it|that)|"
    r"^what+[!?]*$|\byo+\b|\bgoat\b|\bw+\b$|^w+\b|\bclutch\b|\bnasty\b|\bsheesh\b|legendary|look)")


def load_chat(path: str) -> list[tuple[float, str, str]]:
    """Reads a chat log as (seconds from stream start, user, text).
    Accepts Coal's format {"messages":[{"t","user","text"}]}, TwitchDownloader
    JSON {"comments":[{"content_offset_seconds","commenter":{...},"message":{"body"}}]},
    or text lines "HH:MM:SS user: message"."""
    out = []
    with open(path, encoding="utf-8") as f:
        raw = f.read()
    try:
        data = json.loads(raw)
    except ValueError:
        data = None
    if isinstance(data, dict) and "messages" in data:
        for m in data["messages"]:
            out.append((float(m.get("t", m.get("time", 0))), str(m.get("user", "")), str(m.get("text", ""))))
    elif isinstance(data, dict) and "comments" in data:
        for c in data["comments"]:
            who = c.get("commenter") or {}
            out.append((float(c.get("content_offset_seconds", 0)),
                        str(who.get("name") or who.get("display_name") or ""),
                        str((c.get("message") or {}).get("body", ""))))
    else:
        for line in raw.splitlines():
            m = re.match(r"\[?(\d+):(\d\d):(\d\d)\]?\s+([^:]+):\s*(.*)", line.strip())
            if m:
                h, mi, se, user, text = m.groups()
                out.append((int(h) * 3600 + int(mi) * 60 + int(se), user.strip(), text))
    out.sort()
    return out


class ChatSignal:
    """Counts how many DIFFERENT people reacted in a window, so one spammer
    can't fake a moment."""

    WINDOW = 10.0

    def __init__(self, msgs: list[tuple[float, str, str]], lag: float = 3.0):
        self.lag = lag
        self.reacts = []  # (t, user, kind, text)
        for t, user, text in msgs:
            kind = "laugh" if CHAT_LAUGH_RE.search(text) else ("hype" if CHAT_HYPE_RE.search(text) else None)
            if kind:
                self.reacts.append((t, user.lower(), kind, text.strip()))
        self.total = len(msgs)
        end = msgs[-1][0] if msgs else 0.0
        counts = [self.users(a, a + self.WINDOW) for a in np.arange(0, max(end, 1.0), self.WINDOW)]
        self.baseline = float(np.median(counts)) if counts else 0.0

    def _in(self, lo: float, hi: float):
        return [r for r in self.reacts if lo <= r[0] < hi]

    def users(self, lo: float, hi: float) -> int:
        return len({r[1] for r in self._in(lo, hi)})

    def describe(self, lo: float, hi: float) -> tuple[int, str, str, list[str]]:
        rs = self._in(lo, hi)
        people = {r[1] for r in rs}
        laughs = len({r[1] for r in rs if r[2] == "laugh"})
        kind = "laughing" if laughs >= len(people) / 2 else "hyped"
        top: dict[str, int] = {}
        for r in rs:
            k = r[3].upper()[:24]
            top[k] = top.get(k, 0) + 1
        # most repeated first; on ties prefer the more descriptive message
        samples = [k for k, _ in sorted(top.items(), key=lambda kv: (-kv[1], -len(kv[0])))[:3]]
        return len(people), kind, (rs[0][3] if rs else ""), samples

    def threshold(self) -> int:
        return int(max(5, math.ceil(self.baseline * 3)))

    def score_window(self, video_lo: float, video_hi: float) -> tuple[float, list[str]]:
        """Chat reaction to something that happened on screen between video_lo and video_hi."""
        lo, hi = video_lo + 1.0, video_hi + self.lag + 8.0
        n, kind, _, samples = self.describe(lo, hi)
        if n < self.threshold():
            return 0.0, []
        return min(n, 24) / 3.0, [f"chat {kind}: {n} people ({', '.join(samples)})"]

    def spikes(self) -> list[tuple[float, float, int]]:
        """Bursts of reactions: (first reaction time, last reaction time, people)."""
        thr, found = self.threshold(), []
        t = 0.0
        last = self.reacts[-1][0] if self.reacts else 0.0
        while t <= last:
            n = self.users(t, t + self.WINDOW)
            if n >= thr:
                rs = self._in(t, t + self.WINDOW + 5.0)
                times = np.array([r[0] for r in rs])
                onset = float(np.percentile(times, 25))  # ignore stray reactions before the burst
                found.append((onset, float(times.max()), n))
                t += self.WINDOW + 5.0
            else:
                t += 1.0
        return found


def visual_change(vod: str, lo: float, hi: float) -> float:
    """How much the picture suddenly changes in [lo, hi] compared to its usual
    motion (1.0 = normal). This is the cheap local look at the video; the cloud
    ranker swaps in a vision model that actually describes what happened."""
    lo = max(0.0, lo)
    w, h, fps = 64, 36, 4
    p = subprocess.run([FFMPEG, "-v", "error", "-ss", f"{lo:.2f}", "-t", f"{hi - lo:.2f}", "-i", vod,
                        "-vf", f"fps={fps},scale={w}:{h},format=gray", "-f", "rawvideo", "-"],
                       capture_output=True, check=True)
    frames = np.frombuffer(p.stdout, dtype=np.uint8)
    n = len(frames) // (w * h)
    if n < 3:
        return 1.0
    f = frames[: n * w * h].reshape(n, h, w).astype(np.float32)
    diffs = np.abs(np.diff(f, axis=0)).mean(axis=(1, 2))
    return float(diffs.max() / max(np.median(diffs), 0.5))


class ParakeetTranscriber:
    """NVIDIA Parakeet TDT (sherpa-onnx). More accurate than Whisper on game
    audio and gives a real timestamp for every word, so captions land exactly
    when each word is said. Preferred whenever the model is present."""

    CHUNK = 24.0  # seconds per pass; cuts are placed at the quietest moment

    def __init__(self, model_dir: str):
        import sherpa_onnx
        j = lambda n: os.path.join(model_dir, n)
        pick = lambda n: j(f"{n}.int8.onnx") if os.path.exists(j(f"{n}.int8.onnx")) else j(f"{n}.onnx")
        self.rec = sherpa_onnx.OfflineRecognizer.from_transducer(
            encoder=pick("encoder"), decoder=pick("decoder"), joiner=pick("joiner"),
            tokens=j("tokens.txt"), model_type="nemo_transducer",
            num_threads=max(1, (os.cpu_count() or 2) - 1))

    @staticmethod
    def is_model(model_dir: str) -> bool:
        return any(f.startswith("joiner") for f in os.listdir(model_dir))

    def transcribe_all(self, audio: np.ndarray, db: np.ndarray) -> list[Word]:
        words: list[Word] = []
        n, pos = len(audio), 0
        while pos < n:
            end = min(n, pos + int(self.CHUNK * SR))
            if end < n:  # move the cut to the quietest frame in the last 6 s
                a, b = int((end / SR - 6) / HOP), int(end / SR / HOP)
                end = int((a + int(np.argmin(db[a:b]))) * HOP * SR)
            words += self._decode(audio[pos:end], pos / SR)
            pos = end
        for k, w in enumerate(words):  # a word lasts until the next one starts (max 0.6 s after)
            nxt = words[k + 1].start if k + 1 < len(words) else w.end + 0.6
            w.end = round(max(w.end, min(nxt, w.end + 0.25)), 3)
        return words

    def _decode(self, a: np.ndarray, offset: float) -> list[Word]:
        if len(a) < SR * 0.3:
            return []
        st = self.rec.create_stream()
        st.accept_waveform(SR, a)
        self.rec.decode_stream(st)
        r = st.result
        out: list[Word] = []
        for tok, t in zip(r.tokens, r.timestamps):
            t = offset + float(t)
            if tok.startswith(" ") or not out:
                out.append(Word(tok.strip(), t, t + 0.08))
            else:
                out[-1].text += tok
                out[-1].end = t + 0.08
        return [Word(w.text, round(w.start, 3), round(w.end, 3)) for w in out if re.search(r"\w", w.text)]


class WhisperXTranscriber:
    """Whisper large-v3 on the GPU (WhisperX: faster-whisper + wav2vec2 word
    alignment). The most accurate option; needs an NVIDIA GPU. RTX 50-series
    cards need PyTorch built for CUDA 12.8 or newer (see setup_gpu.bat)."""

    def __init__(self, name: str = "large-v3", language: str = "en"):
        import torch
        import whisperx
        self.wx = whisperx
        self.device = "cuda" if torch.cuda.is_available() else "cpu"
        self.language = language
        self.model = whisperx.load_model(name, self.device, language=language,
                                         compute_type="float16" if self.device == "cuda" else "int8")
        self.align_model, self.align_meta = whisperx.load_align_model(language_code=language, device=self.device)

    @staticmethod
    def wanted(model: str | None) -> str | None:
        """'whisperx' or 'whisperx:large-v3-turbo' -> model name."""
        if model and model.lower().startswith("whisperx"):
            return model.split(":", 1)[1] if ":" in model else "large-v3"
        return None

    def transcribe_all(self, audio: np.ndarray) -> list[Word]:
        res = self.model.transcribe(audio, batch_size=16, language=self.language)
        res = self.wx.align(res["segments"], self.align_model, self.align_meta, audio, self.device,
                            return_char_alignments=False)
        words: list[Word] = []
        for seg in res["segments"]:
            for w in seg.get("words", []):
                text = str(w.get("word", "")).strip()
                if not re.search(r"\w", text):
                    continue
                if "start" in w and "end" in w:
                    words.append(Word(text, round(float(w["start"]), 3), round(float(w["end"]), 3)))
                elif words:  # numbers etc. sometimes come back without times: glue to the previous word
                    words[-1].text += " " + text
                else:
                    words.append(Word(text, float(seg["start"]), float(seg["start"]) + 0.3))
        return words


class Diarizer:
    """Who is talking when (pyannote segmentation + TitaNet voice embeddings),
    so each person's captions get their own color."""

    def __init__(self, model_dir: str, threshold: float = 0.75):
        import sherpa_onnx as so
        cfg = so.OfflineSpeakerDiarizationConfig(
            segmentation=so.OfflineSpeakerSegmentationModelConfig(
                pyannote=so.OfflineSpeakerSegmentationPyannoteModelConfig(
                    model=os.path.join(model_dir, "segmentation.onnx"))),
            embedding=so.SpeakerEmbeddingExtractorConfig(model=os.path.join(model_dir, "embedding.onnx")),
            clustering=so.FastClusteringConfig(num_clusters=-1, threshold=threshold),
            min_duration_on=0.3, min_duration_off=0.5)
        self.sd = so.OfflineSpeakerDiarization(cfg)

    @staticmethod
    def available(model_dir: str | None) -> bool:
        return bool(model_dir) and all(os.path.exists(os.path.join(model_dir, f))
                                       for f in ("segmentation.onnx", "embedding.onnx"))

    def label(self, audio: np.ndarray, words: list[Word]) -> int:
        turns = [(t.start, t.end, t.speaker) for t in self.sd.process(audio).sort_by_start_time()]
        for w in words:
            best, best_key = -1, None
            for a, b, spk in turns:
                ov = min(b, w.end) - max(a, w.start)
                if ov > 0:
                    key = (ov, -(b - a))  # most overlap; on ties the shorter (more specific) turn
                    if best_key is None or key > best_key:
                        best, best_key = spk, key
            if best < 0 and turns:  # in a gap: nearest turn
                best = min(turns, key=lambda t: min(abs(t[0] - w.start), abs(t[1] - w.start)))[2]
            w.speaker = best
        # One person usually says a whole sentence: give each sentence its majority speaker
        sent: list[Word] = []
        for k, w in enumerate(words):
            sent.append(w)
            ends = re.search(r"[.!?]$", w.text) or k == len(words) - 1 or words[k + 1].start - w.end > 1.0
            if ends:
                votes: dict[int, float] = {}
                for x in sent:
                    votes[x.speaker] = votes.get(x.speaker, 0) + (x.end - x.start)
                major = max(votes, key=votes.get)
                for x in sent:
                    x.speaker = major
                sent = []
        # renumber so 0 talks the most
        counts: dict[int, int] = {}
        for w in words:
            counts[w.speaker] = counts.get(w.speaker, 0) + 1
        order = {spk: i for i, spk in enumerate(sorted(counts, key=lambda k: -counts[k]))}
        for w in words:
            w.speaker = order[w.speaker]
        return len(order)


# --------------------------------------------------------------------------
# Scoring
# --------------------------------------------------------------------------

def score_segment(seg: Segment) -> tuple[float, list[str]]:
    reasons, score = [], 0.0
    if seg.excite_db > 4:
        score += min(seg.excite_db, 18) / 3.0
        reasons.append(f"loud reaction (+{seg.excite_db:.0f} dB)")
    heard = (seg.text + " " + seg.others_text).strip()
    lower = heard.lower()
    hits = [p for p in HYPE_PHRASES if p in lower]
    if hits:
        score += 2.0 + 0.75 * (len(hits) - 1)
        reasons.append("hype words: " + ", ".join(hits[:3]))
    if LAUGH_RE.search(heard):
        score += 2.5
        reasons.append("laughter")
    if seg.text.count("!") >= 2:
        score += 0.5
    if seg.game_db > 6 and score > 0:  # you reacted AND the game went off
        score += 1.5
        reasons.append("game spiked too")
    return score, reasons


def make_title(text: str, context: str = "") -> str:
    text = re.sub(r"\s+", " ", text).strip()
    text = re.sub(r"\s+([.!?,])", r"\1", text).replace("!.", "!")
    # Collapse long laughs ("ha ha ha ha ...") and prefer the words around them
    text = re.sub(r"(?i)\b(ha[\s,!]*){3,}", "Ha ha ha! ", text).strip()
    text = re.sub(r"!\s*\.", "!", text)
    rest = LAUGH_RE.sub("", text).strip(" !,.")
    if len(rest) < 8:
        return "Ha ha ha!" if not rest else ("Ha ha! " + rest)[:60]
    for p in HYPE_PHRASES:
        i = text.lower().find(p)
        if i >= 0:
            sent = re.split(r"(?<=[.!?])\s", text[i:])[0]
            return sent[:60].strip().rstrip(".") or text[:60]
    return text[:60]


def pick_moments(segs: list[Segment], duration: float, top: int, min_score: float = 2.5,
                 pre: float = 8.0, post: float = 4.0, min_len: float = 12.0,
                 max_len: float = 40.0, chat: ChatSignal | None = None,
                 look=None, log=print) -> list[Moment]:
    """look(lo, hi) -> visual change ratio; used to check chat-triggered moments."""
    cands = []  # (score, start, end, peak, reasons, title_text, seg_index or -1)
    for i, s in enumerate(segs):
        sc, why = score_segment(s)
        if chat and sc >= min_score:  # chat backs up a moment the streamer reacted to
            csc, cwhy = chat.score_window(s.start, s.end)
            if not cwhy and chat.total >= 30:
                csc, cwhy = -2.0, ["chat didn't react"]
            sc, why = sc + csc, why + cwhy
        if sc >= min_score:
            cands.append((sc, s.start, s.end, s.start, why, s.text, i))

    # Chat went off but the streamer didn't: go look at the video to decide.
    if chat:
        for first, last, people in chat.spikes():
            ev_hi = first - 0.5                      # it happened just before chat reacted
            ev_lo = max(0.0, first - chat.lag - 6.0)
            if any(c[1] - 1 <= ev_hi and ev_lo <= c[2] + 1 for c in cands):
                log(f"  chat spike at {first:.0f}s matches a moment the streamer reacted to")
                continue
            n, kind, _, samples = chat.describe(first, last + 0.1)
            why = [f"chat {kind}: {n} people ({', '.join(samples)})"]
            sc = min(n, 24) / 3.0
            change = look(ev_lo, ev_hi + 1.0) if look else 1.0
            if change >= 4.0:
                sc += min(change, 30) / 6.0
                why.append("checked video: " + ("huge" if change >= 20 else "big") + " on-screen change")
            else:
                sc -= 1.5
                why.append("checked video: nothing obvious on screen")
            loud = [s for s in segs if s.end > ev_lo and s.start < ev_hi and score_segment(s)[0] >= min_score]
            if loud:
                sc += 1.0
                why.append("streamer reacted too")
            log(f"  chat spike at {first:.0f}s ({n} people) -> {'kept' if sc >= min_score else 'dropped'}")
            if sc >= min_score:
                title = f"Chat: “{samples[0].title() if samples else 'clip it'}”"
                cands.append((sc, ev_lo, ev_hi, ev_lo, why, title, -1))

    cands.sort(key=lambda c: -c[0])
    chosen: list[Moment] = []
    for sc, c_start, c_end, peak, why, text, i in cands:
        if i >= 0:
            start, end = max(0.0, c_start - pre), min(duration, c_end + post)
        else:  # chat-triggered windows already include lead-in
            start, end = max(0.0, c_start - 1.0), min(duration, c_end + 4.0)
        if i >= 0:
            # Snap start to the beginning of an earlier sentence if one starts nearby
            for prev in reversed(segs[:i]):
                if prev.end < start - 1.0:
                    break
                if prev.start >= start - 3.0:
                    start = prev.start
        if i >= 0:
            # Keep the payoff: if more talking follows shortly after, include it
            for nxt in segs[i + 1:]:
                if nxt.start > end + 9.0 or nxt.end + 1.5 - start > max_len:
                    break
                end = max(end, min(duration, nxt.end + 1.5))
        if end - start < min_len:
            end = min(duration, start + min_len)
        if end - start > max_len:
            end = start + max_len
        for m in chosen:  # trim instead of dropping when the overlap is small
            if m.start < start < m.end and end - m.end >= min_len * 0.8:
                start = m.end
            elif m.start < end < m.end and m.start - start >= min_len * 0.8:
                end = m.start
        if any(not (end <= m.start or start >= m.end) for m in chosen):
            continue
        context = " ".join(x.text for x in segs if x.end > start and x.start < end)
        if i >= 0:
            title = make_title(text, " ".join(x.text for x in segs[i:i + 2]))
        else:
            title = text
        chosen.append(Moment(round(start, 2), round(end, 2), round(peak, 2), round(sc, 2), why,
                             context, title))
        if len(chosen) >= top:
            break
    chosen.sort(key=lambda m: m.start)
    return chosen


class Ranker:
    """Re-ranks candidate moments. v0.1 ships the local ranker only.
    A cloud ranker (Gemini Flash scoring + Claude/GPT double-checking the top
    few, with automatic fallback) will implement the same interface."""

    def rank(self, moments: list[Moment]) -> list[Moment]:
        return sorted(moments, key=lambda m: m.score, reverse=True)


def analyze(vod: str, model_dir: str | None, top: int = 5, log=print, chat_path: str | None = None,
            chat_lag: float = 3.0, speaker_dir: str | None = None, audio_track: int = -1) -> dict:
    duration = probe_duration(vod)
    log(f"Analyzing {os.path.basename(vod)} ({duration:.0f}s)")
    coal_tracks = audio_track < 0 and count_audio_tracks(vod) >= 3
    if coal_tracks:
        log("  Coal recording: listening to the mic track, game track kept separate")
    audio = load_audio(vod, COAL_VOICE if coal_tracks else max(audio_track, 0))
    db = loudness_curve(audio)
    base = rolling_baseline(db)

    segs = [Segment(s, e) for s, e in speech_segments(db)]
    for s in segs:
        a, b = int(s.start / HOP), max(int(s.start / HOP) + 1, int(s.end / HOP))
        s.peak_db = float(np.percentile(db[a:b], 90))
        s.excite_db = float(s.peak_db - np.median(base[a:b]))
    log(f"  {len(segs)} speech segments")

    all_words = transcribe_words(audio, db, model_dir, log)
    for s in segs:  # give each speech segment its words for scoring
        s.words = [w for w in all_words if s.start - 0.3 <= w.start < s.end + 0.3]
        s.text = " ".join(w.text for w in s.words) or s.text
    if coal_tracks:
        for w in all_words:  # the mic track is the streamer, always
            w.speaker = 0
        game_audio = load_audio(vod, COAL_GAME)
        gdb = loudness_curve(game_audio)
        gbase = rolling_baseline(gdb)
        for s in segs:
            a, b = int(max(0.0, s.start - 1.5) / HOP), int((s.end + 1.5) / HOP)
            if b > a and a < len(gdb):
                s.game_db = float(np.percentile(gdb[a:b], 95) - np.median(gbase[a:b]))
        # Friends on Discord / proximity chat are in the game track
        others = transcribe_words(game_audio, gdb, model_dir, lambda *_: None)
        if others:
            if Diarizer.available(speaker_dir):
                Diarizer(speaker_dir).label(game_audio, others)
            else:
                for w in others:
                    w.speaker = 0
            for w in others:
                w.speaker += 1
            log(f"  game track: {len(others)} words from {len({w.speaker for w in others})} other voice(s)")
            all_words = sorted(all_words + others, key=lambda w: w.start)
            for s in segs:  # what friends say counts toward the moment too
                near = [w.text for w in others if s.start - 0.5 <= w.start < s.end + 1.5]
                if near:
                    s.others_text = " ".join(near)
    elif all_words and Diarizer.available(speaker_dir):
        n = Diarizer(speaker_dir).label(audio, all_words)
        log(f"  {n} speaker{'s' if n != 1 else ''} found")

    chat = None
    if chat_path:
        chat = ChatSignal(load_chat(chat_path), lag=chat_lag)
        log(f"  chat: {chat.total} messages, {len(chat.reacts)} reactions, "
            f"spike = {chat.threshold()}+ people in {ChatSignal.WINDOW:.0f}s")

    moments = Ranker().rank(pick_moments(segs, duration, top, chat=chat, log=log,
                                         look=lambda lo, hi: visual_change(vod, lo, hi)))
    return {
        "source": os.path.abspath(vod),
        "duration": duration,
        "moments": [asdict(m) for m in moments],
        "segments": [asdict(s) for s in segs],
        "words": [asdict(w) for w in all_words],
        "coal_tracks": coal_tracks,
    }


def transcribe_words(audio: np.ndarray, db: np.ndarray, model_dir: str | None, log=print) -> list[Word]:
    """Words with timestamps from whichever speech model is set up."""
    wx_name = WhisperXTranscriber.wanted(model_dir)
    if wx_name:
        log(f"  loading Whisper {wx_name} (WhisperX)")
        words = WhisperXTranscriber(wx_name).transcribe_all(audio)
        log(f"  transcript done ({len(words)} words, word-level timing)")
        return words
    if model_dir and ParakeetTranscriber.is_model(model_dir):
        words = ParakeetTranscriber(model_dir).transcribe_all(audio, db)
        log(f"  transcript done ({len(words)} words, word-level timing)")
        return words
    if model_dir:
        asr = Transcriber(model_dir)
        segs = [Segment(a, b) for a, b in speech_segments(db)]
        for sg in segs:
            asr.transcribe(audio, sg)
        log("  transcript done")
        return [w for sg in segs for w in sg.words]
    return []


# --------------------------------------------------------------------------
# Rendering
# --------------------------------------------------------------------------

def ass_time(t: float) -> str:
    t = max(0.0, t)
    h, rem = divmod(t, 3600)
    m, s = divmod(rem, 60)
    return f"{int(h)}:{int(m):02d}:{s:05.2f}"


CAPTION_STYLES = {
    # name: (font size, primary, highlight, outline, uppercase)
    "bold": (92, "&H00FFFFFF", "&H002E7AFF", 6, True),
    "clean": (64, "&H00FFFFFF", "&H00FFFFFF", 3, False),
}


# Caption colors per speaker (ASS is &HBBGGRR). Speaker 0 uses the style's highlight (Coal orange).
SPEAKER_COLORS = ["&H00FFD84F", "&H004FE0FF", "&H006BFF7C", "&H00D66BFF", "&H00FFA88C"]  # cyan, yellow, green, pink, lilac


def speaker_color(speaker: int, own: str) -> str:
    if speaker <= 0:
        return own
    return SPEAKER_COLORS[(speaker - 1) % len(SPEAKER_COLORS)]


def write_ass(words: list[Word], start: float, end: float, style: str, pos: str, path: str) -> None:
    size, primary, highlight, outline, upper = CAPTION_STYLES[style]
    align = {"top": 8, "middle": 5, "bottom": 2}[pos]
    margin_v = {"top": 260, "middle": 0, "bottom": 300}[pos]
    lines = [
        "[Script Info]", "ScriptType: v4.00+", "PlayResX: 1080", "PlayResY: 1920", "",
        "[V4+ Styles]",
        "Format: Name, Fontname, Fontsize, PrimaryColour, SecondaryColour, OutlineColour, BackColour, "
        "Bold, Italic, Underline, StrikeOut, ScaleX, ScaleY, Spacing, Angle, BorderStyle, Outline, "
        "Shadow, Alignment, MarginL, MarginR, MarginV, Encoding",
        f"Style: Cap,DejaVu Sans,{size},{primary},{primary},&H00000000,&H80000000,-1,0,0,0,100,100,0,0,1,"
        f"{outline},2,{align},60,60,{margin_v},1",
        "", "[Events]", "Format: Layer, Start, End, Style, Name, MarginL, MarginR, MarginV, Effect, Text",
    ]
    clip_words = [w for w in words if w.end > start and w.start < end]
    chunks: list[list[Word]] = []
    for w in clip_words:  # up to 3 words per caption, never across a pause or a change of speaker
        if (chunks and len(chunks[-1]) < 3 and w.start - chunks[-1][-1].end < 0.6
                and w.speaker == chunks[-1][-1].speaker):
            chunks[-1].append(w)
        else:
            chunks.append([w])
    for chunk in chunks:
        for j, w in enumerate(chunk):
            parts = []
            color = speaker_color(w.speaker, highlight)
            for k, other in enumerate(chunk):
                word = other.text.upper() if upper else other.text
                if style == "bold" and k == j:   # the word being said, in this speaker's color
                    parts.append(f"{{\\c{color}}}{word}{{\\c{primary}}}")
                elif style != "bold" and w.speaker > 0:  # clean style: whole line tinted per speaker
                    parts.append(f"{{\\c{color}}}{word}{{\\c{primary}}}")
                else:
                    parts.append(word)
            ws = max(w.start, start) - start
            we = (chunk[j + 1].start if j + 1 < len(chunk) else w.end) - start
            lines.append(f"Dialogue: 0,{ass_time(ws)},{ass_time(max(we, ws + 0.05))},Cap,,0,0,0,,{' '.join(parts)}")
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def layout_filter(layout: str, src_w: int, src_h: int, cam: tuple[int, int, int, int] | None) -> str:
    """Returns a filter graph from [0:v] to [v] at 1080x1920."""
    if layout == "webcam_top" and cam:
        x, y, w, h = cam
        cam_h = 700
        game_h = 1920 - cam_h
        return (
            f"[0:v]split=2[a][b];"
            f"[a]crop={w}:{h}:{x}:{y},scale=1080:{cam_h}:force_original_aspect_ratio=increase,"
            f"crop=1080:{cam_h}[cam];"
            f"[b]scale=-2:{game_h},crop=1080:{game_h}[game];"
            f"[cam][game]vstack=inputs=2,setsar=1[v]"
        )
    if layout == "webcam_corner" and cam:
        x, y, w, h = cam
        return (
            f"[0:v]split=2[a][b];"
            f"[b]scale=-2:1920,crop=1080:1920[game];"
            f"[a]crop={w}:{h}:{x}:{y},scale=480:-2[cam];"
            f"[game][cam]overlay=x=40:y=120,setsar=1[v]"
        )
    # gameplay only: blurred fill behind the full frame
    return (
        f"[0:v]split=2[a][b];"
        f"[a]scale=-2:1920,crop=1080:1920,boxblur=30:2,eq=brightness=-0.15[bg];"
        f"[b]scale=1080:-2[fg];"
        f"[bg][fg]overlay=x=0:y=(H-h)/2,setsar=1[v]"
    )


def probe_size(path: str) -> tuple[int, int]:
    out = subprocess.run([FFPROBE, "-v", "error", "-select_streams", "v:0", "-show_entries",
                          "stream=width,height", "-of", "csv=p=0", path], capture_output=True,
                         text=True, check=True)
    w, h = out.stdout.strip().split(",")[:2]
    return int(w), int(h)


def render_short(vod: str, start: float, end: float, out: str, layout: str,
                 cam: tuple[int, int, int, int] | None, captions: str, caption_pos: str,
                 words: list[Word], coal_tracks: bool = False) -> None:
    src_w, src_h = probe_size(vod)
    graph = layout_filter(layout, src_w, src_h, cam)
    tmpdir = tempfile.mkdtemp(prefix="coal-")
    try:
        if captions != "off" and words:
            ass = os.path.join(tmpdir, "captions.ass")
            write_ass(words, start, end, captions, caption_pos, ass)
            esc = ass.replace("\\", "/").replace(":", "\\:")
            graph = graph.replace("[v]", "[pre]") + f";[pre]ass='{esc}'[v]"
        if coal_tracks:
            # Duck the game under the streamer's voice, then mix (Coal recordings only)
            graph += (f";[0:a:{COAL_VOICE}]asplit=2[vo1][vo2];"
                      f"[0:a:{COAL_GAME}][vo1]sidechaincompress=threshold=0.03:ratio=6:attack=15:release=350[duck];"
                      f"[vo2][duck]amix=inputs=2:normalize=0[a]")
            amap = "[a]"
        else:
            amap = "0:a:0?"
        cmd = [FFMPEG, "-v", "error", "-y", "-ss", f"{start:.2f}", "-t", f"{end - start:.2f}", "-i", vod,
               "-filter_complex", graph, "-map", "[v]", "-map", amap, "-c:v", "libx264",
               "-preset", "veryfast", "-crf", "21", "-pix_fmt", "yuv420p", "-c:a", "aac", "-b:a", "160k",
               "-movflags", "+faststart", out]
        subprocess.run(cmd, check=True)
    finally:
        shutil.rmtree(tmpdir, ignore_errors=True)


def words_from(analysis: dict) -> list[Word]:
    if analysis.get("words"):
        return [Word(**w) for w in analysis["words"]]
    return [Word(**w) for s in analysis.get("segments", []) for w in s.get("words", [])]


# --------------------------------------------------------------------------
# CLI
# --------------------------------------------------------------------------

def parse_cam(text: str | None) -> tuple[int, int, int, int] | None:
    if not text:
        return None
    vals = [int(v) for v in text.split(",")]
    if len(vals) != 4:
        raise SystemExit("--cam needs X,Y,W,H")
    return vals[0], vals[1], vals[2], vals[3]


def default_model_dir() -> str | None:
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (os.environ.get("COAL_ASR_MODEL"), os.path.join(here, "models", "whisper")):
        if cand and os.path.isdir(cand):
            return cand
    return None


def default_speaker_dir() -> str | None:
    here = os.path.dirname(os.path.abspath(__file__))
    for cand in (os.environ.get("COAL_SPEAKER_MODELS"), os.path.join(here, "models", "speakers")):
        if cand and os.path.isdir(cand):
            return cand
    return None


def main(argv: list[str] | None = None) -> int:
    ap = argparse.ArgumentParser(prog="coal-clipper", description="Coal AI clip engine")
    sub = ap.add_subparsers(dest="cmd", required=True)

    def layout_args(p):
        p.add_argument("--layout", default="webcam_top", choices=["webcam_top", "gameplay_only", "webcam_corner"])
        p.add_argument("--cam", help="webcam rect X,Y,W,H in the source video")
        p.add_argument("--captions", default="bold", choices=["bold", "clean", "off"])
        p.add_argument("--caption-pos", default="bottom", choices=["top", "middle", "bottom"])
        p.add_argument("--model", default=default_model_dir(), help="speech model: 'whisperx' / 'whisperx:large-v3-turbo' (GPU, best), "
                            "or a sherpa-onnx Parakeet/Whisper folder")

    def chat_args(p):
        p.add_argument("--chat", help="chat log recorded with the stream (Coal JSON, TwitchDownloader JSON, or text)")
        p.add_argument("--chat-lag", type=float, default=3.0, help="seconds chat lags behind the video")
        p.add_argument("--speakers", default=default_speaker_dir(),
                       help="folder with segmentation.onnx + embedding.onnx (colors captions per person)")
        p.add_argument("--audio-track", type=int, default=-1, help="audio track to listen to; default: auto (Coal recordings use the mic track)")

    a = sub.add_parser("analyze", help="find hype moments")
    a.add_argument("vod")
    a.add_argument("--json")
    a.add_argument("--top", type=int, default=5)
    a.add_argument("--model", default=default_model_dir())
    chat_args(a)

    m = sub.add_parser("make", help="render one vertical short")
    m.add_argument("vod")
    m.add_argument("--start", type=float, required=True)
    m.add_argument("--end", type=float, required=True)
    m.add_argument("--out", required=True)
    m.add_argument("--analysis", help="analysis JSON (for captions)")
    layout_args(m)
    chat_args(m)

    au = sub.add_parser("auto", help="analyze and render the top moments")
    au.add_argument("vod")
    au.add_argument("--outdir", required=True)
    au.add_argument("--top", type=int, default=5)
    layout_args(au)
    chat_args(au)

    args = ap.parse_args(argv)

    if args.cmd == "analyze":
        result = analyze(args.vod, args.model, args.top, chat_path=args.chat, chat_lag=args.chat_lag,
                         speaker_dir=args.speakers, audio_track=args.audio_track)
        text = json.dumps(result, indent=2)
        if args.json:
            with open(args.json, "w") as f:
                f.write(text)
        for mo in result["moments"]:
            print(f"{mo['start']:7.1f}-{mo['end']:6.1f}s  score {mo['score']:5.2f}  {mo['title']!r}  [{'; '.join(mo['reasons'])}]")
        return 0

    if args.cmd == "make":
        words: list[Word] = []
        if args.analysis:
            with open(args.analysis) as f:
                words = words_from(json.load(f))
        elif args.captions != "off" and args.model:
            seg_result = analyze(args.vod, args.model, top=0, log=lambda *_: None,
                                 speaker_dir=args.speakers, audio_track=args.audio_track)
            words = words_from(seg_result)
        render_short(args.vod, args.start, args.end, args.out, args.layout, parse_cam(args.cam),
                     args.captions, args.caption_pos, words,
                     args.audio_track < 0 and count_audio_tracks(args.vod) >= 3)
        print("wrote", args.out)
        return 0

    if args.cmd == "auto":
        os.makedirs(args.outdir, exist_ok=True)
        result = analyze(args.vod, args.model, args.top, chat_path=args.chat, chat_lag=args.chat_lag,
                         speaker_dir=args.speakers, audio_track=args.audio_track)
        words = words_from(result)
        clips = []
        for i, mo in enumerate(result["moments"], 1):
            name = f"clip{i:02d}.mp4"
            out = os.path.join(args.outdir, name)
            render_short(args.vod, mo["start"], mo["end"], out, args.layout, parse_cam(args.cam),
                         args.captions, args.caption_pos, words, result.get("coal_tracks", False))
            thumb = os.path.join(args.outdir, f"clip{i:02d}.jpg")
            subprocess.run([FFMPEG, "-v", "error", "-y", "-ss", "1.5", "-i", out, "-frames:v", "1",
                            "-vf", "scale=360:-2", thumb], check=True)
            clips.append({**mo, "file": name, "thumbnail": os.path.basename(thumb)})
            print(f"  {name}: {mo['start']:.1f}-{mo['end']:.1f}s  {mo['title']!r}")
        with open(os.path.join(args.outdir, "clips.json"), "w") as f:
            json.dump({"source": result["source"], "clips": clips}, f, indent=2)
        print(f"{len(clips)} clips in {args.outdir}")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
