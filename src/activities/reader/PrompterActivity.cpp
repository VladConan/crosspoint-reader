#include "PrompterActivity.h"

#if FREEINK_DEVICE_X4 && !defined(OMIT_FONTS)
#include <Arduino.h>
#include <EpdFontData.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <FsHelpers.h>
#include <HalMemory.h>
#include <HalStorage.h>
#include <I18n.h>
#include <Memory.h>

#include "CrossPointSettings.h"
#include "fontIds.h"

namespace {
constexpr int FONT = NOTOSANS_18_FONT_ID;
constexpr int SCALES[] = {288, 352, 408};
constexpr int HOLD_MS = 750;
constexpr size_t RADIO_RESERVE = 54 * 1024;
constexpr int FOOTER_FONT = prompter::STATUS_FONT_ID;
constexpr size_t HEAP_RESERVE = 56 * 1024;

bool canAllocate(size_t bytes, size_t extraReserve = 0) {
  const auto heap = HalMemory::getInternalHeap();
  return heap.largestBlockBytes >= bytes && heap.freeBytes >= bytes + HEAP_RESERVE + extraReserve;
}
}  // namespace

const char* PrompterActivity::load() {
  HalFile file;
  if (!Storage.openFileForRead("PROMPT", path.c_str(), file)) return tr(STR_FILE_OPEN_FAILED);
  const uint64_t fileBytes = file.fileSize64();
  if (fileBytes > prompter::MAX_BYTES) return tr(STR_PROMPTER_LIMIT);
  const size_t size = static_cast<size_t>(fileBytes);
  if (!size) return tr(STR_EMPTY_FILE);
  if (!canAllocate(size + 1)) return tr(STR_MEMORY_ERROR);
  text = makeUniqueNoThrow<char[]>(size + 1);
  if (!text) return tr(STR_MEMORY_ERROR);
  if (file.read(text.get(), size) != static_cast<int>(size)) return tr(STR_FILE_OPEN_FAILED);
  if (!prompter::normalize(text.get(), size)) return tr(STR_PROMPTER_UTF8);
  if (FsHelpers::hasPrompterExtension(path)) {
    directions = makeUniqueNoThrow<prompter::Directions>();
    if (!directions) return tr(STR_MEMORY_ERROR);
    if (!directions->parse(text.get())) return tr(STR_PROMPTER_INVALID);
    playback.setWpm(directions->baseWpm);
    punctuation = true;
  }
  if (!text[0]) return tr(STR_EMPTY_FILE);
  if (!layout(fontSize)) return tr(STR_PROMPTER_LIMIT);
  return nullptr;
}

bool PrompterActivity::layout(int size) {
  fontSize = size;
  lineHeight = renderer.getLineHeight(FONT) * SCALES[size] / 256;
  const auto measure = [this](uint32_t cp) { return advance(cp); };
  if (!script.index(text.get(), width, measure, cards[0])) return false;
  retime();
  return true;
}

void PrompterActivity::retime() { timeline.compute(text.get(), script, directions.get(), playback.wpm(), punctuation); }

void PrompterActivity::resizeText(uint32_t now) {
  const int offset = script.offsets[page];
  const int previous = fontSize;
  if (!layout((previous + 1) % 3)) layout(previous);
  const auto* start = script.offsets;
  const int target = static_cast<int>(std::upper_bound(start, start + script.count, offset) - start) - 1;
  prepared = -1;
  selectPage(target, now);
}

int PrompterActivity::adjacentSection(bool forward) const {
  if (!directions || !directions->sectionCount) return page;
  const auto* start = script.offsets;
  const int current = script.offsets[page];
  const int section = directions->sectionAt(current);
  if (forward) {
    for (int i = section + 1; i < directions->sectionCount; ++i) {
      const int offset = directions->sections[i].offset;
      if (offset > current && offset < script.offsets[script.count])
        return static_cast<int>(std::lower_bound(start, start + script.count, offset) - start);
    }
    return page;
  }
  for (int i = section; i >= 0; --i) {
    const int offset = directions->sections[i].offset;
    if (offset < current) return static_cast<int>(std::lower_bound(start, start + script.count, offset) - start);
  }
  return 0;
}

