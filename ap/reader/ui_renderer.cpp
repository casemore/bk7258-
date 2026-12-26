#include "ui_renderer.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>

#include "config.h"
#include "display_settings.h"
#include "font_engine.h"
#include "reader_font.h"
#include "text_layout.h"
#include "touch/hit_test.h"
#include "rikka.h"
#include "filename_codec.h"
#include "ui_metrics.h"

namespace reader::ui {
namespace {

// ── Pixel-level drawing ───────────────────────────────────────────

void pixel(Frame frame, int x, int y, bool black) {
  if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return;
  black = black != display::inverted();
  uint8_t& byte = frame.pixels[y * frame.stride + x / 8];
  const uint8_t mask = static_cast<uint8_t>(0x80 >> (x % 8));
  if (black) byte &= static_cast<uint8_t>(~mask);
  else byte |= mask;
}


void gray_pixel(GrayFrame frame, int x, int y, uint8_t gray) {
  if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return;
  gray &= 0x03; // decoder convention: 0=black, 3=white
  if (display::inverted()) gray = static_cast<uint8_t>(3 - gray);
  uint8_t& byte = frame.pixels[y * frame.stride + x / 4];
  const uint8_t shift = static_cast<uint8_t>(6 - 2 * (x % 4));
  byte = static_cast<uint8_t>((byte & ~(0x03 << shift)) | (gray << shift));
}

GrayFrame* g_ui_gray_target = nullptr;

bool is_dash_like(uint32_t cp) {
  switch (cp) {
    case 0x2500:  // ─ BOX DRAWINGS LIGHT HORIZONTAL
    case 0x2501:  // ━ BOX DRAWINGS HEAVY HORIZONTAL
    case 0x2504:  // ┄ BOX DRAWINGS LIGHT TRIPLE DASH HORIZONTAL
    case 0x2505:  // ┅ BOX DRAWINGS HEAVY TRIPLE DASH HORIZONTAL
    case 0x2508:  // ┈ BOX DRAWINGS LIGHT QUADRUPLE DASH HORIZONTAL
    case 0x2509:  // ┉ BOX DRAWINGS HEAVY QUADRUPLE DASH HORIZONTAL
    case 0x254C:  // ╌ BOX DRAWINGS LIGHT DOUBLE DASH HORIZONTAL
    case 0x254D:  // ╍ BOX DRAWINGS HEAVY DOUBLE DASH HORIZONTAL
    case 0x2014:  // — EM DASH
    case 0x2015:  // ― HORIZONTAL BAR
    case 0x2012:  // ‒ FIGURE DASH
    case 0x2013:  // – EN DASH
    case 0x2010:  // ‐ HYPHEN
    case 0x2011:  // ‑ NON-BREAKING HYPHEN
    case 0xFE58:  // ﹘ SMALL EM DASH
    case 0xFF0D:  // － FULLWIDTH HYPHEN-MINUS
    case 0x2E3A:  // ⸺ TWO-EM DASH
    case 0x2E3B:  // ⸻ THREE-EM DASH
      return true;
    default:
      return false;
  }
}

// ── UTF-8 decoder ─────────────────────────────────────────────────

bool next_utf8(std::string_view text, size_t& offset, uint32_t& codepoint) {
  if (offset >= text.size()) return false;
  const uint8_t first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) { codepoint = first; return true; }
  int continuation = 0;
  if ((first & 0xe0) == 0xc0) { codepoint = first & 0x1f; continuation = 1; }
  else if ((first & 0xf0) == 0xe0) { codepoint = first & 0x0f; continuation = 2; }
  else if ((first & 0xf8) == 0xf0) { codepoint = first & 0x07; continuation = 3; }
  else { codepoint = 0xfffd; return true; }
  for (int i = 0; i < continuation; ++i) {
    if (offset >= text.size()) { codepoint = 0xfffd; return true; }
    const uint8_t byte = static_cast<uint8_t>(text[offset]);
    if ((byte & 0xc0) != 0x80) { codepoint = 0xfffd; return true; }
    ++offset;
    codepoint = (codepoint << 6) | (byte & 0x3f);
  }
  return true;
}


using art::Sprite;
constexpr int kLeft = 28, kRight = EPD_WIDTH - kLeft;
constexpr int kCenter = EPD_WIDTH / 2;

// Pixel coverage is 0..3. The UI has a mono plane plus a TextAA overlay.
// Reading uses the same primitives, writing directly to its single gray plane.
class Canvas {
 public:
  explicit Canvas(Frame frame, bool reset = true) : mono_(frame), gray_(g_ui_gray_target) { if (reset) clear(frame); }
  explicit Canvas(GrayFrame& frame) : gray_(&frame) {
    std::fill(frame.pixels, frame.pixels + frame.height * frame.stride,
              display::inverted() ? 0 : 0xff);
  }
  void dot(int x, int y, int coverage) {
    if (mono_.pixels) pixel(mono_, x, y, coverage >= 2);
    if (gray_ && gray_->pixels) gray_pixel(*gray_, x, y, 3 - coverage);
  }
  void rect(int x, int y, int w, int h, int coverage = 3) {
    for (int j = y; j < y + h; ++j)
      for (int i = x; i < x + w; ++i) dot(i, j, coverage);
  }
  void icon(Sprite src, int cx, int cy, int size = 0) {
    const int w = size ? size : src.width;
    const int h = size ? size : src.height;
    const auto* bits = rikka_assets + src.offset;
    for (int y = 0; y < h; ++y) {
      const int row = (y * src.height / h) * src.width;
      for (int x = 0; x < w; ++x) {
        const int i = row + x * src.width / w;
        const int cov = (bits[i / 4] >> (6 - 2 * (i % 4))) & 3;
        if (cov) dot(cx + x - w / 2, cy + y - h / 2, cov);
      }
    }
  }

