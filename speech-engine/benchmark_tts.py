import statistics

from pathlib import Path

from services.tts import (
    initialize_tts,
    generate_speech,
)


TEST_SENTENCES = [
    "Lima.",

    "Empat ditambah empat sama dengan delapan.",

    "Kamu menyebut angka-angka: 4, 4, 10, 3.",

    "Halo, nama saya Ruma. "
    "Saya adalah robot AI pribadi kamu.",
]

TOTAL_RUNS = 3


def benchmark():

    initialize_tts()

    output_directory = Path(
        "benchmark-output"
    )

    output_directory.mkdir(
        exist_ok=True
    )

    results = []

    for index, text in enumerate(
        TEST_SENTENCES,
        start=1,
    ):

        processing_times = []

        first_audio_times = []

        print()

        print(
            f"===== TEST {index} ====="
        )

        print(text)

        for run in range(TOTAL_RUNS):

            result = generate_speech(
                text
            )

            processing_times.append(
                result["processingTimeMs"]
            )

            first_audio_times.append(
                result["metrics"][
                    "firstAudioMs"
                ]
            )

            output_file = (
                output_directory
                / f"test-{index}.wav"
            )

            output_file.write_bytes(
                result["wav"]
            )

            print(
                f"Run {run + 1}: "
                f"{result['processingTimeMs']} ms"
            )

        results.append({
            "text": text,

            "characters": len(text),

            "averageMs": round(
                statistics.mean(
                    processing_times
                ),
                2,
            ),

            "firstAudioMs": round(
                statistics.mean(
                    first_audio_times
                ),
                2,
            ),

            "minimumMs": min(
                processing_times
            ),

            "maximumMs": max(
                processing_times
            ),
        })

    print()

    print(
        "========== BENCHMARK RESULT =========="
    )

    for result in results:

        print()

        print(
            "Text:",
            result["text"],
        )

        print(
            "Characters:",
            result["characters"],
        )

        print(
            "Average:",
            result["averageMs"],
            "ms",
        )

        print(
            "First audio:",
            result["firstAudioMs"],
            "ms",
        )

        print(
            "Minimum:",
            result["minimumMs"],
            "ms",
        )

        print(
            "Maximum:",
            result["maximumMs"],
            "ms",
        )


if __name__ == "__main__":

    benchmark()