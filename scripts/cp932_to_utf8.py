import sys
from pathlib import Path

UTF8_BOM = b"\xef\xbb\xbf"

def main():
    if len(sys.argv) < 2:
        print("usage: cp932_to_utf8.py <directory>")
        return 1
    root = Path(sys.argv[1])
    if not root.is_dir():
        print(f"directory not found: {root}")
        return 1
    converted = 0
    for path in root.rglob("*.h"):
        data = path.read_bytes()
        if data.startswith(UTF8_BOM):
            continue
        text = data.decode("cp932")
        path.write_bytes(UTF8_BOM + text.encode("utf-8"))
        print(f"  {path}")
        converted += 1
    print(f"Converted {converted} file(s).")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except Exception as e:
        print(f"error: {e}", file=sys.stderr)
        sys.exit(1)