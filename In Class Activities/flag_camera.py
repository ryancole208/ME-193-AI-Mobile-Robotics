"""
Camera front-end for flag_predictor.py.

Show colors (a flag, paper strips, ...) to the webcam:
  1. The frame is split into a ROWS x COLS grid.
  2. Every pixel is classified as one of the 7 flag colors
     (red, orange, yellow, green, blue, white, black).
  3. Each grid cell is painted with the color that has the MOST pixels in it.
  4. The grid is read as stripes (columns left->right, or rows top->bottom),
     repeated neighbours are merged, and that color sequence goes to the model.
  5. The model predicts the next color(s); the right panel draws the predicted
     next flag image (seen stripes + predicted stripes).

Run (use the repo's my_env, which has OpenCV):
    python flag_camera.py                      # camera 0
    python flag_camera.py --camera icspring    # pick a camera by (part of) its name
    python flag_camera.py --image flag.png     # test on a still image
    python flag_camera.py --list-cameras

Keys:  1-4 region (EUROPE / AFRICA / ASIA / AMERICAS)
       v / h  read vertical stripes (columns) / horizontal stripes (rows)
       + / -  more / fewer grid cells       space  freeze      q / Esc  quit
"""
import argparse
import os
import platform
import sys

import cv2
import numpy as np

from flag_predictor import DEFAULT_MODEL_PATH, REGIONS, FlagModel, load_model

COLORS = ["red", "orange", "yellow", "green", "blue", "white", "black"]
BGR = {
    "red": (40, 40, 220), "orange": (0, 140, 255), "yellow": (0, 230, 255),
    "green": (60, 170, 40), "blue": (200, 90, 20), "white": (245, 245, 245),
    "black": (20, 20, 20), "END": (130, 130, 130),
}
PANEL_W, PANEL_H = 480, 360
CELL_PX = 16          # each grid cell is downsampled to about this many pixels per side


# --------------------------------------------------------------------------- pixels
def classify_pixels(bgr):
    """Return an array (same H x W) of color indices 0..6 into COLORS."""
    hsv = cv2.cvtColor(bgr, cv2.COLOR_BGR2HSV)
    h = hsv[..., 0].astype(np.int16)          # OpenCV hue: 0..179
    s = hsv[..., 1].astype(np.int16)
    v = hsv[..., 2].astype(np.int16)

    out = np.full(h.shape, COLORS.index("red"), dtype=np.int8)
    out[(h >= 8) & (h < 20)] = COLORS.index("orange")
    out[(h >= 20) & (h < 35)] = COLORS.index("yellow")
    out[(h >= 35) & (h < 85)] = COLORS.index("green")
    out[(h >= 85) & (h < 150)] = COLORS.index("blue")
    # (h < 8 or h >= 150 stays red)

    gray = s < 60                              # not colorful enough to have a hue
    out[gray & (v >= 120)] = COLORS.index("white")
    out[gray & (v < 120)] = COLORS.index("black")
    out[v < 50] = COLORS.index("black")        # too dark to trust any hue
    return out


def grid_counts(bgr, rows, cols):
    """Pixel counts per cell: array (rows, cols, 7)."""
    small = cv2.resize(bgr, (cols * CELL_PX, rows * CELL_PX), interpolation=cv2.INTER_AREA)
    labels = classify_pixels(small)
    cells = labels.reshape(rows, CELL_PX, cols, CELL_PX).transpose(0, 2, 1, 3)
    cells = cells.reshape(rows, cols, -1)
    onehot = np.eye(len(COLORS), dtype=np.float32)[cells]     # rows, cols, px, 7
    return onehot.sum(axis=2)


def stripes_from_grid(grid, vertical):
    """Majority color of each column (or row), with repeated neighbours merged."""
    lines = grid.T if vertical else grid
    seq = []
    for line in lines:
        c = int(np.bincount(line, minlength=len(COLORS)).argmax())
        if not seq or seq[-1] != c:
            seq.append(c)
    return [COLORS[c] for c in seq]


# --------------------------------------------------------------------------- drawing
def draw_camera(frame, rows, cols):
    img = cv2.resize(frame, (PANEL_W, PANEL_H))
    for r in range(1, rows):
        y = r * PANEL_H // rows
        cv2.line(img, (0, y), (PANEL_W, y), (255, 255, 255), 1)
    for c in range(1, cols):
        x = c * PANEL_W // cols
        cv2.line(img, (x, 0), (x, PANEL_H), (255, 255, 255), 1)
    return img


