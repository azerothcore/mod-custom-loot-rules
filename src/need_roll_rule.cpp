/*
 * This file is part of the AzerothCore Project. See AUTHORS file for Copyright information
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms of the GNU Affero General Public License as published by the
 * Free Software Foundation; either version 3 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE. See the GNU Affero General Public License
 * for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program. If not, see <http://www.gnu.org/licenses/>.
 */

#include "Chat.h"
#include "Config.h"
#include "DBCStores.h"
#include "ItemTemplate.h"
#include "LootMgr.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "SharedDefines.h"
#include "StringConvert.h"
#include "StringFormat.h"
#include "Tokenize.h"

#include <atomic>
#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_set>

namespace
{
    enum StatGroup : uint8
    {
        STAT_GROUP_NONE     = 0x0,
        STAT_GROUP_CASTER   = 0x1,
        STAT_GROUP_PHYSICAL = 0x2,
    };

    std::atomic<bool> _needRuleEnabled{ false };
    std::atomic<uint32> _casterBlockedClasses{ 0 };
    std::atomic<uint32> _physicalBlockedClasses{ 0 };
    std::atomic<bool> _needRuleNotify{ true };

    // Rolls run on map update threads while a config reload runs on the world thread.
    std::shared_mutex _exemptItemsLock;
    std::unordered_set<uint32> _exemptItems;

    uint8 GetStatGroup(uint32 statType)
    {
        switch (statType)
        {
            case ITEM_MOD_INTELLECT:
            case ITEM_MOD_SPIRIT:
            case ITEM_MOD_SPELL_POWER:
            case ITEM_MOD_SPELL_HEALING_DONE:
            case ITEM_MOD_SPELL_DAMAGE_DONE:
            case ITEM_MOD_MANA_REGENERATION:
                return STAT_GROUP_CASTER;
            case ITEM_MOD_STRENGTH:
            case ITEM_MOD_AGILITY:
            case ITEM_MOD_ATTACK_POWER:
            case ITEM_MOD_RANGED_ATTACK_POWER:
            case ITEM_MOD_ARMOR_PENETRATION_RATING:
            case ITEM_MOD_EXPERTISE_RATING:
                return STAT_GROUP_PHYSICAL;
            default:
                return STAT_GROUP_NONE;
        }
    }

    uint8 GetEnchantmentStatGroups(uint32 enchantmentId)
    {
        SpellItemEnchantmentEntry const* enchant = sSpellItemEnchantmentStore.LookupEntry(enchantmentId);
        if (!enchant)
            return STAT_GROUP_NONE;

        uint8 groups = STAT_GROUP_NONE;
        for (uint8 i = 0; i < MAX_SPELL_ITEM_ENCHANTMENT_EFFECTS; ++i)
            if (enchant->type[i] == ITEM_ENCHANTMENT_TYPE_STAT)
                groups |= GetStatGroup(enchant->spellid[i]);

        return groups;
    }

    // Stats of an item roll: the template's own plus those of its random
    // property (positive id) or random suffix (negative id), e.g. "of the Eagle".
    uint8 GetItemStatGroups(ItemTemplate const* proto, LootItem const& item)
    {
        uint8 groups = STAT_GROUP_NONE;
        for (uint32 i = 0; i < proto->StatsCount && i < MAX_ITEM_PROTO_STATS; ++i)
            if (proto->ItemStat[i].ItemStatValue > 0)
                groups |= GetStatGroup(proto->ItemStat[i].ItemStatType);

        if (item.randomPropertyId > 0)
        {
            if (ItemRandomPropertiesEntry const* props = sItemRandomPropertiesStore.LookupEntry(item.randomPropertyId))
                for (uint32 enchantmentId : props->Enchantment)
                    groups |= GetEnchantmentStatGroups(enchantmentId);
        }
        else if (item.randomPropertyId < 0)
        {
            if (ItemRandomSuffixEntry const* suffix = sItemRandomSuffixStore.LookupEntry(-item.randomPropertyId))
                for (uint32 enchantmentId : suffix->Enchantment)
                    groups |= GetEnchantmentStatGroups(enchantmentId);
        }

        return groups;
    }

