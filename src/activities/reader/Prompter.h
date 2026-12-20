#pragma once

#include <Utf8.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace prompter {
// Dedicated renderer alias for the existing built-in Ubuntu 12 face.
// The configurable UI font may be SD-backed or too tall for a four-row card.
constexpr int STATUS_FONT_ID = 0x545053;  // TPS
constexpr size_t MAX_BYTES = 16 * 1024;
constexpr int MAX_CARDS = 512;
constexpr int ROWS = 4;
constexpr int MAX_WORDS = 12;
constexpr int MAX_GLYPHS = 128;

// The caller owns size + 1 bytes. Collapse separators in place so offsets always
// point to a complete UTF-8 character and a single newline ends a phrase.
inline bool normalize(char* text, size_t size) {
  text[size] = 0;
  if (memchr(text, 0, size)) return false;
  const auto* p = reinterpret_cast<const unsigned char*>(text);
  char* out = text;
  char separator = 0;
  while (*p) {
    const auto* start = p;
    const auto cp = utf8NextCodepoint(&p);
    if (cp == REPLACEMENT_GLYPH && (p - start != 3 || memcmp(start, "\xEF\xBF\xBD", 3))) return false;
    if (cp == 0xFEFF || cp == 0xAD || (cp >= 0x200B && cp <= 0x200F) || (cp >= 0x202A && cp <= 0x202E) ||
        (cp >= 0x2060 && cp <= 0x206F))
      continue;
    if (cp == '\n' || cp == '\r' || cp == 0x85 || cp == 0x2028 || cp == 0x2029) {
      separator = '\n';
    } else if (cp <= ' ' || cp == 0xA0 || cp == 0x1680 || (cp >= 0x2000 && cp <= 0x200A) || cp == 0x202F ||
               cp == 0x205F || cp == 0x3000) {
      if (!separator) separator = ' ';
    } else {
      if (out != text && separator) *out++ = separator;
      separator = 0;
      memmove(out, start, p - start);
      out += p - start;
    }
  }
  *out = 0;
  utf8ComposeNfcInPlace(text);
  return true;
}

struct Card {
  struct Glyph {
    uint32_t code;
    uint16_t x;
    uint8_t row;
    bool accent = false;
  };
  Glyph glyphs[MAX_GLYPHS];
  int used;
  int rows;
  int words;
  int widths[ROWS];

  // Retry a word on the next row before splitting it. Even an unbroken
  // token longer than a whole card must make progress without losing bytes.
  template <typename Measure>
  const char* layout(const char* text, int width, const Measure& measure) {
    const auto* p = reinterpret_cast<const unsigned char*>(text);
    used = words = 0;
    rows = 1;
    widths[0] = 0;
    const int space = measure(' ');
    while (*p && *p != '\n' && words < MAX_WORDS && used < MAX_GLYPHS) {
      const auto* start = p;
      const int before = used;
      int x = widths[rows - 1];
      if (x) x += space;
      while (*p && *p != ' ' && *p != '\n' && used < MAX_GLYPHS) {
        const auto* pos = p;
        const auto cp = utf8NextCodepoint(&p);
        const int advance = measure(cp);
        if (x && x + advance > width) {
          const bool retry = widths[rows - 1] != 0;
          if (retry) {
            used = before;
            p = start;
          } else {
            widths[rows - 1] = x;
            p = pos;
          }
          if (rows == ROWS) break;
          widths[rows++] = 0;
          x = 0;
          continue;
        }
        glyphs[used++] = {cp, static_cast<uint16_t>(x), static_cast<uint8_t>(rows - 1)};
        x += advance;
      }
      if (used == before) break;
      ++words;
      widths[rows - 1] = x;
      if (*p != ' ') break;
      ++p;
    }
    if (*p == '\n') ++p;
    return reinterpret_cast<const char*>(p);
  }
};

struct Script {
  uint16_t offsets[MAX_CARDS + 1];
  int count = 0;

