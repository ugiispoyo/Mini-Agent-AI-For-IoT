import os
import io
import re
import time
import wave
import threading

from pathlib import Path
from math import gcd
from typing import Iterator

import numpy as np

from scipy.signal import resample_poly

from dotenv import load_dotenv

from piper import PiperVoice, SynthesisConfig


# ==========================================
# 1. LOAD ENV
# ==========================================

BASE_DIR = Path(__file__).resolve().parent.parent

load_dotenv(BASE_DIR / ".env")


# ==========================================
# 2. CONFIGURATION
# ==========================================

TTS_ENABLED = (
    os.getenv("TTS_ENABLED", "true").lower()
    == "true"
)

TTS_MODEL_PATH = os.getenv(
    "TTS_MODEL_PATH",
    "models/tts/id_ID-news_tts-medium.onnx",
)

TTS_SAMPLE_RATE = int(
    os.getenv("TTS_SAMPLE_RATE", "16000")
)

TTS_VOLUME = float(
    os.getenv("TTS_VOLUME", "1.0")
)

TTS_LENGTH_SCALE = float(
    os.getenv("TTS_LENGTH_SCALE", "0.9")
)

TTS_MAX_TEXT_LENGTH = int(
    os.getenv("TTS_MAX_TEXT_LENGTH", "500")
)

TTS_PRELOAD = (
    os.getenv("TTS_PRELOAD", "true").lower()
    == "true"
)

TTS_WARMUP = (
    os.getenv("TTS_WARMUP", "true").lower()
    == "true"
)

TTS_DEBUG = (
    os.getenv("TTS_DEBUG", "true").lower()
    == "true"
)

TTS_CHUNK_BYTES = int(
    os.getenv("TTS_CHUNK_BYTES", "640")
)

TTS_STREAMING_ENABLED = (
    os.getenv(
        "TTS_STREAMING_ENABLED",
        "true",
    ).lower() == "true"
)

TTS_STREAMING_DEBUG = (
    os.getenv(
        "TTS_STREAMING_DEBUG",
        "true",
    ).lower() == "true"
)

TTS_PHRASE_SPLIT_ENABLED = (
    os.getenv(
        "TTS_PHRASE_SPLIT_ENABLED",
        "true",
    ).lower() == "true"
)

TTS_PHRASE_MAX_CHARACTERS = int(
    os.getenv(
        "TTS_PHRASE_MAX_CHARACTERS",
        "40",
    )
)

TTS_PHRASE_SILENCE_MS = int(
    os.getenv(
        "TTS_PHRASE_SILENCE_MS",
        "80",
    )
)

TTS_CHANNELS = 1

TTS_BITS_PER_SAMPLE = 16

TTS_SAMPLE_WIDTH = 2


# ==========================================
# 3. VALIDATE CONFIGURATION
# ==========================================

if TTS_SAMPLE_RATE <= 0:
    raise ValueError("Invalid TTS sample rate")

if TTS_LENGTH_SCALE <= 0:
    raise ValueError("Invalid TTS length scale")

if not 0 <= TTS_VOLUME <= 1.0:
    raise ValueError("Invalid TTS volume")

if (
    TTS_CHUNK_BYTES <= 0
    or TTS_CHUNK_BYTES % 2 != 0
):
    raise ValueError("Invalid TTS chunk size")


# ==========================================
# 4. GLOBAL MODEL
# ==========================================

voice = None

model_lock = threading.Lock()

inference_lock = threading.Lock()

model_load_time_ms = 0

model_warmup_time_ms = 0


# ==========================================
# 5. PERFORMANCE HELPER
# ==========================================

def elapsed_ms(started_at):

    return round(
        (time.perf_counter() - started_at)
        * 1000,
        2,
    )


# ==========================================
# 6. RESOLVE MODEL PATH
# ==========================================

def get_model_path():

    model_path = Path(TTS_MODEL_PATH)

    if not model_path.is_absolute():

        model_path = (
            BASE_DIR / model_path
        ).resolve()

    return model_path


# ==========================================
# 7. SYNTHESIS CONFIGURATION
# ==========================================

