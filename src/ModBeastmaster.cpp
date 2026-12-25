/*
 * Beastmaster: rename a hunter pet at any time, stable pets from anywhere, pets that level up with their hunter.
 * Released under the GNU AGPL v3 license (see LICENSE).
 */

#include "ModBeastmaster.h"
#include "CellImpl.h"
#include "Chat.h"
#include "CommandScript.h"
#include "Config.h"
#include "DatabaseEnv.h"
#include "DBCStores.h"
#include "GameTime.h"
#include "GridNotifiersImpl.h"
#include "ObjectAccessor.h"
#include "ObjectMgr.h"
#include "Pet.h"
#include "Player.h"
#include "ScriptMgr.h"
#include "StringConvert.h"
#include "World.h"
#include "WorldSession.h"
#include <algorithm>
#include <functional>

using namespace Acore::ChatCommands;

enum BeastmasterAutoLevel : uint32
{
    AUTO_LEVEL_OFF    = 0,
    AUTO_LEVEL_TAMED  = 1,
    AUTO_LEVEL_ALWAYS = 2
};

// There are two stables: the normal one (the slots bought from a stable master) and, with Beastmaster.VirtualStable, a virtual one.
// The virtual stable is the core's own table character_pet: a pet put away gets its owner's guid plus this number as owner. The core then never loads or
// deletes it, its spells and talents stay with its pet number, and the number of pets has no limit.
constexpr uint32 VIRTUAL_OWNER = 0x80000000;

// "Call Stabled Pet": the core sends the stable window when this aura is applied, and accepts it in place of a stable master
constexpr uint32 SPELL_CALL_STABLED_PET = 62757;

constexpr uint32 PULSE = 1000;            // ms between two looks at the pet of a hunter
constexpr float TOWN_RADIUS = 100.0f;    // yards to an innkeeper or stable master (Beastmaster.TownOnly)

static bool Beastmaster_Rename = true;
static bool Beastmaster_Stable = true;
static bool Beastmaster_VirtualStable = true;
static bool Beastmaster_TownOnly = false;
static uint32 Beastmaster_AutoLevel = AUTO_LEVEL_ALWAYS;
static bool Beastmaster_AlwaysFed = false;

struct BeastmasterData : public DataMap::Base
{
    ObjectGuid Tamed;       // the pet the hunter has just tamed, until it has been raised
    bool Calling = false;   // a pet is being taken out of the stable
};

class BeastmasterWorld : public WorldScript
{
public:
    BeastmasterWorld() : WorldScript("BeastmasterWorld", { WORLDHOOK_ON_AFTER_CONFIG_LOAD }) {}

    void OnAfterConfigLoad(bool /*reload*/) override
    {
        Beastmaster_Rename = sConfigMgr->GetOption<bool>("Beastmaster.Rename", true);
        Beastmaster_Stable = sConfigMgr->GetOption<bool>("Beastmaster.Stable", true);
        Beastmaster_VirtualStable = sConfigMgr->GetOption<bool>("Beastmaster.VirtualStable", true);
        Beastmaster_TownOnly = sConfigMgr->GetOption<bool>("Beastmaster.TownOnly", false);
        Beastmaster_AutoLevel = sConfigMgr->GetOption<uint32>("Beastmaster.AutoLevel", AUTO_LEVEL_ALWAYS);
        Beastmaster_AlwaysFed = sConfigMgr->GetOption<bool>("Beastmaster.AlwaysFed", false);
    }
};

// A pet that enters the world without being loaded from the database is a new one. The core still sets its level and owner after this hook, so the
// level is raised in the player's next update.
class BeastmasterPet : public PetScript
{
public:
    BeastmasterPet() : PetScript("BeastmasterPet", { PETHOOK_ON_PET_ADD_TO_WORLD }) {}

