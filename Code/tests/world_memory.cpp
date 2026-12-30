#include <catch2/catch.hpp>

#include <limits>
#include <string>

#include <WorldMemoryState.h>

using State = WorldMemoryState;
using Result = State::ClockResult;

namespace
{
const State::Key kBraith{"skyrim.esm", 0x1A6CB};
const State::Key kNazeem{"skyrim.esm", 0x1A66B};
const State::Key kLucia{"hearthfires.esm", 0x3F5F};

State Started(double aClock)
{
    State state;
    REQUIRE(state.OwnerClock(aClock, true) == Result::kNormal);
    return state;
}
} // namespace

TEST_CASE("World memory: deaths need an owner and are kept", "[worldmemory]")
{
    State state;
    REQUIRE_FALSE(state.RecordDeath(kNazeem, "Nazeem")); // owner never seen
    state = Started(10.0);
    REQUIRE(state.RecordDeath(kNazeem, "Nazeem"));
    REQUIRE_FALSE(state.RecordDeath(kNazeem, "Nazeem"));
    state.OwnerLeft();
    REQUIRE(state.OwnerClock(10.5, true) == Result::kNormal);
    REQUIRE(state.IsDead(kNazeem));
    REQUIRE(state.Undone().empty());
}

TEST_CASE("World memory: the owner's older save undoes later deaths only", "[worldmemory]")
{
    State state = Started(10.0);
    state.RecordDeath(kNazeem, "Nazeem");
    state.OwnerClock(11.0, false);
    state.RecordDeath(kBraith, "Braith");
    state.OwnerLeft();

    REQUIRE(state.OwnerClock(10.5, true) == Result::kUnconfirmed);
    REQUIRE(state.IsDead(kBraith)); // nothing undone on one reading
    REQUIRE(state.OwnerClock(10.501, false) == Result::kRolledBack);
    REQUIRE(state.IsDead(kNazeem));
    REQUIRE_FALSE(state.IsDead(kBraith));
    REQUIRE(state.Undone() == std::vector<State::Key>{kBraith});

    // Killed again afterwards: dead again, and an even older save undoes that too.
    REQUIRE(state.RecordDeath(kBraith, "Braith"));
    REQUIRE(state.Undone().empty());
    REQUIRE(state.OwnerClock(10.0, false) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(10.0, false) == Result::kRolledBack);
    REQUIRE_FALSE(state.IsDead(kBraith));
    REQUIRE(state.IsDead(kNazeem));
}

TEST_CASE("World memory: a passing odd clock undoes nothing", "[worldmemory]")
{
    State state = Started(10.0);
    state.OwnerClock(12.0, false);
    state.RecordDeath(kBraith, "Braith");
    REQUIRE(state.OwnerClock(10.2, false) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(12.001, false) == Result::kNormal);
    REQUIRE(state.OwnerClock(11.0, false) == Result::kUnconfirmed); // starts over
    REQUIRE(state.OwnerClock(12.002, false) == Result::kNormal);
    REQUIRE(state.OwnerClock(-1.0, false) == Result::kNormal);
    REQUIRE(state.OwnerClock(std::numeric_limits<double>::quiet_NaN(), false) == Result::kNormal);
    REQUIRE(state.IsDead(kBraith));
}

TEST_CASE("World memory: playing without the owner survives their unsaved last minutes", "[worldmemory]")
{
    State state = Started(10.0);
    state.OwnerLeft();
    state.OwnerClock(11.0, true);
    state.OwnerClock(12.0, false);
    state.RecordDeath(kNazeem, "Nazeem"); // with the owner, after their last save
    state.OwnerLeft();
    state.RecordDeath(kBraith, "Braith"); // without them

    state.OwnerClock(11.9, true);
    REQUIRE(state.OwnerClock(11.9, false) == Result::kRolledBack);
    REQUIRE_FALSE(state.IsDead(kNazeem));
    REQUIRE(state.IsDead(kBraith));

    // A save from before that session does undo it.
    state.OwnerClock(10.5, false);
    REQUIRE(state.OwnerClock(10.5, false) == Result::kRolledBack);
    REQUIRE_FALSE(state.IsDead(kBraith));
}

TEST_CASE("World memory: another playthrough pauses it", "[worldmemory]")
{
    State state = Started(10.0);
    state.RecordDeath(kNazeem, "Nazeem");
    state.OwnerLeft();
    REQUIRE(state.OwnerClock(1.0, true) == Result::kRefused);
    REQUIRE(state.IsPaused());
    REQUIRE_FALSE(state.RecordDeath(kBraith, "Braith"));
    REQUIRE(state.IsDead(kNazeem));
    REQUIRE(state.OwnerClock(10.4, false) == Result::kNormal);
    REQUIRE_FALSE(state.IsPaused());
    REQUIRE(state.RecordDeath(kBraith, "Braith"));
}

