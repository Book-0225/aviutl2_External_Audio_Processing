import argparse
import re
from pathlib import Path


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--version", required=True)
    args = parser.parse_args()
    root = Path(__file__).resolve().parent.parent
    lines = (root / "CHANGELOG.md").read_text(encoding="utf-8-sig").splitlines()
    start_pattern = f"- **v{args.version}**"
    start = next((i for i, line in enumerate(lines) if line.strip() == start_pattern), -1)
    if start < 0:
        raise RuntimeError(f"Release notes for v{args.version} not found.")
    result = []
    for line in lines[start + 1:]:
        if re.match(r"^- \*\*v(.+?)\*\*$", line):
            break
        if line.startswith("  "):
            line = line[2:]
        result.append(line)
    print("\n".join(result))


if __name__ == "__main__":
    main()