def get_synthesis_config():

    return SynthesisConfig(
        volume=TTS_VOLUME,
        length_scale=TTS_LENGTH_SCALE,
        normalize_audio=True,
    )


# ==========================================
# 8. LOAD PIPER MODEL
# ==========================================

def load_tts_model():

    global voice
    global model_load_time_ms

    if not TTS_ENABLED:

        raise RuntimeError(
            "TTS is disabled"
        )

    if voice is not None:

        return voice

    with model_lock:

        if voice is not None:

            return voice

        model_path = get_model_path()

        if not model_path.exists():

            raise FileNotFoundError(
                f"TTS model not found: "
                f"{model_path}"
            )

        print(
            "[TTS] Loading Piper model..."
        )

        started_at = time.perf_counter()

        voice = PiperVoice.load(
            str(model_path)
        )

        model_load_time_ms = elapsed_ms(
            started_at
        )

        print(
            "[TTS] Model loaded:",
            model_path.name,
        )

        print(
            "[TTS] Model sample rate:",
            voice.config.sample_rate,
        )

        print(
            "[TTS] Load time:",
            model_load_time_ms,
            "ms",
        )

        return voice


# ==========================================
# 9. CLEAN TEXT
# ==========================================

def clean_text(text: str) -> str:

    if not isinstance(text, str):

        raise ValueError(
            "Text must be a string"
        )

    text = text.strip()

    text = re.sub(
        r"[*_`#]",
        "",
        text,
    )

    text = re.sub(
        r"\s+",
        " ",
        text,
    ).strip()

    if not text:

        raise ValueError(
            "Text cannot be empty"
        )

    if len(text) > TTS_MAX_TEXT_LENGTH:

        raise ValueError(
            "Text exceeds maximum length"
        )

    return text


# ==========================================
# 10. IN-MEMORY AUDIO RESAMPLING
# ==========================================

def resample_pcm(
    pcm: bytes,
    source_rate: int,
    target_rate: int,
) -> bytes:

    if not pcm:

        return b""

    if len(pcm) % 2 != 0:

        raise ValueError(
            "Invalid PCM byte length"
        )

    if source_rate <= 0 or target_rate <= 0:

        raise ValueError(
            "Invalid sample rate"
        )

    if source_rate == target_rate:

        return pcm

    samples = np.frombuffer(
        pcm,
        dtype="<i2",
    ).astype(np.float32)

    divisor = gcd(
        source_rate,
        target_rate,
    )

    up = target_rate // divisor

    down = source_rate // divisor

    # Polyphase resampling.
    # No FFmpeg subprocess.

    resampled = resample_poly(
        samples,
        up,
        down,
    )

    resampled = np.clip(
        np.rint(resampled),
        -32768,
        32767,
    )

    return resampled.astype(
        "<i2"
    ).tobytes()


# ==========================================
# 11. CONVERT PIPER CHUNK TO PCM
# ==========================================

def convert_chunk_to_pcm(chunk) -> bytes:

    if chunk.sample_width != 2:

        raise ValueError(
            "Unsupported Piper sample width"
        )

    if chunk.sample_channels != 1:

        raise ValueError(
            "Expected mono Piper audio"
        )

    raw_pcm = chunk.audio_int16_bytes

    return resample_pcm(
        pcm=raw_pcm,
        source_rate=chunk.sample_rate,
        target_rate=TTS_SAMPLE_RATE,
    )


# ==========================================
# 12. PCM TO WAV
# ==========================================

def pcm_to_wav(pcm: bytes) -> bytes:

    output = io.BytesIO()

    with wave.open(output, "wb") as wav:

        wav.setnchannels(
            TTS_CHANNELS
        )

        wav.setsampwidth(
            TTS_SAMPLE_WIDTH
        )

        wav.setframerate(
            TTS_SAMPLE_RATE
        )

        wav.writeframes(pcm)

    return output.getvalue()


# ==========================================
# 13. AUDIO DURATION
# ==========================================

def get_audio_duration_ms(
    pcm_bytes: int,
) -> int:

    bytes_per_second = (
        TTS_SAMPLE_RATE
        * TTS_CHANNELS
        * TTS_SAMPLE_WIDTH
    )

    return round(
        pcm_bytes
        / bytes_per_second
        * 1000
    )


