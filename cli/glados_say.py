"""Text to GLaDOS speaking on the figure, in one go: clean the text for speech, split it into sentences, voice each
with the dnhkng/GLaDOS TTS and stream it to the board (glados_voice.py: phrases, gestures, the voice port).

On the command line (cli/glados is a wrapper that picks the host venv):

    cli/glados "Oh. It's you. It's been a long time."
    echo "How are you holding up?" | cli/glados -
    cli/glados "Testing." --dry-run --wav out/voice     # no board: print the gestures, keep the WAVs
    cli/glados --stop | --wake | --sleep | --status | --volume 60 | --motion off

As a library (what glados_mcp.py builds on):

    sp = Speaker("glados.local")
    sp.say("Hello. You're late.")      # returns when the board reports it heard the last sample
    sp.stop()                          # from another thread: cut her off

Setup: sh cli/setup.sh (the host venv and the TTS, in cli/tts/). The board's host comes from
--host, else $GLADOS_HOST, else glados.local.
"""
import argparse, json, os, pathlib, queue, re, sys, threading, time, urllib.parse, urllib.request, wave

import numpy as np

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from glados_voice import PORT, Gestures, Voice, analyse  # noqa: E402

TTS_DIR = pathlib.Path(os.environ.get("GLADOS_TTS", HERE / "tts"))
HOST = os.environ.get("GLADOS_HOST", "glados.local")
GAP_S = 0.4          # silence between sentences: the model trims its own
MAX_CHARS = 220      # longer sentences are split at a clause, to keep each under the board's 30 s and 24 phrases


# ---------------------------------------------------------------- text
_EMOJI = re.compile("[\U0001F000-\U0001FAFF\u2600-\u27BF\uFE0F\u200D]")


def clean(text):
    """what an LLM writes -> what a speech synthesiser can say: no markdown, links, code or emoji"""
    t = re.sub(r"```.*?```", " ", text, flags=re.S)
    t = re.sub(r"`([^`]*)`", r"\1", t)
    t = re.sub(r"!?\[([^\]]*)\]\([^)]*\)", r"\1", t)          # [label](url) -> label
    t = re.sub(r"https?://\S+", " ", t)
    t = re.sub(r"^\s{0,3}(#{1,6}|[-*+•]|\d+[.)])\s+", "", t, flags=re.M)   # headings, bullets, numbered items
    t = re.sub(r"(\*\*|__|\*|_|~~)(?=\S)(.+?)(?<=\S)\1", r"\2", t)
    t = _EMOJI.sub("", t)
    t = t.replace("&", " and ").replace("…", "...")
    t = re.sub(r"(?<=\w)\s*\n\s*\n\s*", ". ", t)               # a paragraph without a full stop ends a sentence
    t = re.sub(r"\s+([.,;:!?])", r"\1", t)
    return re.sub(r"\s+", " ", t).strip()


def sentences(text):
    """one answer -> its sentences, each short enough for one sentence frame"""
    out = []
    for s in re.split(r"(?:(?<=[.!?])|(?<=[.!?][\"')\]]))\s+", text):
        s = s.strip()
        while len(s) > MAX_CHARS:
            cut = max((m.end() for m in re.finditer(r"[,;:—]\s", s[:MAX_CHARS])), default=0)
            if cut < 40:
                cut = s.rfind(" ", 0, MAX_CHARS) + 1 or MAX_CHARS
            out.append(s[:cut].strip())
            s = s[cut:].strip()
        if re.search(r"\w", s):
            out.append(s)
    return out


# ---------------------------------------------------------------- the voice
class Tts:
    """The dnhkng/GLaDOS synthesiser, loaded on first use (about 1 s) and kept."""

    def __init__(self, root=TTS_DIR):
        self.root, self.model, self.lock = pathlib.Path(root), None, threading.Lock()
        self.rate = 22050

    def load(self):
        with self.lock:
            if self.model is None:
                if not (self.root / "models" / "TTS" / "glados.onnx").exists():
                    raise RuntimeError(f"no GLaDOS TTS in {self.root}: run sh cli/setup.sh")
                sys.path.insert(0, str(self.root / "pkg"))
                from loguru import logger
                logger.remove()
                logger.add(sys.stderr, level="WARNING")
                from glados.TTS.tts_glados import SpeechSynthesizer
                self.model = SpeechSynthesizer()
                self.rate = getattr(self.model, "sample_rate", 22050)
        return self.model

    def __call__(self, text):
        """one sentence -> mono float32 at self.rate, its silence trimmed (the soft on- and offset kept)"""
        m = self.load()
        with self.lock:
            a = np.asarray(m.generate_speech_audio(text), np.float32).reshape(-1)
        nz = np.flatnonzero(np.abs(a) > 0.01)
        return a[max(0, nz[0] - int(.03 * self.rate)): nz[-1] + int(.06 * self.rate)] if len(nz) else a


