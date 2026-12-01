#include <Plugin.h>

#include <AmbushAttackerGroups.h>
#include <AmbushBeat.h>
#include <AsyncDispatch.h>
#include <BeatRegistry.h>
#include <BeatSystem.h>
#include <BeatWorkDispatch.h>
#include <CharacterBios.h>
#include <CombatEventLog.h>
#include <CourierUtils.h>
#include <DashboardUIManager.h>
#include <DecisionLog.h>
#include <Decorators.h>
#include <EditorIds.h>
#include <EvalDispatch.h>
#include <EventHistoryWriter.h>
#include <FineRoads.h>
#include <GossipClaims.h>
#include <GossipContent.h>
#include <GossipDispatch.h>
#include <GossipGraph.h>
#include <GossipHarvest.h>
#include <GossipLog.h>
#include <GossipSim.h>
#include <GossipTick.h>
#include <HoldGrid.h>
#include <LetterPool.h>
#include <Localization.h>
#include <logger.h>
#include <MainThread.h>
#include <MCMEventSink.h>
#include <NPCLetterBeat.h>
#include <NPCVisitBeat.h>
#include <PhaseTracker.h>
#include <PlotDispatch.h>
#include <PlotFactionRoster.h>
#include <PlotItemPool.h>
#include <PlotLog.h>
#include <PlotMenus.h>
#include <PlotPopulation.h>
#include <PlotRecipes.h>
#include <PlotSerialize.h>
#include <PlotState.h>
#include <PlotTick.h>
#include <PrismaUI.h>
#include <Settings.h>
#include <SkyrimNetAPI.h>
#include <Tick.h>
#include <TravelEventLog.h>
#include <TravelGraph.h>
#include <VisitorTravelLog.h>
#include <VisitState.h>
#include <WeatherEventLog.h>

#include <Windows.h>

#include <algorithm>
#include <filesystem>
#include <memory>
#include <system_error>

namespace NarrativeEngine
{
    namespace
    {
        // Square the visit quest with what the co-save says is running.
        // Main thread, once a load has finished.
        //
        // The two are saved separately -- the quest and its alias fills in
        // the save itself, the visit's state partly in the co-save and
        // partly nowhere -- and nothing else ever compares them. A visit in
        // flight when the save was made comes back with its sub-phase,
        // latches and poll all reset, which leaves it unable to finish, so
        // it is aborted rather than resumed. A quest still holding somebody
        // with no visit running is a fill that outlived its visit, and is
        // cleared.
        void ReconcileVisitQuestAfterLoad(const MainThread::Token& mt)
        {
            // NPCVisitBeat::Name(), the key BeatSystem records the beat by.
            if (BeatSystem::GetRunningBeatName() == "npc_visit") {
                logger::warn("Plugin: a visit was in flight when this save was made and cannot be resumed -- "
                             "aborting it");
                BeatSystem::AbortRunningBeat(mt);
                return;
            }
            NPCVisitBeat_Repair::RepairStaleVisitQuest(mt, "load");
        }

        // One-shot presence trace for a candidate SKSE dependency DLL.
        // Uses GetModuleHandleA so it reports the actual "SKSE loaded
        // this into our process" state — not just "the file exists on
        // disk". The distinction matters: a dll present on disk but
        // rejected by SKSE (version mismatch, address library miss)
        // won't show up in GetModuleHandle even though the file check
        // says "installed".
        void TraceLoadedModule(const char* dllName)
        {
            HMODULE mod = ::GetModuleHandleA(dllName);
            if (!mod) {
                logger::trace("Plugin[trace]: dependency probe — '{}' NOT loaded into process", dllName);
                return;
            }
            char path[MAX_PATH]{};
            const DWORD n = ::GetModuleFileNameA(mod, path, static_cast<DWORD>(sizeof(path)));
            logger::trace("Plugin[trace]: dependency probe — '{}' loaded at {} (path='{}')",
                          dllName,
                          static_cast<const void*>(mod),
                          n ? std::string{path, path + n} : std::string{"<GetModuleFileName failed>"});
        }

