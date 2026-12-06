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

			// the game keeps armor's "worn" state on the inventory stacks (not in the equipped-items list, which only holds
			// weapons here). Copy what has to come off under the inventory lock; take it off after the lock is released.
			struct Clash
			{
				RE::TESObjectARMO * armor;
				RE::TBO_InstanceData * inst;
				std::uint32_t        stackID;
			};
			std::vector<Clash> clash;
			auto *             inv = a->inventoryList;
			if (!inv)
				return;
			inv->rwLock.lock_read();
			for (auto & item : inv->data) {
				auto * w = AsArmor(item.object);
				if (!w || w == n || !RealGear(w) || (w->bipedModelData.bipedObjectSlots & ns & hidden) == 0)
					continue;
				std::uint32_t idx = 0;
				for (auto * s = item.stackData.get(); s; s = s->nextStack.get(), ++idx)
					if (s->IsEquipped()) {
						clash.push_back({ w, item.GetInstanceData(idx), idx });
						break;
					}
			}
			inv->rwLock.unlock_read();

			if (clash.empty())
				return;
			auto * mgr = RE::ActorEquipManager::GetSingleton();
			if (!mgr)
				return;
			for (auto & c : clash) {
				_MESSAGE("equipfix: %s put on for %08X; %s (stack %u) was still worn in hidden slot(s) %s - taking it off", FormLabel(n).c_str(), refID,
					FormLabel(c.armor).c_str(), c.stackID, SlotList(c.armor->bipedModelData.bipedObjectSlots & ns & hidden).c_str());
				RE::BGSObjectInstance instance(c.armor, c.inst);
				mgr->UnequipObject(a, &instance, 1, nullptr, c.stackID, false, true, false, true, nullptr);
			}
			// did it work? (the log tells what is still worn)
			for (auto * w : WornArmor(a))
				if (w != n && RealGear(w) && (w->bipedModelData.bipedObjectSlots & ns & hidden) != 0)
					_MESSAGE("equipfix: WARNING %s is still worn after the unequip call", FormLabel(w).c_str());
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
