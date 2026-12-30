/* Count real OS reads and inject failure at the default-slot write. */
#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <windows.h>
#ifndef FLS_OUT_OF_INDEXES
#define FLS_OUT_OF_INDEXES ((DWORD)0xffffffffu)
PVOID WINAPI FlsGetValue(DWORD);
BOOL WINAPI FlsSetValue(DWORD, PVOID);
#endif
static volatile LONG ReadCount, WriteCount;
static BOOL RejectWrite;
static PVOID WINAPI testReadSlot(DWORD iKey)
{
    (void)InterlockedIncrement(&ReadCount);
    return FlsGetValue(iKey);
}
static BOOL WINAPI testWriteSlot(DWORD iKey, PVOID pValue)
{
    (void)InterlockedIncrement(&WriteCount);
    return RejectWrite ? FALSE : FlsSetValue(iKey, pValue);
}
#define FlsGetValue testReadSlot
#define FlsSetValue testWriteSlot
#endif
#define XRT_MODULE_CORE
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#include "../test.h"

#if defined(_WIN32) || defined(_WIN64)
typedef struct test_error_fiber {
    void* Main;
    const xerror* Error;
} test_error_fiber;

static const xerror *ReentryError, *ExpectedError;
static BOOL ReenterOnFree, Reentered, RejectOnExit;

static void* testAlloc(void* pContext, size_t iSize)
{
    (void)pContext;
    return malloc(iSize);
}

static void* testRealloc(void* pContext, void* pMemory, size_t iSize)
{
    (void)pContext;
    return realloc(pMemory, iSize);
}

static void testFree(void* pContext, void* pMemory)
{
    (void)pContext;
    if (ReenterOnFree) {
        ReenterOnFree = FALSE;
        testRequire(xrtGetError() == ExpectedError, "allocator sees only the live diagnostic");
        xrtSetError(ReentryError);
        testRequire(xrtGetError() == ReentryError, "allocator reentry publishes its own error");
        Reentered = TRUE;
    }
    free(pMemory);
}

static VOID WINAPI testFiber(void* pData)
{
    const test_error_fiber* pFiber = pData;

    testRequire(!xrtGetError(), "fresh fiber starts empty");
    xrtSetError(pFiber->Error);
    testRequire(xrtGetError() == pFiber->Error, "fiber owns its diagnostic");
    SwitchToFiber(pFiber->Main);
    abort();
}

static DWORD WINAPI testThread(void* pData)
{
    const xerror* pError = pData;

    xrtSetError(pError);
    testRequire(xrtGetError() == pError, "thread owns its diagnostic");
    return 0;
}

static DWORD WINAPI testExit(void* pData)
{
    xrtSetErrorTake(pData);
    testRequire(xrtGetError() == pData, "exit owns the last reference");
    ReenterOnFree = TRUE;
    RejectWrite = RejectOnExit;
    return 0;
}

static void testNoDefaultLookup(void)
{
    LONG iBefore = ReadCount, iWrites = WriteCount;

    testRequire(!xrtGetError(), "current default slot is empty");
    xrtClearError();
    testRequire(WriteCount == iWrites, "clearing an empty slot skips the OS write");
    #if defined(XRT_ERROR_TRACK_DEFAULT_SLOTS)
        testRequire(ReadCount == iBefore, "empty process skips the default fiber lookup");
    #else
        (void)iBefore;
    #endif
}
#endif

