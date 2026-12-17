package particles

import (
	"bufio"
	"fmt"
	"io"
	"strings"
)

// A particle create names its system by resource id (CreateParticle.particle_name_index):
// MurmurHash64B of the lower-case source path ("particles/.../x.vpcf"), seed 0xEDABCDEF.
// No string table carries the paths, so names come from the stock VPK's file list, which
// the desktop writes beside the stream cache (one path per line).

// resourceSeed is the seed of a resource id hash.
const resourceSeed = 0xEDABCDEF

// ResourceHash is the resource id of a source path.
func ResourceHash(path string) uint64 {
	return murmur64B([]byte(NormalizePath(path)), resourceSeed)
}

// NormalizePath lower-cases a path, uses forward slashes and drops a compiled "_c" suffix.
func NormalizePath(path string) string {
	p := strings.ToLower(strings.ReplaceAll(strings.TrimSpace(path), "\\", "/"))
	return strings.TrimSuffix(p, "_c")
}

// murmur64B is MurmurHash64B (the 32-bit variant of MurmurHash2 64).
func murmur64B(data []byte, seed uint64) uint64 {
	const m = 0x5bd1e995
	const r = 24
	h1 := uint32(seed) ^ uint32(len(data))
	h2 := uint32(seed >> 32)
	word := func(b []byte) uint32 {
		return uint32(b[0]) | uint32(b[1])<<8 | uint32(b[2])<<16 | uint32(b[3])<<24
	}
	mix := func(h, k uint32) uint32 {
		k *= m
		k ^= k >> r
		k *= m
		h *= m
		return h ^ k
	}
	for len(data) >= 8 {
		h1 = mix(h1, word(data))
		h2 = mix(h2, word(data[4:]))
		data = data[8:]
	}
	if len(data) >= 4 {
		h1 = mix(h1, word(data))
		data = data[4:]
	}
	switch len(data) {
	case 3:
		h2 ^= uint32(data[2]) << 16
		fallthrough
	case 2:
		h2 ^= uint32(data[1]) << 8
		fallthrough
	case 1:
		h2 ^= uint32(data[0])
		h2 *= m
	}
	h1 ^= h2 >> 18
	h1 *= m
	h2 ^= h1 >> 22
	h2 *= m
	h1 ^= h2 >> 17
	h1 *= m
	h2 ^= h1 >> 19
	h2 *= m
	return uint64(h1)<<32 | uint64(h2)
}

// Names maps resource ids to effect paths.
type Names map[uint64]string

// maxNames bounds a names file (the stock VPK holds about 18,000 effects).
const maxNames = 400_000

// ReadNames reads one effect path per line; blank lines and lines not ending in .vpcf are
// skipped.
func ReadNames(r io.Reader) (Names, error) {
	out := Names{}
	sc := bufio.NewScanner(r)
	sc.Buffer(make([]byte, 0, 1024), 4096)
	for sc.Scan() {
		p := NormalizePath(sc.Text())
		if !strings.HasSuffix(p, ".vpcf") {
			continue
		}
		if len(out) >= maxNames {
			return nil, fmt.Errorf("particles: more than %d effect names", maxNames)
		}
		out[ResourceHash(p)] = p
	}
	return out, sc.Err()
}

// FallbackPath names an effect whose resource id is in no names list.
func FallbackPath(hash uint64) string { return fmt.Sprintf("fx_%016x.vpcf", hash) }

// Path returns the effect path of a resource id, or FallbackPath.
func (n Names) Path(hash uint64) string {
	if p, ok := n[hash]; ok {
		return p
	}
	return FallbackPath(hash)
}

// Effect categories in the order the FX filter's tabs show them.
const (
	CategoryAbilities = 0
	CategoryCombat    = 1
	CategoryWorld     = 2
)

// CategoryNames are the FX filter's category labels.
var CategoryNames = [...]string{"Abilities", "Combat", "World"}

var abilityPrefixes = []string{"particles/abilities/", "particles/heroes/", "particles/items/",
	"particles/upgrades/", "particles/modifiers/", "particles/status_fx/", "particles/dynamo/",
	"particles/familiar/"}
var combatPrefixes = []string{"particles/weapon_fx/", "particles/impact_fx/", "particles/blood_impact/",
	"particles/blood_fx/"}
var combatTokens = []string{"muzzle", "tracer", "impact", "bullet", "headshot", "lifesteal",
	"damage", "_dmg", "_hit", "crit", "melee", "ricochet"}