// The built-in Cyrillic group needs a large contiguous temporary allocation.
// Warm the script before allocating the optional strip, then check every
// bitmap because the decompressor falls back past its page glyph limit.
bool PrompterActivity::prepareFont() const {
  const auto it = renderer.getFontMap().find(FONT);
  if (!decompressor || it == renderer.getFontMap().end()) return false;
  const auto& family = it->second;
  if (decompressor->prewarmCache(family.getData(EpdFontFamily::BOLD), text.get()) != 0) return false;
  const auto* p = reinterpret_cast<const unsigned char*>(text.get());
  while (*p) {
    const auto cp = utf8NextCodepoint(&p);
    if (cp == ' ' || cp == '\n') continue;
    EpdGlyph scratch;
    GlyphBitmapSource source;
    const auto* glyph = family.getGlyph(cp, scratch, EpdFontFamily::BOLD, &source);
    if (!glyph || !renderer.getGlyphBitmap(source, glyph)) return false;
  }
  return HalMemory::getInternalHeap().freeBytes >= HEAP_RESERVE;
}

void PrompterActivity::onEnter() {
  Activity::onEnter();
  RenderLock lock(*this);
  previousOrientation = renderer.getOrientation();
  renderer.setOrientation(SETTINGS.orientation == CrossPointSettings::LANDSCAPE_CCW
                              ? GfxRenderer::LandscapeCounterClockwise
                              : GfxRenderer::LandscapeClockwise);
  int top, right, bottom;
  renderer.getOrientedViewableTRBL(&top, &right, &bottom, &left);
  const int margin = renderer.getScreenWidth() / 32;
  left += margin;
  width = renderer.getScreenWidth() - left - right - margin;
  const int footerHeight = renderer.getLineHeight(FOOTER_FONT);
  footerY = renderer.getScreenHeight() - bottom - footerHeight - footerHeight / 3;
  headerY = top + footerHeight / 3;
  bodyY = headerY + footerHeight;
  bodyRows = footerY - footerHeight - bodyY;

  auto* manager = renderer.getFontCacheManager();
  decompressor = manager ? manager->getDecompressor() : nullptr;
  if (decompressor) decompressor->clearCache();
  error = load();
  if (!error && !prepareFont()) error = tr(STR_MEMORY_ERROR);
  if (error) {
    text.reset();
    if (decompressor) decompressor->clearCache();
  } else {
    const size_t bytes = static_cast<size_t>(renderer.getDisplayWidthBytes()) * bodyRows;
    if (bytes && canAllocate(bytes, SETTINGS.ble.enabled ? RADIO_RESERVE : 0))
      nextInk = makeUniqueNoThrow<uint8_t[]>(bytes);
    selectPage(0, millis());
    const auto heap = HalMemory::getInternalHeap();
    LOG_DBG("PROMPT", "cards=%d ink=%u free=%u largest=%u", script.count, nextInk ? static_cast<unsigned>(bytes) : 0,
            static_cast<unsigned>(heap.freeBytes), static_cast<unsigned>(heap.largestBlockBytes));
  }
  lock.unlock();
  requestUpdate();
}

void PrompterActivity::onExit() {
  // Clean the destination frame on manual exit without showing a white frame first.
  if (page >= 0 && (playback.state() != prompter::State::Done || pendingClean == prompter::Clean::Full))
    renderer.promoteNextRefresh(HalDisplay::FULL_REFRESH);
  directions.reset();
  nextInk.reset();
  if (decompressor) decompressor->clearCache();
  text.reset();
  renderer.setOrientation(previousOrientation);
  Activity::onExit();
}

int PrompterActivity::advance(uint32_t cp) const {
  int32_t fp;
  int top;
  if (!renderer.getCodepointMetrics(FONT, cp, EpdFontFamily::BOLD, fp, top)) return 0;
  return fp4::toPixel(fp * SCALES[fontSize] / 256);
}

void PrompterActivity::prepare(int index) {
  auto& card = cards[index % 2];
  card.layout(text.get() + script.offsets[index], width, [this](uint32_t cp) { return advance(cp); });
  if (directions) directions->decorate(text.get(), script.offsets[index], card);
}

void PrompterActivity::selectPage(int index, uint32_t now) {
  if (page >= 0 && page != index) refresh.turn();
  page = index;
  checkPause = page + 1 < script.count && timeline.entries[page].tailMs > 0;
  if (prepared != page) {
    prepared = -1;
    prepare(page);
  }
  playback.beginCard(timeline.duration(page), now);
}

