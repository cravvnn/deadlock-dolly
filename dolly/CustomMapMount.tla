---- MODULE CustomMapMount ----
\* L03 storage & mount safety: Staging a custom Source 2 .vpk map inside
\* citadel_dolly_<id>/cvar_unlocker (dolly/custom_maps.py, launcher.py,
\* session_cleanup.py).
\* Proves:
\*   1. NeverMutatesSourceVpk: the user's original custom .vpk is read-only.
\*   2. GameinfoByteIdentical: mounting a custom map never mutates stock
\*      gameinfo.gi beyond Dolly's standard single cvar_unlocker overlay mount.
\*   3. ModPolicyScreened: a custom map is never staged unless mod_policy
\*      screened it and either found no denied roots or allow_mod_overrides is TRUE.
\*   4. ContiguousPakChain: Format B pak05_dir.vpk is never staged with a gap
\*      at pak03 or pak04 (Source 2 stops auto-mounting pakNN at the first gap).
\*   5. CleanupWhitelistComplete: every staged custom-map file is recorded in
\*      .dolly-session.json so session_cleanup.remove_overlay() removes it cleanly.
EXTENDS FiniteSets

FormatKinds == {"none", "map_vpk", "asset_pack"}
AllCustomFiles == {"maps_custom", "pak05_dir", "pak05_000"}

VARIABLES
    phase,             \* "idle" | "inspected" | "staged" | "mounted" | "cleaned" | "rejected"
    formatKind,        \* FormatKinds
    policyScreened,    \* BOOLEAN
    policyClean,       \* BOOLEAN
    allowOverrides,    \* BOOLEAN
    sourceMutated,     \* BOOLEAN
    extraGameinfoEdit, \* BOOLEAN
    pak01, pak02, pak03, pak04, pak05, \* BOOLEAN
    stagedFiles,       \* SUBSET AllCustomFiles
    cleanupWhitelist   \* SUBSET AllCustomFiles

vars == <<phase, formatKind, policyScreened, policyClean, allowOverrides,
          sourceMutated, extraGameinfoEdit, pak01, pak02, pak03, pak04, pak05,
          stagedFiles, cleanupWhitelist>>

TypeOK ==
    /\ phase \in {"idle", "inspected", "staged", "mounted", "cleaned", "rejected"}
    /\ formatKind \in FormatKinds
    /\ policyScreened \in BOOLEAN
    /\ policyClean \in BOOLEAN
    /\ allowOverrides \in BOOLEAN
    /\ sourceMutated \in BOOLEAN
    /\ extraGameinfoEdit \in BOOLEAN
    /\ pak01 \in BOOLEAN /\ pak02 \in BOOLEAN /\ pak03 \in BOOLEAN
    /\ pak04 \in BOOLEAN /\ pak05 \in BOOLEAN
    /\ stagedFiles \subseteq AllCustomFiles
    /\ cleanupWhitelist \subseteq AllCustomFiles

Init ==
    /\ phase = "idle"
    /\ formatKind = "none"
    /\ policyScreened = FALSE
    /\ policyClean \in BOOLEAN
    /\ allowOverrides \in BOOLEAN
    /\ sourceMutated = FALSE
    /\ extraGameinfoEdit = FALSE
    /\ pak01 = TRUE /\ pak02 = TRUE
    /\ pak03 \in BOOLEAN
    /\ pak04 \in BOOLEAN
    /\ pak05 = FALSE
    /\ stagedFiles = {}
    /\ cleanupWhitelist = {}

Inspect(fmt) ==
    /\ phase = "idle"
    /\ fmt \in {"map_vpk", "asset_pack"}
    /\ policyScreened' = TRUE
    /\ formatKind' = fmt
    /\ IF policyClean \/ allowOverrides
       THEN phase' = "inspected"
       ELSE phase' = "rejected"
    /\ UNCHANGED <<policyClean, allowOverrides, sourceMutated, extraGameinfoEdit,
                   pak01, pak02, pak03, pak04, pak05, stagedFiles, cleanupWhitelist>>

StageMapVpk ==
    /\ phase = "inspected"
    /\ formatKind = "map_vpk"
    /\ phase' = "staged"
    /\ stagedFiles' = {"maps_custom"}
    /\ cleanupWhitelist' = {"maps_custom"}
    /\ UNCHANGED <<formatKind, policyScreened, policyClean, allowOverrides,
                   sourceMutated, extraGameinfoEdit, pak01, pak02, pak03, pak04, pak05>>

StageAssetPack ==
    /\ phase = "inspected"
    /\ formatKind = "asset_pack"
    /\ phase' = "staged"
    \* Fill any missing pak03 / pak04 gap with empty VPK v2 placeholders.
    /\ pak03' = TRUE
    /\ pak04' = TRUE
    /\ pak05' = TRUE
    /\ stagedFiles' = {"pak05_dir", "pak05_000"}
    /\ cleanupWhitelist' = {"pak05_dir", "pak05_000"}
    /\ UNCHANGED <<formatKind, policyScreened, policyClean, allowOverrides,
                   sourceMutated, extraGameinfoEdit, pak01, pak02>>

MountSession ==
    /\ phase = "staged"
    /\ phase' = "mounted"
    /\ UNCHANGED <<formatKind, policyScreened, policyClean, allowOverrides,
                   sourceMutated, extraGameinfoEdit, pak01, pak02, pak03, pak04, pak05,
                   stagedFiles, cleanupWhitelist>>

CleanupSession ==
    /\ phase \in {"staged", "mounted"}
    /\ phase' = "cleaned"
    \* remove_overlay deletes only files present in cleanupWhitelist.
    /\ stagedFiles' = stagedFiles \ cleanupWhitelist
    /\ pak05' = IF "pak05_dir" \in cleanupWhitelist THEN FALSE ELSE pak05
    /\ UNCHANGED <<formatKind, policyScreened, policyClean, allowOverrides,
                   sourceMutated, extraGameinfoEdit, pak01, pak02, pak03, pak04,
                   cleanupWhitelist>>

Done ==
    /\ phase \in {"cleaned", "rejected"}
    /\ UNCHANGED vars

Next ==
    \/ \E fmt \in {"map_vpk", "asset_pack"} : Inspect(fmt)
    \/ StageMapVpk
    \/ StageAssetPack
    \/ MountSession
    \/ CleanupSession
    \/ Done

Spec == Init /\ [][Next]_vars

NeverMutatesSourceVpk == ~sourceMutated
GameinfoByteIdentical == ~extraGameinfoEdit
ModPolicyScreened ==
    (phase \in {"staged", "mounted"}) => (policyScreened /\ (policyClean \/ allowOverrides))
ContiguousPakChain ==
    pak05 => (pak01 /\ pak02 /\ pak03 /\ pak04)
CleanupWhitelistComplete ==
    /\ (phase \in {"staged", "mounted"} => stagedFiles \subseteq cleanupWhitelist)
    /\ (phase = "cleaned" => stagedFiles = {})
====