    void OnPetAddToWorld(Pet* pet) override
    {
        if (Beastmaster_AutoLevel != AUTO_LEVEL_TAMED || pet->getPetType() != HUNTER_PET || pet->isBeingLoaded())
            return;
        if (Player* player = ObjectAccessor::GetPlayer(*pet, pet->GetCreatorGUID()))
            player->CustomData.GetDefault<BeastmasterData>("Beastmaster")->Tamed = pet->GetGUID();
    }
};

class BeastmasterPlayer : public PlayerScript
{
public:
    BeastmasterPlayer() : PlayerScript("BeastmasterPlayer", { PLAYERHOOK_ON_UPDATE, PLAYERHOOK_ON_DELETE_FROM_DB }) {}

    // the core deletes the other pets of a deleted character
    void OnPlayerDeleteFromDB(CharacterDatabaseTransaction trans, uint32 guid) override
    {
        for (char const* table : { "pet_aura", "pet_spell", "pet_spell_cooldown" })
            trans->Append("DELETE FROM {} WHERE guid IN (SELECT id FROM character_pet WHERE owner = {})", table, guid | VIRTUAL_OWNER);
        trans->Append("DELETE FROM character_pet WHERE owner = {}", guid | VIRTUAL_OWNER);
    }

    void OnPlayerUpdate(Player* player, uint32 diff) override
    {
        // once per PULSE: only in the update in which the clock passes a multiple of it
        if (GameTime::GetGameTimeMS().count() % PULSE >= diff || !player->IsClass(CLASS_HUNTER, CLASS_CONTEXT_PET))
            return;

        if ((Beastmaster_AutoLevel == AUTO_LEVEL_OFF && !Beastmaster_AlwaysFed) || !player->GetPetGUID())
            return;

        // while a pet is loading its spells are not there yet; a dead one would be healed by the new level
        Pet* pet = player->GetPet();
        if (!pet || pet->getPetType() != HUNTER_PET || pet->isBeingLoaded() || !pet->IsAlive())
            return;

        if (Beastmaster_AlwaysFed && pet->GetPower(POWER_HAPPINESS) < pet->GetMaxPower(POWER_HAPPINESS))
            pet->SetPower(POWER_HAPPINESS, pet->GetMaxPower(POWER_HAPPINESS));

        if (Beastmaster_AutoLevel == AUTO_LEVEL_OFF)
            return;

        if (Beastmaster_AutoLevel == AUTO_LEVEL_TAMED)
        {
            BeastmasterData* data = player->CustomData.Get<BeastmasterData>("Beastmaster");
            if (!data || data->Tamed != pet->GetGUID())
                return;
            data->Tamed.Clear();
        }

        if (pet->GetLevel() >= player->GetLevel())
            return;

        pet->GivePetLevel(player->GetLevel());
        pet->SavePetToDB(PET_SAVE_AS_CURRENT);
    }
};

class BeastmasterCommands : public CommandScript
{
public:
    BeastmasterCommands() : CommandScript("BeastmasterCommands") {}

    ChatCommandTable GetCommands() const override
    {
        static ChatCommandTable subCommands =
        {
            { "call",   HandleCall,   SEC_PLAYER, Console::No },
            { "list",   HandleList,   SEC_PLAYER, Console::No },
            { "rename", HandleRename, SEC_PLAYER, Console::No },
            { "stable", HandleStable, SEC_PLAYER, Console::No },
            { "store",  HandleStore,  SEC_PLAYER, Console::No }
        };
        static ChatCommandTable commandTable =
        {
            { "beastmaster", subCommands }
        };
        return commandTable;
    }

    static bool Fail(ChatHandler* handler, char const* text)
    {
        handler->SendErrorMessage(text);
        return false;
    }

