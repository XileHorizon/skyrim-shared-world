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
#include <Forms/TESObjectCELL.h>
#include <Interface/UI.h>
#include <PlayerCharacter.h>
#include <TimeManager.h>

#include <Utils.h>

namespace
{
// ACBS flags of an NPC record.
constexpr uint32_t kFlagRespawns = 1 << 3;
constexpr uint32_t kFlagUnique = 1 << 5;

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
}

BSTEventResult WorldMemoryService::OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*)
{
    m_loaded = true;
    return BSTEventResult::kOk;
}

void WorldMemoryService::Forget() noexcept
{
    m_seenAlive.clear();
    m_handled.clear();
    m_helloSent = false;
    m_answered = false;
    m_readySince = {};
}

void WorldMemoryService::OnConnected(const ConnectedEvent&) noexcept
{
    Forget();
}

void WorldMemoryService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    Forget();
    m_dead.clear();
    m_undone.clear();
}

void WorldMemoryService::OnNotify(const NotifyWorldMemory& acMessage) noexcept
{
    const auto cConvert = [this](const Vector<GameId>& acIds, TiltedPhoques::Set<uint32_t>& aForms)
    {
        aForms.clear();
        for (const GameId& id : acIds)
            if (const uint32_t cFormId = m_world.GetModSystem().GetGameId(id))
                aForms.insert(cFormId);
    };

    const auto cBefore = m_dead;
    const auto cUndoneBefore = m_undone;
    cConvert(acMessage.Dead, m_dead);
    cConvert(acMessage.Undone, m_undone);
    // Whoever changed sides gets handled again.
    for (uint32_t id : m_dead)
        if (!cBefore.contains(id))
            m_handled.erase(id);
    for (uint32_t id : m_undone)
        if (!cUndoneBefore.contains(id))
            m_handled.erase(id);

    if (!m_answered)
        spdlog::info("[WorldMemory]: the world remembers {} dead, {} undone", m_dead.size(), m_undone.size());
    m_answered = m_helloSent;

    if (!acMessage.Note.empty())
        Utils::ShowHudMessage(acMessage.Note);
}

bool WorldMemoryService::Counts(Actor* apActor) noexcept
{
    if (!apActor || apActor->formID == 0x14 || apActor->IsTemporary() || apActor->GetExtension()->IsPlayer())
        return false;
    const TESNPC* pNpc = Cast<TESNPC>(apActor->baseForm);
    return pNpc && (pNpc->actorData.actorBaseFlags & kFlagUnique) && !(pNpc->actorData.actorBaseFlags & kFlagRespawns);
}

void WorldMemoryService::Apply(Actor* apActor) noexcept
{
    if (!m_answered || !apActor)
        return;

    const uint32_t cId = apActor->formID;
    const bool cShouldBeDead = m_dead.contains(cId);
    if ((!cShouldBeDead && !m_undone.contains(cId)) || m_handled.contains(cId) || apActor->IsDead() == cShouldBeDead)
        return;
    if (!apActor->GetNiNode() || !Counts(apActor)) // not fully loaded yet: the next scan gets them
        return;

    if (cShouldBeDead)
    {
        if (apActor->IsEssential() || Cast<TESNPC>(apActor->baseForm)->actorData.IsEssential())
        {
            // Still needed by a quest here. Not marked as handled: it applies once this game lets go of them.
            return;
        }
        spdlog::info("[WorldMemory]: {:X} is dead in the shared world, killing them here", cId);
        m_seenAlive.erase(cId);
        m_handled.insert(cId);
        apActor->Kill();
    }
    else
    {
        spdlog::info("[WorldMemory]: {:X}'s death was undone, bringing them back here", cId);
        m_handled.insert(cId);
        apActor->Respawn();
    }
}

void WorldMemoryService::OnUpdate(const UpdateEvent&) noexcept
{
    if (m_loaded.exchange(false))
        Forget();
    if (!m_transport.IsOnline())
        return;

    const auto cNow = std::chrono::steady_clock::now();
    if (!InGame())
    {
        m_readySince = {};
        return;
    }
    if (m_readySince == std::chrono::steady_clock::time_point{})
        m_readySince = cNow;
    if (cNow - m_readySince < kSettleTime)
        return;

    const TimeData* pTime = TimeData::Get();
    if (pTime && pTime->GameDaysPassed && (!m_helloSent || cNow >= m_nextClock))
    {
        WorldMemoryRequest request;
        request.Kind = m_helloSent ? WorldMemoryRequest::Type::Clock : WorldMemoryRequest::Type::Hello;
        request.Clock = pTime->GameDaysPassed->f;
        if (m_transport.Send(request))
        {
            m_helloSent = true;
            m_nextClock = cNow + kClockInterval;
        }
    }

    if (!m_answered || cNow < m_nextScan)
        return;
    m_nextScan = cNow + kScanInterval;

    // Collected first: killing or bringing someone back can change the entities.
    Vector<uint32_t> actors;
    for (auto entity : m_world.view<FormIdComponent, LocalComponent>())
        actors.push_back(m_world.get<FormIdComponent>(entity).Id);

    for (uint32_t id : actors)
    {
        Actor* pActor = Cast<Actor>(TESForm::GetById(id));
        if (!Counts(pActor))
            continue;

        Apply(pActor);

        if (!pActor->IsDead())
        {
            m_seenAlive.insert(id);
            continue;
        }
        if (!m_seenAlive.contains(id) || m_dead.contains(id))
            continue;

        WorldMemoryRequest request;
        request.Kind = WorldMemoryRequest::Type::Death;
        if (!m_world.GetModSystem().GetServerModId(id, request.Id))
            continue;
        if (const TESNPC* pNpc = Cast<TESNPC>(pActor->baseForm); pNpc && pNpc->fullName.value.AsAscii())
            request.Name = pNpc->fullName.value.AsAscii();
        if (m_transport.Send(request))
        {
            spdlog::info("[WorldMemory]: {} ({:X}) died, telling the server", request.Name, id);
            m_seenAlive.erase(id);
        }
    }
}
