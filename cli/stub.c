/* stub.c: meok-stub.exe, the console forwarder of design 4.1 (about 30 KB in the design; here a few KB). Since decision 0017 it is the program the
 * installer and the portable zip ship as `meok-cli.exe` (WP-4.1); the full console image stays the test runner's.
 * It starts Meok.exe from its own folder with `--cli` and the command line it was given, hands over its standard handles, waits and returns the
 * child's exit code. It costs one extra process launch per call, which on this PC is about 0.8 s.
 *
 * Ctrl+C (WP-3.2): Meok.exe is a GUI-subsystem program and has no console of its own, so a Ctrl+C or Ctrl+Break reaches only this console program, which
 * Windows ends at once (exit code 0xC000013A, as for the full image). The child is therefore put in a job object that is set to end its processes when
 * the job's last handle closes, and the only handle is this program's: whatever ends the forwarder (Ctrl+C, the console window closed, a kill by the
 * runner) ends the command it started, so no Meok.exe is left running behind a prompt that came back. If the job cannot be made or joined, the program
 * works as before. Built every time (tools/configure.py, with the fixed flags of cli/devhost.c). */
#include <windows.h>

#include <stdlib.h>
#include <string.h>

static void say(const char *msg)
{
    HANDLE h = GetStdHandle(STD_ERROR_HANDLE);
    DWORD done;
    if (h && h != INVALID_HANDLE_VALUE) WriteFile(h, msg, (DWORD)lstrlenA(msg), &done, NULL);
}

/* Returns the part of the command line after the program name, exactly as typed (no re-quoting). */
static const wchar_t *args_of(const wchar_t *cmd)
{
    if (*cmd == L'"') { cmd++; while (*cmd && *cmd != L'"') cmd++; if (*cmd) cmd++; }
    else while (*cmd && *cmd != L' ' && *cmd != L'\t') cmd++;
    while (*cmd == L' ' || *cmd == L'\t') cmd++;
    return cmd;
}

int wmain(void)
{
    wchar_t *self = (wchar_t *)LocalAlloc(LMEM_FIXED, 32768 * sizeof(wchar_t));
    wchar_t *cmd, *slash;
    const wchar_t *args = args_of(GetCommandLineW());
    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    DWORD n, code = 1;
    size_t cap;
    HANDLE job;

    if (!self) return 125;
    n = GetModuleFileNameW(NULL, self, 32768 - 16);
    if (n == 0 || n >= 32768 - 16) return 126;
    slash = self + n;
    while (slash > self && slash[-1] != L'\\') slash--;
    lstrcpyW(slash, L"Meok.exe");
    cap = (size_t)lstrlenW(self) + (size_t)lstrlenW(args) + 32;
    cmd = (wchar_t *)LocalAlloc(LMEM_FIXED, cap * sizeof(wchar_t));
    if (!cmd) return 125;
    lstrcpyW(cmd, L"\"");
    lstrcatW(cmd, self);
    lstrcatW(cmd, L"\" --cli ");
    lstrcatW(cmd, args);

    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    {
        HANDLE hs[3];
        int k;
        hs[0] = si.hStdInput; hs[1] = si.hStdOutput; hs[2] = si.hStdError;
        for (k = 0; k < 3; k++)                       /* a handle can be passed on only if it is inheritable */
            if (hs[k] && hs[k] != INVALID_HANDLE_VALUE) SetHandleInformation(hs[k], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
    }
    job = CreateJobObjectW(NULL, NULL);                  /* the child ends with this program, however this program ends */
    if (job) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION li;
        memset(&li, 0, sizeof li);
        li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        if (!SetInformationJobObject(job, JobObjectExtendedLimitInformation, &li, sizeof li)) { CloseHandle(job); job = NULL; }
    }
    if (!CreateProcessW(self, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) { say("meok-stub: cannot start Meok.exe next to this program\n"); return 126; }
    if (job) AssignProcessToJobObject(job, pi.hProcess);   /* best effort: a refusal leaves the program as it was */
    WaitForSingleObject(pi.hProcess, INFINITE);
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (int)code;
}
