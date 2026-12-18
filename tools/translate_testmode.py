#!/usr/bin/env python3
"""Translate HOMURA's test/service menu into English.

The menu text is not stored as strings in game.exe: every line is a 24-pixel-high row painted
into the 32-bit TGA sheets in <game>/data/testmode (testtop, testinput, testsound, testSYSTEM,
testETC, testcomm). This tool repaints each Japanese row with English text (white on
transparent, the game colours it), fixes testSYSTEM.tr (a missing line ending that makes the game sometimes
fail with "file open error"), and keeps the originals in data/testmode/jp_original/.

    python tools/translate_testmode.py <game folder>            # translate
    python tools/translate_testmode.py <game folder> --restore  # put the Japanese back

Needs Pillow (pip install pillow) and a TrueType font (Arial is used if found; --font to change).
Only your own copy of the game is read or written; nothing from it is stored in this repository.
"""
import argparse, os, shutil, struct, sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROW = 24                      # every text line is a 24 px cell: row i = y 24*i .. 24*i+23

# sheet -> English text for each row (None = leave the row as it is: digits, brackets, "ON";
# "" = blank the row)
SHEETS = {
    "testtop": [
        "<<TEST MODE MENU>>", "SCREEN TEST", "SOUND SETTINGS", "SYSTEM SETTINGS",
        "GAME SETTINGS", "FACTORY SETTINGS", "RESET HIGH SCORES", "EXIT (RESET)",
        "SELECT : JOYSTICK Up or Down", "ACTION : BUTTON",
        "Check screen ratio and colors", "Check joystick and buttons",
        "Sound test, volume and balance", "Coin and credit settings", "Difficulty settings",
        "Reset all settings to default", "Reset high-score data", "Return to the game",
        "INPUT TEST"],
    "testinput": [
        None, None, "COIN 1 :", "COIN 2 :", "PLAYER 1", "PLAYER 2", "START :",
        "BUTTON 1 :", "BUTTON 2 :", "BUTTON 3 :", "JOYSTICK :", "U", "L", "R", "D", None,
        "RETURN : Press TEST or SERVICE", "<<INPUT TEST>>"],
    "testsound": [
        "<<SOUND SETTINGS>>", "SE", "CODE", "BGM", "SE VOLUME", "BGM VOLUME", "BALANCE",
        "BACK", "", "",   # rows 8-9: 大/小 labels at the ends of the volume bars, no room for English
         "L      Press BUTTON to play VOICE",
        "R      VOICE volume setting", "SELECT : JOYSTICK Up or Down",
        "CHANGE : JOYSTICK Right or Left", "Press BUTTON to play SE", "Press BUTTON to play BGM",
        "Set SE volume", "Set BGM volume", "Set left/right balance",
        "End of SOUND SETTINGS", "Save this setting?"],
    "testSYSTEM": [
        "<<SYSTEM SETTINGS>>", "OPERATION SETTINGS", "NORMAL PLAY", "FREE PLAY", "COIN",
        "CREDIT", "CONTINUE COST", "CONTINUE", "SAME AS PLAY COST", "ON", "OFF",
        "DEMO SOUND", "BACK", "Normal play / free play", "Coins needed per credit",
        "Credits given per set of coins", "Coins needed to continue", "Allow continue",
        "Sound effects during demo", "End of SYSTEM SETTINGS"],
    "testETC": [
        "<<GAME SETTINGS>>", "DIFFICULTY", "EASY", "HARD", "Set game difficulty",
        "End of GAME SETTINGS", "<<RESET HIGH SCORES>>", "Reset high-score data?",
        "Reset high scores and return", "Keep high scores and return",
        "<<FACTORY SETTINGS>>", "Reset all settings to default?",
        "Reset settings and return", "Keep settings and return", "LIVES",
        "Set number of lives", "EXTEND", "Set EXTEND"],
    "testcomm": [
        None, "Save this setting?", "Save and return", "Return without saving", "YES", "NO",
        None, "SELECT : JOYSTICK Right or Left", "ACTION : BUTTON",
        "SELECT : JOYSTICK Up or Down", "CHANGE VALUE : JOYSTICK Right or Left", None,
        "BACK"],
}

