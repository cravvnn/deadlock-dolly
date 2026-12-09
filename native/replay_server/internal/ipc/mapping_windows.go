//go:build windows

package ipc

import (
	"errors"
	"syscall"
	"unsafe"
)

// Mapping is a named shared memory block.
type Mapping struct {
	h    syscall.Handle
	addr uintptr
	Mem  []byte
}

var (
	kernel32             = syscall.NewLazyDLL("kernel32.dll")
	procOpenFileMappingW = kernel32.NewProc("OpenFileMappingW")
	procCreateNamedPipeW = kernel32.NewProc("CreateNamedPipeW")
	procConnectNamedPipe = kernel32.NewProc("ConnectNamedPipe")
	procDisconnectPipe   = kernel32.NewProc("DisconnectNamedPipe")
)

const errorAlreadyExists = syscall.Errno(183)

// CreateMapping creates a new named mapping of size bytes. It fails if the name exists.
func CreateMapping(name string, size uint64) (*Mapping, error) {
	n, err := syscall.UTF16PtrFromString(name)
	if err != nil {
		return nil, err
	}
	h, err := syscall.CreateFileMapping(syscall.InvalidHandle, nil, syscall.PAGE_READWRITE,
		uint32(size>>32), uint32(size), n)
	if h == 0 {
		return nil, err
	}
	if err == errorAlreadyExists {
		syscall.CloseHandle(h)
		return nil, errors.New("ipc: shared memory " + name + " already exists")
	}
	return mapView(h, size)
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
