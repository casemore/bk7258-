// Exercise actual firmware glyphs, UI planes, touch geometry and settings.
#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include "bk_vfs_shim.h"
#include "config.h"
#include "display_settings.h"
#include "menu.h"
#include "pal/pal_kv.h"
#include "touch/hit_test.h"
#include "ui_renderer.h"
#include "rikka.h"
#include "recent_files.h"
#include "reading_session.h"
#include "page_preview.h"
#include "epub_cache.h"
#include "pal/pal_file.h"

using namespace reader;

// Enumerate out of order, as on a real FAT card. Fault injection leaves the
// header readable but interrupts the bulk read after the old font is freed.
static std::vector<int> installed{36, 28, 30, 26, 32};
static int unreadable_px = 0, bad_fd = -1;
static std::string filename(int px) {
  return "Siyuan-Song-" + std::to_string(px) + "-3gray.rfont";
}
static int directory_scans = 0;
struct __dir { bool font; size_t index; };
extern "C" {
DIR* bk_vfs_opendir(const char* path) {
  const bool font = !std::strcmp(path, SD_FONT_DIR);
  if (!font) ++directory_scans;
  return new __dir{font, 0};
}
int bk_vfs_closedir(DIR* dir) { delete dir; return 0; }
struct dirent* bk_vfs_readdir(DIR* dir) {
  static struct dirent entry{};
  if (dir->index >= (dir->font ? installed.size() : 1u)) return nullptr;
  std::strcpy(entry.d_name, dir->font ? filename(installed[dir->index]).c_str() : "demo.txt");
  ++dir->index;
  return &entry;
}
int bk_vfs_open(const char* path, int flags) {
  for (int px : installed) {
    if (SD_FONT_DIR "/" + filename(px) != path) continue;
    const int fd = open((TEST_FONT_DIR "/" + filename(px)).c_str(), flags);
    if (px == unreadable_px) bad_fd = fd;
    return fd;
  }
  return -1;
}
int bk_vfs_close(int fd) {
  if (fd == bad_fd) bad_fd = -1;
  return close(fd);
}
ssize_t bk_vfs_read(int fd, void* dest, size_t n) {
  return fd == bad_fd && n > 40 ? -1 : read(fd, dest, n);
}
off_t bk_vfs_lseek(int fd, off_t off, int whence) { return lseek(fd, off, whence); }
int bk_vfs_stat(const char* path, struct stat* info) {
  for (int px : installed) {
    if (SD_FONT_DIR "/" + filename(px) == path)
      return ::stat((TEST_FONT_DIR "/" + filename(px)).c_str(), info);
  }
  if (std::strcmp(path, SD_MOUNT_POINT "/demo.txt")) return -1;
  info->st_mode = S_IFREG;
  return 0;
}
}

