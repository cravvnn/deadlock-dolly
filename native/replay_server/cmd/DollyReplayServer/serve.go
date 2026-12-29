package main

import (
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"math"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"time"

	"dolly/replay_server/internal/index"
	"dolly/replay_server/internal/ipc"
	"dolly/replay_server/internal/microdemo"
	"dolly/replay_server/internal/particles"
	"dolly/replay_server/internal/stream"
)

const ServeABI = 1

type serveArgs struct {
	in, stub, pipe, shm string
	pid                 uint32
	ringMB              uint64
	idleSeconds         float64
	start               uint32
	hide                uint32
	deltaAttach bool
	fxNames string
}

func parseServe(args []string) (*serveArgs, error) {
	a := &serveArgs{ringMB: 8, idleSeconds: 15}
	var pos []string
	for i := 0; i < len(args); i++ {
		arg := args[i]
		if !strings.HasPrefix(arg, "--") {
			pos = append(pos, arg)
			continue
		}
		k, v, hasValue := strings.Cut(strings.TrimPrefix(arg, "--"), "=")
		if !hasValue {
			if i+1 >= len(args) {
				return nil, fmt.Errorf("--%s needs a value", k)
			}
			i++
			v = args[i]
		}
		var err error
		switch k {
		case "pid":
			var n uint64
			n, err = strconv.ParseUint(v, 10, 32)
			a.pid = uint32(n)
		case "stub":
			a.stub = v
		case "fx-names":
			a.fxNames = v
		case "pipe":
			a.pipe = v
		case "shm":
			a.shm = v
		case "ring-mb":
			a.ringMB, err = strconv.ParseUint(v, 10, 16)
		case "idle-seconds":
			a.idleSeconds, err = strconv.ParseFloat(v, 64)
		case "start":
			var n uint64
			n, err = strconv.ParseUint(v, 10, 32)
			a.start = uint32(n)
		case "attach-sync":
			switch v {
			case "full":
				a.deltaAttach = false
			case "delta":
				a.deltaAttach = true
			default:
				err = errors.New("want full or delta")
			}
		case "hide":
			var n uint64
			n, err = strconv.ParseUint(v, 0, 8)
			a.hide = uint32(n)
		default:
			return nil, fmt.Errorf("unknown flag --%s", k)
		}
		if err != nil {
			return nil, fmt.Errorf("--%s: %w", k, err)
		}
	}
	if len(pos) != 1 || a.pid == 0 || a.stub == "" {
		return nil, errors.New(usage)
	}
	a.in = pos[0]
	if a.ringMB == 0 || a.ringMB&(a.ringMB-1) != 0 || a.ringMB > 256 {
		return nil, errors.New("--ring-mb must be a power of two up to 256")
	}
	if a.idleSeconds < 2 || a.idleSeconds > 120 {
		return nil, errors.New("--idle-seconds must be between 2 and 120")
	}
	if a.pipe == "" {
		a.pipe = fmt.Sprintf(`\\.\pipe\dolly-replay-%d`, a.pid)
	}
	if a.shm == "" {
		a.shm = fmt.Sprintf(`Local\DollyReplayRing_%d`, a.pid)
	}
	return a, nil
}

