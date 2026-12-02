#pragma once

#include <cstdint>
#include <string>

namespace lfg::present {

const uint8_t* glyph5x7Full(char c);
std::string fitTextToWidth(const std::string& s, int maxPx, int scale);
uint32_t lightenColor(uint32_t rgb, int delta);

}  // namespace lfg::present