  // Glyph metrics and coverage come from the same native bitmap used by
  // pagination. No resampling or extra quantization in the drawing path.
  void glyph(const font::Font& f, uint32_t cp, int x, int baseline) {
    const auto* g = font::find(f, cp);
    if (!g && is_dash_like(cp)) {
      rect(x, baseline - f.pixel_size / 3, font::advance(f, cp), std::max(f.pixel_size / 12, 2));
      return;
    }
    if (!g) g = font::find(f, 0xfffd);
    if (!g || !g->width || !g->height) return;
    const int left = x + g->bearing_x, top = baseline - g->bearing_y;
    const bool gray = font::is_gray4_font(f);
    const int stride = gray ? (g->width + 3) / 4 : (g->width + 7) / 8;
    for (int j = 0; j < g->height; ++j) {
      const auto* row = f.bitmap + g->offset + stride * j;
      for (int i = 0; i < g->width; ++i) {
        const int cov = gray ? (row[i / 4] >> (6 - 2 * (i % 4))) & 3
                             : (row[i / 8] & (0x80 >> (i % 8)) ? 3 : 0);
        if (cov) dot(left + i, top + j, cov);
      }
    }
  }

  enum Align { Left, Right, Center };
  enum TextRole { Ui, BodyPreview, BookTitle };
  void label(std::string_view str, int x, int cy, int px, int limit,
             Align align = Left, TextRole role = Ui) {
    if (str.empty()) return;
    const auto& fallback = font::fallback_font();
    const auto& body = font::body_font();
    const auto* base = &font::ui_font(px);
    if (role == BodyPreview) {
      base = &body;
    } else if (role == BookTitle && font::sd_font_loaded() &&
               body.pixel_size >= 24 && body.pixel_size <= 42) {
      base = &body;
      px = body.pixel_size;
    } else {
      // A name may contain arbitrary characters. Keep the entire line at one
      // native size instead of scaling individual missing glyphs into the UI.
      size_t offset = 0;
      uint32_t ch;
      while (next_utf8(str, offset, ch)) {
        if (!font::find(*base, ch)) {
          base = &fallback;
          break;
        }
      }
      px = base->pixel_size;
    }
    auto face = [&](uint32_t cp) -> const font::Font& {
      if (font::find(*base, cp)) return *base;
      if (font::find(fallback, cp)) return fallback;
      return font::find(body, cp) ? body : fallback;
    };
    auto width = [&](uint32_t cp) {
      const auto& f = face(cp);
      const auto* g = font::find(f, cp);
      if (!g) return px;
      return std::max<int>(1, g->advance);
    };
    size_t pos = 0, end = 0;
    int used = 0;
    uint32_t cp = 0;
    while (next_utf8(str, pos, cp)) {
      const int n = width(cp);
      if (n + used > limit) break;
      used += n;
      end = pos;
    }
    const bool shortened = end != str.size();
    if (shortened) {
      const int ellipsis = width(0x2026);
      used = 0;
      pos = end = 0;
      while (next_utf8(str, pos, cp)) {
        const int n = width(cp);
        if (used + n + ellipsis > limit) break;
        used += n;
        end = pos;
      }
      used += ellipsis;
    }
    if (align == Right) x -= used;
    if (align == Center) x -= used / 2;
    const int baseline = cy + px * 3 / 8;
    pos = 0;
    while (pos < end && next_utf8(str, pos, cp)) {
      glyph(face(cp), cp, x, baseline);
      x += width(cp);
    }
    if (shortened) glyph(face(0x2026), 0x2026, x, baseline);
  }
  void heading(std::string_view title, std::string_view sub = {}) {
    label(title, kLeft, 48, 36, 217);
    label(sub, kRight, 52, 20, 200, Right);
    rect(kLeft, 93, 424, 2);
  }
  void footer(std::string_view hint = {}) {
    rect(kLeft, 710, 424, 2);
    icon(art::back, 45, 755, 28);
    label("返回", 72, 755, 24, 70);
    label(hint, kRight, 755, 20, 288, Right);
  }
  void tabs(int selected) {
    constexpr Sprite icons[] = {art::home, art::shelf, art::wifi, art::settings};
    const char* names[] = {"首页", "书架", "传书", "设置"};
    rect(0, touch::kTabTop - 1, EPD_WIDTH, 2);
    for (int i = 0; i < 4; ++i) {
      const int x = (i * 2 + 1) * EPD_WIDTH / 8;
      if (i == selected) rect(x - 32, touch::kTabTop - 1, 64, 6);
      icon(icons[i], x, 735, 36);
      label(names[i], x, 773, 24, 110, Center);
    }
  }
  void bar(int x, int y, int w, int percent) {
    rect(x, y, w, 5, 1);
    rect(x, y, w * percent / 100, 5);
  }

