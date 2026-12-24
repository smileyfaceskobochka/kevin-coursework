"""Entry point.

    python main.py                       # GUI
    python main.py --mode medium         # headless, text status
    python main.py --mode chill --camera -1
    python main.py --mode harsh --binary # raw 4-byte packets on stdout

By default vision uses the P4 RTSP stream at rtsp://kevin.local:554/live and
falls back to the PC camera (index 0) if the connection drops or is
unavailable. Use --rtsp URL to point at another stream (or '' to disable it),
and --camera N to choose the fallback PC camera (-1 disables video).

Headless prints one line per change:

    mode=medium phone=0.82 type=unproductive 0.69 found=1 result=SOUND+MOVEMENT

The modes are harshness settings passed only to the KEV classifier as extra
guidance: ``chill`` lets borderline remarks slide, ``medium`` is regular, and
``harsh`` is more punishing than usual.  Detection of the phone or
unproductive speech fires both signals (sound + movement) unless the channel
is muted in the WebSocket slave telemetry: received ``volume == 0`` mutes
sound, received ``movement == 0`` mutes movement.  If both are muted, no
signals fire.

The monitor is also usable as a library. It owns the model classes and exposes
a 4-byte robot control packet plus a debug snapshot with all probabilities:

    from main import FocusMonitor

    monitor = FocusMonitor(mode="medium")
    monitor.start()
    monitor.receive(volume=180, mode=1, movement=1)
    packet = monitor.to_bytes()
    state = monitor.control()  # RobotState: sent + received values
    print(monitor.debug())     # probabilities + received inputs
    monitor.stop()

``volume`` is an external 0..255 value (default 255) and mutes sound when 0.
``mode`` accepts 0/1/2 or a mode name. ``movement`` is the echoed movement
state received from the robot (0 mutes movement, 1 enables it).

``RobotState`` contains the shared ``volume``, ``mode`` and ``movement``,
plus the sent ``action``.

Packets:

    to_bytes()    volume, movement, action, mode   (4 bytes, "<BBBB")
    from_bytes()  volume, movement, mode           (3 bytes, "<BBB")
"""

import argparse
import struct
import sys
import threading
from dataclasses import dataclass

from video_source import (
    DEFAULT_FALLBACK_CAMERA,
    DEFAULT_RTSP_URL,
    VideoSource,
)

MODES = ("chill", "medium", "harsh")
MODE_IDS = {name: value for value, name in enumerate(MODES)}

#: What the computer sends: volume, movement, action, mode.
SEND_PACKET = struct.Struct("<BBBB")

#: What the computer receives: volume, movement, mode.
RECV_PACKET = struct.Struct("<BBB")


def result_for(found, sound_muted=False, movement_muted=False):
    """Signals to fire when a distraction is detected.

    The mode is not used here: both signals fire regardless of mode unless
    the corresponding channel is muted by the external (WebSocket slave)
    state.  If both channels are muted, no signal fires.
    """
    if not found:
        return ()
    signals = []
    if not sound_muted:
        signals.append("sound")
    if not movement_muted:
        signals.append("movement")
    return tuple(signals)


def _mode_name(value):
    """Accept either a mode name or its external 0/1/2 id."""
    if isinstance(value, str):
        if value not in MODE_IDS:
            raise ValueError(f"unknown mode {value!r}; expected one of {MODES}")
        return value
    try:
        index = int(value)
    except (TypeError, ValueError):
        raise ValueError(f"invalid mode {value!r}") from None
    if not 0 <= index < len(MODES):
        raise ValueError(f"invalid mode id {value!r}; expected 0..{len(MODES) - 1}")
    return MODES[index]


def _volume_byte(value):
    """Clamp an external volume value to 0..255."""
    return max(0, min(255, int(round(float(value)))))


