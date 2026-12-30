#include <TiltedOnlinePCH.h>

#include <Services/HearthfireService.h>
#include <Services/HearthfireData.h>

#include <Services/TransportService.h>
#include <World.h>

#include <Events/ConnectedEvent.h>
#include <Events/DisconnectedEvent.h>
#include <Events/UpdateEvent.h>
#include <Messages/HearthfireRequest.h>
#include <Messages/NotifyHearthfire.h>

#include <Forms/TESNPC.h>
#include <Forms/TESObjectCELL.h>
#include <Games/TES.h>
#include <PlayerCharacter.h>
#include <Interface/UI.h>
#include <TESObjectREFR.h>

#include <Utils.h>

#include <algorithm>
#include <span>

namespace
{
// HearthFires.esm base ids of what tells us a house and where it is.
struct HouseInfo
{
    const char* Name;
    std::span<const uint32_t> Refs;
    uint32_t SiteMarker; // on once the land is bought (BYOHHouseNSiteMarker)
    uint32_t Deed;       // BOOK BYOHHouseNDeed
    uint32_t Interiors[2];
};

const HouseInfo kHouses[HearthfireService::kHouseCount] = {
    {"Lakeview Manor", HearthfireData::kLakeviewRefs, 0x0307B, 0x1579F, {0x02FEC, 0x04849}},
    {"Windstad Manor", HearthfireData::kWindstadRefs, 0x0A50E, 0x157A0, {0x11CB3, 0x15154}},
    {"Heljarchen Hall", HearthfireData::kHeljarchenRefs, 0x0C3C6, 0x157A1, {0x16A56, 0x16A55}},
};

// Pieces are checked this often; building is slow, and the game takes a moment to switch a piece.
constexpr auto kScanInterval = std::chrono::seconds(2);

bool InGame() noexcept
{
    const PlayerCharacter* pPlayer = PlayerCharacter::Get();
    UI* pUI = UI::Get();
    return pPlayer && pPlayer->parentCell && pUI && !pUI->GetMenuOpen(BSFixedString("Loading Menu")) && !pUI->GetMenuOpen(BSFixedString("Main Menu"));
}

const char* PlayerName() noexcept
{
    PlayerCharacter* pPlayer = PlayerCharacter::Get();
    const TESNPC* pNpc = pPlayer && pPlayer->baseForm ? Cast<TESNPC>(pPlayer->baseForm) : nullptr;
    return pNpc ? pNpc->fullName.value.AsAscii() : nullptr;
}
} // namespace

HearthfireService::HearthfireService(World& aWorld, entt::dispatcher& aDispatcher, TransportService& aTransport) noexcept
    : m_world(aWorld)
    , m_transport(aTransport)
{
    EventDispatcherManager::Get()->loadGameEvent.RegisterSink(this);
    m_updateConnection = aDispatcher.sink<UpdateEvent>().connect<&HearthfireService::OnUpdate>(this);
    m_connectedConnection = aDispatcher.sink<ConnectedEvent>().connect<&HearthfireService::OnConnected>(this);
    m_disconnectedConnection = aDispatcher.sink<DisconnectedEvent>().connect<&HearthfireService::OnDisconnected>(this);
    m_notifyConnection = aDispatcher.sink<NotifyHearthfire>().connect<&HearthfireService::OnNotify>(this);
}

bool HearthfireService::Resolve() noexcept
{
    if (m_pMod)
        return true;
    if (m_missing)
        return false;
    ModManager* pManager = ModManager::Get();
    if (!pManager)
        return false;
    const Mod* pMod = pManager->GetByName("HearthFires.esm");
    if (!pMod || !pMod->IsLoaded() || pMod->IsLite())
    {
        m_missing = true;
        spdlog::info("[HearthfireService]: HearthFires.esm isn't loaded, houses aren't shared");
        return false;
    }
    m_pMod = pMod;
    return true;
}

BSTEventResult HearthfireService::OnEvent(const TESLoadGameEvent*, const EventDispatcher<TESLoadGameEvent>*)
{
    m_loaded = true; // also revokes tool permissions before the next main-thread update
    return BSTEventResult::kOk;
}