 private:
  Frame mono_{};
  GrayFrame* gray_;
};

bool valid(Frame f) {
  return f.pixels && f.width == EPD_WIDTH && f.height == EPD_HEIGHT && f.stride == EPD_WIDTH / 8;
}

void book_row(Canvas& c, const shelf::Item& item, int cy) {
  using Kind = browser::EntryKind;
  const Kind kind = item.entry.kind;
  const bool book = kind == Kind::TextFile || kind == Kind::EpubFile;
  if (item.cover.size() == shelf::kCoverWidth * shelf::kCoverHeight / 4) {
    for (int i = 0; i < shelf::kCoverWidth * shelf::kCoverHeight; ++i) {
      const unsigned gray = (item.cover[i / 4] >> (6 - 2 * (i % 4))) & 3;
      c.dot(30 + i % shelf::kCoverWidth, cy - 37 + i / shelf::kCoverWidth, 3 - gray);
    }
  } else if (book) {
    constexpr Sprite covers[] = {art::cover0, art::cover1, art::cover2, art::cover3};
    uint32_t hash = 0;
    for (unsigned char ch : item.entry.path) hash = hash * 31 + ch;
    c.icon(covers[hash % 4], 58, cy);
  } else {
    c.icon(kind == Kind::Directory ? art::folder : art::image, 57, cy);
  }
  if (!book) {
    c.label(item.title, 108, cy, 24, 313);
  } else {
    c.label(item.title, 108, cy - 16, 24, 236);
    const char* ext = kind == Kind::TextFile ? "TXT" : "EPUB";
    c.label(item.author.empty() ? ext : item.author + "  ·  " + ext, 108, cy + 20, 20, 239);
    const int percent = item.summary.percent();
    const std::string progress = percent < 0 ? (item.opened ? "在读" : "未读")
        : percent == 100 ? "读完" : std::to_string(percent) + "%";
    c.label(progress, 415, cy, 20, 66, Canvas::Right);
  }
  c.icon(art::arrow, 444, cy, 21);
}

}  // namespace

void set_ui_gray_target(GrayFrame* target) { g_ui_gray_target = target; }
GrayFrame* ui_gray_target() { return g_ui_gray_target; }

void clear(Frame frame, bool white) {
  const uint8_t value = white != display::inverted() ? 0xff : 0;
  std::fill_n(frame.pixels, frame.stride * frame.height, value);
  if (g_ui_gray_target && g_ui_gray_target->pixels)
    std::fill_n(g_ui_gray_target->pixels, g_ui_gray_target->stride * g_ui_gray_target->height, value);
}

