# Wasteland Wardrobe

F4SE transmog plugin for Fallout 4 (CommonLibF4 + Address Library). Change how your gear looks, slot by slot, or
hide it, while your real gear stays equipped and keeps its stats. Design note: kept outside the repo.

## 2.15
- Fix (Nexus report, confirmed in game): with a weapon drawn, a look change could leave the weapon's fire point on the old weapon model: the muzzle flash came out below the gun, and firing on could crash. The redraw reloads the whole model; the game keeps the fire point as a plain pointer and only fills it when it is empty. Now it is emptied right before the redraw and set again from the new model (the game's own weapon setup, OG 0xE6EE50 / NG-AE ID 2232272) 0.25 s and 1.5 s after the new body is drawn. Redraws also wait (up to 3 s) while someone is mid-shot, swing or draw.
- Fix: a redraw still waiting when a save is loaded no longer runs in the new game.
- Fix: two looks published at the same time can't leave the older one drawn (styles could show unstyled).
- Fix: with FREEZE on, a redraw no longer starts while the last body is still loading.
- Fix: a run-time NPC whose ID now belongs to someone else is not redrawn with the old look (the old look is dropped).
- New (Nexus request): while you type in a Wardrobe box (search, outfit name), other mods' key handlers don't get the keys. Mods that read the keyboard straight from Windows can't be stopped.
- Fix (in-game test): the muzzle flash and its smoke still came out below the gun. The game keeps one MuzzleFlash per equipped weapon (EquippedWeaponData +0x28), made on the first shot and reused; it holds its own reference to the fire node it found then. Now it is freed the way the game frees it with the weapon's data (MuzzleFlash dtor OG 0xFC7180 / NG-AE ID 2236915, byte-checked, then free) before the redraw and at the 0.25 s / 1.5 s passes; the next shot makes a new one on the new model.
- New (in-game test + Nexus report): High Heel System heels after a load / look change. Only when HHS.dll is loaded: its own 3D-loaded listener (TESObjectLoadedEvent sink whose vtable is in HHS.dll) is handed a notice for that person, so HHS re-reads the height from what is drawn (what its MCM "enable player" toggle does). Player and dressed NPCs 2 s after a load, and everyone 1.5 s after their redraw. No settings changed, nobody else hears it.
- Log: "rebuild: ... N fire point(s) cleared", "weapon: ... fire point(s) set from the new model ..., N muzzle flash(es) reset", "hhs: <id> told to re-check heels (...)", "typing: key handler placed at ...", "typing: key .. kept from other mods' key handlers (CHECK ok ...)".

## 2.14
- Fix (Nexus report): after loading a save, a dressed player or NPC could get a weapon that wouldn't fire (or a crash) until it was re-equipped. After a load the wardrobe rebuilt the whole body of everyone it dressed, though the game had already drawn them with their look. Now the hook notes who it drew; after a load only dressed people it did NOT draw are redrawn, 2 s after the loading screen is gone.
- Log: "load: CHECK n dressed: x drawn by the game (no redraw), y redrawn, z not loaded" after each load; every "rebuild:" line says "weapon out" when the weapon was drawn.

