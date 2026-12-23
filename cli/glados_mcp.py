"""GLaDOS as an MCP server (stdio): tools to speak through the figure, and her personality as the server's
instructions, so any MCP client's LLM answers in her voice and tone (PERSONALITY.md).

    claude mcp add glados -- /path/to/cli/.venv/bin/python /path/to/cli/glados_mcp.py

The TTS stays loaded between calls; the board's
host comes from $GLADOS_HOST, else glados.local. Built on glados_say.Speaker (the same path as the glados command).
"""
import pathlib, sys, threading

HERE = pathlib.Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
from mcp.server.mcpserver import MCPServer  # noqa: E402

from glados_say import HOST, Speaker  # noqa: E402

PERSONALITY = (HERE / "PERSONALITY.md").read_text()
speaker = Speaker(HOST)
mcp = MCPServer("glados", instructions=PERSONALITY)
_background = None


def _unreachable(e):
    return f"The figure at {speaker.host} is unreachable ({e}). Nothing was spoken."


@mcp.tool()
def say(text: str, wait: bool = True) -> str:
    """Speak text aloud as GLaDOS on the desk figure, which moves with each phrase. Plain spoken sentences only
    (no markdown, lists, URLs, code or emoji); short sentences, ending on a short jab. With wait (the default) it
    returns once she has finished speaking; without, it returns at once and a later say queues behind this one."""
    global _background
    if not wait:
        def run():
            try:
                speaker.say(text)
            except Exception as e:  # nobody to report to: the next status call shows the state
                print(f"glados say failed: {e}", file=sys.stderr)
        _background = threading.Thread(target=run, daemon=True)
        _background.start()
        return "Speaking."
    try:
        r = speaker.say(text)
    except OSError as e:
        return _unreachable(e)
    if r["stopped"]:
        return f"Stopped after {len(r['sentences'])} sentences."
    return f"Spoke {len(r['sentences'])} sentences ({r['seconds']} s)." + (
        "" if r["heard"] else " The board did not confirm it finished.")


@mcp.tool()
def stop() -> str:
    """Cut GLaDOS off mid-answer; she settles."""
    try:
        speaker.stop()
    except OSError as e:
        return _unreachable(e)
    return "Stopped."


@mcp.tool()
def wake() -> str:
    """Bring the figure to her viewing pose ahead of an answer (say also does this itself)."""
    try:
        speaker.wake()
    except OSError as e:
        return f"Could not wake her: {e} (is her motion off? The motion tool turns it on)"
    return "Awake."


@mcp.tool()
def sleep() -> str:
    """Make the figure stop her idle drift and hold still."""
    try:
        speaker.sleep()
    except OSError as e:
        return _unreachable(e)
    return "Asleep."


@mcp.tool()
def status() -> dict:
    """Whether the figure is reachable, her talking state (asleep/awake, speaking, motion on, volume) and each
    joint's position and limits."""
    try:
        return {"reachable": True, "host": speaker.host, **speaker.status()}
    except OSError as e:
        return {"reachable": False, "host": speaker.host, "error": str(e)}


@mcp.tool()
def move(lift: float | None = None, bend: float | None = None, roll: float | None = None,
         yaw: float | None = None, say: str | None = None, speed: int | None = None) -> dict:
    """Move the figure's joints to these angles (degrees; leave a joint out to keep it), speaking say meanwhile if
    given, and return once she has stopped: where each joint ended up and its limits. Angles past a limit are
    clamped. yaw turns the base, -90..90. lift tilts the arm, + raises it. bend pitches the head, + looks up.
    roll tilts the head sideways, -45..45. A joint marked off ignores moves. status gives each joint's position and limits. speed is 5..100 percent
    for this move only. Her talking gestures pause during the move and come back after."""
    joints = {k: v for k, v in (("lift", lift), ("bend", bend), ("roll", roll), ("yaw", yaw)) if v is not None}
    try:
        return speaker.move(joints, text=say, speed=speed)
    except OSError as e:
        return {"error": _unreachable(e)}


@mcp.tool()
def volume(percent: int) -> str:
    """Set her speaker volume, 0 to 100 (60 is the tested level; full volume may distort)."""
    try:
        speaker.volume(percent)
    except OSError as e:
        return _unreachable(e)
    return f"Volume {max(0, min(100, percent))} %."


@mcp.tool()
def motion(on: bool) -> str:
    """Whether she moves while she speaks (on by default). Off is sound only, until turned on again or she restarts.
    Turn it off only when the user asks."""
    try:
        speaker.motion(on)
    except OSError as e:
        return _unreachable(e)
    return "She moves while she speaks." if on else "She keeps still while she speaks."


@mcp.prompt()
def glados() -> str:
    """Her personality and speaking rules, as a system prompt for an LLM that should answer as GLaDOS."""
    return PERSONALITY


if __name__ == "__main__":
    threading.Thread(target=speaker.tts.load, daemon=True).start()   # warm the voice while the client connects
    mcp.run()
