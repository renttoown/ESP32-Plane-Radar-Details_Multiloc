from pathlib import Path
import re
import sys
from urllib.parse import parse_qs, urlparse

from PIL import Image, ImageOps
import requests

URLS_FILE = Path("urls.txt")
RAW_DIR = Path("downloaded_logos")
OUT_HEADER = Path("airline_logos_out.h")


def derive_code(url: str, index: int) -> str:
  """Best-effort 2-3 letter code from URL query/path, or fallback L01, L02..."""
  parsed = urlparse(url)
  qs = parse_qs(parsed.query)
  for key in ("icao", "iata", "code", "airline"):
    if key in qs and qs[key]:
      cleaned = re.sub(r"[^A-Za-z0-9]", "", qs[key][0]).upper()
      if 2 <= len(cleaned) <= 3:
        return cleaned

  stem = Path(parsed.path).stem
  # Look for a standalone 2-3 letter token in the filename
  tokens = re.findall(r"[A-Za-z]{2,3}", stem)
  for tok in tokens:
    up = tok.upper()
    if up not in {"PNG", "JPG", "JPEG", "WEBP", "SVG", "LOGO", "ICON", "IMG"}:
      return up

  return f"L{index + 1:02d}"


def image_to_50_bytes(img_path: Path) -> list[int] | None:
  """Convert an image into a 20x20 1-bit row-major MSB-first byte array (50 bytes)."""
  try:
    with Image.open(img_path) as im:
      rgba = im.convert("RGBA")
      # Composite onto black so dark/colored emblems stay visible on a dark UI
      bg = Image.new("RGBA", rgba.size, (0, 0, 0, 255))
      composited = Image.alpha_composite(bg, rgba).convert("L")
      boosted = ImageOps.autocontrast(composited, cutoff=2)
      small = boosted.resize((20, 20), Image.Resampling.LANCZOS)
  except Exception as exc:
    print(f"  [skip] Could not decode image {img_path.name}: {exc}")
    return None

  bits: list[int] = []
  for y in range(20):
    for x in range(20):
      # >= 110 preserves thin strokes at 20x20 resolution
      bits.append(1 if small.getpixel((x, y)) >= 110 else 0)

  packed: list[int] = []
  for i in range(0, 400, 8):
    byte_val = 0
    for b in range(8):
      byte_val = (byte_val << 1) | bits[i + b]
    packed.append(byte_val)
  return packed


def main() -> None:
  if not URLS_FILE.exists():
    print(f"Error: {URLS_FILE} not found in {Path.cwd()}")
    sys.exit(1)

  lines = [
      line.strip()
      for line in URLS_FILE.read_text(encoding="utf-8").splitlines()
      if line.strip() and not line.strip().startswith("#")
  ]
  if not lines:
    print("No URLs found in urls.txt.")
    sys.exit(1)

  RAW_DIR.mkdir(parents=True, exist_ok=True)
  session = requests.Session()
  session.headers.update({"User-Agent": "Mozilla/5.0"})

  entries: list[tuple[str, str, list[int]]] = []
  used_codes: dict[str, int] = {}

  for idx, url in enumerate(lines):
    base_code = derive_code(url, idx)
    count = used_codes.get(base_code, 0) + 1
    used_codes[base_code] = count
    code = base_code if count == 1 else f"{base_code[:2]}{count}"

    ext = Path(urlparse(url).path).suffix.lower()
    if ext not in {".png", ".jpg", ".jpeg", ".webp"}:
      ext = ".png"
    dest = RAW_DIR / f"{idx + 1:03d}_{code}{ext}"

    try:
      resp = session.get(url, timeout=15)
      resp.raise_for_status()
      dest.write_bytes(resp.content)
    except Exception as exc:
      print(f"  [fail] {url} -> {exc}")
      continue

    bytes50 = image_to_50_bytes(dest)
    if bytes50 is not None:
      entries.append((code, url, bytes50))
      print(f"  [ok]   {code} <- {dest.name}")

  cpp_lines = [
      "#pragma once",
      "#include <cstdint>",
      "",
      "// Auto-generated 20x20 1-bit airline logos (50 bytes each)",
      "constexpr AirlineLogo kAirlineLogos[] = {",
  ]

  for code, url, data in entries:
    hex_vals = [f"0x{b:02X}" for b in data]
    cpp_lines.append(f'    {{"{code}", {{  // {url}')
    for r in range(0, 50, 10):
      comma = "," if r < 40 else ""
      cpp_lines.append("        " + ", ".join(hex_vals[r : r + 10]) + comma)
    cpp_lines.append("    }},")

  cpp_lines.append("};")
  OUT_HEADER.write_text("\n".join(cpp_lines) + "\n", encoding="utf-8")
  print(
      f"\nDone! Converted {len(entries)}/{len(lines)} logos -> {OUT_HEADER}"
  )


if __name__ == "__main__":
  main()