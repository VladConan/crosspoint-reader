#include "TeleprompterScript.h"

#if FREEINK_DEVICE_X4 || !defined(ARDUINO)
#include <Utf8.h>

#include <algorithm>
#include <cstring>

#include "Prompter.h"

namespace prompter {
namespace {
using View = std::string_view;
View trim(View s) {
  while (!s.empty() && s.front() == ' ') s.remove_prefix(1);
  while (!s.empty() && s.back() == ' ') s.remove_suffix(1);
  return s;
}

bool matches(View a, View b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    const char c = a[i];
    if ((c >= 'A' && c <= 'Z' ? c + 32 : c) != b[i]) return false;
  }
  return true;
}

int number(View s) {
  if (s.empty()) return -1;
  int n = 0;
  for (const char c : s) {
    if (c < '0' || c > '9' || n > 60000) return -1;
    n = n * 10 + c - '0';
  }
  return n;
}

int speed(View s) {
  if (s.size() > 3 && matches(s.substr(s.size() - 3), "wpm")) s.remove_suffix(3);
  const int n = number(trim(s));
  return n >= 30 && n <= 600 ? n : 0;
}

int pauseTime(View s) {
  if (s.size() < 2) return -1;
  if (matches(s.substr(s.size() - 2), "ms")) return number(s.substr(0, s.size() - 2));
  if (s.back() != 's' && s.back() != 'S') return -1;
  s.remove_suffix(1);
  const size_t dot = s.find('.');
  const int seconds = number(s.substr(0, dot));
  if (seconds < 0 || seconds > 60) return -1;
  if (dot == View::npos) return seconds * 1000;
  s.remove_prefix(dot + 1);
  const int fraction = number(s);
  if (fraction < 0 || s.size() > 3) return -1;
  return seconds * 1000 + fraction * (s.size() == 1 ? 100 : s.size() == 2 ? 10 : 1);
}

bool stop(View word) {
  while (!word.empty()) {
    if (word.ends_with("»") || word.ends_with("”"))
      word.remove_suffix(word.ends_with("»") ? 2 : 3);
    else if (word.back() == '"' || word.back() == ')' || word.back() == ']')
      word.remove_suffix(1);
    else
      break;
  }
  return word.ends_with('.') || word.ends_with('!') || word.ends_with('?') || word.ends_with("…");
}

enum class Pace : uint8_t { None, Slow, Fast, Slower, Faster, Normal, Absolute };
Pace paceFor(View tag) {
  if (matches(tag, "slow")) return Pace::Slow;
  if (matches(tag, "fast")) return Pace::Fast;
  if (matches(tag, "xslow")) return Pace::Slower;
  if (matches(tag, "xfast")) return Pace::Faster;
  if (matches(tag, "normal")) return Pace::Normal;
  if (tag.size() > 3 && matches(tag.substr(tag.size() - 3), "wpm")) return Pace::Absolute;
  return Pace::None;
}

class Parser {
  Directions& plan;
  char* text;
  size_t used = 0;
  int segmentRate = -1000;
  int blockRate = -1000;
  int rate = -1000;
  struct Frame {
    int16_t rate;
    Pace pace;
  };
  Frame stack[MAX_DEPTH];
  int depth = 0;
  int accent = 0;
  bool stars = false;
  bool front = false;
  bool first = true;
  bool separating = false;
  int factors[4] = {800, 1250, 600, 1500};

  bool mark(int delay = 0) {
    const uint16_t at = static_cast<uint16_t>(delay && used ? used - 1 : used);
    if (plan.markCount >= MAX_MARKS) return false;
    // A standalone closing tag may already point at the next phrase.
    // The following pause still belongs to the preceding newline.
    int index = plan.markCount++;
    while (index > 0 && plan.marks[index - 1].offset > at) {
      plan.marks[index] = plan.marks[index - 1];
      --index;
    }
    plan.marks[index] = {at, static_cast<int16_t>(rate), static_cast<uint16_t>(delay), stars || accent > 0};
    return true;
  }

  void newline() {
    separating = false;
    if (used && text[used - 1] != '\n') text[used++] = '\n';
  }

  bool pause(int ms) {
    if (ms < 0 || ms > 60000) return false;
    newline();
    return !ms || mark(ms);
  }