@dataclass(frozen=True)
class RobotState:
    """Everything exchanged with the external controller.

    ``volume``, ``movement`` and ``mode`` are mirrored in both directions;
    ``action`` is sent only.
    """

    volume: int = 255     # sent + received, 0..255
    mode: int = 1         # sent + received, 0 = chill, 1 = medium, 2 = harsh
    movement: int = 0     # sent + received, 0/1
    action: int = 0       # sent, 0/1

    def to_bytes(self):
        """Packet sent to the robot: volume, movement, action, mode."""
        return SEND_PACKET.pack(self.volume, self.movement, self.action, self.mode)

    @classmethod
    def from_bytes(cls, data):
        """Parse the packet received from the robot: volume, movement, mode."""
        if len(data) != RECV_PACKET.size:
            raise ValueError(
                f"expected {RECV_PACKET.size} bytes, got {len(data)}"
            )
        volume, movement, mode = RECV_PACKET.unpack(data)
        return cls(volume=volume, movement=movement, mode=mode)


# Kept as an alias for callers that used the old name.
ControlState = RobotState

# Distinguishes "no rtsp_url argument" (use the P4 default) from an explicit
# ``rtsp_url=None`` (disable RTSP).
_DEFAULT_RTSP = object()


class FocusMonitor:
    """Run the model stack and turn its output into a robot state/packet.

    ``on_change`` is called with ``(RobotState, debug_dict)`` whenever the
    packed bytes change. It runs on the audio/vision worker thread, so keep it
    short (for example, forward the bytes to a socket).
    """

    def __init__(self, mode="medium", camera=DEFAULT_FALLBACK_CAMERA,
                 detect_interval=5.0, on_change=None,
                 rtsp_url=_DEFAULT_RTSP):
        self._mode = _mode_name(mode)
        self._volume = 255              # external volume; full until received
        self.camera = camera
        # Omitted rtsp_url uses the P4 stream; pass None or "" to disable it.
        # A negative camera index preserves the old "--camera -1" behaviour of
        # disabling video monitoring entirely.
        if camera < 0:
            self.rtsp_url = None
        elif rtsp_url is _DEFAULT_RTSP:
            self.rtsp_url = DEFAULT_RTSP_URL
        else:
            self.rtsp_url = rtsp_url or None
        self.detect_interval = detect_interval
        self.on_change = on_change

        self._lock = threading.Lock()
        self._stop = threading.Event()
        self._running = False
        self._vision_thread = None

        self._video = None
        self._detector = None
        self._audio = None
        self._kev = None
        self._movement_in = 0           # movement echo received from the robot

        self._phone = None          # yolo cell-phone confidence
        self._label = None          # kev's last label
        self._label_conf = 0.0      # probability of that label
        self._unproductive = 0.0    # P(unproductive); label=="unproductive" means found
        self._probabilities = {}    # full kev probability map
        self._last_packet = None

    # ------------------------------------------------------------------ model
    def start(self):
        """Load the models, open the camera, and start the workers."""
        if self._running:
            return self

        from models import AudioPipeline, Detector, KevClassifier
        from PyQt6.QtCore import Qt

        if self.camera >= 0 or self.rtsp_url is not None:
            self._video = VideoSource(
                rtsp_url=self.rtsp_url,
                fallback_camera=self.camera,
            )
            self._detector = Detector()
            self._video.open()

        self._audio = AudioPipeline()
        self._kev = KevClassifier()
        # No Qt event loop in headless mode: deliver directly from the audio thread.
        self._audio.text_ready.connect(self._on_text,
                                       Qt.ConnectionType.DirectConnection)

        self._running = True
        self._stop.clear()
        self._audio.start()
        self._vision_thread = threading.Thread(
            target=self._vision_loop, name="focus-vision", daemon=True
        )
        self._vision_thread.start()
        self._publish()             # emit the initial all-zero packet
        return self

    def stop(self):
        """Stop workers, release the camera, and retire the kev subprocess."""
        if not self._running:
            return
        self._running = False
        self._stop.set()

        audio, kev = self._audio, self._kev
        if audio is not None:
            audio.stop()
        if kev is not None:
            kev.stop()

        thread = self._vision_thread
        if thread is not None and thread is not threading.current_thread():
            thread.join(timeout=2.0)
        self._vision_thread = None

        video, self._video = self._video, None
        if video is not None:
            video.release()
        self._detector = self._audio = self._kev = None

    def run_forever(self):
        """Start the monitor and block until Ctrl+C or :meth:`stop`."""
        self.start()
        try:
            while self._running:
                self._stop.wait(0.5)
        except KeyboardInterrupt:
            pass
        finally:
            self.stop()

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc_info):
        self.stop()

    # ---------------------------------------------------------- external input
    @property
    def volume(self):
        """External volume, 0..255."""
        return self._volume

    @volume.setter
    def volume(self, value):
        self._set_volume(value)
        self._publish()

    @property
    def mode(self):
        """Current mode; accepts a name or the external 0/1/2 id."""
        return self._mode

    @mode.setter
    def mode(self, value):
        self._set_mode(value)
        self._publish()

    @property
    def movement_in(self):
        """Last movement mute/echo value received from the robot (0/1)."""
        return self._movement_in

    def receive(self, volume=None, mode=None, movement=None):
        """Apply values received from the external controller.

        ``volume`` is 0..255 (0 mutes sound), ``mode`` is 0/1/2 or a mode
        name, and ``movement`` is 0/1 (0 mutes movement). Any argument
        left as None is unchanged.
        """
        if volume is not None:
            self._set_volume(volume)
        if mode is not None:
            self._set_mode(mode)
        if movement is not None:
            self._set_movement(movement)
        self._publish()

    def receive_bytes(self, data):
        """Parse an incoming 3-byte packet and apply its values."""
        state = RobotState.from_bytes(data)
        self.receive(volume=state.volume, mode=state.mode,
                     movement=state.movement)
        return state

    def _set_volume(self, value):
        self._volume = _volume_byte(value)

    def _set_mode(self, value):
        self._mode = _mode_name(value)

    def _set_movement(self, value):
        self._movement_in = 1 if value else 0

    # ----------------------------------------------------------------- output
    def control(self):
        """Return the current received + sent state."""
        with self._lock:
            return self._control_locked()

    @property
    def state(self):
        return self.control()

    @property
    def video_source(self):
        """Active video input: ``"rtsp"``, ``"camera"``, or ``None``."""
        video = self._video
        return video.active if video is not None else None

    def to_bytes(self):
        """Return the current robot packet as four bytes."""
        return self.control().to_bytes()

    def debug(self):
        """Return model probabilities and the values they produced.

        This is deliberately separate from the binary packet: the probabilities
        stay in logs/diagnostics, while the robot only receives the 8-bit values.
        """
        with self._lock:
            return self._debug_locked()

    # ---------------------------------------------------------------- workers
    def _vision_loop(self):
        while not self._stop.is_set():
            video = self._video
            if video is None:
                self._stop.wait(1.0)
                continue

            ok, frame = video.read()
            phone = None
            if ok and self._detector is not None:
                self._detector.detect(frame)
                phone = self._detector.get_phone_confidence()
            with self._lock:
                self._phone = phone
            self._publish()
            delay = self.detect_interval if ok else min(self.detect_interval, 1.0)
            if delay > 0:
                self._stop.wait(delay)

    def _on_text(self, language, source, en):
        # Audio thread: ask kev right here, so no extra worker/queue is needed.
        kev = self._kev
        if kev is None:
            return
        reply = kev.ask(en, mode=self._mode)
        probs = reply.get("probabilities") or {}
        kind = reply.get("label") or None
        with self._lock:
            self._label = kind
            self._label_conf = float(
                probs.get(kind, reply.get("confidence") or 0.0)
            )
            self._unproductive = float(probs.get("unproductive") or 0.0)
            self._probabilities = {
                str(key): float(value) for key, value in probs.items()
            }
        self._publish()

    # ------------------------------------------------------------------ state
    def _found_locked(self):
        """True when the phone detector or the classifier found something."""
        return self._phone is not None or self._label == "unproductive"

    def _signals_locked(self, found):
        return result_for(
            found,
            sound_muted=self._volume == 0,
            movement_muted=self._movement_in == 0,
        )

    def _control_locked(self):
        found = self._found_locked()
        actions = self._signals_locked(found)

        # Binary for now: full-strength response for every unmuted channel.
        # Volume 0 mutes sound; received movement 0 mutes movement.
        volume = self._volume if "sound" in actions else 0
        movement = 1 if "movement" in actions else 0
        action = 1 if found else 0

        return RobotState(
            volume=volume,
            mode=MODE_IDS[self.mode],
            movement=movement,
            action=action,
        )

    def _debug_locked(self):
        found = self._found_locked()
        actions = self._signals_locked(found)
        return {
            "mode": self.mode,
            "mode_id": MODE_IDS[self.mode],
            "volume": self._volume,
            "movement": 1 if "movement" in actions else 0,
            "movement_in": self._movement_in,
            "sound_muted": self._volume == 0,
            "movement_muted": self._movement_in == 0,
            "action": 1 if found else 0,
            "phone": self._phone,
            "video_source": self.video_source,
            "label": self._label,
            "label_confidence": self._label_conf,
            "unproductive": self._unproductive,
            "probabilities": dict(self._probabilities),
            "found": found,
            "signals": list(actions),
        }

    def _publish(self):
        with self._lock:
            state = self._control_locked()
            packet = state.to_bytes()
            changed = packet != self._last_packet
            self._last_packet = packet
            if not changed:
                return
            info = self._debug_locked()

        if self.on_change is not None:
            self.on_change(state, info)