    // .beastmaster rename: the pet gets the name of its family back, and with it the game's own Rename option
    static bool HandleRename(ChatHandler* handler)
    {
        if (!Beastmaster_Rename)
            return Fail(handler, "Renaming pets is switched off on this server.");

        Player* player = handler->GetSession()->GetPlayer();
        Pet* pet = player->GetPet();
        if (!pet || pet->getPetType() != HUNTER_PET || pet->isBeingLoaded())
            return Fail(handler, "Call your hunter pet first.");

        CreatureFamilyEntry const* family = sCreatureFamilyStore.LookupEntry(pet->GetCreatureTemplate()->family);
        pet->SetName(family ? family->Name[sWorld->GetDefaultDbcLocale()] : pet->GetCreatureTemplate()->Name);
        pet->SetByteFlag(UNIT_FIELD_BYTES_2, 2, UNIT_CAN_BE_RENAMED);
        pet->SetUInt32Value(UNIT_FIELD_PET_NAME_TIMESTAMP, uint32(GameTime::GetGameTime().count())); // clients ask for the name again
        if (player->GetGroup())
            player->SetGroupUpdateFlag(GROUP_UPDATE_FLAG_PET_NAME);
        pet->SavePetToDB(PET_SAVE_AS_CURRENT);

        handler->SendSysMessage("Pet name cleared. Right-click the pet's portrait and choose Rename to give it a new one.");
        return true;
    }

    // Resting covers cities and the inside of inns. The rest of a small town is not marked in the game, so a friendly innkeeper or stable master
    // nearby counts too.
    static bool IsInTown(Player* player)
    {
        if (player->HasRestFlag(REST_FLAG_IN_CITY) || player->HasRestFlag(REST_FLAG_IN_TAVERN))
            return true;

        auto check = [player](Creature* creature)
        {
            return (creature->HasNpcFlag(UNIT_NPC_FLAG_INNKEEPER) || creature->HasNpcFlag(UNIT_NPC_FLAG_STABLEMASTER)) && creature->IsAlive()
                && !creature->IsNPCBot() && player->IsWithinDistInMap(creature, TOWN_RADIUS) && creature->GetReactionTo(player) > REP_UNFRIENDLY;
        };
        Creature* found = nullptr;
        Acore::CreatureSearcher<decltype(check)> searcher(player, found, check);
        Cell::VisitObjects(player, searcher, TOWN_RADIUS);
        return found != nullptr;
    }

    // why the hunter cannot put away or take out a pet right now, nullptr if they can
    static char const* StableProblem(Player* player)
    {
        if (!player->IsAlive() || player->IsInCombat())
            return "You cannot do that while dead or in combat.";
        if (player->IsMounted() || player->IsInFlight() || player->GetVehicle())
            return "Dismount first.";
        if (player->InBattleground())
            return "You cannot do that in a battleground or arena.";
        if (Beastmaster_TownOnly && !IsInTown(player))
            return "You can only do that in a town.";

        PetStable& stable = player->GetOrInitPetStable();
        if (Pet* pet = player->GetPet())
        {
            if (pet->getPetType() != HUNTER_PET || pet->isBeingLoaded())
                return "Your pet is not ready, try again in a moment.";
            if (!pet->IsAlive())
                return "Your pet is dead. Revive it first.";
        }
        else if (PetStable::PetInfo const* dismissed = stable.GetUnslottedHunterPet())
        {
            if (!dismissed->Health)
                return "Your pet is dead. Revive it first.";
        }
        else if (stable.CurrentPet || !stable.UnslottedPets.empty())
            return "Call your pet first.";
        return nullptr;
    }

    static bool HasPet(Player* player)
    {
        PetStable const& stable = player->GetOrInitPetStable();
        return player->GetPet() || stable.CurrentPet || !stable.UnslottedPets.empty();
    }

    // where a pet goes that makes room for one from the virtual stable: there too, or if that is off in a bought and empty stable slot;
    // PET_SAVE_AS_DELETED if there is no room
    static PetSaveMode FreePlace(PetStable const& stable)
    {
        if (Beastmaster_VirtualStable)
            return PET_SAVE_NOT_IN_SLOT;
        for (uint32 slot = 0; slot < std::min<uint32>(stable.MaxStabledPets, MAX_PET_STABLES); ++slot)
            if (!stable.StabledPets[slot])
                return PetSaveMode(PET_SAVE_FIRST_STABLE_SLOT + slot);
        return PET_SAVE_AS_DELETED;
    }

