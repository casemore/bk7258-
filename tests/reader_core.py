import struct
import zlib
from dataclasses import dataclass
from pathlib import Path
import re

REPLACEMENT = "\ufffd"


def detect_encoding(data: bytes) -> str:
    """Detect text encoding from BOM. Returns 'utf-8', 'utf-16-le', or 'utf-16-be'."""
    if len(data) >= 2:
        if data[0] == 0xff and data[1] == 0xfe:
            return "utf-16-le"
        if data[0] == 0xfe and data[1] == 0xff:
            return "utf-16-be"
    if len(data) >= 3 and data[:3] == b"\xef\xbb\xbf":
        return "utf-8"
    return "utf-8"


def decode_text(data: bytes, encoding: str | None = None) -> str:
    """Decode raw bytes to a UTF-8 string, handling BOM and line endings."""
    if encoding is None:
        encoding = detect_encoding(data)

    if encoding == "utf-16-le":
        # Check for BOM
        if len(data) >= 2 and data[0] == 0xff and data[1] == 0xfe:
            data = data[2:]
        text = data.decode("utf-16-le", errors="replace")
    elif encoding == "utf-16-be":
        if len(data) >= 2 and data[0] == 0xfe and data[1] == 0xff:
            data = data[2:]
        text = data.decode("utf-16-be", errors="replace")
    else:
        # utf-8
        text = data.decode("utf-8", errors="replace")
        if text.startswith("\ufeff"):
            text = text[1:]

    return text.replace("\r\n", "\n").replace("\r", "\n")


def raw_utf16_size(text: str) -> int:
    """Return the raw UTF-16 byte count for a Unicode string, counting each
    surrogate pair as 2 code units (4 bytes) and each BMP char as 1 (2 bytes)."""
    size = 0
    for ch in text:
        cp = ord(ch)
        if cp >= 0x10000:
            size += 4  # surrogate pair
        else:
            size += 2  # single code unit
    return size


def is_chapter_title(line: str) -> bool:
    value = line.strip()
    if not value or len(value) > 40 or re.search(r"[。！？.!?]$", value):
        return False
    patterns = (
        r"^第[零〇一二三四五六七八九十百千万萬两兩0-9]+[章节節卷部篇回话話].*",
        r"^(序章|序言|前言|楔子|引子|后记|後記|尾声|尾聲|番外|终章|終章|终幕|終幕)(?:[：: ].*)?$",
        r"^chapter\s+[0-9ivxlcdm]+(?:\b.*)?$",
    )
    return any(re.match(p, value, re.IGNORECASE) for p in patterns)


@dataclass(frozen=True)
class GlyphMetric:
    codepoint: int
    advance: int


def paginate(text: str, width: int, line_height: int, height: int, metrics: dict[int, GlyphMetric],
             encoding: str = "utf-8"):
    pages = []
    chapters = []
    current = []
    current_height = 0
    offset = 0
    is_utf16 = encoding in ("utf-16-le", "utf-16-be")
    for raw_line in text.splitlines(keepends=True):
        line = raw_line.rstrip("\r\n").rstrip(" \t")
        if is_chapter_title(line):
            chapters.append((line, offset))
            if current:
                pages.append(current)
                current, current_height = [], 0
        words = line.expandtabs(4).split(" ") if line else [""]
        visual = ""
        for word_i, word in enumerate(words):
            token = word + (" " if word_i < len(words) - 1 else "")
            if visual and measure(visual + token, metrics) > width:
                current.append(visual.rstrip())
                current_height += line_height
                visual = token.lstrip()
                if current_height + line_height > height:
                    pages.append(current)
                    current, current_height = [], 0
            else:
                visual += token
        current.append(visual.rstrip())
        current_height += line_height
        if current_height + line_height > height:
            pages.append(current)
            current, current_height = [], 0
        # Track raw byte offset
        if is_utf16:
            offset += raw_utf16_size(raw_line)
        else:
            offset += len(raw_line.encode("utf-8"))
    if current or not pages:
        pages.append(current)
    return pages, chapters


def measure(text: str, metrics: dict[int, GlyphMetric]) -> int:
    return sum(metrics.get(ord(c), GlyphMetric(ord(c), 1)).advance for c in text)


def justify_gaps(text: str, width: int, metrics: dict[int, GlyphMetric]):
    chars = list(text)
    base = measure(text, metrics)
    gaps = len(chars) - 1
    if gaps <= 0 or base >= width:
        return [0] * max(gaps, 0)
    extra, remainder = divmod(width - base, gaps)
    return [extra + (1 if i < remainder else 0) for i in range(gaps)]


MAGIC = b"RIDX"
VERSION = 1
HEADER = struct.Struct("<4sHHQQII")


def write_index(path: Path, file_size: int, layout_hash: int, page_offsets: list[int]):
    body = struct.pack("<I", len(page_offsets)) + b"".join(struct.pack("<Q", x) for x in page_offsets)
    header = HEADER.pack(MAGIC, VERSION, 0, file_size, layout_hash, len(page_offsets), zlib.crc32(body))
    path.write_bytes(header + body)


def read_index(path: Path, file_size: int, layout_hash: int) -> list[int]:
    data = path.read_bytes()
    if len(data) < HEADER.size + 4:
        raise ValueError("index too short")
    magic, version, _flags, saved_size, saved_hash, count, crc = HEADER.unpack_from(data)
    body = data[HEADER.size:]
    if magic != MAGIC or version != VERSION or saved_size != file_size or saved_hash != layout_hash:
        raise ValueError("index metadata mismatch")
    if zlib.crc32(body) != crc:
        raise ValueError("index CRC mismatch")
    stored_count = struct.unpack_from("<I", body)[0]
    if stored_count != count or len(body) != 4 + count * 8:
        raise ValueError("index shape mismatch")
    return [struct.unpack_from("<Q", body, 4 + i * 8)[0] for i in range(count)]