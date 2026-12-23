#!/bin/sh
# The host's venv (cli/.venv) and her voice: the dnhkng/GLaDOS TTS (github.com/dnhkng/GLaDOS, MIT), its
# Piper/VITS model and phonemizer, in cli/tts/ (not in git, 127 MB).
#   sh cli/setup.sh              # download the TTS
#   sh cli/setup.sh --from DIR   # copy it from a folder that already has models/ and pkg/
set -e
H=$(cd "$(dirname "$0")" && pwd); cd "$H"
if [ "$1" = "--from" ]; then
  mkdir -p tts && cp -R "$2/models" "$2/pkg" tts/
else
  mkdir -p tts/models/TTS tts/pkg/glados/TTS tts/pkg/glados/utils
  for f in glados.onnx phomenizer_en.onnx; do
    curl -sfL -o tts/models/TTS/$f https://github.com/dnhkng/GlaDOS/releases/download/0.1/$f
  done
  R=https://raw.githubusercontent.com/dnhkng/GLaDOS/main
  for f in glados.json idx_to_token.pkl lang_phoneme_dict.pkl phoneme_to_id.pkl token_to_idx.pkl; do
    curl -sfL -o tts/models/TTS/$f $R/models/TTS/$f
  done
  for f in TTS/phonemizer.py TTS/tts_glados.py onnx_runtime.py utils/resources.py; do
    curl -sfL -o tts/pkg/glados/$f $R/src/glados/$f
  done
  touch tts/pkg/glados/__init__.py tts/pkg/glados/TTS/__init__.py tts/pkg/glados/utils/__init__.py
fi
find tts -name __pycache__ -prune -exec rm -rf {} +
uv venv -q .venv --python 3.12 --allow-existing
uv pip install -q --python .venv/bin/python -r requirements.txt
echo "ready: $H/.venv/bin/python $H/glados_say.py \"Hello.\" --dry-run"
