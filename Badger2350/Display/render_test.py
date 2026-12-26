"""Create the exact four-tone display raster and menu icon for test 01."""
from pathlib import Path
import struct
import zlib

APP = Path(__file__).resolve().parents[1] / "Firmware" / "esp32_display"
# A compact 5x7 bitmap alphabet; every display pixel is a discrete grey level.
FONT = {
    "A": (14,17,17,31,17,17,17), "B": (30,17,17,30,17,17,30),
    "D": (30,17,17,17,17,17,30), "E": (31,16,16,30,16,16,31),
    "G": (14,17,16,23,17,17,15), "I": (31,4,4,4,4,4,31),
    "K": (17,18,20,24,20,18,17), "L": (16,16,16,16,16,16,31),
    "M": (17,27,21,21,17,17,17), "N": (17,25,21,19,17,17,17),
    "O": (14,17,17,17,17,17,14), "P": (30,17,17,30,16,16,16),
    "R": (30,17,17,30,20,18,17), "S": (15,16,16,14,1,1,30),
    "T": (31,4,4,4,4,4,4), "U": (17,17,17,17,17,17,14),
    "V": (17,17,17,17,17,10,4), "W": (17,17,17,21,21,21,10),
    "Y": (17,17,10,4,4,4,4), "0": (14,17,19,21,25,17,14),
    "1": (4,12,4,4,4,4,14), "2": (14,17,1,2,4,8,31),
    "3": (30,1,1,14,1,1,30), "5": (31,16,16,30,1,1,30),
    " ": (0,0,0,0,0,0,0), ":": (0,4,4,0,4,4,0),
}

class Raster:
    def __init__(self, width, height, background=255):
        self.width, self.height = width, height
        self.pixels = bytearray([background] * (width * height))

    def rect(self, x, y, w, h, shade):
        assert 0 <= x <= x + w <= self.width and 0 <= y <= y + h <= self.height
        for row in range(y, y + h):
            at = row * self.width + x
            self.pixels[at:at+w] = bytes([shade]) * w

    def centered(self, message, y, scale=1, shade=0):
        x = (self.width - (len(message) * 6 - 1) * scale) // 2
        for char in message:
            for row, bits in enumerate(FONT[char]):
                for col in range(5):
                    if bits & (1 << (4 - col)):
                        self.rect(x + col * scale, y + row * scale, scale, scale, shade)
            x += 6 * scale

    def save(self, path):
        def chunk(name, data):
            return struct.pack(">I", len(data)) + name + data + struct.pack(">I", zlib.crc32(name + data))
        rows = []
        for y in range(self.height):
            row = self.pixels[y*self.width:(y+1)*self.width]
            rows.append(b"\0" + bytes(v for grey in row for v in (grey, grey, grey, 255)))
        header = struct.pack(">IIBBBBB", self.width, self.height, 8, 6, 0, 0, 0)
        path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(b"".join(rows))) + chunk(b"IEND", b""))


def main():
    screen = Raster(264, 176)
    screen.rect(0, 0, 264, 26, 0)
    screen.centered("BADGER 2350", 6, 2, 255)
    screen.centered("ESP32 DISPLAY", 42, 3)
    screen.centered("TEST 01", 78, 4)
    screen.centered("DISPLAY READY", 117, 2)
    for i, grey in enumerate((0, 85, 170, 255)):
        x = 56 + i * 38
        screen.rect(x, 145, 38, 17, 0)
        screen.rect(x+1, 146, 36, 15, grey)
    screen.save(APP / "screen.png")
    icon = Raster(24, 24)
    icon.rect(2, 4, 20, 15, 0)
    icon.rect(4, 6, 16, 11, 255)
    icon.rect(7, 11, 2, 4, 0)
    icon.rect(11, 9, 2, 6, 85)
    icon.rect(15, 7, 2, 8, 0)
    icon.rect(10, 19, 4, 2, 0)
    icon.rect(7, 21, 10, 1, 0)
    icon.save(APP / "icon.png")


if __name__ == "__main__":
    main()