    bool IsExempt(uint32 itemId)
    {
        std::shared_lock lock(_exemptItemsLock);
        return _exemptItems.contains(itemId);
    }

    void NotifyNeedBlocked(Player const* player, ItemTemplate const* proto)
    {
        uint32 const color = proto->Quality < MAX_ITEM_QUALITY ? ItemQualityColors[proto->Quality] : ItemQualityColors[ITEM_QUALITY_NORMAL];
        ChatHandler(player->GetSession()).PSendSysMessage(
            "Need is disabled for |c{:08x}|Hitem:{}:0:0:0:0:0:0:0:0|h[{}]|h|r: it has stats your class does not use. You can still roll Greed.",
            color, proto->ItemId, proto->Name1);
    }
}

class CustomLootRulesNeedRoll : public PlayerScript
{
public:
    CustomLootRulesNeedRoll() : PlayerScript("CustomLootRulesNeedRoll", { PLAYERHOOK_CAN_ROLL_NEED }) { }

    bool OnPlayerCanRollNeed(Player const* player, ItemTemplate const* proto, LootItem const& item, WorldObject const* /*source*/) override
    {
        if (!_needRuleEnabled.load(std::memory_order_relaxed))
            return true;

        if (!proto || proto->InventoryType == INVTYPE_NON_EQUIP || proto->HasFlag2(ITEM_FLAG2_EVERYONE_CAN_ROLL_NEED))
            return true;

        uint32 const classMask = player->getClassMask();
        bool const casterBlocked = classMask & _casterBlockedClasses.load(std::memory_order_relaxed);
        bool const physicalBlocked = classMask & _physicalBlockedClasses.load(std::memory_order_relaxed);
        if (!casterBlocked && !physicalBlocked)
            return true;

        uint8 const groups = GetItemStatGroups(proto, item);
        if (!((casterBlocked && (groups & STAT_GROUP_CASTER)) || (physicalBlocked && (groups & STAT_GROUP_PHYSICAL))))
            return true;

        if (IsExempt(proto->ItemId))
            return true;

        if (_needRuleNotify.load(std::memory_order_relaxed))
            NotifyNeedBlocked(player, proto);

        return false;
    }
};

class CustomLootRulesNeedRollConfig : public WorldScript
{
public:
    CustomLootRulesNeedRollConfig() : WorldScript("CustomLootRulesNeedRollConfig", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) { }

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        _needRuleEnabled.store(sConfigMgr->GetOption<bool>("CustomLootRules.NeedRule.Enable", false));
        _casterBlockedClasses.store(sConfigMgr->GetOption<uint32>("CustomLootRules.NeedRule.CasterStatBlockedClasses", 41));
        _physicalBlockedClasses.store(sConfigMgr->GetOption<uint32>("CustomLootRules.NeedRule.PhysicalStatBlockedClasses", 400));
        _needRuleNotify.store(sConfigMgr->GetOption<bool>("CustomLootRules.NeedRule.Notify", true));

        std::unordered_set<uint32> exempt;
        std::string const list = sConfigMgr->GetOption<std::string>("CustomLootRules.NeedRule.ExemptItems", "");
        for (std::string_view token : Acore::Tokenize(list, ',', false))
            if (Optional<uint32> itemId = Acore::StringTo<uint32>(Acore::String::Trim(std::string(token))))
                exempt.insert(*itemId);

        std::unique_lock lock(_exemptItemsLock);
        _exemptItems = std::move(exempt);
    }
};

void AddCustomLootRulesNeedRollScripts()
{
    new CustomLootRulesNeedRoll();
    new CustomLootRulesNeedRollConfig();
}
