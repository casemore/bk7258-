#include "reader_font.h"

namespace reader::font {

const Font& body_font() {
  static const Font kFont{32, 46, 37, 10, 0, 0, nullptr, nullptr};
  return kFont;
}

}  // namespace reader::font