# ==========================================
# 14. WARM UP MODEL
# ==========================================

def warmup_tts():

    global model_warmup_time_ms

    model = load_tts_model()

    print(
        "[TTS] Warming up model..."
    )

    started_at = time.perf_counter()

    with inference_lock:

        for chunk in model.synthesize(
            "Halo.",
            syn_config=get_synthesis_config(),
        ):

            convert_chunk_to_pcm(chunk)

    model_warmup_time_ms = elapsed_ms(
        started_at
    )

    print(
        "[TTS] Warmup completed:",
        model_warmup_time_ms,
        "ms",
    )

    return model_warmup_time_ms


# ==========================================
# 15. GENERATE SPEECH
# ==========================================

def generate_speech(text: str):

    started_at = time.perf_counter()

    text = clean_text(text)

    model = load_tts_model()

    config = get_synthesis_config()

    pcm_parts = []

    synthesis_time_ms = 0.0

    resample_time_ms = 0.0

    first_audio_ms = None

    sentence_chunks = 0

    lock_started_at = time.perf_counter()

    with inference_lock:

        queue_time_ms = elapsed_ms(
            lock_started_at
        )

        generator = model.synthesize(
            text,
            syn_config=config,
        )

        while True:

            synthesis_started_at = (
                time.perf_counter()
            )

            try:

                chunk = next(generator)

            except StopIteration:

                synthesis_time_ms += elapsed_ms(
                    synthesis_started_at
                )

                break

            synthesis_time_ms += elapsed_ms(
                synthesis_started_at
            )

            # Convert directly from Piper PCM.

            resample_started_at = (
                time.perf_counter()
            )

            pcm = convert_chunk_to_pcm(
                chunk
            )

            resample_time_ms += elapsed_ms(
                resample_started_at
            )

            if not pcm:

                continue

            pcm_parts.append(pcm)

            sentence_chunks += 1

            if first_audio_ms is None:

                first_audio_ms = elapsed_ms(
                    started_at
                )

    # ======================================
    # JOIN AUDIO
    # ======================================

    pcm = b"".join(pcm_parts)

    if not pcm:

        raise RuntimeError(
            "Piper produced no audio"
        )

    # Preserve existing WAV compatibility.

    wav_started_at = time.perf_counter()

    wav = pcm_to_wav(pcm)

    wav_generation_ms = elapsed_ms(
        wav_started_at
    )

    audio_duration_ms = (
        get_audio_duration_ms(len(pcm))
    )

    processing_time_ms = elapsed_ms(
        started_at
    )

    real_time_factor = round(
        processing_time_ms
        / max(1, audio_duration_ms),
        4,
    )

    metrics = {
        "queueTimeMs": queue_time_ms,

        "firstAudioMs": first_audio_ms,

        "synthesisTimeMs": round(
            synthesis_time_ms,
            2,
        ),

        "resampleTimeMs": round(
            resample_time_ms,
            2,
        ),

        "wavGenerationMs": (
            wav_generation_ms
        ),

        "sentenceChunks": (
            sentence_chunks
        ),

        "realTimeFactor": (
            real_time_factor
        ),
    }

    # ======================================
    # PERFORMANCE LOG
    # ======================================

    if TTS_DEBUG:

        print()

        print(
            "========== TTS V7.2 =========="
        )

        print(
            "[TTS] Text:",
            text,
        )

        print(
            "[TTS] Characters:",
            len(text),
        )

        print(
            "[TTS] Queue:",
            queue_time_ms,
            "ms",
        )

        print(
            "[TTS] First audio:",
            first_audio_ms,
            "ms",
        )

        print(
            "[TTS] Synthesis:",
            round(
                synthesis_time_ms,
                2,
            ),
            "ms",
        )

        print(
            "[TTS] Resampling:",
            round(
                resample_time_ms,
                2,
            ),
            "ms",
        )

        print(
            "[TTS] WAV generation:",
            wav_generation_ms,
            "ms",
        )

        print(
            "[TTS] Audio bytes:",
            len(pcm),
        )

        print(
            "[TTS] Audio duration:",
            audio_duration_ms,
            "ms",
        )

        print(
            "[TTS] Total processing:",
            processing_time_ms,
            "ms",
        )

        print(
            "[TTS] Real time factor:",
            real_time_factor,
        )

        print(
            "=============================="
        )

    # ======================================
    # RETURN EXISTING RESPONSE FORMAT
    # ======================================

    return {
        "text": text,

        "sampleRate": TTS_SAMPLE_RATE,

        "channels": TTS_CHANNELS,

        "bitsPerSample": (
            TTS_BITS_PER_SAMPLE
        ),

        "audioDurationMs": (
            audio_duration_ms
        ),

        "processingTimeMs": (
            processing_time_ms
        ),

        "pcm": pcm,

        "wav": wav,

        "metrics": metrics,
    }

