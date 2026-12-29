#include <catch2/catch.hpp>

#include "../client/Systems/GameDaysClock.h"

TEST_CASE("GameDaysPassed advances one real minute at 20x even on long saves", "[calendar]")
{
    for (const uint64_t fps : {30, 60, 90, 144})
    {
        for (int day = 1; day <= 1000; ++day)
        {
            CAPTURE(day, fps);
            GameDaysClock clock;
            float days = static_cast<float>(day);
            // Realistic integer ticks, e.g. 16/17/17 ms at 60 FPS.
            for (uint64_t frame = 0; frame <= 60 * fps; ++frame)
                (void)clock.Advance(1000 + frame * 1000 / fps, 20.f, days);

            REQUIRE(days == static_cast<float>(day + 1200.0 / 86400.0));
        }
    }
}

TEST_CASE("GameDaysPassed never carries elapsed time across sessions or saves", "[calendar]")
{
    GameDaysClock clock;
    float days = 500.f;
    REQUIRE(clock.Advance(0, 20.f, days) == 0);
    REQUIRE(clock.Advance(900000, 20.f, days) == 0);
    REQUIRE(days == 500.f);
    REQUIRE(clock.Advance(900010, 20.f, days) == 10);
    REQUIRE(days == 500.f); // fractional progress not yet visible

    clock.Reset();
    REQUIRE(clock.Advance(100, 20.f, days) == 0);
    REQUIRE(clock.Advance(160, 20.f, days) == 60);
    REQUIRE(days == 500.f); // previous session's extra 10 ms would round up

    days = 12.25f;
    REQUIRE(clock.Advance(100000, 20.f, days) == 0); // restored before notification
    clock.Reset();
    REQUIRE(clock.Advance(200000, 20.f, days) == 0);
    REQUIRE(days == 12.25f);
    REQUIRE(clock.Advance(199000, 20.f, days) == 0);
    REQUIRE(clock.Advance(200000, 20.f, days) == 0);
    REQUIRE(clock.Advance(201000, 0.f, days) == 1000);
    REQUIRE(days == 12.25f);
    REQUIRE(clock.Advance(202000, 10.f, days) == 1000);
    REQUIRE(days == static_cast<float>(12.25 + 10.0 / 86400.0));
}