int main(void)
{
#if defined(_WIN32) || defined(_WIN64)
    const xallocator tAllocator = { NULL, testAlloc, testRealloc, testFree };
    test_error_fiber tFiber = {0};
    xerror* pError;
    xerror* pOld = NULL;
    xrt_error_context tBound = {0};
    void* pOther;
    HANDLE hThread;
    LONG iBefore;

    testRequire(xrtSetAllocator(&tAllocator), "set backing allocator before creating errors");
    pError = xrtErrorCreate(XERR_RANGE, "default.slot", 1, "slot owner");
    testRequire(pError != NULL, "create test diagnostic");
    testNoDefaultLookup();
    xrtSetErrorKind(XERR_AGAIN);
    iBefore = WriteCount;
    xrtSetErrorKind(XERR_AGAIN);
    testRequire(WriteCount == iBefore && xrtErrorKind(xrtGetError()) == XERR_AGAIN,
        "repeated static error skips the OS write");
    xrtClearError();
    testNoDefaultLookup();

    RejectWrite = TRUE;
    testRequire(!xrtTrySwapErrorTake(pError, &pOld) && pOld == NULL, "first write fails");
    RejectWrite = FALSE;
    testNoDefaultLookup();

    xrtSetError(pError);
    testRequire(xrtGetError() == pError, "nonempty default slot is visible");
    iBefore = WriteCount;
    xrtSetError(pError);
    xrtSetErrorTake(xrtErrorRef(pError));
    testRequire(WriteCount == iBefore && xrtGetError() == pError && pError->RefCount == 2,
        "repeated owned errors exchange references without rewriting the slot");
    RejectWrite = TRUE;
    testRequire(!xrtTrySwapErrorTake(NULL, &pOld) && pOld == NULL &&
        xrtGetError() == pError, "failed clear keeps the slot visible");
    xrtClearError();
    testRequire(xrtGetError() == pError && pError->RefCount == 2,
        "failed clear preserves the reference owned by the slot");
    RejectWrite = FALSE;
    xrtClearError();
    testRequire(pError->RefCount == 1, "successful clear releases the slot reference once");
    testNoDefaultLookup();

    tFiber.Main = ConvertThreadToFiber(NULL);
    tFiber.Error = pError;
    testRequire(tFiber.Main != NULL, "convert main fiber");
    pOther = CreateFiber(0, testFiber, &tFiber);
    testRequire(pOther != NULL, "create second fiber");
    SwitchToFiber(pOther);
    iBefore = ReadCount;
    testRequire(!xrtGetError() && ReadCount == iBefore + 1, "remote nonempty slot requires an isolated lookup");
    xrtSetError(pError);
    DeleteFiber(pOther);
    testRequire(xrtGetError() == pError && pError->RefCount == 2,
        "retiring a shared error leaves the current fiber's reference intact");
    xrtClearError();
    testNoDefaultLookup();
    testRequire(ConvertFiberToThread(), "restore main thread");

    hThread = CreateThread(NULL, 0, testThread, pError, 0, NULL);
    testRequire(hThread != NULL && WaitForSingleObject(hThread, 10000) == WAIT_OBJECT_0,
        "worker exits with an owned diagnostic");
    CloseHandle(hThread);
    testNoDefaultLookup();

    /* A default diagnostic may outlive a change to the running processor.
     * Clearing it must debit its original bucket, including on TinyCC. */
    DWORD_PTR iProcessMask, iSystemMask;
    testRequire(GetProcessAffinityMask(GetCurrentProcess(), &iProcessMask, &iSystemMask),
        "get available processors");
    DWORD_PTR iFirst = iProcessMask & ((DWORD_PTR)0 - iProcessMask);
    DWORD_PTR iRemaining = iProcessMask & ~iFirst;
    if (iRemaining) {
        DWORD_PTR iSecond = iRemaining & ((DWORD_PTR)0 - iRemaining);
        DWORD_PTR iPrevious = SetThreadAffinityMask(GetCurrentThread(), iFirst);
        testRequire(iPrevious != 0, "pin first processor");
        xrtSetError(pError);
        testRequire(SetThreadAffinityMask(GetCurrentThread(), iSecond) != 0 &&
            xrtGetError() == pError, "diagnostic follows the fiber across processors");
        xrtClearError();
        testNoDefaultLookup();
        testRequire(SetThreadAffinityMask(GetCurrentThread(), iPrevious) != 0, "restore processor mask");
    }

    testRequire(__xrtErrorContextSwap(&tBound) == NULL, "bind explicit context");
    xrtSetError(pError);
    testRequire(xrtGetError() == pError, "bound error is visible independently of default occupancy");
    xrtClearError();
    testRequire(__xrtErrorContextSwap(NULL) == &tBound, "restore default context");
    testNoDefaultLookup();

    /* Retiring a fiber with a backing allocation invokes the allocator on
     * the current fiber, which already owns a default diagnostic. */
    char sMessage[3072];
    memset(sMessage, 'x', sizeof(sMessage) - 1u);
    sMessage[sizeof(sMessage) - 1u] = '\0';
    xerror* pAbandoned = xrtErrorCreate(XERR_RANGE, "default.slot", 2, sMessage);
    testRequire(pAbandoned != NULL, "create backing-sized diagnostic");
    tFiber.Main = ConvertThreadToFiber(NULL);
    tFiber.Error = pAbandoned;
    testRequire(tFiber.Main != NULL, "convert for reentry");
    pOther = CreateFiber(0, testFiber, &tFiber);
    testRequire(pOther != NULL, "create fiber for allocator reentry");
    SwitchToFiber(pOther);
    xrtErrorFree(pAbandoned);
    xrtSetError(pError);
    ReentryError = xrtErrorCreate(XERR_RANGE, "default.slot", 3, "allocator reentry");
    testRequire(ReentryError != NULL, "create allocator callback diagnostic");
    ExpectedError = pError;
    ReenterOnFree = TRUE;
    DeleteFiber(pOther);
    testRequire(Reentered && xrtGetError() == ReentryError, "teardown preserves the reentrant error");
    xrtClearError();
    testRequire(ConvertFiberToThread(), "restore after allocator reentry");
    testNoDefaultLookup();

    ExpectedError = NULL;
    for (int i = 0; i < 2; ++i) {
        Reentered = FALSE;
        RejectOnExit = i != 0;
        pAbandoned = xrtErrorCreate(XERR_RANGE, "default.slot", 4, sMessage);
        testRequire(pAbandoned != NULL, "create thread exit diagnostic");
        hThread = CreateThread(NULL, 0, testExit, pAbandoned, 0, NULL);
        testRequire(hThread && WaitForSingleObject(hThread, 10000) == WAIT_OBJECT_0,
            "exit while the allocator publishes another error");
        CloseHandle(hThread);
        RejectWrite = FALSE;
        testRequire(Reentered && ReentryError->RefCount == 1, "release the exit callback's reference");
        testNoDefaultLookup();
    }
    xrtErrorFree((xerror*)ReentryError);
    xrtErrorFree(pError);
#else
    testRequire(xrtGetError() == NULL, "initial diagnostic is empty");
#endif
    puts("[PASS] default error slots preserve fiber, thread and explicit-context isolation");
    return 0;
}
