// Wasteland Wardrobe - shared declarations (GPL-3.0-or-later, see LICENSE)
#pragma once

#include <F4SE/F4SE.h>
#include <RE/Fallout.h>

#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "version.h"

namespace ww
{
	// ------------------------------------------------------------------ logging
	void LogLine(const char * fmt, ...);
#define _MESSAGE(...) ::ww::LogLine(__VA_ARGS__)

	// ------------------------------------------------------------------ settings (WastelandWardrobe.ini, read again on every menu open)
	struct Settings
	{
		int   hotkey = VK_OEM_PLUS;	// = key
		int   npcHotkey = VK_OEM_MINUS;	// - key (main row; Place Everywhere uses the numpad minus)
		bool  logCalls = false;	// one log line per armor the game puts on the player (slow, for testing)
		bool  camera = true;	// turn the camera to face you while the menu is open
		bool  hideHUD = true;
		int   rebuildDelayMs = 120;	// wait this long after the last change before redrawing (hover preview)
		int   hoverDelayMs = 200;	// how long the mouse rests on an item before it is previewed
		int   fontSize = 15;
		float cameraFOV = 55.0F;
		float lightBrightness = 1.0F;	// LIGHT button
		float lightRadius = 450.0F;
		int   freezeRedrawMs = 150;	// FREEZE: how long time runs after the gear is redrawn
		bool  reopenAfterLooks = true;	// EDIT LOOKS: the wardrobe opens again when LooksMenu closes
		bool  looksCameraLeft = true;	// EDIT LOOKS: the wardrobe's camera frames the character on the left
		bool  showEmptySlots = true;	// Chinese build: WEARING lists every slot (false: only slots with something in them)
		bool  fixSlotConflict = true;	// Chinese build: wearing an item over a hidden slot takes the old one off
	};
	extern Settings              g_set;
	extern std::filesystem::path g_dllDir;	// Data\F4SE\Plugins
	extern std::atomic<DWORD>    g_mainThread;
	extern std::atomic<bool>     g_redrawHead;	// 2.6: always rebuild the head on a redraw (FSMP hair physics needs it)	// the thread F4SE tasks run on (set when the data is ready)
	// 2.0: Fallout 4 runs its frame work (F4SE tasks, menus) on changing job threads, so "the main thread" can't be told
	// by thread ID. Code that makes items (instance data, styles) runs inside our own F4SE tasks, marked with this.
	struct MainWork
	{
		MainWork();
		~MainWork();
	};
	bool OnMain();
	void LoadSettings();
	void InstallEquipFix();	// Chinese build (equipfix.cpp)
	void EquipFixHold(std::uint32_t ms);	// ignore equip events for a while (loading)

	// ------------------------------------------------------------------ text helpers
	std::string Lower(std::string_view utf8);	// lower case for search (all languages)
	std::string Trim(std::string s);
	std::string FormName(RE::TESForm * form);
	std::string FileName(RE::TESForm * form);	// plugin the form comes from ("" if none)
	std::string FormLabel(RE::TESForm * form);	// "name" 0001234 (plugin), for the log
	std::string SlotList(std::uint32_t mask);	// "33,36" (CK slot numbers)
	RE::TESObjectARMO * AsArmor(RE::TESForm * form);

	// slots: bit i = CK slot 30 + i
	constexpr std::uint32_t Slot(int ck) { return 1u << (ck - 30); }
	// hair / head slots: a change here needs a rebuild that includes the head (hair under hats)
	constexpr std::uint32_t kHeadSlots = Slot(30) | Slot(31) | Slot(32) | Slot(46) | Slot(47) | Slot(48) | Slot(49) | Slot(52);

	// ------------------------------------------------------------------ form keys (plugin + local ID), load order proof
	struct FormKey
	{
		std::string   plugin;
		std::uint32_t local = 0;
	};
	bool                KeyOf(RE::TESForm * form, FormKey & out);
	RE::TESForm *       FormOf(const FormKey & key);
	RE::TESObjectARMO * ArmorOf(const FormKey & key);

	// ------------------------------------------------------------------ looks
	// 2.0: a style is an armor mod (OMOD) that only changes how an item looks: a paint, a material, a colour, another
	// model. It is what you pick at the armor workbench, here picked for a shown item (visual only).
	using StyleMod = RE::BGSMod::Attachment::Mod;

	// A look: real gear touching a hidden slot or a slot of a shown item is not drawn; shown items are drawn as if worn.
	struct Look
	{
		bool                             enabled = true;	// false = real gear shown (look kept for later)
		std::uint32_t                    hide = 0;
		std::vector<RE::TESObjectARMO *> show;
		// 2.0: styles picked for shown items (one per mod slot, sorted by slot); an item not here has its defaults.
		// Entries for items not shown now are kept (hiding a row and showing it again keeps the style) but not saved.
		std::map<RE::TESObjectARMO *, std::vector<StyleMod *>> styles;

		std::uint32_t                   ShowMask() const;
		bool                            Empty() const { return hide == 0 && show.empty(); }
		const std::vector<StyleMod *> * StyleOf(RE::TESObjectARMO * a) const;	// nullptr = defaults
		void                            DropUnusedStyles();	// keep styles of shown items only
	};

