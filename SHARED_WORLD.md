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

After an owner rollback, guests should load a matching save. Reconnecting alone
does not clear a guest's in-memory quest hold. No quest rewind or automatic
resurrection is attempted. A load is not proof the selected saves match:
check the save pair before resuming play.
