//go:build windows && 386

package main

import (
	"fmt"
	"os"
	"path/filepath"
	"strconv"
	"strings"
	"syscall"
	"unsafe"
)

const (
	th32csSnapProcess = 0x00000002
	processAllAccess  = 0x001f0fff
	memCommit         = 0x00001000
	memReserve        = 0x00002000
	memRelease        = 0x00008000
	pageReadWrite     = 0x04
	waitTimeout       = 0x00000102
	invalidHandle     = ^uintptr(0)
)

var (
	kernel32               = syscall.NewLazyDLL("kernel32.dll")
	procCreateSnapshot     = kernel32.NewProc("CreateToolhelp32Snapshot")
	procProcess32First     = kernel32.NewProc("Process32First")
	procProcess32Next      = kernel32.NewProc("Process32Next")
	procOpenProcess        = kernel32.NewProc("OpenProcess")
	procVirtualAllocEx     = kernel32.NewProc("VirtualAllocEx")
	procVirtualFreeEx      = kernel32.NewProc("VirtualFreeEx")
	procWriteProcessMemory = kernel32.NewProc("WriteProcessMemory")
	procCreateRemoteThread = kernel32.NewProc("CreateRemoteThread")
	procWaitForSingle      = kernel32.NewProc("WaitForSingleObject")
	procGetExitCodeThread  = kernel32.NewProc("GetExitCodeThread")
	procCloseHandle        = kernel32.NewProc("CloseHandle")
	procLoadLibraryA       = kernel32.NewProc("LoadLibraryA")
)

type processEntry32 struct {
	Size            uint32
	CntUsage        uint32
	ProcessID       uint32
	DefaultHeapID   uintptr
	ModuleID        uint32
	CntThreads      uint32
	ParentProcessID uint32
	PriClassBase    int32
	Flags           uint32
	ExeFile         [260]byte
}

func main() {
	if err := run(os.Args[1:]); err != nil {
		fmt.Fprintln(os.Stderr, err)
		os.Exit(1)
	}
}

func run(args []string) error {
	exePath, err := os.Executable()
	if err != nil {
		return err
	}
	dllName := "shl6.dll"
	if len(args) >= 2 && args[1] != "" {
		dllName = args[1]
	}
	dllPath := filepath.Join(filepath.Dir(exePath), dllName)
	if _, err := os.Stat(dllPath); err != nil {
		return fmt.Errorf("cannot find DLL: %s", dllPath)
	}

	var pid uint32
	if len(args) >= 1 {
		value, err := strconv.ParseUint(args[0], 0, 32)
		if err != nil {
			return fmt.Errorf("bad pid %q", args[0])
		}
		pid = uint32(value)
	}
	if pid == 0 {
		pid, err = findPID("StrongholdLegends.exe")
		if err != nil {
			return err
		}
	}
	if pid == 0 {
		return fmt.Errorf("StrongholdLegends.exe is not running\nStart the game first, then run this while the game is at the menu")
	}

	fmt.Printf("target pid = %d\n", pid)
	fmt.Printf("dll        = %s\n", dllPath)

	process, _, errno := procOpenProcess.Call(processAllAccess, 0, uintptr(pid))
	if process == 0 {
		return fmt.Errorf("OpenProcess failed: %v (try running as administrator)", errno)
	}
	defer closeHandle(process)

	dllBytes := append([]byte(dllPath), 0)
	remote, _, errno := procVirtualAllocEx.Call(
		process, 0, uintptr(len(dllBytes)), memCommit|memReserve, pageReadWrite)
	if remote == 0 {
		return fmt.Errorf("VirtualAllocEx failed: %v", errno)
	}
	defer procVirtualFreeEx.Call(process, remote, 0, memRelease)

	var written uintptr
	ok, _, errno := procWriteProcessMemory.Call(
		process, remote, uintptr(unsafe.Pointer(&dllBytes[0])),
		uintptr(len(dllBytes)), uintptr(unsafe.Pointer(&written)))
	if ok == 0 {
		return fmt.Errorf("WriteProcessMemory failed: %v", errno)
	}

	thread, _, errno := procCreateRemoteThread.Call(
		process, 0, 0, procLoadLibraryA.Addr(), remote, 0, 0)
	if thread == 0 {
		return fmt.Errorf("CreateRemoteThread failed: %v", errno)
	}
	defer closeHandle(thread)

	waitResult, _, errno := procWaitForSingle.Call(thread, 10000)
	if waitResult == waitTimeout {
		return fmt.Errorf("LoadLibraryA timed out after 10 seconds")
	}
	if waitResult == 0xffffffff {
		return fmt.Errorf("WaitForSingleObject failed: %v", errno)
	}

	var code uint32
	ok, _, errno = procGetExitCodeThread.Call(thread, uintptr(unsafe.Pointer(&code)))
	if ok == 0 {
		return fmt.Errorf("GetExitCodeThread failed: %v", errno)
	}
	if code == 0 {
		return fmt.Errorf("LoadLibraryA returned 0 - injection FAILED (see shl6.log / permissions)")
	}
	fmt.Printf("LoadLibraryA returned 0x%X - injection OK\n", code)
	return nil
}

func findPID(name string) (uint32, error) {
	snapshot, _, errno := procCreateSnapshot.Call(th32csSnapProcess, 0)
	if snapshot == invalidHandle {
		return 0, fmt.Errorf("CreateToolhelp32Snapshot failed: %v", errno)
	}
	defer closeHandle(snapshot)

	var entry processEntry32
	entry.Size = uint32(unsafe.Sizeof(entry))
	ok, _, _ := procProcess32First.Call(snapshot, uintptr(unsafe.Pointer(&entry)))
	for ok != 0 {
		exeNameBytes := entry.ExeFile[:]
		if end := strings.IndexByte(string(exeNameBytes), 0); end >= 0 {
			exeNameBytes = exeNameBytes[:end]
		}
		exeName := string(exeNameBytes)
		if strings.EqualFold(exeName, name) {
			return entry.ProcessID, nil
		}
		ok, _, _ = procProcess32Next.Call(snapshot, uintptr(unsafe.Pointer(&entry)))
	}
	return 0, nil
}

func closeHandle(handle uintptr) {
	procCloseHandle.Call(handle)
}
