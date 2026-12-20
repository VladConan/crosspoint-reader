#pragma once

// Only the prompter has timed, recurring updates. Its loop serializes input
// with display work under RenderLock after the first card has been shown.
constexpr bool remoteClickAccepted(bool shown, bool timedReader, bool rendering, bool queued) {
  return shown && (timedReader || (!rendering && !queued));
}

// Whether a Bluetooth remote's page or chapter turn may reach the book in front, as a device key
// would: never while the page is still on its way to the panel, and never while a toolbar, panel
// or end-of-book menu over the page owns the device keys.
constexpr bool remoteTurnAccepted(const bool pageShown, const bool rendering, const bool inputOverPage) {
  return pageShown && !rendering && !inputOverPage;
}