        // One-shot presence trace for an on-disk asset that a plugin
        // dependency reads at runtime. Separate from the loaded-module
        // probe above because the two failure modes are distinct — MCM
        // Helper's dll can be loaded while its config JSON is missing,
        // or vice versa.
        void TraceAssetPresence(const char* label, const char* relPath)
        {
            std::error_code ec;
            const std::filesystem::path rel{relPath};
            const auto abs = std::filesystem::absolute(rel, ec);
            const std::string absStr = ec ? std::string{relPath} : abs.string();
            const bool exists = !ec && std::filesystem::exists(abs, ec);
            if (!exists) {
                logger::trace("Plugin[trace]: asset probe — {} MISSING at '{}' (rel='{}')", label, absStr, relPath);
                return;
            }
            std::error_code szEc;
            const auto sz = std::filesystem::file_size(abs, szEc);
            logger::trace("Plugin[trace]: asset probe — {} present at '{}' ({} bytes)",
                          label,
                          absStr,
                          szEc ? 0ull : static_cast<unsigned long long>(sz));
        }

        // MCM Helper installs both an SKSE dll and a Papyrus script
        // (MCM_ConfigBase.pex) that _ne_MCM.psc extends. NarrativeEngine's
        // MCM page only appears when BOTH sides are present AND the
        // config.json is where MCM Helper expects to find it. A missing
        // piece explains the "MCM won't show up" report even though the
        // NarrativeEngine plugin itself booted cleanly.
        void TraceMcmEcosystem()
        {
            logger::trace("Plugin[trace]: MCM ecosystem probe — begin");
            TraceLoadedModule("MCMHelper.dll");
            TraceLoadedModule("PrismaUI.dll");
            // MCM Helper's config JSON — path is hard-coded into MCM
            // Helper's discovery pass, so this is the exact spot it looks.
            TraceAssetPresence("MCM Helper config JSON", "Data/MCM/Config/NarrativeEngine/config.json");
            // Companion PEX for _ne_MCM.psc — extends MCM_ConfigBase and
            // is what SkyUI's MCM discovery attaches to at runtime. If
            // this is missing the page can't appear regardless of the
            // rest of the ecosystem.
            TraceAssetPresence("_ne_MCM compiled Papyrus", "Data/Scripts/_ne_MCM.pex");
            // MCM_ConfigBase.pex ships with MCM Helper — required base
            // class for _ne_MCM. Missing implies MCM Helper's script
            // package wasn't installed alongside the dll.
            TraceAssetPresence("MCM_ConfigBase compiled Papyrus", "Data/Scripts/MCM_ConfigBase.pex");
            // The MCM overrides INI is what MCM Helper writes when the
            // player interacts with the page. Its absence is corroborating
            // evidence that MCM has never been opened.
            TraceAssetPresence("MCM overrides INI", "Data/MCM/Settings/NarrativeEngine.ini");
            // PrismaUI dashboard html — where DashboardUIManager tries
            // to load its view from.
            TraceAssetPresence("PrismaUI dashboard html", "Data/PrismaUI/views/NarrativeEngine/dashboard/index.html");
            logger::trace("Plugin[trace]: MCM ecosystem probe — end");
        }

