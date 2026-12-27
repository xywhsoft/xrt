#include "../internal/xwork_internal.h"
#include "../internal/xwork_text.h"

static bool xwork__buf_append_escaped_bytes(xwork_buf *pBuf, const unsigned char *pData,
                                            size_t iSize)
{
    size_t i;
    for (i = 0u; i < iSize; ++i)
    {
        unsigned char c = pData[i];
        if (c == '\n' || c == '\r' || c == '\t' || (c >= 0x20u && c <= 0x7Eu))
        {
            if (!xwork__buf_append_char(pBuf, (char)c))
                return false;
        }
        else if (!xwork__buf_appendf(pBuf, "\\x%02X", (unsigned int)c))
        {
            return false;
        }
    }
    return true;
}

/* Process pipes are byte streams. Tool results, however, are JSON text and
 * therefore must be valid UTF-8 before they reach the model provider. */
bool xwork__buf_append_process_text(xwork_buf *pBuf, const void *pData, size_t iSize)
{
    const unsigned char *pBytes = (const unsigned char *)pData;
    if (iSize == 0u)
        return true;
    if (!pData)
        return false;
    if (memchr(pData, 0, iSize) == NULL &&
        xrtUtf8Valid((xstrview){(const char *)pData, iSize}, NULL))
    {
        return xwork__buf_append(pBuf, pData, iSize);
    }
    /* Invalid text is losslessly escaped. Never silently substitute glyphs. */
    return xwork__buf_append_escaped_bytes(pBuf, pBytes, iSize);
}

/* Image passthrough: magic sniff decides; the extension is not trusted. */
static const char *xwork__image_mime(const unsigned char *pData, size_t iSize)
{
    if (iSize >= 3u && pData[0] == 0xFF && pData[1] == 0xD8 && pData[2] == 0xFF)
    {
        return "image/jpeg";
    }
    if (iSize >= 8u && pData[0] == 0x89 && pData[1] == 'P' && pData[2] == 'N' && pData[3] == 'G' &&
        pData[4] == 0x0D && pData[5] == 0x0A && pData[6] == 0x1A && pData[7] == 0x0A)
    {
        return "image/png";
    }
    if (iSize >= 6u && (memcmp(pData, "GIF87a", 6u) == 0 || memcmp(pData, "GIF89a", 6u) == 0))
    {
        return "image/gif";
    }
    if (iSize >= 12u && memcmp(pData, "RIFF", 4u) == 0 && memcmp(pData + 8u, "WEBP", 4u) == 0)
    {
        return "image/webp";
    }
    if (iSize >= 2u && pData[0] == 'B' && pData[1] == 'M')
    {
        return "image/bmp";
    }
    return NULL;
}

xwork_result xwork__tool_fail(xwork_tool_output *pOutput, const char *sMessage)
{
    if (!xworkToolOutputSet(pOutput, false, sMessage))
        return XWORK_RESULT_ERROR;
    return XWORK_RESULT_OK;
}

static const char *xwork__process_error_reason(xerrkind eKind)
{
    switch (eKind)
    {
    case XERR_NOT_FOUND:
        return "not_found";
    case XERR_PERMISSION:
        return "permission_denied";
    case XERR_ARGUMENT:
    case XERR_TYPE:
    case XERR_VALUE:
    case XERR_RANGE:
        return "invalid_argument";
    case XERR_UNSUPPORTED:
        return "unsupported";
    case XERR_STATE:
    case XERR_CLOSED:
        return "invalid_state";
    case XERR_MEMORY:
        return "out_of_memory";
    case XERR_TIMEOUT:
        return "timeout";
    case XERR_CANCELLED:
        return "cancelled";
    case XERR_IO:
        return "io_error";
    default:
        return "unknown";
    }
}

static int xwork__diagnostic_prefix(const char *sText, size_t iLimit)
{
    size_t n = sText ? strlen(sText) : 0u;
    if (n <= iLimit)
        return (int)n;
    while (iLimit && ((unsigned char)sText[iLimit] & 0xC0u) == 0x80u)
        --iLimit;
    return (int)iLimit;
}

/* Format before cleanup/refresh replaces the thread error. Error Data can
 * contain arguments or environment secrets and is deliberately omitted. */
static xwork_result xwork__tool_process_fail(xwork_tool_output *pOutput, const char *sStage,
                                             const char *sProgram, const char *sCwd,
                                             const xerror *pCause)
{
    xwork_buf tText = {0};
    const xerror *pError = pCause;
    unsigned int iDepth = 0u;
    bool bOk =
        xwork__buf_appendf(&tText, "process_failure: stage=%s reason=%s\n", sStage,
                           xwork__process_error_reason(pCause ? xrtErrorKind(pCause) : XERR_NONE));
    if (bOk && sProgram)
        bOk = xwork__buf_appendf(&tText, "program: %.*s\n",
                                 xwork__diagnostic_prefix(sProgram, 512u), sProgram);
    if (bOk && sCwd)
        bOk = xwork__buf_appendf(&tText, "cwd: %.*s\n", xwork__diagnostic_prefix(sCwd, 512u), sCwd);
    while (bOk && pError && iDepth++ < 4u)
    {
        const char *sDomain = xrtErrorDomain(pError);
        const char *sOperation = xrtErrorOperation(pError);
        const char *sMessage = xrtErrorMessage(pError);
        bOk = xwork__buf_appendf(
            &tText, "cause: reason=%s domain=%.*s code=%d system_code=%d operation=%.*s\n%.*s\n",
            xwork__process_error_reason(xrtErrorKind(pError)),
            xwork__diagnostic_prefix(sDomain, 80u), sDomain ? sDomain : "",
            (int)xrtErrorCode(pError), (int)xrtErrorSystemCode(pError),
            xwork__diagnostic_prefix(sOperation, 120u), sOperation ? sOperation : "",
            xwork__diagnostic_prefix(sMessage, 240u), sMessage ? sMessage : "");
        if (bOk && xrtErrorSystemCode(pError))
        {
#if defined(_WIN32)
            wchar_t sWide[512];
            char sUtf8[2048];
            DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
                                     NULL, (DWORD)xrtErrorSystemCode(pError), 0, sWide, 512u, NULL);
            int iBytes = n ? WideCharToMultiByte(CP_UTF8, 0, sWide, (int)n, sUtf8,
                                                 (int)sizeof(sUtf8) - 1, NULL, NULL)
                           : 0;
            if (iBytes > 0)
            {
                sUtf8[iBytes] = 0;
                bOk = xwork__buf_appendf(&tText, "system_message: %s\n", sUtf8);
            }
#else
            const char *sSystem = strerror(xrtErrorSystemCode(pError));
            if (sSystem)
                bOk = xwork__buf_appendf(&tText, "system_message: %.*s\n",
                                         xwork__diagnostic_prefix(sSystem, 240u), sSystem);
#endif
        }
        pError = xrtErrorCause(pError);
    }
    if (bOk && !pCause)
        bOk = xwork__buf_append_cstr(
            &tText,
            "Native runtime did not provide a cause; this is not an approval-policy denial.\n");
    if (bOk)
        bOk = xworkToolOutputSet(pOutput, false, tText.pData);
    xwork__buf_unit(&tText);
    return bOk ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

/* Sequential, bounded process logs shared by exec, spawn and the host SDK.
 * Ordinary writes enter the OS cache; no per-chunk durable flush is required.
 * File-backed output retains the prefix, never overwrites it with a tail. */
#define XWORK_OUTPUT_INLINE (32u * 1024u)
#define XWORK_OUTPUT_MAX (64u * 1024u * 1024u)
#define XWORK_OUTPUT_STORE_MAX (1024u * 1024u * 1024u)
#define XWORK_OUTPUT_AGE (7u * 24u * 60u * 60u)

typedef struct xwork_output_stream {
    xfile File;
    xwork_buf Preview;
    char* Path;
    char* Locator;
    uint64_t Received;
    uint64_t Stored;
    uint64_t FileBytes;
    bool Explicit;
    bool MemoryOnly;
    bool Lost;
} xwork_output_stream;

struct xwork_process_output {
    xmutex* Lock;
    xroot Root;
    xroot Run;
    xfile Lease;
    char Id[33];
    char Error[96];
    int SystemCode;
    size_t InlineBytes;
    uint64_t MaxBytes;
    uint64_t StoreBytes;
    uint64_t MaxAgeSeconds;
    uint64_t Stored;
    bool FoldWarnings;
    bool DisableAutoSave;
    bool FilesFromStart;
    bool MergeStderr;
    bool Finished;
    bool Reserved;
    struct xwork_process_output* ActiveNext;
    xwork_output_stream Streams[2];
};

/* POSIX fcntl locks are process-scoped: a second handle in this process can
 * acquire them, and closing that handle releases the process's lock. Protect
 * local collectors/writers with one mutex and skip local active leases before
 * opening them; native file locks then protect us against other processes. */
static xonce xwork__output_once;
static xmutex* xwork__output_gate;
static xwork_process_output* xwork__output_active;
static bool xwork__output_init(void* Unused)
{(void)Unused;xwork__output_gate=xrtMutexCreate();return xwork__output_gate!=NULL;}
static bool xwork__output_local_lock(void)
{return xrtOnce(&xwork__output_once,xwork__output_init,NULL)&&xrtMutexLock(xwork__output_gate);}
static bool xwork__output_local_active(const char* Id)
{for(xwork_process_output* O=xwork__output_active;O;O=O->ActiveNext)if(!strcmp(O->Id,Id))return true;return false;}

static bool xwork__output_name(const char* Name)
{
    size_t i;
    if (!Name || strlen(Name)!=32u) return false;
    for(i=0;i<32u;i++) if(!((Name[i]>='0'&&Name[i]<='9')||(Name[i]>='a'&&Name[i]<='f'))) return false;
    return true;
}

static bool xwork__output_put(xvalue* V,const char* Key,const char* Text)
{return xrtValueObjectSetNew(V,xrtStrView(Key),xrtValueString(xrtStrView(Text?Text:"")));}
static bool xwork__output_uint(xvalue* V,const char* Key,uint64_t N)
{return xrtValueObjectSetNew(V,xrtStrView(Key),xrtValueUInt(N));}
static bool xwork__output_bool(xvalue* V,const char* Key,bool B)
{return xrtValueObjectSetNew(V,xrtStrView(Key),xrtValueBool(B));}
static bool xwork__output_get_uint(const xvalue* V,const char* Key,uint64_t* N)
{
    const xvalue* P=xrtValueObjectGet(V,xrtStrView(Key));int64_t I=0;
    return xrtValueGetUInt(P,N)||(xrtValueGetInt(P,&I)&&I>=0&&(*N=(uint64_t)I,true));
}

static void xwork__output_error(xwork_process_output* O,const char* Reason)
{
    if(!O->Error[0]) {
        snprintf(O->Error,sizeof(O->Error),"%s",Reason);
        O->SystemCode=xrtGetError()?xrtErrorSystemCode(xrtGetError()):0;
    }
}

static xfile xwork__output_file(xroot Root,const char* Name,bool Exclusive)
{
    xfileoptions Opt;xrtFileOptionsInit(&Opt);
    Opt.Flags=XFILE_READ|XFILE_WRITE|XFILE_CREATE|XFILE_NOFOLLOW|(Exclusive?XFILE_EXCLUSIVE:0u);
    Opt.Mode=0600u;Opt.Share=XFILE_SHARE_READ|XFILE_SHARE_WRITE|XFILE_SHARE_DELETE;
    return xrtRootFileOpen(Root,Name,&Opt);
}

static xroot xwork__output_root(xroot Root)
{
    xfileinfo Info;
    if(!Root) return NULL;
    if(!xrtRootStat(Root,"process",false,&Info)) {
        if(xrtErrorKind(xrtGetError())!=XERR_NOT_FOUND) return NULL;
        if(!xrtRootDirCreate(Root,"process",0700u)&&xrtErrorKind(xrtGetError())!=XERR_EXISTS) return NULL;
    } else if(Info.Type!=XFILE_TYPE_DIRECTORY) return NULL;
    return xrtRootOpenIn(Root,"process");
}

/* A collector holds the quota lock. An active writer keeps a separate lifetime
 * lock, so an idle/quiet command cannot be mistaken for an expired log. */
typedef struct xwork_output_old {
    char Name[33];
    uint64_t Bytes;
    int64_t Ended;
} xwork_output_old;

static int xwork__output_old_compare(const void* A,const void* B)
{
    const xwork_output_old* X=A;const xwork_output_old* Y=B;
    return X->Ended<Y->Ended?-1:X->Ended>Y->Ended?1:strcmp(X->Name,Y->Name);
}

static bool xwork__output_receipt_read(xroot Run,uint64_t* Limit,int64_t* Ended)
{
    char Text[256];xfileoptions Opt;xrtFileOptionsInit(&Opt);Opt.Flags=XFILE_READ|XFILE_NOFOLLOW;
    xfile F=xrtRootFileOpen(Run,".receipt.json",&Opt);if(!F)return false;
    size_t N=0;bool Read=xrtRead(F,Text,sizeof(Text)-1u,&N);xrtClose(F);if(!Read||!N||N==sizeof(Text)-1u)return false;
    Text[N]=0;xvalue* V=xrtJsonParse(xrtStrView(Text));uint64_t Stamp=0,Format=0;
    bool Ok=V&&xwork__output_get_uint(V,"format",&Format)&&Format==1u&&
        xwork__output_get_uint(V,"limit",Limit)&&xwork__output_get_uint(V,"ended_ms",&Stamp)&&Stamp<=INT64_MAX;
    if(Ok)*Ended=(int64_t)Stamp;
    xrtValueRelease(V);
    if(Ok) {
        F=xrtRootFileOpen(Run,".finished.json",&Opt);
        if(F) {
            N=0;Read=xrtRead(F,Text,sizeof(Text)-1u,&N);xrtClose(F);
            if(Read&&N&&N<sizeof(Text)-1u) {
                Text[N]=0;V=xrtJsonParse(xrtStrView(Text));
                if(V&&xwork__output_get_uint(V,"ended_ms",&Stamp)&&Stamp<=INT64_MAX)*Ended=(int64_t)Stamp;
                xrtValueRelease(V);
            }
        }
    }
    return Ok;
}

static uint64_t xwork__output_scan(xroot Root,uint64_t Target,uint64_t MaxAgeSeconds,bool* Ok)
{
    xwork_output_old* Old=NULL;size_t Count=0,Cap=0;uint64_t Total=0;int64_t Now=xllmUnixUs()/1000;
    size_t Visited=0;xdir Dir=xrtRootDirOpen(Root,".",0);xdirentry Entry;xdirnext Next=XDIR_NEXT_END;*Ok=Dir!=NULL;
    while(Dir&&(Next=xrtDirNext(Dir,&Entry))==XDIR_NEXT_ITEM) {
        if(++Visited>8192u){*Ok=false;break;}
        if(!(Entry.Flags&XDIR_ENTRY_UTF8)||Entry.Name.Size!=32u)continue;
        char Name[33];memcpy(Name,Entry.Name.Data,32u);Name[32]=0;
        if(!xwork__output_name(Name))continue;
        xfileinfo Info;if(!xrtRootStat(Root,Name,false,&Info)||Info.Type!=XFILE_TYPE_DIRECTORY)continue;
        xroot Run=xrtRootOpenIn(Root,Name);if(!Run){*Ok=false;continue;}
        uint64_t Limit=0,Bytes=0;int64_t Ended=0;
        /* A finalized model result has a session lifetime. Imported files
         * have no local lease/receipt either. Count both against quota,
         * but never evict them while admitting a new process. */
        if (xrtRootStat(Run, ".retained", false, &Info) ||
            !xwork__output_receipt_read(Run,&Limit,&Ended) || !Limit || Limit>XWORK_OUTPUT_STORE_MAX) {
            const char *Names[] = {"stdout.log", "stderr.log"};
            for (size_t i = 0; i < 2u; ++i) {
                if (xrtRootStat(Run,Names[i],false,&Info) && Info.Type==XFILE_TYPE_FILE) {
                    if (Info.Size > UINT64_MAX - Total) { *Ok=false; Total=UINT64_MAX; }
                    else Total+=Info.Size;
                }
            }
            xrtRootClose(Run);
            continue;
        }
        bool Local=xwork__output_local_active(Name);
        xfile Lease=Local?NULL:xwork__output_file(Run,".active.lock",false);
        bool Active=Local||!Lease||!xrtFileLock(Lease,XFILE_LOCK_EXCLUSIVE,false);
        if(Active) Bytes=Limit;
        else {
            /* Re-read completion only after the lifetime lock is acquired. A
             * finishing writer may have been publishing its immutable marker. */
            (void)xwork__output_receipt_read(Run,&Limit,&Ended);
            if(xrtRootStat(Run,"stdout.log",false,&Info)&&Info.Type==XFILE_TYPE_FILE)Bytes+=Info.Size;
            if(xrtRootStat(Run,"stderr.log",false,&Info)&&Info.Type==XFILE_TYPE_FILE)Bytes+=Info.Size;
            if(!Ended) { /* Unlocked unfinished receipt: process owner has gone. */
                if(xrtRootStat(Run,".receipt.json",false,&Info))Ended=Info.Modified;
                else Ended=Now;
            }
            if(Count==Cap) {size_t Next=Cap?Cap*2u:32u;void* P=realloc(Old,Next*sizeof(*Old));if(!P){*Ok=false;xrtClose(Lease);xrtRootClose(Run);break;}Old=P;Cap=Next;}
            memcpy(Old[Count].Name,Name,33u);Old[Count].Bytes=Bytes;Old[Count++].Ended=Ended;
        }
        if(UINT64_MAX-Total<Bytes){*Ok=false;Total=UINT64_MAX;}else Total+=Bytes;
        if(Lease)xrtClose(Lease);
        xrtRootClose(Run);
        if(Count>4096u){*Ok=false;break;}
    }
    if(Next==XDIR_NEXT_ERROR)*Ok=false;
    if(Dir)xrtDirClose(Dir);
    if(Count>1u)qsort(Old,Count,sizeof(*Old),xwork__output_old_compare);
    for(size_t i=0;i<Count;i++) {
        bool Expired=MaxAgeSeconds&&Now>=Old[i].Ended&&(uint64_t)(Now-Old[i].Ended)/1000u>=MaxAgeSeconds;
        if(Total<=Target&&!Expired)continue;
        xroot Run=xrtRootOpenIn(Root,Old[i].Name);if(!Run)continue;
        xfile Lease=xwork__output_file(Run,".active.lock",false);
        bool Removed=false;
        if(Lease&&xrtFileLock(Lease,XFILE_LOCK_EXCLUSIVE,false)) {
            /* Only our fixed files are removed, never recursive arbitrary content. */
            bool A=xrtRootRemove(Run,"stdout.log")||xrtErrorKind(xrtGetError())==XERR_NOT_FOUND;
            bool B=xrtRootRemove(Run,"stderr.log")||xrtErrorKind(xrtGetError())==XERR_NOT_FOUND;
            if(A&&B) {
                bool C=xrtRootRemove(Run,".finished.json")||xrtErrorKind(xrtGetError())==XERR_NOT_FOUND;
                if(C)Removed=xrtRootRemove(Run,".receipt.json");
            }
        }
        if(Lease)xrtClose(Lease);
        if(Removed){(void)xrtRootRemove(Run,".active.lock");Total=Total>=Old[i].Bytes?Total-Old[i].Bytes:0;}
        xrtRootClose(Run);if(Removed)(void)xrtRootRemove(Root,Old[i].Name);
    }
    free(Old);return Total;
}

bool xworkProcessOutputCollect(xroot Directory,uint64_t MaxBytes,uint64_t MaxAgeSeconds)
{
    if(!xwork__output_local_lock())return false;
    xroot Root=Directory?xrtRootOpenIn(Directory,"process"):NULL;
    if(!Root){bool Missing=Directory&&xrtErrorKind(xrtGetError())==XERR_NOT_FOUND;xrtMutexUnlock(xwork__output_gate);return Missing;}
    xfile Gate=xwork__output_file(Root,".quota.lock",false);bool Ok=false;
    if(Gate&&xrtFileLock(Gate,XFILE_LOCK_EXCLUSIVE,true)) {
        uint64_t Total=xwork__output_scan(Root,MaxBytes?MaxBytes:XWORK_OUTPUT_STORE_MAX,MaxAgeSeconds,&Ok);
        Ok=Ok&&Total<=(MaxBytes?MaxBytes:XWORK_OUTPUT_STORE_MAX);
    }
    if(Gate)xrtClose(Gate);
    xrtRootClose(Root);
    xrtMutexUnlock(xwork__output_gate);
    return Ok;
}

static bool xwork__output_receipt(xwork_process_output* O)
{
    if(!O->Run)return true;
    char Text[192];int N=snprintf(Text,sizeof(Text),"{\"format\":1,\"limit\":%llu,\"ended_ms\":%llu}\n",
        (unsigned long long)O->MaxBytes,(unsigned long long)(O->Finished?xllmUnixUs()/1000:0));
    xfileoptions Opt;xrtFileOptionsInit(&Opt);Opt.Flags=XFILE_WRITE|XFILE_CREATE|XFILE_EXCLUSIVE|XFILE_NOFOLLOW;
    Opt.Mode=0600u;Opt.Share=XFILE_SHARE_READ;
    xfile F=xrtRootFileOpen(O->Run,O->Finished?".finished.json":".receipt.json",&Opt);
    bool Ok=F&&N>0&&xrtWriteFull(F,Text,(size_t)N,NULL);if(F)xrtClose(F);return Ok;
}

static bool xwork__output_reserve(xwork_process_output* O)
{
    if(O->Reserved)return true;
    if(!xwork__output_local_lock())return false;
    xroot Root=xwork__output_root(O->Root);if(!Root){xrtMutexUnlock(xwork__output_gate);return false;}
    xfile Gate=xwork__output_file(Root,".quota.lock",false);bool Ok=false;
    if(!Gate||!xrtFileLock(Gate,XFILE_LOCK_EXCLUSIVE,true))goto done;
    bool Scanned=false;uint64_t Total=xwork__output_scan(Root,O->StoreBytes-O->MaxBytes,O->MaxAgeSeconds,&Scanned);
    if(!Scanned||Total>O->StoreBytes-O->MaxBytes){xwork__output_error(O,"store_limit");goto done;}
    uint8_t Random[16];if(!xrtSecureRandom(Random,sizeof(Random)))goto done;
    for(size_t i=0;i<sizeof(Random);i++) {static const char Hex[]="0123456789abcdef";O->Id[i*2u]=Hex[Random[i]>>4];O->Id[i*2u+1u]=Hex[Random[i]&15u];}
    if(!xrtRootDirCreate(Root,O->Id,0700u))goto done;
    O->Run=xrtRootOpenIn(Root,O->Id);if(!O->Run)goto done;
    O->Lease=xwork__output_file(O->Run,".active.lock",true);
    if(!O->Lease||!xrtFileLock(O->Lease,XFILE_LOCK_EXCLUSIVE,false)||!xwork__output_receipt(O))goto done;
    O->Reserved=true;O->ActiveNext=xwork__output_active;xwork__output_active=O;Ok=true;
done:
    if(Gate)xrtClose(Gate);
    xrtRootClose(Root);
    xrtMutexUnlock(xwork__output_gate);
    return Ok;
}

static bool xwork__output_open(xwork_process_output* O,size_t Index)
{
    xwork_output_stream* S=&O->Streams[Index];if(S->File)return true;
    if(S->Explicit) {
        xfileoptions Opt;xrtFileOptionsInit(&Opt);
        Opt.Flags=XFILE_READ|XFILE_WRITE|XFILE_CREATE|XFILE_EXCLUSIVE|XFILE_NOFOLLOW;
        Opt.Mode=0600u;Opt.Share=XFILE_SHARE_READ;
        S->File=xrtFileOpen(S->Path,&Opt);return S->File!=NULL;
    }
    if(!xwork__output_reserve(O))return false;
    const char* Name=Index?"stderr.log":"stdout.log";
    S->File=xwork__output_file(O->Run,Name,true);if(!S->File)return false;
    char Relative[96];snprintf(Relative,sizeof(Relative),"process/%s/%s",O->Id,Name);
    char* Native=xrtPathJoin(xrtRootPath(O->Root),Relative);
    S->Path=Native?xwork__strdup(Native):NULL;if(Native)xrtFree(Native);
    char Locator[112];snprintf(Locator,sizeof(Locator),"@results/%s",Relative);S->Locator=xwork__strdup(Locator);
    return S->Path&&S->Locator;
}

void xworkProcessOutputOptionsInit(xwork_process_output_options* Options)
{
    if(!Options)return;
    memset(Options,0,sizeof(*Options));
    Options->Size=sizeof(*Options);
    Options->InlineBytes=XWORK_OUTPUT_INLINE;Options->MaxBytes=XWORK_OUTPUT_MAX;
    Options->StoreBytes=XWORK_OUTPUT_STORE_MAX;Options->MaxAgeSeconds=XWORK_OUTPUT_AGE;
    Options->FoldWarnings=true;
}

