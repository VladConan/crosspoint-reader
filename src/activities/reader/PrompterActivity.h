#pragma once

#include <atomic>

#include "Prompter.h"
#include "TeleprompterScript.h"
#include "activities/Activity.h"

class FontDecompressor;

class PrompterActivity final : public Activity {
 public:
  PrompterActivity(GfxRenderer& renderer, MappedInputManager& input, std::string path)
      : Activity("Prompter", renderer, input), path(std::move(path)) {}
  void onEnter() override;
  void onExit() override;
  void loop() override;
  void render(RenderLock&& lock) override;
  bool acceptsRemoteInput() const override { return shown.load(); }
  bool preventAutoSleep() override { return playback.running(); }

 private:
  std::string path;
  FontDecompressor* decompressor = nullptr;
  std::unique_ptr<char[]> text;
  std::unique_ptr<uint8_t[]> nextInk;
  std::unique_ptr<prompter::Directions> directions;
  std::atomic<bool> shown{false};
  prompter::Timeline timeline;
  prompter::RefreshPolicy refresh;
  prompter::Clean pendingClean = prompter::Clean::Fast;
  prompter::Script script;
  prompter::Playback playback;
  prompter::Card cards[2];
  GfxRenderer::Orientation previousOrientation = GfxRenderer::Portrait;
  const char* error = nullptr;
  int page = -1;
  int prepared = -1;
  int fontSize = 1;
  int displayedCount = 0;
  int bodyRows = 0;
  int headerY = 0;
  bool mirrored = false;
  bool punctuation = false;
  bool checkPause = false;
  int left = 0;
  int width = 0;
  int bodyY = 0;
  int lineHeight = 0;
  int footerY = 0;

  const char* load();
  bool prepareFont() const;
  int advance(uint32_t cp) const;
  void prepare(int index);
  void selectPage(int index, uint32_t now);
  void drawBody(int index) const;
  bool layout(int size);
  void resizeText(uint32_t now);
  void retime();
  int adjacentSection(bool forward) const;
  void drawStatus() const;
  void drawFooter() const;
  void prepareNext();
};