# ==========================================
# SPLIT TEXT INTO SHORT PHRASES
# ==========================================

def split_text_into_phrases(
    text: str,
) -> list[str]:

    text = clean_text(text)

    if not TTS_PHRASE_SPLIT_ENABLED:
        return [text]

    max_characters = max(
        20,
        TTS_PHRASE_MAX_CHARACTERS,
    )

    sentences = re.split(
        r"(?<=[.!?;,])\s+",
        text,
    )

    phrases = []

    for sentence in sentences:

        sentence = sentence.strip()

        if not sentence:
            continue

        if len(sentence) <= max_characters:

            phrases.append(sentence)

            continue

        words = sentence.split()

        current_phrase = ""

        for word in words:

            candidate = (
                f"{current_phrase} {word}"
            ).strip()

            if (
                len(candidate) > max_characters
                and current_phrase
            ):

                phrases.append(
                    current_phrase
                )

                current_phrase = word

            else:

                current_phrase = candidate

        if current_phrase:

            phrases.append(
                current_phrase
            )

    return phrases

# ==========================================
# STREAMING PCM GENERATOR V7.3
# ==========================================

def generate_pcm_stream(
    text: str,
) -> Iterator[bytes]:

    if not TTS_ENABLED:

        raise RuntimeError(
            "TTS is disabled"
        )

    if not TTS_STREAMING_ENABLED:

        raise RuntimeError(
            "TTS streaming is disabled"
        )

    started_at = time.perf_counter()

    text = clean_text(text)

    phrases = split_text_into_phrases(
        text
    )

    model = load_tts_model()

    config = get_synthesis_config()

    total_bytes = 0

    total_packets = 0

    first_audio_ms = None

    synthesis_time_ms = 0.0

    resample_time_ms = 0.0

    completed = False

    silence_samples = int(
        TTS_SAMPLE_RATE
        * TTS_PHRASE_SILENCE_MS
        / 1000
    )

    silence_pcm = bytes(
        silence_samples * 2
    )

    if TTS_STREAMING_DEBUG:

        print()

        print(
            "========== TTS STREAM =========="
        )

        print("[STREAM] Text:", text)

        print(
            "[STREAM] Total phrases:",
            len(phrases),
        )

    try:

        for index, phrase in enumerate(
            phrases
        ):

            phrase_started_at = (
                time.perf_counter()
            )

            if TTS_STREAMING_DEBUG:

                print(
                    f"[STREAM] Phrase "
                    f"{index + 1}: {phrase}"
                )

            # Synthesize one phrase.
            # Release inference lock before
            # yielding network audio chunks.

            phrase_parts = []

            with inference_lock:

                generator = model.synthesize(
                    phrase,
                    syn_config=config,
                )

                while True:

                    synth_started_at = (
                        time.perf_counter()
                    )

                    try:

                        chunk = next(generator)

                    except StopIteration:

                        synthesis_time_ms += (
                            elapsed_ms(
                                synth_started_at
                            )
                        )

                        break

                    synthesis_time_ms += (
                        elapsed_ms(
                            synth_started_at
                        )
                    )

                    resample_started_at = (
                        time.perf_counter()
                    )

                    pcm = convert_chunk_to_pcm(
                        chunk
                    )

                    resample_time_ms += (
                        elapsed_ms(
                            resample_started_at
                        )
                    )

                    if pcm:

                        phrase_parts.append(
                            pcm
                        )

            phrase_pcm = b"".join(
                phrase_parts
            )

            if not phrase_pcm:

                raise RuntimeError(
                    "Piper produced empty audio"
                )

            phrase_processing_ms = elapsed_ms(
                phrase_started_at
            )

            if TTS_STREAMING_DEBUG:

                print(
                    "[STREAM] Phrase processing:",
                    phrase_processing_ms,
                    "ms",
                )

                print(
                    "[STREAM] Phrase bytes:",
                    len(phrase_pcm),
                )

            # ==================================
            # FIRST AUDIO
            # ==================================

            if first_audio_ms is None:

                first_audio_ms = elapsed_ms(
                    started_at
                )

                print(
                    "[STREAM] First audio:",
                    first_audio_ms,
                    "ms",
                )

            # ==================================
            # STREAM PCM CHUNKS
            # ==================================

            for offset in range(
                0,
                len(phrase_pcm),
                TTS_CHUNK_BYTES,
            ):

                packet = phrase_pcm[
                    offset:
                    offset + TTS_CHUNK_BYTES
                ]

                total_bytes += len(packet)

                total_packets += 1

                yield packet

            # ==================================
            # SHORT SILENCE BETWEEN PHRASES
            # ==================================

            if index < len(phrases) - 1:

                for offset in range(
                    0,
                    len(silence_pcm),
                    TTS_CHUNK_BYTES,
                ):

                    packet = silence_pcm[
                        offset:
                        offset + TTS_CHUNK_BYTES
                    ]

                    total_bytes += len(packet)

                    total_packets += 1

                    yield packet

        completed = True

    finally:

        total_time_ms = elapsed_ms(
            started_at
        )

        audio_duration_ms = (
            get_audio_duration_ms(
                total_bytes
            )
        )

        if TTS_STREAMING_DEBUG:

            print()

            print(
                "===== STREAM PERFORMANCE ====="
            )

            print(
                "[STREAM] Completed:",
                completed,
            )

            print(
                "[STREAM] First audio:",
                first_audio_ms,
                "ms",
            )

            print(
                "[STREAM] Synthesis:",
                round(
                    synthesis_time_ms,
                    2,
                ),
                "ms",
            )

            print(
                "[STREAM] Resampling:",
                round(
                    resample_time_ms,
                    2,
                ),
                "ms",
            )

            print(
                "[STREAM] Total time:",
                total_time_ms,
                "ms",
            )

            print(
                "[STREAM] Packets:",
                total_packets,
            )

            print(
                "[STREAM] Audio bytes:",
                total_bytes,
            )

            print(
                "[STREAM] Audio duration:",
                audio_duration_ms,
                "ms",
            )

            print(
                "=============================="
            )
            
