#include <catch2/catch.hpp>

#include <TiltedCore/Serialization.hpp>
#include <Messages/HearthfireRequest.h>
#include <Messages/NotifyHearthfire.h>
#include <HearthfireState.h>
#include "../client/Services/HearthfireSession.h"
#include "../client/Services/HearthfireData.h"

namespace
{
HearthfirePayload Report()
{
    return {HearthfireKind::State, 0, "Owner", {0x802, 0x307B}, 42};
}

std::string Wire(const HearthfirePayload& acMessage)
{
    TiltedPhoques::Buffer buffer(8192);
    TiltedPhoques::Buffer::Writer writer(&buffer);
    acMessage.Serialize(writer);
    return {reinterpret_cast<const char*>(buffer.GetData()), writer.Size()};
}

HearthfirePayload Decode(std::string_view aBytes)
{
    TiltedPhoques::Buffer buffer(reinterpret_cast<const uint8_t*>(aBytes.data()), aBytes.size());
    TiltedPhoques::Buffer::Reader reader(&buffer);
    HearthfirePayload result = Report();
    result.Deserialize(reader);
    return result;
}
} // namespace

TEST_CASE("Hearthfire: older layouts do not surrender the plot", "[hearthfire]")
{
    HearthfireState state;
    auto report = Report();
    REQUIRE(state.Update("Owner", report));
    report.Built.clear();
    REQUIRE(state.Update("Owner", report));
    REQUIRE(state.Snapshot(0, 42) == report);
    report = Report();
    REQUIRE_FALSE(state.Update("Guest", report));
    report.Owner = "Guest";
    REQUIRE_FALSE(state.Update("Guest", report));
    REQUIRE_FALSE(state.Release("0 Guest"));
    REQUIRE_FALSE(state.Release("0 Owner\n2 Owner"));
    REQUIRE_FALSE(state.Release("1 Owner"));
    REQUIRE(state.Release("0 Owner\r\n"));
    REQUIRE(state.Snapshot(0, 42).Kind == HearthfireKind::Clear);
    REQUIRE(state.Update("Guest", report));
}

TEST_CASE("Hearthfire: reject missing names and invalid plot pieces", "[hearthfire]")
{
    HearthfireState state;
    auto report = Report();
    report.Owner.clear();
    REQUIRE_FALSE(state.Update("", report));
    REQUIRE_FALSE(HearthfirePayload::ValidName("  "));
    REQUIRE_FALSE(HearthfirePayload::ValidName(std::string("a\0b", 3)));
    report = Report();
    report.House = 1;
    REQUIRE_FALSE(report.Valid());
    report.House = 0;
    report.Built.push_back(report.Built.back());
    REQUIRE_FALSE(report.Valid());
    report.Built = {0x307B, 0x802};
    REQUIRE_FALSE(report.Valid());
    report.Built = {0};
    REQUIRE_FALSE(report.Valid());
}

TEST_CASE("Hearthfire: stale save or partial answers do not unlock tools", "[hearthfire]")
{
    HearthfireSession session;
    HearthfireState state;
    REQUIRE(state.Update("Owner", Report()));
    session.Reset();
    session.Name = "Owner";
    const auto old = state.Snapshot(0, session.Nonce);
    REQUIRE_FALSE(session.CanBuild(0, "Owner"));
    REQUIRE(session.Accept(old));
    REQUIRE_FALSE(session.CanBuild(0, "Owner"));
    REQUIRE(session.Accept(state.Snapshot(1, session.Nonce)));
    REQUIRE(session.Accept(state.Snapshot(2, session.Nonce)));
    REQUIRE(session.CanBuild(0, "Owner"));
    REQUIRE_FALSE(session.CanBuild(0, nullptr));
    REQUIRE_FALSE(session.CanBuild(0, "Guest"));
    REQUIRE_FALSE(session.CanBuild(1, "Owner"));
    session.Reset();
    session.Name = "Guest";
    REQUIRE_FALSE(session.Ready());
    REQUIRE_FALSE(session.Accept(old));
    for (uint8_t i = 0; i < 3; ++i)
        REQUIRE(session.Accept(state.Snapshot(i, session.Nonce)));
    REQUIRE(session.Ready());
    REQUIRE_FALSE(session.CanBuild(0, "Guest"));
    REQUIRE_FALSE(session.CanBuild(0, "Owner"));
}

