#pragma once

#include <Structs/QuestSyncPolicy.h>
#include <charconv>
#include <optional>
#include <string_view>

namespace QuestSync
{
struct Command
{
    enum class Action
    {
        Chat,
        Invalid,
        List,
        Fix,
        Confirm
    };

    Action Type{};
    size_t Number{};
    std::optional<uint16_t> Stage{};
};

inline Command Parse(std::string_view aText, bool aShared = true) noexcept
{
    if (!aShared)
        return {}; // stock chat has no local quest commands
    const auto token = [&]() -> std::string_view
    {
        constexpr std::string_view spaces = " \r\n\t";
        const size_t first = aText.find_first_not_of(spaces);
        if (first == aText.npos)
            return {};
        aText.remove_prefix(first);
        const auto word = aText.substr(0, aText.find_first_of(spaces));
        aText.remove_prefix(word.size());
        return word;
    };
    const auto number = [](std::string_view aWord, auto& aValue)
    {
        if (aWord.empty())
            return false;
        const auto* end = aWord.data() + aWord.size();
        const auto result = std::from_chars(aWord.data(), end, aValue);
        return result.ec == std::errc{} && result.ptr == end;
    };

    using Action = Command::Action;
    const auto name = token();
    if (name == "!quests")
        return {token().empty() ? Action::List : Action::Invalid};
    if (name != "!questfix")
        return {};

    Command cmd{Action::Fix};
    if (!number(token(), cmd.Number) || !cmd.Number)
        return {Action::Invalid};
    const auto arg = token();
    if (arg == "yes")
        cmd.Type = Action::Confirm;
    else if (!arg.empty() && !number(arg, cmd.Stage.emplace()))
        return {Action::Invalid};
    return token().empty() ? cmd : Command{Action::Invalid};
}

struct Listing
{
    QuestProgress Owner{};
    QuestProgress Local{};
    bool operator==(const Listing&) const noexcept = default;
};

struct Confirmation
{
    size_t Number{};
    std::optional<uint16_t> Stage{};
};

enum class Choice
{
    Refuse,
    Ask,
    Apply
};

// Confirmation is one-shot and bound to the exact list entry and stage
// selection. Callers discard the list on save/epoch changes and revalidate it.
inline Choice Select(const Command& acCmd, const Listing& acListed, const Listing& acNow, const Difference& acDiff,
                     Confirmation& aPending, Stages& aSelection) noexcept
{
    using Action = Command::Action;
    const auto previous = aPending;
    aPending = {};
    aSelection.clear();
    if (acListed != acNow || (acDiff.Type != Kind::Gap && acDiff.Type != Kind::Behind) ||
        (acCmd.Type != Action::Fix && acCmd.Type != Action::Confirm))
        return Choice::Refuse;

    const bool confirm = acCmd.Type == Action::Confirm;
    if (confirm && (!previous.Number || previous.Number != acCmd.Number || acDiff.Type != Kind::Gap))
        return Choice::Refuse;
    const auto stage = confirm ? previous.Stage : acCmd.Stage;
    for (uint16_t missing : acDiff.Missing)
        if ((!stage || missing == *stage) && Contains(acNow.Owner, missing) && !Contains(acNow.Local, missing))
            aSelection.push_back(missing);
    if (aSelection.empty())
        return Choice::Refuse;
    if (!confirm && acDiff.Type == Kind::Gap)
    {
        aPending = {acCmd.Number, stage};
        return Choice::Ask;
    }
    return Choice::Apply;
}
} // namespace QuestSync
