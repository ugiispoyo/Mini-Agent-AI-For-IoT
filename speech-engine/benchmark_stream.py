import json
import time

from urllib.request import (
    Request,
    urlopen,
)

from pathlib import Path


URL = (
    "http://127.0.0.1:5008"
    "/api/tts/stream"
)

TEST_SENTENCES = [
    "Lima.",

    "2 kali 4 adalah 8.",

    "14 kali 9 adalah 126. "
    "126 dikurang 4 adalah 122.",

    "Robotika adalah ilmu yang "
    "mempelajari pembuatan robot. "
    "Robot dapat membantu manusia "
    "melakukan berbagai pekerjaan.",
]


def benchmark(text, index):

    payload = json.dumps({
        "text": text,
    }).encode("utf-8")

    request = Request(

        URL,

        data=payload,

        headers={
            "Content-Type":
                "application/json",
        },

        method="POST",
    )

    started_at = time.perf_counter()

    first_audio_ms = None

    total_bytes = 0

    total_reads = 0

    output = bytearray()

    with urlopen(
        request,
        timeout=60,
    ) as response:

        header_time_ms = round(
            (
                time.perf_counter()
                - started_at
            ) * 1000,
            2,
        )

        while True:

            chunk = response.read1(
                640
            )

            if not chunk:
                break

            if first_audio_ms is None:

                first_audio_ms = round(
                    (
                        time.perf_counter()
                        - started_at
                    ) * 1000,
                    2,
                )

            total_bytes += len(chunk)

            total_reads += 1

            output.extend(chunk)

    total_time_ms = round(
        (
            time.perf_counter()
            - started_at
        ) * 1000,
        2,
    )

    audio_duration_ms = round(
        total_bytes / 32000 * 1000,
        2,
    )

    directory = Path(
        "benchmark-output"
    )

    directory.mkdir(
        exist_ok=True
    )

    output_file = (
        directory
        / f"stream-{index}.pcm"
    )

    output_file.write_bytes(
        output
    )

    print()

    print(
        "========== RESULT =========="
    )

    print("Text:", text)

    print(
        "HTTP headers:",
        header_time_ms,
        "ms",
    )

    print(
        "First audio:",
        first_audio_ms,
        "ms",
    )

    print(
        "Total processing:",
        total_time_ms,
        "ms",
    )

    print(
        "Read operations:",
        total_reads,
    )

    print(
        "Audio bytes:",
        total_bytes,
    )

    print(
        "Audio duration:",
        audio_duration_ms,
        "ms",
    )

    print(
        "Output:",
        output_file,
    )


if __name__ == "__main__":

    for index, text in enumerate(
        TEST_SENTENCES,
        start=1,
    ):

        benchmark(
            text,
            index,
        )