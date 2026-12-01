#pragma once

#include <DecisionLog.h>
#include <IBeat.h>
#include <PluginThread.h>
#include <Snapshot.h>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

#include <nlohmann/json_fwd.hpp>

namespace SKSE
{
    class SerializationInterface;
}

// BeatSystem — the Narrative Beat System's master poll driver and top-
// level state owner.
//
// Runs a dedicated worker thread on a 250ms cadence (configurable via
// iBeatSystemPollIntervalMs). Each tick reads the three engine gates
// (paused / combat / dialogue), builds a TickMode, and dispatches based
// on the top-level state:
//   NO_BEAT_RUNNING — increment global cooldown counter under Normal mode
//   BEAT_RUNNING    — call the running beat's Tick(mode, state)
//
// The top-level state lives in the SKSE co-save record 'NBSY'. Step 4
// stands up the master poll and in-memory state only; Step 5 wires
// cosave; Step 6 wires the Director's beat-select handshake
// (ConsiderBeat / StartBeat).
//
// See docs/implementation/PHASE_06_BEAT_SYSTEM_REFACTOR.md.
namespace NarrativeEngine::BeatSystem
{
    // Top-level state's cosave record ID. Frozen — changing it orphans
    // saved payloads.
    inline constexpr std::uint32_t kRecordTypeId = 'NBSY';

    // Top-level machine state.
    enum class TopLevelState : std::uint8_t
    {
        NO_BEAT_RUNNING,
        BEAT_RUNNING,
    };

    // Start the master poll worker thread. Idempotent. Call once at
    // kDataLoaded after BeatRegistry::Initialize.
    void Initialize();

    // Signal the worker to exit and join. Idempotent. Safe from any
    // thread.
    void Shutdown();

    // Read-only accessors — thread-safe under an internal mutex. All
    // return snapshots; the underlying state may have changed by the
    // time the caller uses the value.
    TopLevelState GetTopLevelState();
    std::string GetRunningBeatName();
    std::uint32_t GetGlobalCooldownMs();

    // In-flight query for the dashboard: name, wall-clock start time,
    // and current BeatState. Populated only when the top-level state
    // is BEAT_RUNNING.
    struct InFlightInfo
    {
        std::string name;
        double startedAtRealSeconds = 0.0;
        BeatState state = BeatState::NOT_RUNNING;
    };
    // Returns std::nullopt when no beat is in flight.
    std::optional<InFlightInfo> GetInFlightInfo();

    // Anti-repetition ring, for the dashboard. `suppressedCount` is how
    // many beat names are currently inside
    // `iBeatRepetitionWindowSeconds` and therefore excluded from the
    // candidate list; `soonestExpirySeconds` is how long until the
    // first of them becomes eligible again.
    //
    // WALL-CLOCK seconds, not the active-play clock the global cooldown
    // runs on: the ring stamps EventLogUtil::NowUnixSeconds() and
    // compares against it, so it keeps running through pause, combat
    // and dialogue. Zero on both fields when nothing is suppressed.
    struct RepetitionWindowInfo
    {
        int suppressedCount = 0;
        double soonestExpirySeconds = 0.0;
    };
    RepetitionWindowInfo GetRepetitionWindowInfo();

    // Per-evaluation hook called from EvaluationPipeline on the plugin
    // thread after ParseDecision produces a provisional record. Takes
    // ownership of snapshot and rec.
    //
    // Walks the top-level gates (already-running / cooldown / phase
    // dwell / global preconditions / candidate availability), fires
    // the beat-select LLM when the gates pass and there is at least
    // one candidate, and eventually calls onFinalized exactly once
    // (from the main thread, since the finalize path re-checks
    // preconditions and calls beat->OnStart). When no candidates
    // survive filtering, skips cleanly with ApplyDecision + onFinalized.
    //
    // Gate walk runs on the plugin thread. Engine-touching work (
    // BuildBeatContext, precondition probes, per-beat IsAvailable,
    // sender-candidate collection) is bundled into a single
    // MainThread::Run hop. The LLM round-trip uses the synchronous
    // SkyrimNetAPI wrapper — the caller is already single-flighted via
    // EvaluationPipeline::g_inFlight so blocking the plugin thread is
    // acceptable.
    using FinalizedCallback = std::function<void()>;
    void ConsiderBeat(const PluginThread::Token& pt,
                      Snapshot snapshot,
                      DecisionLog::DecisionRecord rec,
                      FinalizedCallback onFinalized);

