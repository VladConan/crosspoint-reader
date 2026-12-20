#pragma once

#include <cstdint>
#include <string_view>

namespace prompter {
struct Script;
struct Card;

constexpr int MAX_SECTIONS = 32;
constexpr int MAX_MARKS = 256;
constexpr int MAX_DEPTH = 8;

struct Section {
  uint16_t offset;
  char name[44];
};

struct Mark {
  uint16_t offset;
  // Negative values are thousandths of the adjustable document speed.
  int16_t rate;
  uint16_t pauseMs;
  bool accent;
};

struct Directions {
  Mark marks[MAX_MARKS];
  Section sections[MAX_SECTIONS];
  int sectionCount = 0;
  int markCount = 0;
  int baseWpm = 140;
  bool parse(char* input);
  int sectionAt(unsigned offset) const;
  void decorate(const char* text, int start, Card& card) const;
};

struct Timeline {
  struct Entry {
    uint16_t ticks;
    uint16_t tailMs;
  };
  Entry entries[512];

  void compute(const char* text, const Script& script, const Directions* directions, int wpm, bool punctuation);
  uint32_t duration(int page) const { return 10U * entries[page].ticks; }
  uint32_t after(int page, int count) const;
};

// Each call reverses physical rows in place. Both X4 landscape orientations
// share the same horizontal axis in panel memory.
void mirrorRows(uint8_t* bytes, int stride, int height);
}  // namespace prompter
