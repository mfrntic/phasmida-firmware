#pragma once

#include <Arduino.h>
#include <M5GFX.h>
#include <functional>
#include "IScreen.h"

// SetupNoticeScreen
// -----------------
// Transient screen for device setup problems (no device key, pairing code
// rejected, broker refusing the key, enrollment retrying). When the user can
// fix it, a bottom button reboots into the setup portal. Swipe right hides it.
class SetupNoticeScreen : public IScreen {
public:
  void setNotice(const String& title, const String& detail, uint16_t accent, bool offerPortal);
  void setOpenPortalCallback(std::function<void()> cb) { _openPortalCb = cb; }

  void onEnter()                             override;
  void draw()                                override;
  void drawIntoSprite(LGFX_Sprite& sp)       override;
  void onVerticalTouch(int32_t x, int32_t y) override;

private:
  template<typename GFX>
  void _render(GFX& gfx);

  String   _title;
  String   _detail;
  uint16_t _accent      = 0xFFE0;  // yellow
  bool     _offerPortal = false;
  bool     _confirm     = false;   // first tap arms, second tap reboots

  std::function<void()> _openPortalCb;

  static constexpr int32_t kBtnTop    = 178;
  static constexpr int32_t kBtnBottom = 232;
};
