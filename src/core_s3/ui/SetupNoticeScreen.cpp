#include "ui/SetupNoticeScreen.h"
#include <M5Unified.h>

void SetupNoticeScreen::setNotice(const String& title, const String& detail, uint16_t accent, bool offerPortal) {
  _title       = title;
  _detail      = detail;
  _accent      = accent;
  _offerPortal = offerPortal;
  _confirm     = false;
}

void SetupNoticeScreen::onEnter() {
  _confirm = false;
}

void SetupNoticeScreen::draw() {
  _render(M5.Display);
}

void SetupNoticeScreen::drawIntoSprite(LGFX_Sprite& sp) {
  _render(sp);
}

void SetupNoticeScreen::onVerticalTouch(int32_t /*x*/, int32_t y) {
  if (!_offerPortal || y < kBtnTop || y > kBtnBottom) return;
  if (!_confirm) {
    _confirm = true;
    draw();
    return;
  }
  if (_openPortalCb) _openPortalCb();
}

template<typename GFX>
void SetupNoticeScreen::_render(GFX& gfx) {
  gfx.fillScreen(TFT_BLACK);

  gfx.setTextDatum(TC_DATUM);
  gfx.setTextColor(_accent, TFT_BLACK);
  gfx.setFont(&fonts::FreeSans12pt7b);
  gfx.drawString(_title, 160, 14);
  gfx.drawFastHLine(0, 44, 320, TFT_DARKGREY);

  // Word-wrapped detail text.
  gfx.setFont(&fonts::FreeSans9pt7b);
  gfx.setTextColor(TFT_WHITE, TFT_BLACK);
  gfx.setTextDatum(TL_DATUM);
  const int32_t maxWidth   = 300;
  const int32_t lineHeight = 21;
  const int32_t bottom     = _offerPortal ? kBtnTop - 4 : 236;
  int32_t y = 54;
  String line;
  int start = 0;
  const int len = _detail.length();
  while (start <= len && y + lineHeight <= bottom) {
    int sp = _detail.indexOf(' ', start);
    String word = _detail.substring(start, sp < 0 ? len : sp);
    String candidate = line.isEmpty() ? word : line + " " + word;
    if (!line.isEmpty() && gfx.textWidth(candidate) > maxWidth) {
      gfx.drawString(line, 10, y);
      y += lineHeight;
      line = word;
    } else {
      line = candidate;
    }
    if (sp < 0) break;
    start = sp + 1;
  }
  if (!line.isEmpty() && y + lineHeight <= bottom) gfx.drawString(line, 10, y);

  if (_offerPortal) {
    uint16_t bg = _confirm ? 0x8200u /* dark orange */ : 0x0010u /* dark blue */;
    gfx.fillRect(0, kBtnTop, 320, kBtnBottom - kBtnTop, bg);
    gfx.setTextColor(TFT_WHITE, bg);
    gfx.setFont(&fonts::FreeSans9pt7b);
    gfx.setTextDatum(MC_DATUM);
    gfx.drawString(_confirm ? "Tap again: reboot into setup portal" : "Enter pairing code (setup portal)",
                   160, (kBtnTop + kBtnBottom) / 2);
  }
}
