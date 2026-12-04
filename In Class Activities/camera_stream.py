"""Open the USB camera and show its full, unzoomed view.  Press q or Esc to quit."""
import os
import sys
import time

import cv2

# Windows renumbers cameras (also when the USB camera drops out for a moment),
# so the camera is always looked up by its name, never by a fixed number.
sys.path.append(os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "Midterm2_Safe"))
from camera_names import list_camera_names  # noqa: E402

CAMERA_NAME = "icspring"


def open_camera():
    """Open the camera named CAMERA_NAME; return None if it isn't plugged in right now."""
    names = list_camera_names()
    matches = [i for i, n in enumerate(names) if CAMERA_NAME in n.lower()]
    if not matches:
        return None
    index = matches[0]
    print(f"Using camera {index}: {names[index]}")
    cap = cv2.VideoCapture(index, cv2.CAP_DSHOW)
    cap.set(cv2.CAP_PROP_FRAME_WIDTH, 1920)    # largest mode = widest view
    cap.set(cv2.CAP_PROP_FRAME_HEIGHT, 1080)
    cap.set(cv2.CAP_PROP_FOURCC, cv2.VideoWriter_fourcc(*"MJPG"))  # after size, or it runs slow
    return cap


cap = open_camera()
if cap is None:
    sys.exit(f"No camera named '{CAMERA_NAME}'. Found: {list_camera_names()}")

cv2.namedWindow("Camera", cv2.WINDOW_NORMAL | cv2.WINDOW_KEEPRATIO)  # whole frame scaled to fit
cv2.resizeWindow("Camera", 1280, 720)

misses = 0
while True:
    ok, frame = (cap.read() if cap is not None else (False, None))
    if ok:
        misses = 0
        cv2.imshow("Camera", frame)
    else:
        misses += 1                     # a dropped frame: skip it instead of quitting
        if misses % 30 == 0:            # ~1 s with no frames: reconnect to the same camera
            print("No frames from the camera, reconnecting...")
            if cap is not None:
                cap.release()
            cap = open_camera()
            if cap is None:
                print(f"'{CAMERA_NAME}' is not connected - check the USB cable.")
                time.sleep(0.5)

    key = cv2.waitKey(1) & 0xFF
    if key in (ord("q"), 27):
        print("Quit key pressed.")
        break
    if cv2.getWindowProperty("Camera", cv2.WND_PROP_VISIBLE) < 1:
        print("Window closed.")
        break

if cap is not None:
    cap.release()
cv2.destroyAllWindows()