def draw_grid(grid):
    rows, cols = grid.shape
    img = np.zeros((PANEL_H, PANEL_W, 3), np.uint8)
    for r in range(rows):
        for c in range(cols):
            x0, x1 = c * PANEL_W // cols, (c + 1) * PANEL_W // cols
            y0, y1 = r * PANEL_H // rows, (r + 1) * PANEL_H // rows
            cv2.rectangle(img, (x0, y0), (x1 - 1, y1 - 1), BGR[COLORS[grid[r, c]]], -1)
            cv2.rectangle(img, (x0, y0), (x1 - 1, y1 - 1), (90, 90, 90), 1)
    return img


def draw_prediction(seen, full, probs, vocab, vertical):
    """Predicted next flag (top) + next-token probability bars (bottom)."""
    img = np.full((PANEL_H, PANEL_W, 3), 35, np.uint8)
    fx0, fy0, fw, fh = 20, 30, PANEL_W - 40, 130
    cv2.putText(img, "Predicted next flag", (fx0, 20), cv2.FONT_HERSHEY_SIMPLEX, 0.55,
                (230, 230, 230), 1, cv2.LINE_AA)
    n = max(len(full), 1)
    for i, color in enumerate(full):
        if vertical:
            a, b = fx0 + i * fw // n, fx0 + (i + 1) * fw // n
            p0, p1 = (a, fy0), (b - 1, fy0 + fh)
        else:
            a, b = fy0 + i * fh // n, fy0 + (i + 1) * fh // n
            p0, p1 = (fx0, a), (fx0 + fw, b - 1)
        cv2.rectangle(img, p0, p1, BGR[color], -1)
        if i >= len(seen):                      # mark the predicted stripes
            cv2.rectangle(img, p0, p1, (0, 255, 255), 2)
            cv2.putText(img, "NEW", (p0[0] + 4, p0[1] + 18), cv2.FONT_HERSHEY_SIMPLEX,
                        0.5, (0, 0, 0), 3, cv2.LINE_AA)
            cv2.putText(img, "NEW", (p0[0] + 4, p0[1] + 18), cv2.FONT_HERSHEY_SIMPLEX,
                        0.5, (0, 255, 255), 1, cv2.LINE_AA)
    cv2.rectangle(img, (fx0, fy0), (fx0 + fw, fy0 + fh), (200, 200, 200), 1)

    if probs is None:
        cv2.putText(img, "max length reached", (fx0, fy0 + fh + 30),
                    cv2.FONT_HERSHEY_SIMPLEX, 0.5, (200, 200, 200), 1, cv2.LINE_AA)
        return img
    top = np.argsort(probs)[::-1][:5]
    y = fy0 + fh + 30
    cv2.putText(img, "Next color:", (fx0, y - 8), cv2.FONT_HERSHEY_SIMPLEX, 0.5,
                (230, 230, 230), 1, cv2.LINE_AA)
    for i in top:
        y += 24
        w = int(probs[i] * (fw - 150))
        cv2.putText(img, f"{vocab[i]:>6s} {probs[i]:5.1%}", (fx0, y), cv2.FONT_HERSHEY_SIMPLEX,
                    0.5, (230, 230, 230), 1, cv2.LINE_AA)
        cv2.rectangle(img, (fx0 + 140, y - 14), (fx0 + 140 + max(w, 1), y), BGR[vocab[i]], -1)
    return img


def label(img, text):
    cv2.rectangle(img, (0, PANEL_H - 24), (PANEL_W, PANEL_H), (0, 0, 0), -1)
    cv2.putText(img, text, (6, PANEL_H - 7), cv2.FONT_HERSHEY_SIMPLEX, 0.5,
                (255, 255, 255), 1, cv2.LINE_AA)
    return img


# --------------------------------------------------------------------------- camera
def camera_names():
    """DirectShow camera names (Windows), reusing Midterm2_Safe's lookup if present."""
    here = os.path.dirname(os.path.abspath(__file__))
    sys.path.append(os.path.join(here, "..", "Midterm2_Safe"))
    try:
        from camera_names import list_camera_names
        return list_camera_names()
    except Exception:
        return []