# ==========================================
# 17. TTS HEALTH STATUS
# ==========================================

def get_tts_status():

    model_path = get_model_path()

    return {
        "success": True,

        "enabled": TTS_ENABLED,

        "modelLoaded": voice is not None,

        "modelExists": model_path.exists(),

        "modelPath": str(model_path),

        "sampleRate": TTS_SAMPLE_RATE,

        "channels": TTS_CHANNELS,

        "bitsPerSample": (
            TTS_BITS_PER_SAMPLE
        ),

        "volume": TTS_VOLUME,

        "lengthScale": (
            TTS_LENGTH_SCALE
        ),

        "modelLoadTimeMs": (
            model_load_time_ms
        ),

        "warmupTimeMs": (
            model_warmup_time_ms
        ),

        "chunkBytes": TTS_CHUNK_BYTES,

        "resampling": "scipy-polyphase",

        "ffmpegRequired": False,

        "streamingSupported": True,
    }


# ==========================================
# 18. STARTUP INITIALIZATION
# ==========================================

def initialize_tts():

    if not TTS_ENABLED:

        print("[TTS] Disabled")

        return

    if TTS_PRELOAD or TTS_WARMUP:

        load_tts_model()

    if TTS_WARMUP:

        warmup_tts()

    print(
        "[TTS] Engine ready"
    )