TEST_CASE("World memory: restoring a backup", "[worldmemory]")
{
    State state = Started(10.0);
    state.RecordDeath(kNazeem, "Nazeem");
    const State cEarlier = state;
    state.OwnerClock(11.0, false);
    state.RecordDeath(kBraith, "Braith");
    const State cLater = state;

    state.RestoreFrom(cEarlier);
    REQUIRE(state.IsDead(kNazeem));
    REQUIRE(state.Undone() == std::vector<State::Key>{kBraith});
    REQUIRE(state.Clock() == Approx(11.0));

    // Undoing a rollback: what died after the save is dead again and stays so at the owner's present clock.
    State back = cLater;
    back.OwnerClock(10.5, false);
    REQUIRE(back.OwnerClock(10.5, false) == Result::kRolledBack);
    back.RestoreFrom(cLater);
    REQUIRE(back.IsDead(kBraith));
    REQUIRE(back.OwnerClock(10.5, false) == Result::kNormal);
    REQUIRE(back.IsDead(kBraith));
}

TEST_CASE("World memory: file round trip and damaged files", "[worldmemory]")
{
    State state = Started(10.0 / 3.0);
    state.RecordDeath(kNazeem, "Nazeem");
    state.RecordDeath(kLucia, "Lucia | the\nbrave");
    state.OwnerClock(5.0, false);
    state.RecordDeath(kBraith, "");
    state.OwnerClock(4.0, false);
    state.OwnerClock(4.0, false);
    const std::string cText = state.ToText();

    State loaded;
    REQUIRE(loaded.FromText(cText));
    REQUIRE(loaded.ToText() == cText);
    REQUIRE(loaded.IsDead(kLucia));
    REQUIRE(loaded.Undone() == std::vector<State::Key>{kBraith});
    REQUIRE(loaded.OwnerClock(4.0, true) == Result::kNormal);

    for (size_t length = 0; length + 1 < cText.size(); ++length)
    {
        State broken = Started(7.0);
        broken.RecordDeath(kNazeem, "Nazeem");
        REQUIRE_FALSE(broken.FromText(cText.substr(0, length)));
        REQUIRE(broken.IsDead(kNazeem));
        REQUIRE(broken.Clock() == Approx(7.0));
    }
    std::string windows;
    for (char c : cText)
        windows += c == '\n' ? "\r\n" : std::string(1, c);
    REQUIRE(State{}.FromText(windows));
    REQUIRE_FALSE(State{}.FromText(""));
}

TEST_CASE("Pending clocks freeze reports and jumps restart confirmation", "[worldmemory]")
{
    State state = Started(10);
    state.OwnerClock(16, false);
    REQUIRE(state.RecordDeath(kBraith, "Test"));
    state.OwnerClock(20, false);
    state.OwnerLeft();
    REQUIRE(state.OwnerClock(12, true) == Result::kUnconfirmed);
    REQUIRE(state.IsPaused());
    REQUIRE_FALSE(state.RecordDeath(kLucia, ""));
    REQUIRE(state.OwnerClock(18, false) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(17, false) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(17, false, 0.1) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(17, false, 30) == Result::kUnconfirmed);
    REQUIRE(state.OwnerClock(17, false, 3, false) == Result::kRolledBack);
    REQUIRE(state.IsPaused());
    REQUIRE(state.IsDead(kBraith));
    REQUIRE(state.OwnerClock(17, false) == Result::kRolledBack);
    REQUIRE(state.IsDead(kBraith));
    REQUIRE(state.RecordDeath(kLucia, ""));
    REQUIRE(State{}.FromText(state.ToText()));
}