TEST_CASE("Hearthfire: strict atomic HHF1 load including seven-byte empty file", "[hearthfire]")
{
    HearthfireState state, loaded;
    const std::string empty = state.Encode();
    REQUIRE(empty.size() == 7);
    REQUIRE(loaded.Parse(empty));
    REQUIRE(state.Update("Owner", Report()));
    const std::string bytes = state.Encode();
    REQUIRE(loaded.Parse(bytes));
    REQUIRE(loaded.Snapshot(0, 42) == Report());
    REQUIRE(loaded.Encode() == bytes);
    for (size_t i = 0; i < bytes.size(); ++i)
        REQUIRE_FALSE(loaded.Parse(bytes.substr(0, i)));
    REQUIRE_FALSE(loaded.Parse(bytes + "junk"));
    std::string bad = bytes;
    bad[4] = 65;
    REQUIRE_FALSE(loaded.Parse(bad));
    bad = bytes;
    bad[6] = 1;
    REQUIRE_FALSE(loaded.Parse(bad));
    bad = bytes;
    bad[7] = 0;
    REQUIRE_FALSE(loaded.Parse(bad));
    REQUIRE(loaded.Encode() == bytes);
}

TEST_CASE("Hearthfire: wire limits, exact length and atomic rejection", "[hearthfire]")
{
    HearthfirePayload report = Report();
    report.Owner.assign(HearthfirePayload::kMaxName, 'x');
    report.Built.assign(std::begin(HearthfireData::kLakeviewRefs), std::end(HearthfireData::kLakeviewRefs));
    REQUIRE(Decode(Wire(report)) == report);
    report.Owner += 'x';
    REQUIRE_FALSE(Decode(Wire(report)).Valid());
    report = Report();
    const std::string bytes = Wire(report);
    REQUIRE(Decode(bytes) == report);
    for (size_t i = 0; i < bytes.size(); ++i)
        REQUIRE(Decode(bytes.substr(0, i)) == HearthfirePayload{});
    REQUIRE(Decode(bytes + "junk") == HearthfirePayload{});
    std::string bad = bytes;
    bad[12] = static_cast<char>(0x81);
    bad[13] = 8; // 1025 pieces
    REQUIRE(Decode(bad) == HearthfirePayload{});
    bad = bytes;
    bad[6] = static_cast<char>(0x81);
    bad[7] = 1; // 129 name bytes
    REQUIRE(Decode(bad) == HearthfirePayload{});
    report.Built.resize(HearthfirePayload::kMaxBuilt + 1);
    REQUIRE(Wire(report).size() == 4);
    REQUIRE_FALSE(Decode(Wire(report)).Valid());
    report = {};
    report.Kind = HearthfireKind::Hello;
    report.Owner = "Owner";
    report.Nonce = 7;
    REQUIRE(Decode(Wire(report)) == report);
    report.Owner.clear();
    report.Kind = HearthfireKind::Paused;
    REQUIRE(Decode(Wire(report)) == report);
    report.Kind = HearthfireKind::Clear;
    REQUIRE(Decode(Wire(report)) == report);
}

TEST_CASE("Hearthfire: contaminated visitor layouts, retry and per-save undo", "[hearthfire]")
{
    HearthfireSession session;
    session.Reset();
    session.Name = "Guest";
    auto report = Report();
    report.Nonce = session.Nonce;
    REQUIRE(session.Accept(report));
    REQUIRE(session.Changed[0].empty());
    REQUIRE(session.WantsPiece(0, 0x802));
    report.Built.clear();
    REQUIRE(session.Accept(report));
    REQUIRE_FALSE(session.WantsPiece(0, 0x802));
    session.Changed[0].emplace(0x802, false);
    session.Retry();
    REQUIRE_FALSE(session.Accept(report));
    REQUIRE(session.Changed[0].size() == 1);
    session.Reset();
    REQUIRE(session.Name.empty());
    REQUIRE(session.Changed[0].empty());
}

