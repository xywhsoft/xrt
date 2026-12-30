#if !defined(_WIN32) && !defined(_WIN64) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include <stdbool.h>
static bool FailNativeSet, FailGuard, FailRestore;
static bool rejectWrite(const void* Value)
{
    return FailNativeSet || (FailGuard && Value == (const void*)1) || (FailRestore && Value);
}
#if defined(_WIN32) || defined(_WIN64)
#include <winsock2.h>
#include <windows.h>
static BOOL WINAPI testSwapNativeSet(DWORD Key,PVOID Value)
{if(rejectWrite(Value))return FALSE;return FlsSetValue(Key,Value);}
#define FlsSetValue testSwapNativeSet
#else
#include <pthread.h>
#include <errno.h>
static int testSwapNativeSet(pthread_key_t Key,const void* Value)
{if(rejectWrite(Value))return ENOMEM;return pthread_setspecific(Key,Value);}
#define pthread_setspecific testSwapNativeSet
#if !defined(__TINYC__)
static unsigned Reads;
static void* testNativeGet(pthread_key_t Key)
{
    ++Reads;
    return pthread_getspecific(Key);
}
#define pthread_getspecific testNativeGet
#endif
#endif
#define XRT_MODULE_CORE
#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
#if defined(_WIN32) || defined(_WIN64)
#undef FlsSetValue
#else
#undef pthread_setspecific
#undef pthread_getspecific
#endif
#include "../test.h"
static unsigned Calls;
static void notify(const xerror* Error, ptr Data)
{
    (void)Error;
    ++Calls;
    if (Data) {
        xrtClearError();
        FailRestore = true;
    } else if (Calls == 1) {
        xrtSetErrorKind(XERR_INTERNAL);
    }
}

/* A failed transfer consumes only the supplied reference. A checked swap leaves both owners intact. */
static void testPublishFailure(void)
{
    xerror* A = xrtErrorCreate(XERR_STATE, "slot", 1, "existing");
    xerror* B = xrtErrorCreate(XERR_STATE, "slot", 2, "incoming");
    testRequire(A && B, "create publication fixtures");
    xrtSetErrorTake(A);
    xrtSetErrorHandler(notify, NULL);
    B->RefCount = INT32_MAX;
    xrtSetError(B);
    testRequire(!Calls && xrtGetError() == A && A->RefCount == 1 && B->RefCount == INT32_MAX,
        "failed retain must preserve the slot and both reference counts");
    B->RefCount = 1;
    FailNativeSet = true;
    xrtSetError(B);
    xrtSetErrorTake(xrtErrorRef(B));
    FailNativeSet = false;
    testRequire(!Calls && xrtGetError() == A && A->RefCount == 1 && B->RefCount == 1,
        "failed publication must not notify, replace the slot or leak references");
    FailGuard = true;
    xrtSetError(B);
    FailGuard = false;
    testRequire(!Calls && xrtGetError() == B && B->RefCount == 2,
        "failed recursion guard must suppress unsafe notification");
    xrtSetError(NULL);
    testRequire(!Calls && !xrtGetError() && B->RefCount == 1, "explicit NULL clears the slot");
    xrtSetErrorHandler(notify, B);
    xrtSetError(B);
    FailRestore = false;
    testRequire(Calls == 1 && !xrtGetError() && B->RefCount == 1,
        "failed callback restore leaked the observed reference");
    xrtSetErrorHandler(NULL, NULL);
    xrtErrorFree(B);
}

int main(void)
{
#if !defined(_WIN32) && !defined(_WIN64) && defined(XRT_THREAD_LOCAL)
    xrt_error_context Bound = { 0 };
    unsigned Before = Reads;
    testRequire(!__xrtErrorContextCurrent() && !xrtGetError() && Reads == Before,
        "empty callback state should not read a pthread key");
    testRequire(!__xrtErrorContextSwap(&Bound), "bind fresh error context");
    Before = Reads;
    testRequire(__xrtErrorContextCurrent() == &Bound && !xrtGetError() && Reads == Before,
        "bound callback state should not read a pthread key");
    testRequire(__xrtErrorContextSwap(NULL) == &Bound, "unbind fresh error context");
#endif
    testPublishFailure();
    xerror* A=xrtErrorCreate(XERR_STATE,"swap.native",1,"existing slot owner");xerror* B=xrtErrorCreate(XERR_STATE,"swap.native",2,"incoming caller owner");testRequire(A&&B,"native failure owners");xerror* Old=NULL;
    testRequire(xrtTrySwapErrorTake(A,&Old)&&!Old,"native failure baseline slot");Old=(xerror*)(uintptr_t)1;FailNativeSet=true;bool OK=xrtTrySwapErrorTake(B,&Old);FailNativeSet=false;
    testRequire(!OK&&Old==(xerror*)(uintptr_t)1&&xrtGetError()==A&&xrtErrorCode(B)==2,"native TLS write failure preserves slot, output and incoming owner");
    FailNativeSet=true;OK=xrtTrySwapErrorTake(NULL,&Old);FailNativeSet=false;testRequire(!OK&&Old==(xerror*)(uintptr_t)1&&xrtGetError()==A,"failed take does not lose the existing slot reference");
    FailNativeSet = true;
    testRequire(xrtTakeError() == NULL && xrtGetError() == A,
        "failed native take must not transfer the slot's reference");
    FailNativeSet = false;
    testRequire(xrtTrySwapErrorTake(B,&Old)&&Old==A,"retry after native failure");xrtErrorFree(Old);testRequire(xrtTrySwapErrorTake(NULL,&Old)&&Old==B,"final owning take");xrtErrorFree(Old);puts("[PASS] native TLS setter failure retains every error owner and output");return 0;
}
