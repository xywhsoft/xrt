#include <xrt/file.h>
#include <stdio.h>
#include <string.h>

/* Hold the checkpoint after the APP flushes the corresponding action. */
static bool holdBeforeCheckpoint(cstr Path, xbytesview Data)
{
    if (Data.Size != 5 || memcmp(Data.Data, "3000\n", 5))
        return xrtFileWriteAtomicRename(Path, Data);
    if (puts("checkpoint held before 3000") != EOF && fflush(stdout) == 0)
        (void)fgetc(stdin);
    return false;
}

#define xrtFileWriteAtomicRename holdBeforeCheckpoint
#include "../../examples/restart_catchup/main.c"
#undef xrtFileWriteAtomicRename