reader_err_t render_main_menu(Frame frame, const std::vector<shelf::Item>& books,
                              std::string_view battery, unsigned mv, std::string_view notice) {
  if (!valid(frame)) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  c.icon(art::rikka, 46, 40, 40);
  c.icon(art::wordmark, 172, 40);
  c.label(battery, 395, 40, 20, 90, Canvas::Right);
  c.rect(407, 29, 40, 22);
  c.rect(409, 31, 36, 18, 0);
  c.rect(448, 36, 4, 10);
  if (mv) c.rect(412, 34, (std::clamp(mv, 3300U, 4200U) - 3300) / 30, 12);
  c.icon(art::landscape, 240, touch::kHeroTop + art::landscape.height / 2);
  c.icon(art::bookmark, 40, 109, 24);
  c.label(books.empty() ? "开始阅读" : "继续阅读", 62, 109, 20, 135);
  if (books.empty()) {
    c.label("我的书架", 28, 163, 42, 220);
    c.label("点击选择一本书", 30, 213, 20, 205);
  } else {
    const auto& first = books.front();
    c.label(first.title, 28, 163, 24, 217, Canvas::Left, Canvas::BookTitle);
    const auto& summary = first.summary;
    const int p = summary.percent();
    c.label(summary.chapter[0] ? summary.chapter : first.author, 30, 210, 20, 211);
    if (p >= 0) {
      c.bar(30, 245, 114, p);
      c.label(std::to_string(p) + "%", 156, 248, 20, 65);
    } else c.label("从书签继续", 30, 245, 20, 180);
  }
  c.label("最近阅读", kLeft, 395, 28, 145);
  c.label("全部书籍", 423, 395, 20, 116, Canvas::Right);
  c.icon(art::arrow, 444, 395, 22);
  if (books.size() <= 1)
    c.label("暂无更多阅读记录", kCenter, 524, 24, 406, Canvas::Center);
  for (size_t i = 1; i < books.size() && i <= 3; ++i) {
    const int y = touch::kRecentTop + (i - 1) * touch::kRecentPitch;
    if (i > 1) c.rect(108, y, 344, 1, 1);
    book_row(c, books[i], y + touch::kRecentPitch / 2);
  }
  if (!notice.empty()) {
    c.rect(0, 358, 480, 62, 0);
    c.label(notice, 240, 395, 24, 415, Canvas::Center);
  }
  c.tabs(0);
  return READER_OK;
}

reader_err_t render_file_browser(Frame frame, const browser::Browser& files) {
  if (!valid(frame)) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  const bool root = files.path() == SD_MOUNT_POINT;
  const int first = files.first(), n = files.entries().size();
  const int end = std::min(first + touch::list_rows(), n);
  if (root) {
    c.heading("我的书架", n ? std::to_string(first + 1) + "–" + std::to_string(end) +
                               " / " + std::to_string(n) : "");
  } else {
    c.heading("    上一级", text::gbk_to_utf8(files.path().substr(files.path().rfind('/') + 1)));
    c.icon(art::back, 44, 49, 30);
  }
  if (!n) c.label(files.available() ? "暂无文件" : "目录不可用，请检查 SD 卡", 240, 375, 24, 392, Canvas::Center);
  for (int i = first; i < end; ++i) {
    const int y = touch::list_content_top() + (i - first) * touch::list_row_pitch();
    if (i != first) c.rect(108, y, 344, 1, 1);
    book_row(c, shelf::describe(files.entries()[i]), y + touch::list_row_pitch() / 2);
  }
  c.tabs(1);
  return READER_OK;
}

void draw_text(Frame frame, int x, int y, std::string_view text) {
  Canvas c(frame, false);
  c.label(text, x, y + 14, 24, EPD_WIDTH - 2 * x);
}

reader_err_t render_indexing_dialog(Frame frame) {
  if (!valid(frame)) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  c.icon(art::read, 240, 332, 60);
  c.label("正在建立索引", 240, 414, 28, 420, Canvas::Center);
  c.label("排版完成后自动打开", 240, 473, 20, 420, Canvas::Center);
  return READER_OK;
}

