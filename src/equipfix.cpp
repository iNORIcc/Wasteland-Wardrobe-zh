// Wasteland Wardrobe (Chinese build) - slot conflict fix (GPL-3.0-or-later, see LICENSE)
//
// Hiding a slot works by not putting the real armor on the body (AddToBiped is skipped). The game then seems to think
// the slot is empty: wearing a second item for that slot does not take the first one off, so several items share one
// slot and all of them give their stats. This listens for "item equipped" and, when the new item shares slots that the
// look hides or covers with a shown item, takes the older real item off the way the game would have.
//
// Off with  [Fixes] SlotConflict=0  in WastelandWardrobe.ini.
#include "common.h"

#include <algorithm>

namespace ww
{
	namespace
	{
		std::atomic<ULONGLONG> g_holdUntil{ 0 };

		bool Holding() { return GetTickCount64() < g_holdUntil.load(); }

		// armor the wardrobe treats as real gear (same test as WornArmor)
		bool RealGear(RE::TESObjectARMO * a)
		{
			if (!a || (a->formFlags & 0x4) != 0)
				return false;
			const std::uint32_t s = a->bipedModelData.bipedObjectSlots;
			return s != 0 && s != Slot(60);
		}

		void Resolve(std::uint32_t refID, std::uint32_t itemID)
		{
			if (!g_set.fixSlotConflict || Holding())
				return;
			RE::Actor * a = ActorByID(refID);
			if (!a || ActorInPowerArmor(a))
				return;
			const Look look = GetLook(refID);
			if (!look.enabled)
				return;
			const std::uint32_t hidden = look.hide | look.ShowMask();
			if (hidden == 0)
				return;
			RE::TESObjectARMO * n = AsArmor(RE::TESForm::GetFormByID(itemID));
			if (!RealGear(n))
				return;
			const std::uint32_t ns = n->bipedModelData.bipedObjectSlots;

			// the new item must still be worn (the player may have taken it off again in the meantime)
			bool                     stillWorn = false;
			std::vector<RE::TESObjectARMO *> wornClash;
			for (auto * w : WornArmor(a)) {
				if (w == n)
					stillWorn = true;
				else if (RealGear(w) && (w->bipedModelData.bipedObjectSlots & ns & hidden) != 0)
					wornClash.push_back(w);
			}
			if (!stillWorn || wornClash.empty())
				return;

			RE::AIProcess *             proc = a->currentProcess;
			RE::MiddleHighProcessData * mh = proc ? proc->middleHigh : nullptr;
			if (!mh) {
				_MESSAGE("equipfix: %08X has no equipped-items list - nothing taken off", refID);
				return;
			}
			// copy what has to come off under the game's lock; take it off after the lock is released
			std::vector<RE::EquippedItem> clash;
			mh->equippedItemsLock.lock();
			for (auto & it : mh->equippedItems) {
				auto * w = AsArmor(it.item.object);
				if (!w || w == n || !RealGear(w))
					continue;
				if ((w->bipedModelData.bipedObjectSlots & ns & hidden) != 0)
					clash.push_back(it);
			}
			mh->equippedItemsLock.unlock();

			if (clash.empty()) {
				_MESSAGE("equipfix: %s on %08X shares hidden slots with %zu worn item(s), but the game's equipped-items list has no entry for them - nothing taken off",
					FormLabel(n).c_str(), refID, wornClash.size());
				return;
			}
			auto * mgr = RE::ActorEquipManager::GetSingleton();
			if (!mgr)
				return;
			for (auto & c : clash) {
				auto * w = AsArmor(c.item.object);
				_MESSAGE("equipfix: %s put on for %08X; %s was still worn in hidden slot(s) %s - taking it off", FormLabel(n).c_str(), refID,
					w ? FormLabel(w).c_str() : "?", w ? SlotList(w->bipedModelData.bipedObjectSlots & ns & hidden).c_str() : "?");
				mgr->UnequipItem(a, &c, false);
			}
		}

		class EquipSink final : public RE::BSTEventSink<RE::TESEquipEvent>
		{
		public:
			RE::BSEventNotifyControl ProcessEvent(const RE::TESEquipEvent & e, RE::BSTEventSource<RE::TESEquipEvent> *) override
			{
				if (!g_set.fixSlotConflict || !e.equipped || !e.actor || Holding())
					return RE::BSEventNotifyControl::kContinue;
				const std::uint32_t refID = e.actor->GetFormID();
				const std::uint32_t itemID = e.baseObject;
				// only people whose look hides or covers something can have the problem
				const Look look = GetLook(refID);
				if (!look.enabled || (look.hide | look.ShowMask()) == 0)
					return RE::BSEventNotifyControl::kContinue;
				// not inside the event: one frame later, when the game has finished its own equip work
				if (const auto * task = F4SE::GetTaskInterface())
					task->AddTask([refID, itemID]() { Resolve(refID, itemID); });
				return RE::BSEventNotifyControl::kContinue;
			}
		};

		EquipSink g_sink;
	}

	// loading screens and new games: equip events then are the game restoring state, not the player wearing something
	void EquipFixHold(std::uint32_t ms) { g_holdUntil = GetTickCount64() + ms; }

	void InstallEquipFix()
	{
		auto * src = RE::TESEquipEvent::GetEventSource();
		if (!src) {
			_MESSAGE("equipfix: equip event source not found - slot conflict fix is off");
			return;
		}
		src->RegisterSink(&g_sink);
		_MESSAGE("equipfix: listening for equip events (%s)", g_set.fixSlotConflict ? "on" : "off in the ini");
	}
}