class Board:
    """The board's web API (README, The UI): the talking controls that work without the voice port."""

    def __init__(self, host=HOST, timeout=5):
        self.base, self.timeout = f"http://{host}", timeout

    def post(self, path, **args):
        data = urllib.parse.urlencode(args).encode()
        with urllib.request.urlopen(f"{self.base}/api/{path}", data=data, timeout=self.timeout) as r:
            return json.loads(r.read() or b"{}")

    def state(self):
        with urllib.request.urlopen(f"{self.base}/api/state", timeout=self.timeout) as r:
            return json.loads(r.read())


class Speaker:
    """One answer at a time: the TTS runs a sentence ahead of the stream, so sentence 2 is voiced while 1 plays."""

    def __init__(self, host=HOST, port=PORT, tts=None, on_event=None):
        self.host, self.port = host, port
        self.tts = tts or Tts()
        self.board = Board(host)
        self.on_event = on_event or (lambda line: None)
        self.lock = threading.Lock()      # one answer at a time; a second say waits for the first
        self.cancel = threading.Event()

    def say(self, text, wait=True, dry_run=False, wav_dir=None, gap=GAP_S, seed=None, log=None):
        """Speak one answer. Returns a summary: the sentences, seconds of audio, whether the board heard it all."""
        import random
        parts = sentences(clean(text))
        if not parts:
            return {"sentences": [], "seconds": 0.0, "heard": True}
        with self.lock:
            self.cancel = threading.Event()   # per answer: a late voicing thread of the last one sees its own
            voice = None if dry_run else Voice(self.host, self.port, on_event=self.on_event)
            q, cancel = queue.Queue(maxsize=2), self.cancel

            def put(item):   # gives up when the answer is over, so a failed stream never strands this thread
                while not cancel.is_set():
                    try:
                        return q.put(item, timeout=0.2)
                    except queue.Full:
                        pass

            def voice_all():
                try:
                    for i, s in enumerate(parts):
                        if cancel.is_set():
                            break
                        put((i, s, self.tts(s)))
                except Exception as e:
                    put(e)
                put(None)

            threading.Thread(target=voice_all, daemon=True).start()
            g, seconds, done = Gestures(rng=random.Random(seed)), 0.0, []
            try:
                if voice:
                    voice.wake()   # she ramps to the view pose while the first sentence is voiced
                while not self.cancel.is_set():
                    try:
                        item = q.get(timeout=0.1)
                    except queue.Empty:
                        continue
                    if item is None:
                        break
                    if isinstance(item, Exception):
                        raise item
                    i, s, x = item
                    if self.cancel.is_set():
                        break
                    if i < len(parts) - 1 and gap > 0:
                        x = np.concatenate([x, np.zeros(int(gap * self.tts.rate), np.float32)])
                    sent = analyse(x, self.tts.rate, g, text=s)
                    seconds += len(x) / self.tts.rate
                    if log:
                        log(f"{s}\n" + "".join(f"  {p.t0:5.2f}..{p.t1:5.2f}  swing {p.swing:4.0f}  roll {p.roll:4.0f}"
                                               f"  gaze [{p.gx:.0f}, {p.gy:.0f}]\n" for p in sent.phrases))
                    if wav_dir:
                        save_wav(pathlib.Path(wav_dir) / f"{len(done):02d}.wav", x, self.tts.rate)
                    if voice:
                        voice.say(x, self.tts.rate, sent)
                    done.append(s)
                heard, stopped = dry_run, self.cancel.is_set()
                if voice and not stopped:
                    voice.end()
                    deadline = time.monotonic() + seconds + 15
                    while wait and not heard and not self.cancel.is_set() and time.monotonic() < deadline:
                        heard = voice.wait_idle(0.1)
                    stopped = not heard and self.cancel.is_set()
                if voice and stopped:
                    voice.stop()
            finally:
                self.cancel.set()   # the voicing thread stops early if we failed
                if voice:
                    voice.close()
            return {"sentences": done, "seconds": round(seconds, 2), "heard": bool(heard), "stopped": stopped}

    def stop(self):
        """Cut her off: the board drops what it holds (and swallows the rest of the sentence in flight), the stream
        ends before its next sentence."""
        self.cancel.set()
        return self.board.post("talk/stop")

    def wake(self):
        return self.board.post("talk/wake")

    def sleep(self):
        return self.board.post("talk/sleep")

    def volume(self, pct):
        return self.board.post("talk/config", volume=int(max(0, min(100, pct))))

    def motion(self, on):
        """Whether she moves while she speaks; off (sound only) lasts until turned on again or the board restarts"""
        return self.board.post("talk/config", motion=int(on))

    def status(self):
        s = self.board.state()
        return {**s.get("talk", {}), "joints": joint_table(s)}

    def move(self, joints, text=None, speed=None, timeout=30.0, poll=0.25):
        """Drive the joints to the given angles (joint degrees, {name: angle}), speaking text meanwhile if given;
        returns once they have stopped and she has finished. Talk motion would override the moves, so it is off
        for the move and the speed is this move's only: both go back (unsaved) even if something fails."""
        s = self.board.state()
        motion, old_speed = s["talk"]["motion"], s["speed"]
        speech, said = None, {}
        if motion:
            self.board.post("talk/config", motion=0, save=0)
        try:
            if speed is not None:
                self.board.post("speed", v=int(max(5, min(100, speed))), save=0)
            if text:
                speech = threading.Thread(target=lambda: said.update(self.say(text)), daemon=True)
                speech.start()
            for j, a in joints.items():
                self.board.post("move", j=j, a=a)
            deadline = time.monotonic() + timeout
            while True:
                s = self.board.state()
                if all(abs(j["pos"] - j["target"]) < 0.2 for j in s["joints"]) or time.monotonic() > deadline:
                    break
                time.sleep(poll)
            if speech:
                speech.join(timeout + 60)
        finally:
            if speed is not None:
                self.board.post("speed", v=old_speed, save=0)
            if motion:
                self.board.post("talk/config", motion=1, save=0)
        return {"joints": joint_table(s), "spoke": said.get("sentences", [])}


