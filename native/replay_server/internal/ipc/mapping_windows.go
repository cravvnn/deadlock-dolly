//go:build windows

package ipc

import (
	"errors"
	"fmt"
	"syscall"
	"time"
	"unsafe"
)

// Mapping is a named shared memory block.
type Mapping struct {
	h    syscall.Handle
	addr uintptr
	Mem  []byte
}

var (
	kernel32               = syscall.NewLazyDLL("kernel32.dll")
	procCreateFileMappingW = kernel32.NewProc("CreateFileMappingW")
	procOpenFileMappingW   = kernel32.NewProc("OpenFileMappingW")
	procCreateNamedPipeW   = kernel32.NewProc("CreateNamedPipeW")
	procConnectNamedPipe   = kernel32.NewProc("ConnectNamedPipe")
	procDisconnectPipe     = kernel32.NewProc("DisconnectNamedPipe")
)

const (
	errorAlreadyExists = syscall.Errno(183)
	errorPipeBusy      = syscall.Errno(231)
)

// ErrMappingExists reports that a named shared memory block is still held open.
var ErrMappingExists = errors.New("ipc: shared memory already exists")

// CreateMapping creates a new named mapping of size bytes. It fails if the name exists.
// Calls CreateFileMappingW directly because Go's syscall.CreateFileMapping wrapper
// discards GetLastError() (ERROR_ALREADY_EXISTS) whenever the returned handle is non-zero.
func CreateMapping(name string, size uint64) (*Mapping, error) {
	n, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	r, _, e := procCreateFileMappingW.Call(
		uintptr(syscall.InvalidHandle),
		0,
		uintptr(syscall.PAGE_READWRITE),
		uintptr(uint32(size>>32)),
		uintptr(uint32(size)),
		uintptr(unsafe.Pointer(n)),
	)
	h := syscall.Handle(r)
	if h == 0 {
		return nil, e
	}
	if e == errorAlreadyExists {
		syscall.CloseHandle(h)
		return nil, fmt.Errorf("%w: %s", ErrMappingExists, name)
	}
	return mapView(h, size)
}

// CreateMappingWait retries CreateMapping while a previous game handle to the same
// named ring is still closing (for example during a rapid F9 / Fast Stream switch).
func CreateMappingWait(name string, size uint64, timeout time.Duration) (*Mapping, error) {
	deadline := time.Now().Add(timeout)
	for {
		m, err := CreateMapping(name, size)
		if err == nil || !errors.Is(err, ErrMappingExists) || time.Now().After(deadline) {
			return m, err
		}
		time.Sleep(15 * time.Millisecond)
	}
}

// OpenMapping opens an existing named mapping.
func OpenMapping(name string, size uint64) (*Mapping, error) {
	n, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	const fileMapAllAccess = 0xf001f
	r, _, e := procOpenFileMappingW.Call(fileMapAllAccess, 0, uintptr(unsafe.Pointer(n)))
	if r == 0 {
		return nil, e
	}
	return mapView(syscall.Handle(r), size)
}

func mapView(h syscall.Handle, size uint64) (*Mapping, error) {
	addr, err := syscall.MapViewOfFile(h, syscall.FILE_MAP_WRITE|syscall.FILE_MAP_READ, 0, 0, uintptr(size))
	if addr == 0 {
		syscall.CloseHandle(h)
		return nil, err
	}
	return &Mapping{h: h, addr: addr, Mem: unsafe.Slice((*byte)(*(*unsafe.Pointer)(unsafe.Pointer(&addr))), size)}, nil
}

// Close unmaps the view and closes the handle.
func (m *Mapping) Close() error {
	if m.addr != 0 {
		syscall.UnmapViewOfFile(m.addr)
		m.addr, m.Mem = 0, nil
	}
	if m.h != 0 {
		syscall.CloseHandle(m.h)
		m.h = 0
	}
	return nil
}

// Pipe is a single-instance, local-only, byte-mode named pipe server.
type Pipe struct {
	h syscall.Handle
}

// ListenPipe creates the pipe. Only the first instance may exist, so a second server for
// the same name fails instead of sharing clients.
func ListenPipe(name string) (*Pipe, error) {
	n, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	const (
		pipeAccessDuplex        = 0x3
		fileFlagFirstInstance   = 0x80000
		pipeTypeByte            = 0x0
		pipeWait                = 0x0
		pipeRejectRemoteClients = 0x8
	)
	r, _, e := procCreateNamedPipeW.Call(uintptr(unsafe.Pointer(n)),
		pipeAccessDuplex|fileFlagFirstInstance, pipeTypeByte|pipeWait|pipeRejectRemoteClients,
		1, 64<<10, 64<<10, 0, 0)
	if syscall.Handle(r) == syscall.InvalidHandle {
		return nil, e
	}
	return &Pipe{h: syscall.Handle(r)}, nil
}

// ListenPipeWait retries ListenPipe briefly if a previous server's first-instance
// pipe handle is still closing in the kernel.
func ListenPipeWait(name string, timeout time.Duration) (*Pipe, error) {
	deadline := time.Now().Add(timeout)
	for {
		p, err := ListenPipe(name)
		if err == nil ||
			(!errors.Is(err, syscall.ERROR_ACCESS_DENIED) && !errors.Is(err, errorPipeBusy)) ||
			time.Now().After(deadline) {
			return p, err
		}
		time.Sleep(15 * time.Millisecond)
	}
}

// Accept waits for a client.
func (p *Pipe) Accept() error {
	r, _, e := procConnectNamedPipe.Call(uintptr(p.h), 0)
	if r == 0 && e != syscall.Errno(535) { // ERROR_PIPE_CONNECTED
		return e
	}
	return nil
}

// Read reads from the connected client.
func (p *Pipe) Read(b []byte) (int, error) {
	var n uint32
	err := syscall.ReadFile(p.h, b, &n, nil)
	if err != nil {
		if err == syscall.ERROR_BROKEN_PIPE {
			return int(n), errEOF
		}
		return int(n), err
	}
	if n == 0 && len(b) > 0 {
		return 0, errEOF
	}
	return int(n), nil
}

// Write writes to the connected client.
func (p *Pipe) Write(b []byte) (int, error) {
	var n uint32
	err := syscall.WriteFile(p.h, b, &n, nil)
	return int(n), err
}

// Close disconnects and closes the pipe.
func (p *Pipe) Close() error {
	if p.h != 0 {
		procDisconnectPipe.Call(uintptr(p.h))
		syscall.CloseHandle(p.h)
		p.h = 0
	}
	return nil
}

// WaitProcess blocks until process pid exits. It returns an error if the process cannot be
// opened.
func WaitProcess(pid uint32) error {
	const synchronize = 0x00100000
	h, err := syscall.OpenProcess(synchronize, false, pid)
	if err != nil {
		return err
	}
	defer syscall.CloseHandle(h)
	_, err = syscall.WaitForSingleObject(h, syscall.INFINITE)
	return err
}