xwork_process_output* xworkProcessOutputCreate(const xwork_process_output_options* Options,xwork_error* Error)
{
    xwork_process_output* O=NULL;xworkErrorInit(Error);
    if(!Options||Options->Size!=sizeof(*Options)||!Options->InlineBytes||Options->InlineBytes>1024u*1024u||
        Options->StoreBytes<Options->MaxBytes||
        !Options->MaxBytes||Options->MaxBytes>XWORK_OUTPUT_STORE_MAX||
        (Options->MergeStderr&&Options->StderrPath))goto invalid;
    if(Options->StdoutPath&&Options->StderrPath&&!strcmp(Options->StdoutPath,Options->StderrPath))goto invalid;
    O=calloc(1,sizeof(*O));if(!O)goto memory;
    O->Lock=xrtMutexCreate();if(!O->Lock)goto memory;
    O->Root=Options->Directory?xrtRootOpenIn(Options->Directory,"."):NULL;
    O->InlineBytes=Options->InlineBytes;O->MaxBytes=Options->MaxBytes;
    O->StoreBytes=Options->StoreBytes;O->MaxAgeSeconds=Options->MaxAgeSeconds;
    O->FoldWarnings=Options->FoldWarnings;
    O->DisableAutoSave=Options->DisableAutoSave&&!Options->FilesFromStart;
    O->FilesFromStart=Options->FilesFromStart;O->MergeStderr=Options->MergeStderr;
    for(size_t i=0;i<2u;i++) {
        const char* Path=i?Options->StderrPath:Options->StdoutPath;
        if(Path) {O->Streams[i].Explicit=true;O->Streams[i].Path=xwork__strdup(Path);if(!O->Streams[i].Path)goto memory;}
        if(i&&O->MergeStderr)continue;
        if((O->FilesFromStart||Path)&&!xwork__output_open(O,i)){
            const xerror* Cause=xrtGetError();
            char Message[384];
            snprintf(Message,sizeof(Message),
                "cannot exclusively create process output files (%s, %s, system_code=%d). %s",
                i?"stderr":"stdout",Cause?xwork__process_error_reason(xrtErrorKind(Cause)):"unavailable",
                Cause?(int)xrtErrorSystemCode(Cause):0,
                Path?"Existing files preserved. Omit stdout_path/stderr_path for automatic log names, or choose new files.":
                "Check automatic log storage permissions, quota and free space.");
            xwork__set_error(Error,XWORK_ERROR_IO,Message);
            goto fail;
        }
    }
    return O;
invalid:xwork__set_error(Error,XWORK_ERROR_INVALID_ARGUMENT,"invalid process output options or overlapping destinations");return NULL;
memory:xwork__set_error(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot allocate process output storage");goto fail;
fail:
    if(O)for(size_t i=0;i<2u;i++)if(O->Streams[i].Explicit&&O->Streams[i].File){
        xrtClose(O->Streams[i].File);O->Streams[i].File=NULL;(void)xrtFileDelete(O->Streams[i].Path);
    }
    if(O)xworkProcessOutputDestroy(O);
    return NULL;
}

bool xworkProcessOutputWrite(xwork_process_output* O,bool Stderr,const void* Data,size_t Size)
{
    if(!O||(!Data&&Size)||!xrtMutexLock(O->Lock))return false;
    size_t Index=Stderr&&!O->MergeStderr?1u:0u;xwork_output_stream* S=&O->Streams[Index];
    if(O->Finished){xrtMutexUnlock(O->Lock);return false;}
    S->Received=UINT64_MAX-S->Received<Size?UINT64_MAX:S->Received+Size;
    size_t Keep=S->Lost?0u:Size;
    if((uint64_t)Keep>O->MaxBytes-O->Stored){Keep=(size_t)(O->MaxBytes-O->Stored);S->Lost=true;xwork__output_error(O,"output_limit");}
    if(S->Lost&&O->Stored==O->MaxBytes)Keep=0;
    /* Keep both streams independently until the exit status is known. Spill
     * before either can exceed its guaranteed quarter of the shared preview. */
    size_t Spill=O->InlineBytes/4u;
    if(Spill>4096u)Spill=4096u;
    if(!S->File&&!O->DisableAutoSave&&!S->MemoryOnly&&Keep&&(S->Preview.iLen+Keep>Spill||
       (Index==1&&O->FoldWarnings&&S->Preview.iLen+Keep>512u)||memchr(Data,0,Keep))) {
        if(!xwork__output_open(O,Index)) {
            /* Quota contention or an inaccessible log directory must not
             * discard even the first chunk. Fall back to a bounded prefix. */
            xwork__output_error(O,"output_open_failed");S->MemoryOnly=true;
            if(S->File){xrtClose(S->File);S->File=NULL;}
            free(S->Path);S->Path=NULL;free(S->Locator);S->Locator=NULL;
        }
        else if(S->Preview.iLen) {
            size_t Written=0;
            bool Ok=xrtWriteAtFull(S->File,0,S->Preview.pData,S->Preview.iLen,&Written);
            S->FileBytes=Written;
            if(!Ok){S->Lost=true;xwork__output_error(O,"output_write_failed");Keep=0;}
        }
    }
    if(!S->File&&(O->DisableAutoSave||S->MemoryOnly)&&Keep>O->InlineBytes-S->Preview.iLen) {
        Keep=O->InlineBytes-S->Preview.iLen;S->Lost=true;xwork__output_error(O,"auto_save_disabled");
    }
    if(Keep&&S->File) {
        size_t Written=0;bool Ok=xrtWriteAtFull(S->File,S->Stored,Data,Keep,&Written);
        S->FileBytes+=Written;
        if(!Ok){S->Lost=true;xwork__output_error(O,"output_write_failed");Keep=Written;}
    }
    if(Keep) {
        size_t PreviewKeep=O->InlineBytes-S->Preview.iLen;
        if(PreviewKeep>Keep)PreviewKeep=Keep;
        if(PreviewKeep&&!xwork__buf_append(&S->Preview,Data,PreviewKeep)) {
            S->Lost=true;xwork__output_error(O,"output_memory_failed");
            if(!S->File)Keep=0;
        }
        S->Stored+=Keep;O->Stored+=Keep;
    }
    xrtMutexUnlock(O->Lock);
    /* Continue draining on quota/IO failure: a stopped reader would deadlock a
     * writer. The snapshot makes any incomplete capture explicit. */
    return true;
}

void xworkProcessOutputFinish(xwork_process_output* O)
{
    if(!O||!O->Lock||!xrtMutexLock(O->Lock))return;
    if(!O->Finished) {
        O->Finished=true;
        for(size_t i=0;i<2u;i++)if(O->Streams[i].File){
            if(!xrtClose(O->Streams[i].File)){O->Streams[i].Lost=true;xwork__output_error(O,"output_close_failed");}
            O->Streams[i].File=NULL;
        }
        if(xwork__output_local_lock()) {
            if(!xwork__output_receipt(O))xwork__output_error(O,"receipt_write_failed");
            xwork_process_output** Link=&xwork__output_active;
            while(*Link&&*Link!=O)Link=&(*Link)->ActiveNext;
            if(*Link==O)*Link=O->ActiveNext;
            if(O->Lease){xrtClose(O->Lease);O->Lease=NULL;}
            xrtMutexUnlock(xwork__output_gate);
        }
    }
    xrtMutexUnlock(O->Lock);
}

/* Fold only identical warnings or the two recognized Git line-ending
 * messages. Never summarize unrelated diagnostics. The raw file is untouched. */
static int xwork__warning_kind(const char* P,size_t N)
{
    static const char Prefix[]="warning: in the working copy of '";
    static const char LF[]="', LF will be replaced by CRLF the next time Git touches it";
    static const char CRLF[]="', CRLF will be replaced by LF the next time Git touches it";
    if(N<9||memcmp(P,"warning: ",9))return 0;
    if(N&&P[N-1]=='\r')N--;
    if(N>=sizeof(Prefix)-1+sizeof(LF)-1&&!memcmp(P,Prefix,sizeof(Prefix)-1)) {
        if(!memcmp(P+N-(sizeof(LF)-1),LF,sizeof(LF)-1))return 2;
        if(!memcmp(P+N-(sizeof(CRLF)-1),CRLF,sizeof(CRLF)-1))return 3;
    }
    return 1;
}

static bool xwork__fold_warnings(const char* P,size_t N,xwork_buf* B,size_t* Folded)
{
    size_t Pos=0,PreviousSize=0;
    int Previous=0;
    const char* Last=NULL;
    while(Pos<N) {
        const char* Start=P+Pos;
        const char* End=memchr(Start,'\n',N-Pos);
        if(!End)return xwork__buf_append(B,Start,N-Pos);
        size_t Length=(size_t)(End-Start);
        int Kind=xwork__warning_kind(Start,Length);
        if(Kind&&Kind==Previous&&(Kind>1||(Length==PreviousSize&&!memcmp(Last,Start,Length)))) {
            ++*Folded;
        } else if(!xwork__buf_append(B,Start,Length+1u))return false;
        Previous=Kind;PreviousSize=Length;Last=Start;Pos+=Length+1u;
    }
    return true;
}

/* A preview is always a prefix unless warnings were summarized. Limit the
 * JSON-escaped payload as well, so a binary command cannot spill the receipt
 * itself and hide the paths. Never end in the middle of a UTF-8 scalar. */
/* Charge serialized JSON bytes for model output. Public process previews
 * have a separate raw byte limit. Never split a multi-byte scalar. */
static size_t xwork__preview_prefix(const char *P, size_t N, size_t Limit, bool Json,
                                    size_t *CostOut)
{
    size_t Cut = 0, Used = 0;
    while (Cut < N)
    {
        unsigned char C = (unsigned char)P[Cut];
        size_t Cost = !Json ? 1u :
            C == '"' || C == '\\' || C == '\n' || C == '\r' || C == '\t' ? 2u :
            C < 32u ? 6u : 1u;
        if (Cost > Limit - Used)
            break;
        Used += Cost;
        ++Cut;
    }
    while (Cut && Cut < N && ((unsigned char)P[Cut] & 0xc0u) == 0x80u)
    {
        --Cut;
        --Used;
    }
    if (CostOut)
        *CostOut = Used;
    return Cut;
}

typedef struct xwork_preview {
    xwork_buf Text;
    const char* Encoding;
    size_t Folded;
    size_t Visible;
    bool Transformed;
} xwork_preview;

static bool xwork__prepare_preview(xwork_process_output* O,size_t Index,xwork_preview* View)
{
    xwork_output_stream* S=&O->Streams[Index];
    size_t N=S->Preview.iLen;
    if(!N)return true;
    const char* P=S->Preview.pData;
    const unsigned char* Raw=(const unsigned char*)P;
    size_t Sample=N<12288u?N:12288u;
    xwork_text_codec Codec;
    if(!xwork__codec_probe(&Codec,NULL,Raw,Sample,S->Received>Sample,true))return false;
    View->Encoding=Codec.Name;
    if(Codec.Unicode==XENCODING_UTF8) {
        if(S->Received>N)N=xwork__utf8_prefix(Raw,N);
        if(!xwork__buf_append_process_text(&View->Text,P+Codec.Bom,N-Codec.Bom))return false;
    } else {
        for(size_t I=Codec.Bom;I<N;) {
            uint32 Scalar;char Encoded[4];
            size_t Step=xwork__text_scalar(&Codec,Raw+I,N-I,&Scalar);
            if(!Step&&S->Received>N&&N-I<4u)break;
            size_t Length=Step&&Scalar?xrtUtf8Encode(Scalar,Encoded):0;
            if(!Length){
                xwork__buf_unit(&View->Text);
                View->Encoding="escaped-bytes";
                if(!xwork__buf_append_escaped_bytes(&View->Text,Raw,N))return false;
                break;
            }
            if(!xwork__buf_append(&View->Text,Encoded,Length))return false;
            I+=Step;
        }
    }
    View->Transformed=N!=View->Text.iLen||(N&&memcmp(P,View->Text.pData,N));
    if(Index==1&&O->FoldWarnings&&S->Path&&View->Text.iLen) {
        xwork_buf Fold={0};
        if(!xwork__fold_warnings(View->Text.pData,View->Text.iLen,&Fold,&View->Folded)) {
            xwork__buf_unit(&Fold);return false;
        }
        xwork__buf_unit(&View->Text);View->Text=Fold;
    }
    return true;
}

static xvalue* xwork__output_stream_value(xwork_process_output* O,size_t Index,
    bool IncludeText,xwork_preview* Preview,bool ForModel)
{
    xwork_output_stream* S=&O->Streams[Index];xvalue* V=xrtValueObject();if(!V)return NULL;
    uint64_t Saved=S->Path?S->FileBytes:S->Stored;
    if(!S->Path&&IncludeText&&Saved>Preview->Visible&&!Preview->Transformed)
        Saved=Preview->Visible;
    size_t Visible=Preview->Visible;
    bool Changed=Preview->Folded||Preview->Transformed;
    bool Omitted=Changed||Saved>Visible;
    uint64_t Offset=Changed?0:Visible;
    if(Preview->Text.pData)Preview->Text.pData[Visible]=0;
    bool Ok=xwork__output_uint(V,"bytes",S->Received)&&xwork__output_uint(V,"saved_bytes",Saved)&&
        xwork__output_bool(V,"complete",O->Finished&&!S->Lost)&&xwork__output_bool(V,"preview_omitted",Omitted)&&
        xwork__output_put(V,"path",S->Locator?S->Locator:S->Path)&&
        (ForModel||xwork__output_put(V,"native_path",S->Path))&&
        xwork__output_uint(V,"preview_bytes",Visible)&&
        xwork__output_uint(V,"omitted_bytes",Saved>Visible?Saved-Visible:0)&&
        xwork__output_uint(V,"lost_bytes",S->Received>Saved?S->Received-Saved:0)&&
        xwork__output_uint(V,"next_offset",Offset)&&
        xwork__output_uint(V,"folded_warnings",Preview->Folded);
    if(Ok&&IncludeText&&Preview->Encoding)
        Ok=xwork__output_put(V,"encoding",Preview->Encoding);
    if(Ok&&IncludeText)Ok=xwork__output_put(V,"text",Preview->Text.pData);
    if(!Ok){xrtValueRelease(V);return NULL;}return V;
}

static xvalue* xwork__output_snapshot(xwork_process_output* O,bool IncludeText,bool PreferStderr,size_t Budget)
{
    if(!O||!xrtMutexLock(O->Lock))return NULL;
    bool ForModel=Budget!=0u;
    xwork_preview Views[2]={0};
    bool Ok=!IncludeText||(xwork__prepare_preview(O,0,&Views[0])&&xwork__prepare_preview(O,1,&Views[1]));
    if(Ok&&IncludeText) {
        xwork_preview* First=&Views[PreferStderr?1:0];
        xwork_preview* Second=&Views[PreferStderr?0:1];
        if(!Budget||Budget>O->InlineBytes)Budget=O->InlineBytes;
        size_t Reserve, Used;
        (void)xwork__preview_prefix(Second->Text.pData,Second->Text.iLen,Budget/4u,ForModel,&Reserve);
        First->Visible=xwork__preview_prefix(First->Text.pData,First->Text.iLen,
                                             Budget-Reserve,ForModel,&Used);
        Second->Visible=xwork__preview_prefix(Second->Text.pData,Second->Text.iLen,
                                              Budget-Used,ForModel,NULL);
        for(size_t I=0;I<2;I++) {
            xwork_output_stream* S=&O->Streams[I];
            if(!S->Path&&Views[I].Visible<Views[I].Text.iLen) {
                S->Lost=true;xwork__output_error(O,O->DisableAutoSave?"auto_save_disabled":"preview_limit");
            }
        }
    }
    xvalue* V=xrtValueObject();
    bool More=false;
    for(size_t I=0;I<2;I++) {
        xwork_output_stream* S=&O->Streams[I];
        if(S->Path&&(S->FileBytes>Views[I].Visible||Views[I].Folded||Views[I].Transformed))More=true;
        if(V&&Ok) {
            xvalue* Stream=xwork__output_stream_value(O,I,IncludeText,&Views[I],ForModel);
            Ok=Stream&&xrtValueObjectSetNew(V,I?XRT_STR_LITERAL("stderr"):XRT_STR_LITERAL("stdout"),Stream);
        }
        xwork__buf_unit(&Views[I].Text);
    }
    Ok=V&&Ok&&xwork__output_bool(V,"output_complete",O->Finished&&!O->Error[0])&&
        xwork__output_bool(V,"stderr_merged",O->MergeStderr)&&xwork__output_put(V,"output_error",O->Error)&&
        xwork__output_uint(V,"output_system_code",O->SystemCode<0?0u:(uint64_t)O->SystemCode);
    if(Ok&&More)Ok=xwork__output_put(V,"read_more","Use read(path, offset=next_offset) or grep on each stream's path. Do not repeat the command.");
    if(Ok&&O->Error[0])Ok=xwork__output_put(V,"output_warning","Capture incomplete. Only saved_bytes are available. Check exit_code before retrying.");
    xrtMutexUnlock(O->Lock);if(!Ok){xrtValueRelease(V);return NULL;}return V;
}

xvalue* xworkProcessOutputSnapshot(xwork_process_output* O,bool IncludeText)
{return xwork__output_snapshot(O,IncludeText,false,0);}

xvalue* xworkProcessOutputPreview(xwork_process_output* O,bool PreferStderr)
{return xwork__output_snapshot(O,true,PreferStderr,0);}

void xworkProcessOutputDestroy(xwork_process_output* O)
{
    if(!O)return;
    xworkProcessOutputFinish(O);
    for(size_t i=0;i<2u;i++){xwork__buf_unit(&O->Streams[i].Preview);free(O->Streams[i].Path);free(O->Streams[i].Locator);}
    if(O->Lease)xrtClose(O->Lease);
    if(O->Run)xrtRootClose(O->Run);
    if(O->Root)xrtRootClose(O->Root);
    if(O->Lock)xrtMutexDestroy(O->Lock);
    free(O);
}

/* Bounded text reads. Byte cursors continue even one very long line without
 * constructing a whole-file tool response or splitting a UTF-8 scalar. */
const char *xwork__result_file_relative(const char *Path)
{
    const char *Relative;
    const char *Slash;
    size_t i;
    if (!Path || strncmp(Path, "@results/", 9u) != 0)
        return NULL;
    Relative = Path + 9u;
    if (!strncmp(Relative, "process/", 8u))
    {
        const char *Id = Relative + 8u;
        const char *End = strchr(Id, '/');
        if (!End || End - Id != 32 || strchr(End + 1u, '/') ||
            (strcmp(End + 1u, "stdout.log") && strcmp(End + 1u, "stderr.log")))
            return NULL;
        for (size_t j = 0; j < 32u; j++)
            if (!((Id[j] >= '0' && Id[j] <= '9') || (Id[j] >= 'a' && Id[j] <= 'f')))
                return NULL;
        return Relative;
    }
    Slash = strchr(Relative, '/');
    if (!Slash || Slash - Relative != 24 || strncmp(Relative, "run-", 4u) != 0 ||
        strlen(Slash + 1u) < 25u || strlen(Relative) > 255u || strchr(Slash + 1u, '/'))
        return NULL;
    for (i = 4u; i < 24u; ++i)
        if (Relative[i] < '0' || Relative[i] > '9')
            return NULL;
    for (i = 0u; i < 20u; ++i)
        if (Slash[1u + i] < '0' || Slash[1u + i] > '9')
            return NULL;
    if (Slash[21] != '-' || strstr(Slash + 1u, ".."))
        return NULL;
    for (i = 1u; Slash[i]; ++i)
    {
        unsigned char c = (unsigned char)Slash[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
              c == '-' || c == '_' || c == '.'))
            return NULL;
    }
    return Relative;
}

xfile xwork__result_file_open(xwork_agent *Agent, const char *Path)
{
    const char *Relative = xwork__result_file_relative(Path);
    char Run[25];
    char *Directory = NULL;
    xroot Root = NULL;
    xfile File = NULL;
    xfileinfo Info;
    xfileoptions Options;
    if (!Relative)
        return NULL;
    if (Agent->pArtifactStore)
        Root = xrtRootOpenIn(Agent->pArtifactStore->pDirectory, ".");
    else
    {
        Directory = xwork__resolve_path(Agent, Agent->sArtifactDirectory, NULL);
        if (Directory)
            Root = xrtRootOpen(Directory);
    }
    if (!Root)
        goto done;
    if (!strncmp(Relative, "process/", 8u))
    {
        const char *End = strchr(Relative + 8u, '/');
        char ProcessRun[41];
        memcpy(ProcessRun, Relative, (size_t)(End - Relative));
        ProcessRun[End - Relative] = 0;
        xroot Process = xrtRootOpenIn(Root, ProcessRun);
        xrtRootClose(Root);
        Root = Process;
        if (!Root)
            goto done;
        xrtFileOptionsInit(&Options);
        Options.Flags = XFILE_READ | XFILE_NOFOLLOW;
        File = xrtRootFileOpen(Root, End + 1u, &Options);
        if (File && (!xrtFileStat(File, &Info) || Info.Type != XFILE_TYPE_FILE))
        {
            xrtClose(File);
            File = NULL;
        }
        goto done;
    }
    memcpy(Run, Relative, 24u);
    Run[24] = 0;
    if (!xrtRootStat(Root, Run, false, &Info) || Info.Type != XFILE_TYPE_DIRECTORY)
        goto done;
    xrtFileOptionsInit(&Options);
    Options.Flags = XFILE_READ | XFILE_NOFOLLOW;
    File = xrtRootFileOpen(Root, Relative, &Options);
done:
    if (Root)
        (void)xrtRootClose(Root);
    free(Directory);
    return File;
}

/* Locators are bounded and escaped so malformed model arguments cannot
 * manufacture extra diagnostic lines. Never include file contents here. */
static bool xwork__read_locator(xwork_buf *Text, const char *Label, const char *Path)
{
    int Limit = xwork__diagnostic_prefix(Path, 512u), i;
    if (!xwork__buf_appendf(Text, "%s: \"", Label))
        return false;
    for (i = 0; i < Limit; ++i)
    {
        unsigned char c = (unsigned char)Path[i];
        if (c == '\n' || c == '\r' || c == '\t')
        {
            if (!xwork__buf_appendf(Text, "\\%c", c == '\n' ? 'n' : c == '\r' ? 'r' : 't'))
                return false;
        }
        else if (c == '"' || c == '\\')
        {
            if (!xwork__buf_append_char(Text, '\\') || !xwork__buf_append_char(Text, (char)c))
                return false;
        }
        else if (c < 0x20u || c == 0x7fu)
        {
            if (!xwork__buf_appendf(Text, "\\x%02X", c))
                return false;
        }
        else if (!xwork__buf_append_char(Text, (char)c))
            return false;
    }
    return xwork__buf_appendf(Text, "%s\"\n", Path && strlen(Path) > (size_t)Limit ? "..." : "");
}

static bool xwork__recovery_mount(const xwork_agent *Agent, const char *Alias)
{
    const xwork_read_recovery *Options = &Agent->ReadRecovery;
    return (Options->GlobalAlias && !strcmp(Alias, Options->GlobalAlias)) ||
           (Options->ProjectAlias && !strcmp(Alias, Options->ProjectAlias));
}

static xwork_result xwork__read_fail(xwork_agent *Agent, xwork_tool_output *Output,
                                     const char *Reason, const char *Message, const char *Path,
                                     const char *Resolved, const xerror *Cause)
{
    xwork_buf Text = {0};
    xerror *Saved = Cause ? xrtErrorRef(Cause) : NULL;
    size_t i;
    bool Ok = xwork__buf_appendf(&Text, "read_failure: reason=%s\n%s\n", Reason, Message) &&
              xwork__read_locator(&Text, "path", Path);
    if (Ok && Resolved)
        Ok = xwork__read_locator(&Text, "resolved_path", Resolved);
    if (Ok && Saved)
        Ok = xwork__buf_appendf(&Text, "filesystem_error: kind=%s system_code=%d\n",
                                xwork__process_error_reason(xrtErrorKind(Saved)),
                                (int)xrtErrorSystemCode(Saved));
    bool LocatorError = strcmp(Reason,"invalid_encoding") && strcmp(Reason,"binary_data");
    if (Ok && LocatorError)
        Ok = xwork__buf_append_cstr(
            &Text, "Relative paths resolve under the workspace; mounted roots require their "
                   "explicit @alias/ prefix.\n"
                   "Do not repeat this unchanged read. Correct the locator using the reported "
                   "reason; if the file is missing or access is denied, report that cause.\n");
    /* A failed lookup in a project is not a request to search both
     * memory trees. Only explain the relevant mounted scope. */
    const char *Index = Agent ? Agent->ReadRecovery.Index : NULL;
    bool Bare = Path && Index && !strcmp(Path, Index);
    bool Legacy = Path && Agent && Agent->ReadRecovery.LegacyPath &&
                  strstr(Path, Agent->ReadRecovery.LegacyPath);
    for (i = 0u; Ok && LocatorError && Agent && Path && i < Agent->iPathMountCount; ++i)
    {
        const char *Alias = Agent->PathMounts[i].sAlias;
        if (!xwork__recovery_mount(Agent, Alias)) continue;
        size_t N=strlen(Alias);
        bool Scoped = Path[0]=='@' && !strncmp(Alias,Path+1,N) &&
                      (!Path[N+1] || Path[N+1]=='/' || Path[N+1]=='\\');
        if (Index && (Bare || Legacy || Scoped))
            Ok = xwork__buf_appendf(&Text,
                "Memory recovery: @%s/%s is the index for this scope. "
                "Use the supplied index and its exact topic links. Do not retry a missing index.\n",
                Alias, Index);
    }
    if (Ok)
        Ok = xworkToolOutputSet(Output, false, Text.pData);
    if (Saved)
    {
        /* A completed tool result reports the filesystem failure. Preserve
         * any newer error raised while building that result. */
        if (Ok && xrtGetError() == Saved)
            xrtClearError();
        xrtErrorFree(Saved);
    }
    xwork__buf_unit(&Text);
    return Ok ? XWORK_RESULT_OK : XWORK_RESULT_ERROR;
}

static const char *xwork__read_path_invalid(const char *Path)
{
    size_t i;
    if (!Path || !Path[0])
        return "path must be a non-empty string";
#if defined(_WIN32)
    for (i = 0u; Path[i]; ++i)
    {
        unsigned char c = (unsigned char)Path[i];
        if (c < 0x20u || c == '<' || c == '>' || c == '"' || c == '|' || c == '?' || c == '*')
            return "path contains a Windows-invalid character; remove newlines or tool/XML markup "
                   "and supply a literal file path";
    }
#else
    (void)i;
#endif
    return NULL;
}

