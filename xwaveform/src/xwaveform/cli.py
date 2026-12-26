from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path
from typing import NoReturn

from .compare import EXIT_CODES, compare, new_result
from .render import render_waveform


class CompareParser(argparse.ArgumentParser):
    def error(self, message: str) -> NoReturn:
        result = new_result()
        result.update(reason="usage", message=message)
        print(json.dumps(result))
        self.exit(EXIT_CODES["error"])


def main(argv: list[str] | None = None) -> int:
    if argv is None:
        argv = sys.argv[1:]
    parser_type = CompareParser if argv[:1] == ["compare"] else argparse.ArgumentParser
    parser = parser_type(prog="xwaveform")
    sub = parser.add_subparsers(dest="command", required=True)

    render = sub.add_parser("render", help="render xdebug list.export data to JPG")
    render.add_argument("--manifest", required=True)
    render.add_argument("--output", required=True)
    render.add_argument("--width", type=int, default=4096)
    render.add_argument("--height-per-signal", type=int, default=24)
    render.add_argument("--cursor-count", type=int, default=32)
    render.add_argument("--stats-file", default=None)
    render.add_argument("--quality", type=int, default=95)
    render.add_argument("--json", action="store_true")

    compare_cmd = sub.add_parser("compare", help="compare two already sampled TSV streams")
    compare_cmd.add_argument("--spec", required=True, type=Path, help="version 1 JSON comparison spec")

    args = parser.parse_args(argv)
    if args.command == "compare":
        result = compare(args.spec)
        print(json.dumps(result))
        return EXIT_CODES[result["status"]]
    if args.command == "render":
        try:
            result = render_waveform(
                manifest_path=args.manifest,
                output=args.output,
                width=args.width,
                height_per_signal=args.height_per_signal,
                cursor_count=args.cursor_count,
                stats_file=args.stats_file,
                quality=args.quality,
            )
        except Exception as exc:
            if args.json:
                print(json.dumps({
                    "ok": False,
                    "error": {
                        "code": "RENDER_ERROR",
                        "message": str(exc),
                    },
                }, sort_keys=True))
            else:
                print(f"error: {exc}", file=sys.stderr)
            return 1
        if args.json:
            print(json.dumps(result, sort_keys=True))
        else:
            print(f"image_file={result['image_file']}")
            print(f"stats_file={result['stats_file']}")
        return 0
    return 1


if __name__ == "__main__":
    sys.exit(main())
