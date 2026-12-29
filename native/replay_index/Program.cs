using DemoFile;
using DemoFile.Game.Deadlock;
using System.Text.Json;

// Only decode recorded events/string tables/user messages. Entity schemas change
// with game updates; kill timestamps, userinfo names, and post-match player rosters
// do not require them.
try
{
    if (args.Length != 1) throw new ArgumentException("Expected one completed .dem replay.");
    using var stream = new FileStream(args[0], FileMode.Open, FileAccess.Read, FileShare.Read, 1 << 20, FileOptions.SequentialScan);
    var demo = new DeadlockDemoParser();
    demo.DemoEvents.DemoClassInfo = null;
    demo.DemoEvents.DemoSendTables = null;
    demo.PacketEvents.SvcPacketEntities = null;
    var names = new Dictionary<int, string> { [0] = "World" };
    var userinfo = new Dictionary<int, UserInfoEntry>();
    var postMatchAccounts = new HashSet<uint>();
    var postMatchTeams = new Dictionary<uint, int>();
    var postMatchHeroes = new Dictionary<uint, uint>();
    var kills = new List<Kill>();
    var totalTicks = 0;

    void RememberUserInfo(int controllerId, CMsgPlayerInfo? info)
    {
        if (controllerId <= 0 || controllerId > 65535 || info == null) return;
        var clean = CleanName(info.Name);
        if (userinfo.TryGetValue(controllerId, out var existing))
        {
            var nextName = !string.IsNullOrEmpty(clean) ? clean : existing.Name;
            var nextSteam = info.Steamid != 0 ? info.Steamid : existing.SteamId;
            if (existing.Name == nextName && existing.SteamId == nextSteam &&
                existing.Fake == info.Fakeplayer && existing.Hltv == info.Ishltv)
                return;
            userinfo[controllerId] = new UserInfoEntry(nextName, nextSteam, info.Fakeplayer, info.Ishltv);
        }
        else
        {
            userinfo[controllerId] = new UserInfoEntry(clean, info.Steamid, info.Fakeplayer, info.Ishltv);
        }
    }

    void ParseUserInfoTable(CDemoStringTables? tables)
    {
        if (tables == null) return;
        foreach (var table in tables.Tables)
        {
            if (table.TableName != "userinfo") continue;
            foreach (var item in table.Items)
            {
                if (!int.TryParse(item.Str, out var slot) || slot < 0 || slot >= 65535 || item.Data.IsEmpty)
                    continue;
                try
                {
                    RememberUserInfo(slot + 1, CMsgPlayerInfo.Parser.ParseFrom(item.Data.Span));
                }
                catch
                {
                    // Malformed or empty userinfo slot; ignore and fall back to event names.
                }
            }
        }
    }

    void SnapshotLiveUserInfo()
    {
        for (int i = 0; i < demo.PlayerInfos.Count; i++)
            RememberUserInfo(i + 1, demo.PlayerInfos[i]);
    }

    demo.DemoEvents.DemoFileInfo += e => totalTicks = e.PlaybackTicks;
    demo.DemoEvents.DemoStringTables += ParseUserInfoTable;
    demo.DemoEvents.DemoFullPacket += e => ParseUserInfoTable(e.StringTable);
    demo.UserMessageEvents.PostMatchDetails += e =>
    {
        if (e.MatchDetails.IsEmpty) return;
        try
        {
            var meta = CMsgMatchMetaDataContents.Parser.ParseFrom(e.MatchDetails);
            if (meta.MatchInfo != null)
            {
                foreach (var p in meta.MatchInfo.Players)
                {
                    if (p.AccountId != 0)
                    {
                        postMatchAccounts.Add(p.AccountId);
                        int rawTeam = (int)p.Team;
                        int normTeam = rawTeam == 0 ? 2 : (rawTeam == 1 ? 3 : rawTeam);
                        if (normTeam == 2 || normTeam == 3)
                            postMatchTeams[p.AccountId] = normTeam;
                        if (p.HeroId != 0)
                            postMatchHeroes[p.AccountId] = p.HeroId;
                    }
                }
            }
        }
        catch
        {
            // Ignore unrecognized/truncated post-match blobs; fall back to userinfo + kills.
        }
    };
    demo.Source1GameEvents.PlayerDeath += e =>
    {
        var victim = PlayerId(e.PlayerIndex.Value);
        var killer = PlayerId(e.AttackerIndex.Value);
        if (victim == 0 || e.Abort) return;
        if (kills.Count >= 3500) throw new InvalidDataException("Replay exceeds 3500 kill events.");
        Remember(names, killer, e.Attackername);
        Remember(names, victim, e.Victimname);
        if (!userinfo.TryGetValue(victim, out var vInfo) || string.IsNullOrEmpty(vInfo.Name) ||
            (killer != 0 && (!userinfo.TryGetValue(killer, out var kInfo) || string.IsNullOrEmpty(kInfo.Name))))
        {
            SnapshotLiveUserInfo();
        }
        kills.Add(new Kill(demo.CurrentDemoTick.Value, killer, victim));
    };
    var reader = DemoFileReader.Create(demo, stream);
    await reader.ReadAllAsync();
    SnapshotLiveUserInfo();
    if (totalTicks <= 0) throw new InvalidDataException("Replay is incomplete; its end tick is missing.");
    var sorted = kills.Distinct().OrderBy(e => e.tick).ToArray();
    if (sorted.Any(e => e.tick < 0 || e.tick >= totalTicks))
        throw new InvalidDataException("Kill event is outside the replay.");

    // Authoritative Steam names from userinfo override missing/empty event names
    // (e.g. players with 0 kills whose Victimname is omitted from PlayerDeath).
    foreach (var (id, entry) in userinfo)
    {
        if (!string.IsNullOrEmpty(entry.Name))
            names[id] = entry.Name;
    }

    var participantSet = new HashSet<int>(sorted.SelectMany(e => new[] { e.killer, e.victim }));
    if (postMatchAccounts.Count > 0)
    {
        // Include every match player from PostMatchDetails (including 0K/0D players)
        // while excluding live spectators, casters, SourceTV, and DemoRecorder.
        foreach (var (id, entry) in userinfo)
        {
            if (entry.Hltv || entry.SteamId == 0) continue;
            uint accountId = (uint)(entry.SteamId & 0xFFFFFFFFUL);
            if (postMatchAccounts.Contains(accountId))
                participantSet.Add(id);
        }
    }
    else
    {
        // Truncated/custom replay without PostMatchDetails: include non-HLTV
        // connected players from userinfo (humans first, then bots) within the cap.
        foreach (var (id, entry) in userinfo.OrderBy(kv => kv.Value.Fake).ThenBy(kv => kv.Key))
        {
            if (entry.Hltv || string.IsNullOrEmpty(entry.Name)) continue;
            if (participantSet.Count >= 32) break;
            participantSet.Add(id);
        }
    }

    var participants = participantSet.Order().ToArray();
    if (participants.Length > 32) throw new InvalidDataException("Replay exceeds 32 players.");
    var players = participants.Select(id =>
    {
        int team = 0;
        uint heroId = 0;
        if (userinfo.TryGetValue(id, out var ui) && ui.SteamId != 0)
        {
            uint acct = (uint)(ui.SteamId & 0xFFFFFFFFUL);
            postMatchTeams.TryGetValue(acct, out team);
            postMatchHeroes.TryGetValue(acct, out heroId);
        }
        return new Player(id, names.GetValueOrDefault(id, $"Player {id}"), team, heroId);
    }).ToArray();
    Console.WriteLine(JsonSerializer.Serialize(new { abi = 1, total_ticks = totalTicks, kills = sorted, players }));
}
catch (Exception error)
{
    Console.Error.WriteLine(error.Message);
    Environment.ExitCode = 1;
}

static int PlayerId(uint value) => value <= 65535 ? (int)value : 0;
static string CleanName(string? raw)
{
    if (string.IsNullOrWhiteSpace(raw)) return "";
    var clean = raw.Replace("\0", "").Trim();
    return clean.Length > 128 ? clean[..128] : clean;
}
static void Remember(Dictionary<int, string> names, int id, string name)
{
    var clean = CleanName(name);
    if (id != 0 && !string.IsNullOrEmpty(clean))
        names[id] = clean;
}
record UserInfoEntry(string Name, ulong SteamId, bool Fake, bool Hltv);
record Kill(int tick, int killer, int victim);
record Player(int id, string name, int team = 0, uint hero_id = 0);