void HearthfireService::Publish(const HearthfireTools& acPolicy) noexcept
{
    std::lock_guard lock(m_policyMutex);
    m_policy = acPolicy;
    if (m_policy.Enabled && m_pMod)
        m_policy.Prefix = m_pMod->GetFormId(0);
}

void HearthfireService::Reset() noexcept
{
    Publish(HearthfireTools{m_enabled});
    m_loaded = false;
    m_blocked = false;
    m_session.Reset();
    m_nextScan = {};
    m_warned = false;
}

void HearthfireService::OnConnected(const ConnectedEvent&) noexcept
{
    m_enabled = m_world.GetServerSettings().SharedHouses;
    Reset();
}

void HearthfireService::OnDisconnected(const DisconnectedEvent&) noexcept
{
    if (m_enabled && !m_loaded && InGame())
    {
        const char* cpName = PlayerName();
        if (cpName && m_session.Name == cpName)
            for (uint8_t house = 0; house < kHouseCount; ++house)
                Restore(house);
    }
    m_enabled = false;
    Reset();
}

void HearthfireService::Warn(const char* apMessage) noexcept
{
    if (m_warned)
        return;
    m_warned = true;
    spdlog::warn("[Hearthfire] {}", apMessage);
    Utils::ShowHudMessage(apMessage);
}

void HearthfireService::OnNotify(const NotifyHearthfire& acMessage) noexcept
{
    const auto& cReply = acMessage.Payload;
    if (!m_enabled || m_loaded || !acMessage.Valid() || cReply.Nonce != m_session.Nonce)
        return;
    if (cReply.Kind == HearthfireKind::Paused)
    {
        Publish(HearthfireTools{true});
        m_session.Retry();
        m_nextScan = std::chrono::steady_clock::now() + kScanInterval;
        Warn("House sharing paused. Check the server files and character names.");
        return;
    }
    const bool cFirst = m_session.Answers[cReply.House].Kind == HearthfireKind::Invalid;
    if (!m_session.Accept(cReply))
        return;
    if (cFirst && cReply.Kind == HearthfireKind::State && cReply.Owner != m_session.Name)
        spdlog::info("[Hearthfire] Visiting {} as a guest ({} pieces)", kHouses[cReply.House].Name, cReply.Built.size());
    if (m_session.Ready())
        m_nextScan = {};
}

void HearthfireService::OnUpdate(const UpdateEvent&) noexcept
{
    if (!m_enabled || !m_transport.IsOnline())
        return;
    if (m_loaded)
        Reset(); // discard, never replay a different save's original flags
    if (!InGame() || !Resolve())
    {
        Publish(HearthfireTools{true});
        return;
    }
    if (m_blocked.exchange(false) && !m_warned)
        Utils::ShowHudMessage("Building is locked until the server confirms you own this plot.");

    const char* cpName = PlayerName();
    if (!cpName || !HearthfirePayload::ValidName(cpName) || (!m_session.Name.empty() && m_session.Name != cpName))
    {
        Publish(HearthfireTools{true});
        Warn("House sharing paused: reconnect with a valid character name.");
        return;
    }

    const auto cNow = std::chrono::steady_clock::now();
    if (cNow < m_nextScan)
        return;
    m_nextScan = cNow + kScanInterval;

    HearthfireTools policy{true};
    if (!m_session.Ready())
    {
        Publish(policy);
        m_session.Name = cpName;
        HearthfireRequest hello;
        hello.Payload.Kind = HearthfireKind::Hello;
        hello.Payload.Owner = m_session.Name;
        hello.Payload.Nonce = m_session.Nonce;
        m_transport.Send(hello);
        return;
    }

    for (uint8_t index = 0; index < kHouseCount && !m_loaded; ++index)
    {
        const auto& cAnswer = m_session.Answers[index];
        const auto& cInfo = kHouses[index];
        const auto* pSite = Cast<TESObjectREFR>(TESForm::GetById(m_pMod->GetFormId(cInfo.SiteMarker)));
        auto& plot = policy.Plots[index];
        plot.Interiors[0] = m_pMod->GetFormId(cInfo.Interiors[0]);
        plot.Interiors[1] = m_pMod->GetFormId(cInfo.Interiors[1]);
        if (pSite)
        {
            plot.Located = true;
            plot.X = pSite->position.x;
            plot.Y = pSite->position.y;
        }

        const bool cOwner = m_session.CanBuild(index, cpName);
        if (!cOwner && cAnswer.Kind == HearthfireKind::State)
        {
            Show(index); // reconcile every reference, even when no changes were tracked in this save
            continue;
        }

        TESForm* pDeed = TESForm::GetById(m_pMod->GetFormId(cInfo.Deed));
        const bool cHasDeed = pDeed && PlayerCharacter::Get()->GetItemCountInInventory(pDeed) > 0;
        if (!pSite || !m_session.CanReport(index, cpName, cHasDeed, !pSite->IsDisabled()))
        {
            if (cOwner)
                Warn("This save cannot confirm plot ownership. Building locked; shared layout unchanged.");
            continue;
        }
        plot.Allowed = cOwner;

        HearthfireRequest request;
        auto& report = request.Payload;
        report.Kind = HearthfireKind::State;
        report.Owner = m_session.Name;
        report.House = index;
        report.Nonce = m_session.Nonce;
        if (!ReadBuilt(index, report.Built))
        {
            Warn("Some house pieces are unavailable. Keeping the server's last layout.");
            continue;
        }
        // Only the echoed, durably saved report suppresses a retry. Even an empty
        // older layout is still owned, never an implicit release.
        if (!m_loaded && report != cAnswer && (cOwner || !report.Built.empty()))
            m_transport.Send(request);
    }
    Publish(policy);
}

