#include <TiltedOnlinePCH.h>

#include <Services/WorldMemoryService.h>

#include <Services/TransportService.h>
#include <World.h>
#include <Components.h>

#include <Events/ConnectedEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/UpdateEvent.h>
#include <Messages/NotifyWorldMemory.h>
#include <Messages/WorldMemoryRequest.h>

#include <Actor.h>
#include <Games/ActorExtension.h>
#include <Forms/TESNPC.h>
#include <Forms/TESFaction.h>
#include <ExtraData/ExtraDataList.h>
#include <bit>
#include <cmath>
#include <Forms/TESObjectCELL.h>
#include <Interface/UI.h>
#include <PlayerCharacter.h>
#include <TimeManager.h>

#include <Utils.h>

namespace
{
constexpr auto kSettleTime = std::chrono::seconds(2);
constexpr auto kScanInterval = std::chrono::milliseconds(500);
constexpr auto kClockInterval = std::chrono::seconds(3);

// In a loaded game: not on the main menu or a loading screen, where the clock and characters can't be trusted.
bool InGame() noexcept
{
    const PlayerCharacter* pPlayer = PlayerCharacter::Get();
    UI* pUI = UI::Get();
    return pPlayer && pPlayer->parentCell && pUI && !pUI->GetMenuOpen(BSFixedString("Loading Menu")) && !pUI->GetMenuOpen(BSFixedString("Main Menu"));
}
} // namespace

WorldMemoryService::WorldMemoryService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&WorldMemoryService::OnUpdate>(this);
    m_connectedConnection = aDispatcher.sink<ConnectedEvent>().connect<&WorldMemoryService::OnConnected>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&WorldMemoryService::OnDisconnected>(this);
    m_notifyConnection = aDispatcher.sink<NotifyWorldMemory>().connect<&WorldMemoryService::OnNotify>(this);

    EventDispatcherManager::Get()->loadGameEvent.RegisterSink(this);
    EventDispatcherManager::Get()->deathEvent.RegisterSink(this);
}

BSTEventResult WorldMemoryService::OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*)
{
    std::lock_guard lock(m_eventLock);
    m_events.clear();
    m_loaded = true;
    return BSTEventResult::kOk;
}

namespace
{
// Heuristic, not a save GUID. Missing appearance data is ambiguous. Cosmetic edits
// may require explicit offline enrollment; never silently change the binding.
uint64_t Identity() noexcept
{
    const auto* npc = Cast<TESNPC>(PlayerCharacter::Get()->baseForm);
    if (!npc || !npc->faceMorphs)
        return 0;
    const char* name = npc->fullName.value.AsAscii();
    if (!name || !*name)
        return 0;
    uint64_t hash = 14695981039346656037ull;
    const auto mix = [&](uint32_t value) { hash = (hash ^ value) * 1099511628211ull; };
    for (; *name; ++name)
        mix(static_cast<unsigned char>(*name));
    // Race can change during transformations; it is not a save identifier.
    mix(npc->actorData.actorBaseFlags & 1);
    for (uint32_t preset : npc->faceMorphs->presets)
        mix(preset);
    for (float value : npc->faceMorphs->option)
    {
        if (!std::isfinite(value))
            return 0;
        mix(std::bit_cast<uint32_t>(value));
    }
    return hash;
}

bool Trackable(Actor* apActor, TESNPC* apNpc) noexcept
{
    return apNpc && !apNpc->IsTemporary() && !apNpc->actorData.baseTemplateForm && !apNpc->actorData.templateUseFlags &&
           !apNpc->faceNPC && !apActor->extraData.GetByType(ExtraDataType::LeveledCreature) &&
           !apActor->IsCommandedActor() && !apActor->GetCommandingActor();
}

bool SafeToKill(Actor* apActor, TESNPC* apNpc) noexcept
{
    if (!UI::Get() || UI::Get()->numPausesGame || UI::Get()->modal ||
        apActor->GetExtension()->Reconciliation != ActorExtension::ReconciliationStage::None ||
        apActor->IsDisabled() || apActor->IsDeleted() || apActor->IsStillLoading() ||
        apNpc->IsDisabled() || apNpc->IsDeleted() || apNpc->IsStillLoading() ||
        !apActor->GetNiNode() || apActor->IsEssential() || apActor->IsMount() ||
        !MemorySession::EligibleBase(apNpc->actorData.actorBaseFlags, apNpc->actorData.IsEssential(),
                                     apNpc->actorData.baseTemplateForm || apNpc->actorData.templateUseFlags || apNpc->faceNPC,
                                     apNpc->IsTemporary()) ||
        apActor->GetCurrentScene() || UI::Get()->GetMenuOpen("Dialogue Menu") ||
        apActor->extraData.GetByType(ExtraDataType::SceneData) ||
        apActor->extraData.HasQuestObjectAlias() || apActor->extraData.GetByType(ExtraDataType::AliasInstanceArray) ||
        apActor->extraData.GetByType(ExtraDataType::Faction))
        return false;

    // No mapped teammate getter. Exclude even potential followers and all dynamic faction changes.
    const auto& factions = apNpc->actorData.factions;
    if (factions.length && (!factions.data || factions.length > factions.capacity))
        return false;
    for (uint32_t i = 0; i < factions.length; ++i)
    {
        const auto* faction = factions[i].faction;
        if (!faction || faction->formID == 0x5C84D || faction->formID == 0x5C84E)
            return false;
    }
    return true;
}

void Warn(MemorySession::Observation& aObservation, uint32_t aId, const char* apName, const char* apReason)
{
    if (aObservation.Warned)
        return;
    aObservation.Warned = true;
    const auto label = apName && *apName ? std::string(apName) : fmt::format("NPC {:X}", aId);
    spdlog::warn("[WorldMemory] {} ({:X}): {}", label, aId, apReason);
    Utils::ShowHudMessage(fmt::format("{}: {}", label, apReason).c_str());
}
}

