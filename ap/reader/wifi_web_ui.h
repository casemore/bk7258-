// READER WiFi 传书 —— 内嵌网页

#pragma once

#include <string_view>

namespace reader::wifi {

/** 返回内嵌的 UTF-8 HTML 页面。 */
std::string_view web_ui_html();

}  // namespace reader::wifi
