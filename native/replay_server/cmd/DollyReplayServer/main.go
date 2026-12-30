// DollyReplayServer is the local replay engine: it indexes a Deadlock replay into keyframes
// and deltas and re-encodes it with its own PacketEntities encoder. Phase 1 exposes the
// encoder through micro-demos, short demo files the game plays with playdemo. The replay
// itself is only read.
//
//	DollyReplayServer microdemo <in.dem> <startTick> <seconds> <out.dem> [flags]
//		--strip                   drop the default strip classes and messages
//		--rebase=N                shift every emitted server tick by N
//		--jump=t:T                after t output seconds, jump to replay tick T
//		--keyframes=N             write a DEM_FullPacket every N output ticks
//		--non-transmitted=copy    copy non_transmitted_entities (default), or omit
//		--verify                  decode the output and compare it with the replay
//	DollyReplayServer index <in.dem> [seeks]
//		build the index and time random seeks
//	DollyReplayServer serve <in.dem> --pid <pid> --stub <out_stub.dem> [flags]
//		--pipe <name>             control pipe (default \\.\pipe\dolly-replay-<pid>)
//		--shm <name>              record ring (default Local\DollyReplayRing_<pid>)
//		--ring-mb=N               ring size in MiB, a power of two (default 8)
//		--idle-seconds=S          stub idle window (default 15)
//		--start=T                 replay tick the stub opens on (default 0)
//		--hide=M                  initial hidden class mask (default 0)
//		--fx-names <file>         effect paths, one per line, that name particle systems in fx_list
//	writes the stub, prints one ready JSON line and serves the live stream until the
//	client sends close, closes the pipe, or process <pid> exits.
//	DollyReplayServer repair-controller <in.dem> <out.dem>
//		synthesize missing CCitadelPlayerController entities into non-delta PacketEntities
package main

import (
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math/rand/v2"
	"os"
	"runtime"
	"sort"
	"strconv"
	"strings"
	"time"

	"github.com/klauspost/compress/zstd"

	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/repair"
	"dolly/replay_server/internal/views"
)

const usage = `usage:
  DollyReplayServer microdemo <in.dem> <startTick> <seconds> <out.dem> [--strip] [--rebase=N] [--jump=t:T] [--keyframes=N] [--non-transmitted=copy|omit] [--verify]
  DollyReplayServer index <in.dem> [seeks]
  DollyReplayServer serve <in.dem> --pid <pid> --stub <out_stub.dem> [--pipe <name>] [--shm <name>] [--ring-mb=N] [--idle-seconds=S] [--start=T] [--hide=M] [--attach-sync=full|delta] [--fx-names=F]
  DollyReplayServer zstd-decompress <in.zst|-> [out.dem|-]
  DollyReplayServer repair-controller <in.dem> <out.dem>
  DollyReplayServer views <in.dem> <out.bin> [--slot N]`

func main() {
	if len(os.Args) < 2 {
		fail(errors.New(usage))
	}
	var err error
	switch os.Args[1] {
	case "microdemo":
		err = runMicrodemo(os.Args[2:])
	case "index":
		err = runIndex(os.Args[2:])
	case "serve":
		err = runServe(os.Args[2:])
	case "zstd-decompress":
		err = runZstdDecompress(os.Args[2:])
	case "repair-controller":
		err = runRepairController(os.Args[2:])
	case "views":
		err = runViews(os.Args[2:])
	default:
		err = errors.New(usage)
	}
	if err != nil {
		fail(err)
	}
}

func fail(err error) {
	fmt.Fprintln(os.Stderr, err)
	if errors.Is(err, repair.ErrNotApplicable) {
		os.Exit(3)
	}
	os.Exit(1)
}