static bool xwork__read_path_exists(xwork_agent *Agent, const char *Path)
{
    char *Resolved;
    xfileinfo Info;
    bool Exists;
    /* @results has its own root handle checks and is never rewritten. */
    if (!Path || !Path[0] || !strncmp(Path, "@results/", 9u) || xwork__read_path_invalid(Path))
        return false;
    Resolved = xwork__resolve_path(Agent, Path, NULL);
    Exists = Resolved && xrtPathStat(Resolved, true, &Info) &&
             (Info.Type == XFILE_TYPE_FILE || Info.Type == XFILE_TYPE_DIRECTORY);
    free(Resolved);
    return Exists;
}

/* Only repair common serialization mistakes when the exact original does not
 * exist and the corrected, policy-checked target exists. No fuzzy search,
 * traversal removal, unknown aliases, or substitution after an OS denial. */
char *xwork__read_recover_path(xwork_agent *Agent, const char *Path)
{
    const char *Begin = Path;
    const char *End = Path + strlen(Path);
    const char *Newline;
    char *Candidate;
    char *Match = NULL;
    size_t i;
    if (!strncmp(Path, "@results/", 9u) || xwork__read_path_exists(Agent, Path))
        return NULL;
    while (Begin < End && (*Begin == ' ' || *Begin == '\t' || *Begin == '\r' || *Begin == '\n'))
        ++Begin;
    while (End > Begin && (End[-1] == ' ' || End[-1] == '\t' || End[-1] == '\r' || End[-1] == '\n'))
        --End;
    Newline = memchr(Begin, '\n', (size_t)(End - Begin));
    if (Newline)
    {
        const char *Tail = Newline + 1u;
        while (Tail < End && (*Tail == ' ' || *Tail == '\t' || *Tail == '\r'))
            ++Tail;
        if (!strncmp(Tail, "</parameter", 11u) || !strncmp(Tail, "</function", 10u) ||
            !strncmp(Tail, "</tool_call", 11u))
            End = Newline;
    }
    while (End > Begin && (End[-1] == ' ' || End[-1] == '\t' || End[-1] == '\r'))
        --End;
    if (End - Begin >= 2 && (*Begin == '"' || *Begin == '\'' || *Begin == '`') && End[-1] == *Begin)
    {
        ++Begin;
        --End;
    }
    Candidate = (char *)malloc((size_t)(End - Begin) + 1u);
    if (!Candidate)
        return NULL;
    memcpy(Candidate, Begin, (size_t)(End - Begin));
    Candidate[End - Begin] = 0;
    if (strcmp(Candidate, Path) && xwork__read_path_exists(Agent, Candidate))
        return Candidate;
    /* A missing bare topic (or the obsolete host layout) can
     * be recovered from the explicit host memory mounts only when unique. */
    if (Candidate[0] != '@' && !xwork__read_path_invalid(Candidate) &&
        !xwork__read_path_exists(Agent, Candidate))
    {
        const char *Name = Candidate;
        char *Legacy = NULL;
        if (strchr(Candidate, '/') || strchr(Candidate, '\\') || strchr(Candidate, ':'))
        {
            char *Normal = xwork__strdup(Candidate);
            if (Normal)
            {
                for (i = 0u; Normal[i]; ++i)
                    if (Normal[i] == '\\')
                        Normal[i] = '/';
                if (Agent->ReadRecovery.LegacyPath && *Agent->ReadRecovery.LegacyPath)
                    Legacy = strstr(Normal, Agent->ReadRecovery.LegacyPath);
                if (Legacy)
                    Legacy = xwork__strdup(Legacy + strlen(Agent->ReadRecovery.LegacyPath));
                free(Normal);
            }
            Name = Legacy;
        }
        if (Name && Name[0] && !strchr(Name, '/') && !strchr(Name, '\\') && !strchr(Name, ':') &&
            strcmp(Name, ".") && strcmp(Name, ".."))
        {
            for (i = 0u; i < Agent->iPathMountCount; ++i)
            {
                const char *Alias = Agent->PathMounts[i].sAlias;
                xwork_buf Locator = {0};
                if (!xwork__recovery_mount(Agent, Alias))
                    continue;
                if (xwork__buf_appendf(&Locator, "@%s/%s", Alias, Name) &&
                    xwork__read_path_exists(Agent, Locator.pData))
                {
                    if (Match)
                    {
                        free(Match);
                        Match = NULL;
                        xwork__buf_unit(&Locator);
                        break;
                    }
                    Match = xwork__strdup(Locator.pData);
                }
                xwork__buf_unit(&Locator);
            }
        }
        free(Legacy);
    }
    free(Candidate);
    return Match;
}

static xwork_result xwork__tool_read(void *UserData, const xwork_tool_context *Context,
                                     const char *ArgumentsJson, xwork_tool_output *Output,
                                     xwork_error *Error)
{
    xwork_agent *Agent = (xwork_agent *)UserData;
    xvalue *Args = xwork__json_parse_object(ArgumentsJson);
    const char *Path;
    const char *RequestedPath;
    char *RecoveredPath = NULL;
    char *Resolved = NULL;
    unsigned char *Image = NULL;
    unsigned char Buffer[32];
    xwork_text_reader Reader = {0};
    const char *Encoding = xwork__json_text(Args, "encoding");
    int Step = 0;
    xfile File = NULL;
    xfileoptions Options;
    uint64_t Size = 0u, Position = 0u, StartLine, MaxLines, MaxBytes, Line = 1u;
    size_t Read = 0u, Lines = 0u;
    bool Valid, HasOffset, AtLineStart = true, AbsoluteLines = true;
    const char *Mime;
    xwork_buf Text = {0};
    xwork_result Result = XWORK_RESULT_ERROR;
    if (!Args)
        return xwork__tool_fail(Output, "invalid arguments: expected a JSON object");
    Path = xwork__json_text(Args, "path");
    RequestedPath = Path;
    {
        xstrview View = {0};
        const char *InvalidPath;
        if (Path && xrtValueGetString(xwork__json_get(Args, "path"), &View) &&
            View.Size != strlen(Path))
        {
            Result = xwork__read_fail(Agent, Output, "invalid_argument",
                                      "path must not contain an embedded NUL", Path, NULL, NULL);
            goto done;
        }
        if (Path && Path[0])
        {
            RecoveredPath = xwork__read_recover_path(Agent, Path);
            if (RecoveredPath)
                Path = RecoveredPath;
        }
        InvalidPath = xwork__read_path_invalid(Path);
        if (InvalidPath)
        {
            xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, InvalidPath);
            Result =
                xwork__read_fail(Agent, Output, "invalid_argument", InvalidPath, Path, NULL, NULL);
            goto done;
        }
        if (Path[0] == '@' && strncmp(Path, "@results/", 9u) != 0 &&
            !xwork__file_root_for_path(Agent, Path))
        {
            const char *Message =
                "unknown file mount alias; use a mounted @alias/ path with forward slashes";
            xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, Message);
            Result = xwork__read_fail(Agent, Output, "invalid_argument", Message, Path, NULL, NULL);
            goto done;
        }
    }
    bool Refresh = xwork__json_bool(Args, "refresh", false, &Valid);
    if (!Valid)
        goto invalid;
    StartLine = xwork__json_u64(Args, "start_line", 1u, &Valid);
    if (!Valid)
        goto invalid;
    if (!StartLine)
        StartLine = 1u;
    MaxLines = xwork__json_u64(Args, "max_lines", 400u, &Valid);
    if (!Valid)
        goto invalid;
    if (!MaxLines)
        MaxLines = 1u;
    if (MaxLines > 10000u)
        MaxLines = 10000u;
    MaxBytes = xwork__json_u64(Args, "max_bytes", 4096u, &Valid);
    if (!Valid)
        goto invalid;
    if (MaxBytes < 256u)
        MaxBytes = 256u;
    if (MaxBytes > 12288u)
        MaxBytes = 12288u;
    HasOffset = xwork__json_get(Args, "offset") != NULL;
    Position = xwork__json_u64(Args, "offset", 0u, &Valid);
    if (!Valid)
        goto invalid;
    if (RecoveredPath &&
        (!xwork__buf_append_cstr(&Text, "read_recovery: using the verified corrected path\n") ||
         !xwork__read_locator(&Text, "requested_path", RequestedPath) ||
         !xwork__read_locator(&Text, "effective_path", Path)))
        goto memory;
    if (strncmp(Path, "@results/", 9u) == 0)
        File = xwork__result_file_open(Agent, Path);
    else
    {
        Resolved = xwork__resolve_path(Agent, Path, Error);
        if (!Resolved)
        {
            const char *Reason = Error && Error->eCode == XWORK_ERROR_POLICY ? "permission_denied"
                                 : Error && Error->eCode == XWORK_ERROR_INVALID_ARGUMENT
                                     ? "invalid_argument"
                                     : "path_resolution_failed";
            Result = xwork__read_fail(Agent, Output, Reason,
                                      Error && Error->sMessage[0] ? Error->sMessage
                                                                  : "path resolution failed",
                                      Path, NULL, NULL);
            goto done;
        }
        if (xrtDirExists(Resolved))
        {
            if (!xwork__buf_appendf(&Text, "dir: %s — this path is a directory, NOT a file:\n",
                                    Path) ||
                !xwork__list_directory(Resolved, false, false, &Text) ||
                !xworkToolOutputSet(Output, true, Text.pData ? Text.pData : ""))
                goto memory;
            Result = XWORK_RESULT_OK;
            goto done;
        }
        xrtFileOptionsInit(&Options);
        Options.Flags = XFILE_READ;
        xrtClearError();
        File = xrtFileOpen(Resolved, &Options);
    }
    if (!File || !xrtFileSize(File, &Size))
    {
        const xerror *Cause = xrtGetError();
        xerrkind Kind = Cause ? xrtErrorKind(Cause) : XERR_NONE;
        const char *Message = Kind == XERR_NOT_FOUND    ? "file not found"
                              : Kind == XERR_PERMISSION ? "file access denied"
                              : Kind == XERR_ARGUMENT   ? "invalid filesystem path"
                                                        : "cannot open or inspect file";
        Result = xwork__read_fail(Agent, Output, xwork__process_error_reason(Kind), Message, Path,
                                  Resolved, Cause);
        goto done;
    }
    if (Position > Size)
        Position = Size;
    if (!xrtReadAt(File, 0u, Buffer, Size < 32u ? (size_t)Size : 32u, &Read))
        goto io;
    Mime = xwork__image_mime(Buffer, Read);
    if (Mime && !HasOffset && StartLine == 1u)
    {
        if (Size > 64u * 1024u * 1024u)
        {
            Result = xwork__tool_fail(Output, "image is larger than the 64 MiB read limit");
            goto done;
        }
        Image = (unsigned char *)malloc((size_t)Size);
        if (!Image)
            goto memory;
        if (!xrtReadAtFull(File, 0u, Image, (size_t)Size, &Read) || Read != Size)
            goto io;
        if (!xwork__buf_appendf(&Text,
                                "image: %s\nsize: %llu bytes\nmime: %s", Path,
                                (unsigned long long)Size, Mime) ||
            !xworkToolOutputSet(Output, true, Text.pData) ||
            !xworkToolOutputSetImage(Output, Image, (size_t)Size, Mime))
            goto memory;
        Result = XWORK_RESULT_OK;
        goto done;
    }
    /* Whole source files often fit with their line numbers in the inline
     * tool budget. Keep targeted reads, artifacts and huge logs compact. */
    if (!xwork__json_get(Args, "max_bytes") && !xwork__json_get(Args, "max_lines") &&
        (StartLine == 1u || HasOffset) && strncmp(Path, "@results/", 9u) &&
        Size <= 256u * 1024u)
        MaxBytes = Size <= 12288u ? 12288u : 8192u;
    if (Context && Context->iInlineBytes >= 512u && MaxBytes > Context->iInlineBytes)
        MaxBytes = Context->iInlineBytes;
    Reader.File = File;
    Reader.Size = Size;
    if (!xwork__text_fill(&Reader)) goto io;
    if (!xwork__reader_codec(&Reader, Agent, Encoding, !strncmp(Path, "@results/process/", 17u)))
    {
        Result = xwork__tool_fail(Output, "unsupported encoding or BOM mismatch; use auto, utf-8, "
            "utf-16le/be, utf-32le/be, gbk, or on Windows oem or ansi");
        goto done;
    }
    Reader.At = Reader.Codec.Bom;
    Reader.Position = Reader.At;
    bool InitialAscii=Reader.Ascii;
    if (Reader.Codec.Source)
    {
        if (!xwork__buf_appendf(&Text,"encoding: %s (%s; offsets in original bytes)\n",
                                 Reader.Codec.Name,Reader.Codec.Source)) goto memory;
        if (Reader.Codec.Page && !xwork__buf_appendf(&Text,"code_page=%u\n",Reader.Codec.Page))
            goto memory;
    }
    if (!Reader.Codec.Bom && (!Encoding || !strcmp(Encoding,"auto")) &&
        !xwork__wide_candidate(&Text,Reader.Data,Reader.Count)) goto memory;
    /* Count real lines for nearby offsets. Distant cursors are byte-labeled
     * so paging through a long log does not rescan it from the beginning. */
    if (HasOffset && Position > 1024u * 1024u)
    {
        AbsoluteLines = false;
        uint64_t Effective = Position;
        if (Position < Size && !Reader.Codec.Page)
        {
            size_t Unit = xrtEncodingUnitSize(Reader.Codec.Unicode);
            Effective -= Effective % Unit;
            if (Unit <= 2u)
            {
                uint64_t Begin = Effective - (Unit==1u ? 3u : 2u);
                size_t Span = (size_t)(Effective-Begin);
                if (!xrtReadAt(File, Begin, Buffer, 8u, &Read)) goto io;
                for (size_t Back=Unit; Back<=Span; Back+=Unit)
                {
                    uint32 Scalar;
                    if (Read>Span && xwork__text_scalar(&Reader.Codec,Buffer+Span-Back,
                            Read-Span+Back,&Scalar)>Back)
                    {
                        Effective-=Back;
                        break;
                    }
                }
            }
        }
        xwork__text_seek(&Reader,Effective);
    }
    else
    {
        while (Reader.Position < Size && (HasOffset ? Reader.Position < Position : Line < StartLine))
        {
            uint32 Scalar;
            uint64_t Before = Reader.Position;
            if (xwork__is_cancelled(Agent)) goto cancelled;
            Step = xwork__text_next(&Reader,&Scalar);
            if (Step<=0) goto decode;
            if (HasOffset && Reader.Position > Position)
            {
                xwork__text_seek(&Reader,Before);
                break;
            }
            AtLineStart = Scalar=='\n';
            if (AtLineStart) ++Line;
        }
    }
    if (HasOffset && Reader.Position!=Position && Position>=Reader.Codec.Bom &&
        !xwork__buf_appendf(&Text,"read_cursor: requested_offset=%llu effective_offset=%llu (%s boundary)\n",
            (unsigned long long)Position,(unsigned long long)Reader.Position,
            Reader.Codec.Unicode==XENCODING_UTF8?"UTF-8":Reader.Codec.Name)) goto memory;
    if (!xwork__buf_appendf(&Text, "file: %s (%llu bytes)\n", Path, (unsigned long long)Size))
        goto memory;
    if (Text.iLen + 256u > MaxBytes) MaxBytes = Text.iLen + 256u;
    if (MaxBytes > 12288u)
    {
        Result = xwork__tool_fail(Output, "file locator exceeds the read page limit");
        goto done;
    }
    Position=Reader.Position;
    size_t BodyStart = Text.iLen;
    uint64_t FirstLine = Line;
    uint64_t FirstByte = Position;
    while (Position < Size && Lines < MaxLines)
    {
        uint32 Scalar;
        char Encoded[4];
        if (xwork__is_cancelled(Agent)) goto cancelled;
        if (AtLineStart && Text.iLen + 224u >= MaxBytes) break;
        Step=xwork__text_next(&Reader,&Scalar);
        if (Step<=0) goto decode;
        size_t Bytes=xrtUtf8Encode(Scalar,Encoded);
        if (!Bytes) goto decode;
        if (Text.iLen+Bytes+192u>=MaxBytes) break;
        if (AtLineStart && !xwork__buf_appendf(&Text,AbsoluteLines?"%llu: ":"@%llu: ",
                    (unsigned long long)(AbsoluteLines?Line:Position))) goto memory;
        if (!xwork__buf_append(&Text,Encoded,Bytes)) goto memory;
        Position=Reader.Position;
        AtLineStart=Scalar=='\n';
        if (AtLineStart) { ++Line; ++Lines; }
    }
    size_t BodyBytes = Text.iLen - BodyStart;
    bool Full = !HasOffset && StartLine == 1u && Position == Size;
    bool Range = !HasOffset && Lines == MaxLines && Position < Size;
    if (Resolved && BodyBytes && (Full || Range))
    {
        char Version[65];
        if (!xwork__source_digest(Text.pData + BodyStart, BodyBytes, Version) ||
            !xwork__buf_appendf(&Text, "\npage_version=%.16s", Version))
            goto memory;
    }
    if (InitialAscii && Reader.Codec.Page &&
        !xwork__buf_appendf(&Text,"\nencoding: %s (fallback code_page=%u after ASCII prefix)\n",
                            Reader.Codec.Name,Reader.Codec.Page)) goto memory;
    if (Position < Size)
    {
        if (!xwork__buf_appendf(
                &Text,
                "\nUse read on this same file for the next page.\n[truncated: more content remains; continue with offset=%llu, max_bytes=%llu%s%s]\n",
                (unsigned long long)Position, (unsigned long long)MaxBytes,
                Reader.Codec.Unicode==XENCODING_UTF8?"":", encoding=",
                Reader.Codec.Unicode==XENCODING_UTF8?"":Reader.Codec.Name))
            goto memory;
    }
    else if (!AbsoluteLines)
    {
        if (!xwork__buf_append_cstr(&Text, "\n[complete: end of file; eof=true]\n"))
            goto memory;
    }
    else if (!xwork__buf_appendf(&Text, "\n[complete: end of file at line %llu; eof=true]\n",
                                 (unsigned long long)(Line - (AtLineStart && Line > 1u ? 1u : 0u))))
        goto memory;
    if (!xworkToolOutputSet(Output, true, Text.pData))
        goto memory;
    if (Resolved && BodyBytes && (Full || Range) && Context && Context->bDurableCall)
    {
        /* Compare decoded, numbered content. Display headers, including
         * encoding detection and path corrections, are outside this span. */
        xwork_buf Key = {0};
        const char *Scope = Agent->sExecutionScope ? Agent->sExecutionScope : "";
        bool Ok = xwork__buf_appendf(&Key, "read-1:%zu:%s:%zu:%s:%s:%llu:%llu:%llu",
            strlen(Scope), Scope, strlen(Resolved), Resolved, Reader.Codec.Name,
            (unsigned long long)FirstByte, (unsigned long long)FirstLine,
            (unsigned long long)(Full ? 0u : MaxLines)) &&
            xwork__source_digest(Key.pData, Key.iLen, Output->tSource.sSourceId);
        xwork__buf_unit(&Key);
        if (!Ok)
            goto memory;
        Output->tSource.uBodyStart = BodyStart;
        Output->tSource.uBodyBytes = BodyBytes;
        Output->bRefreshSource = Refresh;
        Output->bFullSource = Full;
    }
    xwork__codec_cache(&Reader,true);
    Result = XWORK_RESULT_OK;
    goto done;
decode:
    if (Step==-1) goto io;
    Result=xwork__read_fail(Agent,Output,Step==-3?"binary_data":"invalid_encoding",
        Step==-3?"NUL in decoded content; use a binary viewer or specify the file encoding":
        "Invalid text for the selected encoding. Specify encoding=utf-8, utf-16le, utf-16be, "
        "utf-32le, utf-32be or gbk; Windows also supports oem and ansi.", Path,Resolved,NULL);
    goto done;
invalid:
    Result = xwork__tool_fail(
        Output,
        "read needs path, start_line/max_lines, max_bytes (256-12288), or an exclusive byte offset");
    goto done;
cancelled:
    (void)Context;
    xwork__set_error(Error, XWORK_ERROR_CANCELLED, "file read was cancelled");
    Result = XWORK_RESULT_CANCELLED;
    goto done;
io:
    xwork__set_error(Error, XWORK_ERROR_IO, "file read was incomplete");
    goto done;
memory:
    xwork__set_error(Error, XWORK_ERROR_OUT_OF_MEMORY, "cannot construct file page");
done:
    if (File)
        (void)xrtClose(File);
    free(Resolved);
    free(RecoveredPath);
    free(Image);
    xwork__buf_unit(&Text);
    xrtValueRelease(Args);
    return Result;
}

static bool xwork__write_bytes(const char *sPath, const char *sContent, bool bAppend)
{
    size_t iLen = strlen(sContent);
    if (iLen == 0u)
    {
        FILE *pFile = fopen(sPath, bAppend ? "ab" : "wb");
        if (!pFile)
            return false;
        fclose(pFile);
        return true;
    }
    return bAppend ? xrtFileAppend(sPath, (xbytesview){(const uint8 *)sContent, iLen})
                   : xrtFileWriteAtomic(sPath, (xbytesview){(const uint8 *)sContent, iLen});
}

static bool xwork__write_atomic_bytes(const char *sPath, const char *sContent, size_t iLen)
{
    if (!sPath || (!sContent && iLen))
        return false;
    return xrtFileWriteAtomic(sPath, (xbytesview){(const uint8 *)sContent, iLen});
}

/* ------------------------------------------------------------------ */
/* Work on decoded UTF-8, write only after a strict byte round trip. Decisions
 * made for a read preview never grant permission to reinterpret a file. */
typedef struct {
    xwork_text_codec Codec;
    xfileinfo Before;
    char *Decoded;
    size_t Size;
    bool Exists;
} xwork_text_document;

static unsigned char *xwork__encode_text(const xwork_text_codec *C,const char *P,size_t N,
                                          size_t *Length)
{
    if (!C->Page)
        return xrtTranscode((xbytesview){(const uint8 *)P,N},XENCODING_UTF8,C->Unicode,
                             XUTF_STRICT,C->Bom!=0,Length);
    if (N>(SIZE_MAX-1u)/2u) return NULL;
    unsigned char *Out=xrtMalloc(2u*N+1u);
    if (!Out) return NULL;
    size_t Pos=0;
    while (N) {
        uint32 Scalar,Check;
        size_t Used,Bytes=0;
        if (xrtUtf8Decode(xrtStrViewN(P,N),&Scalar,&Used)!=XUTF_OK) goto failed;
        if (C->Page==936) Bytes=xcp936Encode(Scalar,Out+Pos,2);
#ifdef _WIN32
        else {
            uint16 Units[2];
            BOOL Default=FALSE;
            int Count=(int)xrtUtf16Encode(Scalar,Units);
            if (!Count) goto failed;
            int W=WideCharToMultiByte(C->Page,WC_NO_BEST_FIT_CHARS,(wchar_t *)Units,
                                      Count,(char *)Out+Pos,2,NULL,&Default);
            if (W<=0 || Default) goto failed;
            Bytes=(size_t)W;
        }
#endif
        if (!Bytes || xwork__text_scalar(C,Out+Pos,Bytes,&Check)!=Bytes || Check!=Scalar)
            goto failed;
        P+=Used;
        N-=Used;
        Pos+=Bytes;
    }
    Out[Pos]=0;
    *Length=Pos;
    return Out;
failed:
    xrtFree(Out);
    return NULL;
}

static const char *xwork__document_open(xwork_text_document *D,const char *Path,
                                         xvalue *Args,bool MustExist)
{
    const char *Name=xwork__json_text(Args,"encoding");
    bool Explicit=Name && strcmp(Name,"auto");
    if ((xwork__json_get(Args,"encoding") && !Name) || !xwork__codec_name(Name,&D->Codec))
        return "unsupported encoding; use utf-8, gbk, utf-16le/be or utf-32le/be";
    D->Exists=xrtPathStat(Path,true,&D->Before);
    if (!D->Exists && (MustExist || xrtErrorKind(xrtGetError())!=XERR_NOT_FOUND))
        return "failed to inspect original file; file unchanged";
    size_t N=0;
    unsigned char *Raw=D->Exists?xrtFileReadAll(Path,&N):NULL;
    if (D->Exists && (!Raw || D->Before.Size!=N)) {
        if (Raw) xrtFree(Raw);
        return "failed to read stable original file; file unchanged";
    }
    xwork_text_codec *C=&D->Codec;
    const char *Issue="invalid or binary input; verify encoding with read; file unchanged";
    size_t Bom=0;
    xencoding E=xrtEncodingBom((xbytesview){Raw,N},&Bom);
    if (Explicit && Bom && C->Unicode!=E) {
        Issue="encoding conflicts with original BOM; file unchanged";
        goto done;
    }
    if (!Explicit) {
        if (Bom) {
            if (!xwork__codec_probe(C,NULL,Raw,Bom,false,false)) goto done;
        } else {
            if (N && (memchr(Raw,0,N) || !xrtUtf8Valid(xrtStrViewN((const char *)Raw,N),NULL))) {
                Issue="not unambiguous UTF-8; use read and specify the verified encoding (gbk, utf-16le/be or utf-32le/be); file unchanged";
                goto done;
            }
            xwork__codec_name("utf-8",C);
        }
    }
    C->Bom=Bom;
    if (!N) {
        if (!D->Exists && !C->Page && C->Unicode!=XENCODING_UTF8) C->Bom=1;
        D->Decoded=xrtMalloc(1);
        if (D->Decoded) D->Decoded[0]=0;
    } else if (!C->Page) {
        if (C->Unicode==XENCODING_UTF8 && !Bom) {
            D->Decoded=(char *)Raw;
            Raw=NULL;
            D->Size=N;
            if (!xrtUtf8Valid(xrtStrViewN(D->Decoded,N),NULL)) goto done;
        } else {
            D->Decoded=(char *)xrtTranscode((xbytesview){Raw+Bom,N-Bom},C->Unicode,
                                             XENCODING_UTF8,XUTF_STRICT,false,&D->Size);
        }
    } else {
        if (N>(SIZE_MAX-1u)/4u) goto done;
        D->Decoded=xrtMalloc(N*4u+1u);
        if (!D->Decoded) goto done;
        for (size_t i=0;i<N;) {
            uint32 Scalar;
            size_t Step=xwork__text_scalar(C,Raw+i,N-i,&Scalar);
            if (!Step || !Scalar) goto done;
            size_t Bytes=xrtUtf8Encode(Scalar,D->Decoded+D->Size);
            if (!Bytes) goto done;
            D->Size+=Bytes;
            i+=Step;
        }
        D->Decoded[D->Size]=0;
    }
    if (!D->Decoded || memchr(D->Decoded,0,D->Size)) goto done;
    if (Raw && N) {
        size_t Size=0;
        unsigned char *Check=xwork__encode_text(C,D->Decoded,D->Size,&Size);
        bool Exact=Check && Size==N && !memcmp(Check,Raw,N);
        if (Check) xrtFree(Check);
        if (!Exact) {
            Issue="original bytes cannot round-trip in this encoding; file unchanged";
            goto done;
        }
    }
    Issue=NULL;
done:
    if (Raw) xrtFree(Raw);
    return Issue;
}

