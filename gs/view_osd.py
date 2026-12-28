#!/usr/bin/env python3
"""Video viewer with the flight controller's OSD drawn on the ground.

    gs/view_osd.py [h265|h264]                          # video from udp 5600 + OSD from udp 5632
    gs/view_osd.py --font osd_font.png --glyph 24x36    # draw with a Betaflight HD font sheet
    gs/view_osd.py --no-video                           # OSD only, on a black 1280x720 canvas
    gs/view_osd.py --test --snapshot osd.png            # test picture + OSD -> one PNG, then exit

OSD packets ("OSD" + MSP DisplayPort frames from fcbridge) come from gs/fc_telem.py, which
forwards them to 127.0.0.1:5632 by default (gs/wfb-gs.sh sends the FC downlink to fc_telem.py).

Text mode (default) draws printable characters and approximations of Betaflight's symbols with a
monospace font. With --font, glyphs are taken from a PNG sheet: glyph index = page * 256 + code,
laid out row by row, --font-cols glyphs per row (default 16; use 1 for a single-column strip).
Colours by font page in text mode: normal white, info cyan, warning yellow, critical red.

Needs GStreamer with Python bindings (gi) and pycairo.
"""
import argparse
import os
import socket
import sys
import threading
import time

import cairo
import gi

gi.require_version("Gst", "1.0")
from gi.repository import GLib, Gst  # noqa: E402

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from osd_model import ATTR_BLINK, ATTR_PAGE_MASK, Screen, glyph_text  # noqa: E402

PAGE_COLOURS = [(1.0, 1.0, 1.0), (0.4, 0.9, 1.0), (1.0, 0.85, 0.1), (1.0, 0.25, 0.2)]


