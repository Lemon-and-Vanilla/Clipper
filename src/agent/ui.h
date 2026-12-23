// The tray flyout, the popup and the tray icon, drawn in the Lumen style. Plain 2D drawing: no GPU work while a game runs.
#pragma once

#include "../common/base.h"

#include <functional>
#include <optional>
#include <vector>

enum class Light { Idle, Good, Warning, Bad };
uint32_t lightColor(Light light);

void uiStart(HINSTANCE instance);
void uiStop();
HICON trayIcon(Light light);                          // caller destroys it

// "Saved 30 s" in the corner of the game's monitor. Never takes focus and never shows up in recordings.
struct Notice { Light light = Light::Good; std::wstring title, text; int ms = 0; };       // ms 0 = the usual time
void showNotice(const Notice& notice, HMONITOR monitor, std::function<void()> onClick = {});

enum class Icon { None, Film, Folder, Monitor, Window, Settings, Power, Gamepad, Back, Check, Chevron, Warning, Record, Stop };

// The menu, top to bottom. Rows of the same kind next to each other are drawn as one group:
// Segment rows side by side in one track, Choice rows in one box, Tool rows across the bottom.
struct Row {
    enum Kind { Item, Overline, Primary, Segment, Hint, Choice, Tool } kind = Item;
    Icon icon = Icon::None;
    std::wstring text, value;                          // value is shown on the right
    bool selected = false, enabled = true;
    std::function<void()> action;
    bool staysOpen = false;                            // the flyout reloads instead of closing
};
struct FlyoutContent {
    std::wstring title;
    Light light = Light::Idle;
    std::wstring status, detail, problem;
    std::vector<Row> rows;
};
// `content` is asked again whenever the flyout needs refreshing.
void openFlyout(POINT anchor, std::function<FlyoutContent()> content, bool animate);
// Draws the menu into a PNG without showing anything, for checking its look. Returns its height in Lumen pixels.
float flyoutPicture(const FlyoutContent& content, const std::wstring& path, float scale);
void refreshFlyout();
void closeFlyout();
bool flyoutOpen();
