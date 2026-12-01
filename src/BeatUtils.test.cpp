#include <BeatUtils.h>

#include <catch2/catch_test_macros.hpp>

// Unit tests for the per-beat cooldown reading every beat shares.
//
// Each beat keeps one game-hour stamp of when it last fired and asks this how
// long it still has to wait. The stamp starts at zero, which means "never
// fired", and the new-game hold sets it to the hour the player took control.
// What these cases pin is the edge that matters most in the wild: a stamp the
// calendar has been moved back behind, which must not block a beat for months.

namespace
{
    using NarrativeEngine::BeatUtils::RemainingCooldownGameHours;
}

TEST_CASE("A beat's cooldown counts down from its stamp", "[BeatUtils]")
{
    SECTION("when the beat has never fired")
    {
        double stamp = 0.0;

        SECTION("should not hold it back")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 500.0, 24) == 0.0);
        }
    }

    SECTION("when the cooldown is switched off")
    {
        double stamp = 490.0;

        SECTION("should not hold it back")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 500.0, 0) == 0.0);
        }
    }

    SECTION("when the beat fired ten hours ago")
    {
        double stamp = 490.0;

        SECTION("should leave the rest of the day to wait")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 500.0, 24) == 14.0);
        }

        SECTION("should leave the stamp where it was")
        {
            RemainingCooldownGameHours(stamp, 500.0, 24);
            REQUIRE(stamp == 490.0);
        }
    }

    SECTION("when the cooldown has run out")
    {
        double stamp = 400.0;

        SECTION("should not hold it back")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 500.0, 24) == 0.0);
        }
    }

    SECTION("when the calendar has been moved back behind the stamp")
    {
        // Day 200's stamp read on day 2: left alone, the beat would wait out
        // nearly two hundred days.
        double stamp = 4800.0;

        SECTION("should wait one cooldown and no more")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 48.0, 24) == 24.0);
        }

        SECTION("should start that cooldown from now")
        {
            RemainingCooldownGameHours(stamp, 48.0, 24);
            REQUIRE(stamp == 48.0);
            REQUIRE(RemainingCooldownGameHours(stamp, 60.0, 24) == 12.0);
        }
    }

    SECTION("when there is no calendar yet")
    {
        double stamp = 490.0;

        SECTION("should wait one cooldown and no more")
        {
            REQUIRE(RemainingCooldownGameHours(stamp, 0.0, 24) == 24.0);
        }

        SECTION("should not move the stamp to a clock that reads nothing")
        {
            RemainingCooldownGameHours(stamp, 0.0, 24);
            REQUIRE(stamp == 490.0);
        }
    }
}