func runMicrodemo(args []string) error {
	var pos []string
	flags := map[string]string{}
	for _, a := range args {
		if !strings.HasPrefix(a, "--") {
			pos = append(pos, a)
			continue
		}
		k, v, _ := strings.Cut(strings.TrimPrefix(a, "--"), "=")
		flags[k] = v
	}
	if len(pos) != 4 {
		return errors.New(usage)
	}
	start, err := strconv.ParseUint(pos[1], 10, 32)
	if err != nil {
		return fmt.Errorf("startTick: %w", err)
	}
	seconds, err := strconv.ParseFloat(pos[2], 64)
	if err != nil || seconds <= 0 {
		return fmt.Errorf("seconds: %q", pos[2])
	}
	opt := microdemo.Options{Out: pos[3], Start: uint32(start)}
	var jumpAt float64
	verify := false
	for k, v := range flags {
		switch k {
		case "strip":
			opt.Strip = true
		case "verify":
			verify = true
		case "rebase":
			n, err := strconv.ParseInt(v, 10, 32)
			if err != nil {
				return fmt.Errorf("--rebase: %w", err)
			}
			opt.Rebase = int32(n)
		case "jump":
			at, to, ok := strings.Cut(v, ":")
			s, err1 := strconv.ParseFloat(at, 64)
			t, err2 := strconv.ParseUint(to, 10, 32)
			if !ok || err1 != nil || err2 != nil || s <= 0 {
				return fmt.Errorf("--jump: want seconds:tick, got %q", v)
			}
			opt.Jump = &microdemo.Jump{To: uint32(t)}
			jumpAt = s
		case "keyframes":
			n, err := strconv.ParseUint(v, 10, 32)
			if err != nil {
				return fmt.Errorf("--keyframes: %w", err)
			}
			opt.KeyframeEvery = uint32(n)
		case "non-transmitted":
			switch v {
			case "copy":
			case "omit":
				opt.OmitNonTransmitted = true
			default:
				return fmt.Errorf("--non-transmitted: want copy or omit, got %q", v)
			}
		default:
			return fmt.Errorf("unknown flag --%s", k)
		}
	}

	t0 := time.Now()
	ix, err := index.Build(pos[0], index.Options{})
	if err != nil {
		return err
	}
	defer ix.Close()
	rate := 1 / ix.Signon.Schema.TickInterval
	opt.Ticks = uint32(seconds*float64(rate) + 0.5)
	if opt.Jump != nil {
		opt.Jump.At = uint32(jumpAt*float64(rate) + 0.5)
		if opt.Jump.At == 0 || opt.Jump.At >= opt.Ticks {
			return errors.New("--jump: the jump must fall inside the output")
		}
	}
	t1 := time.Now()
	rep, err := microdemo.Write(ix, opt)
	if err != nil {
		os.Remove(opt.Out)
		return err
	}
	fmt.Printf("index %v, write %v\n", t1.Sub(t0).Round(time.Millisecond), time.Since(t1).Round(time.Millisecond))
	fmt.Printf("%s: %d ticks, %d packets, %d full packets, %d bytes, %d entity ops",
		opt.Out, rep.Ticks, rep.Packets, rep.FullPackets, rep.Bytes, rep.EntityOps)
	if opt.Strip {
		fmt.Printf(", %d stripped", rep.Stripped)
	}
	if opt.Jump != nil {
		fmt.Printf(", jump %d ops %d particles %d sounds stopped", rep.JumpOps, rep.JumpParticles, rep.JumpSounds)
	}
	if rep.ParticlesDropped > 0 {
		fmt.Printf(", %d particle messages dropped", rep.ParticlesDropped)
	}
	if rep.SoundsDropped > 0 {
		fmt.Printf(", %d sound messages dropped", rep.SoundsDropped)
	}
	fmt.Println()
	if !verify {
		return nil
	}
	c, err := microdemo.Verify(ix, opt, 16)
	if err != nil {
		return fmt.Errorf("verify: %w", err)
	}
	n, err := microdemo.StockParse(opt.Out)
	if err != nil {
		return fmt.Errorf("s2replay: %w", err)
	}
	fmt.Printf("verify: %d records, %d ticks compared, %d rebased values, %d pose tick bytes, %d snapped values, %d pending table entries, %d mismatches; s2replay decoded %d messages\n",
		c.Records, c.Checked, c.Rebased, c.PoseTicks, c.Snapped, c.Pending, c.MismatchCount, n)
	for _, m := range c.Mismatches {
		fmt.Println("  " + m)
	}
	if c.MismatchCount > 0 {
		return errors.New("verify failed")
	}
	return nil
}

func runIndex(args []string) error {
	if len(args) < 1 || len(args) > 2 {
		return errors.New(usage)
	}
	seeks := 200
	if len(args) == 2 {
		n, err := strconv.Atoi(args[1])
		if err != nil {
			return fmt.Errorf("seeks: %w", err)
		}
		seeks = n
	}
	ix, err := index.Build(args[0], index.Options{})
	if err != nil {
		return err
	}
	defer ix.Close()
	s := ix.Stats
	fmt.Printf("build %v: %d records, %d messages, %d keyframes, %d segments, %d unique blobs (%d MB raw, %d MB compressed), %d particles\n",
		s.Elapsed.Round(time.Millisecond), s.Records, s.Messages, s.Keyframes, len(ix.Segments), s.UniqueBlobs,
		s.BlobBytes>>20, s.ChunkBytes>>20, len(ix.Particles.Recs))
	runtime.GC()
	var ms runtime.MemStats
	runtime.ReadMemStats(&ms)
	fmt.Printf("heap %d MB, sys %d MB\n", ms.HeapAlloc>>20, ms.Sys>>20)
	if seeks == 0 {
		return nil
	}
	tg, err := ix.StateAt(0)
	if err != nil {
		return err
	}
	m := index.NewMirror(tg, 0)
	rng := rand.New(rand.NewPCG(1, 2))
	times := make([]time.Duration, 0, seeks)
	for i := 0; i < seeks; i++ {
		p, err := ix.PlanSeek(m, rng.Uint32N(ix.LastTick+1), index.SeekOptions{Hide: index.Strip, Snap: true})
		if err != nil {
			return err
		}
		times = append(times, p.Timing.Total)
	}
	sort.Slice(times, func(i, j int) bool { return times[i] < times[j] })
	var sum time.Duration
	for _, d := range times {
		sum += d
	}
	fmt.Printf("seek x%d: avg %v, p50 %v, p95 %v, max %v\n", seeks,
		(sum / time.Duration(seeks)).Round(time.Microsecond), times[seeks/2].Round(time.Microsecond),
		times[seeks*95/100].Round(time.Microsecond), times[seeks-1].Round(time.Microsecond))
	return nil
}

