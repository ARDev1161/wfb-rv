"""A fake Betaflight flight controller on a pty, for testing fcbridge without hardware.

mode "msp":  answers MSP_RC / MSP_STATUS / MSP_ATTITUDE / MSP_ANALOG / MSP_ALTITUDE / MSP_RAW_GPS,
             records MSP_SET_RAW_RC, pushes MSP DisplayPort frames (OSD) every 100 ms.
mode "crsf": records CRSF RC channel and link-statistics frames, answers every 5th RC frame
             with a telemetry frame (battery, attitude, flight mode) like a CRSF receiver link.

Standard library only. The FC's own receiver channels (mode A) are in .own_rc.
"""
import os
import struct
import threading
import time
import tty


def crc8_d5(data, crc=0):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = ((crc << 1) ^ 0xD5) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc


def msp_frame(cmd, payload=b"", direction=b">"):
    ck = len(payload) ^ cmd
    for b in payload:
        ck ^= b
    return b"$M" + direction + bytes([len(payload), cmd]) + payload + bytes([ck])


def crsf_frame(ftype, payload):
    body = bytes([ftype]) + payload
    return bytes([0xC8, len(body) + 1]) + body + bytes([crc8_d5(body)])


def ticks_to_us(t):
    return t * 1024 // 1639 + 881          # Betaflight's decode