static const char *xwork__document_store(const xwork_text_document *D,const char *Path,
                                         const char *Utf8,size_t *Bytes)
{
    unsigned char *Owned=NULL;
    const char *Data=Utf8;
    *Bytes=strlen(Utf8);
    if (D->Codec.Unicode!=XENCODING_UTF8 || D->Codec.Bom) {
        Owned=xwork__encode_text(&D->Codec,Utf8,*Bytes,Bytes);
        if (!Owned)
            return "cannot encode replacement without loss in original encoding; file unchanged";
        Data=(const char *)Owned;
    }
    xfileinfo Now;
    bool Exists=xrtPathStat(Path,true,&Now);
    const xfileinfo *B=&D->Before;
    const char *Issue=NULL;
    if (Exists!=D->Exists || (Exists && (Now.Identity!=B->Identity || Now.Device!=B->Device ||
        Now.Size!=B->Size || Now.Modified!=B->Modified || Now.Changed!=B->Changed)))
        Issue="file changed while editing; read the current file before retrying";
    else if (!xwork__write_atomic_bytes(Path,Data,*Bytes)) Issue="failed to write file";
    if (Owned) xrtFree(Owned);
    return Issue;
}

/* CRLF is one separator. Only normalize decoded text, never raw mode. */
static char *xwork__normalize_to_lf(const char *sData, size_t iSize, size_t *piOut)
{
    char *sOut = (char *)malloc(iSize + 1u);
    size_t i;
    size_t n = 0u;
    if (!sOut)
        return NULL;
    for (i = 0u; i < iSize; ++i)
    {
        if (sData[i] == '\r')
        {
            if (i + 1u < iSize && sData[i + 1u] == '\n')
                ++i;
            sOut[n++] = '\n';
        }
        else
            sOut[n++] = sData[i];
    }
    sOut[n] = '\0';
    if (piOut)
        *piOut = n;
    return sOut;
}

/* Count only the original file. Neither edits nor an appended block get a vote. */
typedef struct xwork_eol_counts {
    size_t CrLf, Lf, Cr;
} xwork_eol_counts;

static xwork_eol_counts xwork__eol_counts(const char *Text, size_t Size)
{
    xwork_eol_counts Counts = {0};
    for (size_t i = 0; i < Size; ++i)
    {
        if (Text[i] == '\r' && i + 1u < Size && Text[i + 1u] == '\n')
        {
            ++Counts.CrLf;
            ++i;
        }
        else if (Text[i] == '\r')
            ++Counts.Cr;
        else if (Text[i] == '\n')
            ++Counts.Lf;
    }
    return Counts;
}

static const char *xwork__storage_eol(xwork_eol_policy Policy, xwork_eol_counts Original)
{
    if (Policy == XWORK_EOL_FORCE_CRLF)
        return "\r\n";
    if (Policy == XWORK_EOL_FORCE_LF)
        return "\n";
    if (Policy == XWORK_EOL_AUTO)
        return Original.CrLf > Original.Lf + Original.Cr ? "\r\n" : "\n";
    if (Policy == XWORK_EOL_FOLLOW_FILE)
    {
        if (Original.CrLf > Original.Lf && Original.CrLf > Original.Cr)
            return "\r\n";
        if (Original.Lf > Original.CrLf && Original.Lf > Original.Cr)
            return "\n";
        if (Original.Cr > Original.CrLf && Original.Cr > Original.Lf)
            return "\r";
    }
#if defined(_WIN32)
    return "\r\n";
#else
    return "\n";
#endif
}

/* Render the old prefix (when an append needs conversion) and new text
 * independently. A final CR and a leading LF in separate blocks are two lines. */
static char *xwork__render_text(const char *Prefix, size_t PrefixSize, const char *Text,
                                size_t Size, const char *Eol, size_t *Written)
{
    const char *Parts[2] = {Prefix, Text};
    size_t Sizes[2] = {PrefixSize, Size};
    size_t Bytes = 0, n = 0;
    for (size_t k = 0; k < 2; ++k)
    {
        xwork_eol_counts Counts = xwork__eol_counts(Parts[k], Sizes[k]);
        size_t Len = Sizes[k] - Counts.CrLf;
        if (Len >= SIZE_MAX - Bytes)
            return NULL;
        Bytes += Len;
        if (Eol[1])
        {
            size_t Extra = Counts.CrLf + Counts.Cr + Counts.Lf;
            if (Extra >= SIZE_MAX - Bytes)
                return NULL;
            Bytes += Extra;
        }
    }
    char *Out = (char *)malloc(Bytes + 1u);
    if (!Out)
        return NULL;
    for (size_t k = 0; k < 2; ++k)
    {
        const char *Part = Parts[k];
        for (size_t i = 0; i < Sizes[k]; ++i)
        {
            if (Part[i] == '\r' || Part[i] == '\n')
            {
                if (Part[i] == '\r' && i + 1u < Sizes[k] && Part[i + 1u] == '\n')
                    ++i;
                Out[n++] = Eol[0];
                if (Eol[1])
                    Out[n++] = Eol[1];
            }
            else
                Out[n++] = Part[i];
        }
    }
    Out[n] = '\0';
    if (Written)
        *Written = n;
    return Out;
}

/* Find occurrences of a needle (memmem-free, Windows portable). */
static const char *xwork__find_bytes(const char *sHay, size_t iHay, const char *sNeedle,
                                     size_t iNeedle, size_t iFrom)
{
    if (iNeedle == 0u || iHay < iNeedle)
        return NULL;
    for (; iFrom + iNeedle <= iHay; ++iFrom)
    {
        if (sHay[iFrom] == sNeedle[0] && memcmp(sHay + iFrom, sNeedle, iNeedle) == 0)
        {
            return sHay + iFrom;
        }
    }
    return NULL;
}

static xwork_result xwork__tool_write(void *pUserData, const xwork_tool_context *pContext,
                                      const char *sArgumentsJson, xwork_tool_output *pOutput,
                                      xwork_error *pError)
{
    xwork_agent *pAgent = (xwork_agent *)pUserData;
    xvalue *tArgs = xwork__json_parse_object(sArgumentsJson);
    const char *sPath;
    const char *sContent;
    const char *sMode;
    char *sResolved = NULL;
    char *sStored = NULL;
    xwork_text_document Document = {0};
    bool bAppend = false;
    bool bCreate = false;
    bool bCreatedDirs = false;
    size_t iStoredLen = 0u;
    xwork_buf tOutput = {0};
    xwork_result eResult = XWORK_RESULT_ERROR;
    (void)pContext;
    if (!tArgs)
        return xwork__tool_fail(pOutput, "invalid arguments: expected a JSON object");
    sPath = xwork__json_text(tArgs, "path");
    sContent = xwork__json_text(tArgs, "content");
    sMode = xwork__json_text(tArgs, "mode");
    if (!sMode || !sMode[0])
        sMode = "overwrite";
    if (!sPath || !sPath[0] || !sContent)
    {
        eResult = xwork__tool_fail(pOutput, "path and content are required");
        goto cleanup;
    }
    if (strcmp(sMode, "append") == 0)
        bAppend = true;
    else if (strcmp(sMode, "create") == 0)
        bCreate = true;
    else if (strcmp(sMode, "overwrite") != 0)
    {
        eResult = xwork__tool_fail(pOutput, "mode must be overwrite, append, or create");
        goto cleanup;
    }
    if (!strncmp(sPath, "@results", 8u) && (sPath[8] == '/' || !sPath[8]))
    {
        eResult = xwork__tool_fail(pOutput, "result paths are read-only");
        goto cleanup;
    }
    sResolved = xwork__resolve_path(pAgent, sPath, pError);
    if (!sResolved)
    {
        eResult = xwork__tool_fail(pOutput, pError && pError->sMessage[0] ? pError->sMessage
                                                                          : "path denied");
        goto cleanup;
    }
    if (bCreate && xrtPathExists((str)sResolved))
    {
        eResult = xwork__tool_fail(pOutput, "create conflict: target already exists");
        goto cleanup;
    }
    /* Parents are always created; the success message reports it so the
     * model notices when it invented structure. */
    bCreatedDirs = !xwork__parent_exists(sResolved);
    if (!xwork__ensure_parent(sResolved))
    {
        eResult = xwork__tool_fail(pOutput, "failed to create parent directories");
        goto cleanup;
    }
    if (pAgent->eEolPolicy == XWORK_EOL_PRESERVE)
    {
        sStored = xwork__strdup(sContent);
        if (!sStored)
            goto oom;
        iStoredLen = strlen(sStored);
    }
    else
    {
        const char *Issue=xwork__document_open(&Document,sResolved,tArgs,false);
        if (Issue || (bCreate && Document.Exists))
        {
            eResult=xwork__tool_fail(pOutput,Issue ? Issue : "create conflict: target already exists");
            goto cleanup;
        }
        xwork_eol_counts Counts=xwork__eol_counts(Document.Decoded,Document.Size);
        const char *Eol=xwork__storage_eol(pAgent->eEolPolicy,Counts);
        if (!bAppend && Document.Codec.Bom && !strncmp(sContent,"\xef\xbb\xbf",3))
            sContent+=3;
        sStored=xwork__render_text(Document.Decoded,bAppend ? Document.Size : 0,
                                    sContent,strlen(sContent),Eol,&iStoredLen);
        if (!sStored) goto oom;
        Issue=xwork__document_store(&Document,sResolved,sStored,&iStoredLen);
        if (Issue)
        {
            eResult=xwork__tool_fail(pOutput,Issue);
            goto cleanup;
        }
    }
    if (pAgent->eEolPolicy==XWORK_EOL_PRESERVE && !xwork__write_bytes(sResolved,sStored,bAppend))
    {
        eResult=xwork__tool_fail(pOutput,"failed to write file");
        goto cleanup;
    }
    if (!xwork__buf_appendf(&tOutput, "wrote %zu bytes to %s (mode=%s)%s", iStoredLen, sPath, sMode,
                            bCreatedDirs ? " (created parent directories)" : "") ||
        !xworkToolOutputSet(pOutput, true, tOutput.pData))
        goto oom;
    eResult = XWORK_RESULT_OK;
    goto cleanup;
oom:
    xwork__set_error(pError, XWORK_ERROR_OUT_OF_MEMORY, "failed to build write output");
cleanup:
    if (tArgs)
        xrtValueRelease(tArgs);
    free(sResolved);
    if (Document.Decoded) xrtFree(Document.Decoded);
    free(sStored);
    xwork__buf_unit(&tOutput);
    return eResult;
}

/* pi-style batch edit: every old_text is matched against the original
 * file (not against earlier edits' output); one atomic write applies the
 * whole batch. 0 or ambiguous matches return candidate context lines for
 * self-correction instead of a bare error. */
#define XWORK_EDIT_MAX_EDITS 64u

typedef struct xwork_edit_span
{
    size_t iStart;
    size_t iLen;
    size_t iNew;
    size_t iNewLen;
} xwork_edit_span;

static int xwork__span_cmp(const void *pA, const void *pB)
{
    const xwork_edit_span *pSA = (const xwork_edit_span *)pA;
    const xwork_edit_span *pSB = (const xwork_edit_span *)pB;
    if (pSA->iStart < pSB->iStart)
        return -1;
    if (pSA->iStart > pSB->iStart)
        return 1;
    return 0;
}

/* Diagnostics only: fixed memory, three bounded windows, no fuzzy writes. */
typedef struct xwork_edit_candidate
{
    size_t iOffset, iLine, iAnchorLine, iAnchorSize;
    unsigned int uScore;
} xwork_edit_candidate;

static size_t xwork__edit_line_key(char *sKey, const char *sLine, size_t iLen)
{
    size_t i, n = 0u;
    /* Limit both scan and comparisons, including adversarially long lines. */
    for (i = 0u; i < iLen && i < 1024u && n < 256u; ++i)
    {
        if (sLine[i] != ' ' && sLine[i] != '\t' && sLine[i] != '\r')
            sKey[n++] = sLine[i];
    }
    return n;
}

static bool xwork__edit_candidate_context(xwork_buf *pOut, const char *sLf, size_t iLen,
                                          size_t iTargetLine)
{
    size_t i = 0u, iStart = 0u, iLine = 1u;
    size_t iFirst = iTargetLine > 2u ? iTargetLine - 2u : 1u;
    for (; i <= iLen && iLine <= iTargetLine + 2u; ++i)
    {
        size_t n, k, iTrailing = 0u;
        if (i != iLen && sLf[i] != '\n')
            continue;
        n = i - iStart;
        if (iLine >= iFirst)
        {
            size_t iShow = n < 240u ? n : 240u;
            while (iShow && iShow < n && ((unsigned char)sLf[iStart + iShow] & 0xC0u) == 0x80u)
                --iShow;
            if (!xwork__buf_appendf(pOut, "%6zu | ", iLine))
                return false;
            for (k = 0u; k < iShow; ++k)
            {
                if (sLf[iStart + k] == '\t')
                {
                    if (!xwork__buf_append_cstr(pOut, "\\t"))
                        return false;
                }
                else if (!xwork__buf_append_char(pOut, sLf[iStart + k]))
                    return false;
            }
            if (n > iShow && !xwork__buf_append_cstr(pOut, " [line truncated]"))
                return false;
            for (k = n; k > 0u && sLf[iStart + k - 1u] == ' '; --k)
                ++iTrailing;
            if (iTrailing && !xwork__buf_appendf(pOut, " [trailing spaces: %zu]", iTrailing))
                return false;
            if (!xwork__buf_append_char(pOut, '\n'))
                return false;
        }
        ++iLine;
        iStart = i + 1u;
    }
    return true;
}

static bool xwork__append_edit_candidates(xwork_buf *pOut, const char *sLf, size_t iLen,
                                          const char *sOld, bool bExact)
{
    xwork_edit_candidate tBest[3] = {{0}};
    char sAnchors[3][256] = {{0}}, sKey[256];
    size_t iAnchorSizes[3] = {0}, iAnchorLines[3] = {0};
    size_t iOld = strlen(sOld), i, j, k, iStart = 0u, iLine = 1u, iHits = 0u;
    if (!xwork__buf_append_cstr(
            pOut, "candidates (context only; no changes applied; tabs shown as \\t):\n"))
        return false;
    if (bExact)
    {
        const char *pMatch;
        size_t iFrom = 0u, iCounted = 0u;
        while (iHits < 3u && (pMatch = xwork__find_bytes(sLf, iLen, sOld, iOld, iFrom)) != NULL)
        {
            size_t iOffset = (size_t)(pMatch - sLf);
            for (; iCounted < iOffset; ++iCounted)
                if (sLf[iCounted] == '\n')
                    ++iLine;
            tBest[iHits].iLine = iLine;
            tBest[iHits++].iOffset = iOffset;
            iFrom = iOffset + iOld;
        }
    }
    else
    {
        /* Long, nonblank anchors avoid suggesting generic braces/file headers.
         * Only the first 64 KiB of old_text participates in diagnostic scoring. */
        for (i = 0u; i <= iOld && i <= 65536u; ++i)
        {
            size_t n;
            if (i != iOld && sOld[i] != '\n')
                continue;
            n = xwork__edit_line_key(sKey, sOld + iStart, i - iStart);
            if (n >= 4u)
                for (j = 0u; j < 3u; ++j)
                    if (n > iAnchorSizes[j])
                    {
                        for (k = 2u; k > j; --k)
                        {
                            memcpy(sAnchors[k], sAnchors[k - 1u], 256u);
                            iAnchorSizes[k] = iAnchorSizes[k - 1u];
                            iAnchorLines[k] = iAnchorLines[k - 1u];
                        }
                        memcpy(sAnchors[j], sKey, n);
                        iAnchorSizes[j] = n;
                        iAnchorLines[j] = iLine;
                        break;
                    }
            iStart = i + 1u;
            ++iLine;
        }
        iStart = 0u;
        iLine = 1u;
        for (i = 0u; i <= iLen; ++i)
        {
            size_t n;
            xwork_edit_candidate t = {0};
            if (i != iLen && sLf[i] != '\n')
                continue;
            n = xwork__edit_line_key(sKey, sLf + iStart, i - iStart);
            for (j = 0u; n && j < 3u && iAnchorSizes[j]; ++j)
            {
                size_t a = iAnchorSizes[j], iPrefix = 0u, iSuffix = 0u, iMax = n > a ? n : a;
                unsigned int uScore;
                while (iPrefix < n && iPrefix < a && sKey[iPrefix] == sAnchors[j][iPrefix])
                    ++iPrefix;
                while (iSuffix + iPrefix < n && iSuffix + iPrefix < a &&
                       sKey[n - iSuffix - 1u] == sAnchors[j][a - iSuffix - 1u])
                    ++iSuffix;
                uScore = (unsigned int)((iPrefix + iSuffix) * 1000u / iMax);
                if (uScore >= 600u && (iPrefix + iSuffix) >= 4u &&
                    (uScore > t.uScore || (uScore == t.uScore && a > t.iAnchorSize)))
                {
                    t.iOffset = iStart;
                    t.iLine = iLine;
                    t.uScore = uScore;
                    t.iAnchorLine = iAnchorLines[j];
                    t.iAnchorSize = a;
                }
            }
            if (t.uScore)
                for (j = 0u; j < 3u; ++j)
                {
                    if (t.uScore > tBest[j].uScore ||
                        (t.uScore == tBest[j].uScore && t.iAnchorSize > tBest[j].iAnchorSize))
                    {
                        for (k = 2u; k > j; --k)
                            tBest[k] = tBest[k - 1u];
                        tBest[j] = t;
                        break;
                    }
                }
            iStart = i + 1u;
            ++iLine;
        }
        for (iHits = 0u; iHits < 3u && tBest[iHits].uScore; ++iHits)
        {
        }
    }
    if (!iHits)
        return xwork__buf_append_cstr(pOut, "(no sufficiently similar anchor found; read the "
                                            "target region and copy exact old_text)\n");
    for (j = 0u; j < iHits; ++j)
    {
        if (!xwork__buf_appendf(pOut, "--- %s at line %zu",
                                bExact ? "exact match" : "similar anchor", tBest[j].iLine))
            return false;
        if (!bExact && !xwork__buf_appendf(pOut, " (old_text line %zu; similarity %u/1000)",
                                           tBest[j].iAnchorLine, tBest[j].uScore))
            return false;
        if (!bExact && tBest[j].uScore == 1000u)
        {
            size_t Indent = 0u, At = tBest[j].iOffset;
            while (At + Indent < iLen && (sLf[At+Indent] == ' ' || sLf[At+Indent] == '\t'))
                ++Indent;
            if (!xwork__buf_appendf(pOut, " (actual indent: %zu bytes; check tabs and spaces)", Indent))
                return false;
        }
        if (!xwork__buf_append_cstr(pOut, " ---\n") ||
            !xwork__edit_candidate_context(pOut, sLf, iLen, tBest[j].iLine))
            return false;
    }
    return xwork__buf_append_cstr(pOut, "Copy exact text, including indentation and punctuation; "
                                        "add unique context for multiple matches.\n");
}

static xwork_result xwork__tool_edit(void *pUserData, const xwork_tool_context *pContext,
                                     const char *sArgumentsJson, xwork_tool_output *pOutput,
                                     xwork_error *pError)
{
    xwork_agent *pAgent = (xwork_agent *)pUserData;
    xvalue *tArgs = xwork__json_parse_object(sArgumentsJson);
    const char *sPath;
    char *sResolved = NULL;
    char *sRaw = NULL;
    char *sLf = NULL;
    char *sStored = NULL;
    char **psNew = NULL;
    char *sOldLf = NULL;
    bool *pbAll = NULL;
    xwork_edit_span *pSpans = NULL;
    size_t iSpanCount = 0u;
    size_t iSpanCap = 0u;
    size_t iRaw = 0u, iStored = 0u;
    xwork_text_document Document = {0};
    size_t iLf = 0u;
    size_t iEditCount = 0u;
    size_t i;
    xvalue *tEdits;
    xwork_buf tNext = {0};
    xwork_buf tOutput = {0};
    xwork_result eResult = XWORK_RESULT_ERROR;
    (void)pContext;
    if (!tArgs)
        return xwork__tool_fail(pOutput, "invalid arguments: expected a JSON object");
    sPath = xwork__json_text(tArgs, "path");
    if (!sPath || !sPath[0])
    {
        eResult = xwork__tool_fail(pOutput, "path is required");
        goto cleanup;
    }
    tEdits = xwork__json_get(tArgs, "edits");
    if (!tEdits || xrtValueType(tEdits) != XVALUE_ARRAY ||
        (iEditCount = xrtValueCount(tEdits)) == 0u || iEditCount > XWORK_EDIT_MAX_EDITS)
    {
        eResult = xwork__tool_fail(pOutput, "edits must be an array of 1-64 objects");
        goto cleanup;
    }
    psNew = (char **)calloc(iEditCount, sizeof(char *));
    pbAll = (bool *)calloc(iEditCount, sizeof(bool));
    if (!psNew || !pbAll)
        goto oom;
    for (i = 0u; i < iEditCount; ++i)
    {
        xvalue *tEdit = xrtValueArrayGet(tEdits, i);
        const char *sNew = xwork__json_text(tEdit, "new_text");
        bool bValid;
        if (!tEdit || !xwork__json_text(tEdit, "old_text") ||
            !xwork__json_text(tEdit, "old_text")[0] || !sNew)
        {
            char Reason[192];
            snprintf(Reason, sizeof(Reason),
                     "edit %zu needs non-empty old_text and a new_text string (use an empty string for deletion).", i);
            eResult = xwork__tool_fail(pOutput, Reason);
            goto cleanup;
        }
        pbAll[i] = xwork__json_bool(tEdit, "replace_all", false, &bValid);
        if (!bValid)
        {
            eResult = xwork__tool_fail(pOutput, "replace_all must be boolean");
            goto cleanup;
        }
        psNew[i] = pAgent->eEolPolicy == XWORK_EOL_PRESERVE
                       ? xwork__strdup(sNew)
                       : xwork__normalize_to_lf(sNew, strlen(sNew), NULL);
        if (!psNew[i])
            goto oom;
    }
    if (!strncmp(sPath, "@results", 8u) && (sPath[8] == '/' || !sPath[8]))
    {
        eResult = xwork__tool_fail(pOutput, "result paths are read-only");
        goto cleanup;
    }
    sResolved = xwork__resolve_path(pAgent, sPath, pError);
    if (!sResolved)
    {
        eResult = xwork__tool_fail(pOutput, pError && pError->sMessage[0] ? pError->sMessage
                                                                          : "path denied");
        goto cleanup;
    }
    if (!xrtFileExists((str)sResolved))
    {
        eResult = xwork__tool_fail(pOutput, "file does not exist");
        goto cleanup;
    }
    if (pAgent->eEolPolicy == XWORK_EOL_PRESERVE)
    {
        sRaw = (char *)xrtFileReadAll(sResolved, &iRaw);
        if (!sRaw || memchr(sRaw,0,iRaw))
        {
            eResult=xwork__tool_fail(pOutput,"cannot read raw text for edit");
            goto cleanup;
        }
        sLf = xwork__strdup(sRaw);
        iLf = iRaw;
    }
    else
    {
        const char *Issue=xwork__document_open(&Document,sResolved,tArgs,true);
        sRaw=Document.Decoded;
        if (Issue)
        {
            eResult=xwork__tool_fail(pOutput,Issue);
            goto cleanup;
        }
        iRaw=Document.Size;
        sLf = xwork__normalize_to_lf(sRaw, iRaw, &iLf);
    }
    if (!sLf)
        goto oom;

    /* Collect spans against the ORIGINAL LF text. */
    iSpanCap = iEditCount * 2u;
    pSpans = (xwork_edit_span *)malloc(iSpanCap * sizeof(*pSpans));
    if (!pSpans)
        goto oom;
    for (i = 0u; i < iEditCount; ++i)
    {
        xvalue *tEdit = xrtValueArrayGet(tEdits, i);
        const char *sOld = xwork__json_text(tEdit, "old_text");
        if (pAgent->eEolPolicy != XWORK_EOL_PRESERVE)
        {
            free(sOldLf);
            sOldLf = xwork__normalize_to_lf(sOld, strlen(sOld), NULL);
            if (!sOldLf) goto oom;
            sOld = sOldLf;
        }
        size_t iOld = strlen(sOld);
        size_t iFrom = 0u;
        size_t iMatches = 0u;
        const char *pMatch;
        while ((pMatch = xwork__find_bytes(sLf, iLf, sOld, iOld, iFrom)) != NULL)
        {
            /* replace_all keeps every span; single edits keep only the first
             * (later matches still count toward the ambiguity report). */
            if (pbAll[i] || iMatches == 0u)
            {
                if (iSpanCount == iSpanCap)
                {
                    xwork_edit_span *pNewSpans;
                    iSpanCap *= 2u;
                    pNewSpans = (xwork_edit_span *)realloc(pSpans, iSpanCap * sizeof(*pSpans));
                    if (!pNewSpans)
                        goto oom;
                    pSpans = pNewSpans;
                }
                pSpans[iSpanCount].iStart = (size_t)(pMatch - sLf);
                pSpans[iSpanCount].iLen = iOld;
                pSpans[iSpanCount].iNew = i;
                pSpans[iSpanCount].iNewLen = strlen(psNew[i]);
                ++iSpanCount;
            }
            ++iMatches;
            iFrom = (size_t)(pMatch - sLf) + iOld;
        }
        if (iMatches == 0u)
        {
            if (!xwork__buf_appendf(&tOutput,
                                    "edit %zu failed: old_text was not found (0 matches).\n", i) ||
                (iEditCount > 1u && !xwork__buf_append_cstr(&tOutput,
                    "All edits match the original file. Split dependent changes into separate calls.\n")) ||
                !xwork__append_edit_candidates(&tOutput, sLf, iLf, sOld, false))
                goto oom;
            eResult =
                xwork__tool_fail(pOutput, tOutput.pData ? tOutput.pData : "old_text was not found");
            goto cleanup;
        }
        if (iMatches > 1u && !pbAll[i])
        {
            if (!xwork__buf_appendf(
                    &tOutput,
                    "edit %zu failed: old_text occurs %zu times; add context or set replace_all.\n",
                    i, iMatches) ||
                !xwork__append_edit_candidates(&tOutput, sLf, iLf, sOld, true))
                goto oom;
            eResult =
                xwork__tool_fail(pOutput, tOutput.pData ? tOutput.pData : "old_text is ambiguous");
            goto cleanup;
        }
    }

    /* Sort, reject overlaps, splice one atomic result. */
    qsort(pSpans, iSpanCount, sizeof(*pSpans), xwork__span_cmp);
    for (i = 1u; i < iSpanCount; ++i)
    {
        if (pSpans[i].iStart < pSpans[i - 1u].iStart + pSpans[i - 1u].iLen)
        {
            eResult = xwork__tool_fail(pOutput, "edits overlap; merge them into one edit");
            goto cleanup;
        }
    }
    {
        size_t iCursor = 0u;
        for (i = 0u; i < iSpanCount; ++i)
        {
            if (!xwork__buf_append(&tNext, sLf + iCursor, pSpans[i].iStart - iCursor) ||
                !xwork__buf_append(&tNext, psNew[pSpans[i].iNew], pSpans[i].iNewLen))
                goto oom;
            iCursor = pSpans[i].iStart + pSpans[i].iLen;
        }
        if (!xwork__buf_append(&tNext, sLf + iCursor, iLf - iCursor))
            goto oom;
    }
    if (pAgent->eEolPolicy == XWORK_EOL_PRESERVE)
    {
        sStored = xwork__strdup(tNext.pData ? tNext.pData : "");
    }
    else
    {
        const char *Eol = xwork__storage_eol(pAgent->eEolPolicy, xwork__eol_counts(sRaw, iRaw));
        sStored = xwork__render_text(NULL, 0, tNext.pData ? tNext.pData : "", tNext.iLen, Eol, NULL);
    }
    if (!sStored)
        goto oom;
    iStored=strlen(sStored);
    const char *Issue=pAgent->eEolPolicy==XWORK_EOL_PRESERVE ?
        (xwork__write_atomic_bytes(sResolved,sStored,iStored)?NULL:"failed to write edited file") :
        xwork__document_store(&Document,sResolved,sStored,&iStored);
    if (Issue)
    {
        eResult = xwork__tool_fail(pOutput, Issue);
        goto cleanup;
    }
    if (!xwork__buf_appendf(&tOutput,
                            "applied %zu edit%s (%zu replacement%s) to %s (%zu -> %zu bytes)",
                            iEditCount, iEditCount == 1u ? "" : "s", iSpanCount,
                            iSpanCount == 1u ? "" : "s", sPath, Document.Exists ? (size_t)Document.Before.Size : iRaw, iStored) ||
        !xworkToolOutputSet(pOutput, true, tOutput.pData))
        goto oom;
    eResult = XWORK_RESULT_OK;
    goto cleanup;
oom:
    xwork__set_error(pError, XWORK_ERROR_OUT_OF_MEMORY, "failed to apply batch edit");
cleanup:
    if (tArgs)
        xrtValueRelease(tArgs);
    free(sResolved);
    if (sRaw)
        xrtFree(sRaw);
    free(sLf);
    free(sStored);
    free(sOldLf);
    if (psNew)
    {
        for (i = 0u; i < iEditCount; ++i)
            free(psNew[i]);
        free(psNew);
    }
    free(pbAll);
    free(pSpans);
    xwork__buf_unit(&tNext);
    xwork__buf_unit(&tOutput);
    return eResult;
}