        void OnMessage(SKSE::MessagingInterface::Message* msg)
        {
            if (!msg) {
                return;
            }

            switch (msg->type) {
            case SKSE::MessagingInterface::kDataLoaded:
                logger::info("OnMessage: kDataLoaded");
                // MCM ecosystem probe runs BEFORE Settings::Load so the
                // trace ordering reads top-down: "here's what's on disk /
                // loaded" then "here's what we then read from the ini
                // files". Keeps kickoff-time diagnostics grouped.
                TraceMcmEcosystem();
                // Settings::Load() runs FIRST so later subsystems can
                // consult the populated Config when they initialize.
                Settings::Load();
                // Localization reads its [Localization] override from
                // Settings, and must publish the session's language table
                // before any subsystem below can render a sentence.
                Localization::Load();
                // EditorIds inverts the engine's EditorID table, which is
                // complete by kDataLoaded. Before every subsystem below:
                // HoldGrid, gossip and plots all read forms' EditorIDs while
                // they initialize, and most forms can only name themselves
                // through this index.
                EditorIds::Initialize();
                // MCMEventSink listens for _ne_MCM.psc's ModEvent so the
                // MCM-rebound hotkey can overwrite the INI-loaded default
                // once a save fires OnGameReload. Register before any
                // subsystem that reads dashboardHotkey* so the sink is
                // ready when the first Papyrus event lands.
                MCMEventSink::Initialize();
                DecisionLog::SetMaxEntries(
                    static_cast<std::size_t>(std::max(0, Settings::Get().decisionLogMaxEntries)));
                SkyrimNetAPI::Initialize();
                // Decorators must register AFTER SkyrimNetAPI::Initialize
                // (it null-checks SkyrimNet availability internally).
                Decorators::Register();
                PrismaUI_API::Initialize();
                // DashboardUIManager creates the PrismaUI view and
                // registers the hotkey sink; gracefully no-ops when
                // PrismaUI is unavailable.
                DashboardUIManager::Initialize();
                // CombatEventLog hooks SKSE's combat/hit/bleedout
                // events. Safe to register at kDataLoaded — the event
                // source holder exists by then.
                CombatEventLog::Initialize();
                // WeatherEventLog is pure-poll (no sinks). Initialize
                // here for logging symmetry; Tick drives its Poll.
                WeatherEventLog::Initialize();
                // HoldGrid: one-shot BFS partition of exterior cells
                // to holds. Runs BEFORE TravelEventLog::Initialize so
                // Region::ForPlayer can use it as a fast-path from the
                // very first Poll. ~10s of ms on vanilla data.
                HoldGrid::Initialize();
                // TravelGraph: experimental road graph reconstructed
                // from the NAVI record's precomputed preferred-path
                // chains. Diagnostic only — nothing consumes it yet.
                // Independent of HoldGrid; ordered after it purely to
                // keep the two world-geometry builds adjacent in the
                // log.
                TravelGraph::Initialize();
                // FineRoads: high-resolution local road graph built from
                // navmesh triangle flags as cells load. Tick drives the
                // grid poll; Initialize only registers the module.
                FineRoads::Initialize();
                // AttackerGroups parses the user-editable ambush group
                // table. Must run AFTER HoldGrid::Initialize because its
                // hold validation resolves BGSLocations by EditorID, and
                // because a group's RequireHold is ultimately compared
                // against the grid's answer.
                AmbushAttackerGroups::Load();
                // TravelEventLog: registers TESFastTravelEndEvent sink
                // in Step 7. Tick drives the location-diff Poll.
                TravelEventLog::Initialize();
                // EventHistoryWriter: opens the rotating history log
                // at OnSessionStart (kNewGame / kPostLoadGame).
                // Initialize just registers the module.
                EventHistoryWriter::Initialize();
                // GossipGraph: the static social graph the rumor
                // simulation runs over. Ordered after HoldGrid purely to
                // keep the one-shot world-data builds together; it has
                // no dependency on the grid. No-op unless bGossipEnabled.
                GossipGraph::Initialize();
                // GossipLog only registers here; the trace file itself
                // is opened per save-game session in OnSessionStart.
                GossipLog::Initialize();
                VisitorTravelLog::Initialize();
                GossipClaims::Initialize();
                GossipSim::Initialize();
                GossipContent::Initialize();
                GossipHarvest::Initialize();
                GossipTick::Initialize();
                AsyncDispatch::Start();
                EvalDispatch::Start();
                // The gossip simulation's own worker. Third instance of
                // the dedicated-worker pattern, for the same reason as
                // EvalDispatch: its jobs block for seconds and must not
                // sit in the cadenced AsyncDispatch queue.
                //
                // No Stop() call site here, matching the other two —
                // nothing tears the plugin down before the process
                // exits. GossipDispatch::Stop() cancels before joining
                // so that whenever a shutdown path does appear, it can
                // stop this worker without waiting out an LLM timeout.
                GossipDispatch::Start();
                // The plot simulation's own worker. Fourth instance of
                // the same pattern, and the case for it is the strongest
                // yet: a plot tick can make several blocking LLM calls
                // in sequence (birth, adaptation, and a memory
                // composition per step transition).
                //
                // Started even when bPlotsEnabled is false. The worker
                // is idle at rest -- nothing is enqueued unless the
                // scheduler runs -- and starting it unconditionally
                // keeps the enable flag a question about the simulation
                // rather than about thread lifetime.
                // PlotLog only registers here; the trace file itself is
                // opened per save-game session in OnSessionStart.
                PlotLog::Initialize();
                Plots::Initialize();
                PlotTick::Initialize();
                // After GossipGraph::Initialize: plots read their
                // population from the graph gossip already builds, plus
                // the faction ranks it does not carry.
                // Before the population is built: casting reads
                // standing out of the roster, so the roster has to
                // exist first.
                PlotFactionRoster::Load();
                // Same shape as the roster and for the same reason: the
                // model is handed a menu of resolved forms rather than
                // being trusted to name an object that exists.
                PlotItemPool::Load();
                // The recipes a crafting step names, read the same way and
                // for the same reason.
                PlotRecipes::Load();
                PlotPopulation::Build();
                // After both: the menus are drawn from the population's
                // settlements, the roster's factions and the item pool,
                // so all three have to exist first.
                PlotMenus::BuildWorld();
                PlotDispatch::Start();
                // Must start before BeatSystem::Initialize — the poll
                // starts enqueuing here as soon as a beat is running.
                BeatWorkDispatch::Start();
                BeatRegistry::Initialize();
                BeatSystem::Initialize();
                // Every beat registers unconditionally. Its bEnableXxx
                // setting seeds the registry entry's enabled flag (see
                // BeatRegistry::Register), and AvailableMatching already
                // skips disabled entries — so skipping registration
                // outright would be a redundant second gate with a nasty
                // side effect: a disabled beat wouldn't appear in the
                // dashboard's Dispatch tab at all, leaving no way to
                // turn it back on now that those toggles persist.
                BeatRegistry::Register(std::make_unique<NPCLetterBeat>());
                BeatRegistry::Register(std::make_unique<NPCVisitBeat>());
                AmbushBeat_Init::Initialize();
                BeatRegistry::Register(std::make_unique<AmbushBeat>());
                // Resolve the 20 _ne_PooledLetterNN EditorIDs to Book
                // FormIDs. Must run AFTER kDataLoaded fires the rest
                // of the registry chain because TESForm lookups by
                // EditorID rely on powerofthree's Tweaks (or similar)
                // having populated the lookup table by now.
                LetterPool::Initialize();
                // Install the MinHook detours that route engine
                // book-body reads through the pool's content cache.
                LetterPool::InstallHooks();
                // Register the MenuOpenCloseEvent sink so the pool
                // can detect when a letter the player opened gets
                // closed (the "read" lifecycle edge).
                LetterPool::RegisterMenuEventSink();
                // TESContainerChangedEvent sink drives MarkDelivered
                // (courier → player) and the discard / drop recycle
                // paths.
                LetterPool::RegisterContainerEventSink();
                // Resolve WICourier, per-slot delivery quests, and
                // the sender-marker faction. Must run AFTER
                // LetterPool::Initialize (the per-slot quest cache
                // is keyed against LetterPool slot indices).
                NPCLetterBeat_Init::Initialize();
                // Unconditional for the same reason as registration: a
                // beat toggled back on at runtime needs its forms
                // already resolved.
                NPCVisitBeat_Init::Initialize();
                break;
            case SKSE::MessagingInterface::kNewGame:
                logger::info("OnMessage: kNewGame");
                DecisionLog::Clear();
                CourierUtils::OnRevert();
                CombatEventLog::OnRevert();
                WeatherEventLog::OnRevert();
                TravelEventLog::OnRevert();
                BeatSystem::OnRevert();
                NPCLetterBeat_Persistence::OnRevert();
                NPCVisitBeat_Persistence::OnRevert();
                AmbushBeat_Persistence::OnRevert();
                // After every beat's OnRevert: the hold's release stamps
                // their cooldowns, and nothing may clear those afterwards.
                BeatSystem::OnNewGame();
                VisitState::OnRevert();
                GossipDispatch::CancelAll();
                GossipSim::OnRevert();
                GossipClaims::OnRevert();
                PlotDispatch::CancelAll();
                PlotSerialize::OnRevert();
                // Before PlotTick::OnSessionStart, which re-bases the
                // schedule: the first tick after it should already have
                // real travel distances rather than the hold proxy.
                PlotPopulation::OnSessionStart();
                // Per save, not per session: display names are the save's.
                // Publishes the engine facts every plot tick's profile
                // refresh resolves from.
                CharacterBios::OnSessionStart();
                PlotTick::OnSessionStart();
                PlotLog::OnSessionStart();
                PhaseTracker::Reset(PhaseTracker::Phase::Exposition);
                // Rotate the history log for the new session BEFORE
                // Tick starts polling — the first Poll cycle needs the
                // file already open to actually write anything.
                EventHistoryWriter::OnSessionStart();
                // Gossip: open the trace file and re-base the simulation's
                // game-time sample, before Tick::Start so the first Poll
                // has a file to write to.
                GossipLog::OnSessionStart();
                VisitorTravelLog::OnSessionStart();
                GossipSim::OnSessionStart();
                GossipTick::OnSessionStart();
                Tick::Start();
                break;
            case SKSE::MessagingInterface::kPreLoadGame:
                logger::info("OnMessage: kPreLoadGame");
                // Stop the tick driver FIRST so an in-flight tick can't
                // fire mid-deserialize, then safe-init every subsystem
                // so OnLoad has a known baseline to overwrite.
                //
                // Every persistence module gets its OnRevert() called
                // here so that OnLoad's dispatch — which only fires
                // for records actually present in the save — starts
                // from a clean baseline. Without this, cooldown /
                // in-flight state can leak across save loads (e.g.
                // Character A's saved state persists into Character
                // B's session if B's save doesn't have the record).
                Tick::Stop();
                // Final flush + close for the outgoing session's
                // history file — must happen BEFORE the *EventLog
                // OnReverts clear the pending queues, or we'd lose
                // any events that hadn't landed on disk yet.
                EventHistoryWriter::OnSessionEnd();
                // GossipSim writes its live-rumor census through
                // GossipLog, so it must run BEFORE GossipLog closes the
                // file.
                GossipSim::OnSessionEnd();
                GossipLog::OnSessionEnd();
                PlotLog::OnSessionEnd();
                VisitorTravelLog::OnSessionEnd();
                DecisionLog::Clear();
                CourierUtils::OnRevert();
                CombatEventLog::OnRevert();
                WeatherEventLog::OnRevert();
                TravelEventLog::OnRevert();
                BeatSystem::OnRevert();
                NPCLetterBeat_Persistence::OnRevert();
                NPCVisitBeat_Persistence::OnRevert();
                AmbushBeat_Persistence::OnRevert();
                VisitState::OnRevert();
                GossipDispatch::CancelAll();
                GossipSim::OnRevert();
                GossipClaims::OnRevert();
                PlotDispatch::CancelAll();
                PlotSerialize::OnRevert();
                PlotTick::OnSessionStart();
                PlotLog::OnSessionStart();
                PhaseTracker::Reset();
                break;
            case SKSE::MessagingInterface::kPostLoadGame:
                logger::info("OnMessage: kPostLoadGame");
                // Rebuild the bleedingOut set from currently-loaded
                // high-process actors so recovery detection works for
                // any actor mid-bleedout at save time.
                CombatEventLog::OnPostLoadGame();
                // Seed WeatherEventLog's baseline category from the
                // freshly-loaded sky so the first Poll doesn't emit a
                // bogus transition event.
                WeatherEventLog::OnPostLoadGame();
                // Seed TravelEventLog's baseline snapshot too, for the
                // same reason.
                TravelEventLog::OnPostLoadGame();
                // Place the population on the road graph now that a
                // game exists. kPreLoadGame above re-bases the plot
                // schedule; this is the other half, and it has to be
                // here rather than there because the map-marker
                // references it reads do not resolve until a save is
                // actually loaded.
                PlotPopulation::OnSessionStart();
                CharacterBios::OnSessionStart();
                // Rotate + open the history log for the loaded
                // session BEFORE Tick starts polling.
                EventHistoryWriter::OnSessionStart();
                // Gossip, same ordering as kNewGame. GossipSim's
                // OnSessionStart re-bases the game-time sample, which
                // matters more here than on a new game: without it the
                // first poll after loading a day-200 save would read as
                // a 200-day jump.
                GossipLog::OnSessionStart();
                VisitorTravelLog::OnSessionStart();
                GossipSim::OnSessionStart();
                GossipTick::OnSessionStart();
                Tick::Start();
                // Queued rather than run here: the message handler holds no
                // main-thread token, and one frame later the VM the repair
                // dispatches into is certainly up.
                AsyncDispatch::EnqueueWork([](const PluginThread::Token& pt) {
                    MainThread::FireAndForget(pt,
                                              [](const MainThread::Token& mt) { ReconcileVisitQuestAfterLoad(mt); });
                });
                break;
            default:
                break;
            }
        }

