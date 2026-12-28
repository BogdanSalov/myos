#!/usr/bin/env python3
from pathlib import Path
import struct
p = Path(__file__).with_name("pixel.bmp")
p.write_bytes(b"BM" + struct.pack("<IHHI", 58, 0, 0, 54)
              + struct.pack("<IiiHHIIiiII", 40, 1, 1, 1, 24, 0, 4, 0, 0, 0, 0)
              + bytes((0, 0, 255, 0)))