void PrompterActivity::loop() {
  using Button = MappedInputManager::Button;
  using prompter::State;
  if (mappedInput.wasReleased(Button::Back)) {
    finish();
    return;
  }
  if (error || !shown.load()) return;
  const bool toggle = mappedInput.wasReleased(Button::Confirm);
  const bool leftKey = mappedInput.wasReleased(Button::Left);
  const bool rightKey = mappedInput.wasReleased(Button::Right);
  const bool remote = mappedInput.hasRemoteClick();
  const bool previous = mappedInput.wasReleased(Button::PageBack) || (remote && leftKey);
  const bool next = mappedInput.wasReleased(Button::PageForward) || (remote && rightKey);
  const bool mirror = mappedInput.wasLongPressed(Button::Left, HOLD_MS);
  const bool resize = mappedInput.wasLongPressed(Button::Right, HOLD_MS);
  const bool punctuationKey = mappedInput.wasLongPressed(Button::Confirm, HOLD_MS);
  const bool backSection = mappedInput.wasLongPressed(Button::PageBack, HOLD_MS);
  const bool nextSection = mappedInput.wasLongPressed(Button::PageForward, HOLD_MS);
  const auto tick = millis();
  const bool counting = playback.state() == State::Countdown;
  const auto tail = timeline.entries[page].tailMs;
  const bool inPause = playback.state() == State::Playing && checkPause && playback.remaining(tick) <= tail;
  if (!toggle && !previous && !next && !mirror && !resize && !punctuationKey && !leftKey && !rightKey && !backSection &&
      !nextSection && !inPause && !playback.due(tick) && (!counting || playback.countdown(tick) == displayedCount))
    return;

  RenderLock lock(*this);
  const uint32_t now = millis();
  if (toggle) {
    if (playback.state() == State::Done) selectPage(0, now);
    playback.toggle(now);
    if (playback.state() == State::Paused) pendingClean = prompter::Clean::Intermediate;
  } else if (mirror) {
    mirrored = !mirrored;
  } else if (resize) {
    resizeText(now);
  } else if (nextSection || backSection) {
    const int target = adjacentSection(nextSection);
    if (target == page) return;
    selectPage(target, now);
  } else if (previous || next) {
    const int target = page + (next ? 1 : -1);
    if (target < 0 || target >= script.count) return;
    selectPage(target, now);
  } else if (leftKey || rightKey || punctuationKey) {
    if (punctuationKey)
      punctuation = !punctuation;
    else
      playback.setWpm(playback.wpm() + (rightKey ? 10 : -10));
    retime();
    playback.retime(timeline.duration(page), now, tail);
  } else if (playback.due(now)) {
    if (page + 1 < script.count)
      selectPage(page + 1, now);
    else {
      playback.finish();
      pendingClean = prompter::Clean::Full;
    }
  } else if (inPause) {
    checkPause = false;
    if (!refresh.canCleanInPause(playback.remaining(now), tail)) return;
    pendingClean = prompter::Clean::Intermediate;
  } else if (!counting) {
    return;
  }
  // A concurrent adjustment must not strand a countdown on zero.
  if (counting) playback.startAfterCountdown(now);
  displayedCount = playback.countdown(now);
  lock.unlock();
  requestUpdate();
}

void PrompterActivity::drawBody(int index) const {
  const auto& card = cards[index % 2];
  const int scale = SCALES[fontSize];
  // Move the text a few pixels between cards to avoid repeatedly driving the same rows.
  const int dx = (index % 3 - 1) * 5;
  const int dy = ((index + 1) % 3 - 1) * 4;
  const int baseline =
      bodyY + (bodyRows - card.rows * lineHeight) / 2 + renderer.getFontAscenderSize(FONT) * scale / 256 + dy;
  for (int i = 0; i < card.used; ++i) {
    const auto& g = card.glyphs[i];
    const int x = left + (width - card.widths[g.row]) / 2 + g.x + dx;
    const int y = baseline + lineHeight * g.row;
    const int pixels = renderer.drawScaledCodepoint(FONT, g.code, EpdFontFamily::BOLD, x, y, scale);
    if (g.accent && pixels > 0) renderer.drawLine(x, y + 7, x + pixels - 1, y + 7, 2, true);
  }
}