class Osd:
    def __init__(self, a):
        self.a = a
        self.lock = threading.Lock()
        cols, rows = (int(x) for x in a.grid.split("x"))
        self.screen = Screen(cols, rows)
        self.last_rx = 0.0
        self.font = None
        if a.font:
            self.font = cairo.ImageSurface.create_from_png(a.font)
            self.gw, self.gh = (int(x) for x in a.glyph.split("x"))
            self.fcols = a.font_cols
        self.width = self.height = 0

    def receive(self, port):
        s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        s.bind(("0.0.0.0", port))
        while True:
            d = s.recv(4096)
            with self.lock:
                if self.screen.feed_packet(d):
                    self.last_rx = time.monotonic()

    def on_caps(self, overlay, caps):
        st = caps.get_structure(0)
        self.width, self.height = st.get_value("width"), st.get_value("height")

    def on_draw(self, overlay, cr, timestamp, duration):
        if not self.width:
            return
        with self.lock:
            cells = dict(self.screen.front)
            cols, rows = self.screen.cols, self.screen.rows
            stale = time.monotonic() - self.last_rx > 2.0
        cw, ch = self.width / cols, self.height / rows
        blink_off = not self.a.snapshot and int(time.monotonic() * 2) % 2 == 1
        if self.font is None:
            cr.select_font_face("monospace", cairo.FONT_SLANT_NORMAL, cairo.FONT_WEIGHT_BOLD)
            cr.set_font_size(ch * 0.8)
            cr.set_line_width(max(1.5, ch * 0.08))
        for (r, c), (code, attr) in cells.items():
            if attr & ATTR_BLINK and blink_off:
                continue
            x, y = c * cw, r * ch
            page = attr & ATTR_PAGE_MASK
            if self.font is not None:
                self._draw_glyph(cr, page * 256 + code, x, y, cw, ch)
            else:
                text = glyph_text(code)
                cr.save()
                if len(text) > 1:                                   # e.g. "mAh": squeeze into one cell
                    ext = cr.text_extents(text)
                    if ext.x_advance > cw:
                        cr.set_font_size(ch * 0.8 * cw / ext.x_advance)
                cr.move_to(x + cw * 0.05, y + ch * 0.8)
                cr.text_path(text)
                cr.restore()
                cr.set_source_rgba(0, 0, 0, 0.85)                   # outline for contrast
                cr.stroke_preserve()
                cr.set_source_rgb(*PAGE_COLOURS[page])
                cr.fill()
        if stale:
            cr.select_font_face("monospace", cairo.FONT_SLANT_NORMAL, cairo.FONT_WEIGHT_NORMAL)
            cr.set_font_size(max(12, self.height / 40))
            cr.move_to(8, self.height - 8)
            cr.set_source_rgba(1, 1, 1, 0.6)
            cr.show_text("no OSD (fc_telem.py running? FC_LINK on the board?)")

    def _draw_glyph(self, cr, idx, x, y, cw, ch):
        gx, gy = (idx % self.fcols) * self.gw, (idx // self.fcols) * self.gh
        if gy + self.gh > self.font.get_height():                   # sheet without that page:
            idx &= 0xFF                                             # fall back to page 0
            gx, gy = (idx % self.fcols) * self.gw, (idx // self.fcols) * self.gh
            if gy + self.gh > self.font.get_height():
                return
        cr.save()
        cr.rectangle(x, y, cw, ch)
        cr.clip()
        cr.translate(x, y)
        cr.scale(cw / self.gw, ch / self.gh)
        cr.set_source_surface(self.font, -gx, -gy)
        cr.paint()
        cr.restore()


def build_pipeline(a):
    if a.test:
        src = "videotestsrc pattern=smpte is-live=true ! video/x-raw,width=1280,height=720,framerate=30/1"
    elif a.no_video:
        src = "videotestsrc pattern=black is-live=true ! video/x-raw,width=1280,height=720,framerate=30/1"
    else:
        enc, depay, parse = {"h265": ("H265", "rtph265depay", "h265parse"),
                             "h264": ("H264", "rtph264depay", "h264parse")}[a.codec]
        dec = "nv%sdec" % a.codec
        if not Gst.ElementFactory.find(dec):
            dec = "avdec_%s" % a.codec
        src = ("udpsrc port=%d caps=\"application/x-rtp,media=video,clock-rate=90000,encoding-name=%s\" ! "
               "rtpjitterbuffer latency=%d ! %s ! %s ! %s" % (a.port, enc, a.latency, depay, parse, dec))
    if a.snapshot:
        sink = "videoconvert ! pngenc snapshot=true ! filesink location=\"%s\"" % a.snapshot
    else:
        sink = "videoconvert ! autovideosink sync=false"
    return "%s ! videoconvert ! cairooverlay name=osd ! %s" % (src, sink)


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("codec", nargs="?", default="h265", choices=["h265", "h264"])
    ap.add_argument("--port", type=int, default=5600, help="RTP video port")
    ap.add_argument("--latency", type=int, default=100, help="jitter buffer, ms (see gs/view.sh)")
    ap.add_argument("--osd-port", type=int, default=5632)
    ap.add_argument("--grid", default="53x20", help="initial OSD grid (grows if the FC writes outside)")
    ap.add_argument("--font", help="PNG font sheet (Betaflight HD glyphs)")
    ap.add_argument("--glyph", default="24x36", help="glyph size in the sheet, WxH")
    ap.add_argument("--font-cols", type=int, default=16, help="glyphs per row in the sheet")
    ap.add_argument("--no-video", action="store_true", help="OSD on a black canvas")
    ap.add_argument("--test", action="store_true", help="test picture instead of the video stream")
    ap.add_argument("--snapshot", help="write one composited frame to this PNG and exit")
    ap.add_argument("--wait", type=float, default=2.0, help="with --snapshot: seconds of OSD to collect first")
    a = ap.parse_args()

    Gst.init(None)
    osd = Osd(a)
    threading.Thread(target=osd.receive, args=(a.osd_port,), daemon=True).start()
    if a.snapshot:
        time.sleep(a.wait)
    pipe = Gst.parse_launch(build_pipeline(a))
    ov = pipe.get_by_name("osd")
    ov.connect("caps-changed", osd.on_caps)
    ov.connect("draw", osd.on_draw)
    loop = GLib.MainLoop()
    bus = pipe.get_bus()
    bus.add_signal_watch()

    def on_msg(bus, msg):
        if msg.type in (Gst.MessageType.EOS, Gst.MessageType.ERROR):
            if msg.type == Gst.MessageType.ERROR:
                print("gstreamer: %s" % msg.parse_error()[0].message, file=sys.stderr)
            loop.quit()

    bus.connect("message", on_msg)
    pipe.set_state(Gst.State.PLAYING)
    print("view_osd: %s, OSD udp :%d, %s" % ("test picture" if a.test else "no video" if a.no_video
                                             else "video udp :%d" % a.port, a.osd_port,
                                             "font %s" % a.font if a.font else "text mode"))
    try:
        loop.run()
    except KeyboardInterrupt:
        pass
    pipe.set_state(Gst.State.NULL)


if __name__ == "__main__":
    main()