// ownerFolders are the folders whose next folder names the owner (a hero or NPC).
var ownerFolders = []string{"particles/abilities/", "particles/weapon_fx/", "particles/heroes/",
	"particles/upgrades/", "particles/items/"}

// Info is how the FX filter lists an effect.
type Info struct {
	Name     string
	Owner    string
	Category int
}

var friendlyEffects = map[string]Info{
	"particles/generic/holding_gold_neutral.vpcf":       {Name: "Souls Bag (Unsecured)", Owner: "Player", Category: CategoryWorld},
	"particles/generic/holding_gold_neutral_model.vpcf": {Name: "Souls Bag Model", Owner: "Player", Category: CategoryWorld},
	"particles/generic/idol_carry.vpcf":                 {Name: "Soul Urn (Carried)", Owner: "Player", Category: CategoryWorld},
	"particles/generic/idol_carry_model.vpcf":           {Name: "Soul Urn Model", Owner: "Player", Category: CategoryWorld},
	"particles/generic/holding_gold_idol.vpcf":          {Name: "Soul Urn Glow", Owner: "Player", Category: CategoryWorld},
}

// fallbackHex returns the 16 lower-case hex digits of a fallback path ("fx_<16 hex>.vpcf").
func fallbackHex(p string) (string, bool) {
	if len(p) != 3+16+5 || !strings.HasPrefix(p, "fx_") || !strings.HasSuffix(p, ".vpcf") {
		return "", false
	}
	hex := p[3 : 3+16]
	for i := 0; i < len(hex); i++ {
		c := hex[i]
		if !((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')) {
			return "", false
		}
	}
	return hex, true
}

// Classify derives an effect's friendly name, owner and category from its path. It mirrors
// dolly/fx_filter.py classify(); both are tested against the same vectors.
func Classify(path string) Info {
	p := NormalizePath(path)
	if info, ok := friendlyEffects[p]; ok {
		return info
	}
	if hex, ok := fallbackHex(p); ok {
		return Info{Name: "Effect " + hex[:8], Owner: "Unknown", Category: CategoryWorld}
	}
	cat := CategoryWorld
	switch {
	case hasAnyPrefix(p, abilityPrefixes):
		cat = CategoryAbilities
	case hasAnyPrefix(p, combatPrefixes) || containsAny(stem(p), combatTokens):
		cat = CategoryCombat
	}
	owner := ""
	for _, f := range ownerFolders {
		if rest, ok := strings.CutPrefix(p, f); ok {
			if folder, _, ok := strings.Cut(rest, "/"); ok {
				owner = folder
			}
			break
		}
	}
	if owner == "" {
		switch {
		case strings.HasPrefix(p, "particles/npc/"):
			owner = "npc"
		case strings.HasPrefix(p, "particles/trooper/"):
			owner = "trooper"
		}
	}
	s := stem(p)
	if owner != "" && owner != "npc" {
		if rest, ok := strings.CutPrefix(s, owner+"_"); ok && rest != "" {
			s = rest
		}
	}
	label := words(owner)
	if label == "" {
		label = CategoryNames[cat]
	}
	return Info{Name: words(s), Owner: label, Category: cat}
}

func stem(p string) string {
	s := p[strings.LastIndexByte(p, '/')+1:]
	return strings.TrimSuffix(s, ".vpcf")
}

func hasAnyPrefix(s string, prefixes []string) bool {
	for _, p := range prefixes {
		if strings.HasPrefix(s, p) {
			return true
		}
	}
	return false
}

func containsAny(s string, tokens []string) bool {
	for _, t := range tokens {
		if strings.Contains(s, t) {
			return true
		}
	}
	return false
}

var upperWords = map[string]bool{"fx": true, "vfx": true, "ui": true, "hud": true, "aoe": true,
	"npc": true, "cp": true, "lod": true}

// words title-cases a snake_case name the way dolly/stage_fx.py display_name does.
func words(s string) string {
	parts := strings.FieldsFunc(s, func(r rune) bool { return r == '_' || r == '-' || r == ' ' })
	for i, w := range parts {
		switch {
		case upperWords[w]:
			parts[i] = strings.ToUpper(w)
		case w[0] >= '0' && w[0] <= '9':
		default:
			parts[i] = strings.ToUpper(w[:1]) + w[1:]
		}
	}
	return strings.Join(parts, " ")
}
