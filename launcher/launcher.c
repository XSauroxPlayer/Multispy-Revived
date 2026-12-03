/* Multispy.exe: starts the game from its folder, no installation and no CD.
   The game is the Director projector DATA\spy32.exe; our msvfw32.dll next to it does the rest (see NOTES.md). The
   disc's own launcher (multispy.exe) is a 16-bit program that 64-bit Windows cannot run. */
#include <windows.h>
#include <stdio.h>

static void fail(const char *msg)
{
    MessageBoxA(NULL, msg, "Multispy", MB_ICONERROR);
    ExitProcess(1);
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdline, int show)
{
    char dir[MAX_PATH], data[MAX_PATH + 8], exe[MAX_PATH + 32], line[MAX_PATH + 1024], msg[MAX_PATH + 256];
    GetModuleFileNameA(NULL, dir, MAX_PATH);
    *strrchr(dir, '\\') = 0;
    wsprintfA(data, "%s\\DATA", dir);
    wsprintfA(exe, "%s\\spy32.exe", data);
    if (GetFileAttributesA(exe) == INVALID_FILE_ATTRIBUTES) {
        wsprintfA(msg, "%s is missing.\n\nMultispy.exe must stay in the game folder, next to DATA.", exe);
        fail(msg);
    }
    _snprintf(line, sizeof line, "\"%s\" %s", exe, cmdline);
    line[sizeof line - 1] = 0;
    STARTUPINFOA si = { sizeof si };
    PROCESS_INFORMATION pi;
    if (!CreateProcessA(exe, line, NULL, NULL, FALSE, 0, NULL, data, &si, &pi)) {
        wsprintfA(msg, "Cannot start %s (error %lu).", exe, GetLastError());
        fail(msg);
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return 0;
}
