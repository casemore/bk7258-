#include "font_settings.h"

#include <cstring>

#include "pal/pal_kv.h"
#include "pal/pal_log.h"

namespace reader::font {
namespace {
constexpr char TAG[] = "font";
constexpr char kNamespace[] = "font";
constexpr char kFaceKey[] = "face";
constexpr char kSizeKey[] = "size";
constexpr char kSdFontKey[] = "sd_font";

/* SD 字体名用 blob 存（含结尾 NUL），读取时按容量截断。 */
constexpr size_t kSdFontNameMax = 128;

Face default_face() { return Face::Serif; }
uint8_t default_size() { return 32; }

}  // namespace

namespace settings {

reader_err_t load(Face& face, uint8_t& size) {
  face = default_face();
  size = default_size();

  uint8_t value = 0;
  reader_err_t result = pal_kv_get_u8(kNamespace, kFaceKey, &value);
  if (result == READER_OK) {
    face = static_cast<Face>(value);
  } else if (result != READER_ERR_NOT_FOUND) {
    PAL_LOGW(TAG, "read face failed: %s", reader_err_name(result));
  }

  value = 0;
  result = pal_kv_get_u8(kNamespace, kSizeKey, &value);
  if (result == READER_OK) {
    size = value;
  } else if (result != READER_ERR_NOT_FOUND) {
    PAL_LOGW(TAG, "read size failed: %s", reader_err_name(result));
  }

  PAL_LOGI(TAG, "loaded font config: face=%d size=%d",
           static_cast<int>(face), static_cast<int>(size));
  return READER_OK;
}

reader_err_t save(Face face, uint8_t size) {
  /* face + size 是两个键，用 deferred 写进缓冲后统一提交一次，
   * 避免两次 EasyFlash 整区重写。 */
  reader_err_t result =
      pal_kv_set_u8_deferred(kNamespace, kFaceKey, static_cast<uint8_t>(face));
  if (result != READER_OK) {
    PAL_LOGE(TAG, "save face failed: %s", reader_err_name(result));
    return result;
  }

  result = pal_kv_set_u8_deferred(kNamespace, kSizeKey, size);
  if (result != READER_OK) {
    PAL_LOGE(TAG, "save size failed: %s", reader_err_name(result));
    return result;
  }

  result = pal_kv_commit();
  if (result != READER_OK) {
    PAL_LOGE(TAG, "commit font config failed: %s", reader_err_name(result));
    return result;
  }

  PAL_LOGI(TAG, "saved font config: face=%d size=%d",
           static_cast<int>(face), static_cast<int>(size));
  return READER_OK;
}

reader_err_t load_sd_font(char* name, size_t capacity) {
  if (name == NULL || capacity == 0) return READER_ERR_INVALID_ARG;
  name[0] = 0;

  size_t size = (capacity < kSdFontNameMax) ? capacity : kSdFontNameMax;
  const reader_err_t result = pal_kv_get_blob(kNamespace, kSdFontKey, name, &size);
  if (result == READER_ERR_NOT_FOUND) {
    name[0] = 0;
    return READER_OK;
  }
  if (result != READER_OK) {
    name[0] = 0;
    return result;
  }
  name[capacity - 1] = 0;
  return READER_OK;
}

reader_err_t save_sd_font(const char* name) {
  if (name == NULL) return READER_ERR_INVALID_ARG;
  const size_t len = std::strlen(name) + 1;
  return pal_kv_set_blob(kNamespace, kSdFontKey, name, len);
}

}  // namespace settings
}  // namespace reader::font
