#!/usr/bin/env python3
"""Software stand-in for an Espressif chip sitting in ROM download mode.

Listens on TCP and speaks the serial bootloader protocol (SLIP framed), so
both the real esptool and our flasher can talk to it:

    esptool --port socket://127.0.0.1:5555 --before no-reset --after no-reset \
            --no-stub write-flash 0x10000 app.bin

It is deliberately strict where real ROMs are strict and where our flasher
could plausibly get things wrong:

  * flash behaves like NOR: writes can only clear bits, so data written
    without a preceding FLASH_BEGIN erase comes out corrupted;
  * FLASH_BEGIN must have exactly the parameter count that chip's ROM takes
    (4 words on ESP32, 5 on later chips);
  * FLASH_DATA checks the XOR checksum, block size and sequence number;
  * SPI_FLASH_MD5 answers with 32 lowercase ASCII hex chars like the ROM does;
  * unknown commands get the ROM's "invalid message" (0x05) error.

Initial flash content is pseudo-random (not 0xFF) so missing erases show up.
"""

import argparse
import hashlib
import random
import socket
import struct
import sys

SLIP_END, SLIP_ESC, SLIP_ESC_END, SLIP_ESC_ESC = 0xC0, 0xDB, 0xDC, 0xDD

OP = {
    "FLASH_BEGIN": 0x02,
    "FLASH_DATA": 0x03,
    "FLASH_END": 0x04,
    "SYNC": 0x08,
    "WRITE_REG": 0x09,
    "READ_REG": 0x0A,
    "SPI_SET_PARAMS": 0x0B,
    "SPI_ATTACH": 0x0D,
    "CHANGE_BAUDRATE": 0x0F,
    "SPI_FLASH_MD5": 0x13,
    "GET_SECURITY_INFO": 0x14,
}
OPNAME = {v: k for k, v in OP.items()}

# name: (magic @0x40001000 or None, security-info chip id or None (None = cmd unsupported),
#        security info payload length, FLASH_BEGIN word count)
CHIPS = {
    "esp32": (0x00F01D83, None, 0, 4),
    "esp32s2": (0x000007C6, None, 12, 5),
    "esp32s3": (0x00000009, 9, 20, 5),
    "esp32c3": (0x1B31506F, 5, 20, 5),
    "esp32c6": (0x2CE0806F, 13, 20, 5),
}

# SPI flash controller (base, W0 offset) -- esptool drives it directly with
# register writes to read the flash JEDEC id.
SPI_CTRL = {
    "esp32": (0x3FF42000, 0x80),
    "esp32s2": (0x3F402000, 0x58),
    "esp32s3": (0x60002000, 0x58),
    "esp32c3": (0x60002000, 0x58),
    "esp32c6": (0x60003000, 0x58),
}
SPI_CMD_USR = 1 << 18
JEDEC_ID = {0x100000: 0x1440EF, 0x200000: 0x1540EF, 0x400000: 0x1640EF, 0x800000: 0x1740EF, 0x1000000: 0x1840EF}


def slip_encode(data: bytes) -> bytes:
    out = bytearray([SLIP_END])
    for b in data:
        if b == SLIP_END:
            out += bytes([SLIP_ESC, SLIP_ESC_END])
        elif b == SLIP_ESC:
            out += bytes([SLIP_ESC, SLIP_ESC_ESC])
        else:
            out.append(b)
    out.append(SLIP_END)
    return bytes(out)


class SlipReader:
    def __init__(self):
        self.buf = bytearray()
        self.in_pkt = False
        self.esc = False

    def feed(self, data: bytes):
        pkts = []
        for b in data:
            if not self.in_pkt:
                if b == SLIP_END:
                    self.in_pkt = True
                    self.buf = bytearray()
                continue
            if self.esc:
                self.esc = False
                if b == SLIP_ESC_END:
                    self.buf.append(SLIP_END)
                elif b == SLIP_ESC_ESC:
                    self.buf.append(SLIP_ESC)
                else:
                    raise ValueError("bad SLIP escape")
                continue
            if b == SLIP_ESC:
                self.esc = True
            elif b == SLIP_END:
                if self.buf:
                    pkts.append(bytes(self.buf))
                    self.in_pkt = False
                # empty: back-to-back END, stay in packet
            else:
                self.buf.append(b)
        return pkts


