"""MSP DisplayPort screen model (Betaflight HD OSD), pure Python, no I/O.

fcbridge forwards the FC's DisplayPort frames as UDP packets "OSD" + one or more MSP frames
('$M>' v1 or '$X>' v2, cmd 182). Subcommands (Betaflight displayport_msp.c):

    0 heartbeat   1 release   2 clear screen   3 write string: row, col, attr, bytes...
    4 draw screen (show what was written since the last draw)   5 options: font, resolution

Writes go to a back buffer; "draw" copies it to the front buffer, which is what gets rendered.
attr: bits 0-1 = font page (Betaflight uses it for severity: 0 normal, 1 info, 2 warning,
3 critical; with a font sheet the glyph index is page * 256 + code), bit 6 = blink.
"""

MSP_DISPLAYPORT = 182
DP_HEARTBEAT, DP_RELEASE, DP_CLEAR, DP_WRITE, DP_DRAW, DP_OPTIONS = range(6)
ATTR_PAGE_MASK = 0x03
ATTR_BLINK = 0x40
MAX_COLS, MAX_ROWS = 64, 32


def _crc8_dvb_s2(data, crc=0):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0xD5) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def iter_msp_frames(data):
    """Yield (cmd, payload) for every well-formed MSP frame in data (v1 and v2, any direction)."""
    i, n = 0, len(data)
    while i + 5 < n:
        if data[i] != 0x24 or data[i + 1] not in (0x4D, 0x58) or data[i + 2] not in (0x3E, 0x3C, 0x21):
            i += 1
            continue
        if data[i + 1] == 0x4D:                                   # '$M' v1
            size, cmd = data[i + 3], data[i + 4]
            end = i + 5 + size
            if end >= n:
                return
            ck = size ^ cmd
            for b in data[i + 5:end]:
                ck ^= b
            if ck == data[end]:
                yield cmd, bytes(data[i + 5:end])
                i = end + 1
            else:
                i += 1
        else:                                                     # '$X' v2
            if i + 8 > n:
                return
            cmd = data[i + 4] | data[i + 5] << 8
            size = data[i + 6] | data[i + 7] << 8
            end = i + 8 + size
            if end >= n:
                return
            if _crc8_dvb_s2(data[i + 3:end]) == data[end]:
                yield cmd, bytes(data[i + 8:end])
                i = end + 1
            else:
                i += 1


class Screen:
    def __init__(self, cols=53, rows=20):
        self.cols, self.rows = cols, rows
        self.back = {}          # (row, col) -> (code, attr)
        self.front = {}
        self.draws = 0
        self.frames = 0
        self.options = None     # (font, resolution) from the last options command
        self.released = False

    def feed_packet(self, pkt):
        """Feed one UDP packet from fcbridge ("OSD" + MSP frames). Returns frames applied."""
        data = pkt[3:] if pkt[:3] == b"OSD" else pkt
        k = 0
        for cmd, payload in iter_msp_frames(data):
            if cmd == MSP_DISPLAYPORT and payload:
                self.apply(payload)
                k += 1
        self.frames += k
        return k

    def apply(self, p):
        sub = p[0]
        if sub == DP_CLEAR:
            self.back = {}
        elif sub == DP_WRITE and len(p) >= 4:
            row, col, attr = p[1], p[2], p[3]
            text = p[4:]
            if row >= MAX_ROWS:
                return
            for k, code in enumerate(text):
                c = col + k
                if c >= MAX_COLS:
                    break
                self.back[(row, c)] = (code, attr)
            # grow the canvas if the FC uses a larger grid than assumed
            self.rows = max(self.rows, row + 1)
            self.cols = max(self.cols, min(MAX_COLS, col + len(text)))
        elif sub == DP_DRAW:
            self.front = dict(self.back)
            self.draws += 1
            self.released = False
        elif sub == DP_RELEASE:
            self.front = {}
            self.released = True
        elif sub == DP_OPTIONS and len(p) >= 3:
            self.options = (p[1], p[2])

    def text_rows(self):
        """Front buffer as rows of characters (for tests and a terminal view)."""
        out = []
        for r in range(self.rows):
            out.append("".join(chr(self.front[(r, c)][0]) if (r, c) in self.front and
                               0x20 <= self.front[(r, c)][0] < 0x7F else " " for c in range(self.cols)))
        return out


# Approximate glyphs for Betaflight font symbols when no font sheet is given (text mode).
# Codes follow Betaflight's osd symbols.h; anything unmapped and non-printable is drawn as '·'.
# Only characters a common monospace font (DejaVu Sans Mono) has; multi-letter ones are squeezed
# into one cell by the renderer.
SYMBOLS = {
    0x01: "▂",   # RSSI
    0x04: "T",   # throttle
    0x06: "V",   # volt
    0x07: "mAh",
    0x0C: "m",
    0x11: "⌂",   # home flag
    0x1E: "[",   # satellite left
    0x1F: "]",   # satellite right
    0x70: "»",   # speed
    0x7A: "°",   # temperature
    0x7B: "LQ",
    0x7F: "↕",   # altitude
    0x90: "▉", 0x91: "▇", 0x92: "▆", 0x93: "▅", 0x94: "▃", 0x95: "▂", 0x96: "▁",   # battery levels
    0x97: "▣",   # main battery
    0x9A: "A",
    0x9B: "◷",   # on time
    0x9C: "▶",   # fly time
    0x9D: "mph",
    0x9E: "kph",
}


def glyph_text(code):
    if 0x20 <= code < 0x7F:
        return chr(code)
    return SYMBOLS.get(code, "·")