reader_err_t render_wifi_file_mgr(Frame frame, std::string_view ssid, std::string_view password,
                                  std::string_view ip, bool connected, std::string_view status, bool active) {
  if (!valid(frame)) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  c.heading("Wi-Fi 传书");
  c.icon(art::wifi, 240, 172);
  c.label(!active ? "热点未启动" : connected ? "设备已连接" : "等待设备连接",
          240, 245, 28, 420, Canvas::Center);
  if (active) {
    c.label("1   连接阅读器热点", 30, 317, 24, 418);
    c.label(ssid, 30, 369, 28, 418);
    c.label("密码   " + std::string(password), 30, 424, 24, 418);
    c.rect(28, 462, 424, 1);
    c.label("2   在浏览器中打开", 30, 512, 24, 418);
    c.label("http://" + std::string(ip), 30, 567, 28, 418);
  }
  c.label(status.empty() ? "离开本页将关闭热点" : status, 240, 654, 20, 424, Canvas::Center);
  c.tabs(2);
  return READER_OK;
}

reader_err_t render_reader_page_gray4(GrayFrame frame, std::string_view title,
                                      std::string_view text, int page, int pages,
                                      bool epub_markers, std::string_view chapter) {
  if (!frame.pixels || frame.width != EPD_WIDTH || frame.height != EPD_HEIGHT ||
      frame.stride != EPD_WIDTH / 4) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  const auto& font = font::body_font();
  c.label(title, 24, 30, 20, 207);
  c.label(chapter, 456, 30, 20, 212, Canvas::Right);
  // Use exactly the same layout box, advances and EPUB markers as the indexer.
  layout::Config config;
  config.width = LAYOUT_TEXT_WIDTH;
  config.height = display::text_layout_height();
  config.line_height = font.line_height;
  config.tab_columns = 4;
  config.source_offset = 0;
  config.beginning_of_file = page == 0;
  config.markers = epub_markers;
  const auto laid_out = layout::layout_page(text, font, config);
  int baseline = LAYOUT_MARGIN_TOP + font.ascender;
  for (const auto& line : laid_out.lines) {
    for (const auto& glyph : line.glyphs)
      c.glyph(font, glyph.codepoint, LAYOUT_MARGIN_LEFT + glyph.x, baseline);
    baseline += font.line_height;
  }
  if (display::show_progress_bar()) {
    if (display::show_separator()) c.rect(24, 726, 432, 1);
    const int pct = pages > 0 ? (100LL * (page + 1) + pages / 2) / pages : 0;
    c.label(std::to_string(page + 1) + " / " + std::to_string(pages), 24, 762, 20, 158);
    c.bar(191, 760, 189, pct);
    c.label(std::to_string(pct) + "%", 456, 762, 20, 70, Canvas::Right);
  }
  return READER_OK;
}

reader_err_t render_jump_menu(Frame frame, const std::vector<text::Chapter>& chapters,
                              int current, int first, std::string_view title) {
  if (!valid(frame) || first < 0) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  c.heading("目录", title);
  const int n = chapters.size();
  if (!n) c.label("未找到章节", 240, 390, 24, 406, Canvas::Center);
  for (int row = 0; row < CHAPTER_VISIBLE_ROWS && first + row < n; ++row) {
    const int index = first + row;
    const auto& chapter = chapters[index];
    const int top = touch::chapter_first_row_y() + row * touch::chapter_row_pitch();
    const int cy = top + touch::chapter_row_pitch() / 2;
    if (row) c.rect(28, top, 424, 1, 1);
    c.label(chapter.title, 30, cy, 24, 300);
    c.label(std::to_string(chapter.page + 1), 415, cy, 20, 77, Canvas::Right);
    if (index == current) c.icon(art::bookmark, 439, cy, 26);
  }
  c.footer(n > CHAPTER_VISIBLE_ROWS ?
      "上下滑动    " + std::to_string(first / CHAPTER_VISIBLE_ROWS + 1) + " / " +
      std::to_string((n + CHAPTER_VISIBLE_ROWS - 1) / CHAPTER_VISIBLE_ROWS) :
      "共 " + std::to_string(n) + " 章");
  return READER_OK;
}

