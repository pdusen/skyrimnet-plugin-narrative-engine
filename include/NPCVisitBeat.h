#pragma once

#include <IBeat.h>
#include <SenderCooldownTable.h>

#include <SKSE/SKSE.h>

#include <RE/Skyrim.h>

#include <optional>
#include <string>

// NPCVisitBeat — the Narrative Beat System's face-to-face social beat.
//
// A known NPC (chosen by the beat-select LLM from the player's recent
// engagement history) is warped onto a point on the road between their
// home and the player, out of sight, walks up to the player under a
// Follow package, and holds an in-person conversation whose turns are
// driven through SkyrimNet's ExecuteAction API. See
// PHASE_05_NPC_VISIT_ACTION.md for the underlying design,
// PHASE_06_BEAT_SYSTEM_REFACTOR.md for the beat-lifecycle refactor, and
// PHASE_14_VISIT_BEAT_REFACTOR.md for where the arrival point comes
// from and why the aliases are force-filled.
//
// Lifecycle (four-state per-beat model):
//   COMPOSE — a sub-state machine: fire the compose LLM, search for an
//             arrival point (VisitArrivalPoint), snapshot the
//             pre-dispatch pose and plant the return anchor,
//             EnsureQuestStarted, warp the sender in and dispatch both
//             force-fills, read the aliases back a tick later, then bind
//             the package and begin the StuckRecovery escort. On success
//             → RUNNING (quest already at Stage 10 = Salutation); on any
//             failure → CLEANUP with failure_reason.
//   RUNNING — dispatches on quest stage each Normal-mode Tick:
//               Stage 10 (Salutation) — approach-distance / timeout, and a
//                                       rollback if the player changes cell
//                                       into somewhere a visit could not
//                                       start (also watched during COMPOSE).
//                                       Through a door it is immediate; on
//                                       the same side of one it waits while
//                                       the visitor is near and in view.
//               Stage 20 (Discuss)    — internal three-way substate cycle
//                                       (Discussing / OnHold / ReEngage) that
//                                       drives the speech sampler + conclusion
//                                       poll while free, pauses on any-party
//                                       combat (with combat-stuck watchdog),
//                                       and re-fires the resumption narration
//                                       on approach after combat clears — no
//                                       quest-stage change during the cycle
//               Stage 30 (Valediction)— closing narration + dwell
//               Stage 50 (ReturnHome) — distance / LOS / cell / timeout
//               Stage 60 / 200        — terminal → CLEANUP
//             A fast travel rolls the visit back before the opening line,
//             and after it records the walk-out silently and aborts.
//   CLEANUP — send the sender home if alive (to the return anchor, or
//             to the snapshotted position when there is none), end the
//             visit in the quest script and dispatch the Shutdown
//             fragment, wait for both aliases to empty and the quest to
//             drop to Stage 0, then return to NOT_RUNNING. A quest that
//             never comes to rest gets the stale-fill repair after ~10s.
//
// Every call that fills or empties the aliases carries the visit's id,
// and the quest script refuses a fill for a visit it has been told is
// over. The VM runs separately-queued calls in no promised order, and a
// fill landing after its visit's shutdown used to leave the actor in the
// alias of a stopped quest for good.
namespace NarrativeEngine
{
    class NPCVisitBeat : public IBeat
    {
    public:
        std::string Name() const override;
        BeatPolarity Polarity() const override;
        bool IsAvailable(const BeatContext& ctx) const override;
        void OnStart(const BeatContext& ctx, const nlohmann::json& parameters) override;
        TickResult Tick(const PluginThread::Token& pt, TickMode mode, BeatState state) override;
        double RemainingCooldownGameHours() const override;
        void StartCooldownAt(const PluginThread::Token& pt, double gameHours) override;
        void Abort(const MainThread::Token& mt) override;
    };

    namespace NPCVisitBeat_Init
    {
        // Resolve `_ne_VisitQuest`, its two reference aliases (Sender
        // and ReturnAnchor), the XMarkerHeading both runtime markers are
        // placed from, and wire the death sink. Called at kDataLoaded
        // after Settings::Load.
        void Initialize();
    } // namespace NPCVisitBeat_Init

    namespace NPCVisitBeat_Repair
    {
        // Empty the visit quest when it holds somebody no visit is running
        // for: send them home to the anchor the quest still holds, and have
        // the quest script clear both aliases, delete that anchor, and stop
        // the quest if it still reads a stage. Returns whether there was
        // anything to clear.
        //
        // A fill that lands after the quest has shut down survives every
        // later shutdown, and leaves its actor following the player under
        // the visit's own package for good. Deciding that no visit owns
        // what is in there is the caller's job; this does not ask.
        bool RepairStaleVisitQuest(const MainThread::Token& mt, const char* trigger);

        // The idle watchdog, fed the unpaused seconds since the last poll
        // from Tick.cpp. Every 30s it looks at the quest while no visit is
        // in flight, releases any actor the viability filters reported as
        // still carrying the quest's alias record, and repairs a quest it
        // finds holding somebody on two looks in a row.
        void Poll(const PluginThread::Token& pt, double unpausedElapsedSeconds);

        // Forget the watchdog's state and the actors it was to release.
        void OnRevert();
    } // namespace NPCVisitBeat_Repair

