"""QuasarOS voice worker: speaks the answers of the Quasar assistant with Qwen3-TTS.

QuasarOS starts this script with the Python of a virtual environment that has the qwen-tts
package (see README, "Voice"). It talks over stdin/stdout only, one JSON object per line, and
never opens a network port. The model is downloaded by Hugging Face on first use when it is
not in the local cache yet.

Requests (stdin):  {"language": "German", "speaker": "Ryan", "instruct": "",
                    "items": [{"id": 1, "text": "...", "out": "C:\\...\\1.wav"}, ...]}
                   All items of one request are generated together (a batch is much faster per
                   second of speech than one sentence after the other).
Answers (stdout):  {"ready": true, "device": "cuda:0"}            once, after the model loaded
                   {"id": 1, "ok": true, "seconds": 2.1}
                   {"id": 1, "ok": false, "error": "..."}
The worker ends when stdin closes.
"""
import json
import os
import sys


def send(obj):
    sys.stdout.write(json.dumps(obj, ensure_ascii=False) + "\n")
    sys.stdout.flush()


def main():
    sys.stdin.reconfigure(encoding="utf-8")
    sys.stdout.reconfigure(encoding="utf-8")
    model_id = os.environ.get("QUASAR_TTS_MODEL", "Qwen/Qwen3-TTS-12Hz-1.7B-CustomVoice")
    try:
        import torch
        import soundfile as sf
        from qwen_tts import Qwen3TTSModel

        if torch.cuda.is_available():
            device, dtype = "cuda:0", torch.bfloat16
        else:
            device, dtype = "cpu", torch.float32
        try:
            model = Qwen3TTSModel.from_pretrained(model_id, device_map=device, dtype=dtype, attn_implementation="sdpa")
        except Exception:
            model = Qwen3TTSModel.from_pretrained(model_id, device_map=device, dtype=dtype)
    except Exception as exc:  # missing packages, no model, out of memory
        send({"ready": False, "error": f"{type(exc).__name__}: {exc}"})
        return 1
    send({"ready": True, "device": device, "model": model_id})

    for line in sys.stdin:
        line = line.strip()
        if not line:
            continue
        items = []
        try:
            req = json.loads(line)
            items = req.get("items") or []
            n = len(items)
            if n == 0:
                continue
            lang = req.get("language") or "English"
            speaker = req.get("speaker") or "Ryan"
            instruct = req.get("instruct") or None
            # The codec runs at about 12.5 frames per second. Capping the frames at a generous
            # speaking time for the longest line stops runaway audio (the model sometimes keeps going).
            longest = max(len(it["text"]) for it in items)
            cap = int(13 * (longest / 7 + 3))
            wavs, sr = model.generate_custom_voice(
                text=[it["text"] for it in items],
                language=[lang] * n,
                speaker=[speaker] * n,
                instruct=[instruct] * n if instruct else None,
                max_new_tokens=cap,
            )
            for it, wav in zip(items, wavs):
                out = it["out"]
                os.makedirs(os.path.dirname(os.path.abspath(out)), exist_ok=True)
                sf.write(out, wav, sr, subtype="PCM_16")
                send({"id": it.get("id"), "ok": True, "seconds": round(len(wav) / sr, 3)})
        except Exception as exc:
            for it in items or [{}]:
                send({"id": it.get("id"), "ok": False, "error": f"{type(exc).__name__}: {exc}"})
    return 0


if __name__ == "__main__":
    sys.exit(main())