        void OnSave(SKSE::SerializationInterface* intfc)
        {
            logger::debug("OnSave");
            PhaseTracker::OnSave(intfc);
            DecisionLog::OnSave(intfc);
            CombatEventLog::OnSave(intfc);
            WeatherEventLog::OnSave(intfc);
            TravelEventLog::OnSave(intfc);
            BeatSystem::OnSave(intfc);
            NPCLetterBeat_Persistence::OnSave(intfc);
            NPCVisitBeat_Persistence::OnSave(intfc);
            AmbushBeat_Persistence::OnSave(intfc);
            LetterPool::OnSave(intfc);
            VisitState::OnSave(intfc);
            // ONE image for both records. Taken here rather than inside
            // each module so the ledger and the rumors it belongs to are
            // an image of the same instant — split them and a reload can
            // restore a rumor whose source memory is no longer claimed,
            // leaving that memory free to seed a second rumor about a
            // happening already going round.
            //
            // Neither call touches live state or waits on the gossip
            // worker; a save is as fast as writing the bytes.
            const auto gossipSnapshot = GossipSim::Snapshot();
            GossipSim::OnSave(intfc, *gossipSnapshot);
            GossipClaims::OnSave(intfc, *gossipSnapshot);
            // Also snapshot-sourced, and for the same reason: a save
            // taken mid-tick must not capture a half-advanced
            // simulation.
            PlotSerialize::OnSave(intfc);
            // Future subsystems append their OnSave calls here.
        }