    namespace NPCVisitBeat_Testing
    {
        // Replace the wall clock the beat measures its own timers
        // against. Passing nullptr restores the real one.
        //
        // The beat's approach timeout, dwell timers and escort cadence
        // are all deltas against steady_clock sampled on each Tick. A
        // test that wants to watch one of those fire otherwise has to
        // spend the real seconds, which makes it slow and makes it
        // depend on how loaded the machine is -- the escort case ran for
        // eleven seconds and still raced. With a clock it can drive, the
        // same case is exact and instant.
        //
        // Production never calls this and the pointer stays null there,
        // so the only cost on the real path is one atomic load per Tick.
        void SetClock(double (*clock)());

        // Run what the fast-travel sink runs when the player arrives.
        //
        // The sink is registered on an event source the harness cannot
        // fire, so this is the only way a test reaches the handler. It is
        // the same call the sink makes, on the same thread.
        void FastTravel(const MainThread::Token& mt);
    } // namespace NPCVisitBeat_Testing

    namespace NPCVisitBeat_Query
    {
        // The Discuss stage runs an internal three-way substate cycle
        // (Discussing / OnHold / ReEngage) that the dashboard's phase
        // display needs to distinguish. Not persisted; snapshot only.
        enum class DiscussSubPhase : std::uint8_t
        {
            Discussing,
            OnHold,
            ReEngage,
        };

        DiscussSubPhase GetDiscussSubPhase();

        // Whether the visit quest holds `actor`: in its Sender alias, or by
        // a record of that alias left on the actor after the alias itself
        // let go. Main thread. The second kind is queued for the watchdog
        // to release. Visit candidates are filtered on this -- the only
        // sender the quest should hold is the current visit's, and nobody
        // is picked while a visit is in flight.
        bool IsHeldByVisitQuest(RE::Actor* actor);

        // What the visit quest holds right now, for the dashboard and the
        // watchdog. Main thread.
        //
        // `stale` is anything left with no visit in flight -- a sender or
        // anchor still in the aliases, or a stage still read -- and is what
        // the watchdog repairs. `stuckVisitor` is the narrower thing a
        // player is told about: an actual NPC in the Sender alias, no visit
        // in flight, and that true for 10s of unpaused play since a visit
        // last ended or a repair was last sent in, so a teardown still
        // landing is never shown as a stuck visitor.
        struct QuestHold
        {
            RE::FormID senderFormID = 0;
            std::string senderName;
            RE::FormID anchorFormID = 0;
            std::uint16_t stage = 0;
            bool visitInFlight = false;
            bool stale = false;
            bool stuckVisitor = false;
        };
        QuestHold GetQuestHold();
    } // namespace NPCVisitBeat_Query

    namespace NPCVisitBeat_Cooldowns
    {
        // Stamp the per-sender cooldown for `senderNpcFormID`, and the
        // per-beat cooldown with it. Called when the Salutation →
        // Discuss transition fires — the moment we know the sender
        // actually arrived and delivered their opening line.
        // Rolled-back / hard-aborted visits deliberately do NOT stamp.
        void OnVisitCompleted(RE::FormID senderNpcFormID);

        // Stamp the per-sender memory watermark at Valediction entry
        // — the moment we know the beat has landed. Independent of
        // OnVisitCompleted's cooldown stamp; the two solve different
        // problems (cooldown throttles frequency; watermark filters
        // memory eligibility). Rolled-back / hard-aborted visits
        // deliberately do NOT stamp.
        void OnVisitReachedValediction(RE::FormID senderNpcFormID);

        // Filter helper — returns true if this sender is currently
        // within their per-sender cooldown window. Called by
        // VisitComposer during candidate viability filtering.
        bool IsSenderOnCooldown(RE::FormID senderNpcFormID);

        // Per-sender memory watermark accessor. Returns the absolute
        // game-hours of this sender's last completed visit (Valediction
        // entry), or nullopt if this sender has never visited through
        // the beat. Used by SenderCandidatePool as a hard filter that
        // drops memories predating the previous visit — prevents
        // re-selecting the same sender to visit about the same memory
        // a second time. Independent of IsSenderOnCooldown, which
        // decays; the watermark does not.
        std::optional<double> GetSenderMemoryWatermarkGameHours(RE::FormID senderNpcFormID);

        // How many senders the visit beat is currently holding back,
        // and the game-hours until the first becomes eligible. For the
        // dashboard: the useful question there is "when could a visit
        // pick somebody again", not whether one named NPC is held.
        SenderCooldownTable::PendingSummary SummarizeSenderCooldowns();
    } // namespace NPCVisitBeat_Cooldowns

    namespace NPCVisitBeat_Timers
    {
        // The two wall-time deadlines a visit in flight is running
        // against, for the dashboard.
        //
        // Both are measured on the ACTIVE-PLAY clock -- NormalElapsedNow,
        // which advances only under TickMode::Normal -- so they are
        // frozen in combat and in dialogue as well as while paused,
        // and they do not run down while the dashboard showing them is
        // open. `active` is false for a phase that is not currently
        // running.
        struct TimeoutInfo
        {
            bool approachActive = false;
            double approachRemainingSeconds = 0.0;
            bool returnHomeActive = false;
            double returnHomeRemainingSeconds = 0.0;
        };
        TimeoutInfo Get();
    } // namespace NPCVisitBeat_Timers

    namespace NPCVisitBeat_Persistence
    {
        // Per-beat cosave record — carries the per-sender cooldown
        // table. Frozen — changing it orphans data.
        inline constexpr std::uint32_t kRecordTypeId = 'NBVS';

        void OnSave(SKSE::SerializationInterface* intfc);
        void OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t length);
        void OnRevert();
    } // namespace NPCVisitBeat_Persistence
} // namespace NarrativeEngine