def run_headless(argv):
    p = argparse.ArgumentParser(description="Headless focus monitor")
    p.add_argument("--mode", choices=MODES, default="medium",
                   help="harshness passed to KEV: chill (lenient), "
                        "medium (regular), harsh (strict)")
    p.add_argument("--camera", type=int, default=DEFAULT_FALLBACK_CAMERA,
                   help="PC camera index used as fallback, or -1 to disable "
                        "phone detection")
    p.add_argument("--rtsp", default=None,
                   help="RTSP stream URL "
                        f"(default: {DEFAULT_RTSP_URL}; '' to disable)")
    p.add_argument("--detect-interval", type=float, default=5.0,
                   help="seconds between yolo runs (default: 5)")
    p.add_argument("--binary", action="store_true",
                   help="write raw 4-byte control packets to stdout")
    args = p.parse_args(argv)

    last_actions = ()

    def on_change(state, info):
        nonlocal last_actions
        if args.binary:
            sys.stdout.buffer.write(state.to_bytes())
            sys.stdout.buffer.flush()
            last_actions = tuple(info["signals"])
            return

        actions = tuple(info["signals"])
        fired = [a for a in actions if a not in last_actions]
        last_actions = actions

        phone = info["phone"]
        label = info["label"]
        line = (f"mode={args.mode} phone={phone:.2f} " if phone is not None
                else f"mode={args.mode} phone=- ")
        line += (f"type={label} {info['label_confidence']:.2f} "
                 if label else "type=- ")
        line += (f"found={int(info['found'])} "
                 f"result={'+'.join(actions).upper() if actions else 'NONE'} "
                 f"packet={state.to_bytes().hex(' ')}")
        print(line, flush=True)
        for action in fired:
            print(f"[signal] {action}", flush=True)

    if args.camera < 0:
        rtsp_url = None
    elif args.rtsp is None:
        rtsp_url = DEFAULT_RTSP_URL
    else:
        rtsp_url = args.rtsp or None

    monitor = FocusMonitor(args.mode, args.camera, args.detect_interval,
                           on_change=on_change, rtsp_url=rtsp_url)
    if rtsp_url is not None:
        where = f"rtsp={rtsp_url}"
        if args.camera >= 0:
            where += f" fallback=camera={args.camera}"
    elif args.camera >= 0:
        where = f"camera={args.camera}"
    else:
        where = "camera=off"
    print(f"mode={args.mode} {where}",
          file=sys.stderr if args.binary else sys.stdout, flush=True)
    monitor.run_forever()


def main():
    argv = sys.argv[1:]
    headless_flags = {
        "--headless", "--no-gui", "-h", "--help", "--binary",
        "--mode", "--camera", "--rtsp", "--detect-interval",
    }
    headless = any(
        a in headless_flags
        or a.startswith(("--mode=", "--camera=", "--rtsp=",
                         "--detect-interval="))
        for a in argv
    )
    if headless:
        return run_headless([a for a in argv if a not in ("--headless", "--no-gui")])

    from PyQt6.QtWidgets import QApplication
    from gui import Window
    from models import AudioPipeline, Detector, KevClassifier

    app = QApplication(sys.argv)
    w = Window(Detector(), AudioPipeline(), KevClassifier())
    w.resize(900, 800)
    w.show()
    return app.exec()


if __name__ == "__main__":
    sys.exit(main())
