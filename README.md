# mod-custom-loot-rules

An [AzerothCore](https://www.azerothcore.org) module that adds server-side rules
to group loot rolls.

Out of the box, AzerothCore lets anyone in a group press Need on any item they
are able to equip. That leads to the classic group loot drama: a warrior rolling
Need on an Intellect staff, a mage rolling Need on Strength plate, and the
player who actually needed the item losing the roll. This module stops that at
the source by greying out the Need button for players whose class gets nothing
from the item's stats.

## Features

### Need-roll rule

When a Group Loot or Need Before Greed roll starts on a regular item (not quest
loot), each player's class is checked against the stats of the rolled item:

- If the class cannot use those stats, the Need button is greyed out for that
  player. Greed, Disenchant and Pass stay available.
- A Need vote sent anyway (for example by a modified client) is rejected by the
  server.
- The player gets a short chat message naming the item, so the greyed-out
  button never looks like a bug.

Stats are split into two groups:

| Group    | Stats                                                         | Blocked classes by default   |
| -------- | ------------------------------------------------------------- | ---------------------------- |
| Caster   | Intellect, Spirit, Spell Power, MP5                           | Warrior, Rogue, Death Knight |
| Physical | Strength, Agility, Attack Power, Armor Penetration, Expertise | Priest, Mage, Warlock        |

An item with any stat of a group the class is blocked from is blocked. Paladin,
Shaman, Druid and Hunter use both groups, so they are never blocked by default.

Some details:

- Stats from random suffixes and properties ("of the Eagle", "of the Bear")
  count, so a random-suffix drop is judged by what it actually rolled.
- Items without those stats (pure Stamina, resistance gear, trinkets with only
  on-use effects) are never blocked.
- Items flagged "everyone can roll Need" in `item_template` are left alone.
- Both blocked-class lists are configurable, and single items can be exempted
  by ID.
- Master Loot, Free for All and Round Robin are not affected.
- Quest loot (items that only drop for players on a quest) is never checked.
- In dungeon finder groups, the core already greys out Need on items the player
  cannot use at all (wrong armor type, missing weapon skill). The module is not
  asked for those players, so they get no chat message from it.

## Requirements

The client decides whether the Need button is clickable from a flag the server
sends when the roll starts. Upstream AzerothCore has no script hook at that
point, so this module needs a small core change, proposed in
[azerothcore/azerothcore-wotlk#29107](https://github.com/azerothcore/azerothcore-wotlk/pull/29107):

- A `PlayerScript::OnPlayerCanRollNeed(Player const*, ItemTemplate const*, LootItem const&, WorldObject const*)`
  hook, called in `Group::GroupLoot` and `Group::NeedBeforeGreed` for each
  player who can roll. It is not called for quest loot, nor for a player whose
  Need the dungeon finder usability check (`Player::CanRollForItemInLFG`) has
  already blocked. Returning `false` calls `Roll::DisallowNeed` for that player.
- `Group::SendLootStartRoll` keeping its shared roll-start packet, and sending a
  separate one with Need cleared only to a player whose Need was blocked.

Without the hook the module does not compile.

## Installation

1. Make sure your core carries the hook described above.
2. Clone this repository into your core's `modules/` folder:

   ```sh
   cd modules
   git clone https://github.com/azerothcore/mod-custom-loot-rules.git
   ```

3. Re-run CMake and rebuild the core.
4. Copy `conf/mod-custom-loot-rules.conf.dist` to your modules config folder as
   `mod-custom-loot-rules.conf`, then set `CustomLootRules.NeedRule.Enable = 1`.

## Configuration

| Option                                                | Default | Description |
| ----------------------------------------------------- | ------- | ----------- |
| `CustomLootRules.NeedRule.Enable`                     | `0`     | Grey out Need on group loot whose stats the roller's class does not use |
| `CustomLootRules.NeedRule.CasterStatBlockedClasses`   | `41`    | Class mask blocked from Need on caster-stat items (Warrior, Rogue, Death Knight) |
| `CustomLootRules.NeedRule.PhysicalStatBlockedClasses` | `400`   | Class mask blocked from Need on physical-stat items (Priest, Mage, Warlock) |
| `CustomLootRules.NeedRule.Notify`                     | `1`     | Tell the player in chat which item they cannot Need on |
| `CustomLootRules.NeedRule.ExemptItems`                | `""`    | Comma-separated item IDs any class may Need on |

Class mask bits: 1 Warrior, 2 Paladin, 4 Hunter, 8 Rogue, 16 Priest,
32 Death Knight, 64 Shaman, 128 Mage, 256 Warlock, 1024 Druid. Add up the bits
of the classes you want blocked; `0` turns that group's block off.

## License

Released under the [GNU AGPL v3](LICENSE), like AzerothCore.