        void OnLoad(SKSE::SerializationInterface* intfc)
        {
            logger::debug("OnLoad");
            if (!intfc) {
                return;
            }

            std::uint32_t type{};
            std::uint32_t version{};
            std::uint32_t length{};
            while (intfc->GetNextRecordInfo(type, version, length)) {
                switch (type) {
                case PhaseTracker::kRecordTypeId:
                    PhaseTracker::OnLoad(intfc, version, length);
                    break;
                case DecisionLog::kRecordTypeId:
                    DecisionLog::OnLoad(intfc, version, length);
                    break;
                case CombatEventLog::kRecordTypeId:
                    CombatEventLog::OnLoad(intfc, version, length);
                    break;
                case WeatherEventLog::kRecordTypeId:
                    WeatherEventLog::OnLoad(intfc, version, length);
                    break;
                case TravelEventLog::kRecordTypeId:
                    TravelEventLog::OnLoad(intfc, version, length);
                    break;
                case BeatSystem::kRecordTypeId:
                    BeatSystem::OnLoad(intfc, version, length);
                    break;
                case NPCLetterBeat_Persistence::kRecordTypeId:
                    NPCLetterBeat_Persistence::OnLoad(intfc, version, length);
                    break;
                case NPCVisitBeat_Persistence::kRecordTypeId:
                    NPCVisitBeat_Persistence::OnLoad(intfc, version, length);
                    break;
                case AmbushBeat_Persistence::kRecordTypeId:
                    AmbushBeat_Persistence::OnLoad(intfc, version, length);
                    break;
                case LetterPool::kRecordTypeId:
                    LetterPool::OnLoad(intfc, version, length);
                    break;
                case VisitState::kRecordTypeId:
                    VisitState::OnLoad(intfc, version, length);
                    break;
                case GossipSim::kRecordTypeId:
                    GossipSim::OnLoad(intfc, version, length);
                    break;
                case PlotSerialize::kRecordTypeId:
                    PlotSerialize::OnLoad(intfc, version);
                    break;
                case GossipClaims::kRecordTypeId:
                    GossipClaims::OnLoad(intfc, version, length);
                    break;
                default:
                    // Unknown record — likely from a newer build or a
                    // removed subsystem. GetNextRecordInfo's next call
                    // skips past the data, so just continuing is correct.
                    logger::warn("OnLoad: skipping unrecognized co-save record (type=0x{:08X}, version={}, length={})",
                                 type,
                                 version,
                                 length);
                    break;
                }
            }
        }

