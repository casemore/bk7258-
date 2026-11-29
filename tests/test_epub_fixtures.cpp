// 真实 EPUB 夹具的端到端测试：真 ZIP/真 tinfl/真 XHTML 提取。
//
// 上游的 make_epub_fixtures.py 生成的文件已复制到 tests/fixtures/。
// 这里验证 store 与 deflate 两种压缩都能建出缓存，损坏文件则返回
// 对应的错误码而不是崩溃。

#include <cassert>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "epub_cache.h"
#include "epub_common.h"

#ifndef EPUB_FIXTURE_DIR
#error "EPUB_FIXTURE_DIR must point at projects/reader/tests/fixtures"
#endif
#ifndef EPUB_CACHE_ROOT
#define EPUB_CACHE_ROOT "/tmp/reader_epub_fixture_cache_default"
#endif

using reader::epub::CacheInfo;
using reader::epub::Status;
using reader::epub::ensure_cache;

namespace {

std::string fixture(const char* name) {
  return std::string(EPUB_FIXTURE_DIR) + "/" + name;
}

bool read_file(const std::string& path, std::string& out) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size < 0) {
    std::fclose(file);
    return false;
  }
  out.assign(static_cast<size_t>(size), '\0');
  const bool ok = out.empty() || std::fread(out.data(), 1, out.size(), file) == out.size();
  std::fclose(file);
  return ok;
}

Status build(const char* name, CacheInfo& info, std::string& detail) {
  const std::string path = fixture(name);
  assert(reader::epub::cache_paths(path, info.paths) == Status::Ok);
  info.paths.source = path;
  return ensure_cache(path.c_str(), info, detail);
}

void check_readable(const char* name) {
  CacheInfo info;
  std::string detail;
  const Status status = build(name, info, detail);
  assert(status == Status::Ok);
  assert(!info.fresh);

  std::string text;
  assert(read_file(info.paths.text, text));
  assert(!text.empty());
  // 两章各有一个不可见的章节标记；目录标题来自 NAV/NCX。
  size_t chapters = 0;
  for (char ch : text) {
    if (ch == '\f') ++chapters;
  }
  assert(chapters == 2);
  assert(text.find("\f\xe7\xac\xac\xe4\xb8\x80\xe7\xab\xa0") != std::string::npos);

  // 第二次打开必须复用缓存。
  CacheInfo again;
  const Status again_status = build(name, again, detail);
  assert(again_status == Status::Ok);
  assert(again.fresh);
}

}  // namespace

int main() {
  // 每次运行都从空缓存开始，否则第二次运行会命中上一次的缓存。
  const std::string clean = std::string("rm -rf ") + EPUB_CACHE_ROOT;
  (void)std::system(clean.c_str());

  check_readable("epub2_store.epub");
  check_readable("epub3_deflate.epub");

  {
    CacheInfo info;
    std::string detail;
    assert(build("broken_no_container.epub", info, detail) == Status::NotEpub);
  }
  {
    CacheInfo info;
    std::string detail;
    assert(build("broken_drm_rights.epub", info, detail) == Status::DrmProtected);
  }
  {
    CacheInfo info;
    std::string detail;
    assert(build("broken_drm_encrypted.epub", info, detail) == Status::DrmProtected);
  }
  {
    CacheInfo info;
    std::string detail;
    assert(build("broken_zip64.epub", info, detail) == Status::Unsupported);
  }
  {
    // 截断到一半：EOCD 找不到或中央目录不完整，二者都不是 Ok。
    CacheInfo info;
    std::string detail;
    const Status status = build("broken_truncated.epub", info, detail);
    assert(status == Status::BadZip || status == Status::NotEpub ||
           status == Status::Unsupported);
  }

  std::printf("PASS epub fixtures\n");
  return 0;
}
