/* H.264-over-RTSP server fed by the existing camera pipeline.
 *
 * Why not the esp-adf esp_rtsp_service stack: that stack owns the camera via
 * esp_video/V4L2, which would fight cam.c's direct CSI/ISP ownership and break
 * the UI, face tracking and motion detector. Instead we hook the raw RGB888
 * capture frames that cam.c already produces, encode them with the P4's
 * hardware H.264 block (espressif/esp_h264, fed in place as BGR888 - no colour
 * conversion), and stream them as RTP/H.264 (RFC 6184, single NAL + FU-A).
 *
 * Play it with e.g.:
 *   ffplay -rtsp_transport udp rtsp://<p4-ip>:554/live
 *   cv2.VideoCapture("rtsp://<p4-ip>:554/live")     # YOLO pipeline
 *
 * UDP and TCP-interleaved transport. One viewer at a time.
 */
#pragma once

/* Initialise the H.264 encoder, register the camera frame hook and start the
 * RTSP server task. Call once from app_main after cam_start(). */
void rtsp_stream_start(void);