func fileSHA256(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func ready(v map[string]any) {
	v["abi"] = ServeABI
	b, _ := json.Marshal(v)
	os.Stdout.Write(append(b, '\n'))
}

func runServe(args []string) error {
	a, err := parseServe(args)
	if err != nil {
		return err
	}
	if err := serve(a); err != nil {
		ready(map[string]any{"ready": false, "error": err.Error()})
		return err
	}
	return nil
}

func serve(a *serveArgs) error {
	t0 := time.Now()
	type digest struct {
		sum string
		err error
	}
	sums := make(chan digest, 1)
	go func() {
		s, err := fileSHA256(a.in)
		sums <- digest{s, err}
	}()
	ix, err := index.Build(a.in, index.Options{})
	if err != nil {
		return err
	}
	defer ix.Close()
	indexMs := time.Since(t0).Milliseconds()
	d := <-sums
	if d.err != nil {
		return d.err
	}
	interval := ix.Signon.Schema.TickInterval
	live, err := microdemo.NewLive(ix, microdemo.LiveOptions{
		Start:         min(a.start, ix.LastTick),
		IdleTicks:     uint32(a.idleSeconds/float64(interval) + 0.5),
		Hide:          index.Mask(a.hide) &^ index.Preserve,
		StripMessages: stream.StripMessages,
		DeltaAttach:   a.deltaAttach,
	})
	if err != nil {
		return err
	}
	defer live.Close()
	stub, err := live.WriteStub(a.stub)
	if err != nil {
		os.Remove(a.stub)
		return err
	}
	capacity := a.ringMB << 20
	m, err := ipc.CreateMappingWait(a.shm, ipc.Size(capacity), 2*time.Second)
	if err != nil {
		return err
	}
	defer m.Close()
	ring, err := ipc.Init(m.Mem, capacity, ipc.Meta{
		TickIntervalBits: math.Float32bits(interval),
		TotalTicks:       ix.LastTick,
		ServerPID:        uint32(os.Getpid()),
		StubBaseTick:     stub.Base,
		StubName:         filepath.Base(a.stub),
		ReplayName:       filepath.Base(a.in),
	})
	if err != nil {
		return err
	}
	pipe, err := ipc.ListenPipeWait(a.pipe, 2*time.Second)
	if err != nil {
		return fmt.Errorf("pipe %s: %w", a.pipe, err)
	}
	defer pipe.Close()
	sess, err := stream.New(ix, live, ring, stream.DefaultOptions)
	if err != nil {
		return err
	}
	fxNames := 0
	if a.fxNames != "" {
		if names, err := loadNames(a.fxNames); err == nil {
			sess.SetNames(names)
			fxNames = len(names)
		} else {
			fmt.Fprintln(os.Stderr, "DollyReplayServer: fx names: "+err.Error())
		}
	}
	attachSync := "full"
	if a.deltaAttach {
		attachSync = "delta"
	}
	info := map[string]any{
		"ready": true, "pipe": a.pipe, "shm": a.shm, "stub": a.stub, "ticks": ix.LastTick,
		"tick_rate": 1 / float64(interval), "tick_interval": interval, "index_ms": indexMs,
		"sha256": d.sum, "base_tick": stub.Base, "idle_ticks": stub.IdleTicks,
		"stub_bytes": stub.Bytes, "ring_bytes": capacity, "server_pid": os.Getpid(),
		"start_tick": live.Replay(), "attach_sync": attachSync, "fx_names": fxNames,
	}
	ring.SetFlags(ipc.FlagServerReady | ipc.FlagArmed | ipc.FlagPaused)
	ready(info)

	done := make(chan string, 4)
	go func() {
		if err := ipc.WaitProcess(a.pid); err != nil {
			done <- "parent: " + err.Error()
			return
		}
		done <- "parent exited"
	}()
	stopPump := make(chan struct{})
	wakePump := make(chan struct{}, 1)
	pumpDone := make(chan struct{})
	go func() {
		defer close(pumpDone)
		interval := 8 * time.Millisecond
		timer := time.NewTimer(interval)
		defer timer.Stop()
		nextInterval := func(wrote int, active, attached bool, cur time.Duration) time.Duration {
			if wrote > 0 {
				return 2 * time.Millisecond
			}
			if !attached {
				return 8 * time.Millisecond
			}
			if active {
				return 4 * time.Millisecond
			}
			if cur < 8*time.Millisecond {
				return 8 * time.Millisecond
			}
			if cur < 32*time.Millisecond {
				return min(cur*2, 32*time.Millisecond)
			}
			return 32 * time.Millisecond
		}
		for {
			select {
			case <-stopPump:
				return
			case <-wakePump:
				if !timer.Stop() {
					select {
					case <-timer.C:
					default:
					}
				}
				wrote, active, attached, _ := sess.PumpStep()
				interval = nextInterval(wrote, active, attached, 2*time.Millisecond)
				timer.Reset(interval)
			case <-timer.C:
				wrote, active, attached, _ := sess.PumpStep()
				interval = nextInterval(wrote, active, attached, interval)
				timer.Reset(interval)
			}
		}
	}()
	go func() {
		done <- servePipe(pipe, sess, info, d.sum, wakePump)
	}()
	reason := <-done
	close(stopPump)
	<-pumpDone
	ring.SetFlags(ipc.FlagClosing)
	ring.ClearFlags(ipc.FlagServerReady | ipc.FlagArmed)
	fmt.Fprintln(os.Stderr, "DollyReplayServer: "+reason)
	return nil
}

func loadNames(path string) (particles.Names, error) {
	f, err := os.Open(path)
	if err != nil {
		return nil, err
	}
	defer f.Close()
	return particles.ReadNames(f)
}

func servePipe(pipe *ipc.Pipe, sess *stream.Session, info map[string]any, sum string, wakePump chan<- struct{}) string {
	if err := pipe.Accept(); err != nil {
		return "pipe: " + err.Error()
	}
	conn := ipc.NewConn(pipe)
	for {
		req, err := conn.ReadRequest()
		if err == io.EOF {
			return "client closed the pipe"
		}
		if err != nil {
			conn.WriteReply(&ipc.Reply{OK: false, Error: err.Error()})
			return "pipe: " + err.Error()
		}
		var rep *ipc.Reply
		if req.ReplaySHA256 != "" && !strings.EqualFold(req.ReplaySHA256, sum) {
			rep = &ipc.Reply{OK: false, Op: req.Op, Seq: req.Seq, Error: "replay_sha256 does not match the served replay"}
		} else {
			rep = sess.Handle(req, info)
			if wakePump != nil {
				select {
				case wakePump <- struct{}{}:
				default:
				}
			}
		}
		if err := conn.WriteReply(rep); err != nil {
			return "pipe: " + err.Error()
		}
		if req.Op == ipc.OpClose {
			return "close requested"
		}
	}
}
