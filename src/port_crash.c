/* Crash report in the log.
 *
 * A crash used to end the log at whatever line came before it, so a player's
 * report said nothing about where. This filter adds what is needed to find it:
 * the exception, the host address as an offset in its module, the firmware call
 * in progress, the guest registers, and the call stack with each frame named by
 * the lifted guest function it is in.
 *
 * It is installed before ps3_stdio_init, which keeps it as the previous filter
 * and flushes the log before and after it.
 *
 * PORT_CRASH_TEST=<seconds> crashes on purpose, to check the report. */
#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

#ifdef _WIN32
#include <windows.h>
#include "ppu_context.h"

extern PPU_THREAD_LOCAL ppu_context* g_active_ctx;   /* runtime/ppu/ppu_loader.cpp */
extern const char* g_last_hle_name;                  /* runtime/ppu/ppu_hle.cpp */
struct port_func_entry { uint64_t addr; void* func; const char* name; };
extern const struct port_func_entry function_table[];   /* the lifted functions */
extern const uint64_t function_table_count;
extern uint8_t* vm_base;

static void print_frame(int n, uintptr_t pc)
{
    char mod[MAX_PATH] = "?";
    HMODULE m = NULL;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCSTR)pc, &m))
        GetModuleFileNameA(m, mod, sizeof mod);
    const char* base = strrchr(mod, '\\');
    base = base ? base + 1 : mod;       /* the file name only: no user paths */

    uintptr_t host = 0;
    uint64_t guest = 0;
    if (m == GetModuleHandleA(NULL)) {
        for (uint64_t k = 0; k < function_table_count; k++) {
            uintptr_t h = (uintptr_t)function_table[k].func;
            if (h <= pc && h > host) { host = h; guest = function_table[k].addr; }
        }
    }
    fprintf(stderr, "[crash]  #%02d %s+0x%llX", n, base, (unsigned long long)(pc - (uintptr_t)m));
    if (guest && pc - host < 0x20000)
        fprintf(stderr, "  guest func_%08X+0x%llX", (unsigned)guest, (unsigned long long)(pc - host));
    fputc('\n', stderr);
}

static LONG WINAPI port_on_crash(EXCEPTION_POINTERS* ep)
{
    static LONG once;
    if (InterlockedExchange(&once, 1)) return EXCEPTION_CONTINUE_SEARCH;

    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    fprintf(stderr, "\n[crash] exception 0x%08lX on host thread %lu",
            er->ExceptionCode, GetCurrentThreadId());
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2) {
        ULONG_PTR a = er->ExceptionInformation[1], b = (ULONG_PTR)vm_base;
        const char* op = er->ExceptionInformation[0] == 1 ? "writing"
                       : er->ExceptionInformation[0] == 8 ? "executing" : "reading";
        if (b && a >= b && a - b < 0x100000000ull)
            fprintf(stderr, ", %s guest address 0x%08llX", op, (unsigned long long)(a - b));
        else
            fprintf(stderr, ", %s 0x%llX", op, (unsigned long long)a);
    }
    fprintf(stderr, "\n[crash] last firmware call: %s\n",
            g_last_hle_name && *g_last_hle_name ? g_last_hle_name : "none");

    const ppu_context* g = g_active_ctx;
    if (g) {
        fprintf(stderr, "[crash] guest thread %u, lr 0x%08X\n",
                (unsigned)g->thread_id, (unsigned)g->lr);
        for (int i = 0; i < 32; i += 4)
            fprintf(stderr, "[crash]  r%-2d %016llX %016llX %016llX %016llX\n", i,
                    (unsigned long long)g->gpr[i],     (unsigned long long)g->gpr[i + 1],
                    (unsigned long long)g->gpr[i + 2], (unsigned long long)g->gpr[i + 3]);
    } else {
        fprintf(stderr, "[crash] not a guest PPU thread\n");
    }

    /* The report so far is safe even if the walk below fails. */
    fflush(stderr);
    CONTEXT c = *ep->ContextRecord;
    for (int n = 0; n < 40 && c.Rip; n++) {
        print_frame(n, (uintptr_t)c.Rip);
        DWORD64 img = 0;
        PRUNTIME_FUNCTION rf = RtlLookupFunctionEntry(c.Rip, &img, NULL);
        if (rf) {
            void* hd = NULL;
            DWORD64 ef = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, img, c.Rip, rf, &c, &hd, &ef, NULL);
        } else {                        /* a leaf, or a call to a bad address */
            SIZE_T got = 0;
            DWORD64 ret = 0;
            if (!ReadProcessMemory(GetCurrentProcess(), (void*)c.Rsp, &ret, sizeof ret, &got) ||
                got != sizeof ret) break;
            c.Rip = ret;
            c.Rsp += 8;
        }
    }
    fprintf(stderr, "[crash] end of report\n");
    fflush(stderr);
    return EXCEPTION_CONTINUE_SEARCH;
}

/* Crash the game's main thread where it stands, as a call to a bad address. */
static HANDLE s_main_thread;

static DWORD WINAPI crash_test(void* sec)
{
    Sleep(1000u * (DWORD)(uintptr_t)sec);
    fprintf(stderr, "[crash] PORT_CRASH_TEST: crashing on purpose\n");
    CONTEXT c;
    c.ContextFlags = CONTEXT_FULL;
    if (SuspendThread(s_main_thread) == (DWORD)-1 || !GetThreadContext(s_main_thread, &c)) return 1;
    c.Rsp -= 8;
    *(DWORD64*)c.Rsp = c.Rip;
    c.Rip = 0x10;
    SetThreadContext(s_main_thread, &c);
    ResumeThread(s_main_thread);
    return 0;
}

void port_crash_early(void)
{
    SetUnhandledExceptionFilter(port_on_crash);
    const char* t = getenv("PORT_CRASH_TEST");
    if (t && atoi(t) > 0 &&
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(),
                        &s_main_thread, 0, FALSE, DUPLICATE_SAME_ACCESS))
        CloseHandle(CreateThread(NULL, 0, crash_test, (void*)(uintptr_t)atoi(t), 0, NULL));
}
#else
void port_crash_early(void) {}
#endif