namespace {
uint8_t mono[EPD_BUFFER_SIZE];
uint8_t gray[EPD_BUFFER_SIZE * 2];
ui::Frame frame{mono,480,800,60};
ui::GrayFrame layer{gray,480,800,120};

void snapshot(const char* name) {
  const auto* dir = std::getenv("RIKKA_PREVIEW");
  if (!dir) return;
  auto* file = std::fopen((std::string(dir) + "/" + name + ".pgm").c_str(), "wb");
  assert(file);
  std::fprintf(file,"P5\n480 800\n255\n");
  for (uint8_t b : gray) {
    for (int shift = 6; shift >= 0; shift -= 2) {
      int level = (b >> shift) & 3;
      std::fputc(level == 3 ? 255 : level ? 138 : 0, file);
    }
  }
  std::fclose(file);
}

void bookmarks() {
  const std::string path = SD_MOUNT_POINT "/demo.txt";
  assert(progress::save(path, 12345) == READER_OK);
  // Simulate a bookmark written by pre-UI firmware (hash + byte offset).
  uint8_t record[128]{};
  size_t size = sizeof(record);
  assert(pal_kv_get_blob("progress", "p00", record, &size) == READER_OK);
  assert(pal_kv_set_blob("progress", "p00", record, 16) == READER_OK);
  progress::release_cache();
  uint64_t offset = 0;
  bool found = false;
  progress::Summary got;
  assert(progress::load(path, offset, found, &got) == READER_OK);
  assert(found && offset == 12345 && got.percent() == -1);
  assert(progress::save(path, offset, {5,12,"第五章 雾中的栈道"}) == READER_OK);
  assert(recent::record(path) == READER_OK);
  assert(recent::record(SD_MOUNT_POINT "/missing.txt") == READER_OK);
  assert(recent::record(SD_MOUNT_POINT "/img.jpg") == READER_OK);
  const auto items = shelf::recent_books();
  assert(items.size() == 1 && items[0].title == "demo");
  assert(items[0].summary.percent() == 42);
  assert(!std::strcmp(items[0].summary.chapter, "第五章 雾中的栈道"));
}

void interactions() {
  for (int i = 0; i < 4; ++i) {
    assert(touch::tab_at(i * 120,700) == i);
    assert(touch::tab_at(i * 120 + 119,799) == i);
  }
  assert(touch::tab_at(260,699) == -1);
  assert(touch::recent_at(210) == 0 && touch::recent_at(391) == -1);
  for (int i = 0; i < 3; ++i) assert(touch::recent_at(466+i*92) == i+1);
  assert(touch::recent_at(700) == -1);
  assert(touch::list_row_at_y(695,6,24) == 11 && touch::list_row_at_y(699,6,24) == -1);

  ui::StateMachine m;
  directory_scans = 0;
  m.start();
  assert(directory_scans == 0);
  using E = input::EventType;
  using S = ui::State;
  const auto send = [&](E e, S expected) {
    m.on_input({input::Button::Confirm,e});
    assert(m.state() == expected);
  };
  assert(m.browser().resume_book(SD_MOUNT_POINT "/missing.txt") == READER_ERR_NOT_FOUND);
  assert(m.browser().resume_book(SD_MOUNT_POINT "/demo.txt") == READER_OK);
  assert(directory_scans == 0);
  ui::set_ui_gray_target(&layer);
  assert(ui::render_file_browser(frame,m.browser()) == READER_OK);
  snapshot("shelf");
  ui::set_ui_gray_target(nullptr);
  send(E::TouchResume,S::Reader);
  send(E::TouchOpenJump,S::JumpMenu);
  m.jump_page_next(8,12);
  assert(m.jump_first() == 8);
  m.set_jump_selected(10);
  send(E::Release,S::Reader);
  assert(m.take_jump_target_chapter() == 10);
  send(E::TouchExit,S::FileBrowser);
  assert(directory_scans == 1 && m.selected_file() && m.selected_file()->name == "demo.txt");
  send(E::TouchWifi,S::WiFiFileMgr);
  send(E::TouchSettings,S::Settings);
  m.set_settings_selected(3);
  send(E::Release,S::About);
  send(E::LongPress,S::Settings);
  send(E::Release,S::Settings);
  assert(m.settings_category() == 0);
  m.set_settings_selected(1);
  const auto size = font::current_size();
  send(E::Release,S::Settings);
  assert(size == 32 && font::current_size() == 36);
  m.set_settings_selected(0);
  send(E::Release,S::Settings);
  assert(!font::sd_font_loaded() && font::current_size() == 24);
  send(E::LongPress,S::Settings);
  send(E::TouchHome,S::MainMenu);
}

void check_preview(const std::string& path) {
  auto* f = std::fopen(path.c_str(), "wb");
  assert(f);
  std::fputs("\f第一章\n山间来信。\n\f第二章\n清早推开窗。\n\x0e" "1\n\f第三章\n山谷里盛满了雾。\n", f);
  std::fclose(f);
  text::OpenOptions opt{};
  opt.explicit_markers = true;
  reading::Session session;
  reading::PagePreview preview;
  std::vector<uint8_t> frame(2 * EPD_BUFFER_SIZE), ref(frame.size()), planes(frame.size());
  auto prepare = [&] { return preview.prepare(session, "book", frame.data(), planes.data()); };
  assert(session.open(path, opt, {}, false) == READER_OK && session.page_count() == 4);
  const auto first = session.text();
  assert(prepare() && session.page() == 0 && session.text() == first);
  session.maybe_save_progress(pal_now_ms() + PROGRESS_SAVE_DELAY_MS);
  progress::Summary saved;
  uint64_t offset = 0;
  bool found = false;
  assert(progress::load(path, offset, found, &saved) == READER_OK && found && saved.page == 1);
  std::string second;
  assert(session.preview_page(1, second) == READER_OK);
  assert(ui::render_reader_page_gray4({ref.data(), EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 4},
                                      "book", second, 1, 4, true, "第二章") == READER_OK);
  assert(frame == ref);
  textaa_build_inputs(frame.data(), EPD_WIDTH, EPD_HEIGHT, ref.data(), ref.data() + EPD_BUFFER_SIZE);
  assert(ref == planes);
  assert(preview.take(session) && session.page() == 1 && session.text() == second);
  assert(!preview.take(session) && !prepare());  // image
  assert(session.turn(2) && !prepare());         // last page
  assert(session.go_to_page(0) == READER_OK && prepare());
  assert(session.go_to_chapter(2) == READER_OK && !preview.take(session));
  assert(session.go_to_page(0) == READER_OK && prepare());
  session.close();
  assert(session.open(path, opt, {}, false) == READER_OK && !preview.take(session));
  session.close();
}

void cover_and_resume() {
  const browser::Entry book{"fixture.epub", EPUB_FIXTURE_DIR "/epub3_deflate.epub",
                            browser::EntryKind::EpubFile};
  epub::CachePaths paths;
  assert(epub::cache_paths(book.path, paths) == epub::Status::Ok);
  std::remove((paths.dir + "/listing").c_str());
  std::remove((paths.dir + "/thumb").c_str());
  const auto info = shelf::describe(book);
  const auto photo = shelf::describe({"photo.jpg", EPUB_FIXTURE_DIR "/upscale_baseline.jpg",
                                      browser::EntryKind::JpegFile});
  assert(photo.cover.size() == shelf::kCoverWidth * shelf::kCoverHeight / 4);
  assert(info.title == "EPUB3 Fixture");
  assert(info.cover.size() == shelf::kCoverWidth * shelf::kCoverHeight / 4);
  assert(shelf::describe(book).cover == info.cover);

  // A metadata-only preview must not replace the reading cache.
  std::string detail;
  assert(epub::build_cache(paths, detail) == epub::Status::Ok);
  std::remove((paths.dir + "/listing").c_str());
  assert(shelf::describe(book).cover == info.cover);
  bool fresh = false;
  assert(epub::inspect_cache(paths, fresh) == epub::Status::Ok && fresh);

  const std::string path = paths.dir + "/test.txt";
  auto* f = std::fopen(path.c_str(), "wb");
  assert(f);
  for (int i=0;i<160;++i) std::fputs("　　清早推开窗，山谷里盛满了雾。山间来信。ABC123\n",f);
  std::fclose(f);
  reading::Session session;
  assert(font::select_next_font() == READER_OK && font::sd_font_loaded());
  assert(session.open(path) == READER_OK && session.page_count()>5);
  assert(session.turn(4));
  session.maybe_save_progress(pal_now_ms() + PROGRESS_SAVE_DELAY_MS);
  uint64_t offset = 0;
  bool found = false;
  progress::Summary summary;
  assert(progress::load(path, offset, found, &summary) == READER_OK);
  assert(found && offset > 0 && summary.page == 5);
  const auto text = session.text();
  session.close();
  assert(session.open(path) == READER_OK && session.page()==4 && session.text()==text);
  session.close();
  const int size = font::current_size();
  for (int i = 0; i < font::kSizeCount; ++i) {
    assert(font::cycle_size() == READER_OK);
    assert(session.open(path) == READER_OK);
    assert(session.page() > 0);
    for (uint32_t j=0;j<session.page_count();++j) {
      std::string chunk;
      assert(session.preview_page(j,chunk) == READER_OK);
      layout::Config cfg;
      cfg.width = LAYOUT_TEXT_WIDTH;
      cfg.height = display::text_layout_height();
      cfg.line_height = font::body_font().line_height;
      cfg.beginning_of_file = j == 0;
      const auto page = layout::layout_page(chunk,font::body_font(),cfg);
      assert(page.consumed_bytes == chunk.size());
    }
    session.close();
  }
  assert(size == font::current_size());
  check_preview(paths.dir + "/preview.etxt");
  assert(font::select_next_font() == READER_OK);
}

void check_ui_fonts() {
  for (int px : {20, 24, 28, 36, 42}) {
    const auto& face = font::ui_font(px);
    assert(face.pixel_size == px && font::is_gray4_font(face));
    assert(font::find(face, U'…'));
    unsigned levels = 0;
    for (unsigned i = 0; i < face.glyph_count; ++i) {
      const auto& g = face.glyphs[i];
      assert(i == 0 || face.glyphs[i - 1].codepoint < g.codepoint);
      assert(g.size == (g.width + 3u) / 4 * g.height);
      assert(g.offset <= face.bitmap_size && g.size <= face.bitmap_size - g.offset);
      for (unsigned j = 0; j < g.size; ++j) {
        const uint8_t byte = face.bitmap[g.offset + j];
        for (int shift = 0; shift < 8; shift += 2) levels |= 1u << ((byte >> shift) & 3);
      }
    }
    assert(levels == 0b1011);  // white, one gray, black
  }
  assert(!font::is_gray4_font(font::fallback_font()));
  assert(font::find(font::fallback_font(), U'雁'));
}

// Verify the actual TextAA and monochrome planes against native masks. Any
// resampling, overdraw or accidental use of the fallback changes these pixels.
void check_native_glyph(int px, char32_t cp, int x, int cy) {
  const auto& face = font::ui_font(px);
  const auto* g = font::find(face, cp);
  assert(g && g->width && g->height);
  const int left = x + g->bearing_x;
  const int top = cy + px * 3 / 8 - g->bearing_y;
  for (int j = 0; j < g->height; ++j) {
    for (int i = 0; i < g->width; ++i) {
      const int xx = left + i, yy = top + j;
      const int index = g->offset + j * ((g->width + 3) / 4) + i / 4;
      const int cov = (face.bitmap[index] >> (6 - 2 * (i % 4))) & 3;
      assert(((gray[yy * 120 + xx / 4] >> (6 - 2 * (xx % 4))) & 3) == 3 - cov);
      assert(bool(mono[yy * 60 + xx / 8] & (0x80 >> (xx % 8))) == (cov < 2));
    }
  }
}

void native_fonts() {
  assert(font::discover_sd_fonts() == READER_OK);
  assert(font::current_size() == 32 && font::sd_font_loaded());
  assert(std::string(font::current_family()) == "Siyuan-Song");
  // Upgrade from a legacy preference for a scaled 36px file at 30px.
  const auto old = filename(36);
  assert(pal_kv_set_blob("font", "sd_font", old.c_str(), old.size()+1) == READER_OK);
  assert(pal_kv_set_u8("font", "size", 30) == READER_OK);
  assert(font::init() == READER_OK && font::discover_sd_fonts() == READER_OK);
  assert(font::current_size() == 30 && filename(30) == font::current_font_name());
  const auto hash30 = font::body_font_layout_hash();
  assert(font::cycle_size() == READER_OK && font::current_size() == 32);
  const auto hash32 = font::body_font_layout_hash();
  assert(hash30 != hash32);
  assert(font::init() == READER_OK && font::discover_sd_fonts() == READER_OK);
  assert(font::current_size() == 32 && filename(32) == font::current_font_name());
  assert(font::body_font_layout_hash() == hash32);
  const auto all = installed;
  installed = {32, 36};
  unreadable_px = 36;
  assert(font::cycle_size() != READER_OK && font::last_switch_failed());
  assert(font::current_size() == 32 && font::sd_font_loaded());
  unreadable_px = 0;
  installed = {36};
  assert(font::init() == READER_OK && font::discover_sd_fonts() == READER_OK);
  assert(font::current_size() == 36 && !font::has_other_sizes());
  assert(font::cycle_size() == READER_ERR_NOT_FOUND && font::current_size() == 36);
  installed = {36, 28};
  assert(font::cycle_size() == READER_OK && font::current_size() == 28);
  font::release_sd_font();
  assert(font::current_size() == 24 && !font::sd_font_loaded());
  assert(font::discover_sd_fonts() == READER_OK && font::current_size() == 28);
  installed.clear();
  assert(font::init() == READER_OK && font::discover_sd_fonts() == READER_ERR_NOT_FOUND);
  assert(font::current_size() == 24 && font::cycle_size() == READER_ERR_NOT_FOUND);
  installed = all;
  assert(font::set_font(font::Face::Serif,32) == READER_OK);
  assert(font::select_next_font() == READER_OK && !font::sd_font_loaded());
  assert(font::init() == READER_OK && font::discover_sd_fonts() == READER_OK);
  assert(!font::sd_font_loaded() && font::current_size() == 24);
  assert(font::select_next_font() == READER_OK && font::current_size() == 32);
}

void check_body_mask() {
  const auto& face = font::body_font();
  assert(filename(face.pixel_size) == font::current_font_name());
  assert(face.glyph_count == 30847 && font::body_font_is_gray4());
  const auto* g = font::find(face, U'清');
  assert(g && g->width && g->height);
  assert(ui::render_reader_page_gray4(layer, "", "清", 0, 1, false, "") == READER_OK);
  const int left = LAYOUT_MARGIN_LEFT + g->bearing_x;
  const int top = LAYOUT_MARGIN_TOP + face.ascender - g->bearing_y;
  unsigned levels = 0;
  for (int y = 0; y < g->height; ++y) {
    for (int x = 0; x < g->width; ++x) {
      const int at = g->offset + y * ((g->width + 3) / 4) + x / 4;
      const int cov = (face.bitmap[at] >> (6 - 2 * (x % 4))) & 3;
      const int output = gray[(top + y) * 120 + (left + x) / 4];
      assert(((output >> (6 - 2 * ((left + x) % 4))) & 3) == 3 - cov);
      levels |= 1u << cov;
    }
  }
  assert(levels == 0b1011);
}

void home_refresh() {
  // The wallpaper itself must use only black/white pixels. Overlaid
  // typography and other sprites still use their native gray coverage.
  const auto& art = reader::art::landscape;
  unsigned shades = 0;
  for (int i = 0; i < art.width * art.height; ++i) {
    const auto packed = rikka_assets[art.offset + i / 4];
    shades |= 1u << ((packed >> (6 - 2 * (i % 4))) & 3);
  }
  assert(shades == 0b1001);

  // The same wallpaper must be produced even over a previous menu or
  // entirely dirty buffers. Exercise both physical display polarities.
  ui::set_ui_gray_target(&layer);
  for (int i = 0; i < 2; ++i) {
    std::memset(mono, 0x55, sizeof(mono));
    std::memset(gray, 0xaa, sizeof(gray));
    assert(ui::render_main_menu(frame, {}, "4.05V", 4050) == READER_OK);
    const std::vector<uint8_t> expected_bw(mono, mono + sizeof(mono));
    const std::vector<uint8_t> expected_gray(gray, gray + sizeof(gray));
    assert(ui::render_settings_menu(frame, 1) == READER_OK);
    assert(ui::render_main_menu(frame, {}, "4.05V", 4050) == READER_OK);
    assert(!std::memcmp(mono, expected_bw.data(), sizeof(mono)));
    assert(!std::memcmp(gray, expected_gray.data(), sizeof(gray)));
    assert(display::toggle_inverted() == READER_OK);
  }
  ui::set_ui_gray_target(nullptr);
}

void screens() {
  ui::set_ui_gray_target(&layer);
  std::vector<shelf::Item> v(4);
  const char* titles[] = {"山间来信","灯塔以北","草木小记","星际旅人"};
  const char* authors[] = {"林川","苏遥","沈青","陆行舟"};
  for (int i=0;i<4;++i) {
    v[i].entry.kind = i == 2 ? browser::EntryKind::TextFile : browser::EntryKind::EpubFile;
    v[i].entry.path = std::to_string((i+3)%4);
    v[i].title = titles[i];
    v[i].author = authors[i];
  }
  v[0].summary = {5,12,"第五章 雾中的栈道"};
  v[1].summary = {3,4};
  v[2].summary = {1,4};
  v[3].summary = {2,3};
  assert(ui::render_main_menu(frame,v,"4.05V",4050) == READER_OK);
  snapshot("home");
  const std::vector<uint8_t> original(gray,gray+sizeof(gray));
  assert(display::toggle_inverted() == READER_OK);
  assert(ui::render_main_menu(frame,v,"4.05V",4050) == READER_OK);
  for (size_t i=0;i<sizeof(gray);++i) assert(original[i]+gray[i] == 255);
  assert(display::toggle_inverted() == READER_OK);
  assert(ui::render_main_menu(frame,{},"--",0) == READER_OK);
  check_native_glyph(20, U'开', 62, 109);
  check_native_glyph(28, U'最', 28, 395);
  check_native_glyph(42, U'我', 28, 163);
  snapshot("empty");
  assert(ui::render_settings_menu(frame,-1) == READER_OK);
  check_native_glyph(36, U'设', 28, 48);
  check_native_glyph(24, U'首', 60 - 24, 773);
  snapshot("settings");
  assert(ui::render_settings_menu(frame,1) == READER_OK);
  snapshot("images");
  assert(ui::render_wifi_file_mgr(frame,"BKReader-7258","test-only","192.168.188.1",false,"",true) == READER_OK);
  snapshot("wifi");
  assert(ui::render_about_screen(frame,"BK7258 " __DATE__,123456789,9999999) == READER_OK);
  snapshot("about");
  assert(ui::render_jump_menu(frame,{{0,0,"第一章 进山的路"},{128,1,"第二章 旧邮局"}},1,0,"山间来信") == READER_OK);
  snapshot("toc");
  assert(font::select_next_font() == READER_OK && font::sd_font_loaded());
  for (int i=0; i<font::kSizeCount; ++i) {
    assert(font::cycle_size() == READER_OK);
    assert(font::advance(font::body_font(),0x5c71) == font::current_size());
    assert(font::current_size() == font::kSizes[i]);
    check_body_mask();
    if (font::current_size()==30) {
      assert(ui::render_settings_menu(frame,0) == READER_OK);
      check_native_glyph(36, U'阅', 28, 48);
      snapshot("typography");
      assert(ui::render_main_menu(frame,v,"4.05V",4050) == READER_OK);
      snapshot("home_sd");
    }
    assert(ui::render_reader_page_gray4(layer,"山间来信",
          "　　清早推开窗，山谷里盛满了雾。远处的松树只露出树梢，像一座座浮在水面的小岛。\n"
          "　　我沿着木栈道往山里走。昨夜落过雨，每踩上一块木板，脚下便响起一声轻轻的叹息。\n"
          "　　走到拐弯处，雾里忽然传来一阵船桨拨水的声音。",4,12,false,"第五章 雾中的栈道") == READER_OK);
    snapshot(("read-" + std::to_string(font::current_size())).c_str());
    if (font::current_size() == 30) snapshot("read");
  }
  assert(font::select_next_font() == READER_OK && !font::sd_font_loaded());
  ui::set_ui_gray_target(nullptr);
}
}  // namespace

int main() {
  assert(font::init() == READER_OK && display::init() == READER_OK);
  check_ui_fonts();
  native_fonts();
  bookmarks();
  interactions();
  cover_and_resume();
  home_refresh();
  screens();
  // Exercise both append and last-slot replacement against cold and warm KV.
  for (int i = 0; i < PROGRESS_MAX_BOOKMARKS; ++i)
    assert(progress::save("other" + std::to_string(i), i + 1) == READER_OK);
  for (int i = 0; i < 2; ++i) {
    uint64_t offset = 0;
    bool found = false;
    assert(progress::load("other63", offset, found) == READER_OK && found && offset == 64);
    assert(progress::load("other62", offset, found) == READER_OK && !found);
    progress::release_cache();
  }
}