  bool header(View s, bool block) {
    newline();
    if (s.starts_with('[') && s.ends_with(']')) {
      s.remove_prefix(1);
      s.remove_suffix(1);
    }
    View name = trim(s.substr(0, s.find('|')));
    if (name.empty() || plan.sectionCount == MAX_SECTIONS) return false;
    auto& section = plan.sections[plan.sectionCount++];
    section.offset = static_cast<uint16_t>(used);
    size_t n = std::min(name.size(), sizeof(section.name) - 1);
    while (n < name.size() && (static_cast<unsigned char>(name[n]) & 0xC0) == 0x80) --n;
    memcpy(section.name, name.data(), n);
    section.name[n] = 0;
    if (!block) segmentRate = -1000;
    blockRate = segmentRate;
    while (s.find('|') != View::npos) {
      s.remove_prefix(s.find('|') + 1);
      const int value = speed(trim(s.substr(0, s.find('|'))));
      if (value) blockRate = value;
    }
    if (!block) segmentRate = blockRate;
    depth = accent = 0;
    stars = false;
    rate = blockRate;
    return mark();
  }

  bool command(View tag) {
    const bool close = tag.starts_with('/');
    if (close) tag.remove_prefix(1);
    const size_t colon = tag.find(':');
    const auto key = trim(tag.substr(0, colon));
    if (matches(key, "pause")) return colon != View::npos && pause(pauseTime(trim(tag.substr(colon + 1))));
    const auto pace = paceFor(key);
    if (pace != Pace::None) {
      if (close) {
        if (!depth || stack[depth - 1].pace != pace) return false;
        rate = stack[--depth].rate;
      } else {
        if (depth == MAX_DEPTH) return false;
        stack[depth++] = {static_cast<int16_t>(rate), pace};
        if (pace == Pace::Absolute) {
          rate = speed(key);
          if (!rate) return false;
        } else if (pace == Pace::Normal) {
          rate = -1000;
        } else {
          const int factor = factors[static_cast<int>(pace) - 1];
          const int adjusted = rate * factor / 1000;
          rate = rate < 0 ? std::clamp(adjusted, -8000, -50) : std::clamp(adjusted, 30, 600);
        }
      }
      return mark();
    }
    if (matches(key, "emphasis") || matches(key, "stress") || matches(key, "highlight") || matches(key, "loud")) {
      accent = std::max(0, accent + (close ? -1 : 1));
      return mark();
    }
    // Other TPS delivery hints carry no spoken words on this monochrome reader.
    return true;
  }

  bool metadata(View line) {
    if (line == "---") {
      front = false;
      return true;
    }
    const auto colon = line.find(':');
    if (colon == View::npos) return true;
    const auto key = trim(line.substr(0, colon));
    auto value = trim(line.substr(colon + 1));
    value = trim(value.substr(0, value.find('#')));
    if (key == "base_wpm") {
      const int n = number(value);
      if (n < 60 || n > 200) return false;
      plan.baseWpm = n;
    }
    const auto pace = paceFor(key);
    if (pace >= Pace::Slow && pace <= Pace::Faster) {
      const bool minus = value.starts_with('-');
      if (minus || value.starts_with('+')) value.remove_prefix(1);
      const int offset = number(value);
      if (offset < 0 || offset > (minus ? 95 : 300)) return false;
      factors[static_cast<int>(pace) - 1] = 1000 + (minus ? -10 : 10) * offset;
    }
    return true;
  }

  bool parseLine(View line) {
    if (first && line == "---") {
      front = true;
      return true;
    }
    if (front) return metadata(line);
    if (line.starts_with("### ")) return header(line.substr(4), true);
    if (line.starts_with("## ")) return header(line.substr(3), false);
    if (line.starts_with("# ")) return true;
    while (!line.empty()) {
      char c = line.front();
      line.remove_prefix(1);
      if (c == ' ') {
        separating = true;
        continue;
      }
      if (c == '[') {
        const auto end = line.find(']');
        if (end == View::npos || !command(trim(line.substr(0, end)))) return false;
        line.remove_prefix(end + 1);
        continue;
      }
      if (c == '*') {
        if (line.starts_with('*')) line.remove_prefix(1);
        stars = !stars;
        if (!mark()) return false;
        continue;
      }
      if (c == '/' && (separating || !used || text[used - 1] == '\n')) {
        const bool twice = line.starts_with('/');
        if (line.size() == static_cast<size_t>(twice) || line[twice] == ' ') {
          if (twice) line.remove_prefix(1);
          if (!pause(twice ? 600 : 300)) return false;
          continue;
        }
      }
      if (c == '\\' && !line.empty() && View("[]*/\\|").find(line.front()) != View::npos) {
        c = line.front();
        line.remove_prefix(1);
      }
      if (separating && used && text[used - 1] != '\n') {
        const bool end = stop(View(text, used));
        text[used++] = end ? '\n' : ' ';
      }
      separating = false;
      text[used++] = c;
    }
    newline();
    return true;
  }