BSTEventResult WorldMemoryService::OnEvent(const TESDeathEvent* apEvent, const EventDispatcher<TESDeathEvent>*)
{
    if (m_enabled && apEvent && apEvent->isDead && apEvent->pActorDying)
    {
        // No game calls or retained pointers on a worker thread.
        std::lock_guard lock(m_eventLock);
        m_events.insert(apEvent->pActorDying->formID);
    }
    return BSTEventResult::kOk;
}

void WorldMemoryService::Forget() noexcept
{
    m_session.Reset();
    m_loadingNotice = m_clockWarning = false;
    m_checkCorpses.clear();
    m_nextClock = m_nextScan = m_readySince = {};
}

void WorldMemoryService::OnConnected(const ConnectedEvent&) noexcept
{
    Forget();
    m_enabled = m_world.GetServerSettings().WorldMemory;
}

void WorldMemoryService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    m_enabled = false;
    std::lock_guard lock(m_eventLock);
    m_events.clear();
    Forget();
}

bool WorldMemoryService::Managed(Actor* apActor) const noexcept
{
    if (!m_enabled || !apActor || apActor->formID == 0x14 || apActor->IsTemporary() || apActor->GetExtension()->IsPlayer())
        return false;
    const auto* npc = Cast<TESNPC>(apActor->baseForm);
    return npc && MemorySession::ManagedBase(npc->actorData.actorBaseFlags);
}

void WorldMemoryService::Observe(Actor* apActor) noexcept
{
    if (m_loaded || !Managed(apActor) || !Trackable(apActor, Cast<TESNPC>(apActor->baseForm)))
        return;
    const uint32_t id = apActor->formID;
    m_session.Actors[id].Observe(apActor->IsDead(), false, m_session.Dead.contains(id), !m_session.Active);
}