bool xwork__process_running(const xprocess *pProcess)
{
    return pProcess && xrtProcessState(pProcess) == XPROCESS_RUNNING;
}

static int32 xwork__process_capture_thread(void *pData)
{
    xwork_process_capture_stream *pStream = (xwork_process_capture_stream *)pData;
    uint8_t pChunk[4096];
    for (;;)
    {
        int64 iRead =
            xrtProcessRead(pStream->pOwner->pProcess, pStream->eStream, pChunk, sizeof(pChunk));
        if (iRead <= 0)
            break;
        if (!xrtMutexLock(pStream->pOwner->pLock))
            break;
        if ((size_t)iRead >= pStream->iLimit)
        {
            size_t iKeep = pStream->iLimit;
            pStream->uBaseOffset += pStream->tData.iLen + (uint64_t)iRead - iKeep;
            pStream->tData.iLen = 0u;
            (void)xwork__buf_append(&pStream->tData, pChunk + (size_t)iRead - iKeep, iKeep);
        }
        else
        {
            size_t iDrop = pStream->tData.iLen + (size_t)iRead > pStream->iLimit
                               ? pStream->tData.iLen + (size_t)iRead - pStream->iLimit
                               : 0u;
            if (iDrop)
            {
                memmove(pStream->tData.pData, pStream->tData.pData + iDrop,
                        pStream->tData.iLen - iDrop);
                pStream->tData.iLen -= iDrop;
                pStream->uBaseOffset += iDrop;
            }
            (void)xwork__buf_append(&pStream->tData, pChunk, (size_t)iRead);
        }
        (void)xrtMutexUnlock(pStream->pOwner->pLock);
    }
    if (xrtMutexLock(pStream->pOwner->pLock))
    {
        pStream->bDone = true;
        (void)xrtMutexUnlock(pStream->pOwner->pLock);
    }
    return 0;
}

xwork_process_capture *xwork__process_capture_create(xprocess *pProcess, size_t iLimit,
                                                     bool bCaptureStderr)
{
    xwork_process_capture *pCapture = (xwork_process_capture *)calloc(1u, sizeof(*pCapture));
    if (!pCapture)
        return NULL;
    pCapture->pProcess = pProcess;
    pCapture->pLock = xrtMutexCreate();
    pCapture->tStdout.pOwner = pCapture;
    pCapture->tStdout.eStream = XPROCESS_STDOUT;
    pCapture->tStdout.iLimit = iLimit;
    pCapture->tStderr.pOwner = pCapture;
    pCapture->tStderr.eStream = XPROCESS_STDERR;
    pCapture->tStderr.iLimit = iLimit;
    if (!pCapture->pLock)
        goto fail;
    pCapture->tStdout.pThread =
        xrtThreadCreate(xwork__process_capture_thread, &pCapture->tStdout, 0u);
    if (!pCapture->tStdout.pThread)
        goto fail;
    if (bCaptureStderr)
    {
        pCapture->tStderr.pThread =
            xrtThreadCreate(xwork__process_capture_thread, &pCapture->tStderr, 0u);
        if (!pCapture->tStderr.pThread)
            goto fail;
    }
    else
    {
        pCapture->tStderr.bDone = true;
    }
    return pCapture;
fail:
    (void)xrtProcessKillTree(pProcess);
    if (pCapture->tStdout.pThread)
    {
        (void)xrtProcessClose(pProcess, XPROCESS_STDOUT);
        (void)xrtThreadWait(pCapture->tStdout.pThread);
        xrtThreadDestroy(pCapture->tStdout.pThread);
    }
    if (pCapture->pLock)
        (void)xrtMutexDestroy(pCapture->pLock);
    free(pCapture);
    return NULL;
}

void xwork__process_capture_destroy(xwork_process_capture *pCapture)
{
    if (!pCapture)
        return;
    if (pCapture->tStdout.pThread)
    {
        (void)xrtThreadWait(pCapture->tStdout.pThread);
        xrtThreadDestroy(pCapture->tStdout.pThread);
    }
    if (pCapture->tStderr.pThread)
    {
        (void)xrtThreadWait(pCapture->tStderr.pThread);
        xrtThreadDestroy(pCapture->tStderr.pThread);
    }
    xwork__buf_unit(&pCapture->tStdout.tData);
    xwork__buf_unit(&pCapture->tStderr.tData);
    if (pCapture->pLock)
        (void)xrtMutexDestroy(pCapture->pLock);
    free(pCapture);
}

void *xwork__process_capture_since(xwork_process_capture *pCapture, bool bStderr, uint64_t uOffset,
                                   size_t iMaxBytes, size_t *pSize, uint64_t *pBaseOffset,
                                   uint64_t *pNextOffset)
{
    xwork_process_capture_stream *pStream;
    uint64_t uAvailableEnd;
    size_t iStart;
    size_t iCopy;
    uint8_t *pCopy = NULL;
    if (pSize)
        *pSize = 0u;
    if (!pCapture || !xrtMutexLock(pCapture->pLock))
        return NULL;
    pStream = bStderr ? &pCapture->tStderr : &pCapture->tStdout;
    uAvailableEnd = pStream->uBaseOffset + pStream->tData.iLen;
    if (pBaseOffset)
        *pBaseOffset = pStream->uBaseOffset;
    if (uOffset < pStream->uBaseOffset)
        uOffset = pStream->uBaseOffset;
    if (uOffset > uAvailableEnd)
        uOffset = uAvailableEnd;
    iStart = (size_t)(uOffset - pStream->uBaseOffset);
    iCopy = pStream->tData.iLen - iStart;
    if (iCopy > iMaxBytes)
        iCopy = iMaxBytes;
    if (iCopy)
    {
        pCopy = (uint8_t *)malloc(iCopy);
        if (pCopy)
            memcpy(pCopy, pStream->tData.pData + iStart, iCopy);
        else
            iCopy = 0u;
    }
    if (pSize)
        *pSize = iCopy;
    if (pNextOffset)
        *pNextOffset = uOffset + iCopy;
    (void)xrtMutexUnlock(pCapture->pLock);
    return pCopy;
}

static void xwork__process_log_capture_destroy(struct xwork_process_log_capture *);
static xvalue *xwork__process_status_snapshot(xwork_agent *, xwork_process_entry *, bool,
                                               const xwork_tool_context *);

static void xwork__process_entry_close(xwork_process_entry *pEntry)
{
    if (!pEntry)
        return;
    if (pEntry->eKind == XWORK_TASK_AGENT)
    {
        bool bDone = false;
        if (pEntry->pStateLock)
        {
            (void)xrtMutexLock(pEntry->pStateLock);
            bDone = pEntry->bDone;
            (void)xrtMutexUnlock(pEntry->pStateLock);
        }
        if (pEntry->pChildCancel && !bDone)
        {
            (void)xrtCancelRequest(pEntry->pChildCancel);
        }
        if (pEntry->pThread)
        {
            /* A completed worker may release the last agent/runtime reference
             * from its own thread. xthread keeps a self-reference, so detach
             * that already-completed worker instead of waiting on ourselves. */
            if (!bDone)
                (void)xrtThreadWait(pEntry->pThread);
            xrtThreadDestroy(pEntry->pThread);
        }
        if (pEntry->pChildCancel)
        {
            xrtCancelDestroy(pEntry->pChildCancel);
        }
    }
    else if (pEntry->pProcess)
    {
        /* Completed leaders can leave descendants holding capture pipes. */
        (void)xrtProcessKillTree(pEntry->pProcess);
        if (xwork__process_running(pEntry->pProcess))
        {
            if (xrtProcessWaitFor(pEntry->pProcess, 3000) != XWAIT_OK)
            {
                (void)xrtProcessKill(pEntry->pProcess);
                (void)xrtProcessWait(pEntry->pProcess);
            }
        }
        xwork__process_capture_destroy(pEntry->pCapture);
        xwork__process_log_capture_destroy(pEntry->LogCapture);
        xrtProcessDestroy(pEntry->pProcess);
    }
    if (pEntry->bProcessOwnerHeld)
    {
        pEntry->bProcessOwnerHeld = false;
        pEntry->OnProcessRelease(pEntry->pProcessOwnerData, pEntry->pProcessOwnerLease);
        pEntry->pProcessOwnerLease = NULL;
    }
    if (pEntry->ProcessMonitor)
    {
        if (!pEntry->bDone)
            (void)xrtThreadWait(pEntry->ProcessMonitor);
        xrtThreadDestroy(pEntry->ProcessMonitor);
    }
    xworkProcessOutputDestroy(pEntry->Output);
    free(pEntry->OutputNotice);
    free(pEntry->sReportArtifact);
    if (pEntry->pStateLock)
    {
        (void)xrtMutexLock(pEntry->pStateLock);
        free(pEntry->sResult);
        pEntry->sResult = NULL;
        (void)xrtMutexUnlock(pEntry->pStateLock);
        (void)xrtMutexDestroy(pEntry->pStateLock);
    }
    free(pEntry->sCommand);
    free(pEntry->sLabel);
    free(pEntry->sNotify);
    free(pEntry->sOwnerSession);
    free(pEntry->sScheduleId);
    memset(pEntry, 0, sizeof(*pEntry));
}

void xwork__task_entry_ref(xwork_process_entry *pEntry)
{
    if (pEntry)
        (void)xwork__atomic_inc(&pEntry->iRefs);
}

void xwork__task_entry_release(xwork_process_entry *pEntry)
{
    if (!pEntry)
        return;
    if (xwork__atomic_dec(&pEntry->iRefs) == 0)
    {
        xwork__process_entry_close(pEntry);
        free(pEntry);
    }
}

void xwork__task_record_event_locked(xwork_process_entry *pEntry, xwork_task_event_kind eKind)
{
    size_t iSlot;
    xwork_task_event *pEvent;
    xwork_event tRuntimeEvent;
    if (!pEntry)
        return;
    ++pEntry->uRevision;
    if (pEntry->iEventCount < sizeof(pEntry->arrEvents) / sizeof(pEntry->arrEvents[0]))
    {
        iSlot = (pEntry->iEventStart + pEntry->iEventCount) %
                (sizeof(pEntry->arrEvents) / sizeof(pEntry->arrEvents[0]));
        ++pEntry->iEventCount;
    }
    else
    {
        iSlot = pEntry->iEventStart;
        pEntry->iEventStart =
            (pEntry->iEventStart + 1u) % (sizeof(pEntry->arrEvents) / sizeof(pEntry->arrEvents[0]));
    }
    pEvent = &pEntry->arrEvents[iSlot];
    pEvent->uTaskId = pEntry->uId;
    pEvent->uRevision = pEntry->uRevision;
    pEvent->eKind = eKind;
    pEvent->eState = pEntry->eState;
    pEvent->iTimestampUs = xllmUnixUs();
    memset(&tRuntimeEvent, 0, sizeof(tRuntimeEvent));
    tRuntimeEvent.eKind = XWORK_EVENT_TASK_UPDATED;
    tRuntimeEvent.iOccurredAtUs = pEvent->iTimestampUs;
    tRuntimeEvent.uAgentId = pEntry->uOwnerAgentId;
    tRuntimeEvent.uRunId = pEntry->uOwnerRunId;
    tRuntimeEvent.uTaskId = pEntry->uId;
    tRuntimeEvent.eTaskEvent = (uint32_t)eKind;
    tRuntimeEvent.eTaskKind = (uint32_t)pEntry->eKind;
    tRuntimeEvent.eTaskState = (uint32_t)pEntry->eState;
    tRuntimeEvent.uTaskRevision = pEntry->uRevision;
    tRuntimeEvent.sText = pEntry->sLabel;
    tRuntimeEvent.iTextLength = pEntry->sLabel ? strlen(pEntry->sLabel) : 0u;
    tRuntimeEvent.bSuccess = pEntry->eState == XWORK_TASK_SUCCEEDED;
    xwork__runtime_record_event(pEntry->pRuntime, &tRuntimeEvent);
}

void xwork__task_set_state_locked(xwork_process_entry *pEntry, xwork_task_state eState)
{
    int64_t iNow;
    if (!pEntry || pEntry->eState == eState)
        return;
    iNow = xllmUnixUs();
    pEntry->eState = eState;
    xwork__task_record_event_locked(pEntry, XWORK_TASK_EVENT_STATE_CHANGED);
    if (eState == XWORK_TASK_RUNNING && pEntry->iStartedAtUs == 0)
    {
        pEntry->iStartedAtUs = iNow;
    }
    if (eState >= XWORK_TASK_SUCCEEDED && pEntry->iEndedAtUs == 0)
    {
        pEntry->iEndedAtUs = iNow;
    }
}

void xwork__task_refresh_locked(xwork_process_entry *pEntry)
{
    xprocessstatus tExit;
    if (pEntry && pEntry->Output)
        return; /* Monitor publishes terminal state after drain/release. */
    if (!pEntry || pEntry->eKind != XWORK_TASK_PROCESS || pEntry->eState != XWORK_TASK_RUNNING ||
        !pEntry->pProcess || xwork__process_running(pEntry->pProcess))
        return;
    memset(&tExit, 0, sizeof(tExit));
    if (xrtProcessStatus(pEntry->pProcess, &tExit))
    {
        pEntry->bExitStatusValid = tExit.Kind != XPROCESS_EXIT_NONE;
        pEntry->iExitCode = tExit.Code;
        pEntry->iExitSignal = tExit.Signal;
        pEntry->iStopReason = tExit.Stop;
    }
    pEntry->bDone = true;
    pEntry->bSuccess =
        pEntry->bExitStatusValid && tExit.Kind == XPROCESS_EXIT_CODE && tExit.Code == 0;
    if (pEntry->bStopRequested)
    {
        xwork__task_set_state_locked(pEntry, XWORK_TASK_CANCELLED);
    }
    else if (tExit.Kind == XPROCESS_EXIT_LOST || !pEntry->bExitStatusValid)
    {
        xwork__task_set_state_locked(pEntry, XWORK_TASK_LOST);
    }
    else
    {
        xwork__task_set_state_locked(pEntry,
                                     pEntry->bSuccess ? XWORK_TASK_SUCCEEDED : XWORK_TASK_FAILED);
    }
    if (pEntry->uExitedUs == 0u)
        pEntry->uExitedUs = xllmClockUs();
}

void xwork__task_mark_stop_locked(xwork_process_entry *pEntry)
{
    if (pEntry->bStopRequested)
        return;
    pEntry->bStopRequested = true;
    xwork__task_record_event_locked(pEntry, XWORK_TASK_EVENT_CANCEL_REQUESTED);
}

/* Process stop calls do not dispatch child cancellation callbacks. Keep the
 * task lock through delivery and publication so a failed delivery cannot
 * expose a stop flag or let another reader misclassify the terminal state.
 * Agent cancellation tokens must still be dispatched outside this lock. */
bool xwork__task_stop_process_locked(xwork_process_entry *pEntry, const char *sMode)
{
    bool bRequested;
    if (!pEntry->pProcess)
        return pEntry->Output != NULL;
    if (pEntry->Output && !xwork__process_running(pEntry->pProcess))
        return true;
    if (strcmp(sMode, "interrupt") == 0)
        bRequested = xrtProcessInterrupt(pEntry->pProcess);
    else if (strcmp(sMode, "terminate") == 0)
        bRequested = xrtProcessTerminate(pEntry->pProcess);
    else if (strcmp(sMode, "kill") == 0)
        bRequested = xrtProcessKill(pEntry->pProcess);
    else
        bRequested = xrtProcessKillTree(pEntry->pProcess);
    if (bRequested)
        xwork__task_mark_stop_locked(pEntry);
    return bRequested;
}

bool xwork__task_running(xwork_process_entry *pEntry)
{
    bool bRunning;
    if (!pEntry)
        return false;
    if (xwork__atomic_load(&pEntry->iReady) == 0)
        return true;
    if (!pEntry->pStateLock || !xrtMutexLock(pEntry->pStateLock))
        return true;
    xwork__task_refresh_locked(pEntry);
    bRunning = pEntry->eState == XWORK_TASK_PENDING || pEntry->eState == XWORK_TASK_RUNNING;
    (void)xrtMutexUnlock(pEntry->pStateLock);
    return bRunning;
}

static bool xwork__task_entry_running(xwork_process_entry *pEntry)
{
    return xwork__task_running(pEntry);
}

xwork_process_entry *xwork__task_add(xwork_agent *pAgent, xwork_task_kind eKind,
                                     const xwork_tool_context *pContext)
{
    return xwork__process_add(pAgent, pContext, eKind);
}

/* Wait up to uWaitMs for a task of either kind to finish. */
static bool xwork__wait_task(xwork_agent *pAgent, xwork_process_entry *pEntry, uint64_t uWaitMs)
{
    uint64_t uDeadline = xllmDeadlineAfterUs(uWaitMs * UINT64_C(1000));
    while (xwork__task_entry_running(pEntry))
    {
        if (xllmDeadlineExpired(uDeadline))
            return false;
        if (xwork__is_cancelled(pAgent))
            return false;
        xrtSleep(5u);
    }
    return true;
}

void xwork__process_remove_entry(xwork_agent *pAgent, xwork_process_entry *pEntry)
{
    xwork_runtime *pRuntime;
    size_t i;
    bool bRemoved = false;
    if (!pAgent || !pEntry || !(pRuntime = pAgent->pRuntime))
        return;
    if (!xrtMutexLock(pRuntime->pLock))
        return;
    for (i = 0u; i < pRuntime->iTaskCount; ++i)
    {
        if (pRuntime->ppTasks[i] != pEntry)
            continue;
        pRuntime->ppTasks[i] = pRuntime->ppTasks[pRuntime->iTaskCount - 1u];
        pRuntime->ppTasks[pRuntime->iTaskCount - 1u] = NULL;
        --pRuntime->iTaskCount;
        bRemoved = true;
        break;
    }
    (void)xrtMutexUnlock(pRuntime->pLock);
    if (bRemoved)
        xwork__task_entry_release(pEntry); /* table reference */
}

void xwork__runtime_tasks_unit(xwork_runtime *pRuntime)
{
    xwork_process_entry **ppTasks;
    size_t iCount;
    size_t i;
    if (!pRuntime || !pRuntime->pLock || !xrtMutexLock(pRuntime->pLock))
        return;
    ppTasks = pRuntime->ppTasks;
    iCount = pRuntime->iTaskCount;
    pRuntime->ppTasks = NULL;
    pRuntime->iTaskCount = 0u;
    pRuntime->iTaskCap = 0u;
    (void)xrtMutexUnlock(pRuntime->pLock);
    for (i = 0u; i < iCount; ++i)
    {
        xwork_process_entry *Entry = ppTasks[i];
        if (Entry->ProcessMonitor)
        {
            xrtMutexLock(Entry->pStateLock);
            if (Entry->pProcess)
                (void)xwork__task_stop_process_locked(Entry, "kill_tree");
            xrtMutexUnlock(Entry->pStateLock);
            (void)xrtThreadWait(Entry->ProcessMonitor);
        }
        xwork__task_entry_release(Entry);
    }
    free(ppTasks);
}

/* Host task APIs retain runtime-wide access. Model-facing operations require
 * the live owner or an explicit handoff within the same branch and scope.
 * Unassigned scheduled work and restored host metadata stay host-only. */
static bool xwork__task_access(const xwork_agent *Agent, const xwork_process_entry *Entry)
{
    if (Entry->bRestored || !Entry->uOwnerAgentId) return false;
    if (Entry->uOwnerAgentId == Agent->uAgentId)
        return !Entry->sOwnerSession || !*Entry->sOwnerSession ||
               (Agent->sSessionPath && !strcmp(Entry->sOwnerSession, Agent->sSessionPath));
    return Entry->eKind != XWORK_TASK_SCHEDULED && Agent->sSessionPath && *Agent->sSessionPath &&
           *Agent->sExecutionScope && Entry->sOwnerSession && *Entry->sOwnerSession &&
           !memcmp(Entry->TaskAuthority, Agent->TaskAuthority, sizeof(Agent->TaskAuthority));
}

xwork_process_entry *xwork__process_find(xwork_agent *pAgent, uint64_t uId, size_t *piIndex)
{
    xwork_runtime *pRuntime;
    size_t i;
    if (piIndex)
        *piIndex = (size_t)-1;
    if (!pAgent || !uId || !(pRuntime = pAgent->pRuntime) || !xrtMutexLock(pRuntime->pLock))
        return NULL;
    for (i = 0u; i < pRuntime->iTaskCount; ++i)
    {
        if (pRuntime->ppTasks[i]->uId == uId &&
            xwork__atomic_load(&pRuntime->ppTasks[i]->iReady) != 0 &&
            xwork__task_access(pAgent, pRuntime->ppTasks[i]))
        {
            xwork_process_entry *pFound = pRuntime->ppTasks[i];
            if (piIndex)
                *piIndex = i;
            xwork__task_entry_ref(pFound);
            (void)xrtMutexUnlock(pRuntime->pLock);
            return pFound;
        }
    }
    (void)xrtMutexUnlock(pRuntime->pLock);
    return NULL;
}

/* Caller holds the runtime lock. Never consume a completion on behalf of
 * another owner. Drop only acknowledged terminal receipts under pressure,
 * and release the table reference after unlocking (destruction can join). */