TEST_CASE("Hearthfire: activation policy denies pending, visitor and unknown plots", "[hearthfire]")
{
    HearthfireTools policy{true};
    REQUIRE_FALSE(policy.Allows(1, 0, 0));
    policy.Plots[0] = {true, true, 100, 100, {2, 3}};
    policy.Plots[1] = {false, true, 20000, 20000, {4, 5}};
    REQUIRE(policy.Allows(1, 0, 0));
    REQUIRE(policy.Allows(2, 20000, 20000));
    REQUIRE_FALSE(policy.Allows(4, 0, 0));
    REQUIRE_FALSE(policy.Allows(1, 20000, 20000));
    REQUIRE_FALSE(policy.Allows(0, 0, 0));
    REQUIRE_FALSE(policy.Allows(1, 50000, 50000));
}

namespace
{
template <class T> void CheckHearthfireWire(const HearthfirePayload& acPayload, bool aExpected)
{
    T sent;
    sent.Payload = acPayload;
    TiltedPhoques::Buffer buffer(8192);
    TiltedPhoques::Buffer::Writer writer(&buffer);
    sent.SerializeRaw(writer);
    REQUIRE(sent.Valid() == aExpected);
    if (!aExpected)
        REQUIRE(writer.Size() == 4);

    const auto bytes = Wire(acPayload);
    for (size_t n = 1; n <= bytes.size(); ++n)
    {
        TiltedPhoques::Buffer view(reinterpret_cast<const uint8_t*>(bytes.data()), n);
        TiltedPhoques::Buffer::Reader reader(&view);
        T received;
        received.Payload = Report();
        received.DeserializeRaw(reader);
        if (aExpected && n == bytes.size())
            REQUIRE(received == sent);
        else
            REQUIRE(received == T{});
    }
}
} // namespace

TEST_CASE("Hearthfire: requests and replies reject the opposite direction", "[hearthfire][encoding]")
{
    auto report = Report();
    CheckHearthfireWire<HearthfireRequest>(report, true);
    CheckHearthfireWire<NotifyHearthfire>(report, true);
    report.Built.clear();
    report.Kind = HearthfireKind::Hello;
    CheckHearthfireWire<HearthfireRequest>(report, true);
    CheckHearthfireWire<NotifyHearthfire>(report, false);
    report.Owner.clear();
    report.Kind = HearthfireKind::Clear;
    CheckHearthfireWire<HearthfireRequest>(report, false);
    CheckHearthfireWire<NotifyHearthfire>(report, true);
    report.Kind = HearthfireKind::Paused;
    CheckHearthfireWire<HearthfireRequest>(report, false);
    CheckHearthfireWire<NotifyHearthfire>(report, true);
}

TEST_CASE("Hearthfire: same-name or pre-purchase saves cannot replace a layout", "[hearthfire]")
{
    HearthfireSession session;
    HearthfireState state;
    REQUIRE(state.Update("Owner", Report()));
    session.Reset();
    session.Name = "Owner";
    REQUIRE_FALSE(session.CanReport(0, "Owner", true, true));
    for (uint8_t i = 0; i < 3; ++i)
        REQUIRE(session.Accept(state.Snapshot(i, session.Nonce)));
    const auto stored = state.Snapshot(0, session.Nonce);
    auto empty = stored;
    empty.Built.clear();
    REQUIRE_FALSE(session.CanReport(0, "Owner", false, false));
    if (session.CanReport(0, "Owner", false, false))
        state.Update("Owner", empty);
    REQUIRE(state.Snapshot(0, session.Nonce) == stored);
    REQUIRE(session.CanReport(0, "Owner", false, true));
    REQUIRE(session.CanReport(0, "Owner", true, false));
    REQUIRE_FALSE(session.CanReport(0, "Guest", true, true));
    REQUIRE_FALSE(session.CanReport(1, "Owner", false, true));
    REQUIRE(session.CanReport(1, "Owner", true, false));
    REQUIRE_FALSE(session.CanReport(3, "Owner", true, true));
}
