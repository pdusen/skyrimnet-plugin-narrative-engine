#include <EngineUtils.h>

#include <RE/Skyrim.h>

#include <cctype>
#include <string_view>

namespace NarrativeEngine::EngineUtils
{
    double GetCurrentGameHours()
    {
        auto* calendar = RE::Calendar::GetSingleton();
        return calendar ? static_cast<double>(calendar->GetHoursPassed()) : 0.0;
    }

    double GetCurrentGameHours(const MainThread::Token&)
    {
        return GetCurrentGameHours();
    }

    bool IsGamePaused()
    {
        auto* ui = RE::UI::GetSingleton();
        return ui != nullptr && ui->GameIsPaused();
    }

    bool IsGamePaused(const MainThread::Token&)
    {
        return IsGamePaused();
    }

    bool IsPlayerInCombat()
    {
        auto* pc = RE::PlayerCharacter::GetSingleton();
        return pc != nullptr && pc->IsInCombat();
    }

    bool IsPlayerInCombat(const MainThread::Token&)
    {
        return IsPlayerInCombat();
    }

    bool IsPlayerInDialogue()
    {
        auto* ui = RE::UI::GetSingleton();
        if (!ui)
            return false;
        return ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME);
    }

    bool IsPlayerInDialogue(const MainThread::Token&)
    {
        return IsPlayerInDialogue();
    }

    bool IsPlayerMovementEnabled()
    {
        auto* controls = RE::ControlMap::GetSingleton();
        return controls != nullptr && controls->IsMovementControlsEnabled();
    }

    bool IsPlayerMovementEnabled(const MainThread::Token&)
    {
        return IsPlayerMovementEnabled();
    }

    bool IsGhostRecord(const RE::TESNPC* npc, const LanguageTable::Table& table)
    {
        if (npc == nullptr) {
            return false;
        }
        if (npc->IsGhost()) {
            return true;
        }
        // The ones the flag misses, usually because their spectral quality
        // comes from an ability or a race instead, but whose name says so:
        // the language file's [Matching] Ghost check says how.
        const char* name = npc->GetName();
        if (name == nullptr) {
            return false;
        }
        const auto& rules = table.Matching();
        const auto* ghost = rules.Find("Ghost");
        return ghost != nullptr && ghost->Fires(name, rules.options);
    }

    TextTemplate::Sex SexOf(const RE::TESNPC* npc)
    {
        if (npc == nullptr) {
            return TextTemplate::Sex::Other;
        }
        return npc->GetSex() == RE::SEX::kFemale ? TextTemplate::Sex::Female : TextTemplate::Sex::Male;
    }

    TextTemplate::Sex SexOf(RE::FormID npc)
    {
        return SexOf(RE::TESForm::LookupByID<RE::TESNPC>(npc));
    }

    bool IsGhost(const RE::Actor* actor)
    {
        if (actor == nullptr) {
            return false;
        }
        return actor->IsGhost() || IsGhostRecord(const_cast<RE::Actor*>(actor)->GetActorBase());
    }

    namespace
    {
        // The one safe way to reach the fast-travel event source.
        // `AsTESFastTravelEndEventSource()` is CommonLibSSE-NG's
        // runtime-aware accessor: it hands back the relocated member on
        // SE/AE and a null pointer on VR, where the holder simply has no
        // such base class. The templated
        // `ScriptEventSourceHolder::AddEventSink<TESFastTravelEndEvent>`
        // routes through the same accessor but immediately dereferences
        // the result, so on VR it faults on a null + 0x48 read.
        RE::BSTEventSource<RE::TESFastTravelEndEvent>* GetFastTravelEndEventSource()
        {
            auto* holder = RE::ScriptEventSourceHolder::GetSingleton();
            return holder ? holder->AsTESFastTravelEndEventSource() : nullptr;
        }
    } // namespace

    bool AddFastTravelEndSink(RE::BSTEventSink<RE::TESFastTravelEndEvent>* sink)
    {
        auto* source = GetFastTravelEndEventSource();
        if (!source || !sink)
            return false;
        source->AddEventSink(sink);
        return true;
    }

    bool RemoveFastTravelEndSink(RE::BSTEventSink<RE::TESFastTravelEndEvent>* sink)
    {
        auto* source = GetFastTravelEndEventSource();
        if (!source || !sink)
            return false;
        source->RemoveEventSink(sink);
        return true;
    }
} // namespace NarrativeEngine::EngineUtils
