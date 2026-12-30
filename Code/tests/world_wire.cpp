#include <TiltedCore/Stl.hpp>
#include <TiltedCore/Allocator.hpp>
#include <TiltedCore/Buffer.hpp>
#include <TiltedCore/Serialization.hpp>
#include <catch2/catch.hpp>
#include <Messages/WorldMemoryRequest.h>
#include <Messages/NotifyWorldMemory.h>
#include <Structs/ServerSettings.h>

namespace
{
template <class T> void CheckWire(const T& acMessage)
{
    Buffer bytes(1 << 20);
    Buffer::Writer out(&bytes);
    acMessage.SerializeRaw(out);
    if (!acMessage.Valid())
        REQUIRE(out.Size() == 1);
    for (size_t n = 1; n <= out.Size() + 1; ++n)
    {
        Buffer truncated(bytes.GetData(), n);
        Buffer::Reader in(&truncated);
        T received = acMessage;
        received.DeserializeRaw(in);
        if (n == out.Size() && acMessage.Valid())
            REQUIRE(received == acMessage);
        else
            REQUIRE(received == T{});
    }
}
}

TEST_CASE("World memory packets are atomic, bounded and nonce-bound", "[worldmemory]")
{
    NotifyWorldMemory msg;
    msg.Mode = NotifyWorldMemory::State::Active;
    msg.Nonce = 7;
    msg.Dead.emplace_back(0, 42);
    msg.Undone.emplace_back(3, 0xffffff);
    msg.Note = "Check";
    REQUIRE(msg.Valid());
    CheckWire(msg);
    msg.OwnerRolledBack = true;
    CheckWire(msg);
    msg.OwnerRolledBack = false;
    msg.CheckCorpses = 2;
    REQUIRE_FALSE(msg.Valid());
    msg.CheckCorpses = 1;
    CheckWire(msg);
    msg.CheckCorpses = 0;
    msg.Undone.resize(16385);
    CheckWire(msg);
    msg.Undone.clear();
    msg.Mode = NotifyWorldMemory::State::Pending;
    REQUIRE_FALSE(msg.Valid());
    msg.Dead.clear();
    CheckWire(msg);
    msg.Mode = NotifyWorldMemory::State::Receipt;
    msg.Note.clear();
    msg.Ack = GameId(0, 42);
    CheckWire(msg);

    Buffer bytes(64);
    Buffer::Writer out(&bytes);
    out.WriteBits(2, 8);
    out.WriteBits(7, 32);
    out.WriteBits(1, 16);
    out.WriteBits(0, 16);
    out.WriteBits(42, 24);
    out.WriteBits(16385, 16);
    Buffer::Reader in(&bytes);
    msg.DeserializeRaw(in);
    REQUIRE(msg == NotifyWorldMemory{});

    WorldMemoryRequest request;
    request.Kind = WorldMemoryRequest::Type::Loading;
    request.Nonce = 98;
    CheckWire(request);
    request.Kind = WorldMemoryRequest::Type::Hello;
    request.Nonce = 99;
    request.Identity = 0x123456789abcdef0ull;
    request.Clock = 128.75f;
    CheckWire(request);
    request.Load = 128.5f;
    CheckWire(request);
    request.Load = 129;
    REQUIRE_FALSE(request.Valid());
    request.Load = -1;
    request.Kind = WorldMemoryRequest::Type::Clock;
    CheckWire(request);
    request.Kind = WorldMemoryRequest::Type::Death;
    request.Clock = 0;
    request.Identity = 0;
    request.Epoch = 3;
    request.Entity = 32768;
    request.Id = GameId(4, 42);
    request.Name.assign(128, 'a');
    CheckWire(request);
    request.Kind = WorldMemoryRequest::Type::LoadedDead;
    CheckWire(request);
    request.Name.push_back('b');
    REQUIRE_FALSE(request.Valid());
    CheckWire(request);
}

TEST_CASE("World memory is advertised, disabled by default", "[worldmemory]")
{
    ServerSettings settings;
    REQUIRE_FALSE(settings.WorldMemory);
    settings.WorldMemory = true;
    Buffer bytes(64);
    Buffer::Writer out(&bytes);
    settings.Serialize(out);
    Buffer::Reader in(&bytes);
    ServerSettings received;
    received.Deserialize(in);
    REQUIRE(received == settings);
}

TEST_CASE("Shared2 advertises independent gates including the all-off default", "[encoding.packets][worldmemory][quest]")
{
    ServerSettings defaults;
    REQUIRE_FALSE(defaults.WorldMemory);
    REQUIRE_FALSE(defaults.SharedHouses);
    REQUIRE_FALSE(defaults.SharedQuests);
    for (unsigned mask = 0; mask < 32; ++mask)
    {
        ServerSettings source, received;
        source.SharedHouses = mask & 1;
        source.WorldMemory = mask & 2;
        source.SharedQuests = mask & 4;
        source.SyncMiscQuests = mask & 8;
        source.SyncPlayerCalendar = mask & 16;
        Buffer bytes(64);
        Buffer::Writer out(&bytes);
        source.Serialize(out);
        Buffer packet(bytes.GetData(), out.Size());
        Buffer::Reader in(&packet);
        received.Deserialize(in);
        REQUIRE(source == received);
        received.SyncPlayerCalendar = !source.SyncPlayerCalendar;
        REQUIRE_FALSE(source == received);
    }
}

#include "../client/Services/MemorySession.h"

TEST_CASE("A failed load reading cannot downgrade the save to a clock-only reconnect", "[worldmemory][loadclock]")
{
    MemorySession session;
    session.Reset();
    WorldMemoryRequest hello;
    hello.Kind = WorldMemoryRequest::Type::Hello;
    hello.Nonce = session.Nonce;
    hello.Clock = 10;
    hello.Load = MemorySession::CaptureClock(-1);
    REQUIRE_FALSE(hello.Valid());
    hello.Load = MemorySession::CaptureClock(10.5f);
    REQUIRE_FALSE(hello.Valid());
    hello.Clock = 10.6f;
    REQUIRE(hello.Valid());
    session.Hello = true;
    session.Actors[42].Pending = true;
    const auto revoked = ++session.Nonce;
    session.RequireHello();
    REQUIRE_FALSE(session.Accepts(hello.Nonce, false));
    REQUIRE_FALSE(session.Accepts(revoked, false));
    REQUIRE_FALSE(session.Hello);
    REQUIRE(session.Actors[42].Pending);
    hello.Nonce = session.Nonce;
    REQUIRE(hello.Nonce > revoked);
    CheckWire(hello);
}
