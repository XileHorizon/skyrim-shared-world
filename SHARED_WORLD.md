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

A load captures the save clock on the first main-thread frame, before the
settling delay. The server checks two nondecreasing readings 1–12 seconds
apart (up to 60 game seconds per real second plus 6 seconds of slack).
A save over one game minute before the first recorded clock pauses memory.
A failed backup also prevents rollback. With no load clock, periodic clock
checks retain the one-game-minute detection margin; a stale reconnect alone
pauses rather than undoing anything.

After a verified backup, deaths stamped strictly after the load clock are
forgotten. Online stamps allow the greater of three seconds and the actual
age of the last reading at 60×, plus six game seconds of slack. Delayed
deaths beyond the normal window use a **late** record; older servers will
reject such a ledger, so keep an independent pre-upgrade backup. This can forget a death just before the save; the verified
owner can confirm a still-dead NPC under current actor authority. Deaths
while the owner is away count at session start. Memory never resurrects NPCs. Normal live sync can still respawn a guest corpse.
An out-of-step corpse can still produce a named warning. Plot ownership
stays put; a plot owner's older save can change which pieces are shown.

Guests ahead on any quests get one summary when a fresh owner snapshot arrives.
Loading a matching save is optional. No quest is rewound and no guest history
is sent back to the owner. Already reached stages are skipped as the owner
replays them. Newly reached live stages still sync both ways, and safe
catch-up continues on other quests.

## Checking a shared2 installation

The Windows game executable and **STServerButBetter.dll** must contain
the same build string: the shared2 version followed by a dash and the
commit ID (at least 12 hexadecimal digits). Compare the installed **Build**
in installer status on both machines, not just the registered **Candidate**.
Do not use shared1, even if its local copy checksums match. Matching strings
identify a build; they do not authenticate where the files came from.

On a server host, set `WORLD_OWNER` or supply an existing nonempty
`sWorldOwner` under `[Gameplay]` before selecting shared mode. Keep a known
stock backup separate from shared builds.

## Interrupted restore or enrollment

After verifying a backup, the server renames either request to
**world_memory_request.claimed** before changing the ledger. If that file
remains, sharing pauses. Stop the server and preserve the whole directory.
Compare the ledger, the claim and the latest corresponding before-restore or
before-enroll backup. Publication may or may not have happened. Move the claim
outside the server directory before restarting. Never rename it back blindly;
submit a fresh request only after checking that the change is still needed.

Use separate house files and server folders per playthrough. A same-named
character who also bought the plot can replace its displayed layout. Guest
display changes may persist in saves: disconnect in game before making a clean
guest save, and keep a pre-visit slot.

## Interrupted local installer

If the local installer reports an interrupted swap, **do not start Skyrim
or use stock as an emergency restore**. With Skyrim closed, use the same
account, GAME and SERVER_DIR and run `shared-world-local.sh recover`.
Recovery verifies the previous client and server backups, restores that
installation and its settings, and rechecks the selected and running service.
It never restores saves. On a host the pre-swap world is restored if the app
was swapped; the displaced app is kept with the backup for inspection.
If verification fails, preserve the journal, backup and swap directories
and investigate the reported mismatch before retrying. Only journaled swaps
made by this installer can be recovered this way.