	// Looks are kept per actor, by the reference's form ID (the player is 0x14), and written to the co-save. An NPC
	// that is unloaded keeps its look and shows it again when it comes back. Run-time NPCs (FF......) are kept with
	// their name, so a reused ID on someone else is noticed and dropped.
	constexpr std::uint32_t kPlayerID = 0x14;
	Look                       GetLook(std::uint32_t refID);	// copy (empty look if none)
	void                       SetLook(std::uint32_t refID, const Look & look, const char * why);	// use + draw it (rebuild queued)
	void                       PreviewLook(std::uint32_t refID, const Look * look);	// draw this for now (nullptr = back to the kept look)
	void                       RebuildSoon();	// 2.3: hover previews already waited for the mouse to rest: redraw on the next frame
	std::vector<std::uint32_t> DressedIDs();	// NPCs with a look (not the player)
	void                       PruneLooks(const char * why);	// drop looks of dead NPCs (and reused FF IDs)
	void                       ClearAllLooks();	// new game / before a load
	void                       Republish();	// after a load
	void                       RebuildAllLooks();	// after a load: 2.14 only marks a check (LoadCheckTick)
	bool                       LoadCheckWanted();	// 2.14
	void                       LoadCheckTick();	// 2.14, main thread: redraw only dressed people the game didn't draw
	void                       ForgetDrawn();	// 2.14: before a load / new game
	bool                       WeaponOut(RE::Actor * a);
	RE::Actor *                ActorByID(std::uint32_t refID);
	bool                       ActorInPowerArmor(RE::Actor * a);
	bool                       InPowerArmor();	// player
	std::vector<RE::TESObjectARMO *> WornArmor(RE::Actor * a);	// real playable armor the actor wears
	std::string                ActorName(RE::Actor * a);

	// rebuild: Reset3D through the task queue; several changes close together give one rebuild
	void RequestRebuild(std::uint32_t refID, std::uint32_t changedSlots, const Look * drawnBefore = nullptr);	// 2.2: drawnBefore = what was on screen (nullptr = always redraw)
	void FlushRebuild(bool now, bool waitBody = false);	// called every frame by the menu (and once with now=true outside it); 2.15 waitBody: now, but not while the last body still loads (FREEZE)

	// ------------------------------------------------------------------ weapon fire point (2.15)
	// The game keeps each equipped weapon's fire point (EquippedWeaponData::fireNode) as a plain pointer into the weapon
	// model and fills it only when it is empty. A redraw replaces the model: empty it before, fill it after.
	bool        MidAttack(RE::Actor * a);	// shooting, swinging or drawing now
	std::size_t ClearFirePoints(RE::Actor * a);	// main thread, right before Reset3D
	void        QueueFirePointFix(std::uint32_t refID);	// main thread, right after Reset3D
	bool        FirePointTickWanted();	// any thread
	void        FirePointTick();	// main thread

	// ------------------------------------------------------------------ High Heel System (2.15, optional)
	// Only when HHS.dll is loaded: ask HHS (and nobody else) to read this person's heel height again, as when their
	// 3D loads. Main thread. Used ~2 s after a load and 1.5 s after each redraw.
	void HhsRecheck(RE::Actor * a, const char * why);
	bool RebuildPending();
	ULONGLONG LastRebuildRun();	// when the last Reset3D was sent (0 = never)
	ULONGLONG LastBipedBuild();	// when the game last put together the body of the actor in the last rebuild

	// ------------------------------------------------------------------ holstered weapons (2.3)
	// Holster mods (Classic Holstered Weapons...) hang a copy of the put-away weapon on the body. Per person, those
	// nodes can be hidden; the weapon in the hands is never touched. Kept in the co-save.
	bool HolsterHidden(std::uint32_t refID);
	void SetHolsterHidden(std::uint32_t refID, bool hide);
	bool HolsterTickWanted();	// any thread: is there anything to hide (or show again)
	bool HolsterBusy();	// any thread: hide right after a redraw (faster checks for a moment)
	void HolsterTick();	// main thread task

	// console command run on a reference (main thread only), like typing it in the console with that ref selected
	bool RunConsole(const std::string & text, RE::TESObjectREFR * ref);

	// hooks
	bool InstallHooks();
	bool InstallCameraFunctions();
	void ForceThirdPerson();
	void ForceFirstPerson();
	bool ArmorFitsRace(RE::TESObjectARMO * armo, RE::TESRace * race);

