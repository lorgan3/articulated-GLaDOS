# Command line tool and MCP server

Both turn text into GLaDOS's voice on your computer and stream it to the figure. The computer has to be on the same network.

## Set up once

You need [uv](https://docs.astral.sh/uv/). From the repository's root:

```
sh cli/setup.sh
```

This makes a Python environment and downloads her voice from [dnhkng/GLaDOS](https://github.com/dnhkng/GLaDOS), about 130 MB.

## Command line

```
cli/glados "Oh. It's you."
echo "Did you miss me?" | cli/glados -
cli/glados --wake
cli/glados --sleep
cli/glados --stop
cli/glados --volume 60
cli/glados --motion off
cli/glados --status
```

To try the voice without the figure, `cli/glados "Testing." --dry-run --wav out` writes WAV files to `out`.

## MCP server

It has the tools `say`, `move`, `stop`, `wake`, `sleep`, `status`, `volume` and `motion`. Her character is in [PERSONALITY.md](PERSONALITY.md). To add it to Claude Code, from the repository's root:

```
claude mcp add glados -- "$PWD/cli/.venv/bin/python" "$PWD/cli/glados_mcp.py"
```

For another MCP client, use that Python as the command and that script as its argument.

## If glados.local is not found

Use her IP address. On the command line add `--host <ip>`. For the MCP server:

```
claude mcp add glados -e GLADOS_HOST=<ip> -- "$PWD/cli/.venv/bin/python" "$PWD/cli/glados_mcp.py"
```
