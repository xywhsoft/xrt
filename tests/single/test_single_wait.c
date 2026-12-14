#define XRT_IMPLEMENTATION
#include "../../single/xrt.h"
int main(void)
{
    #if !defined(_WIN32) && !defined(_WIN64)
    struct timespec t = { 7, 999999999L };
    if ( __xrtWaitAddSeconds(&t, 1.0 / 4096.0) != XWAIT_OK ||
        t.tv_sec != 8 || t.tv_nsec != 244140L ) return 2;
    if ( __xrtWaitAddSeconds(&t, 0x1p63) != XWAIT_ERROR || t.tv_sec != 8 ) return 3;
    xrtClearError();
    if ( sizeof(time_t) == 4 && (time_t)-1 < 0 ) {
        t.tv_sec = INT32_MAX;
        if ( __xrtWaitAddSeconds(&t, 1.0) != XWAIT_ERROR || t.tv_sec != INT32_MAX ) return 4;
        xrtClearError();
    }
    #endif
    double Limit = __xrtWaitAfter(1);
    return XRT_WAIT_FOREVER == -1 && isfinite(Limit) &&
        __xrtWaitRemaining(Limit) <= 2 && isnan(__xrtWaitAfter(-2)) ? 0 : 1;
}