void WorldMemoryService::OnNotify(const NotifyWorldMemory& acMessage) noexcept
{
    using Mode = NotifyWorldMemory::State;
    if (!m_enabled)
        return;
    if (!acMessage.Valid())
    {
        m_session.Active = false;
        spdlog::warn("[WorldMemory] Invalid snapshot; paused until a valid reply.");
        Utils::ShowHudMessage("Memory paused: invalid server reply.");
        return;
    }
    if (!m_session.Accepts(acMessage.Nonce, m_loaded))
        return;
    auto& mods = m_world.GetModSystem();
    if (acMessage.Mode == Mode::Receipt)
    {
        if (const uint32_t id = mods.GetGameId(acMessage.Ack))
            m_session.Actors[id].Pending = false;
        return;
    }

    const auto convert = [&](const Vector<GameId>& acIds, std::set<uint32_t>& aForms)
    {
        for (const auto& key : acIds)
        {
            GameId check{};
            const uint32_t id = mods.GetGameId(key);
            if (!id || !mods.GetServerModId(id, check) || check != key || !aForms.insert(id).second)
                return false;
        }
        return true;
    };
    std::set<uint32_t> dead, undone;
    if (!convert(acMessage.Dead, dead) || !convert(acMessage.Undone, undone))
    {
        m_session.Active = false;
        spdlog::warn("[WorldMemory] Snapshot does not match loaded plugins");
        Utils::ShowHudMessage("Memory paused: check plugin list.");
        return;
    }
    m_session.Snapshot(acMessage.Mode == Mode::Active, std::move(dead), std::move(undone));
    if (m_session.Active)
    {
        m_loadClock = -1;
        m_checkCorpses.clear();
        for (size_t i = 0; i < acMessage.CheckCorpses; ++i)
            m_checkCorpses.insert(mods.GetGameId(acMessage.Undone[i]));
    }
    if (acMessage.OwnerRolledBack)
        m_session.RollbackNotice = true;
    if (!acMessage.Note.empty())
        Utils::ShowHudMessage(acMessage.Note);
}

void WorldMemoryService::BeforeDiscovery() noexcept
{
    if (m_loaded.exchange(false))
    {
        Forget();
        // Before calendar advancement, even when the load preceded connection.
        const auto* time = TimeData::Get();
        m_loadClock = MemorySession::CaptureClock(time && time->GameDaysPassed ? time->GameDaysPassed->f : -2);
        m_loadingNotice = m_enabled;
        if (m_enabled)
            for (auto entity : m_world.view<RemoteComponent>())
                m_world.get<RemoteComponent>(entity).DeadEpoch = 0;
    }
    if (m_loadingNotice && m_transport.IsOnline())
    {
        WorldMemoryRequest request;
        request.Nonce = m_session.Nonce;
        request.Kind = WorldMemoryRequest::Type::Loading;
        m_loadingNotice = !m_transport.Send(request);
    }
}