def joint_table(state):
    """{name: {pos, min, max}} from the board's state: where each joint is and its configured limits; "off": True on
    one that is left out (the lift, in the web UI), which ignores moves"""
    return {j["name"]: {"pos": j["pos"], "min": j["min"], "max": j["max"], **({} if j.get("enabled", True) else {"off": True})}
            for j in state.get("joints", [])}


def save_wav(path, x, rate):
    path.parent.mkdir(parents=True, exist_ok=True)
    with wave.open(str(path), "wb") as w:
        w.setnchannels(1), w.setsampwidth(2), w.setframerate(rate)
        w.writeframes((np.clip(x, -1, 1) * 32767).astype("<i2").tobytes())


# ---------------------------------------------------------------- command line
def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0], formatter_class=argparse.RawTextHelpFormatter)
    ap.add_argument("text", nargs="*", help="what she says; - reads it from stdin")
    ap.add_argument("--host", default=HOST)
    ap.add_argument("--port", type=int, default=PORT)
    ap.add_argument("--dry-run", action="store_true", help="voice and analyse, send nothing to the board")
    ap.add_argument("--wav", metavar="DIR", help="also save each sentence's WAV in DIR")
    ap.add_argument("--no-wait", action="store_true", help="return once streamed, not when she has finished")
    ap.add_argument("--seed", type=int, help="fix the gesture chooser's randomness")
    ap.add_argument("-q", "--quiet", action="store_true", help="don't print the sentences and gestures")
    for c in ("stop", "wake", "sleep", "status"):
        ap.add_argument(f"--{c}", action="store_true")
    ap.add_argument("--volume", type=int, metavar="PCT")
    ap.add_argument("--motion", choices=("on", "off"), help="move while she speaks; off lasts until on or a restart")
    a = ap.parse_args()
    sp = Speaker(a.host, a.port, on_event=None if a.quiet else lambda e: print(f"  board: {e}", file=sys.stderr))
    try:
        if a.stop or a.wake or a.sleep:
            (sp.stop if a.stop else sp.wake if a.wake else sp.sleep)()
        if a.volume is not None:
            sp.volume(a.volume)
        if a.motion:
            sp.motion(a.motion == "on")
        if a.status:
            print(json.dumps(sp.status(), indent=1))
    except OSError as e:
        sys.exit(f"board at {a.host} unreachable: {e}")
    text = sys.stdin.read() if a.text == ["-"] else " ".join(a.text)
    if not text.strip():
        if not (a.stop or a.wake or a.sleep or a.status or a.volume is not None or a.motion):
            ap.error("nothing to say")
        return
    try:
        r = sp.say(text, wait=not a.no_wait, dry_run=a.dry_run, wav_dir=a.wav, seed=a.seed,
                   log=None if a.quiet else lambda s: print(s, end=""))
    except KeyboardInterrupt:
        try:
            sp.stop()
        except OSError:
            pass
        sys.exit(130)
    except OSError as e:
        sys.exit(f"board at {a.host}:{a.port} unreachable: {e}")
    if not a.quiet:
        print(f"{len(r['sentences'])} sentences, {r['seconds']} s" + ("" if r["heard"] or a.no_wait else
                                                                       ", no idle from the board"))


if __name__ == "__main__":
    main()
