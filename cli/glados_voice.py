"""The sending side of GLaDOS's voice, as a reference: analyse speech the way firmware/TALKING.md lays out (phrases,
syllable envelope, gestures) and stream it to the board's voice port.

As a library (what the live host builds on):

    from glados_voice import Voice, analyse, Gestures
    v = Voice("glados.local")                 # connects, reads the board's hello
    g = Gestures()                            # one per answer: it remembers the roll's sign and the turn-away
    for text, pcm, rate in tts_sentences:     # pcm: mono float or int16 numpy array
        v.say(pcm, rate, analyse(pcm, rate, g, text=text))
    v.end()                                   # the answer is over: she settles; v.wait_idle() blocks until heard

On the command line (one WAV per sentence, played as one answer):

    python cli/glados_voice.py v9.wav v10.wav v11.wav --host glados.local
    python cli/glados_voice.py v9.wav v10.wav v11.wav --gestures gestures.json
    python cli/glados_voice.py line.wav --text "Now stop staring. That's my job." --dry-run

Needs numpy and scipy (both in requirements.txt). Reads 8/16/24/32-bit PCM WAVs with the standard library.
"""
import argparse, json, math, random, re, socket, struct, sys, threading, time, wave
from dataclasses import dataclass, field

import numpy as np
from scipy.ndimage import gaussian_filter1d
from scipy.signal import resample_poly

PORT = 7700
RATE = 22050          # what the board plays: 16-bit signed mono
ENV_HZ = 50           # the syllable envelope's rate
FRAME_S = 0.01        # analysis frames (TALKING.md 1)
GATE = 0.08           # speaking: RMS over this fraction of the 95th percentile
BREATH_S = 0.30       # shorter gaps are a breath, not a pause: one phrase
SYL_SIGMA_S = 0.09    # the syllable layer's Gaussian (TALKING.md 3)
MAX_PHRASES, MAX_ENV = 24, 1500   # the board's limits per sentence (30 s of envelope)


@dataclass
class Phrase:
    t0: float          # s from the sentence's first sample
    t1: float
    swing: float = 0
    roll: float = 0
    gx: float = 0
    gy: float = 0


@dataclass
class Sentence:
    phrases: list
    env: bytes         # 50 Hz, 0..255: the syllable envelope, normalised to its peak