xwork_process_entry *xwork__evict_receipt_locked(xwork_runtime *Runtime)
{
    size_t Best = SIZE_MAX;
    for (size_t i = 0; i < Runtime->iTaskCount; ++i)
    {
        xwork_process_entry *Task = Runtime->ppTasks[i];
        if (Task->eKind == XWORK_TASK_SCHEDULED || !Task->bNoticeTaken ||
            xwork__task_running(Task))
            continue;
        if (Best == SIZE_MAX || Task->uId < Runtime->ppTasks[Best]->uId)
            Best = i;
    }
    if (Best == SIZE_MAX)
        return NULL;
    xwork_process_entry *Old = Runtime->ppTasks[Best];
    Runtime->ppTasks[Best] = Runtime->ppTasks[--Runtime->iTaskCount];
    Runtime->ppTasks[Runtime->iTaskCount] = NULL;
    return Old;
}

xwork_process_entry *xwork__process_add(xwork_agent *pAgent, const xwork_tool_context *pContext,
                                        xwork_task_kind eKind)
{
    xwork_runtime *pRuntime;
    xwork_process_entry *pNew = NULL;
    xwork_process_entry **ppNew;
    xwork_process_entry *Reclaimed = NULL;
    size_t i;
    size_t iCap;
    size_t iOwned = 0u;
    if (!pAgent || !(pRuntime = pAgent->pRuntime) || !xrtMutexLock(pRuntime->pLock))
        return NULL;
    for (i = 0u; i < pRuntime->iTaskCount; ++i)
    {
        xwork_process_entry *Task = pRuntime->ppTasks[i];
        if (xwork__task_access(pAgent, Task) && xwork__task_running(Task))
            ++iOwned;
    }
    if (iOwned >= pAgent->uMaxManagedProcesses)
        goto done_locked;
    if (pRuntime->iTaskCount >= pRuntime->uMaxTasks &&
        !(Reclaimed = xwork__evict_receipt_locked(pRuntime)))
        goto done_locked;
    if (pRuntime->iTaskCount == pRuntime->iTaskCap)
    {
        iCap = pRuntime->iTaskCap ? pRuntime->iTaskCap * 2u : 8u;
        if (iCap > pRuntime->uMaxTasks)
            iCap = pRuntime->uMaxTasks;
        ppNew = (xwork_process_entry **)realloc(pRuntime->ppTasks, iCap * sizeof(*ppNew));
        if (!ppNew)
            goto done_locked;
        pRuntime->ppTasks = ppNew;
        pRuntime->iTaskCap = iCap;
    }
    pNew = (xwork_process_entry *)calloc(1u, sizeof(*pNew));
    if (!pNew)
        goto done_locked;
    pNew->pStateLock = xrtMutexCreate();
    pNew->sOwnerSession = pAgent->sSessionPath ? xwork__strdup(pAgent->sSessionPath) : NULL;
    if (!pNew->pStateLock || (pAgent->sSessionPath && !pNew->sOwnerSession))
    {
        if (pNew->pStateLock)
            (void)xrtMutexDestroy(pNew->pStateLock);
        free(pNew->sOwnerSession);
        free(pNew);
        pNew = NULL;
        goto done_locked;
    }
    pNew->iRefs = 2; /* table reference plus unpublished caller reference */
    pNew->pRuntime = pRuntime;
    pNew->uId = ++pRuntime->uNextTaskId;
    if (pNew->uId == 0u)
        pNew->uId = ++pRuntime->uNextTaskId;
    pNew->uOwnerAgentId = pAgent->uAgentId;
    memcpy(pNew->TaskAuthority, pAgent->TaskAuthority, sizeof(pNew->TaskAuthority));
    pNew->uOwnerRunId = pContext ? pContext->uRunId : 0u;
    pNew->uParentTaskId = pAgent->uParentTaskId;
    pNew->eKind = eKind;
    pNew->eState = XWORK_TASK_RUNNING;
    pNew->uRevision = 0u;
    pNew->iCreatedAtUs = xllmUnixUs();
    pNew->iStartedAtUs = pNew->iCreatedAtUs;
    pNew->uStartedUs = xllmClockUs();
    xwork__task_record_event_locked(pNew, XWORK_TASK_EVENT_CREATED);
    pRuntime->ppTasks[pRuntime->iTaskCount++] = pNew;
done_locked:
    (void)xrtMutexUnlock(pRuntime->pLock);
    xwork__task_entry_release(Reclaimed);
    return pNew;
}

static const char *xwork__task_state_name(xwork_task_state eState)
{
    switch (eState)
    {
    case XWORK_TASK_PENDING:
        return "pending";
    case XWORK_TASK_RUNNING:
        return "running";
    case XWORK_TASK_SUCCEEDED:
        return "succeeded";
    case XWORK_TASK_FAILED:
        return "failed";
    case XWORK_TASK_CANCELLED:
        return "cancelled";
    case XWORK_TASK_TIMED_OUT:
        return "timed_out";
    case XWORK_TASK_LOST:
        return "lost";
    default:
        return "unknown";
    }
}

static bool xwork__append_process_status(xwork_agent *Agent, xwork_buf *Buffer,
                                         xwork_process_entry *Entry, const xwork_tool_context *Context,
                                         bool *Running)
{
    xvalue *V = xwork__process_status_snapshot(Agent, Entry, false, Context);
    *Running = !V || !xwork__json_bool(V, "finished", false, NULL);
    char *Json = V ? xrtJsonStringify(V, false, NULL) : NULL;
    bool Ok = Json && xwork__buf_append_cstr(Buffer, Json) && xwork__buf_append_char(Buffer, '\n');
    if (Json)
        xrtFree(Json);
    xrtValueRelease(V);
    return Ok;
}

/* ------------------------------------------------------------------ */
/* Task-family helpers: argv/env parsing shared by exec and spawn.     */
/* ------------------------------------------------------------------ */

static void xwork__free_string_array(char **psItems, size_t iCount)
{
    size_t i;
    if (!psItems)
        return;
    for (i = 0u; i < iCount; ++i)
        free(psItems[i]);
    free(psItems);
}

/* Duplicate a JSON string array into owned C strings; 1..iMax entries.
 * Returns false for absent or malformed keys; nothing leaks on failure. */
static bool xwork__parse_string_array(xvalue *tArgs, const char *sKey, char ***ppsItems,
                                      size_t *piCount, size_t iMax)
{
    xvalue *tArray = xwork__json_get(tArgs, sKey);
    size_t i;
    *ppsItems = NULL;
    *piCount = 0u;
    if (!tArray || xrtValueType(tArray) != XVALUE_ARRAY)
        return false;
    *piCount = xrtValueCount(tArray);
    if (*piCount == 0u || *piCount > iMax)
    {
        *piCount = 0u;
        return false;
    }
    *ppsItems = (char **)calloc(*piCount, sizeof(char *));
    if (!*ppsItems)
    {
        *piCount = 0u;
        return false;
    }
    for (i = 0u; i < *piCount; ++i)
    {
        xstrview tText;
        xvalue *pItem = xrtValueArrayGet(tArray, i);
        if (!pItem || !xrtValueGetString(pItem, &tText) ||
            (!tText.Size && (i == 0u || strcmp(sKey, "argv") != 0)) ||
            (tText.Size && (!tText.Data || memchr(tText.Data, 0, tText.Size))))
        {
            xwork__free_string_array(*ppsItems, *piCount);
            *ppsItems = NULL;
            *piCount = 0u;
            return false;
        }
        (*ppsItems)[i] = tText.Size ? xwork__strndup(tText.Data, tText.Size) : xwork__strdup("");
        if (!(*ppsItems)[i])
        {
            xwork__free_string_array(*ppsItems, *piCount);
            *ppsItems = NULL;
            *piCount = 0u;
            return false;
        }
    }
    return true;
}

/* Parse "K=V" entries and append the PAGER/TERM defaults; env storage is
 * owned by the caller, the xprocessenv array borrows it plus literals. */
static bool xwork__build_env(xvalue *tArgs, xprocessenv **ppEnv, size_t *piEnvCount,
                             char ***ppsEnvStorage, size_t *piStorageCount)
{
    size_t iModel = 0u;
    size_t iTotal;
    xprocessenv *pEnv = NULL;
    char **psStorage = NULL;
    *ppEnv = NULL;
    *piEnvCount = 0u;
    *ppsEnvStorage = NULL;
    *piStorageCount = 0u;
    if (xwork__json_get(tArgs, "env"))
    {
        if (!xwork__parse_string_array(tArgs, "env", &psStorage, &iModel, 128u))
            return false;
    }
    iTotal = iModel + 2u;
    pEnv = (xprocessenv *)calloc(iTotal, sizeof(*pEnv));
    if (!pEnv)
    {
        xwork__free_string_array(psStorage, iModel);
        return false;
    }
    {
        size_t n = 0u;
        size_t i;
        for (i = 0u; i < iModel; ++i)
        {
            char *sEq = strchr(psStorage[i], '=');
            if (!sEq)
                continue; /* malformed entries are skipped */
            *sEq = '\0';
            pEnv[n].Name = psStorage[i];
            pEnv[n].Value = sEq + 1;
            ++n;
        }
        pEnv[n].Name = "PAGER";
        pEnv[n].Value = "cat";
        ++n;
        pEnv[n].Name = "TERM";
        pEnv[n].Value = "dumb";
        ++n;
        *piEnvCount = n;
    }
    *ppEnv = pEnv;
    *ppsEnvStorage = psStorage;
    *piStorageCount = iModel;
    return true;
}

/* argv[0] is the program; xprocessconfig.Args excludes it. */
static void xwork__apply_argv_config(xprocessconfig *pConfig, char **psArgv, size_t iArgvCount)
{
    pConfig->Target = XPROCESS_EXEC;
    pConfig->Program = psArgv[0];
    pConfig->Args = (const cstr *)(iArgvCount > 1u ? psArgv + 1 : NULL);
    pConfig->ArgCount = iArgvCount - 1u;
}

/* Space-joined preview for status display. */
static char *xwork__argv_preview(char **psArgv, size_t iArgvCount)
{
    xwork_buf tBuf = {0};
    size_t i;
    for (i = 0u; i < iArgvCount; ++i)
    {
        if (i && !xwork__buf_append_char(&tBuf, ' '))
        {
            xwork__buf_unit(&tBuf);
            return NULL;
        }
        if (!xwork__buf_append_cstr(&tBuf, psArgv[i][0] ? psArgv[i] : "\"\""))
        {
            xwork__buf_unit(&tBuf);
            return NULL;
        }
        if (tBuf.iLen > 2048u)
            break;
    }
    return xwork__buf_detach(&tBuf);
}

static bool xwork__process_wait_all_ready(xwork_agent *pAgent, const uint64_t *puIds, size_t iCount,
                                          bool bAll, uint32_t uTimeoutMs)
{
    uint64_t uDeadline = xllmDeadlineAfterUs((uint64_t)uTimeoutMs * UINT64_C(1000));
    for (;;)
    {
        xwork_process_entry *pEntry;
        size_t iReady = 0u;
        size_t i;
        for (i = 0u; i < iCount; ++i)
        {
            pEntry = xwork__process_find(pAgent, puIds[i], NULL);
            if (pEntry && !xwork__task_entry_running(pEntry))
                ++iReady;
            xwork__task_entry_release(pEntry);
        }
        if (bAll ? iReady == iCount : iReady > 0u)
            return true;
        if (xllmDeadlineExpired(uDeadline))
            return false;
        if (xwork__is_cancelled(pAgent))
            return false;
        xrtSleep(10u);
    }
}

size_t xworkAgentTakeTaskNotices(xwork_agent *pAgent, xwork_task_notice *pNotices, size_t iCapacity)
{
    xwork_runtime *pRuntime;
    size_t iTaken = 0u;
    size_t i;
    if (!pAgent || !(pRuntime = pAgent->pRuntime) || !xrtMutexLock(pRuntime->pLock))
    {
        return 0u;
    }
    for (i = 0u; i < pRuntime->iTaskCount && iTaken < iCapacity; ++i)
    {
        xwork_process_entry *pEntry = pRuntime->ppTasks[i];
        if (xwork__atomic_load(&pEntry->iReady) == 0)
            continue;
        if (pEntry->uOwnerAgentId != pAgent->uAgentId || !xwork__task_access(pAgent, pEntry))
            continue;
        if (pEntry->bNoticeTaken || xwork__task_entry_running(pEntry))
            continue;
        if (pEntry->uExitedUs == 0u)
            pEntry->uExitedUs = xllmClockUs();
        pNotices[iTaken].uTaskId = pEntry->uId;
        pNotices[iTaken].eKind = pEntry->eKind;
        if (pEntry->eKind == XWORK_TASK_AGENT || pEntry->eKind == XWORK_TASK_SCHEDULED)
        {
            /* In-process tasks: success flag from their worker/host; the
             * final report rides the preview slot (borrowed). */
            pNotices[iTaken].iExitCode = pEntry->bSuccess ? 0 : 1;
            pNotices[iTaken].bExitedCleanly = pEntry->bSuccess;
            pNotices[iTaken].sPreview =
                pEntry->sResult && pEntry->sResult[0] ? pEntry->sResult : pEntry->sCommand;
        }
        else
        {
            pNotices[iTaken].iExitCode = pEntry->iExitCode;
            pNotices[iTaken].bExitedCleanly = pEntry->bSuccess;
            pNotices[iTaken].sPreview =
                pEntry->OutputNotice ? pEntry->OutputNotice : pEntry->sCommand;
        }
        pNotices[iTaken].sNotify = pEntry->sNotify; /* borrowed */
        if (pEntry->pStateLock && xrtMutexLock(pEntry->pStateLock))
        {
            pEntry->bNoticeTaken = true;
            xwork__task_record_event_locked(pEntry, XWORK_TASK_EVENT_NOTICE_TAKEN);
            (void)xrtMutexUnlock(pEntry->pStateLock);
        }
        else
        {
            pEntry->bNoticeTaken = true;
        }
        ++iTaken;
    }
    (void)xrtMutexUnlock(pRuntime->pLock);
    return iTaken;
}

bool xworkTaskWatchdog(xwork_agent *pAgent, xwork_watchdog_digest *pDigest)
{
    xwork_runtime *pRuntime;
    static const uint64_t uUncollectedNudgeMs = 60000u;
    uint64_t uNow = xllmClockUs();
    uint64_t uNextWakeUs = 0u;
    size_t i;
    if (!pDigest)
    {
        return false;
    }
    memset(pDigest, 0, sizeof(*pDigest));
    if (!pAgent || !(pRuntime = pAgent->pRuntime) || !xrtMutexLock(pRuntime->pLock))
    {
        return false;
    }
    for (i = 0u; i < pRuntime->iTaskCount; ++i)
    {
        xwork_process_entry *pEntry = pRuntime->ppTasks[i];
        if (xwork__atomic_load(&pEntry->iReady) == 0)
            continue;
        if (pEntry->uOwnerAgentId != pAgent->uAgentId || !xwork__task_access(pAgent, pEntry))
            continue;
        bool bRunning = xwork__task_entry_running(pEntry);
        if (bRunning)
        {
            ++pDigest->iRunningTasks;
            if (pEntry->uRemindAfterMs != 0u)
            {
                uint64_t uElapsedUs = uNow - pEntry->uStartedUs;
                uint64_t uRemindUs = pEntry->uRemindAfterMs * UINT64_C(1000);
                if (uElapsedUs >= uRemindUs)
                {
                    ++pDigest->iStalledTasks;
                    pDigest->bShouldWake = true;
                }
                else
                {
                    uint64_t uDue = uRemindUs - uElapsedUs;
                    if (uNextWakeUs == 0u || uDue < uNextWakeUs)
                        uNextWakeUs = uDue;
                }
            }
        }
        else
        {
            if (pEntry->uExitedUs == 0u)
                pEntry->uExitedUs = uNow;
            if (!pEntry->bNoticeTaken)
            {
                ++pDigest->iUncollectedNotices;
                /* One gentle nudge per task; the model decides after that. */
                if (!pEntry->bNudged &&
                    uNow - pEntry->uExitedUs >= uUncollectedNudgeMs * UINT64_C(1000))
                {
                    pEntry->bNudged = true;
                    pDigest->bShouldWake = true;
                }
                else if (!pEntry->bNudged)
                {
                    uint64_t uDue =
                        uUncollectedNudgeMs * UINT64_C(1000) - (uNow - pEntry->uExitedUs);
                    if (uNextWakeUs == 0u || uDue < uNextWakeUs)
                        uNextWakeUs = uDue;
                }
            }
        }
    }
    pDigest->uNextWakeMs = uNextWakeUs != 0u ? (uNextWakeUs + 999u) / 1000u : 0u;
    (void)xrtMutexUnlock(pRuntime->pLock);
    return true;
}

/* Process execution owns byte capture; file tools own output consumption.
 * Included after the task-table helpers and argv/env parser in xwork_tools.c. */
typedef struct xwork_process_log_capture_stream {
    struct xwork_process_log_capture* pOwner;
    xprocessstream eStream;
    xthread* pThread;
} xwork_process_log_capture_stream;
typedef struct xwork_process_log_capture {
    xprocess* pProcess;
    xwork_process_output* Output;
    xwork_process_log_capture_stream tStdout,tStderr;
} xwork_process_log_capture;

char* xwork__process_destination(xwork_agent* Agent,xvalue* Args,const char* Key)
{
    xvalue* V=xwork__json_get(Args,Key);if(!V)return NULL;
    xstrview Text={0};if(!xrtValueGetString(V,&Text)||!Text.Size||Text.Size>8192u||memchr(Text.Data,0,Text.Size)||
        !xrtUtf8Valid(Text,NULL))return NULL;
    const char* Cwd=xwork__json_text(Args,"cwd");if(!Cwd||!Cwd[0])Cwd=".";
    char* Joined=(xrtPathIsAbs(Text.Data)||Text.Data[0]=='@')?xrtStrDup(Text.Data):xrtPathJoin(Cwd,Text.Data);
    char* Result=Joined?xwork__strdup(Joined):NULL;if(Joined)xrtFree(Joined);
    (void)Agent;return Result;
}

static size_t xwork__process_preview_budget(const xwork_agent *Agent,
                                            const xwork_tool_context *Context)
{
    size_t Inline = Context && Context->iInlineBytes ? Context->iInlineBytes :
                    xwork__result_budget(Agent, "exec", 0u, 1u);
    size_t Budget = Inline > 1536u ? Inline - 1536u : 128u;
    size_t Limit = Agent->ProcessLimits.PreviewBytes ?
                   Agent->ProcessLimits.PreviewBytes : XWORK_OUTPUT_INLINE;
    return Budget < Limit ? Budget : Limit;
}

static xwork_process_output* xwork__process_output_create(xwork_agent* Agent,xvalue* Args,
    const xwork_tool_context* Context,
    bool Background,bool Merge,xwork_error* Error)
{
    xwork_process_output_options Opt;xworkProcessOutputOptionsInit(&Opt);
    xroot Root=NULL;char* Dest[2]={0};bool Valid=true;
    Opt.FilesFromStart=Background;Opt.MergeStderr=Merge;
    const xwork_process_limits* Policy=&Agent->ProcessLimits;
    if(Policy->CaptureBytes)Opt.MaxBytes=Policy->CaptureBytes;
    if(Policy->StoreBytes)Opt.StoreBytes=Policy->StoreBytes;
    if(Policy->MaxAgeSeconds)Opt.MaxAgeSeconds=Policy->MaxAgeSeconds;
    Opt.FoldWarnings=!Policy->DisableFolding;
    Opt.DisableAutoSave=Policy->DisableAutoSave||!Agent->bAllowArtifactWrites;
    size_t Budget=xwork__process_preview_budget(Agent,Context);
    uint64_t Requested=xwork__json_u64(Args,"max_output_bytes",Budget,&Valid);
    if(!Valid||!Requested||Requested>XWORK_OUTPUT_STORE_MAX)goto invalid;
    Opt.InlineBytes=Requested<Budget?(size_t)Requested:Budget;
    for(size_t i=0;i<2u;i++) {
        const char* Key=i?"stderr_path":"stdout_path";if(!xwork__json_get(Args,Key))continue;
        char* Logical=xwork__process_destination(Agent,Args,Key);
        if(!Logical||!strncmp(Logical,"@results",8u)){free(Logical);goto invalid;}
        Dest[i]=xwork__resolve_path(Agent,Logical,Error);free(Logical);if(!Dest[i])goto done;
    }
    Opt.StdoutPath=Dest[0];Opt.StderrPath=Dest[1];
    if(Agent->bAllowArtifactWrites) {
        if(Agent->pArtifactStore)Root=xrtRootOpenIn(Agent->pArtifactStore->pDirectory,".");
        else {
            char* Absolute=xwork__resolve_artifact_path(Agent,Agent->sArtifactDirectory,Error);
            if(Absolute){Root=xwork__artifact_open_directory(Agent,Absolute,".",Error);free(Absolute);}
        }
    }
    Opt.Directory=Root;
    {
        xwork_process_output* Output=xworkProcessOutputCreate(&Opt,Error);
        if(Root)xrtRootClose(Root);
        free(Dest[0]);
        free(Dest[1]);
        return Output;
    }
invalid:xwork__set_error(Error,XWORK_ERROR_INVALID_ARGUMENT,"invalid output paths, merge mode, or max_output_bytes (1..1073741824)");
done:if(Root)xrtRootClose(Root);free(Dest[0]);free(Dest[1]);return NULL;
}

static bool xwork__process_run_output(xprocessstream Stream,xbytesview Bytes,void* User)
{return xworkProcessOutputWrite(User,Stream==XPROCESS_STDERR,Bytes.Data,Bytes.Size);}

static int32 xwork__process_log_capture_thread(void* User)
{
    xwork_process_log_capture_stream* Stream=User;unsigned char Chunk[16384];
    for(;;) {
        int64 Read=xrtProcessRead(Stream->pOwner->pProcess,Stream->eStream,Chunk,sizeof(Chunk));
        if(Read<0) {
            xwork_process_output* O=Stream->pOwner->Output;
            if(xrtMutexLock(O->Lock)){O->Streams[Stream->eStream==XPROCESS_STDERR?1u:0u].Lost=true;
                xwork__output_error(O,"output_read_failed");xrtMutexUnlock(O->Lock);}break;
        }
        if(!Read)break;
        if(!xworkProcessOutputWrite(Stream->pOwner->Output,Stream->eStream==XPROCESS_STDERR,Chunk,(size_t)Read))break;
    }
    return 0;
}

static void xwork__process_log_capture_destroy(xwork_process_log_capture* Capture)
{
    if(!Capture)return;
    if(Capture->tStdout.pThread){xrtThreadWait(Capture->tStdout.pThread);xrtThreadDestroy(Capture->tStdout.pThread);}
    if(Capture->tStderr.pThread){xrtThreadWait(Capture->tStderr.pThread);xrtThreadDestroy(Capture->tStderr.pThread);}
    free(Capture);
}

static xwork_process_log_capture* xwork__process_log_capture_create(xprocess* Process,xwork_process_output* Output,bool Stderr)
{
    xwork_process_log_capture* C=calloc(1,sizeof(*C));if(!C)return NULL;C->pProcess=Process;C->Output=Output;
    C->tStdout.pOwner=C;C->tStdout.eStream=XPROCESS_STDOUT;C->tStderr.pOwner=C;C->tStderr.eStream=XPROCESS_STDERR;
    C->tStdout.pThread=xrtThreadCreate(xwork__process_log_capture_thread,&C->tStdout,0u);
    if(C->tStdout.pThread&&Stderr)C->tStderr.pThread=xrtThreadCreate(xwork__process_log_capture_thread,&C->tStderr,0u);
    if(!C->tStdout.pThread||(Stderr&&!C->tStderr.pThread)) {
        (void)xrtProcessKillTree(Process);xwork__process_log_capture_destroy(C);return NULL;
    }
    return C;
}

bool xwork__process_output_read(xwork_process_output* O,bool Err,uint64_t Offset,size_t Max,
    unsigned char** Bytes,size_t* Size,uint64_t* Next,bool* Dropped)
{
    *Bytes=NULL;*Size=0;*Next=Offset;*Dropped=false;if(!O||!xrtMutexLock(O->Lock))return false;
    xwork_output_stream* S=&O->Streams[Err?1u:0u];uint64_t Available=S->Path?S->FileBytes:S->Stored;
    if(Offset>Available)Offset=Available;
    *Next=Offset;
    *Dropped=S->Lost;
    size_t N=Available-Offset>Max?Max:(size_t)(Available-Offset);bool Ok=true;
    if(N) {
        *Bytes=malloc(N);if(!*Bytes){Ok=false;goto done;}
        if(S->Path) {
            xfileoptions Opt;xrtFileOptionsInit(&Opt);Opt.Flags=XFILE_READ|XFILE_NOFOLLOW;
            xfile F=S->Explicit?xrtFileOpen(S->Path,&Opt):xrtRootFileOpen(O->Run,Err?"stderr.log":"stdout.log",&Opt);
            size_t Got=0;Ok=F&&xrtReadAtFull(F,Offset,*Bytes,N,&Got)&&Got==N;if(F)xrtClose(F);
        } else memcpy(*Bytes,S->Preview.pData+(size_t)Offset,N);
        if(Ok){*Size=N;*Next=Offset+N;}
    }
done:if(!Ok){free(*Bytes);*Bytes=NULL;}xrtMutexUnlock(O->Lock);return Ok;
}

