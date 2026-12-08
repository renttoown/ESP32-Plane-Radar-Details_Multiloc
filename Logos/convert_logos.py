import glob
import os
from PIL import Image, ImageOps

LOGOS_DIR = os.path.join("downloaded_logos")


def png_to_50_bytes(path: str) -> list[int]:
  img = Image.open(path).convert("RGBA")
  # Composite transparent backgrounds onto black so colored marks stay bright
  bg = Image.new("RGBA", img.size, (0, 0, 0, 255))
  composited = Image.alpha_composite(bg, img).convert("L")
  # Auto-contrast boosts low-contrast emblems before shrinking to 20x20
  boosted = ImageOps.autocontrast(composited, cutoff=2)
  small = boosted.resize((20, 20), Image.Resampling.LANCZOS)

  bits = []
  for y in range(20):
    for x in range(20):
      # Threshold at 110 so thin strokes survive on a 20x20 1-bit mask
      bits.append(1 if small.getpixel((x, y)) >= 110 else 0)

  out = []
  for i in range(0, 400, 8):
    val = 0
    for b in range(8):
      val = (val << 1) | bits[i + b]
    out.append(val)
  return out


patterns = ("*.png", "*.webp", "*.jpg", "*.jpeg")
files = []
for pat in patterns:
  files.extend(glob.glob(os.path.join(LOGOS_DIR, pat)))
  files.extend(glob.glob(os.path.join(LOGOS_DIR, pat.upper())))
files = sorted(set(files))

print(f"// Found {len(files)} image(s) in {LOGOS_DIR}")
print("constexpr AirlineLogo kAirlineLogos[] = {")
for f in files:
  icao = os.path.splitext(os.path.basename(f))[0].upper()[:3]
  raw = png_to_50_bytes(f)
  hex_items = [f"0x{b:02X}" for b in raw]
  print(f'    {{"{icao}", {{  // {os.path.basename(f)}')
  for r in range(0, 50, 10):
    comma = "," if r < 40 else ""
    print("        " + ", ".join(hex_items[r : r + 10]) + comma)
  print("    }},")
print("};")