# ---------------------------------------------------------------- audio
def to_board(pcm, rate):
    """mono float in -1..1 (or int16) at any rate -> int16 at RATE"""
    x = np.asarray(pcm)
    if x.ndim > 1:
        x = x.mean(axis=1)
    if x.dtype.kind in "iu":
        x = x.astype(np.float32) / 32768.0
    if rate != RATE:
        g = math.gcd(int(rate), RATE)
        x = resample_poly(x, RATE // g, int(rate) // g)
    return (np.clip(x, -1, 1) * 32767).astype("<i2")


def read_wav(path):
    with wave.open(str(path)) as w:
        n, ch, width, rate = w.getnframes(), w.getnchannels(), w.getsampwidth(), w.getframerate()
        raw = w.readframes(n)
    if width == 1:
        x = (np.frombuffer(raw, np.uint8).astype(np.float32) - 128) / 128
    elif width == 2:
        x = np.frombuffer(raw, "<i2").astype(np.float32) / 32768
    elif width == 3:
        b = np.frombuffer(raw, np.uint8).reshape(-1, 3)
        x = ((b[:, 0].astype(np.int32) | b[:, 1].astype(np.int32) << 8 | b[:, 2].astype(np.int32) << 16) << 8 >> 8)
        x = x.astype(np.float32) / 8388608
    else:
        x = np.frombuffer(raw, "<i4").astype(np.float32) / 2147483648
    return x.reshape(-1, ch).mean(axis=1), rate


# ---------------------------------------------------------------- analysis (TALKING.md 1 and 3)
def envelope(x, rate):
    """10 ms RMS over the sentence's 95th percentile, 0..1"""
    hop = max(1, int(rate * FRAME_S))
    n = len(x) // hop
    r = np.sqrt(np.mean(np.asarray(x[:n * hop], np.float32).reshape(n, hop) ** 2, axis=1))
    ref = np.percentile(r[r > 0], 95) + 1e-9 if np.any(r > 0) else 1.0
    return np.clip(r / ref, 0, 1)


def find_phrases(rms):
    """speech runs, merged across breaths"""
    on = rms > GATE
    runs, start = [], None
    for i, v in enumerate(np.append(on, False)):
        if v and start is None:
            start = i
        elif not v and start is not None:
            runs.append([start * FRAME_S, i * FRAME_S])
            start = None
    merged = []
    for r in runs:
        if merged and r[0] - merged[-1][1] < BREATH_S:
            merged[-1][1] = r[1]
        else:
            merged.append(r)
    return [Phrase(t0, t1) for t0, t1 in merged]


def syllables(rms):
    """the syllable layer at 50 Hz, 0..255"""
    s = gaussian_filter1d(rms, SYL_SIGMA_S / FRAME_S)
    s = s / (s.max() + 1e-9)
    t = np.arange(0, len(s) * FRAME_S, 1 / ENV_HZ)
    s50 = np.interp(t, np.arange(len(s)) * FRAME_S, s)
    return bytes(np.clip(np.round(s50 * 255), 0, 255).astype(np.uint8)[:MAX_ENV])


# ---------------------------------------------------------------- gestures
@dataclass
class Gestures:
    """The automatic chooser (TALKING.md 1), one per answer: the roll's sign carries across its sentences, the
    turn-away happens at most once. A proposal, untried on live speech."""
    rng: random.Random = field(default_factory=random.Random)
    roll_sign: int = 1
    phrases_so_far: int = 0
    turned_away: bool = False
    last: tuple = None
    turn_away_odds: float = 0.25

    def pick(self, ph, i, n, prev_gap, words=None, question=False):
        u = self.rng.uniform
        short = (words is not None and words <= 4) or (ph.t1 - ph.t0) <= 1.2
        jab = i == n - 1 and n > 1 and short and prev_gap >= 0.4
        if jab and not self.turned_away and self.rng.random() < self.turn_away_odds:
            self.turned_away = True
            g = (-12, u(6, 12) * self.roll_sign, u(22, 28), u(9, 14))
        elif jab:
            g = (u(20, 26), u(-3, 3), 0, 0)
        elif question:
            g = (u(10, 16), u(12, 14) * self.roll_sign, 0, 0)
        elif self.phrases_so_far == 0:
            g = (u(0, 8), u(6, 14) * self.roll_sign, 0, 0)
        else:
            g = (u(8, 22), u(6, 14) * self.roll_sign, 0, 0)
        if self.last and abs(g[0] - self.last[0]) < 4 and abs(g[1] - self.last[1]) < 4:   # never twice the same
            g = (g[0] + (6 if g[0] < 14 else -6), *g[1:])
        if abs(g[1]) > 4:
            self.roll_sign = -self.roll_sign   # the next cock goes the other way
        self.last = g
        self.phrases_so_far += 1
        ph.swing, ph.roll, ph.gx, ph.gy = (round(v) for v in g)


def clauses(text):
    """a sentence's clauses, by its punctuation, with their word counts and whether each asks"""
    parts = [p.strip() for p in re.split(r"(?<=[.,;:!?—])\s+", text.strip()) if p.strip()]
    return [(len(p.split()), p.endswith("?")) for p in parts]


def analyse(pcm, rate, gestures=None, text=None, manual=None):
    """One sentence -> its phrases with gestures and its syllable envelope. manual: [[swing, roll, gx, gy], ...]
    by phrase, for directed lines (the film's); missing entries fall back to the chooser."""
    x = np.asarray(pcm, np.float32)
    if x.dtype.kind in "iu":
        x = x / 32768
    rms = envelope(x, rate)
    phrases = find_phrases(rms)[:MAX_PHRASES]
    gestures = gestures or Gestures()
    cl = clauses(text) if text else None
    if cl and len(cl) != len(phrases):
        cl = None   # phrases found in the audio don't line up with the text: the audio alone decides
    for i, ph in enumerate(phrases):
        if manual and i < len(manual):
            g = list(manual[i]) + [0, 0, 0, 0]
            ph.swing, ph.roll, ph.gx, ph.gy = g[:4]
            gestures.last = tuple(g[:4])
            gestures.phrases_so_far += 1
            continue
        gap = ph.t0 - phrases[i - 1].t1 if i else 9
        words, q = cl[i] if cl else (None, False)
        gestures.pick(ph, i, len(phrases), gap, words, q)
    return Sentence(phrases, syllables(rms))


# ---------------------------------------------------------------- the wire (TALKING.md, "The voice port")
def frame(kind, payload=b""):
    return struct.pack("<cI", kind, len(payload)) + payload


def say_frame(s):
    p = struct.pack("<BBH", 1, len(s.phrases), len(s.env))
    for ph in s.phrases:
        c = lambda v: max(-128, min(127, int(round(v))))
        p += struct.pack("<HHbbbb", min(65535, round(ph.t0 * 1000)), min(65535, round(ph.t1 * 1000)),
                         c(ph.swing), c(ph.roll), c(ph.gx), c(ph.gy))
    return frame(b"S", p + s.env)


class Voice:
    """One connection to the board. The board reads as fast as it plays (TCP backpressure), so say() returns about
    1.5 s before the sentence has finished playing."""

    def __init__(self, host="glados.local", port=PORT, on_event=None):
        self.sock = socket.create_connection((host, port), timeout=10)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(None)
        f = self.sock.makefile("r")
        hello = f.readline().strip()
        if not hello.startswith("glados voice 1") or f"rate={RATE}" not in hello:
            raise RuntimeError(f"unexpected board hello: {hello!r}")
        self.idle = threading.Event()
        self.on_event = on_event or (lambda line: None)

        def read():
            for line in f:
                line = line.strip()
                if line == "idle":
                    self.idle.set()
                self.on_event(line)
        threading.Thread(target=read, daemon=True).start()

    def say(self, pcm, rate, sentence):
        self.idle.clear()
        self.sock.sendall(say_frame(sentence))
        b = to_board(pcm, rate).tobytes()
        for i in range(0, len(b), 4096):
            self.sock.sendall(frame(b"A", b[i:i + 4096]))

    def end(self):
        self.sock.sendall(frame(b"E"))

    def stop(self):
        self.sock.sendall(frame(b"X"))

    def wake(self):
        self.sock.sendall(frame(b"W"))

    def sleep(self):
        self.sock.sendall(frame(b"Z"))

    def wait_idle(self, timeout=None):
        return self.idle.wait(timeout)

    def close(self):
        self.sock.close()


# ---------------------------------------------------------------- command line
def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("wav", nargs="+", help="one WAV per sentence, played as one answer")
    ap.add_argument("--host", default="glados.local")
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--text", action="append", help="a sentence's text, in the WAVs' order (guides the gestures)")
    ap.add_argument("--gestures", help="JSON: per WAV a list of [swing, roll, gx, gy] per phrase (directed lines)")
    ap.add_argument("--gap", type=float, default=0.5, help="silence between sentences, s")
    ap.add_argument("--seed", type=int)
    ap.add_argument("--dry-run", action="store_true", help="print the analysis, send nothing")
    a = ap.parse_args()
    manual = json.load(open(a.gestures)) if a.gestures else []
    g = Gestures(rng=random.Random(a.seed))
    voice = None if a.dry_run else Voice(a.host, a.port, on_event=lambda e: print(f"  board: {e}"))
    try:
        for k, path in enumerate(a.wav):
            x, rate = read_wav(path)
            if k < len(a.wav) - 1 and a.gap > 0:
                x = np.concatenate([x, np.zeros(int(a.gap * rate), np.float32)])
            text = a.text[k] if a.text and k < len(a.text) else None
            s = analyse(x, rate, g, text=text, manual=manual[k] if k < len(manual) else None)
            print(f"{path}: {len(x) / rate:.2f} s, {len(s.phrases)} phrases")
            for ph in s.phrases:
                print(f"  {ph.t0:5.2f}..{ph.t1:5.2f}  swing {ph.swing:4.0f}  roll {ph.roll:4.0f}  gaze [{ph.gx:.0f}, {ph.gy:.0f}]")
            if voice:
                voice.say(x, rate, s)
        if voice:
            voice.end()
            if not voice.wait_idle(60):
                print("no idle from the board within 60 s")
    except KeyboardInterrupt:
        if voice:
            voice.stop()
            time.sleep(0.2)
    finally:
        if voice:
            voice.close()


if __name__ == "__main__":
    sys.exit(main())