static xvalue* xwork__process_status_snapshot(xwork_agent* Agent,xwork_process_entry* Entry,bool Preview,
                                              const xwork_tool_context* Context)
{
    if(!xrtMutexLock(Entry->pStateLock))return NULL;
    xwork__task_refresh_locked(Entry);bool Complete=Entry->eState>=XWORK_TASK_SUCCEEDED;
    xvalue* V=!Entry->Output?xrtValueObject():
        Preview&&Complete&&Entry->eKind==XWORK_TASK_PROCESS?
        xwork__output_snapshot(Entry->Output,true,!Entry->bSuccess,xwork__process_preview_budget(Agent,Context)):
        xwork__output_snapshot(Entry->Output,false,false,1u);
    bool Ok=V&&xwork__output_uint(V,"task_id",Entry->uId)&&xwork__output_put(V,"state",xwork__task_state_name(Entry->eState))&&
        xwork__output_put(V,"kind",Entry->eKind==XWORK_TASK_PROCESS?"process":Entry->eKind==XWORK_TASK_AGENT?"agent":"scheduled")&&
        xwork__output_bool(V,"finished",Complete);
    if(Ok&&Entry->bExitStatusValid)Ok=xrtValueObjectSetNew(V,XRT_STR_LITERAL("exit_code"),xrtValueInt(Entry->iExitCode))&&
        xrtValueObjectSetNew(V,XRT_STR_LITERAL("signal"),xrtValueInt(Entry->iExitSignal))&&
        xrtValueObjectSetNew(V,XRT_STR_LITERAL("stop_reason"),xrtValueInt(Entry->iStopReason));
    if(Ok&&Complete&&Entry->eKind!=XWORK_TASK_PROCESS&&Entry->sResult) {
        Ok=xwork__output_bool(V,"result_truncated",Entry->bResultDropped)&&
            xwork__output_uint(V,"result_offset",Entry->uResultBaseOffset);
        size_t Len=strlen(Entry->sResult);
        size_t Limit=Context&&Context->iInlineBytes?Context->iInlineBytes:
            xwork__result_budget(Agent,"status",0u,1u);
        if(Len>Limit&&Agent->bAllowArtifactWrites&&!Entry->Output&&!Entry->sReportArtifact) {
            xvalue* Args=xrtValueObject();Entry->Output=xwork__process_output_create(Agent,Args,Context,true,false,NULL);xrtValueRelease(Args);
            if(Entry->Output){xworkProcessOutputWrite(Entry->Output,false,Entry->sResult,Len);xworkProcessOutputFinish(Entry->Output);}
        }
        if(Entry->Output) {
            xvalue* Output=xwork__output_snapshot(Entry->Output,false,false,1u);
            if(Output)Ok=xrtValueObjectSetNew(V,XRT_STR_LITERAL("result"),Output);else Ok=false;
        } else Ok=xwork__output_put(V,"result",Entry->sResult);
    }
    xrtMutexUnlock(Entry->pStateLock);if(!Ok){xrtValueRelease(V);V=NULL;}return V;
}

/* A running stream can still grow. Capture only terminal, owner-scoped
 * paths, never paths inferred from arbitrary text in an agent response.
 * The normal result finalizer verifies and hashes them outside task locks. */
static bool xwork__terminal_assets(xwork_agent *Agent, xwork_process_entry *Entry,
                                    xllm_session_result_ref *Ref)
{
    if (!Agent->pArtifactStore || !xwork__task_access(Agent, Entry)) return true;
    if (!xrtMutexLock(Entry->pStateLock)) return false;
    bool ok = Entry->eState >= XWORK_TASK_SUCCEEDED && !Entry->bReportSaveFailed;
    if (ok && Entry->report.uTaskId)
        ok = xwork__track_delivery(Ref, &Entry->report);
    if (ok && Entry->sReportArtifact) {
        char *path = xwork__result_locator(Agent, Entry->sReportArtifact);
        ok = xwork__track_asset(Ref, xwork__result_file_relative(path));
        free(path);
    }
    if (ok && Entry->Output && Entry->Output->Finished) {
        for (size_t i = 0; ok && i < 2u; ++i) {
            const char *locator = Entry->Output->Streams[i].Locator;
            if (locator) ok = xwork__track_asset(Ref, xwork__result_file_relative(locator));
        }
    }
    xrtMutexUnlock(Entry->pStateLock);
    return ok;
}

/* Acknowledge only a terminal snapshot actually returned to its owner.
 * The runtime lock serializes receipt eviction and host notice delivery. */
static void xwork__ack_report(xwork_agent* Agent,xwork_process_entry* Entry)
{
    /* Polling a process must not consume its explicitly requested notification. */
    if (!xwork__task_access(Agent, Entry) || Entry->eKind == XWORK_TASK_SCHEDULED ||
        (Entry->eKind == XWORK_TASK_PROCESS && Entry->sNotify && *Entry->sNotify)) return;
    xwork_runtime* Runtime=Agent->pRuntime;
    if(!xrtMutexLock(Runtime->pLock))return;
    if(xrtMutexLock(Entry->pStateLock)){
        if(!Entry->bNoticeTaken&&Entry->eState>=XWORK_TASK_SUCCEEDED){
            Entry->bReportRead=true;
            Entry->bNoticeTaken=true;
            xwork__task_record_event_locked(Entry,XWORK_TASK_EVENT_NOTICE_TAKEN);
        }
        xrtMutexUnlock(Entry->pStateLock);
    }
    xrtMutexUnlock(Runtime->pLock);
}

static bool xwork__informational_exit(char** Argv,size_t Argc);

static int32 xwork__process_monitor(void* User)
{
    xwork_process_entry* Entry=User;xprocessstatus Exit={0};
    (void)xrtProcessWait(Entry->pProcess);(void)xrtProcessStatus(Entry->pProcess,&Exit);
    /* A finished leader must not leave descendants holding its output pipes. */
    (void)xrtProcessKillTree(Entry->pProcess);
    xwork__process_log_capture_destroy(Entry->LogCapture);Entry->LogCapture=NULL;
    xworkProcessOutputFinish(Entry->Output);
    xvalue* Summary=xwork__output_snapshot(Entry->Output,false,false,1u);
    if(Summary){char* Json=xrtJsonStringify(Summary,false,NULL);Entry->OutputNotice=Json?xwork__strdup(Json):NULL;if(Json)xrtFree(Json);xrtValueRelease(Summary);}
    xrtMutexLock(Entry->pStateLock);
    xrtProcessDestroy(Entry->pProcess);Entry->pProcess=NULL;
    bool Held=Entry->bProcessOwnerHeld;Entry->bProcessOwnerHeld=false;
    xrtMutexUnlock(Entry->pStateLock);
    if(Held)Entry->OnProcessRelease(Entry->pProcessOwnerData,Entry->pProcessOwnerLease);
    xrtMutexLock(Entry->pStateLock);
    Entry->pProcessOwnerLease=NULL;Entry->bExitStatusValid=Exit.Kind!=XPROCESS_EXIT_NONE;
    Entry->iExitCode=Exit.Code;Entry->iExitSignal=Exit.Signal;Entry->iStopReason=Exit.Stop;
    Entry->bDone=true;Entry->bSuccess=Exit.Kind==XPROCESS_EXIT_CODE&&
        (!Exit.Code||(Exit.Code==1&&Entry->bInformationalExitOne));
    xwork_task_state State=Entry->bStopRequested?XWORK_TASK_CANCELLED:
        Exit.Kind==XPROCESS_EXIT_LOST||!Entry->bExitStatusValid?XWORK_TASK_LOST:
        Entry->bSuccess?XWORK_TASK_SUCCEEDED:XWORK_TASK_FAILED;
    xwork__task_set_state_locked(Entry,State);Entry->uExitedUs=xllmClockUs();
    xrtMutexUnlock(Entry->pStateLock);xwork__task_entry_release(Entry);return 0;
}

xwork_result xwork__tool_spawn(void* User,const xwork_tool_context* Context,
    const char* Arguments,xwork_tool_output* Output,xwork_error* Error)
{
    xwork_agent* Agent=User;xvalue* Args=xwork__json_parse_object(Arguments);
    char** Argv=NULL,**EnvStorage=NULL;size_t Argc=0,EnvCount=0,EnvStorageCount=0;
    xprocessenv* Env=NULL;char* Cwd=NULL;xwork_process_entry* Entry=NULL;xwork_result Result=XWORK_RESULT_ERROR;
    bool Valid=true,Merge=false,Started=false;uint64_t Remind=0;
    if(!Args)return xwork__tool_fail(Output,"invalid arguments: expected a JSON object");
    if(!xwork__parse_string_array(Args,"argv",&Argv,&Argc,256u)||!Argv){Result=xwork__tool_fail(Output,"argv must contain 1-256 strings");goto done;}
    Merge=xwork__json_bool(Args,"merge_stderr",false,&Valid);if(!Valid)goto invalid;
    const char* Notify=xwork__json_text(Args,"notify");if(Notify&&strlen(Notify)>500u)goto invalid;
    Remind=xwork__json_u64(Args,"remind_after_ms",0u,&Valid);if(!Valid||Remind>3600000u)goto invalid;
    const char* Logical=xwork__json_text(Args,"cwd");if(!Logical||!Logical[0])Logical=".";
    Cwd=xwork__resolve_path(Agent,Logical,Error);if(!Cwd)goto fail;
    xrtClearError();if(!xrtDirExists(Cwd)){if(!xrtGetError())xrtSetErrorInfo(XERR_NOT_FOUND,"xwork.process",0,"working directory does not exist");Result=xwork__tool_process_fail(Output,"spawn/cwd",Argv[0],Cwd,xrtGetError());goto done;}
    if(!xwork__build_env(Args,&Env,&EnvCount,&EnvStorage,&EnvStorageCount))goto done;
    Entry=xwork__process_add(Agent,Context,XWORK_TASK_PROCESS);if(!Entry){Result=xwork__tool_fail(Output,"managed task limit reached");goto done;}
    Entry->bInformationalExitOne=xwork__informational_exit(Argv,Argc);
    Entry->Output=xwork__process_output_create(Agent,Args,Context,true,Merge,Error);if(!Entry->Output)goto fail;
    if(Agent->OnProcessAcquire) {
        if(!Agent->OnProcessAcquire(Agent->pProcessOwnerData,&Entry->pProcessOwnerLease)){Result=xwork__tool_process_fail(Output,"spawn/resources",Argv[0],Cwd,xrtGetError());goto done;}
        Entry->OnProcessRelease=Agent->OnProcessRelease;Entry->pProcessOwnerData=Agent->pProcessOwnerData;Entry->bProcessOwnerHeld=true;
    }
    Entry->sCommand=xwork__argv_preview(Argv,Argc);Entry->sLabel=Entry->sCommand?xwork__strdup(Entry->sCommand):NULL;
    Entry->sNotify=Notify?xwork__strdup(Notify):NULL;Entry->uRemindAfterMs=Remind;
    if(!Entry->sCommand||!Entry->sLabel||(Notify&&!Entry->sNotify))goto done;
    /* Allocate the complete response before starting a process with effects. */
    xvalue* V=xwork__process_status_snapshot(Agent,Entry,false,Context);char* Json=NULL;
    if(V){xwork__output_put(V,"state","running");Json=xrtJsonStringify(V,false,NULL);}
    bool Prepared=Json&&xworkToolOutputSet(Output,true,Json);if(Json)xrtFree(Json);xrtValueRelease(V);if(!Prepared)goto done;
    xprocessconfig Config;xrtProcessConfigInit(&Config);xwork__apply_argv_config(&Config,Argv,Argc);
    Config.WorkDir=Cwd;Config.InheritEnv=true;Config.Env=Env;Config.EnvCount=EnvCount;Config.NewGroup=true;Config.HideWindow=true;
    Config.Stdin.Mode=XPROCESS_IO_PIPE;Config.Stdout.Mode=XPROCESS_IO_PIPE;Config.Stderr.Mode=Merge?XPROCESS_IO_MERGE:XPROCESS_IO_PIPE;
    xrtClearError();Entry->pProcess=xrtProcessSpawn(&Config);
    if(!Entry->pProcess){Result=xwork__tool_process_fail(Output,"spawn",Argv[0],Cwd,xrtGetError());goto done;}
    Entry->LogCapture=xwork__process_log_capture_create(Entry->pProcess,Entry->Output,!Merge);if(!Entry->LogCapture)goto done;
    xwork__atomic_store(&Entry->iReady,1);xwork__task_entry_ref(Entry);
    Entry->ProcessMonitor=xrtThreadCreate(xwork__process_monitor,Entry,0u);
    if(!Entry->ProcessMonitor){xwork__task_entry_release(Entry);goto done;}
    Started=true;Result=XWORK_RESULT_OK;goto done;
invalid:Result=xwork__tool_fail(Output,"invalid merge_stderr, notify or remind_after_ms");goto done;
fail:Result=xwork__tool_fail(Output,Error&&Error->sMessage[0]?Error->sMessage:"process output storage unavailable");
done:
    if(Entry&&!Started)xwork__process_remove_entry(Agent,Entry);
    xwork__task_entry_release(Entry);xwork__free_string_array(Argv,Argc);xwork__free_string_array(EnvStorage,EnvStorageCount);
    free(Env);free(Cwd);xrtValueRelease(Args);return Result;
}

