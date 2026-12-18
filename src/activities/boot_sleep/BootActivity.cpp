#include "BootActivity.h"

#include <GfxRenderer.h>
#include <I18n.h>

#include "fontIds.h"
#include "images/ZubWordmark.h"

void BootActivity::onEnter() {
  Activity::onEnter();

  const auto pageHeight = renderer.getScreenHeight();

  renderer.clearScreen();
  zub::drawWordmark(renderer);
  renderer.drawCenteredText(SMALL_FONT_ID, pageHeight / 2 + zub::WORDMARK_HEIGHT / 2 + 12, tr(STR_BOOTING));
  renderer.drawCenteredText(SMALL_FONT_ID, pageHeight - 30, zub::VERSION);
  renderer.displayBuffer();
}
