#include <gtest/gtest.h>

#include <string>

#include "Prompter.h"
#include "TeleprompterScript.h"
#include "builtinFonts/notosans_18_bold.h"

namespace {
int measure(uint32_t cp) {
  const auto& font = notosans_18_bold;
  for (const auto& interval : notosans_18_boldIntervals) {
    if (cp >= interval.first && cp <= interval.last) {
      return fp4::toPixel(font.glyph[interval.offset + cp - interval.first].advanceX * 352 / 256);
    }
  }
  return 1;
}

int unit(uint32_t) { return 1; }

TEST(Prompter, NormalizesUtf8AndPreservesBoundaries) {
  char text[] = "\xEF\xBB\xBF  Первая\tфраза \r\n \r\n Вторая строка \n";
  ASSERT_TRUE(prompter::normalize(text, strlen(text)));
  EXPECT_STREQ(text, "Первая фраза\nВторая строка");
  char separators[] = "Первая\n\u2003\n\u200b\nВторая\u2009фраза\nдо\uFFFDпосле";
  ASSERT_TRUE(prompter::normalize(separators, strlen(separators)));
  EXPECT_STREQ(separators, "Первая\nВторая фраза\nдо\uFFFDпосле");
  char empty[] = " \n\t";
  EXPECT_TRUE(prompter::normalize(empty, strlen(empty)));
  EXPECT_STREQ(empty, "");
  char truncated[] = "bad\xf0\x81";
  EXPECT_FALSE(prompter::normalize(truncated, strlen(truncated)));
  char binary[] = "a\0b";
  EXPECT_FALSE(prompter::normalize(binary, 3));
}

TEST(Prompter, CyrillicUsesActualBuiltinAdvancesAndCueStopsAtCardBoundary) {
  const char* text =
      "Пока я договариваю фразу, мне уже нужно видеть начало следующей.\nЕщё одна фраза для камеры.\nФинал";
  prompter::Card card;
  prompter::Script script;
  ASSERT_TRUE(script.index(text, 720, measure, card));
  ASSERT_EQ(script.count, 3);
  const auto* next = card.layout(text, 720, measure);
  EXPECT_EQ(card.words, 10);
  EXPECT_EQ(next, text + script.offsets[1]);
  for (int i = 0; i < card.used; ++i) {
    const auto g = card.glyphs[i];
    ASSERT_LT(g.row, card.rows);
    EXPECT_LE(g.x + measure(g.code), card.widths[g.row]);
    EXPECT_LE(card.widths[g.row], 720);
  }
  char cue[80];
  script.cue(text, 1, cue, sizeof(cue));
  EXPECT_STREQ(cue, "Ещё одна фраза");
  script.cue(text, 2, cue, sizeof(cue));
  EXPECT_STREQ(cue, "Финал");
  script.cue(text, 1, cue, 4);
  EXPECT_STREQ(cue, "");
}

TEST(Prompter, CombiningAcutePreservesNextLetterPosition) {
  prompter::Card card;
  ASSERT_EQ(measure(0x301), 0);
  card.layout("за\u0301мок", 720, measure);
  ASSERT_EQ(card.used, 6);
  EXPECT_EQ(card.glyphs[2].code, 0x301U);
  EXPECT_EQ(card.glyphs[2].x, card.glyphs[3].x);
}

TEST(Prompter, WrapsWholeWordsAndLimitsCardLength) {
  prompter::Card card;
  auto* next = card.layout("aa bbb ccc ddd eee", 4, unit);
  EXPECT_STREQ(next, "eee");
  EXPECT_EQ(card.words, 4);
  EXPECT_EQ(card.widths[0], 2);
  EXPECT_EQ(card.widths[3], 3);
  next = card.layout("1 2 3 4 5 6 7 8 9 10 11 12 13 14", 90, unit);
  EXPECT_STREQ(next, "13 14");
  EXPECT_EQ(card.words, 12);
}

TEST(Prompter, ArbitraryLongTokensNeverLoseACharacterOrStall) {
  std::string text, expected;
  for (int n = 1; n < 36; ++n) {
    for (int i = 0; i < n; ++i) text += "я";
    text += n % 3 == 0 ? '\n' : ' ';
  }
  text += std::string(501, 'x');
  for (char c : text) {
    if (c != ' ' && c != '\n') expected += c;
  }
  for (int width : {1, 2, 7, 10, 27, 180}) {
    prompter::Card card;
    std::string seen;
    auto* p = text.c_str();
    while (*p) {
      const auto* next = card.layout(p, width, unit);
      ASSERT_GT(next, p);
      ASSERT_GT(card.words, 0);
      ASSERT_LE(card.rows, prompter::ROWS);
      ASSERT_LE(card.used, prompter::MAX_GLYPHS);
      for (int i = 0; i < card.used; ++i) {
        EXPECT_LT(card.glyphs[i].x, width);
        utf8AppendCodepoint(card.glyphs[i].code, seen);
      }
      p = next;
    }
    EXPECT_EQ(seen, expected);
  }
}

TEST(Prompter, RefusesOversizedIndex) {
  prompter::Script script;
  prompter::Card card;
  std::string text;
  for (int i = 0; i < prompter::MAX_CARDS; ++i) text += "a\n";
  ASSERT_TRUE(script.index(text.c_str(), 20, unit, card));
  EXPECT_EQ(script.count, prompter::MAX_CARDS);
  text += "b";
  EXPECT_FALSE(script.index(text.c_str(), 20, unit, card));
}

TEST(Prompter, CountdownPauseAndTempoPreserveRemainingFraction) {
  using prompter::State;
  prompter::Playback clock;
  clock.beginCard(5000, 0);
  EXPECT_EQ(clock.state(), State::Ready);
  clock.toggle(1000);
  EXPECT_EQ(clock.countdown(1000), 3);
  EXPECT_EQ(clock.countdown(2000), 2);
  clock.toggle(2100);
  EXPECT_FALSE(clock.running());
  clock.toggle(2500);
  EXPECT_EQ(clock.countdown(4500), 1);
  clock.startAfterCountdown(5500);
  EXPECT_FALSE(clock.due(10499));
  EXPECT_TRUE(clock.due(10500));
  clock.beginCard(5000, 11000);
  clock.toggle(13500);
  EXPECT_FALSE(clock.due(19000));
  clock.setWpm(60);
  clock.retime(10000, 19000);
  clock.toggle(20000);
  EXPECT_FALSE(clock.due(24999));
  EXPECT_TRUE(clock.due(25000));
  clock.finish();
  EXPECT_EQ(clock.state(), State::Done);
  EXPECT_FALSE(clock.running());
  clock.setWpm(220);
  EXPECT_EQ(clock.wpm(), 200);
}

TEST(Prompter, WrapsMillisAndNeverSkipsOnLateTick) {
  prompter::Playback clock;
  const uint32_t start = UINT32_MAX - 200;
  clock.beginCard(1000, start - 3000);
  clock.toggle(start - 3000);
  clock.startAfterCountdown(start);
  EXPECT_FALSE(clock.due(start + 999));
  EXPECT_TRUE(clock.due(start + 1000));
  clock.beginCard(5000, start + 4000);
  EXPECT_FALSE(clock.due(start + 8999));
  EXPECT_TRUE(clock.due(start + 9000));
}

TEST(Prompter, ParsesSectionsPacingPausesAndAccents) {
  char text[] =
      "---\nbase_wpm: 120\ntitle: Дубль\n---\n# Тест\n## Старт\nПервый **короткий** кадр. Второй уже тут!\n[pause:3s]\n"
      "## [Дальше|100WPM|Calm]\n[slow]И ещё фраза[/slow]\n### Финал\n[150WPM]Вот и всё[/150WPM] [pause:500ms]";
  ASSERT_TRUE(prompter::normalize(text, strlen(text)));
  prompter::Directions plan;
  ASSERT_TRUE(plan.parse(text));
  EXPECT_STREQ(text, "Первый короткий кадр.\nВторой уже тут!\nИ ещё фраза\nВот и всё");
  EXPECT_EQ(plan.baseWpm, 120);
  EXPECT_EQ(plan.sectionCount, 3);
  EXPECT_STREQ(plan.sections[1].name, "Дальше");
  prompter::Card card;
  prompter::Script script;
  prompter::Timeline times;
  ASSERT_TRUE(script.index(text, 730, measure, card));
  ASSERT_EQ(script.count, 4);
  EXPECT_EQ(plan.sectionAt(script.offsets[2]), 1);
  times.compute(text, script, &plan, 120, true);
  EXPECT_EQ(times.duration(0), 1740);
  EXPECT_EQ(times.duration(1), 4500);
  EXPECT_EQ(times.duration(2), 2250);
  EXPECT_EQ(times.duration(3), 1700);
  EXPECT_EQ(times.after(0, 4), 8450);
  card.layout(text, 730, measure);
  plan.decorate(text, 0, card);
  EXPECT_FALSE(card.glyphs[5].accent);
  EXPECT_TRUE(card.glyphs[6].accent);
  EXPECT_FALSE(card.glyphs[14].accent);
  times.compute(text, script, &plan, 60, false);
  EXPECT_EQ(times.duration(0), 3000);
  EXPECT_EQ(times.duration(2), 2250);
}

TEST(Prompter, HandlesSlashEscapesDecimalPausesAndNestedSpeed) {
  char text[] = "Test one two / [fast][slow]Два три четыре[/slow][/fast] // Улица 4/5 и \\[текст\\] [pause:1.5s]";
  prompter::Directions plan;
  ASSERT_TRUE(plan.parse(text));
  EXPECT_STREQ(text, "Test one two\nДва три четыре\nУлица 4/5 и [текст]");
  prompter::Script script;
  prompter::Card card;
  prompter::Timeline times;
  ASSERT_TRUE(script.index(text, 730, measure, card));
  ASSERT_EQ(script.count, 3);
  times.compute(text, script, &plan, 120, false);
  EXPECT_EQ(times.duration(0), 1800);
  EXPECT_EQ(times.duration(1), 2100);
  EXPECT_EQ(times.duration(2), 3500);
}

TEST(Prompter, RejectsBrokenOrOversizedCommands) {
  for (std::string input : {"---\nbase_wpm: 0\n---\nX", "---\nbase_wpm: 120", "hello [pause:99999s]", "x [pause:bad]",
                            "[fast]x[/slow]", "[pause:3s"}) {
    prompter::Directions plan;
    EXPECT_FALSE(plan.parse(input.data()));
  }
  std::string many;
  for (int i = 0; i <= prompter::MAX_SECTIONS; ++i) many += "## Тема\nТекст\n";
  prompter::Directions plan;
  EXPECT_FALSE(plan.parse(many.data()));
}

TEST(Prompter, StandaloneClosingTagKeepsBreakOnPreviousCard) {
  char text[] = "[slow]one two\n[/slow]\n[pause:3s]\nnext words";
  prompter::Directions plan;
  prompter::Card card;
  prompter::Script script;
  prompter::Timeline times;
  ASSERT_TRUE(plan.parse(text));
  ASSERT_TRUE(script.index(text, 730, unit, card));
  ASSERT_EQ(script.count, 2);
  times.compute(text, script, &plan, 120, false);
  EXPECT_EQ(times.entries[0].tailMs, 3000);
  EXPECT_EQ(times.entries[1].tailMs, 0);
  EXPECT_EQ(times.duration(0), 4250);
  EXPECT_EQ(times.duration(1), 1000);
}

TEST(Prompter, SpeedChangeOnlyScalesSpeech) {
  prompter::Playback clock;
  clock.beginCard(9000, 0);
  clock.toggle(0);
  clock.startAfterCountdown(3000);
  clock.retime(8140, 8900, 3000);
  EXPECT_GT(clock.remaining(8900), 3000u);
  const auto end = 8900 + clock.remaining(8900);
  clock.retime(9000, end - 2000, 3000);
  EXPECT_EQ(clock.remaining(end - 2000), 2000u);
  EXPECT_EQ(clock.remaining(end), 0u);
}

TEST(Prompter, CleansAtTheEndAndOnlyInLongEnoughBreaks) {
  prompter::RefreshPolicy policy;
  using prompter::Clean;
  for (int i = 0; i < 5; ++i) {
    policy.turn();
    EXPECT_EQ(policy.choose(false, false, false), Clean::Fast);
  }
  EXPECT_FALSE(policy.canCleanInPause(4000, 3000));
  EXPECT_FALSE(policy.canCleanInPause(2300, 3000));
  EXPECT_TRUE(policy.canCleanInPause(2900, 3000));
  EXPECT_EQ(policy.choose(false, false, true), Clean::Intermediate);
  policy.measured(2800);
  EXPECT_FALSE(policy.canCleanInPause(2800, 3000));
  for (int i = 0; i < 4; ++i) policy.turn();
  EXPECT_FALSE(policy.canCleanInPause(3000, 3000));
  EXPECT_TRUE(policy.canCleanInPause(3500, 4000));
  EXPECT_EQ(policy.choose(false, true, false), Clean::Intermediate);
  EXPECT_EQ(policy.choose(true, false, false), Clean::Full);
}

TEST(Prompter, MirrorsBothBytesAndBitsWithoutCrossingRows) {
  uint8_t pixels[] = {0x10, 0x08, 0x30, 0x00, 0x02, 0x80};
  prompter::mirrorRows(pixels, 3, 2);
  EXPECT_EQ(pixels[0], 0x0c);
  EXPECT_EQ(pixels[1], 0x10);
  EXPECT_EQ(pixels[2], 0x08);
  EXPECT_EQ(pixels[3], 0x01);
  EXPECT_EQ(pixels[4], 0x40);
  EXPECT_EQ(pixels[5], 0x00);
  prompter::mirrorRows(pixels, 3, 2);
  EXPECT_EQ(pixels[0], 0x10);
  EXPECT_EQ(pixels[5], 0x80);
}
}  // namespace
