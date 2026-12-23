# The port's settings in the game's own pause menu (plan and findings)

User wish (2026-12-01): the port's settings (FPS counter, 30/60 fps, dynamic resolution, shadow size, ...) as rows in the
game's own options, not an overlay; no button remapping (the Wii U layout fits); minimal at first.

## The game's menu (symbols from the RPX)
`UI::ScenePause` builds each options screen in C++ (`SetupScreenVideoAndUI` 028C8A9C, `SetupScreenAudio`,
`SetupScreenControls`, `SetupScreenExtras`, ...). Video and UI, in order:
1. `TieredListBox::GetListBox(this+0x270, param)` 0278A6FC -> the screen's `UI::ListBox`
2. `ListBox::BeginUpdate` 02761D44, `ListBox::ClearItems` 027604C4
3. per row `ListBox::AddItem(const wchar* label, void* user, style)` 02760C6C (style 0x10: a cycler row, 0x0D: a
   button); labels from `WLocalize(L"Video_and_UI_Settings", L"LocID_UISET_...", "Localization\\Loc_SMI")` 021043F8
4. `ListBox::EndUpdate` 02761FB4
5. per cycler row: `ListBox::GetListItem(i)` 027610B8 -> item; item vtable(+0x208) slot 0x28C -> the
   `UI::ListItemMenuCycler`; its values: `TArray<MenuCyclerData>` at +0x22C (`Empty` 028C5074, `AddZeroedItem(&array,
   &data)` 028C5180); `MenuCyclerData` = { TString<wchar> text (+0, ctor 02847794, dtor 02845C60), int value (+0xC) };
   selection index at +0x24C (`SetSelectionIndex` 0278950C; vtable slot 0x294 sets it in the game's code);
   change signal at +0x238 (`SignalWrap::Connect` 028AA5A4 to a ScenePause slot)
Rows: Calibrate, Interaction Markers, Tutorial Messages, Scoring Feedback, Crosshair Hit, HUD Auto Hide, Radar.

## Plan
- Hook `SetupScreenVideoAndUI`; while it runs, a hook on `ListBox::EndUpdate` adds the port's rows first (labels in
  guest memory, `mem_default_alloc`), then after it the port fills their values the way the game does (no Connect:
  the port reads +0x24C itself each frame and applies a change).
- Settings persist in env.txt (the line is rewritten), and apply at once where the runtime allows (FPS counter,
  30/60 fps, dynamic resolution); others (shadow size) at the next start, said in the row's text.

## The cheats (SCBL_CHEATS=1, 2026-12-23)
- The settings page gets a button row "CHEATS" (style 0x0D, user data: the address of option number 0x1A, by which
  `PerformPauseOption` 028C9AE0 opens the Extras page). It is added in the `ListBox::EndUpdate` hook, known by the return
  address 028C706C in `SetupScreenSettings`.
- `SetupScreenExtras` 028C95EC is hooked like Video and UI. In a mission the game's own rows are cleared first (the game
  offers Extras only on the plane); on the plane its five rows stay, eleven with the cheats'.
- What each cheat sets in the game: the head of `runtime/src/scbl/cheats.cpp`.
- A row's user data is read as an option number when A is pressed on it: the port's rows hold one that does not exist.