class FakeFC:
    def __init__(self, mode):
        self.mode = mode
        self.master, slave = os.openpty()
        tty.setraw(slave)
        self.path = os.ttyname(slave)
        self._slave = slave                 # keep open so the pty stays alive
        self.own_rc = [1500] * 16           # mode A: the FC's own (ELRS) receiver
        self.own_rc[4] = 1900               # armed by the pilot
        self.lock = threading.Lock()
        self.set_raw_rc = []                # (time, channels) received via MSP_SET_RAW_RC
        self.crsf_rc = []                   # (time, channels) received via CRSF
        self.crsf_link_stats = 0
        self.requests = {}
        self.bad = 0
        self._stop = False
        self._buf = bytearray()
        self._th = threading.Thread(target=self._run, daemon=True)
        self._th.start()

    def stop(self):
        self._stop = True
        self._th.join(1)
        os.close(self.master)
        os.close(self._slave)

    def clear(self):
        with self.lock:
            self.set_raw_rc.clear()
            self.crsf_rc.clear()
            self.crsf_link_stats = 0

    # ---------------------------------------------------------------- io loop
    def _run(self):
        os.set_blocking(self.master, False)
        last_osd = 0.0
        while not self._stop:
            try:
                data = os.read(self.master, 4096)
            except BlockingIOError:
                data = b""
            except OSError:
                break
            if data:
                self._buf += data
                if self.mode == "msp":
                    self._parse_msp()
                else:
                    self._parse_crsf()
            if self.mode == "msp" and time.monotonic() - last_osd > 0.1:
                last_osd = time.monotonic()
                self._write(self._osd_screen())
            time.sleep(0.002)

    @staticmethod
    def _osd_screen():
        # DisplayPort, Betaflight-like HD layout (53x20): clear, writes, draw
        def w(row, col, attr, text):
            return msp_frame(182, bytes([3, row, col, attr]) + text)
        secs = int(time.monotonic()) % 3600
        return (msp_frame(182, bytes([2])) +
                w(1, 2, 0, b"BAT 16.8V") +                       # plain text (tests look for this)
                w(0, 1, 0, b"\x97 16.8\x06") +                   # main battery symbol, volts
                w(0, 44, 0, b"\x9c %02d:%02d" % (secs // 60, secs % 60)) +   # fly time
                w(18, 1, 0, b"\x01 99") +                         # RSSI
                w(18, 24, 0, b"ANGLE") +
                w(18, 44, 0, b"12.3\x9a") +                       # amps
                w(9, 26, 0, b"+") +                               # crosshair
                w(3, 20, 2 | 0x40, b"LOW BATTERY") +              # warning page, blinking
                w(19, 23, 3, b"FAILSAFE") +                       # critical page
                msp_frame(182, bytes([4])))

    def _write(self, b):
        try:
            os.write(self.master, b)
        except OSError:
            pass

    # ---------------------------------------------------------------- MSP
    def _parse_msp(self):
        buf = self._buf
        while True:
            i = buf.find(b"$M<")
            if i < 0:
                del buf[:max(0, len(buf) - 2)]
                return
            if len(buf) < i + 6:
                del buf[:i]
                return
            size, cmd = buf[i + 3], buf[i + 4]
            end = i + 5 + size + 1
            if len(buf) < end:
                del buf[:i]
                return
            payload = bytes(buf[i + 5:i + 5 + size])
            ck = size ^ cmd
            for b in payload:
                ck ^= b
            if ck != buf[end - 1]:
                self.bad += 1
            else:
                self._msp_request(cmd, payload)
            del buf[:end]

    def _msp_request(self, cmd, payload):
        self.requests[cmd] = self.requests.get(cmd, 0) + 1
        if cmd == 200:                                         # MSP_SET_RAW_RC
            ch = list(struct.unpack("<%dH" % (len(payload) // 2), payload))
            with self.lock:
                self.set_raw_rc.append((time.monotonic(), ch))
            self._write(msp_frame(200))
        elif cmd == 105:                                       # MSP_RC
            self._write(msp_frame(105, struct.pack("<16H", *self.own_rc)))
        elif cmd == 101:                                       # MSP_STATUS: armed
            self._write(msp_frame(101, struct.pack("<HHHIB", 125, 0, 0x23, 1, 0)))
        elif cmd == 108:                                       # MSP_ATTITUDE
            self._write(msp_frame(108, struct.pack("<hhh", -123, 456, 270)))
        elif cmd == 110:                                       # MSP_ANALOG
            self._write(msp_frame(110, struct.pack("<BHHhH", 168, 1234, 0, 1230, 1680)))
        elif cmd == 109:                                       # MSP_ALTITUDE: 12.34 m, 0.5 m/s
            self._write(msp_frame(109, struct.pack("<ih", 1234, 50)))
        elif cmd == 106:                                       # MSP_RAW_GPS
            self._write(msp_frame(106, struct.pack("<BBiiHHH", 2, 9, 500000000, 100000000, 100, 250, 900)))

    # ---------------------------------------------------------------- CRSF
    def _parse_crsf(self):
        buf = self._buf
        while len(buf) >= 4:
            if buf[0] != 0xC8:
                del buf[0]
                continue
            n = buf[1]
            if n < 2 or n > 62:
                del buf[0]
                continue
            if len(buf) < n + 2:
                return
            frame = bytes(buf[:n + 2])
            del buf[:n + 2]
            if crc8_d5(frame[2:-1]) != frame[-1]:
                self.bad += 1
                continue
            ftype, p = frame[2], frame[3:-1]
            if ftype == 0x16:
                bits = int.from_bytes(p, "little")
                ch = [ticks_to_us((bits >> (11 * i)) & 0x7FF) for i in range(16)]
                with self.lock:
                    self.crsf_rc.append((time.monotonic(), ch))
                    k = len(self.crsf_rc)
                if k % 5 == 0:
                    self._crsf_telemetry(k // 5)
            elif ftype == 0x14:
                with self.lock:
                    self.crsf_link_stats += 1

    def _crsf_telemetry(self, k):
        if k % 3 == 0:
            self._write(crsf_frame(0x08, struct.pack(">HH", 168, 123) + (1234).to_bytes(3, "big") + bytes([85])))
        elif k % 3 == 1:
            self._write(crsf_frame(0x1E, struct.pack(">hhh", 4000, -4000, 0)))
        else:
            self._write(crsf_frame(0x21, b"ANGLE\0"))


if __name__ == "__main__":
    # standalone: python3 fakefc.py msp|crsf [ai_switch_ch] -> prints the pty path, logs what it gets
    import sys
    fc = FakeFC(sys.argv[1] if len(sys.argv) > 1 else "msp")
    if len(sys.argv) > 2:
        fc.own_rc[int(sys.argv[2]) - 1] = 1800      # mode A: AI switch on at the "ELRS receiver"
    print(fc.path, flush=True)
    last = 0
    try:
        while True:
            time.sleep(1)
            with fc.lock:
                src = fc.set_raw_rc if fc.mode == "msp" else fc.crsf_rc
                n, ch = len(src), (src[-1][1][:8] if src else None)
            print("fakefc: %s frames %d (+%d/s) last %s" % (fc.mode, n, n - last, ch), flush=True)
            last = n
    except KeyboardInterrupt:
        fc.stop()