TEST_CASE("Memory validates character binding and complete plugin records", "[worldmemory]")
{
    State state = Started(10);
    REQUIRE_FALSE(state.Bind(0));
    REQUIRE(state.Bind(123));
    State loaded;
    REQUIRE(loaded.FromText(state.ToText()));
    REQUIRE_FALSE(loaded.Bind(124));
    REQUIRE(loaded.Bind(123));
    REQUIRE_FALSE(loaded.CanRestore(Started(10)));
    REQUIRE(loaded.CanRestore(state));
    REQUIRE_FALSE(State::ValidKey({"light.esp", 4096}, true));
    REQUIRE_FALSE(State::ValidKey({"light.esl", 4096}));
    REQUIRE(State::ValidKey({"light.esp", 4095}, true));
    REQUIRE(State::Canonical("Test.ESM") == "test.esm");
    REQUIRE_FALSE(loaded.FromText(State{}.ToText()));
    REQUIRE_FALSE(loaded.FromText(state.ToText() + "junk"));
    for (const char* clock : {"-1 20 10", "10 20 10 x", "10 20 9", "10 20 21", "10 9 10", "10 nan 10"})
        REQUIRE_FALSE(loaded.FromText(std::string("worldmemory 1\nclock ") + clock + "\nend 0\n"));
    for (const char* row : {"17oops|skyrim.esm|42", "17|skyrim.esm|42zzz", "17|skyrim.esm|0", "17|skyrim.esm|1000000",
                            "21|skyrim.esm|42", "9|skyrim.esm|42", "17|bad|42", "17|skyrim.esm|14"})
        REQUIRE_FALSE(loaded.FromText(std::string("worldmemory 1\nclock 10 20 10\ndead|") + row + "|x\nend 1\n"));
    REQUIRE_FALSE(loaded.FromText("worldmemory 1\nclock 10 20 10\ndead|17|test.esm|42|x\nundone|17|Test.ESM|42|x\nend 2\n"));
    REQUIRE(loaded.ToText() == state.ToText());
}

#include <WorldOwner.h>
TEST_CASE("Only a single verified owner may feed the clock", "[worldmemory]")
{
    WorldOwner owner;
    REQUIRE(owner.Ready());
    owner.Join(5);
    REQUIRE_FALSE(owner.Ready());
    owner.Confirmed = true;
    REQUIRE(owner.Ready());
    owner.Join(8);
    REQUIRE_FALSE(owner.Sole(5));
    REQUIRE_FALSE(owner.Sole(8));
    REQUIRE_FALSE(owner.Ready());
    owner.Leave(5);
    REQUIRE_FALSE(owner.Ready());
    REQUIRE(owner.Sole(8));
    owner.Leave(8);
    REQUIRE(owner.Ready());
}

#include <WorldPlugins.h>
TEST_CASE("Death keys require a unique mapping on the reporting connection", "[worldmemory]")
{
    struct Entry { uint32_t id; };
    const std::map<std::string, Entry> standard{{"Test.ESM", {3}}, {"test.esm", {6}}, {"Other.esp", {8}}};
    const std::map<std::string, Entry> lite{{"Light.esp", {4}}};
    std::vector<std::string> names{"Test.ESM", "Light.esp"};
    std::vector<uint16_t> ids{3, 4};
    const WorldPlugins mods(names, ids, standard, lite);
    State::Key key;
    REQUIRE(mods.Lookup(3, 0xffffff, key));
    REQUIRE(key.first == "test.esm");
    REQUIRE_FALSE(mods.Lookup(3, 0, key));
    REQUIRE_FALSE(mods.Lookup(8, 42, key));
    REQUIRE_FALSE(mods.Lookup(4, 4096, key));
    REQUIRE(mods.Lookup(4, 4095, key));
    ids[1] = 8;
    REQUIRE_FALSE(WorldPlugins(names, ids, standard, lite).Valid);
    names[1] = "test.esm";
    ids[1] = 6;
    REQUIRE_FALSE(WorldPlugins(names, ids, standard, lite).Valid);
}

TEST_CASE("Stalled owner readings cannot preserve a post-save death", "[worldmemory]")
{
    const State::Key key{"sample.esp", 42};
    for (int scale : {1, 20, 60})
        for (int gap : {1, 3, 5, 10, 60, 190})
        {
            CAPTURE(scale, gap);
            const auto day = [=](double seconds) { return 10. + scale * seconds / 86400.; };
            State state;
            state.OwnerClock(9, true);
            state.OwnerClock(day(0), false);
            const double load = float(day(gap));
            REQUIRE(state.RecordDeath(key, "", gap));
            State restart;
            REQUIRE(restart.FromText(state.ToText()));
            REQUIRE(restart.IsDead(key));
            REQUIRE(restart.HasLaterDeaths(load));
            restart.OwnerClock(day(gap + 10), false);
            restart.OwnerLeft();
            REQUIRE(restart.OwnerClock(load + day(2) - 10, true, 3, false, load) == State::ClockResult::kUnconfirmed);
            REQUIRE(restart.OwnerClock(load + day(5) - 10, false, 3, false, load) == State::ClockResult::kRolledBack);
            restart.OwnerClock(load + day(5) - 10, false, 3, true, load);
            REQUIRE_FALSE(restart.IsDead(key));
        }
    State bad;
    REQUIRE_FALSE(bad.FromText("worldmemory 1\nclock 10 20 10\nlate|19|test.esp|42|x\nend 1\n"));
    REQUIRE_FALSE(bad.FromText("worldmemory 1\nclock 10 20 10\nlate|100001|test.esp|42|x\nend 1\n"));
}