	// ------------------------------------------------------------------ styles (2.0)
	// The styles an item can have: look-changing armor mods with a workbench recipe that the workbench offers for this
	// item (mod slot + target keywords). Two groups: TYPE (another model) and PAINT (material swap / colour).
	struct StyleGroup
	{
		std::string                label;	// "TYPE" or "PAINT"
		std::vector<std::uint16_t> points;	// the mod slots (attach points) the group's mods use
		std::vector<StyleMod *>    defs;	// what the item's template puts there (may be none)
		std::vector<StyleMod *>    options;	// sorted by name, one per look
	};
	// main thread; worked out once per item. quiet (2.3, the item list's STYLES mark): the details are logged later,
	// the first time the item is asked for without quiet (its STYLE list or row)
	const std::vector<StyleGroup> & StylesOf(RE::TESObjectARMO * armo, bool quiet = false);
	bool                            HasStyles(RE::TESObjectARMO * armo, bool quiet = false);
	std::uint32_t                   StylesMade();	// changes when styles were worked out (off the main thread: asked, made later)
	std::uint16_t                   StylePoint(const StyleMod * m);
	std::string                     StyleName(StyleMod * m);
	std::string                     StyleText(const Look & look, RE::TESObjectARMO * armo);	// "Shadowed, BoS" ("" = defaults)
	Look                            WithStyle(Look l, RE::TESObjectARMO * armo, std::uint16_t point, StyleMod * mod);
	Look                            WithGroupStyle(Look l, RE::TESObjectARMO * armo, const StyleGroup & g, StyleMod * mod);	// mod nullptr = the default	// mod nullptr = default there

	// ------------------------------------------------------------------ item list (every playable armor in the load order)
	struct Item
	{
		RE::TESObjectARMO * armo = nullptr;
		std::string         name;
		std::string         lname;	// lower case, for search
		std::string         mod;
		std::uint32_t       slots = 0;
		int                 modIndex = 0;	// index into Mods()
	};
	void                             BuildItemList();
	const std::vector<Item> &        Items();
	const std::vector<std::string> & Mods();

	// ------------------------------------------------------------------ outfits (Data\F4SE\Plugins\WastelandWardrobe\Outfits.json)
	struct Outfit
	{
		std::string          name;
		Look                 look;
		std::vector<FormKey> missing;	// items from plugins that aren't loaded now: kept in the file, not shown
		bool                 favourite = false;
		bool                 full = false;	// FULL LOOK: every item that was visible; wearing it hides all real gear
		std::uint32_t        key = 0;	// 2.0: key combo that wears it on you (0 = none; see KeyCombo); one outfit per combo
	};
	// slots a FULL LOOK hides on the real gear (everything but the Pip-Boy and slot 61)
	constexpr std::uint32_t kFullHide = 0x3FFFFFFFu;
	std::vector<Outfit> & Outfits();
	void                  LoadOutfits();
	bool                  SaveOutfits();
	// favourite items (picker stars), kept in Outfits.json
	bool IsFavouriteItem(RE::TESObjectARMO * a);
	void SetFavouriteItem(RE::TESObjectARMO * a, bool on);	// saves the file

	// ------------------------------------------------------------------ co-save
	void RegisterCoSave();

	// ------------------------------------------------------------------ menu
	constexpr const char * kMenuName = "WastelandWardrobeMenu";
	void RegisterMenu();
	bool MenuOpen();
	void InstallTypingKeyBlock();	// 2.15, main thread: other mods' key handlers don't get keys while typing in our boxes
	void ToggleMenu(bool npc);	// hotkey (main thread task): = on you, - on the NPC you look at
	// 2.0 outfit keys: a combo is the Windows key code + held modifiers (any key but Esc, set with KEY in OUTFITS)
	constexpr std::uint32_t kComboCtrl = 0x100, kComboAlt = 0x200, kComboShift = 0x400;
	constexpr std::uint32_t kLookToggleCombo = '0' | kComboAlt;	// Alt+0: look off / on (unless an outfit has it)
	std::string                KeyComboName(std::uint32_t combo);	// "Alt+1", "Ctrl+F5", "Num 3"
	std::vector<std::uint32_t> OutfitKeys();	// the combos in use (any thread; updated when outfits load / save)
	void                       PublishOutfitKeys();
	std::uint32_t              HolsterKey();	// 2.5: combo that hides / shows your holstered weapons (0 = none)
	void                       SetHolsterKey(std::uint32_t combo);	// call SaveOutfits() after
	bool                       ClosetMatch();	// 2.6: CLOSET MATCH mode (kept in Outfits.json)
	void                       SetClosetMatch(bool on);	// call SaveOutfits() after
	bool                       KeyCaptureOn();	// the menu waits for a key press (KEY clicked)
	void                       OutfitHotkey(std::uint32_t combo);	// main thread task: wear the outfit with this combo on you
	void CloseMenuNow(const char * why);	// load game, death...
	// EDIT LOOKS: LooksMenu was opened from the wardrobe; watched so the wardrobe can come back when it closes
	bool LooksPending();
	void LooksWatch();	// main thread task
	bool LooksCameraOn();	// EDIT LOOKS: the wardrobe's camera is driven while LooksMenu is open
	void LooksCameraTick();	// main thread task
	bool LooksCameraQueue();	// true = queue one LooksCameraTick now (none waiting)
	// what the wardrobe has placed in the world while open (for the co-save), and clean-up after a load
	void StageRefs(std::uint32_t & light, std::uint32_t & heldNPC);
	void SetStageLeftovers(std::uint32_t light, std::uint32_t heldNPC);	// read from a co-save
	void ForgetWorld();	// before a load / new game: the old game's light and held NPC are not ours any more
	void CleanLeftovers();	// after a load (main thread)
}