        void OnRevert(SKSE::SerializationInterface*)
        {
            logger::debug("OnRevert");
            // Profile facts are per SAVE, not per process. Dropped here
            // rather than at load because revert also fires on quit to
            // main menu, where nothing loads afterwards.
            CharacterBios::OnRevert();
            PhaseTracker::OnRevert();
            DecisionLog::OnRevert();
            CombatEventLog::OnRevert();
            WeatherEventLog::OnRevert();
            TravelEventLog::OnRevert();
            BeatSystem::OnRevert();
            NPCLetterBeat_Persistence::OnRevert();
            NPCVisitBeat_Persistence::OnRevert();
            AmbushBeat_Persistence::OnRevert();
            LetterPool::OnRevert();
            VisitState::OnRevert();
            // Cancel BEFORE staging the empty state. A tick still running
            // is simulating a world that no longer exists, and every
            // carrier-step it gets through writes two memories into
            // SkyrimNet's database — which lives outside our co-save and
            // is not rolled back by loading an earlier game. Disowning
            // its results at the end would not unwrite those.
            GossipDispatch::CancelAll();
            GossipSim::OnRevert();
            GossipClaims::OnRevert();
            // Same argument, and stronger: a plot tick that keeps
            // running past a load writes memories AND mutates
            // inventories and relationship ranks, none of which the load
            // un-writes on our behalf.
            PlotDispatch::CancelAll();
            PlotSerialize::OnRevert();
            // Future subsystems append their OnRevert calls here.
        }
    } // namespace