bool HearthfireService::ReadBuilt(uint8_t aHouse, Vector<uint32_t>& aBuilt) const noexcept
{
    for (uint32_t id : kHouses[aHouse].Refs)
    {
        const auto* pRef = Cast<TESObjectREFR>(TESForm::GetById(m_pMod->GetFormId(id)));
        if (!pRef)
            return false;
        if (!pRef->IsDisabled())
            aBuilt.push_back(id);
    }
    return true;
}

void HearthfireService::Show(uint8_t aHouse) noexcept
{
    for (uint32_t id : kHouses[aHouse].Refs)
    {
        if (m_loaded)
            return;
        // A guest's display must never manufacture proof of a purchase.
        if (id == kHouses[aHouse].SiteMarker)
            continue;
        const uint32_t cFormId = m_pMod->GetFormId(id);
        auto* pRef = Cast<TESObjectREFR>(TESForm::GetById(cFormId));
        if (!pRef)
            continue;
        const bool cWant = m_session.WantsPiece(aHouse, id);
        if (cWant == !pRef->IsDisabled())
            continue;
        m_session.Changed[aHouse].try_emplace(cFormId, pRef->IsDisabled());
        if (cWant)
            pRef->Enable();
        else
            pRef->Disable();
    }
}

void HearthfireService::Restore(uint8_t aHouse) noexcept
{
    for (const auto& [formId, wasDisabled] : m_session.Changed[aHouse])
    {
        if (m_loaded)
            return;
        auto* pRef = Cast<TESObjectREFR>(TESForm::GetById(formId));
        if (!pRef)
            continue;
        if (wasDisabled)
            pRef->Disable();
        else
            pRef->Enable();
    }
    m_session.Changed[aHouse].clear();
}

bool HearthfireService::BlockActivation(TESObjectREFR* apRef) noexcept
{
    // The hook can run on a worker. Only inspect the supplied activation target
    // and the main thread's policy. Never look up forms or call the HUD here.
    std::lock_guard lock(m_policyMutex);
    const auto& policy = m_policy;
    if (!policy.Enabled || !apRef || !apRef->baseForm)
        return false;
    const uint32_t cBase = apRef->baseForm->formID;
    if (policy.Prefix && (cBase & 0xFF000000u) != policy.Prefix)
        return false;
    if (!std::binary_search(std::begin(HearthfireData::kBuildingTools), std::end(HearthfireData::kBuildingTools), cBase & 0xFFFFFFu))
        return false;

    const uint32_t cCell = apRef->parentCell ? apRef->parentCell->formID : 0;
    if (!m_loaded && policy.Allows(cCell, apRef->position.x, apRef->position.y))
        return false;
    m_blocked = true;
    return true;
}