 public:
  Parser(Directions& plan, char* text) : plan(plan), text(text) {}
  bool run() {
    View rest(text);
    while (!rest.empty()) {
      auto line = rest.substr(0, rest.find('\n'));
      rest.remove_prefix(std::min(line.size() + 1, rest.size()));
      if (!parseLine(line)) return false;
      first = false;
    }
    if (used && text[used - 1] == '\n') --used;
    text[used] = 0;
    return !front;
  }
};
}  // namespace

bool Directions::parse(char* input) {
  sectionCount = markCount = 0;
  baseWpm = 140;
  return Parser(*this, input).run();
}

int Directions::sectionAt(unsigned offset) const {
  int i = sectionCount - 1;
  while (i >= 0 && sections[i].offset > offset) --i;
  return i;
}

void Directions::decorate(const char* text, int start, Card& card) const {
  int cursor = 0;
  bool accent = false;
  for (int i = 0; i < card.used; ++i) {
    while (text[start] == ' ') ++start;
    while (cursor < markCount && marks[cursor].offset <= start) accent = marks[cursor++].accent;
    card.glyphs[i].accent = accent;
    const auto* p = reinterpret_cast<const unsigned char*>(text + start);
    utf8NextCodepoint(&p);
    start = static_cast<int>(reinterpret_cast<const char*>(p) - text);
  }
}

void Timeline::compute(const char* text, const Script& script, const Directions* plan, int wpm, bool punctuation) {
  static_assert(MAX_CARDS == 512);
  int rate = -1000;
  int cursor = 0;
  for (int i = 0; i < script.count; ++i) {
    const auto end = script.offsets[i + 1];
    uint32_t ms = 0, tail = 0;
    int word = -1;
    int lastStop = 0;
    for (int j = script.offsets[i]; j < end; ++j) {
      while (plan && cursor < plan->markCount && plan->marks[cursor].offset <= j) {
        const auto& m = plan->marks[cursor++];
        rate = m.rate;
        tail = std::min<uint32_t>(60000, tail + m.pauseMs);
      }
      if (text[j] != ' ' && text[j] != '\n' && word < 0) {
        word = j;
        const int effective = rate > 0 ? rate : std::clamp(-rate * wpm / 1000, 30, 600);
        ms += 60000U / effective;
      }
      if (word >= 0 && (text[j] == ' ' || text[j] == '\n' || j + 1 == end)) {
        const View token(text + word, j - word + (text[j] != ' ' && text[j] != '\n'));
        lastStop =
            punctuation
                ? (stop(token) ? 240 : (token.ends_with(',') || token.ends_with(';') || token.ends_with(':') ? 120 : 0))
                : 0;
        ms += lastStop;
        word = -1;
      }
    }
    // Closing tags and a trailing pause can follow the final spoken byte.
    if (i + 1 == script.count && plan) {
      while (cursor < plan->markCount) tail = std::min<uint32_t>(60000, tail + plan->marks[cursor++].pauseMs);
    }
    if (tail) ms -= lastStop;
    entries[i] = {static_cast<uint16_t>((std::max<uint32_t>(1000, ms + tail) + 5) / 10), static_cast<uint16_t>(tail)};
  }
}

uint32_t Timeline::after(int page, int count) const {
  uint32_t total = 0;
  for (int i = page + 1; i < count; ++i) total += duration(i);
  return total;
}

void mirrorRows(uint8_t* bytes, int stride, int height) {
  const auto reverse = [](uint8_t x) {
    x = ((x & 0x55) << 1) | ((x >> 1) & 0x55);
    x = ((x & 0x33) << 2) | ((x >> 2) & 0x33);
    return static_cast<uint8_t>((x << 4) | (x >> 4));
  };
  for (int y = 0; y < height; ++y, bytes += stride) {
    for (int a = 0, b = stride - 1; a <= b; ++a, --b) {
      const auto tmp = reverse(bytes[a]);
      bytes[a] = reverse(bytes[b]);
      bytes[b] = tmp;
    }
  }
}
}  // namespace prompter
#endif