## 2.13
- STYLES is the word again (the brush wasn't clear to players). PLUGIN: ALL columns as 2.9; with one plugin picked WORN / NEW / REPLACES at 370 and STYLES at 440, name up to 460 px.
- Help sheet (?): new WORDS IN THE LISTS section (WORN, NEW, REPLACES, STYLES, FULL, EDITS); other lines shortened so it still fits the screen.

## 2.12
- CLOSET / CHANGE list: STYLES is a small amber paintbrush icon (hover says "Has styles"). With one plugin picked the plugin column is gone and WORN / NEW / REPLACES and the brush move to the right edge, so names get about 370-460 px (PLUGIN: ALL layout unchanged apart from the brush).
- OUTFITS: WEAR and OTHER narrower; names a bit wider.

## 2.11
- Fix: the APPLY / DISCARD / BACK box (leaving CLOSET) now takes clicks (it was a Hot clip, which turns mouseChildren off).
- OUTFITS rows: one line (star, name, FULL / EDITS); pointing at an outfit shows a box with every item, styles, hidden areas, missing items and its key.
- OUTFITS buttons: KEY, WEAR and OTHER (a list with SAVE OVER, RENAME, DELETE; SURE? still asked). Names get about 270 px (was ~110).

## 2.10
- CLOSET is a draft on top of WEARING: a click puts an item on (on the character right away), a second click takes it off and that area goes back to what WEARING has (or hidden after CLOSET HIDE ALL). Hovering a drawn draft item previews taking it off.
- Bottom of CLOSET: HIDE ALL (draft only), RESET ALL (draft back to WEARING), APPLY (draft becomes WEARING; lit when there is something to apply).
- Leaving CLOSET with changes not applied (WEARING / OUTFITS tab, Esc, Tab, X, the = / - key, another person) asks APPLY / DISCARD / BACK. Esc on the box = BACK. EDIT LOOKS asks you to APPLY or RESET ALL first. Loading a save, combat or death drop the draft.
- NEW mark (green) on items on in the draft and not applied yet. CHANGES switch: lists only those, from every plugin, ignoring search / plugin / favourites.

## 2.9
- INFO button moved to the far right of every WEARING row (same place on each row), thinner icon.
- Bottom hint lines shortened so nothing is cut off; middle drag mentioned.
- HOLSTERED WEAPONS KEY button is the same width as CHANGE (key shown short, e.g. C+A+H).
- CLOSET list: WORN / REPLACES always in their own column, STYLES always in its own (WORN no longer slides into the STYLES column).

## 2.8
- Reset icon redrawn as a proper round undo arrow (thicker arc, filled head); 2.7's looked like a broken circle.
- Middle mouse held over the character (not the panel) and dragged slides the camera sideways and up / down; FULL /
  UPPER / HEAD put it back.
- WEARING: HIDE ALL beside RESET ALL (look = every slot hidden, kFullHide; a bare body to dress from in CLOSET).
- WEARING: INFO button ("i" in a circle, left of STYLE / the eye) opens a panel with the area's shown and real item
  (name, plugin, form ID, slots, areas, style) and its state. A click on it, Esc, the wheel or another click closes it.

## 2.7
- WEARING lists every body area, one row each (user: arm / leg rows were missing). Rows used to be made per real item,
  so one real item over several areas (outfit + arms + legs) was a single row. An item over several areas now shows on
  each of them (dim on the extra ones; hover box "Covers OUTFIT, LEFT ARM ..."), and the row's mask holds that item's
  slots so eye / CHANGE / reset act on the whole item, as before. CHANGE lists items of the row's own area. OTHER only
  when something is in the odd slots. ALL SLOTS is gone. HOLSTERED WEAPONS stays the last row (user).
- CLOSET with MATCH on: REPLACES mark (orange) on items that would take off something drawn now (shared slots); the
  status line says what ("Replaces: Leather Gloves").

## 2.6
- Tabs: WEARING, CLOSET, OUTFITS, then the person button (user's order).
- WEARING is one line per area (14 rows, was 9 x 3 lines; user approved mockup): AREA | what is drawn now | STYLE |
  eye | CHANGE | round-arrow reset. Pointing at a row shows a box under it (drawn item, "Really wearing: X", slots and
  plugin) and the same in the status line. Hidden rows read "Hidden" in red.
- Fix: every shown item gets a WEARING row. A shown item only got one if a real-item row it overlapped had no shown
  item yet, so pieces put on over one big real item (6 VTAW NightRider pieces -> 2 rows) were missing from the list
  (also after outfit WEAR). The drawing was always right.
- CLOSET: MATCH switch where BACK/DONE was, kept in Outfits.json ("closetMatch", default on): on = a click puts the
  item straight on its own slots, off = the 2.5 slot pop-up asks. WORN mark (light blue) on items drawn on the
  character now (also in CHANGE).
- Fix: hair physics (Faster HDT-SMP) stopped after a redraw that kept the head (hide NECK / OUTFIT) and came back
  after one that rebuilt it (EYES / HEAD) (user report). With FO4FasterHdtSMP (or hdtSMP) loaded every redraw now
  rebuilds the head too (log line at start). Costs a little more time per redraw.
- STYLE list: ALL PIECES switch (session): the picked / previewed style also goes on every other shown piece that has
  a style of the same name in the same group (TYPE / PAINT); "Default" resets theirs. Log: "(+N other piece(s), ALL
  PIECES)".

## 2.5
- CLOSET tab (beside WEARING and OUTFITS; user's design, 2026-11-25): every wearable item in one list, with the same
  search, plugin filter and favourites as CHANGE (the same picker view, `m_closet`, all areas like ANY SLOT). A click
  opens a slot pop-up: every body area with what is there now (shows / wearing / HIDDEN / empty), the item's own area
  marked MATCH and the other areas it covers ALSO COVERS. Clicking one of those (or Enter) puts it on exactly like
  outfit WEAR (`WithItem(look, 0, item)`: shown items and hidden slots it touches are replaced) and the list stays
  open for the next piece. Other areas say "later": putting an item in a slot it doesn't have (layering, slots 54-58)
  needs an engine change and is phase 2. DONE goes to WEARING. Log: "closet:".
- HOLSTERED WEAPONS row: KEY button (on you). Click, press any key (Ctrl / Alt / Shift too); Esc cancels, KEY again
  removes it. In game it hides / shows your holstered weapons (HUD message). Kept in Outfits.json ("holsterHotkey"),
  read by the same key watch as outfit keys; one key does one thing (it moves from an outfit, and back).
- Help sheet a little tighter (it ran past the bottom of the screen).

## 2.4
- Unstarring a favourite item in the item list picked the item instead (user report 2026-11-25; the log showed
  "kept" lines and no save). The filled star's fill sat on the same clip as its hit area, and the game's Flash player
  then missed clicks on the middle of the star, so they went to the row underneath. The filled star is now drawn on
  a child clip (the hit area is the star clip's only fill), and a row click on the star's spot (row x < 28) counts as
  a star click anyway (log: "treated as a star click"). The outfit list stars use the same drawing.

## 2.3
- HOLSTERED WEAPONS row (last row of WEARING, per person, kept in the co-save record HOLS): the eye hides the copies a
  holster mod hangs on the body while a weapon is put away. Classic Holstered Weapons (the one in LoreOut) clones the
  weapon model into a node "VHWWeapon" on its holster nodes WeaponRifleBone / WeaponPistolUp / WeaponMelee1H /
  WeaponMelee2H (or straight on Pelvis / RLeg_Thigh). Those nodes get the game's culled flag (children go with them);
  the weapon in the hands (node "Weapon") is never touched. Checked a few times a second (faster for 3 s after a
  redraw) from the key thread through an F4SE task, not during loading. Names in the ini: [Weapons] HolsterNodes.
  Log: "weapons:".
- Item list: STYLES mark on items that have workbench styles (same test as the STYLE button: StylesOf). Worked out on
  the main thread for the rows on screen and drawn when known; the details go to the log only when the item's STYLE
  list or row asks (quiet mode, no "instance:" lines for the marks).
- Hover preview: no second wait. The mouse rest (HoverPreviewMs) already waits, so the redraw no longer also waits
  RebuildDelayMs (RebuildSoon). About 120 ms faster with the default ini.

## 2.2
- Fewer redraws, so the body blinks less (an OG player reported flicker when changing outfits). Each redraw reloads
  the body and can blink for a frame; the wardrobe redrew more often than it had to.
- Changed() counts only what really differs: hidden slots that changed, shown items added, removed or restyled. Before,
  every shown slot counted, so closing the item list redrew you with nothing changed, and every change with a hat on
  rebuilt the head too.
- A change that is undone before the redraw (rest on an item, move off it) draws nothing: each pending redraw keeps
  what was on screen and compares it with the look when the redraw runs ("rebuild: ... skipped" in the log).
- In the menu a new redraw waits (up to 1 s) until the last body has finished loading.
- No redraw in power armor (looks don't show on the frame), none for looks that are off or empty, and RESET ALL on a
  look that is off draws nothing.
- Closing the menu right after a preview always draws the kept look again (the redraw could be lost if the previous
  frame's one was still queued).
- From a code review; nothing about the camera changed (the wardrobe never redraws on a first/third person switch).

## 2.1
- Hair on NG 1.10.984 and AE 1.11.x: the hair fix from 2.0 now works there too (reported by an AE 1.11.240 player:
  hiding the head slot left a bald head). In NG / AE the worn-slot work is a call, not inlined: the head part display
  function (ID 2200988; AE 0x506460, NG 0x4B2210) calls ID 2201252 (AE 0x51F530, NG 0x4CB280) once, with (actor,
  &slots, bool). That call is swapped for ours: the game's answer, then AdjustHairMask (same as OG). Found at run time:
  exactly one call to that function inside the head part function, and the function must read the inventory list
  ([rcx+0F8h]) near its start; anything else only switches the hair fix off (log WARNING with the bytes). Checked in
  the AE 1.11.240 exe (only caller in the whole exe; slots start at 0; the caller then tests the race's hair slots
  in it). IDs exist in the 1.10.980, 1.10.984 and 1.11.137-1.11.240 libraries; the NG exe was not available, so
  NG is checked by the run-time test only. OG unchanged. Log: "hooks: hair follows what is drawn (site -> function)".

## 2.0
- STYLE button on a row whose item has workbench styles (paints, materials, colours, other models from armor mods
  with a recipe, for example Shadowed, BoS paint on combat armor, VTAW colours). A list by mod slot: rest the mouse on
  a style to try it, click to pick, Default goes back. On real gear it shows a styled copy. Visual only: the real item
  and its mods don't change.
- Styles are kept per body area and per person (co-save LOOK v3; v1 and v2 still load) and saved in outfits
  (Outfits.json v4, "styles" per item). RESET forgets the style. The row says which style is on.
- Log: "styles:" lines when an item's list is worked out, "style:" lines when a styled item is made.
- STYLE list redone (after the first play test): two groups, TYPE (mods that pick another model, like light /
  sturdy / heavy) and PAINT (material swaps and colours). Only what the workbench offers for that item: the mod's
  target keywords (MNAM) are read with the game's own lookup, found at run time in the mod's load function. One
  entry per look (same model, swap and colour), nothing that looks like the default, and no model index the item
  doesn't have. Stat-only slots (linings) are gone.
- Hair (OG): the head part display works out which slots the worn items cover (from the inventory) to hide hair
  under helmets. That answer is now changed to what is drawn: slots of real items that aren't drawn are taken out,
  slots of shown items are added. A hidden real helmet shows the hair again; a shown helmet hides it. Log: "hair:".
  In OG this work is inlined in the head part display function (3FECB0), not a call as in AE: a jump out at 3FEE66
  notes the actor (rbx), a jump out at 3FEF38 changes the slots (rsp+A0) before they are read. Both places are checked
  byte for byte first (checked against the OG 1.10.163 exe); anything else is logged with the bytes found.
- Fix (third build): the target keyword lookup wasn't found in OG (the first build only knew the AE code form), so
  every armor mod in a slot was offered (273 paints on a combat chest, made for other items: no change). The search
  now also knows the OG form (dec / jne in place of cmp 1 / jne) and uses the game's find in place of OG's
  find-or-add. Checked in both exes: OG 2F3730, AE 435430.
- Outfit keys: KEY button on each saved outfit. Click it, then press any key (with Ctrl / Alt / Shift if wanted; Esc
  cancels, KEY again removes it, plain = and - are refused). One outfit per key: a key moves from the outfit that had
  it, and the menu says so. That key wears the outfit on you anywhere in game (as WEAR) and redraws at once, with a
  HUD message; Alt+0 turns your look off / on unless an outfit has it. Not while the wardrobe or EDIT LOOKS is open,
  or while typing. Outfits.json "hotkey" (key code + 0x100 Ctrl, 0x200 Alt, 0x400 Shift) and "hotkeyName". The game
  still sees the key (a favourite or a control on it is used too).
- Known issue (hair): with a shown helmet and no real one, a few headgear items (ones listed as bandanas) still let
  hair clip through. Most helmets hide it. Left for later.
- Fix (fourth build): an outfit key didn't redraw you until the wardrobe was opened (the redraw waited for the menu).
- Log: every style option of an item, with what it changes (model, swap, colour) and its target keywords; "style:"
  lines show the colour index too.
- Fix: with FREEZE on, the camera no longer jumps behind the player for one frame after each redraw.
- Fix (2.0 second build): the menu runs on the UI thread, so styles were never worked out there (no STYLE
  button) and shown items never got their template defaults while the menu was open. Styles are now worked out on
  the main thread and the menu redraws when they are ready; the look is published again on the main thread before
  each redraw, so shown items get their defaults and styles.
- Fallout 4 runs F4SE tasks and menus on changing job threads, so a thread ID can't say "main thread". Items
  (instance data) and styles are now made inside the wardrobe's own F4SE tasks (the rebuild task, a styles task, the
  game-loaded message), which are marked as main-thread work. Fixes shown items without their template data (blue
  bandana red, most vanilla armor pieces not drawn, also in 1.8 / 1.9) and no STYLE button.
- Fix: when another mod already hooks an add-to-biped call site (OG, for example call site A 1BE841), the wardrobe
  calls that mod's hook in place of the game's function (chained, logged) instead of switching itself off.

## 1.9 - first public release (Nexus)
- Release build: the log and the DLL's file details no longer say "test build".
- Fix: the first start could stop the game when the game folder's path has characters the Windows language
  setting can't show (for example Chinese letters on an English Windows). Paths in the log are written as UTF-8.

## 1.9 - test build
Fixes from the 1.8 code review (items 1-6):
- Saving outfits no longer crashes on item names that aren't valid UTF-8 (bad bytes are replaced; any save error
  only logs a line).
- FREEZE: closing the wardrobe after opening it from your own free camera (tfc) lets time run again.
- Loading a save (or a new game) during EDIT LOOKS gives the field of view and FREEZE back.
- The FREEZE / LIGHT bar is added to LooksMenu from F4SE's UI task queue.
- EDIT LOOKS watchdog: if the wardrobe doesn't open again within 3 s after LooksMenu closes, the held NPC is let go
  and the camera, FREEZE and light are given back.
- NG / AE: an ID missing from the Address Library switches the wardrobe off with a log line instead of closing the
  game.

## 1.8 - test build (not for release)
- Shown items look like the real thing: an item made by the game gets its object template's defaults (OBTS), such
  as a material swap (the blue bandana is the red bandana's model with a blue swap) or another addon. Shown items
  used to be drawn bare, so these came out in the base colour. Now each shown item gets instance data made with
  BGSMod::Template::Items::CreateInstanceDataForObjectAndExtra (default template, once per item, on the main thread,
  kept for the session) and is drawn with it.

## 1.7 - test build (not for release)
- NG (1.10.984) and AE (1.11.x) support, untested in game. OG keeps its fixed 1.10.163 addresses. On NG / AE the
  functions come from Address Library IDs (NG and AE share them; found in 1.11.240, all present in 1.10.984's
  library, where add-to-biped is at 0x40E880 as F4OS also has it) and each call site is the one call to
  add-to-biped inside the function its ID names, found at run time. NG / AE have 3 call sites (OG's C and D are one
  function there). Anything unexpected switches the wardrobe off and says why in the log.
- Bone sizes on NG / AE: the game's per-item check is built into the body-sizing function there, so its "is this
  item worn" call is replaced: hidden or replaced real items don't size the body. Shown items don't add their own
  bone sizes there (they do on OG).

## 1.6 - test build (not for release)
- Outfits: SAVE OVER on each outfit (SURE? asks first) saves the current look into it, keeping its name, type and
  star. Saving with a typed name that already exists asks first too (it used to replace it without asking).
- ? (top right, next to LIGHT): a help sheet with the keys, camera, tabs and buttons. A click on it, ? or Esc closes it.
- ALL AREAS is now called ALL SLOTS.
- SAVE CHANGES is now SAVE EDITS ONLY (tag EDITS); the help sheet says what each save does.
- EDIT LOOKS: the mouse wheel zooms too (over the character's side of the screen, or anywhere with right mouse held;
  seen with a low-level mouse hook that is on only while the wardrobe camera runs in LooksMenu, and the wheel is
  then kept from LooksMenu). FREEZE and LIGHT carry on into LooksMenu, with FREEZE / LIGHT buttons top left of
  LooksMenu (added to LooksMenu's own clip; a click there that LooksMenu takes as "sculpt" is undone with its
  Cancel, as in LooksMenu Search). FREEZE there lets time run while you click or type and stops it 0.6 s after.
  Whatever is set in LooksMenu stays when the wardrobe comes back.

## 1.5 - test build (not for release)
- RESET ALL (next to ALL AREAS, shown only when the look has changes): clears the whole look of the person being
  dressed, so every area shows the real gear again. Saved outfits are not touched.
- Hiding a row that shows a transmogged item and then showing it again brings that item back (it used to fall back
  to the real gear). Remembered for the session, per person; CHANGE, RESET, RESET ALL or WEAR on that area forget it.

## 1.4 - test build (not for release)
- Bone sizes follow what is drawn: some outfits (Vault 111 suit, VTAW...) carry ARMA bone scale modifiers that make
  arms / legs / spine bigger. The game takes them from the first worn item that has any (OG fn `0x5C2980`, replaced by
  our own copy after checking its first bytes). For an actor with a look, shown items are tried first and hidden or
  replaced real items are passed over, so a hidden Vault suit no longer leaves thick arms and seams on the body or on
  the outfit shown instead. Stats and effects still come only from what is really equipped.
- WEAR on the OUTFITS tab stays on OUTFITS.
- EDIT LOOKS keeps the wardrobe's camera on while LooksMenu is open (no more first person): right mouse drag turns
  and moves up / down, Page Up / Page Down closer / further; the character is framed on the left
  (`LooksCameraLeft=1`). The reopened wardrobe takes the camera back; it is given back to the game when it's all
  done. With LooksMenu Orbit Camera installed, that mod drives the camera instead (as in 1.3).

## 1.3 - test build (not for release)
- EDIT LOOKS (top right): closes the wardrobe and opens LooksMenu on the same character (console `slm`, the NPC is
  also made the console's selected reference so LooksMenu Orbit Camera, Nexus 111554, circles them). When LooksMenu
  closes, the wardrobe opens again on that character (`ReopenAfterLooks=1`). LooksMenu is asked only once the
  wardrobe and its camera are gone; an NPC stays held still until the wardrobe is back (or let go if it can't be).
  Needs LooksMenu (f4ee.dll); NPC edits follow LooksMenu's own rules (it edits the NPC's base record).
- NPC looks are matched by form ID in the hook, so an NPC who unloads and comes back keeps the look; looks of unloaded
  NPCs and run-time (FF) NPCs are written to the co-save (LOOK v2, with the NPC's name to catch reused FF IDs).
- Safety: the light is only ever deleted if it is a run-time ref of the vanilla light we placed (found by comparing
  the cell's lights before and after placing); it is placed again when the person being dressed changes. A save made
  while the wardrobe is open records the light and the held NPC (STAG record) and both are cleaned up on load.
- Closing from the hotkey or a load is done in the menu's own update (not from a task). FREEZE waits for the body
  of the actor being rebuilt only. Free camera that was already on (tfc) is left on when the wardrobe closes.

## 1.2 - test build (not for release)
- LIGHT opens a dropdown (OFF / CAMERA / TOP / SIDE).
- FREEZE lets time run only until the game has rebuilt the body (seen in the hook), plus FreezeRedrawMs (150).
- The WHO button shows the character's name (your character's name for you) with a dropdown arrow.
- Favourite items: a star on each picker row, FAVOURITES filter; stored in Outfits.json ("favouriteItems").

## 1.1 - test build (not for release)
- `-` opens the wardrobe on the NPC you look at (not hostile, fighting, dead or in power armor); their AI is held
  still while it is open (SetRestrained). WHO dropdown: you, companions, people nearby (about 30 m), dressed NPCs.
  Looks are kept per actor in the co-save.
- Rows: eye button hides / shows, CHANGED / HIDDEN tags with a coloured bar, RESET only on edited rows, leftover
  hidden slots fold into their area's row, ALL AREAS shows hands / ring / extra slots / back too.
- Picker: an item is listed on the row of its main body area only (ANY SLOT lists everything); plugin dropdown with
  its own filter and item counts; scroll bar.
- Outfits: SAVE FULL LOOK (everything visible; wearing it hides all real gear) or SAVE CHANGES (as in 1.0); star
  to favourite (sorted to the top).
- LIGHT (CAMERA / TOP / SIDE / OFF; a Fallout4.esm light placed and removed with the menu, brightness in the ini)
  and FREEZE (stops time, runs it for a moment on every change so gear redraws).
- = / - always toggle the menu (only the hotkey thread reads them).

## 1.0 - test build (not for release)
Fallout 4 OG 1.10.163 (NG 1.10.984 and AE 1.11.x from 1.7, untested).
- `=` opens the wardrobe: what you wear per body area, with CHANGE (any wearable item in the load order, search +
  plugin filter, hover to preview), HIDE and RESET per row; LOOK ON/OFF; an OUTFITS tab to save, wear, rename and
  delete outfits (`Data\F4SE\Plugins\WastelandWardrobe\Outfits.json`, shared by all characters, items stored as
  plugin + form ID).
- The game keeps running; the free camera faces you (drag to turn, wheel to zoom, FULL / UPPER / HEAD). Everything
  is put back when the menu closes (camera, first person, HUD, input).
- The look in use is kept in the save (F4SE co-save, plugin + form ID per item).
- Engine: replaces the game's four calls that put a worn armor on the body (OG `0x332AC0`, called from `0x1BE841`,
  `0x5B93A1`, `0x421B38`, `0x4288D0`), each checked before it is patched. Real playable armor touching a hidden slot
  or a shown item's slot is skipped; shown items are added right after the skin. Power armor: nothing changes.
- The menu movie `Interface\WastelandWardrobe.swf` is an empty AS3 movie made by `tools/make_swf.py`; all controls
  are created from the DLL.
- Log: `Documents\My Games\Fallout4\F4SE\WastelandWardrobe.log`.

Build: `xmake` with CommonLibF4 (Dear-Modding-FO4 fork) at `lib/commonlibf4`; CI does this.
License: GPL-3.0-or-later. Author: JohnDongSilvers.