def open_camera(spec):
    if spec.isdigit():
        index = int(spec)
    else:
        names = camera_names()
        matches = [i for i, n in enumerate(names) if spec.lower() in n.lower()]
        if not matches:
            sys.exit(f"No camera matching '{spec}'. Found: {names or 'none'}")
        index = matches[0]
    backend = cv2.CAP_DSHOW if platform.system() == "Windows" else cv2.CAP_ANY
    cap = cv2.VideoCapture(index, backend)
    if not cap.isOpened():
        sys.exit(f"Could not open camera {index}")
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, 640)
    cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 480)
    return cap


# --------------------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description="Webcam flag-color predictor.")
    ap.add_argument("--camera", default="0", help="camera index or part of its name")
    ap.add_argument("--image", help="use a still image instead of the camera")
    ap.add_argument("--model", default=DEFAULT_MODEL_PATH)
    ap.add_argument("--region", default="EUROPE", choices=REGIONS)
    ap.add_argument("--rows", type=int, default=6)
    ap.add_argument("--cols", type=int, default=8)
    ap.add_argument("--horizontal", action="store_true", help="read rows as stripes")
    ap.add_argument("--smooth", type=float, default=0.7,
                    help="0..1, how much each cell's pixel counts carry over between frames")
    ap.add_argument("--list-cameras", action="store_true")
    ap.add_argument("--save", help="with --image: write the window to this file and exit")
    args = ap.parse_args()

    if args.list_cameras:
        for i, n in enumerate(camera_names()):
            print(i, n)
        return

    model = FlagModel(load_model(args.model))
    region, vertical = args.region, not args.horizontal
    rows, cols = args.rows, args.cols
    cap = None if args.image else open_camera(args.camera)
    still = cv2.imread(args.image) if args.image else None
    if args.image and still is None:
        sys.exit(f"Could not read image {args.image}")

    counts, frozen, frame = None, False, None
    print(__doc__.split("Keys:")[1])
    while True:
        if not frozen:
            if cap is not None:
                ok, frame = cap.read()
                if not ok:
                    print("Camera read failed")
                    break
                frame = cv2.flip(frame, 1)       # mirror, so left/right feel natural
            else:
                frame = still.copy()
            new = grid_counts(frame, rows, cols)
            if counts is None or counts.shape != new.shape:
                counts = new
            else:
                counts = args.smooth * counts + (1 - args.smooth) * new
        grid = counts.argmax(axis=2)             # most pixels wins

        seen = stripes_from_grid(grid, vertical)[: model.max_len - 1]
        tokens = [region] + seen
        full = model.generate(tokens)[1:]
        probs = model.next_probs(tokens) if len(tokens) < model.max_len else None

        cam = label(draw_camera(frame, rows, cols),
                    f"camera  {rows}x{cols} grid  {'FROZEN' if frozen else ''}")
        grd = label(draw_grid(grid),
                    f"{region}: {' > '.join(seen)}")
        pred = label(draw_prediction(seen, full, probs, model.vocab, vertical),
                     f"next: {model.vocab[int(np.argmax(probs))] if probs is not None else '-'}"
                     f"   [{'vertical' if vertical else 'horizontal'} stripes]")
        view = np.hstack([cam, grd, pred])

        if args.save:
            cv2.imwrite(args.save, view)
            print(f"region={region} seen={seen} predicted flag={full}")
            return
        cv2.imshow("Flag predictor (1-4 region, v/h stripes, +/- grid, space freeze, q quit)", view)
        key = cv2.waitKey(1 if cap is not None else 30) & 0xFF
        if key in (ord("q"), 27):
            break
        if ord("1") <= key <= ord("4"):
            region = REGIONS[key - ord("1")]
        elif key == ord("v"):
            vertical = True
        elif key == ord("h"):
            vertical = False
        elif key == ord(" "):
            frozen = not frozen
        elif key in (ord("+"), ord("=")):
            rows, cols = min(rows + 1, 30), min(cols + 1, 40)
        elif key in (ord("-"), ord("_")) and rows > 1 and cols > 1:
            rows, cols = rows - 1, cols - 1

    if cap is not None:
        cap.release()
    cv2.destroyAllWindows()


if __name__ == "__main__":
    main()
