#include "display_settings.h"

#include <cmath>

#include "config.h"
#include "pal/pal_kv.h"
#include "pal/pal_log.h"
#include "reader_font.h"
#include "ui_metrics.h"

namespace reader::display {
namespace {
constexpr char TAG[] = "display";
constexpr char kNamespace[] = "display";
constexpr char kGrayAaKey[] = "gray_aa";
constexpr char kInvertedKey[] = "inverted";
constexpr char kProgressBarKey[] = "progress_bar";
constexpr char kSeparatorKey[] = "separator";
constexpr char kImageGray16Key[] = "image_gray16";
constexpr char kImageFloydKey[] = "image_floyd";
constexpr char kImageGammaKey[] = "image_gamma";

// Gamma is stored as tenths so one u8 NVS entry holds 1.0..3.0 exactly.
constexpr uint8_t kGammaMinTenths = 10;   // 1.0
constexpr uint8_t kGammaMaxTenths = 30;   // 3.0
constexpr uint8_t kGammaStepTenths = 2;   // 0.2

bool reader_gray_antialias_ = false;
bool inverted_ = false;
bool show_progress_bar_ = true;
bool show_separator_ = false;
bool image_gray16_ = false;
bool image_floyd_dither_ = false;
float image_gamma_ = 1.0f;

// Loads a single u8 preference into out. A missing key keeps the default and is
// reported through found, so init() can persist it (see seed_default()).
reader_err_t load_u8(const char* key, bool* out, bool* found) {
  uint8_t value = 0;
  *found = false;
  const reader_err_t result = pal_kv_get_u8(kNamespace, key, &value);
  if (result == READER_ERR_NOT_FOUND) return READER_OK;
  if (result != READER_OK) return result;
  if (value > 1) return READER_ERR_INVALID_STATE;
  *out = value != 0;
  *found = true;
  return READER_OK;
}

// Queues the default value for a key that was never written. See init().
reader_err_t seed_default(const char* key, uint8_t value, bool* dirty) {
  const reader_err_t result = pal_kv_set_u8_deferred(kNamespace, key, value);
  if (result == READER_OK) *dirty = true;
  return result;
}

reader_err_t save_u8(const char* key, bool enabled) {
  return pal_kv_set_u8(kNamespace, key, enabled ? 1 : 0);
}

// Reads one raw u8 value; a missing key keeps the default.
reader_err_t load_u8_raw(const char* key, uint8_t* out) {
  return pal_kv_get_u8(kNamespace, key, out);
}

reader_err_t save_u8_raw(const char* key, uint8_t value) {
  return pal_kv_set_u8(kNamespace, key, value);
}

}  // namespace

reader_err_t init() {
  reader_gray_antialias_ = false;
  inverted_ = false;
  show_progress_bar_ = true;
  show_separator_ = false;
  image_gray16_ = false;
  image_floyd_dither_ = false;
  image_gamma_ = 1.0f;

  /* Keys that were never written cost a full ENV scan on every boot: the RAM
   * index only speeds up keys that actually exist in flash. Values left at
   * their default were never saved, so they were the slow ones (inverted and
   * separator here, face/size in font_settings). Seeding them once turns every
   * later boot into an index hit. Written through deferred + one commit, and
   * only for keys that are really absent. */
  bool seed_dirty = false;
  bool found = false;

  reader_err_t result = load_u8(kGrayAaKey, &reader_gray_antialias_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kGrayAaKey, 0, &seed_dirty);
  if (result != READER_OK) return result;

  result = load_u8(kInvertedKey, &inverted_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kInvertedKey, 0, &seed_dirty);
  if (result != READER_OK) return result;

  result = load_u8(kProgressBarKey, &show_progress_bar_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kProgressBarKey, 1, &seed_dirty);
  if (result != READER_OK) return result;

  result = load_u8(kSeparatorKey, &show_separator_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kSeparatorKey, 0, &seed_dirty);
  if (result != READER_OK) return result;

  result = load_u8(kImageGray16Key, &image_gray16_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kImageGray16Key, 0, &seed_dirty);
  if (result != READER_OK) return result;

  result = load_u8(kImageFloydKey, &image_floyd_dither_, &found);
  if (result != READER_OK) return result;
  if (!found) result = seed_default(kImageFloydKey, 0, &seed_dirty);
  if (result != READER_OK) return result;

  uint8_t gamma_tenths = kGammaMinTenths;
  result = load_u8_raw(kImageGammaKey, &gamma_tenths);
  if (result == READER_ERR_NOT_FOUND) {
    gamma_tenths = kGammaMinTenths;
    result = seed_default(kImageGammaKey, gamma_tenths, &seed_dirty);
  }
  if (result != READER_OK) return result;
  if (gamma_tenths < kGammaMinTenths || gamma_tenths > kGammaMaxTenths ||
      gamma_tenths % kGammaStepTenths != 0) {
    gamma_tenths = kGammaMinTenths;
  }
  image_gamma_ = static_cast<float>(gamma_tenths) / 10.0f;

  if (seed_dirty) {
    /* One commit for all seeded keys. Failure here is not fatal: the settings
     * are already correct in RAM, the next boot just pays the scan again. */
    const reader_err_t committed = pal_kv_commit();
    if (committed == READER_OK) {
      PAL_LOGI(TAG, "seeded missing display defaults to flash");
    } else {
      PAL_LOGW(TAG, "cannot seed display defaults: %s", reader_err_name(committed));
    }
  }

  PAL_LOGI(TAG, "loaded gray_aa=%d inverted=%d progress_bar=%d separator=%d image16=%d floyd=%d gamma=%.1f",
           reader_gray_antialias_, inverted_, show_progress_bar_,
           show_separator_, image_gray16_, image_floyd_dither_, image_gamma_);
  return READER_OK;
}

bool image_gray16() { return image_gray16_; }

reader_err_t toggle_image_gray16() {
  const bool next = !image_gray16_;
  const reader_err_t result = save_u8(kImageGray16Key, next);
  if (result == READER_OK) image_gray16_ = next;
  return result;
}

bool image_floyd_dither() { return image_floyd_dither_; }

reader_err_t toggle_image_floyd_dither() {
  const bool next = !image_floyd_dither_;
  const reader_err_t result = save_u8(kImageFloydKey, next);
  if (result == READER_OK) image_floyd_dither_ = next;
  return result;
}

float image_gamma() { return image_gamma_; }

reader_err_t cycle_image_gamma() {
  uint8_t tenths = static_cast<uint8_t>(
      std::lround(image_gamma_ * 10.0f));
  if (tenths >= kGammaMaxTenths) tenths = kGammaMinTenths;
  else tenths = static_cast<uint8_t>(tenths + kGammaStepTenths);
  const reader_err_t result = save_u8_raw(kImageGammaKey, tenths);
  if (result == READER_OK) {
    image_gamma_ = static_cast<float>(tenths) / 10.0f;
    PAL_LOGI(TAG, "saved image gamma=%.1f", image_gamma_);
  }
  return result;
}

bool reader_gray_antialias() { return reader_gray_antialias_; }

reader_err_t set_reader_gray_antialias(bool enabled) {
  /* reader_app_start() calls apply_aa_setting() with the value it just read
   * from flash, so this setter runs at every boot with an unchanged value.
   * Writing it again costs a full EasyFlash commit (~180 ms here) and burns a
   * flash erase cycle for nothing. The RAM value always mirrors flash, so an
   * equal request means there is nothing to persist. */
  if (reader_gray_antialias_ == enabled) return READER_OK;

  const reader_err_t result = save_u8(kGrayAaKey, enabled);
  if (result == READER_OK) {
    reader_gray_antialias_ = enabled;
    PAL_LOGI(TAG, "saved gray_aa=%d", reader_gray_antialias_);
  }
  return result;
}

reader_err_t toggle_reader_gray_antialias() {
  return set_reader_gray_antialias(!reader_gray_antialias_);
}

bool inverted() { return inverted_; }

reader_err_t set_inverted(bool enabled) {
  const reader_err_t result = save_u8(kInvertedKey, enabled);
  if (result == READER_OK) {
    inverted_ = enabled;
    PAL_LOGI(TAG, "saved inverted=%d", inverted_);
  }
  return result;
}

reader_err_t toggle_inverted() { return set_inverted(!inverted_); }

bool show_progress_bar() { return show_progress_bar_; }

reader_err_t set_show_progress_bar(bool enabled) {
  const reader_err_t result = save_u8(kProgressBarKey, enabled);
  if (result == READER_OK) {
    show_progress_bar_ = enabled;
    PAL_LOGI(TAG, "saved progress_bar=%d", show_progress_bar_);
  }
  return result;
}

reader_err_t toggle_show_progress_bar() { return set_show_progress_bar(!show_progress_bar_); }

bool show_separator() { return show_separator_; }

reader_err_t set_show_separator(bool enabled) {
  const reader_err_t result = save_u8(kSeparatorKey, enabled);
  if (result == READER_OK) {
    show_separator_ = enabled;
    PAL_LOGI(TAG, "saved separator=%d", show_separator_);
  }
  return result;
}

reader_err_t toggle_show_separator() { return set_show_separator(!show_separator_); }

int text_layout_height() {
  if (!show_progress_bar_) return EPD_HEIGHT - LAYOUT_MARGIN_TOP;
  const ui_metrics::ReaderStatusBar bar =
      ui_metrics::reader_status_bar(font::body_font(), EPD_HEIGHT);
  return EPD_HEIGHT - LAYOUT_MARGIN_TOP - bar.height;
}

}  // namespace reader::display
