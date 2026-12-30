# Shared saves: owner recovery

The configured character name selects a possible owner. One connection with that
name must also match the saved fingerprint before publishing quests or changing
the world clock. This is a guard against mistakes, not authentication. Identical
faces can collide. Race is excluded so changing race alone needs no recovery.
Changing a face or upgrading from an older fingerprint may pause sharing.

## Re-enroll only the same character

1. On copies first, connect only the intended owner on a known good save.
   If the server logs **Unverified owner**, confirm the character, save and
   playthrough yourself. Copy just the three words starting with **enroll**
   from that log line. The two numbers are the stored and proposed fingerprints;
   a stored zero identifies a legacy unbound ledger. Never use a zero candidate.
2. Stop the server. Next to the logged **world_memory.txt** (the server
   executable directory), create **world_memory_enroll.txt** with exactly that
   one line, plain text without a BOM. Do not edit the ledger or queue a restore
   at the same time.
3. Start the server and reconnect that same owner alone. The server waits for
   the matching live fingerprint, verifies a **before-enroll** backup, saves the
   new binding, removes the request and logs **Explicit owner enrollment**.
   Normal older-save checks still apply. A different or duplicate owner cannot
   satisfy the request. On failure, check the server log before retrying.
4. To cancel a pending request, stop the server, remove only the request and
   restart. If the log says the change was saved but the request remains,
   remove the spent request before restart. To undo a completed change, stop
   the server, preserve the current ledger and replace it with the verified
   pre-enrollment copy while offline. This also restores the old fingerprint.

## Reloading a save

Live party starts, stages and stops keep working while memory is checked or
unavailable. Loading a game clears old live deduplication history so the
owner can reach the same stages again. Snapshots and catch-up still require
the verified owner and a fresh view of the loaded game.

The rollback margin is **one game minute** (1/1440 day), not one wall minute.
Both consistent readings must still be more than that far behind the last
owner clock. Readings must be 1–12 real seconds apart, nondecreasing, and
advance by no more than 60 game seconds per real second plus 6 game seconds.
A save over one game minute before the first recorded clock pauses memory
instead. A failed backup also prevents rollback.

At the default 20× scale, a minute of uninterrupted play is 20 game minutes.
After a verified backup, deaths stamped more than one game minute after the
first confirmed reading (clamped to the start of memory) are forgotten. Older
deaths remain recorded. No NPCs are resurrected. An out-of-step corpse can
still produce a named warning. Plot ownership stays put; a plot owner's
older save can change which pieces are shown.

Guests get one summary of quests ahead when a fresh owner snapshot arrives.
Loading a matching save is optional. No quest is rewound and no guest history
is sent back to the owner. Already reached stages are skipped as the owner
replays them. Newly reached live stages still sync both ways, and safe
catch-up continues on other quests.