reader_err_t render_settings_menu(Frame frame, int category) {
  if (!valid(frame) || category > 2) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  const auto layout = ui_metrics::settings_layout(font::body_font(), EPD_WIDTH, EPD_HEIGHT);
  auto row = [&](int i, std::string_view label, std::string_view value, const Sprite* icon = nullptr) {
    const int y = ui_metrics::settings_row_top(layout, i);
    const int cy = y + layout.row_step / 2;
    if (icon) c.icon(*icon, 47, cy, 32);
    c.label(label, icon ? 84 : 30, cy, 24, icon ? 135 : 155);
    c.label(value, 412, cy, 20, icon ? 190 : 223, Canvas::Right);
    c.icon(art::arrow, 443, cy, 22);
    c.rect(28, y + layout.row_step - 1, 424, 1, 1);
  };
  const auto px = std::to_string(font::current_size()) + " px";
  const auto mode = display::inverted() ? "黑底白字" : "白底黑字";
  const auto levels = display::image_gray16() ? "16 级灰度" : "4 级灰度";
  if (category < 0) {
    c.heading("设置");
    row(0, "阅读排版", px, &art::read);
    row(1, "图片显示", levels, &art::image);
    row(2, "屏幕显示", mode, &art::sun);
    row(3, "关于设备", "", &art::about);
    c.tabs(3);
    return READER_OK;
  }
  if (category == static_cast<int>(SettingsCategory::Reading)) {
    c.heading("阅读排版");
    const auto face = font::sd_font_loaded() ? text::gbk_to_utf8(font::current_family()) :
                                              std::string(font::current_family());
    row(0, "正文字体", face == "Siyuan-Song" ? "思源宋体" : face);
    row(1, "正文字号", px);
    c.label("排版预览", 30, 363, 20, 415);
    c.label("清早推开窗，山谷里", 30, 431, font::current_size(), 424, Canvas::Left, Canvas::BodyPreview);
    c.label("盛满了雾。", 30, 487, font::current_size(), 424, Canvas::Left, Canvas::BodyPreview);
    if (font::last_switch_failed()) c.label("字库切换失败，请检查 SD 卡", 30, 564, 20, 420);
    else if (!font::has_other_sizes()) c.label("当前字体仅有一个字号", 30, 564, 20, 420);
    if (!font::has_other_sizes()) c.label("字库目录   /reader/fonts", 30, 611, 20, 420);
  } else if (category == static_cast<int>(SettingsCategory::Image)) {
    c.heading("图片显示");
    auto fit = [](image::ImageFit mode) { return mode == image::ImageFit::Contain ? "完整显示" : "填满屏幕"; };
    row(0, "图片灰度", levels);
    row(1, "插图灰度", display::epub_image_gray16() ? "16 级灰度" : "4 级灰度");
    row(2, "图片缩放", fit(display::image_fit()));
    row(3, "插图缩放", fit(display::epub_image_fit()));
    row(4, "图片抖动", display::image_floyd_dither() ? "弗洛伊德" : "阿特金森");
    const int gamma = static_cast<int>(display::image_gamma() * 10 + 0.5f);
    row(5, "伽马校正", std::to_string(gamma / 10) + "." + std::to_string(gamma % 10));
  } else {
    c.heading("屏幕显示");
    row(0, "显示模式", mode);
    row(1, "阅读进度", display::show_progress_bar() ? "显示" : "隐藏");
    row(2, "页脚分隔线", display::show_separator() ? "显示" : "隐藏");
  }
  c.footer("点击选项切换");
  return READER_OK;
}

reader_err_t render_about_screen(Frame frame, std::string_view version, uint64_t total, uint64_t free) {
  if (!valid(frame)) return READER_ERR_INVALID_ARG;
  Canvas c(frame);
  c.heading("关于设备");
  c.icon(art::rikka, 240, 192);
  c.label("Rikka Reader", 240, 291, 36, 424, Canvas::Center);
  auto row = [&](int i, std::string_view key, std::string_view value) {
    const int cy = 376 + i * 73;
    c.label(key, 30, cy, 24, 130);
    c.label(value, 450, cy, 20, 286, Canvas::Right);
    if (i < 4) c.rect(28, cy + 36, 424, 1, 1);
  };
  row(0, "系统版本", version);
  row(1, "屏幕", "480 × 800");
  row(2, "电子书", "TXT / EPUB");
  row(3, "图片", "JPEG / BMP");
  row(4, "可用空间", total ? std::to_string(free >> 20) + " / " + std::to_string(total >> 20) + " MB" : "未检测到 SD 卡");
  c.footer();
  return READER_OK;
}
}  // namespace reader::ui