    static void MoveInDatabase(uint32 petNumber, uint32 owner, PetSaveMode slot)
    {
        CharacterDatabase.Execute("UPDATE character_pet SET owner = {}, slot = {} WHERE id = {}", owner, uint32(slot), petNumber);
    }

    // Puts the pet that is out, or dismissed, in the given place and returns its name. Needs HasPet() and StableProblem() == nullptr.
    static std::string PutAway(Player* player, PetSaveMode place)
    {
        PetStable& stable = player->GetOrInitPetStable();
        if (Pet* pet = player->GetPet())
        {
            player->RemovePet(pet, place);                      // saves it; for PET_SAVE_NOT_IN_SLOT it also moves it to UnslottedPets
            if (stable.CurrentPet)
            {
                stable.UnslottedPets.push_back(std::move(*stable.CurrentPet));
                stable.CurrentPet.reset();
            }
        }

        PetStable::PetInfo info = std::move(stable.UnslottedPets.back());
        stable.UnslottedPets.pop_back();

        // queued after the save above; the character database works in order (CharacterDatabase.WorkerThreads = 1, the default)
        std::string const name = info.Name;
        uint32 const owner = player->GetGUID().GetCounter();
        MoveInDatabase(info.PetNumber, place == PET_SAVE_NOT_IN_SLOT ? owner | VIRTUAL_OWNER : owner, place);
        if (place != PET_SAVE_NOT_IN_SLOT)
            stable.StabledPets[place - PET_SAVE_FIRST_STABLE_SLOT] = std::move(info);
        return name;
    }

    // reads both stables and hands the pets over when the database has answered: first those in the normal stable, then the virtual ones, oldest first
    static void WithStabledPets(Player* player, std::function<void(Player*, std::vector<PetStable::PetInfo>&)> use)
    {
        // the session runs the callback itself, so it is valid there; the player may have logged out again
        WorldSession* session = player->GetSession();
        ObjectGuid const guid = player->GetGUID();
        session->GetQueryProcessor().AddCallback(CharacterDatabase.AsyncQuery(Acore::StringFormat(
            "SELECT id, entry, modelid, level, exp, Reactstate, name, renamed, curhealth, curmana, curhappiness, abdata, savetime, CreatedBySpell, PetType "
            "FROM character_pet WHERE owner = {} ORDER BY id", guid.GetCounter() | VIRTUAL_OWNER))
            .WithCallback([session, guid, use = std::move(use)](QueryResult result)
        {
            Player* current = session->GetPlayer();
            if (!current || current->GetGUID() != guid)
                return;

            std::vector<PetStable::PetInfo> pets;
            for (Optional<PetStable::PetInfo> const& stabled : current->GetOrInitPetStable().StabledPets)
                if (stabled)
                    pets.push_back(*stabled);
            if (result)
            {
                do
                {
                    Field* fields = result->Fetch();
                    PetStable::PetInfo& pet = pets.emplace_back();
                    pet.PetNumber = fields[0].Get<uint32>();
                    pet.CreatureId = fields[1].Get<uint32>();
                    pet.DisplayId = fields[2].Get<uint32>();
                    pet.Level = fields[3].Get<uint16>();
                    pet.Experience = fields[4].Get<uint32>();
                    pet.ReactState = ReactStates(fields[5].Get<uint8>());
                    pet.Name = fields[6].Get<std::string>();
                    pet.WasRenamed = fields[7].Get<bool>();
                    pet.Health = fields[8].Get<uint32>();
                    pet.Mana = fields[9].Get<uint32>();
                    pet.Happiness = fields[10].Get<uint32>();
                    pet.ActionBar = fields[11].Get<std::string>();
                    pet.LastSaveTime = fields[12].Get<uint32>();
                    pet.CreatedBySpellId = fields[13].Get<uint32>();
                    pet.Type = PetType(fields[14].Get<uint8>());
                } while (result->NextRow());
            }
            use(current, pets);
        }));
    }