void WorldMemoryService::OnUpdate(const UpdateEvent&) noexcept
{
    if (m_loaded || m_loadingNotice)
        return;
    if (!m_enabled || !m_transport.IsOnline())
        return;

    const auto now = std::chrono::steady_clock::now();
    if (!InGame())
    {
        m_readySince = {};
        return;
    }
    if (m_readySince == std::chrono::steady_clock::time_point{})
        m_readySince = now;
    const bool settled = now - m_readySince >= kSettleTime;
    if (settled && now >= m_nextClock)
    {
        const TimeData* time = TimeData::Get();
        WorldMemoryRequest request;
        request.Nonce = m_session.Nonce;
        request.Kind = m_session.Hello ? WorldMemoryRequest::Type::Clock : WorldMemoryRequest::Type::Hello;
        if (!m_session.Hello)
            request.Load = m_loadClock;
        request.Identity = Identity();
        request.Clock = time && time->GameDaysPassed ? time->GameDaysPassed->f : -1;
        if (!request.Valid())
        {
            if (!m_clockWarning)
            {
                m_clockWarning = true;
                spdlog::warn("[WorldMemory] No trustworthy save clock; waiting for a valid Hello.");
                Utils::ShowHudMessage("Memory paused: check the game clock or reload the save.");
            }
            // Join/Loading already paused the server before the first Hello.
            // Revoke an existing grant once, but never accept the placeholder
            // as our Hello: the next valid one must still carry the load clock.
            if (m_session.Hello && !m_loaded)
            {
                m_session.Active = false;
                WorldMemoryRequest pause;
                pause.Kind = WorldMemoryRequest::Type::Hello;
                pause.Nonce = m_session.Nonce + 1;
                if (!pause.Nonce)
                    pause.Nonce = 1;
                if (m_transport.Send(pause))
                {
                    m_session.Nonce = pause.Nonce;
                    m_session.RequireHello();
                }
            }
            m_nextClock = now + kClockInterval;
        }
        else if (!m_loaded && m_transport.Send(request))
        {
            m_clockWarning = false;
            m_session.Hello = true;
            m_nextClock = now + kClockInterval;
        }
    }

    std::set<uint32_t> events;
    {
        std::lock_guard lock(m_eventLock);
        events.swap(m_events);
    }
    for (uint32_t id : events)
    {
        if (m_loaded)
            return;
        auto* actor = Cast<Actor>(TESForm::GetById(id));
        if (!actor && id && id < 0xff000000)
        {
            // Discovery can lag the event. Keep just the reference, never a game pointer.
            std::lock_guard lock(m_eventLock);
            if (!m_loaded)
                m_events.insert(id);
            continue;
        }
        if (Managed(actor) && Trackable(actor, Cast<TESNPC>(actor->baseForm)) && !actor->GetExtension()->IsRemote())
            m_session.Actors[id].Observe(actor->IsDead(), true, m_session.Dead.contains(id), !m_session.Active);
    }
    if (now < m_nextScan)
        return;
    m_nextScan = now + kScanInterval;

    Vector<entt::entity> entities;
    for (auto entity : m_world.view<FormIdComponent>())
        entities.push_back(entity);

    for (auto entity : entities)
    {
        if (m_loaded)
            return;
        if (!m_world.valid(entity) || !m_world.all_of<FormIdComponent>(entity))
            continue;
        const uint32_t id = m_world.get<FormIdComponent>(entity).Id;
        auto* actor = Cast<Actor>(TESForm::GetById(id));
        if (!Managed(actor))
            continue;
        auto* npc = Cast<TESNPC>(actor->baseForm);
        if (!Trackable(actor, npc))
            continue;
        auto& obs = m_session.Actors[id];
        const bool dead = actor->IsDead();
        const bool remembered = m_session.Dead.contains(id);
        const auto* local = m_world.try_get<LocalComponent>(entity);
        const auto* remote = m_world.try_get<RemoteComponent>(entity);
        if (obs.AwaitingResult && dead)
            spdlog::info("[WorldMemory] Confirmed death {:X}", id);
        if (!remote)
            obs.Observe(dead, false, remembered, !m_session.Active);
        else if (dead)
            obs.AwaitingResult = false;

        if (!settled || !m_session.Active || m_loaded)
            continue;
        const char* name = npc->fullName.value.AsAscii();
        if (dead)
        {
            const bool corpse = m_checkCorpses.contains(id) && !obs.Pending && !obs.Attempts;
            if ((obs.Pending || corpse) && local && local->OwnershipEpoch && !remote && actor->GetExtension()->IsLocal())
            {
                WorldMemoryRequest request;
                request.Nonce = m_session.Nonce;
                request.Kind = corpse ? WorldMemoryRequest::Type::LoadedDead : WorldMemoryRequest::Type::Death;
                request.Entity = local->Id;
                request.Epoch = local->OwnershipEpoch;
                if (name && std::char_traits<char>::length(name) <= 128)
                    request.Name = name; // optional label, never block an otherwise valid report
                auto& mods = m_world.GetModSystem();
                const bool mapped = mods.GetServerModId(id, request.Id) && mods.GetGameId(request.Id) == id;
                if (obs.Reports < 10 && ++obs.Reports == 10)
                    Warn(obs, id, name, "Death not acknowledged yet; retrying.");
                if (!(corpse ? mapped : m_session.Report(id, !remote, mapped)) || !request.Valid() || !m_transport.Send(request))
                    Warn(obs, id, name, "Death not saved yet; retrying.");
            }
            else if (obs.Pending)
                Warn(obs, id, name, "Waiting for authority to save death.");
            else if (m_session.Undone.contains(id))
                Warn(obs, id, name, "Still dead here. Load a matching save.");
            continue;
        }
        if (!remembered)
            continue;
        const bool authority = !(local && remote) && (!remote || remote->CachedRefId == id) &&
                               m_session.RepairAllowed(id, local ? local->OwnershipEpoch : 0, remote ? remote->OwnershipEpoch : 0,
                                                       remote ? remote->DeadEpoch : 0, actor->GetExtension()->IsRemote());
        if (!authority)
            continue;
        if (m_world.any_of<WaitingFor3D, WaitingForAssignmentComponent>(entity))
            continue;
        if (!obs.TryRepair(authority, SafeToKill(actor, npc)))
        {
            if (obs.PersistentBlock(now))
                Warn(obs, id, name, "Death not applied. Check matching saves.");
            continue;
        }
        if (m_loaded)
            return;
        spdlog::info("[WorldMemory] Applying remembered death {:X}, attempt {}", id, obs.Attempts);
        // The owner's normal ActorValueService reports the observed result under its current epoch.
        // Never access this pointer, ECS references or the form again until a later scan.
        actor->Kill();
    }
}