  template <typename Measure>
  bool index(const char* text, int width, const Measure& measure, Card& scratch) {
    count = 0;
    const char* p = text;
    while (*p) {
      if (count == MAX_CARDS) return false;
      offsets[count++] = static_cast<uint16_t>(p - text);
      p = scratch.layout(p, width, measure);
    }
    offsets[count] = static_cast<uint16_t>(p - text);
    return true;
  }

  void cue(const char* text, int page, char* out, size_t capacity) const {
    const char* p = text + offsets[page];
    const char* end = text + offsets[page + 1];
    size_t bytes = 0;
    for (int word = 0; word < 3 && p < end; ++word) {
      while (p < end && *p != ' ' && *p != '\n') ++p;
      const size_t n = p - (text + offsets[page]);
      if (n >= capacity) break;
      bytes = n;
      if (p < end) ++p;
    }
    memcpy(out, text + offsets[page], bytes);
    out[bytes] = 0;
  }
};

enum class State { Ready, Countdown, Playing, Paused, Done };

class Playback {
  uint32_t started = 0;
  uint32_t elapsed = 0;
  uint32_t duration = 0;
  State phase = State::Ready;
  int speed = 120;

  uint32_t played(uint32_t now) const { return elapsed + (phase == State::Playing ? now - started : 0); }

 public:
  int wpm() const { return speed; }
  void setWpm(int value) { speed = std::clamp(value, 60, 200); }
  State state() const { return phase; }
  bool running() const { return phase == State::Playing || phase == State::Countdown; }
  uint32_t remaining(uint32_t now) const { return duration - std::min(duration, played(now)); }
  bool due(uint32_t now) const { return phase == State::Playing && !remaining(now); }
  int countdown(uint32_t now) const {
    return phase == State::Countdown ? 3 - static_cast<int>(std::min(3U, static_cast<unsigned>((now - started) / 1000)))
                                     : 0;
  }
  void beginCard(uint32_t ms, uint32_t now) {
    duration = ms;
    elapsed = 0;
    if (phase != State::Playing) phase = State::Ready;
    started = now;
  }

  void retime(uint32_t ms, uint32_t now, uint32_t pauseMs = 0) {
    const uint32_t consumed = std::min(duration, played(now));
    // WPM changes affect speech only. The scripted break keeps its wall time.
    const uint32_t before = duration - pauseMs;
    const uint32_t after = ms - pauseMs;
    elapsed = consumed >= before ? after + (consumed - before) : static_cast<uint64_t>(consumed) * after / before;
    duration = ms;
    if (phase != State::Countdown) started = now;
  }

  void toggle(uint32_t now) {
    elapsed = std::min(duration, played(now));
    started = now;
    switch (phase) {
      case State::Ready:
        phase = State::Countdown;
        break;
      case State::Countdown:
        phase = State::Ready;
        break;
      case State::Playing:
        phase = State::Paused;
        break;
      case State::Paused:
        phase = State::Playing;
        break;
      case State::Done:
        break;
    }
  }

  void startAfterCountdown(uint32_t now) {
    if (phase != State::Countdown || countdown(now)) return;
    started = now;
    phase = State::Playing;
  }
  void finish() {
    elapsed = duration;
    phase = State::Done;
  }
};

enum class Clean { Fast, Intermediate, Full };

class RefreshPolicy {
  static constexpr uint32_t CLEAN_BUDGET_MS = 2400;
  uint32_t reserveMs = CLEAN_BUDGET_MS;
  int turns = 0;

 public:
  void turn() {
    if (turns < 3) ++turns;
  }
  bool canCleanInPause(uint32_t remaining, uint32_t tail) const {
    return turns >= 3 && remaining <= tail && remaining >= reserveMs;
  }
  Clean choose(bool finished, bool manualPause, bool timedPause) {
    if (finished) {
      turns = 0;
      return Clean::Full;
    }
    if (timedPause || (manualPause && turns >= 3)) {
      turns = 0;
      return Clean::Intermediate;
    }
    return Clean::Fast;
  }
  void measured(uint32_t ms) { reserveMs = std::max(reserveMs, ms + 400); }
};
}  // namespace prompter