void PrompterActivity::drawStatus() const {
  using prompter::State;
  const auto state = playback.state();
  const char* title = tr(STR_PROMPTER);
  if (directions) {
    const int s = directions->sectionAt(script.offsets[page]);
    if (s >= 0) title = directions->sections[s].name;
  }
  if (state == State::Ready && !page) title = tr(STR_PROMPTER_HINT);
  if (renderer.getTextWidth(FOOTER_FONT, title) <= width) renderer.drawCenteredText(FOOTER_FONT, headerY, title);

  char line[128];
  if (state == State::Countdown) {
    snprintf(line, sizeof(line), "%s  %d", tr(STR_PROMPTER_START_IN), displayedCount);
  } else {
    const auto total = (playback.remaining(millis()) + timeline.after(page, script.count) + 999) / 1000;
    const char* label = state == State::Playing  ? tr(STR_PROMPTER_RUNNING)
                        : state == State::Paused ? tr(STR_PROMPTER_PAUSE)
                        : state == State::Done   ? tr(STR_PROMPTER_AGAIN)
                                                 : tr(STR_PROMPTER_PLAY);
    snprintf(line, sizeof(line), "%s   %d/%d   %d %s%s   %02u:%02u", label, page + 1, script.count, playback.wpm(),
             tr(STR_PROMPTER_WPM), punctuation ? " +" : "", static_cast<unsigned>(total / 60),
             static_cast<unsigned>(total % 60));
  }
  renderer.drawCenteredText(FOOTER_FONT, footerY, line);
}

void PrompterActivity::drawFooter() const {
  if (page + 1 < script.count) {
    char line[128];
    script.cue(text.get(), page + 1, line, sizeof(line));
    if (*line && renderer.getTextWidth(FOOTER_FONT, line) <= width)
      renderer.drawCenteredText(FOOTER_FONT, footerY - renderer.getLineHeight(FOOTER_FONT), line);
  }
  drawStatus();
}

void PrompterActivity::prepareNext() {
  if (page + 1 == script.count) {
    prepared = -1;
    return;
  }
  if (prepared == page + 1) return;
  prepare(page + 1);
  if (nextInk) {
    const int physicalY = renderer.getOrientation() == GfxRenderer::LandscapeClockwise
                              ? renderer.getScreenHeight() - bodyY - bodyRows
                              : bodyY;
    renderer.beginStripTarget(nextInk.get(), physicalY, bodyRows);
    renderer.clearScreen();
    drawBody(page + 1);
    renderer.endStripTarget();
  }
  prepared = page + 1;
}

void PrompterActivity::render(RenderLock&&) {
  if (page < 0 && !error) return;
  renderer.setRenderMode(GfxRenderer::BW);
  renderer.clearScreen();
  if (error) {
    renderer.drawCenteredText(FOOTER_FONT, renderer.getScreenHeight() / 2, error);
  } else {
    if (nextInk && prepared == page)
      renderer.writeFramebufferRegion(0, bodyY, renderer.getScreenWidth(), bodyRows, nextInk.get());
    else
      drawBody(page);
    drawFooter();
    if (mirrored)
      prompter::mirrorRows(renderer.getWriteTarget(), renderer.getDisplayWidthBytes(), renderer.getScreenHeight());
  }
  // Rendering and the queue can eat into a scripted break. Commit the
  // cleaning cycle only if the time left at the panel transfer still fits.
  const bool cleanRequested = pendingClean == prompter::Clean::Intermediate && !error;
  const bool manual = cleanRequested && playback.state() == prompter::State::Paused;
  const bool timed = cleanRequested && playback.state() == prompter::State::Playing &&
                     refresh.canCleanInPause(playback.remaining(millis()), timeline.entries[page].tailMs);
  const auto clean = refresh.choose(pendingClean == prompter::Clean::Full, manual, timed);
  const auto mode = clean == prompter::Clean::Full           ? HalDisplay::FULL_REFRESH
                    : clean == prompter::Clean::Intermediate ? HalDisplay::HALF_REFRESH
                                                             : HalDisplay::FAST_REFRESH;
  pendingClean = prompter::Clean::Fast;
  const uint32_t start = millis();
  renderer.displayBuffer(mode);
  if (mode == HalDisplay::HALF_REFRESH) refresh.measured(millis() - start);
  if (!error) {
    prepareNext();
    shown.store(true);
  }
}
#endif
