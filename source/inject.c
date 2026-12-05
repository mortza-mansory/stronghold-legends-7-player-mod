/*
 * inject.exe - find StrongholdLegends.exe and load shl6.dll into it.
 *
 * Usage:
 *    inject.exe                       (looks for StrongholdLegends.exe, loads shl6.dll)
 *    inject.exe <pid>                 (inject into a specific pid)
 *    inject.exe <pid> <dllname>       (load a different dll next to inject.exe)
 *    inject.exe 0 <dllname>           (find the game, load the named dll)
 *
 * The DLL is loaded from the same folder as inject.exe.
 */

#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <string.h>

static DWORD find_pid(const char *name)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;

    PROCESSENTRY32 pe;
    pe.dwSize = sizeof(pe);
    DWORD pid = 0;

    if (Process32First(snap, &pe))
    {
        do
        {
            if (_stricmp(pe.szExeFile, name) == 0)
            {
                pid = pe.th32ProcessID;
                break;
            }
        } while (Process32Next(snap, &pe));
    }
    CloseHandle(snap);
    return pid;
}

int main(int argc, char **argv)
{
    char dll[MAX_PATH];
    GetModuleFileNameA(NULL, dll, MAX_PATH);
    char *slash = strrchr(dll, '\\');
    if (slash) strcpy(slash + 1, (argc >= 3 && argv[2][0]) ? argv[2] : "shl6.dll");

    if (GetFileAttributesA(dll) == INVALID_FILE_ATTRIBUTES)
    {
        printf("cannot find DLL: %s\n", dll);
        return 1;
    }

    DWORD pid = 0;
    if (argc >= 2)
        pid = (DWORD)strtoul(argv[1], NULL, 0);
    if (pid == 0)
        pid = find_pid("StrongholdLegends.exe");

    if (pid == 0)
    {
        printf("StrongholdLegends.exe is not running.\n");
        printf("Start the game first, then run this while the game is at the menu.\n");
        return 1;
    }

    printf("target pid = %lu\n", pid);
    printf("dll        = %s\n", dll);

    HANDLE hp = OpenProcess(PROCESS_ALL_ACCESS, FALSE, pid);
    if (!hp)
    {
        printf("OpenProcess failed: %lu (try running as administrator)\n", GetLastError());
        return 1;
    }

    SIZE_T len = strlen(dll) + 1;
    void *remote = VirtualAllocEx(hp, NULL, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!remote)
    {
        printf("VirtualAllocEx failed: %lu\n", GetLastError());
        CloseHandle(hp);
        return 1;
    }

    if (!WriteProcessMemory(hp, remote, dll, len, NULL))
    {
        printf("WriteProcessMemory failed: %lu\n", GetLastError());
        CloseHandle(hp);
        return 1;
    }

    HMODULE k32 = GetModuleHandleA("kernel32.dll");
    FARPROC loadlib = GetProcAddress(k32, "LoadLibraryA");

    HANDLE th = CreateRemoteThread(hp, NULL, 0,
                                   (LPTHREAD_START_ROUTINE)loadlib,
                                   remote, 0, NULL);
    if (!th)
    {
        printf("CreateRemoteThread failed: %lu\n", GetLastError());
        CloseHandle(hp);
        return 1;
    }

    WaitForSingleObject(th, 10000);

    DWORD code = 0;
    if (GetExitCodeThread(th, &code))
    {
        if (code == 0)
            printf("LoadLibraryA returned 0 - injection FAILED (see shl6.log / permissions)\n");
        else
            printf("LoadLibraryA returned 0x%lX - injection OK\n", code);
    }

    CloseHandle(th);
    CloseHandle(hp);
    return 0;
}
