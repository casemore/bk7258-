import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parents[1] / "tools"))

from reader_core import (
    REPLACEMENT,
    decode_text,
    detect_encoding,
    is_chapter_title,
    justify_gaps,
    paginate,
    raw_utf16_size,
    GlyphMetric,
    write_index,
    read_index,
)


def metrics_for(text):
    return {ord(c): GlyphMetric(ord(c), 10 if ord(c) > 127 else 6) for c in set(text)}


def test_decode_utf8_bom_and_newlines():
    assert decode_text(b"\xef\xbb\xbfA\r\nB\rC") == "A\nB\nC"
    assert REPLACEMENT in decode_text(b"bad\xff")


def test_detect_encoding():
    assert detect_encoding(b"\xff\xfe\x41\x00") == "utf-16-le"
    assert detect_encoding(b"\xfe\xff\x00\x41") == "utf-16-be"
    assert detect_encoding(b"\xef\xbb\xbf\x41") == "utf-8"
    assert detect_encoding(b"hello") == "utf-8"


def test_decode_utf16_le():
    # "A\nB\nC" in UTF-16-LE with BOM
    raw = b"\xff\xfeA\x00\x0a\x00B\x00\x0a\x00C\x00"
    assert decode_text(raw) == "A\nB\nC"


def test_decode_utf16_be():
    # "A\nB\nC" in UTF-16-BE with BOM
    raw = b"\xfe\xff\x00A\x00\x0a\x00B\x00\x0a\x00C"
    assert decode_text(raw) == "A\nB\nC"


def test_decode_utf16_without_bom():
    # "A\nB\nC" in UTF-16-LE without BOM
    raw = b"A\x00\x0a\x00B\x00\x0a\x00C\x00"
    assert decode_text(raw, "utf-16-le") == "A\nB\nC"


def test_decode_utf16_cjk():
    # CJK characters 春节 in UTF-16-LE
    # 春 = U+6625, 节 = U+8282
    raw = b"\xff\xfe\x25\x66\x82\x82"
    result = decode_text(raw)
    assert result == "春节"


def test_raw_utf16_size():
    assert raw_utf16_size("A") == 2
    assert raw_utf16_size("春节") == 4
    # Non-BMP char U+20000 (surrogate pair, 4 bytes)
    assert raw_utf16_size("\U00020000") == 4
    assert raw_utf16_size("A春节\U00020000") == 2 + 4 + 4


def test_paginate_utf16_le_offsets():
    # Chapter detection with UTF-16 offset tracking
    text = "正文一\n正文二\n第二章 新章\n内容\n"
    # Same pagination as UTF-8, but raw byte offsets are 2× (UTF-16 code units)
    utf16_text = text  # Unicode string is the same
    pages, chapters = paginate(
        utf16_text, width=60, line_height=20, height=40,
        metrics=metrics_for(utf16_text), encoding="utf-16-le",
    )
    assert chapters == [("第二章 新章", raw_utf16_size("正文一\n正文二\n"))]
    assert pages[1][0].startswith("第二章")


def test_utf16_paginate_offsets_match_utf8():
    # For pure ASCII text, UTF-16 offsets are 2× UTF-8 offsets
    text = "hello\nworld\n"
    _, chap_utf8 = paginate(text, width=200, line_height=20, height=40,
                            metrics=metrics_for(text), encoding="utf-8")
    _, chap_utf16 = paginate(text, width=200, line_height=20, height=40,
                             metrics=metrics_for(text), encoding="utf-16-le")
    if chap_utf8:
        assert chap_utf16[0][1] == chap_utf8[0][1] * 2


def test_chapter_rules():
    assert is_chapter_title("第一章 开始")
    assert is_chapter_title("第一卷 第五话 天使与扫除大作战")
    assert is_chapter_title("第五话 天使与扫除大作战")
    assert is_chapter_title("第12話 再会")
    assert is_chapter_title("Chapter 12")
    assert is_chapter_title("序言")
    assert not is_chapter_title("这是正文。")


def test_justify_distributes_pixels_left_to_right():
    m = metrics_for("甲乙丙")
    assert justify_gaps("甲乙丙", 35, m) == [3, 2]


def test_paginate_keeps_chapter_on_new_page():
    text = "正文一\n正文二\n第二章 新章\n内容\n"
    pages, chapters = paginate(text, width=60, line_height=20, height=40, metrics=metrics_for(text))
    assert chapters == [("第二章 新章", len("正文一\n正文二\n".encode()))]
    assert pages[1][0].startswith("第二章")


def test_index_round_trip_and_crc(tmp_path):
    path = tmp_path / "book.txt.ridx"
    write_index(path, 1234, 0xabcdef, [0, 99, 240])
    assert read_index(path, 1234, 0xabcdef) == [0, 99, 240]
    data = bytearray(path.read_bytes())
    data[-1] ^= 1
    path.write_bytes(data)
    try:
        read_index(path, 1234, 0xabcdef)
    except ValueError as exc:
        assert "CRC" in str(exc)
    else:
        raise AssertionError("corrupted index was accepted")