
import os
import io
import wave
import time
import threading
import subprocess

from pathlib import Path

from piper import PiperVoice
from piper import SynthesisConfig


# ==========================================
# 1. CONFIGURATION
# ==========================================

BASE_DIR = Path(__file__).resolve().parents[1]

MODEL_PATH = Path(
    os.getenv(
        "TTS_MODEL_PATH",
        "models/tts/id_ID-news_tts-medium.onnx"
    )
)

if not MODEL_PATH.is_absolute():
    MODEL_PATH = BASE_DIR / MODEL_PATH

SAMPLE_RATE = int(
    os.getenv("TTS_SAMPLE_RATE", "16000")
)

VOLUME = float(
    os.getenv("TTS_VOLUME", "0.7")
)

LENGTH_SCALE = float(
    os.getenv("TTS_LENGTH_SCALE", "1.0")
)

MAX_TEXT_LENGTH = int(
    os.getenv("TTS_MAX_TEXT_LENGTH", "500")
)


# ==========================================
# 2. MODEL STATE
# ==========================================

voice = None

tts_lock = threading.Lock()


# ==========================================
# 3. LOAD TTS MODEL
# ==========================================

def load_tts_model():

    global voice

    if voice is not None:
        return voice

    if not MODEL_PATH.exists():

        raise FileNotFoundError(
            f"TTS model not found: {MODEL_PATH}"
        )

    print("[TTS] Loading Piper model...")

    started = time.perf_counter()

    voice = PiperVoice.load(
        str(MODEL_PATH)
    )

    duration = round(
        (time.perf_counter() - started)
        * 1000
    )

    print(
        f"[TTS] Model ready in {duration} ms"
    )

    return voice


# ==========================================
# 4. CLEAN TEXT
# ==========================================

def clean_text(text):

    text = str(text).strip()

    text = text.replace("**", "")
    text = text.replace("`", "")
    text = text.replace("#", "")

    text = " ".join(
        text.split()
    )

    if not text:

        raise ValueError(
            "TTS text cannot be empty"
        )

    if len(text) > MAX_TEXT_LENGTH:

        raise ValueError(
            "TTS text is too long"
        )

    return text


# ==========================================
# 5. CONVERT AUDIO
# ==========================================

def convert_to_pcm(wav_bytes):

    command = [
        "ffmpeg",

        "-hide_banner",
        "-loglevel", "error",

        "-i", "pipe:0",

        "-ac", "1",

        "-ar", str(SAMPLE_RATE),

        "-acodec", "pcm_s16le",

        "-f", "s16le",

        "pipe:1",
    ]

    result = subprocess.run(
        command,

        input=wav_bytes,

        stdout=subprocess.PIPE,

        stderr=subprocess.PIPE,

        timeout=30,

        check=True,
    )

    return result.stdout


# ==========================================
# 6. CREATE WAV FROM PCM
# ==========================================

def pcm_to_wav(pcm_bytes):

    buffer = io.BytesIO()

    with wave.open(buffer, "wb") as wav:

        wav.setnchannels(1)

        wav.setsampwidth(2)

        wav.setframerate(SAMPLE_RATE)

        wav.writeframes(pcm_bytes)

    return buffer.getvalue()


# ==========================================
# 7. GENERATE SPEECH
# ==========================================

def generate_speech(text):

    if os.getenv("TTS_ENABLED", "true") == "false":

        raise RuntimeError(
            "TTS is disabled"
        )

    text = clean_text(text)

    started = time.perf_counter()

    print("[TTS] Generating speech")
    print("[TTS] Text:", text)

    # Keep a single inference running.
    with tts_lock:

        model = load_tts_model()

        config = SynthesisConfig(

            volume=VOLUME,

            length_scale=LENGTH_SCALE,
        )

        raw_wav = io.BytesIO()

        # Generate original Piper WAV.
        with wave.open(raw_wav, "wb") as wav:

            model.synthesize_wav(
                text,

                wav,

                syn_config=config,
            )

        wav_bytes = raw_wav.getvalue()

    # Convert into ESP8266-compatible PCM.
    pcm_bytes = convert_to_pcm(
        wav_bytes
    )

    final_wav = pcm_to_wav(
        pcm_bytes
    )

    audio_duration_ms = round(
        len(pcm_bytes)
        / (SAMPLE_RATE * 2)
        * 1000
    )

    processing_time_ms = round(
        (time.perf_counter() - started)
        * 1000
    )

    print(
        "[TTS] Audio duration:",
        audio_duration_ms,
        "ms"
    )

    print(
        "[TTS] Processing time:",
        processing_time_ms,
        "ms"
    )

    print(
        "[TTS] PCM bytes:",
        len(pcm_bytes)
    )

    return {
        "text": text,

        "sampleRate": SAMPLE_RATE,

        "channels": 1,

        "bitsPerSample": 16,

        "audioDurationMs": audio_duration_ms,

        "processingTimeMs": processing_time_ms,

        "pcm": pcm_bytes,

        "wav": final_wav,
    }


# ==========================================
# 8. HEALTH CHECK
# ==========================================

def get_tts_status():

    return {
        "enabled":
            os.getenv(
                "TTS_ENABLED",
                "true"
            ) != "false",

        "engine": "piper",

        "model": MODEL_PATH.name,

        "modelAvailable":
            MODEL_PATH.exists(),

        "modelLoaded":
            voice is not None,

        "sampleRate": SAMPLE_RATE,

        "channels": 1,

        "bitsPerSample": 16,
    }