    // index of the pet's slot in the normal stable, MAX_PET_STABLES if it is in the virtual one
    static uint32 SlotOf(PetStable const& stable, uint32 petNumber)
    {
        uint32 slot = 0;
        while (slot < MAX_PET_STABLES && (!stable.StabledPets[slot] || stable.StabledPets[slot]->PetNumber != petNumber))
            ++slot;
        return slot;
    }

    static void ShowList(Player* player, std::vector<PetStable::PetInfo> const& pets)
    {
        ChatHandler handler(player->GetSession());
        PetStable const& stable = player->GetOrInitPetStable();
        if (pets.empty())
        {
            handler.SendSysMessage("You have no pets in a stable.");
            return;
        }

        handler.SendSysMessage("Your stabled pets:");
        for (std::size_t i = 0; i < pets.size(); ++i)
        {
            CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(pets[i].CreatureId);
            CreatureFamilyEntry const* family = creature ? sCreatureFamilyStore.LookupEntry(creature->family) : nullptr;
            handler.PSendSysMessage("{}. {}, level {} {}{}", i + 1, pets[i].Name, pets[i].Level,
                family ? family->Name[sWorld->GetDefaultDbcLocale()] : "pet",
                SlotOf(stable, pets[i].PetNumber) == MAX_PET_STABLES ? " (virtual stable)" : " (stable)");
        }
        handler.SendSysMessage("Take one out with .beastmaster call <number or name>.");
    }

    static void TakeOut(Player* player, std::vector<PetStable::PetInfo>& pets, std::string const& wanted)
    {
        ChatHandler handler(player->GetSession());
        player->CustomData.GetDefault<BeastmasterData>("Beastmaster")->Calling = false;

        auto itr = pets.end();
        if (Optional<uint32> number = Acore::StringTo<uint32>(wanted))
        {
            if (*number >= 1 && *number <= pets.size())
                itr = pets.begin() + (*number - 1);
        }
        else
            itr = std::find_if(pets.begin(), pets.end(), [&wanted](PetStable::PetInfo const& pet) { return StringEqualI(pet.Name, wanted); });
        if (itr == pets.end())
            return handler.SendErrorMessage("That pet is not in your stable. See .beastmaster list.");

        CreatureTemplate const* creature = sObjectMgr->GetCreatureTemplate(itr->CreatureId);
        if (!creature || !creature->IsTameable(player->CanTameExoticPets()))
            return handler.SendErrorMessage(creature && creature->IsTameable(true) ? "That is an exotic pet: you need the talent Beast Mastery."
                : "That pet cannot be called.");
        if (char const* problem = StableProblem(player))        // things may have changed since the command
            return handler.SendErrorMessage(problem);

        PetStable& stable = player->GetOrInitPetStable();
        uint32 const slot = SlotOf(stable, itr->PetNumber);
        if (HasPet(player))
        {
            // the two pets trade places
            PetSaveMode place = FreePlace(stable);
            if (slot < MAX_PET_STABLES)
                place = PetSaveMode(PET_SAVE_FIRST_STABLE_SLOT + slot);
            if (place == PET_SAVE_AS_DELETED)
                return handler.SendErrorMessage(NoRoom(stable));
            if (slot < MAX_PET_STABLES)
                stable.StabledPets[slot].reset();
            handler.PSendSysMessage("{} is in the stable.", PutAway(player, place));
        }
        else if (slot < MAX_PET_STABLES)
            stable.StabledPets[slot].reset();

        // from here on it is a dismissed pet, which the core can load
        uint32 const petNumber = itr->PetNumber;
        std::string const name = itr->Name;
        player->RemoveAurasDueToSpell(SPELL_CALL_STABLED_PET);  // closes an open stable window, it would show the old state
        stable.UnslottedPets.push_back(std::move(*itr));
        Pet* pet = new Pet(player, HUNTER_PET);
        bool const loaded = pet->LoadPetFromDB(player, 0, petNumber, false);
        if (!loaded)
            delete pet;
        MoveInDatabase(petNumber, player->GetGUID().GetCounter(), loaded ? PET_SAVE_AS_CURRENT : PET_SAVE_NOT_IN_SLOT);
        if (loaded)
            handler.PSendSysMessage("{} is with you.", name);
        else
            handler.PSendSysMessage("{} is out of the stable, but cannot appear here. Use Call Pet.", name);
    }