func decompressZstdStream(in io.Reader, out io.Writer) error {
	dec, err := zstd.NewReader(in,
		zstd.WithDecoderConcurrency(1),
		zstd.WithDecoderMaxWindow(128<<20),
	)
	if err != nil {
		return err
	}
	defer dec.Close()
	_, err = io.Copy(out, dec)
	return err
}

func runZstdDecompress(args []string) error {
	if len(args) < 1 || len(args) > 2 {
		return errors.New(usage)
	}
	var in io.Reader = os.Stdin
	if args[0] != "-" {
		f, err := os.Open(args[0])
		if err != nil {
			return err
		}
		defer f.Close()
		in = f
	}
	var out io.Writer = os.Stdout
	var outFile *os.File
	if len(args) == 2 && args[1] != "-" {
		f, err := os.Create(args[1])
		if err != nil {
			return err
		}
		outFile = f
		defer func() {
			if outFile != nil {
				_ = outFile.Close()
			}
		}()
		out = f
	}
	if err := decompressZstdStream(in, out); err != nil {
		return err
	}
	if outFile != nil {
		err := outFile.Close()
		outFile = nil
		return err
	}
	return nil
}

type repairControllerSummary struct {
	Repaired           bool                    `json:"repaired"`
	Controllers        []repair.ControllerSpec `json:"controllers"`
	PatchedPackets     int                     `json:"patched_packets"`
	PatchedFullPackets int                     `json:"patched_fullpackets"`
}

func runRepairController(args []string) error {
	if len(args) != 2 {
		return errors.New(usage)
	}
	rep, err := repair.RepairMissingControllers(args[0], args[1])
	if err != nil {
		return err
	}
	summary := repairControllerSummary{
		Repaired:           true,
		Controllers:        rep.Controllers,
		PatchedPackets:     rep.PatchedPackets,
		PatchedFullPackets: rep.PatchedFullPackets,
	}
	encoded, err := json.Marshal(summary)
	if err != nil {
		return err
	}
	_, err = fmt.Println(string(encoded))
	return err
}

type viewsTrackSummary struct {
	Slot      uint32 `json:"slot"`
	PawnIndex uint32 `json:"pawn_index"`
	Samples   int    `json:"samples"`
	Events    int    `json:"events"`
	FirstTick uint32 `json:"first_tick"`
	LastTick  uint32 `json:"last_tick"`
}

type viewsSummary struct {
	TickRate  float32             `json:"tick_rate"`
	FirstTick uint32              `json:"first_tick"`
	LastTick  uint32              `json:"last_tick"`
	Tracks    []viewsTrackSummary `json:"tracks"`
}

func runViews(args []string) error {
	var pos []string
	var opt views.Options
	for i := 0; i < len(args); i++ {
		a := args[i]
		switch {
		case a == "--slot":
			if i+1 >= len(args) {
				return errors.New("views: --slot requires a value")
			}
			i++
			v, err := strconv.ParseUint(args[i], 10, 32)
			if err != nil {
				return fmt.Errorf("views: --slot: %w", err)
			}
			opt.Slot = uint32(v)
		case strings.HasPrefix(a, "--slot="):
			v, err := strconv.ParseUint(strings.TrimPrefix(a, "--slot="), 10, 32)
			if err != nil {
				return fmt.Errorf("views: --slot: %w", err)
			}
			opt.Slot = uint32(v)
		case strings.HasPrefix(a, "--"):
			return fmt.Errorf("views: unknown flag %s", a)
		default:
			pos = append(pos, a)
		}
	}
	if len(pos) != 2 {
		return errors.New(usage)
	}
	stream, err := views.Extract(pos[0], opt)
	if err != nil {
		return err
	}
	if err := views.WriteFile(pos[1], stream); err != nil {
		return err
	}
	summary := viewsSummary{
		TickRate:  stream.TickRate,
		FirstTick: stream.FirstTick,
		LastTick:  stream.LastTick,
		Tracks:    make([]viewsTrackSummary, len(stream.Tracks)),
	}
	for i, tr := range stream.Tracks {
		summary.Tracks[i] = viewsTrackSummary{
			Slot:      tr.Slot,
			PawnIndex: tr.PawnIndex,
			Samples:   len(tr.Samples),
			Events:    len(tr.Events),
			FirstTick: tr.FirstTick,
			LastTick:  tr.LastTick,
		}
	}
	encoded, err := json.Marshal(summary)
	if err != nil {
		return err
	}
	_, err = fmt.Println(string(encoded))
	return err
}
