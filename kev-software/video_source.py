"""Video input for the YOLO pipeline: RTSP primary, PC camera fallback.

The P4 advertises an RTSP stream over mDNS as kevin.local. YOLO should consume
that stream by default, but keep monitoring if the robot is powered off or the
Wi-Fi link drops: on open/read failure the source switches to the PC camera,
and periodically retries the RTSP stream so it takes over again once the robot
is back.
"""

import os
import sys
import time

# The P4 advertises _rtsp._tcp on port 554 with path /live as kevin.local.
DEFAULT_RTSP_URL = os.environ.get("KEVIN_RTSP_URL", "rtsp://kevin.local:554/live")
DEFAULT_FALLBACK_CAMERA = int(os.environ.get("KEVIN_FALLBACK_CAMERA", "0"))
DEFAULT_RETRY_INTERVAL = float(os.environ.get("KEVIN_RTSP_RETRY", "10.0"))
DEFAULT_OPEN_TIMEOUT_MS = 2000
DEFAULT_READ_TIMEOUT_MS = 4000


class VideoSource:
    """Open an RTSP stream first, falling back to a local camera on failure."""

    def __init__(self, rtsp_url=DEFAULT_RTSP_URL,
                 fallback_camera=DEFAULT_FALLBACK_CAMERA,
                 retry_interval=DEFAULT_RETRY_INTERVAL,
                 open_timeout_ms=DEFAULT_OPEN_TIMEOUT_MS,
                 read_timeout_ms=DEFAULT_READ_TIMEOUT_MS,
                 log=None):
        self.rtsp_url = rtsp_url or None
        if fallback_camera is not None and int(fallback_camera) < 0:
            fallback_camera = None
        self.fallback_camera = (
            int(fallback_camera) if fallback_camera is not None else None
        )
        self.retry_interval = max(0.0, float(retry_interval))
        self.open_timeout_ms = int(open_timeout_ms)
        self.read_timeout_ms = int(read_timeout_ms)
        self._log = log if log is not None else self._default_log

        self._cap = None
        self._active = None
        self._next_rtsp_retry = 0.0
        self._next_camera_retry = 0.0
        self._rtsp_down_logged = False
        self._camera_down_logged = False
        self._last_error = None

    @staticmethod
    def _default_log(message):
        print(message, file=sys.stderr, flush=True)

    def _log_msg(self, message):
        if self._log is not None:
            self._log(message)

    @property
    def active(self):
        """Currently active source: ``"rtsp"``, ``"camera"``, or ``None``."""
        return self._active

    @property
    def configured(self):
        return self.rtsp_url is not None or self.fallback_camera is not None

    @property
    def last_error(self):
        return self._last_error

    @staticmethod
    def _release_cap(cap):
        if cap is None:
            return
        try:
            cap.release()
        except Exception:
            pass

    def _open_rtsp(self):
        import cv2

        params = [
            cv2.CAP_PROP_OPEN_TIMEOUT_MSEC, self.open_timeout_ms,
            cv2.CAP_PROP_READ_TIMEOUT_MSEC, self.read_timeout_ms,
        ]
        try:
            cap = cv2.VideoCapture(self.rtsp_url, cv2.CAP_FFMPEG, params)
        except TypeError:
            # Older OpenCV builds do not accept the params argument.
            cap = cv2.VideoCapture(self.rtsp_url, cv2.CAP_FFMPEG)
        if cap is not None and cap.isOpened():
            return cap
        if cap is not None:
            self._release_cap(cap)
        self._last_error = f"cannot open RTSP {self.rtsp_url}"
        return None

    def _open_camera(self):
        import cv2

        cap = cv2.VideoCapture(self.fallback_camera)
        if cap is not None and cap.isOpened():
            return cap
        if cap is not None:
            self._release_cap(cap)
        self._last_error = f"cannot open camera {self.fallback_camera}"
        return None

    def _use_rtsp(self, cap, recovered=False):
        old, self._cap = self._cap, cap
        if old is not None and old is not cap:
            self._release_cap(old)
        self._active = "rtsp"
        self._next_rtsp_retry = 0.0
        self._rtsp_down_logged = False
        if recovered:
            self._log_msg(
                f"video: RTSP {self.rtsp_url} recovered; leaving PC camera"
            )
        else:
            self._log_msg(f"video: using RTSP {self.rtsp_url}")

    def _use_camera(self, cap):
        old, self._cap = self._cap, cap
        if old is not None and old is not cap:
            self._release_cap(old)
        self._active = "camera"
        self._next_camera_retry = 0.0
        self._camera_down_logged = False
        self._log_msg(f"video: using PC camera {self.fallback_camera}")

    def open(self):
        """Try to open the best available source; returns True if one opened."""
        self._next_rtsp_retry = 0.0
        self._next_camera_retry = 0.0
        return self._ensure_capture() is not None

    def _ensure_capture(self):
        if self._cap is not None:
            return self._cap

        now = time.monotonic()
        if self.rtsp_url is not None and now >= self._next_rtsp_retry:
            cap = self._open_rtsp()
            if cap is not None:
                self._use_rtsp(cap)
                return cap
            self._next_rtsp_retry = now + self.retry_interval
            if not self._rtsp_down_logged:
                suffix = ("; trying PC camera"
                          if self.fallback_camera is not None else "")
                self._log_msg(
                    f"video: RTSP {self.rtsp_url} unavailable{suffix}"
                )
                self._rtsp_down_logged = True

        if (self.fallback_camera is not None
                and now >= self._next_camera_retry):
            cap = self._open_camera()
            if cap is not None:
                self._use_camera(cap)
                return cap
            self._next_camera_retry = now + self.retry_interval
            if not self._camera_down_logged:
                self._log_msg(
                    f"video: PC camera {self.fallback_camera} unavailable"
                )
                self._camera_down_logged = True

        return None

    def _recover_rtsp(self):
        """While on the PC camera, quietly retry the RTSP stream."""
        now = time.monotonic()
        if self.rtsp_url is None or now < self._next_rtsp_retry:
            return
        cap = self._open_rtsp()
        if cap is not None:
            self._use_rtsp(cap, recovered=True)
        else:
            self._next_rtsp_retry = now + self.retry_interval

    def _drop_active(self, failed):
        now = time.monotonic()
        self._release_cap(self._cap)
        self._cap = None
        self._active = None
        if failed == "rtsp":
            self._next_rtsp_retry = now + self.retry_interval
            suffix = ("; falling back to PC camera"
                      if self.fallback_camera is not None else "")
            self._log_msg(f"video: RTSP {self.rtsp_url} stream lost{suffix}")
        elif failed == "camera":
            self._next_camera_retry = now + self.retry_interval
            self._log_msg(
                f"video: PC camera {self.fallback_camera} stream lost"
            )

    def read(self):
        """Return ``(ok, frame)``, failing over between RTSP and PC camera."""
        cap = self._ensure_capture()
        if cap is None:
            return False, None

        if self._active == "camera":
            self._recover_rtsp()
            cap = self._cap

        try:
            ok, frame = cap.read()
        except Exception as exc:
            self._last_error = f"read failed: {exc}"
            ok, frame = False, None

        if ok and frame is not None:
            return True, frame

        failed = self._active
        self._drop_active(failed)

        # Immediately try the other source so a dropped stream does not stall
        # YOLO for a whole detect interval.
        cap = self._ensure_capture()
        if cap is None:
            return False, None
        try:
            ok, frame = cap.read()
        except Exception as exc:
            self._last_error = f"read failed: {exc}"
            ok, frame = False, None
        if ok and frame is not None:
            return True, frame

        self._drop_active(self._active)
        return False, None

    def release(self):
        self._release_cap(self._cap)
        self._cap = None
        self._active = None