    static char const* NoRoom(PetStable const& stable)
    {
        return stable.MaxStabledPets < MAX_PET_STABLES ? "You have no empty stable slot. Buy one from a stable master."
            : "Your stable is full.";
    }

    static char const* Unavailable(Player* player)
    {
        if (!Beastmaster_Stable)
            return "The stable commands are switched off on this server.";
        return player->IsClass(CLASS_HUNTER) ? nullptr : "Only hunters can stable pets.";
    }

    // .beastmaster list
    static bool HandleList(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (char const* problem = Unavailable(player))
            return Fail(handler, problem);
        WithStabledPets(player, ShowList);
        return true;
    }

    // .beastmaster stable: opens the window of the normal stable
    static bool HandleStable(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (char const* problem = Unavailable(player))
            return Fail(handler, problem);
        if (char const* problem = StableProblem(player))
            return Fail(handler, problem);

        player->RemoveAurasDueToSpell(SPELL_CALL_STABLED_PET);
        player->AddAura(SPELL_CALL_STABLED_PET, player);
        return true;
    }

    // .beastmaster store: puts the current pet in the virtual stable; without a pet it shows the list
    static bool HandleStore(ChatHandler* handler)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (char const* problem = Unavailable(player))
            return Fail(handler, problem);
        if (!Beastmaster_VirtualStable)
            return Fail(handler, "The virtual stable is switched off on this server.");
        if (!HasPet(player))
            return HandleList(handler);
        if (char const* problem = StableProblem(player))
            return Fail(handler, problem);

        std::string const name = PutAway(player, PET_SAVE_NOT_IN_SLOT);
        player->RemoveAurasDueToSpell(SPELL_CALL_STABLED_PET);  // closes an open stable window, it would still show the pet
        handler->PSendSysMessage("{} is in the virtual stable. Use .beastmaster list to see your pets.", name);
        return true;
    }

    // .beastmaster call <number or name>: takes a pet out; the current pet, if any, goes in
    static bool HandleCall(ChatHandler* handler, Tail text)
    {
        Player* player = handler->GetSession()->GetPlayer();
        if (char const* problem = Unavailable(player))
            return Fail(handler, problem);

        std::string wanted(text);
        wanted.erase(0, wanted.find_first_not_of(' '));
        wanted.erase(wanted.find_last_not_of(' ') + 1);
        if (wanted.empty())
            return HandleList(handler);
        if (char const* problem = StableProblem(player))
            return Fail(handler, problem);

        BeastmasterData* data = player->CustomData.GetDefault<BeastmasterData>("Beastmaster");
        if (data->Calling)
            return Fail(handler, "Your pet is not ready, try again in a moment.");
        data->Calling = true;
        WithStabledPets(player, [wanted](Player* current, std::vector<PetStable::PetInfo>& pets) { TakeOut(current, pets, wanted); });
        return true;
    }
};

void AddBeastmasterScripts()
{
    new BeastmasterWorld();
    new BeastmasterPet();
    new BeastmasterPlayer();
    new BeastmasterCommands();
}