class Chip:
    def __init__(self, name, flash_size, seed=1, verbose=False):
        self.name = name
        self.magic, self.chip_id, self.secinfo_len, self.begin_words = CHIPS[name]
        rnd = random.Random(seed)
        self.flash = bytearray(rnd.getrandbits(8) for _ in range(flash_size))
        self.regs = {0x40001000: self.magic}
        self.spi_base, w0 = SPI_CTRL[name]
        self.regs[self.spi_base + w0] = JEDEC_ID.get(flash_size, 0x1640EF)
        self.session = None  # (offset, size, blocks, blocksize, next_seq)
        self.verbose = verbose
        self.attached = False
        self.log = []

    def note(self, msg):
        self.log.append(msg)
        if self.verbose:
            print("sim:", msg, file=sys.stderr)

    @staticmethod
    def resp(op, val=0, data=b"", status=0, error=0):
        body = data + bytes([status, error, 0, 0])
        return struct.pack("<BBHI", 1, op, len(body), val) + body

    def handle(self, pkt: bytes):
        if len(pkt) < 8 or pkt[0] != 0:
            return []
        _, op, size, chk = struct.unpack("<BBHI", pkt[:8])
        data = pkt[8:]
        if len(data) != size:
            self.note(f"length mismatch op {op:#x}: header {size}, got {len(data)}")
            return [self.resp(op, status=1, error=0x05)]
        name = OPNAME.get(op)
        h = getattr(self, "cmd_" + name.lower(), None) if name else None
        if h is None:
            self.note(f"unsupported op {op:#x}")
            # Real ROMs repeat the error; send it twice to exercise draining.
            r = self.resp(op, status=1, error=0x05)
            return [r, r]
        return h(op, data, chk)

    def cmd_sync(self, op, data, chk):
        if data != b"\x07\x07\x12\x20" + b"\x55" * 32:
            return [self.resp(op, status=1, error=0x05)]
        return [self.resp(op, val=0x20120707)] * 8

    def cmd_read_reg(self, op, data, chk):
        (addr,) = struct.unpack("<I", data[:4])
        return [self.resp(op, val=self.regs.get(addr, 0))]

    def cmd_write_reg(self, op, data, chk):
        addr, value, mask, _delay = struct.unpack("<IIII", data[:16])
        old = self.regs.get(addr, 0)
        self.regs[addr] = (old & ~mask) | (value & mask)
        if addr == self.spi_base and value & SPI_CMD_USR:
            self.regs[addr] = 0  # the SPI command "completes" instantly
        self.note(f"write_reg {addr:#010x} = {value:#x} mask {mask:#x}")
        return [self.resp(op)]

    def cmd_get_security_info(self, op, data, chk):
        if self.secinfo_len == 0:
            return [self.resp(op, status=1, error=0x05)]
        payload = struct.pack("<I", 0) + bytes(8)  # flags, crypt cnt, 7 key purposes
        if self.secinfo_len == 20:
            payload += struct.pack("<II", self.chip_id, 0)
        return [self.resp(op, data=payload)]

    def cmd_spi_attach(self, op, data, chk):
        if len(data) != 8:
            return [self.resp(op, status=1, error=0x05)]
        self.attached = True
        return [self.resp(op)]

    def cmd_spi_set_params(self, op, data, chk):
        if len(data) != 24:
            return [self.resp(op, status=1, error=0x05)]
        return [self.resp(op)]

    def cmd_change_baudrate(self, op, data, chk):
        baud, old = struct.unpack("<II", data[:8])
        self.note(f"baud -> {baud} (old arg {old})")
        return [self.resp(op)]

    def cmd_flash_begin(self, op, data, chk):
        if len(data) != 4 * self.begin_words:
            self.note(f"FLASH_BEGIN with {len(data)} bytes, ROM expects {4 * self.begin_words}")
            return [self.resp(op, status=1, error=0x05)]
        erase_size, blocks, blocksize, offset = struct.unpack("<IIII", data[:16])
        if erase_size:
            start = offset - offset % 0x1000
            end = offset + erase_size
            end += (-end) % 0x1000
            if end > len(self.flash):
                return [self.resp(op, status=1, error=0x06)]
            self.flash[start:end] = b"\xff" * (end - start)
        self.session = [offset, erase_size, blocks, blocksize, 0]
        self.note(f"flash_begin off {offset:#x} size {erase_size} blocks {blocks}x{blocksize}")
        return [self.resp(op)]

    def cmd_flash_data(self, op, data, chk):
        if self.session is None:
            return [self.resp(op, status=1, error=0x06)]
        dlen, seq, _, _ = struct.unpack("<IIII", data[:16])
        block = data[16:]
        offset, _size, blocks, blocksize, next_seq = self.session
        if dlen != len(block) or dlen != blocksize:
            self.note(f"block length {dlen}/{len(block)} != {blocksize}")
            return [self.resp(op, status=1, error=0x05)]
        cs = 0xEF
        for b in block:
            cs ^= b
        if cs != chk:
            self.note(f"bad checksum seq {seq}: {chk:#x} != {cs:#x}")
            return [self.resp(op, status=1, error=0x07)]
        if seq != next_seq or seq >= blocks:
            self.note(f"bad sequence {seq}, expected {next_seq}")
            return [self.resp(op, status=1, error=0x06)]
        addr = offset + seq * blocksize
        for i, b in enumerate(block):
            if addr + i < len(self.flash):
                self.flash[addr + i] &= b  # NOR: program can only clear bits
        self.session[4] += 1
        return [self.resp(op)]

    def cmd_flash_end(self, op, data, chk):
        (flag,) = struct.unpack("<I", data[:4])
        self.note(f"flash_end ({'run' if flag else 'reboot'})")
        self.session = None
        return [self.resp(op)]

    def cmd_spi_flash_md5(self, op, data, chk):
        addr, size, _, _ = struct.unpack("<IIII", data[:16])
        digest = hashlib.md5(bytes(self.flash[addr : addr + size])).hexdigest()  # ROM sends lowercase ASCII hex
        return [self.resp(op, data=digest.encode())]


