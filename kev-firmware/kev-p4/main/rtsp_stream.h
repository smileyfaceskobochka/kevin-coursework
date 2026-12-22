/* H.264 + L16-over-RTSP server fed by the existing camera/microphone pipeline.
 *
 * Why not the esp-adf esp_rtsp_service stack: that stack owns the camera via
 * esp_video/V4L2, which would fight cam.c's direct CSI/ISP ownership and break
 * the UI, face tracking and motion detector. Instead we hook the raw RGB888
 * capture frames that cam.c already produces, encode them with the P4's
 * hardware H.264 block (espressif/esp_h264, fed in place as BGR888 - no colour
 * conversion), and stream them as RTP/H.264 (RFC 6184, single NAL + FU-A).
 * The local microphone (mic.c) is streamed as a second, L16/16000 mono track.
 *
 * The H.264 encoder and its three 1.5 MB PSRAM output buffers are created
 * lazily when a client enters PLAY and released again on PAUSE, TEARDOWN,
 * disconnect, session timeout or send failure, so an idle board holds no
 * encoder memory.
 *
 * Play it with e.g.:
 *   ffplay -rtsp_transport udp rtsp://<p4-ip>:554/live
 *   cv2.VideoCapture("rtsp://<p4-ip>:554/live")     # YOLO pipeline
 *
 * UDP and TCP-interleaved transport for both tracks. One viewer at a time.
 */
#pragma once

#include <stdbool.h>

/* Register the camera frame hook and start the RTSP listener/tx tasks. Call
 * once from app_main after cam_start() and mic_start(). Does not touch the
 * encoder or allocate its PSRAM buffers. */
void rtsp_stream_start(void);

/* True while a client session is in PLAY and RTP streaming is active
 * (until PAUSE, TEARDOWN, disconnect, timeout or send failure). */
bool rtsp_stream_active(void);