    bool Startup(const SKSE::LoadInterface* skse)
    {
        // `false`: SetupLog owns the log. CommonLibSSE's own logger would
        // open and truncate the same file before SetupLog rotates it, losing
        // the previous session's log.
        SKSE::Init(skse, false);
        SetupLog();
        // First line of every log. The version belongs here because a log
        // is usually read long after the build that wrote it, and "which
        // build produced this?" is the question that decides whether the
        // rest of the file is worth reading.
        logger::info("NarrativeEngine v{} starting up.", NARRATIVEENGINE_VERSION);

        auto* messaging = SKSE::GetMessagingInterface();
        if (!messaging || !messaging->RegisterListener(OnMessage)) {
            logger::error("Failed to register SKSE messaging listener.");
            return false;
        }

        auto* serialization = SKSE::GetSerializationInterface();
        if (!serialization) {
            logger::error("SKSE serialization interface unavailable.");
            return false;
        }
        serialization->SetUniqueID(kCoSaveUniqueID);
        serialization->SetSaveCallback(OnSave);
        serialization->SetLoadCallback(OnLoad);
        serialization->SetRevertCallback(OnRevert);

        logger::info("NarrativeEngine startup complete (co-save unique ID = 0x{:08X}).", kCoSaveUniqueID);
        return true;
    }
} // namespace NarrativeEngine