def read_tga(path):
    d = open(path, "rb").read()
    w, h = struct.unpack_from("<HH", d, 12)
    bpp, desc = d[16], d[17]
    if d[2] != 2 or bpp != 32:
        raise SystemExit(f"{path}: expected an uncompressed 32-bit TGA")
    n = w * h * 4
    px = np.frombuffer(d, np.uint8, n, 18).reshape(h, w, 4).copy()   # B G R A
    if not desc & 0x20:                                               # stored bottom-up
        px = px[::-1]
    return d, px, desc

def write_tga(path, d, px, desc):
    h, w = px.shape[:2]
    out = px if desc & 0x20 else px[::-1]
    open(path, "wb").write(d[:18] + out.tobytes() + d[18 + w * h * 4:])

def find_font(arg):
    for p in ([arg] if arg else []) + [r"C:\Windows\Fonts\arialbd.ttf", r"C:\Windows\Fonts\arial.ttf",
              "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", "/Library/Fonts/Arial Bold.ttf"]:
        if p and os.path.exists(p):
            return p
    raise SystemExit("no TrueType font found; pass --font <file.ttf>")

def render(text, width, fontfile):
    """white-on-transparent coverage mask, 24 px high, at most `width` wide.
    The game clips every row to the width of the Japanese text it replaces, so the English is
    shrunk to fit and, if that is not enough, squeezed horizontally."""
    for size in range(21, 13, -1):
        f = ImageFont.truetype(fontfile, size)
        l, t, r, b = f.getbbox(text)
        if r <= width:
            break
    tw = max(r, 1)
    im = Image.new("L", (tw, ROW), 0)
    ImageDraw.Draw(im).text((0, (ROW - (b - t)) // 2 - t), text, fill=255, font=f)
    if tw > width:
        im = im.resize((width, ROW), Image.LANCZOS)
    out = Image.new("L", (max(width, 1), ROW), 0)
    out.paste(im, (0, 0))
    return np.array(out)

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("game", help="folder containing game.exe and data/")
    ap.add_argument("--font")
    ap.add_argument("--restore", action="store_true")
    a = ap.parse_args()
    tm = os.path.join(a.game, "data", "testmode")
    bak = os.path.join(tm, "jp_original")
    if not os.path.isdir(tm):
        raise SystemExit(f"{tm} not found")
    if a.restore:
        for name in SHEETS:
            src = os.path.join(bak, name + ".tga")
            if os.path.exists(src):
                shutil.copyfile(src, os.path.join(tm, name + ".tga")); print("restored", name)
        return
    # testSYSTEM.tr is the only list file without a trailing CRLF; the game reads one byte past it
    # and sometimes tries to open "testSYSTEM.tgat" ("file open error" in SIOMan.cpp). Add the CRLF.
    for fn in os.listdir(tm):
        if fn.lower().endswith(".tr"):
            fp = os.path.join(tm, fn)
            data = open(fp, "rb").read()
            if not data.endswith(b"\r\n"):
                open(fp, "wb").write(data + b"\r\n"); print("fixed missing line ending in", fn)
    font = find_font(a.font)
    os.makedirs(bak, exist_ok=True)
    for name, rows in SHEETS.items():
        path = os.path.join(tm, name + ".tga")
        orig = os.path.join(bak, name + ".tga")
        if not os.path.exists(orig):
            shutil.copyfile(path, orig)            # always translate from the pristine original
        d, px, desc = read_tga(orig)
        h, w = px.shape[:2]
        for i, text in enumerate(rows):
            if text is None:
                continue
            y = i * ROW
            cols = np.nonzero(px[y + 4:y + 18, :, 3].sum(0))[0]  # width of the Japanese row (middle rows only: neighbours bleed into the edges)
            fit = int(cols.max()) + 1 if len(cols) else w
            mask = render(text, min(fit, w), font)
            px[y:y + ROW] = 255                    # white; alpha carries the glyph
            px[y:y + ROW, :, 3] = 0
            px[y:y + ROW, :mask.shape[1], 3] = mask
        write_tga(path, d, px, desc)
        print("translated", name, f"({sum(t is not None for t in rows)} rows)")

if __name__ == "__main__":
    main()