    // Public entry point for handing dispatch control to a specific
    // registered beat. Plugin thread. Sets the top-level state to
    // BEAT_RUNNING with the given name, seeds the beat's OnStart from
    // the LLM-supplied parameters JSON, and stamps
    // BeatRegistry::MarkDispatched. Builds a fresh BeatContext from
    // the current snapshot so the beat sees live world state.
    //
    // No-op when a beat is already running or when `name` isn't in the
    // registry. Logs and returns cleanly in both cases.
    //
    // Called by ConsiderBeat's LLM response path via StartBeatInternal
    // and exposed publicly for cosave restore / direct-startup paths.
    void StartBeat(const PluginThread::Token&, const std::string& name, const nlohmann::json& parameters);

    // Debug / dashboard entry point for force-dispatching a specific
    // beat. Bypasses every ConsiderBeat gate except the single-flight
    // lock and the global preconditions (start-of-play hold / combat /
    // dialogue / scripted scene / DND cell). Still runs the beat-select LLM against a
    // one-element candidate list so parameter validation flows through
    // the same code path as the normal dispatch.
    //
    // No-op when a beat is already running or when `name` isn't in the
    // registry. Logs and returns cleanly in both cases.
    void ForceDispatchBeat(std::string_view name);

    // Debug / dashboard entry point for aborting the currently in-
    // flight beat. Main thread — the MainThread::Token proves the
    // caller is on the game thread and is forwarded straight into
    // IBeat::Abort so the beat can call its own main-thread cleanup
    // helper directly. Calls the beat's IBeat::Abort to synchronously
    // unwind its world-side effects, then forces the top-level state
    // back to NO_BEAT_RUNNING and clears the global cooldown so a
    // fresh dispatch can be considered on the next Director tick.
    //
    // No-op (returns false) when no beat is currently in flight.
    // Already-persisted memories and already-spoken narrations are
    // NOT rolled back — abort stops the in-progress beat only.
    bool AbortRunningBeat(const MainThread::Token& mt);

    // Start-of-play hold. A new game should not open with a beat: the
    // player is still setting up, and nothing has happened yet that a
    // visit, a letter or an ambush could be about. So OnNewGame arms a
    // hold that refuses every beat, and PollStartOfPlay releases it once
    // the player has taken direct control of their character -- the
    // movement controls enabled, held through a few seconds of unpaused
    // play. On release every registered beat's own per-beat cooldown
    // starts at that game hour, so each waits out its full cooldown
    // (24 game hours by default) before it can fire, and the global
    // active-play cooldown restarts from zero.
    //
    // The hold is persisted in the 'NBSY' record, so a save made before
    // the player took control loads still armed. Loading never arms it.
    //
    // OnNewGame runs in the kNewGame handler, after OnRevert.
    // PollStartOfPlay runs on the master poll every cycle and is a no-op
    // unless armed; `elapsedMs` is the time since the previous poll.
    void OnNewGame();
    bool IsAwaitingStartOfPlay();
    void PollStartOfPlay(const PluginThread::Token& pt, std::uint32_t elapsedMs);

    // Co-save handlers — implementations land in Step 5.
    void OnSave(SKSE::SerializationInterface* intfc);
    void OnLoad(SKSE::SerializationInterface* intfc, std::uint32_t version, std::uint32_t length);
    void OnRevert();
} // namespace NarrativeEngine::BeatSystem
