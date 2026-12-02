import subprocess, sys
from PIL import Image

ROOT = r"E:\work\TLSR8250\AESL0213N-8250-V1.1"
GCC = r"D:\STM32Cube\MinGW\bin\gcc.exe"
SRCS = ["gfx.c", "lunar.c", "u8g2_font.c", "font_u8g2.c", "cjk14.c"]


def build(face):
    exe = rf"{ROOT}\tools\preview\pv{face}.exe"
    cmd = [GCC, "-O1", "-o", exe, f"-DFACE={face}",
           rf"-I{ROOT}\tools\preview", rf"-I{ROOT}\src\examples\09_face_big",
           rf"-I{ROOT}\src\examples\common", rf"{ROOT}\tools\preview\preview.c"]
    cmd += [rf"{ROOT}\src\examples\09_face_big\{s}" for s in SRCS]
    r = subprocess.run(cmd, capture_output=True, text=True)
    if r.returncode:
        print(r.stderr)
        sys.exit(1)
    return exe


def render(face, scale=3):
    exe = build(face)
    pbm = rf"{ROOT}\tools\preview\pv{face}.pbm"
    subprocess.run([exe, pbm], check=True, capture_output=True)
    bw = Image.open(pbm).convert("1")
    rd = Image.open(pbm + ".red.pbm").convert("1")
    W, H = bw.size
    out = Image.new("RGB", (W, H), (255, 255, 255))
    px = out.load()
    b, r = bw.load(), rd.load()
    for y in range(H):
        for x in range(W):
            if r[x, y] == 0:      # 红层位=1 -> PBM 黑 -> 0
                px[x, y] = (214, 40, 40)
            elif b[x, y] == 0:
                px[x, y] = (0, 0, 0)
    out = out.rotate(90, expand=True)
    out = out.resize((out.width * scale, out.height * scale), Image.NEAREST)
    png = rf"{ROOT}\tools\preview\pv{face}.png"
    out.save(png)
    print("->", png)


if __name__ == "__main__":
    for f in (int(a) for a in sys.argv[1:] or ["1", "5", "6", "7"]):
        render(f)