def serve(args):
    srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    srv.bind(("127.0.0.1", args.port))
    srv.listen(1)
    print(f"listening on 127.0.0.1:{args.port} as {args.chip}", flush=True)
    chip = Chip(args.chip, args.flash_size, verbose=args.verbose)
    if args.load:
        with open(args.load, "rb") as f:
            img = f.read()
        chip.flash[: len(img)] = img
    sessions = 0
    while sessions < args.sessions:
        conn, _ = srv.accept()
        sessions += 1
        reader = SlipReader()
        with conn:
            while True:
                try:
                    d = conn.recv(4096)
                except ConnectionResetError:
                    break
                if not d:
                    break
                for pkt in reader.feed(d):
                    for r in chip.handle(pkt):
                        conn.sendall(slip_encode(r))
        if args.dump:
            with open(args.dump, "wb") as f:
                f.write(chip.flash)
    if args.log:
        with open(args.log, "w") as f:
            f.write("\n".join(chip.log) + "\n")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=5555)
    ap.add_argument("--chip", choices=sorted(CHIPS), default="esp32s3")
    ap.add_argument("--flash-size", type=int, default=4 * 1024 * 1024)
    ap.add_argument("--sessions", type=int, default=1, help="exit after this many client connections")
    ap.add_argument("--dump", help="write final flash contents here")
    ap.add_argument("--load", help="initial flash contents")
    ap.add_argument("--log", help="write the event log here")
    ap.add_argument("-v", "--verbose", action="store_true")
    serve(ap.parse_args())


if __name__ == "__main__":
    main()