static xwork_result xwork__tool_poll(void* User,const xwork_tool_context* Context,
    const char* Arguments,xwork_tool_output* Output,xwork_error* Error)
{
    xwork_agent* Agent=User;xvalue* Args=xwork__json_parse_object(Arguments);bool Valid=false;
    uint64_t Id=Args?xwork__json_u64(Args,"task_id",0u,&Valid):0; (void)Context;
    if(!Valid||!Id){xrtValueRelease(Args);return xwork__tool_fail(Output,"positive task_id is required");}
    bool Preview=xwork__json_bool(Args,"include_preview",false,&Valid);
    if(!Valid){xrtValueRelease(Args);return xwork__tool_fail(Output,"include_preview must be boolean");}
    xwork_process_entry* Entry=xwork__process_find(Agent,Id,NULL);xrtValueRelease(Args);
    if(!Entry)return xwork__tool_fail(Output,"unknown task_id");
    xvalue* V=xwork__process_status_snapshot(Agent,Entry,Preview,Context);char* Json=V?xrtJsonStringify(V,false,NULL):NULL;
    bool Ok=Json&&xworkToolOutputSet(Output,true,Json);
    if(Ok&&xwork__json_bool(V,"finished",false,NULL)) {
        Ok=xwork__terminal_assets(Agent,Entry,&Output->tSource);
        if(Ok)xwork__ack_report(Agent,Entry);
    }
    if(Json)xrtFree(Json);
    xrtValueRelease(V);
    xwork__task_entry_release(Entry);
    if(!Ok)xwork__set_error(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot build task status");
    return Ok?XWORK_RESULT_OK:XWORK_RESULT_ERROR;
}

/* Only recognize a documented informational 1 for direct invocations.
 * Never infer a shell pipeline's status or override explicit exit codes. */
static bool xwork__informational_exit(char** Argv,size_t Argc)
{
    const char* Name=Argv[0];
    for(const char* P=Name;*P;P++)if(*P=='/'||*P=='\\')Name=P+1;
    char Tool[16];size_t N=strlen(Name);
    if(N>=sizeof(Tool))return false;
    for(size_t I=0;I<=N;I++)Tool[I]=Name[I]>='A'&&Name[I]<='Z'?(char)(Name[I]+('a'-'A')):Name[I];
    if(N>4&&!strcmp(Tool+N-4,".exe"))Tool[N-4]=0;
    if(!strcmp(Tool,"grep")||!strcmp(Tool,"egrep")||!strcmp(Tool,"fgrep")||
       !strcmp(Tool,"rg")||!strcmp(Tool,"diff"))return true;
    if(strcmp(Tool,"git"))return false;
    size_t I=1;
    for(;I<Argc;I++) {
        if(!strcmp(Argv[I],"-C")||!strcmp(Argv[I],"-c")){I++;continue;}
        if(!strcmp(Argv[I],"--no-pager")||!strcmp(Argv[I],"--no-optional-locks"))continue;
        break;
    }
    if(I>=Argc)return false;
    if(!strcmp(Argv[I],"grep"))return true;
    if(strcmp(Argv[I],"diff"))return false;
    bool DiffStatus=false;
    for(I++;I<Argc&&strcmp(Argv[I],"--");I++) {
        if(!strcmp(Argv[I],"--check"))return false;
        if(!strcmp(Argv[I],"--exit-code")||!strcmp(Argv[I],"--quiet")||!strcmp(Argv[I],"--no-index"))DiffStatus=true;
    }
    return DiffStatus;
}

static xwork_result xwork__tool_exec(void* User,const xwork_tool_context* Context,
    const char* Arguments,xwork_tool_output* Output,xwork_error* Error)
{
    xwork_agent* Agent=User;xvalue* Args=xwork__json_parse_object(Arguments);
    char** Argv=NULL,**EnvStorage=NULL;size_t Argc=0,EnvCount=0,EnvStorageCount=0;
    xprocessenv* Env=NULL;char* Cwd=NULL;xwork_process_output* Capture=NULL;xwork_result Result=XWORK_RESULT_ERROR;
    bool Valid=true,Merge=false,Expected=false;void* Lease=NULL;bool Held=false;xprocessresult Process={0};
    if(!Args)return xwork__tool_fail(Output,"invalid arguments: expected a JSON object");
    if(!xwork__parse_string_array(Args,"argv",&Argv,&Argc,256u)||!Argv){Result=xwork__tool_fail(Output,"argv must contain 1-256 strings");goto done;}
    uint64_t Timeout=xwork__json_u64(Args,"timeout_ms",Agent->uCommandTimeoutMs,&Valid);
    if(!Valid||!Timeout||Timeout>3600000u){Result=xwork__tool_fail(Output,"timeout_ms must be between 1 and 3600000");goto done;}
    Merge=xwork__json_bool(Args,"merge_stderr",false,&Valid);if(!Valid){Result=xwork__tool_fail(Output,"merge_stderr must be boolean");goto done;}
    xvalue* Codes=xwork__json_get(Args,"expected_exit_codes");
    if(Codes) {
        if(xrtValueType(Codes)!=XVALUE_ARRAY||!xrtValueCount(Codes)||xrtValueCount(Codes)>32u)goto invalid_codes;
        for(size_t i=0;i<xrtValueCount(Codes);i++){int64_t Code=0;if(!xrtValueGetInt(xrtValueArrayGet(Codes,i),&Code)||Code<INT32_MIN||Code>INT32_MAX)goto invalid_codes;}
    }
    const char* Logical=xwork__json_text(Args,"cwd");if(!Logical||!Logical[0])Logical=".";
    Cwd=xwork__resolve_path(Agent,Logical,Error);if(!Cwd)goto storage_error;
    xrtClearError();if(!xrtDirExists(Cwd)){if(!xrtGetError())xrtSetErrorInfo(XERR_NOT_FOUND,"xwork.process",0,"working directory does not exist");Result=xwork__tool_process_fail(Output,"exec/cwd",Argv[0],Cwd,xrtGetError());goto done;}
    if(!xwork__build_env(Args,&Env,&EnvCount,&EnvStorage,&EnvStorageCount))goto done;
    Capture=xwork__process_output_create(Agent,Args,Context,false,Merge,Error);if(!Capture)goto storage_error;
    xprocessconfig Config;xrtProcessConfigInit(&Config);xwork__apply_argv_config(&Config,Argv,Argc);
    Config.WorkDir=Cwd;Config.InheritEnv=true;Config.Env=Env;Config.EnvCount=EnvCount;Config.NewGroup=true;Config.HideWindow=true;
    Config.Stdin.Mode=XPROCESS_IO_NULL;Config.Stdout.Mode=XPROCESS_IO_PIPE;Config.Stderr.Mode=Merge?XPROCESS_IO_MERGE:XPROCESS_IO_PIPE;
    xprocessrunoptions Options;xrtProcessRunOptionsInit(&Options);
    uint64_t Scope=Context&&Context->uDeadline?Context->uDeadline:xwork__active_deadline(Agent);
    uint64_t Deadline=xllmDeadlineAfterUs(Timeout*UINT64_C(1000));if(Scope!=XLLM_DEADLINE_NEVER&&Scope<Deadline)Deadline=Scope;
    Options.Timeout=xllmDeadlineWaitMs(Deadline);Options.Cancel=Context&&Context->pCancel?Context->pCancel:xwork__active_cancel(Agent);
    Options.StdoutLimit=Options.StderrLimit=0;Options.Overflow=XPROCESS_OVERFLOW_KEEP_FIRST;
    Options.Output=xwork__process_run_output;Options.UserData=Capture;
    if(Agent->OnProcessAcquire){if(!Agent->OnProcessAcquire(Agent->pProcessOwnerData,&Lease)){Result=xwork__tool_process_fail(Output,"exec/resources",Argv[0],Cwd,xrtGetError());goto done;}Held=true;}
    xrtClearError();bool Ran=xrtProcessRun(&Config,&Options,&Process);
    /* Format the native cause before closing output files can replace the
     * thread's error. Retaining partial logs must not hide the launch error. */
    if(!Ran)Result=xwork__tool_process_fail(Output,"exec/start-or-capture",Argv[0],Cwd,xrtGetError());
    /* Reserve the originals before releasing the active writer lease.
     * Explicit workspace destinations remain under the user's control. */
    if (Capture->Run && Agent->pArtifactStore) {
        xfile Pin = xwork__output_file(Capture->Run, ".retained", true);
        if (!Pin || !xrtClose(Pin)) {
            for (size_t i = 0; i < 2u; ++i) {
                xwork_output_stream *Stream = &Capture->Streams[i];
                if (Stream->Explicit) continue;
                free(Stream->Locator); Stream->Locator=NULL;
                free(Stream->Path); Stream->Path=NULL;
                Stream->Lost=true;
            }
            xwork__output_error(Capture, "retention_failed");
        }
    }
    xworkProcessOutputFinish(Capture);
    if(!Ran){
        if(xrtMutexLock(Capture->Lock)) {xwork__output_error(Capture,"process_capture_failed");xrtMutexUnlock(Capture->Lock);}
        xvalue* Partial=xwork__output_snapshot(Capture,true,true,xwork__process_preview_budget(Agent,Context));
        char* Json=Partial?xrtJsonStringify(Partial,false,NULL):NULL;
        if(Json){xwork_buf Detail={0};
            if(xwork__buf_append_cstr(&Detail,Output->sContent?Output->sContent:"")&&
            xwork__buf_append_char(&Detail,'\n')&&xwork__buf_append_cstr(&Detail,Json))
                (void)xworkToolOutputSet(Output,false,Detail.pData);
            xwork__buf_unit(&Detail);xrtFree(Json);}
        xrtValueRelease(Partial);goto done;
    }
    Expected=Process.Wait==XWAIT_OK&&Process.Status.Kind==XPROCESS_EXIT_CODE;
    if(Expected&&Codes) {Expected=false;for(size_t i=0;i<xrtValueCount(Codes);i++){int64_t Code=0;xrtValueGetInt(xrtValueArrayGet(Codes,i),&Code);if(Code==Process.Status.Code)Expected=true;}}
    else if(Expected)Expected=Process.Status.Code==0||
        (Process.Status.Code==1&&xwork__informational_exit(Argv,Argc));
    xvalue* V=xwork__output_snapshot(Capture,true,!Expected,
                                    xwork__process_preview_budget(Agent,Context));
    char* Json=NULL;
    bool Built=V&&xrtValueObjectSetNew(V,XRT_STR_LITERAL("exit_code"),xrtValueInt(Process.Status.Code))&&
        xrtValueObjectSetNew(V,XRT_STR_LITERAL("signal"),xrtValueInt(Process.Status.Signal))&&
        xwork__output_uint(V,"duration_ms",Process.Duration)&&xwork__output_bool(V,"exit_expected",Expected)&&
        xwork__output_put(V,"state",Process.Wait==XWAIT_CANCELLED?"cancelled":Process.Wait==XWAIT_TIMEOUT?"timed_out":Expected?"succeeded":"failed");
    if(Built)Json=xrtJsonStringify(V,false,NULL);
    /* A log quota or IO warning must not replay effects or trip loop_guard. */
    if(Json&&xworkToolOutputSet(Output,Expected,Json))Result=XWORK_RESULT_OK;
    if(Json)xrtFree(Json);
    xrtValueRelease(V);
    /* Preserve partial output in the tool receipt even on scope cancellation. */
    if(Process.Wait==XWAIT_CANCELLED){xwork__set_error(Error,XWORK_ERROR_CANCELLED,"agent operation cancelled during execution");Result=XWORK_RESULT_CANCELLED;}
    else if(Process.Wait==XWAIT_TIMEOUT&&Scope!=XLLM_DEADLINE_NEVER&&xllmDeadlineExpired(Scope)){
        xwork__set_error(Error,XWORK_ERROR_TIMEOUT,"agent operation deadline exceeded during execution");Result=XWORK_RESULT_TIMEOUT;
    }
    goto done;
invalid_codes:Result=xwork__tool_fail(Output,"expected_exit_codes must contain 1-32 signed 32-bit integers");goto done;
storage_error:Result=xwork__tool_fail(Output,Error&&Error->sMessage[0]?Error->sMessage:"process output storage unavailable");
done:
    if (Capture && Capture->Finished && Agent->pArtifactStore && Output->sContent) {
        for (size_t i = 0; i < 2u; ++i) {
            const char *Locator = Capture->Streams[i].Locator;
            const char *Key = xwork__result_file_relative(Locator);
            if (Key && strstr(Output->sContent, Locator) && !xwork__track_asset(&Output->tSource, Key)) {
                xwork__set_error(Error,XWORK_ERROR_OUT_OF_MEMORY,"cannot bind process output");
                Result=XWORK_RESULT_ERROR;
                break;
            }
        }
    }
    if(Held)Agent->OnProcessRelease(Agent->pProcessOwnerData,Lease);
    xrtProcessResultUnit(&Process);xworkProcessOutputDestroy(Capture);
    xwork__free_string_array(Argv,Argc);xwork__free_string_array(EnvStorage,EnvStorageCount);
    free(Env);free(Cwd);xrtValueRelease(Args);return Result;
}

static xwork_result xwork__tool_stdin(void *pUserData, const xwork_tool_context *pContext,
                                      const char *sArgumentsJson, xwork_tool_output *pOutput,
                                      xwork_error *pError)
{
    xwork_agent *pAgent = (xwork_agent *)pUserData;
    xvalue *tArgs = xwork__json_parse_object(sArgumentsJson);
    uint64_t uId;
    const char *sInput;
    bool bValid;
    bool bNewline;
    bool bClose;
    xwork_process_entry *pEntry = NULL;
    xprocess *Process = NULL;
    xwork_buf tInput = {0};
    xwork_buf tOutput = {0};
    int64_t iWritten = 0;
    xwork_result eResult = XWORK_RESULT_ERROR;
    (void)pContext;
    if (!tArgs)
        return xwork__tool_fail(pOutput, "invalid arguments: expected a JSON object");
    uId = xwork__json_u64(tArgs, "task_id", 0u, &bValid);
    if (!bValid || !uId)
    {
        eResult = xwork__tool_fail(pOutput, "positive task_id is required");
        goto cleanup;
    }
    sInput = xwork__json_text(tArgs, "input");
    bNewline = xwork__json_bool(tArgs, "append_newline", false, &bValid);
    if (!bValid)
    {
        eResult = xwork__tool_fail(pOutput, "append_newline must be boolean");
        goto cleanup;
    }
    bClose = xwork__json_bool(tArgs, "close_stdin", false, &bValid);
    if (!bValid)
    {
        eResult = xwork__tool_fail(pOutput, "close_stdin must be boolean");
        goto cleanup;
    }
    if (!sInput && !bClose)
    {
        eResult = xwork__tool_fail(pOutput, "input or close_stdin=true is required");
        goto cleanup;
    }
    pEntry = xwork__process_find(pAgent, uId, NULL);
    if (!pEntry)
    {
        eResult = xwork__tool_fail(pOutput, "unknown or released task_id");
        goto cleanup;
    }
    if (pEntry->eKind != XWORK_TASK_PROCESS)
    {
        eResult = xwork__tool_fail(pOutput, "stdin applies to process tasks only");
        goto cleanup;
    }
    xrtMutexLock(pEntry->pStateLock);
    Process = pEntry->pProcess ? xrtProcessRef(pEntry->pProcess) : NULL;
    xrtMutexUnlock(pEntry->pStateLock);
    if (!xwork__process_running(Process))
    {
        eResult = xwork__tool_fail(pOutput, "process has already exited");
        goto cleanup;
    }
    if (pEntry->bStdinClosed)
    {
        eResult = xwork__tool_fail(pOutput, "process stdin is already closed");
        goto cleanup;
    }
    if (sInput && (sInput[0] || bNewline))
    {
        if (!xwork__buf_append_cstr(&tInput, sInput) ||
            (bNewline && !xwork__buf_append_char(&tInput, '\n')))
            goto oom;
        iWritten = xrtProcessWrite(Process, tInput.pData, tInput.iLen);
        if (iWritten < 0 || (size_t)iWritten != tInput.iLen)
        {
            eResult = xwork__tool_fail(pOutput, "failed to write complete input to process");
            goto cleanup;
        }
    }
    if (bClose)
    {
        if (!xrtProcessClose(Process, XPROCESS_STDIN))
        {
            eResult = xwork__tool_fail(pOutput, "failed to close process stdin");
            goto cleanup;
        }
        pEntry->bStdinClosed = true;
    }
    if (!xwork__buf_appendf(&tOutput, "task_id: %llu\nwrote: %lld bytes\nstdin: %s\n",
                            (unsigned long long)uId, (long long)iWritten,
                            pEntry->bStdinClosed ? "closed" : "open") ||
        !xworkToolOutputSet(pOutput, true, tOutput.pData))
        goto oom;
    eResult = XWORK_RESULT_OK;
    goto cleanup;
oom:
    xwork__set_error(pError, XWORK_ERROR_OUT_OF_MEMORY, "failed to prepare managed process input");
cleanup:
    if (Process)
        xrtProcessDestroy(Process);
    xwork__task_entry_release(pEntry);
    if (tArgs)
        xrtValueRelease(tArgs);
    xwork__buf_unit(&tInput);
    xwork__buf_unit(&tOutput);
    return eResult;
}

static xwork_result xwork__tool_stop(void *pUserData, const xwork_tool_context *pContext,
                                     const char *sArgumentsJson, xwork_tool_output *pOutput,
                                     xwork_error *pError)
{
    xwork_agent *pAgent = (xwork_agent *)pUserData;
    xvalue *tArgs = xwork__json_parse_object(sArgumentsJson);
    uint64_t uId;
    uint64_t uWaitMs;
    const char *sMode;
    bool bValid;
    bool bRelease;
    bool bRequested = true;
    bool bRequestAgent = false;
    bool bRunning;
    xerror *pStopError = NULL;
    xwork_process_entry *pEntry = NULL;
    xwork_buf tOutput = {0};
    xwork_result eResult = XWORK_RESULT_ERROR;
    if (!tArgs)
        return xwork__tool_fail(pOutput, "invalid arguments: expected a JSON object");
    uId = xwork__json_u64(tArgs, "task_id", 0u, &bValid);
    if (!bValid || !uId)
    {
        eResult = xwork__tool_fail(pOutput, "positive task_id is required");
        goto cleanup;
    }
    sMode = xwork__json_text(tArgs, "mode");
    if (!sMode || !sMode[0])
        sMode = "terminate";
    if (strcmp(sMode, "interrupt") != 0 && strcmp(sMode, "terminate") != 0 &&
        strcmp(sMode, "kill") != 0 && strcmp(sMode, "kill_tree") != 0)
    {
        eResult =
            xwork__tool_fail(pOutput, "mode must be interrupt, terminate, kill, or kill_tree");
        goto cleanup;
    }
    uWaitMs = xwork__json_u64(tArgs, "wait_ms", 3000u, &bValid);
    if (!bValid || uWaitMs > 30000u)
    {
        eResult = xwork__tool_fail(pOutput, "wait_ms must be between 0 and 30000");
        goto cleanup;
    }
    bRelease = xwork__json_bool(tArgs, "release", false, &bValid);
    if (!bValid)
    {
        eResult = xwork__tool_fail(pOutput, "release must be boolean");
        goto cleanup;
    }
    pEntry = xwork__process_find(pAgent, uId, NULL);
    if (!pEntry)
    {
        eResult = xwork__tool_fail(pOutput, "unknown or released task_id");
        goto cleanup;
    }
    if (!pEntry->pStateLock || !xrtMutexLock(pEntry->pStateLock))
    {
        eResult = xwork__tool_fail(pOutput, "task state is unavailable");
        goto cleanup;
    }
    xwork__task_refresh_locked(pEntry);
    if (pEntry->eState == XWORK_TASK_PENDING || pEntry->eState == XWORK_TASK_RUNNING)
    {
        if (pEntry->eKind == XWORK_TASK_PROCESS)
        {
            xrtClearError();
            bRequested = xwork__task_stop_process_locked(pEntry, sMode);
            if (!bRequested)
            {
                pStopError = xrtErrorRef(xrtGetError());
                xwork__task_refresh_locked(pEntry);
                bRequested =
                    pEntry->eState >= XWORK_TASK_SUCCEEDED && pEntry->eState <= XWORK_TASK_LOST;
            }
        }
        else
        {
            xwork__task_mark_stop_locked(pEntry);
            bRequestAgent = pEntry->eKind == XWORK_TASK_AGENT;
            if (pEntry->eKind == XWORK_TASK_SCHEDULED)
            {
                pEntry->bDone = true;
                xwork__task_set_state_locked(pEntry, XWORK_TASK_CANCELLED);
            }
        }
    }
    (void)xrtMutexUnlock(pEntry->pStateLock);
    if (bRequestAgent && pEntry->pChildCancel)
        (void)xrtCancelRequest(pEntry->pChildCancel);
    if (!bRequested)
    {
        eResult = xwork__tool_process_fail(pOutput, sMode, NULL, NULL, pStopError);
        goto cleanup;
    }
    if (uWaitMs && xwork__task_entry_running(pEntry))
    {
        (void)xwork__wait_task(pAgent, pEntry, uWaitMs);
    }
    if (!xwork__append_process_status(pAgent, &tOutput, pEntry, pContext, &bRunning))
        goto oom;
    if (!xworkToolOutputSet(pOutput, !bRunning, tOutput.pData))
        goto oom;
    if (!bRunning && !xwork__terminal_assets(pAgent, pEntry, &pOutput->tSource))
        goto oom;
    if (!bRunning)
        xwork__ack_report(pAgent, pEntry);
    if (bRelease && !bRunning)
        xwork__process_remove_entry(pAgent, pEntry);
    eResult = XWORK_RESULT_OK;
    goto cleanup;
oom:
    xwork__set_error(pError, XWORK_ERROR_OUT_OF_MEMORY, "failed to stop or report managed process");
cleanup:
    xrtErrorFree(pStopError);
    xwork__task_entry_release(pEntry);
    if (tArgs)
        xrtValueRelease(tArgs);
    xwork__buf_unit(&tOutput);
    return eResult;
}

static xwork_result xwork__tool_wait(void *pUserData, const xwork_tool_context *pContext,
                                     const char *sArgumentsJson, xwork_tool_output *pOutput,
                                     xwork_error *pError)
{
    xwork_agent *pAgent = (xwork_agent *)pUserData;
    xvalue *tArgs = xwork__json_parse_object(sArgumentsJson);
    const char *sMode;
    xvalue *tIds;
    bool bValid;
    bool bAll;
    uint64_t uTimeoutMs;
    uint64_t *puIds = NULL;
    xllm_session_result_ref assets = {0};
    size_t iIdCount = 0u;
    size_t i;
    xwork_buf tOutput = {0};
    xwork_result eResult = XWORK_RESULT_ERROR;
    if (!tArgs)
        return xwork__tool_fail(pOutput, "invalid arguments: expected a JSON object");
    tIds = xwork__json_get(tArgs, "task_ids");
    if (!tIds || xrtValueType(tIds) != XVALUE_ARRAY || (iIdCount = xrtValueCount(tIds)) == 0u ||
        iIdCount > 32u)
    {
        eResult = xwork__tool_fail(pOutput, "task_ids must be an array of 1-32 integers");
        goto cleanup;
    }
    puIds = (uint64_t *)calloc(iIdCount, sizeof(*puIds));
    if (!puIds)
        goto oom;
    for (i = 0u; i < iIdCount; ++i)
    {
        int64_t iId = 0;
        xvalue *pItem = xrtValueArrayGet(tIds, i);
        if (!pItem || !xrtValueGetInt(pItem, &iId) || iId < 1)
        {
            eResult = xwork__tool_fail(pOutput, "task_ids must contain positive integers");
            goto cleanup;
        }
        puIds[i] = (uint64_t)iId;
        {
            xwork_process_entry *pCheck = xwork__process_find(pAgent, puIds[i], NULL);
            if (pCheck)
                xwork__task_entry_release(pCheck);
            if (!pCheck)
            {
                xwork_buf tBad = {0};
                if (xwork__buf_appendf(&tBad, "unknown or released task_id %llu",
                                       (unsigned long long)puIds[i]) &&
                    tBad.pData)
                {
                    eResult = xwork__tool_fail(pOutput, tBad.pData);
                }
                else
                {
                    eResult = xwork__tool_fail(pOutput, "unknown or released task_id");
                }
                xwork__buf_unit(&tBad);
                goto cleanup;
            }
        }
    }
    sMode = xwork__json_text(tArgs, "mode");
    if (!sMode || !sMode[0])
        sMode = "any";
    if (strcmp(sMode, "any") != 0 && strcmp(sMode, "all") != 0)
    {
        eResult = xwork__tool_fail(pOutput, "mode must be any or all");
        goto cleanup;
    }
    bAll = strcmp(sMode, "all") == 0;
    uTimeoutMs = xwork__json_u64(tArgs, "timeout_ms", 120000u, &bValid);
    if (!bValid || uTimeoutMs > 600000u)
    {
        eResult = xwork__tool_fail(pOutput, "timeout_ms must be between 0 and 600000");
        goto cleanup;
    }
    bool Ready = xwork__process_wait_all_ready(pAgent, puIds, iIdCount, bAll, (uint32_t)uTimeoutMs);
    xvalue *Envelope = xrtValueObject();
    xvalue *Items = xrtValueArray();
    if (!Envelope || !Items)
    {
        xrtValueRelease(Envelope);
        xrtValueRelease(Items);
        goto oom;
    }
    bool Finished[32] = {false};
    bool Built = true;
    for (i = 0; i < iIdCount; i++)
    {
        xwork_process_entry *Entry = xwork__process_find(pAgent, puIds[i], NULL);
        xvalue *Item = Entry ? xwork__process_status_snapshot(pAgent, Entry, false, pContext) : NULL;
        Finished[i] = Item && xwork__json_bool(Item, "finished", false, NULL);
        if (Finished[i] && !xwork__terminal_assets(pAgent, Entry, &assets)) {
            xrtValueRelease(Item);
            Item = NULL;
        }
        xwork__task_entry_release(Entry);
        if (!Item || !xrtValueArrayAppendNew(Items, Item))
        {
            Built = false;
            break;
        }
    }
    if (Built)
    {
        Built = xrtValueObjectSetNew(Envelope, XRT_STR_LITERAL("tasks"), Items);
        Items = NULL;
    }
    if (Built)
        Built = xwork__output_bool(Envelope, "ready", Ready);
    char *Json = Built ? xrtJsonStringify(Envelope, false, NULL) : NULL;
    bool Written = Json && xworkToolOutputSet(pOutput, true, Json);
    if (Json)
        xrtFree(Json);
    xrtValueRelease(Items);
    xrtValueRelease(Envelope);
    if (!Written)
        goto oom;
    pOutput->tSource = assets;
    memset(&assets, 0, sizeof(assets));
    for (i = 0; i < iIdCount; ++i)
    {
        if (!Finished[i]) continue;
        xwork_process_entry *Entry = xwork__process_find(pAgent, puIds[i], NULL);
        if (Entry) xwork__ack_report(pAgent, Entry);
        xwork__task_entry_release(Entry);
    }
    eResult = XWORK_RESULT_OK;
    goto cleanup;
oom:
    xwork__set_error(pError, XWORK_ERROR_OUT_OF_MEMORY, "failed to build wait output");
cleanup:
    xwork__result_ref_unit(&assets);
    free(puIds);
    if (tArgs)
        xrtValueRelease(tArgs);
    xwork__buf_unit(&tOutput);
    return eResult;
}

bool xworkAgentRegisterBuiltinReadOnlyTools(xwork_agent *pAgent, xwork_error *pError)
{
    static const xwork_tool_definition arrTools[] = {
        {"read",
         "Read files within the host-selected filesystem scope, explicit mounted @alias/ paths, or "
         "read-only @results/ files. Full access permits native paths outside the workspace. A "
         "relative path resolves under the workspace. Use mounted memory paths exactly as supplied "
         "in the system prompt. Common path formatting mistakes and uniquely matching missing "
         "memory topics are corrected only after verifying the target exists. Text is paged by "
         "start_line/max_lines and max_bytes (adaptive 4096-12288; @N labels mark byte offsets). Continue from "
         "the exact offset in a truncated result; offset takes precedence over start_line. Images "
         "are attached for vision models. Never assume a partial page is the whole file.",
         "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"start_line\":{"
         "\"type\":\"integer\",\"minimum\":1},\"refresh\":{\"type\":\"boolean\","
         "\"description\":\"Return full text again when explicitly asked to recheck memory.\"},"
         "\"max_lines\":{\"type\":\"integer\",\"minimum\":1,"
         "\"maximum\":10000},\"max_bytes\":{\"type\":\"integer\",\"minimum\":256,\"maximum\":12288},"
         "\"encoding\":{\"type\":\"string\",\"description\":\"auto (default), utf-8, utf-16le, "
         "utf-16be, utf-32le, utf-32be, gbk, cp936; Windows also oem, ansi\"},"
         "\"offset\":{\"type\":\"integer\",\"minimum\":0}},\"required\":[\"path\"],"
         "\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_READ_ONLY, xwork__tool_read, NULL, NULL, NULL, NULL, 0u, NULL,
         NULL, false, NULL, 1u},
    };
    size_t i;
    xwork_tool_definition tTool;
    if (!pAgent)
    {
        xwork__set_error(pError, XWORK_ERROR_INVALID_ARGUMENT, "agent is null");
        return false;
    }
    for (i = 0u; i < sizeof(arrTools) / sizeof(arrTools[0]); ++i)
    {
        char Description[1024];
        tTool = arrTools[i];
        if (pAgent->uMaxParallelTools > 1u)
        {
            unsigned Width = pAgent->uMaxParallelTools < 4u ? pAgent->uMaxParallelTools : 4u;
            int Length = snprintf(Description, sizeof(Description),
                "%s When parallel tools are enabled, group up to %u read calls for independent files.",
                tTool.sDescription, Width);
            if (Length < 0 || (size_t)Length >= sizeof(Description))
            {
                xwork__set_error(pError, XWORK_ERROR_LIMIT, "read tool description is too long");
                return false;
            }
            tTool.sDescription = Description;
        }
        tTool.pUserData = pAgent;
        tTool.sSource = "builtin";
        tTool.OnDescribePermissions = xwork__describe_builtin_permissions;
        if (!xworkAgentRegisterTool(pAgent, &tTool, pError))
            return false;
        {
            xwork_tool_concurrency_config tConcurrency;
            xworkToolConcurrencyConfigInit(&tConcurrency);
            tConcurrency.sToolName = tTool.sName;
            tConcurrency.bParallelSafe = true;
            if (!xworkAgentConfigureToolConcurrency(pAgent, &tConcurrency, pError))
                return false;
        }
    }
    return xwork__register_explore_tools(pAgent, pError);
}

bool xworkAgentRegisterBuiltinTools(xwork_agent *pAgent, xwork_error *pError)
{
    static const xwork_tool_definition arrTools[] = {
        {"write",
         "Create, overwrite, or append text in the original encoding. Parent directories are created "
         "automatically and reported. Prefer edit for small changes.",
         "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"encoding\":{\"type\":\"string\","
         "\"description\":\"Preserve BOM/UTF-8 by default. For other text verify with read then specify gbk, utf-16le/be, utf-32le/be or Windows ansi/oem.\"},\"content\":{"
         "\"type\":\"string\"},\"mode\":{\"type\":\"string\",\"enum\":[\"overwrite\",\"create\","
         "\"append\"]}},\"required\":[\"path\",\"content\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_WORKSPACE_WRITE, xwork__tool_write, NULL, NULL, NULL, NULL, 0u,
         NULL, NULL, false, NULL, 1u},
        {"edit",
         "Apply exact text edits to one file in a single atomic pass. Each old_text must match the "
         "original file uniquely (or set replace_all); 0 or multiple matches return candidate "
         "context lines for self-correction.",
         "{\"type\":\"object\",\"properties\":{\"path\":{\"type\":\"string\"},\"encoding\":{\"type\":\"string\","
         "\"description\":\"Preserve BOM/UTF-8 by default. For other text verify with read then specify gbk, utf-16le/be, utf-32le/be or Windows ansi/oem.\"},\"edits\":{\"type\":"
         "\"array\",\"minItems\":1,\"maxItems\":64,\"items\":{\"type\":\"object\",\"properties\":{"
         "\"old_text\":{\"type\":\"string\"},\"new_text\":{\"type\":\"string\"},\"replace_all\":{"
         "\"type\":\"boolean\"}},\"required\":[\"old_text\",\"new_text\"],\"additionalProperties\":"
         "false}}},\"required\":[\"path\",\"edits\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_WORKSPACE_WRITE, xwork__tool_edit, NULL, NULL, NULL, NULL, 0u,
         NULL, NULL, false, NULL, 1u},
        {"spawn",
         "Start a background process. Returns task_id and complete stdout/stderr log paths "
         "immediately. Use status/wait for completion and read/grep for output; resources are "
         "released automatically. Optional max_output_bytes only narrows the final status preview.",
         "{\"type\":\"object\",\"properties\":{\"argv\":{\"type\":\"array\",\"minItems\":1,"
         "\"maxItems\":256,\"items\":{\"type\":\"string\"}},\"cwd\":{\"type\":\"string\"},\"env\":{"
         "\"type\":\"array\",\"maxItems\":128,\"items\":{\"type\":\"string\"}},\"merge_stderr\":{"
         "\"type\":\"boolean\"},\"notify\":{\"type\":\"string\",\"maxLength\":500},\"remind_after_"
         "ms\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":3600000},\"stdout_path\":{\"type\":"
         "\"string\"},\"stderr_path\":{\"type\":\"string\"},\"max_output_bytes\":{\"type\":"
         "\"integer\",\"minimum\":1,\"maximum\":1073741824}},\"required\":[\"argv\"],"
         "\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_PROCESS, xwork__tool_spawn, NULL, NULL, NULL, NULL, 0u, NULL, NULL,
         false, NULL, 1u},
        {"status",
         "Get task status and output paths. Set include_preview for a final preview. Read/grep the files; output reads do not consume "
         "it.",
         "{\"type\":\"object\",\"properties\":{\"task_id\":{\"type\":\"integer\",\"minimum\":1},\"include_preview\":{\"type\":\"boolean\"}},"
         "\"required\":[\"task_id\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_READ_ONLY, xwork__tool_poll, NULL, NULL, NULL, NULL, 0u, NULL,
         NULL, false, NULL, 1u},
        {"wait",
         "Block until any (default) or all of the given tasks exit, returning their new output and "
         "exit status. An expired timeout returns early with still-running states.",
         "{\"type\":\"object\",\"properties\":{\"task_ids\":{\"type\":\"array\",\"minItems\":1,"
         "\"maxItems\":32,\"items\":{\"type\":\"integer\",\"minimum\":1}},\"mode\":{\"type\":"
         "\"string\",\"enum\":[\"any\",\"all\"]},\"timeout_ms\":{\"type\":\"integer\",\"minimum\":"
         "0,\"maximum\":600000}},\"required\":[\"task_ids\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_READ_ONLY, xwork__tool_wait, NULL, NULL, NULL, NULL, 0u, NULL,
         NULL, false, NULL, 1u},
        {"stdin",
         "Write text to a process task's stdin, optionally appending a newline and/or closing "
         "stdin.",
         "{\"type\":\"object\",\"properties\":{\"task_id\":{\"type\":\"integer\",\"minimum\":1},"
         "\"input\":{\"type\":\"string\"},\"append_newline\":{\"type\":\"boolean\"},\"close_"
         "stdin\":{\"type\":\"boolean\"}},\"required\":[\"task_id\"],\"additionalProperties\":"
         "false}",
         true, XWORK_TOOL_EFFECT_PROCESS, xwork__tool_stdin, NULL, NULL, NULL, NULL, 0u, NULL, NULL,
         false, NULL, 1u},
        {"stop",
         "Stop a task. Modes interrupt/terminate/kill/kill_tree apply to processes; a subagent is "
         "cancelled cooperatively. Success means the task actually stopped.",
         "{\"type\":\"object\",\"properties\":{\"task_id\":{\"type\":\"integer\",\"minimum\":1},"
         "\"mode\":{\"type\":\"string\",\"enum\":[\"interrupt\",\"terminate\",\"kill\",\"kill_"
         "tree\"]},\"wait_ms\":{\"type\":\"integer\",\"minimum\":0,\"maximum\":30000}},"
         "\"required\":[\"task_id\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_PROCESS, xwork__tool_stop, NULL, NULL, NULL, NULL, 0u, NULL, NULL,
         false, NULL, 1u},
        {"exec",
         "Run argv directly to completion. Returns exit status and short stdout/stderr; long "
         "output is saved to files for read/grep. Omit max_output_bytes normally: it only reduces "
         "the shared preview, never the log. Read more at path and next_offset. "
         "Optional output paths are exclusive, relative to "
         "cwd. Capture failure does not mean the command did not run.",
         "{\"type\":\"object\",\"properties\":{\"argv\":{\"type\":\"array\",\"minItems\":1,"
         "\"maxItems\":256,\"items\":{\"type\":\"string\"}},\"cwd\":{\"type\":\"string\"},\"env\":{"
         "\"type\":\"array\",\"maxItems\":128,\"items\":{\"type\":\"string\"}},\"timeout_ms\":{"
         "\"type\":\"integer\",\"minimum\":1,\"maximum\":3600000},\"merge_stderr\":{\"type\":"
         "\"boolean\"},\"expected_exit_codes\":{\"type\":\"array\",\"minItems\":1,\"maxItems\":32,"
         "\"items\":{\"type\":\"integer\",\"minimum\":-2147483648,\"maximum\":2147483647}},"
         "\"stdout_path\":{\"type\":\"string\"},\"stderr_path\":{\"type\":\"string\"},\"max_output_"
         "bytes\":{\"type\":\"integer\",\"minimum\":1,\"maximum\":1073741824}},\"required\":["
         "\"argv\"],\"additionalProperties\":false}",
         true, XWORK_TOOL_EFFECT_PROCESS, xwork__tool_exec, NULL, NULL, NULL, NULL, 0u, NULL, NULL,
         false, NULL, 1u}};
    size_t i;
    xwork_tool_definition tTool;
    if (!pAgent)
    {
        xwork__set_error(pError, XWORK_ERROR_INVALID_ARGUMENT, "agent is null");
        return false;
    }
    if (!xworkAgentRegisterBuiltinReadOnlyTools(pAgent, pError))
        return false;
    for (i = 0u; i < sizeof(arrTools) / sizeof(arrTools[0]); ++i)
    {
        tTool = arrTools[i];
        tTool.pUserData = pAgent;
        tTool.sSource = "builtin";
        tTool.OnDescribePermissions = xwork__describe_builtin_permissions;
        if (!xworkAgentRegisterTool(pAgent, &tTool, pError))
            return false;
        {
            xwork_tool_concurrency_config tConcurrency;
            xworkToolConcurrencyConfigInit(&tConcurrency);
            tConcurrency.sToolName = tTool.sName;
            tConcurrency.bParallelSafe = true;
            if (!xworkAgentConfigureToolConcurrency(pAgent, &tConcurrency, pError))
                return false;
        }
    }
    if (xwork__runtime_mcp_enabled_count(pAgent->pRuntime) != 0u &&
        !xworkAgentRegisterMcpDiscoveryTools(pAgent, pError))
        return false;
    return true;
}
