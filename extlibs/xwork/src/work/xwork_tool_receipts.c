#include "../internal/xwork_internal.h"

/* The host owns the store. Never read a result before the current permission
 * check. A slot names a ledger operation, while the full identity also binds
 * its authority and implementation. No argument text goes into a file name. */
#define XWORK_RECEIPT_LIMIT (16u * 1024u * 1024u)

bool xwork__receipt_value(xvalue *Object, const char *Key, xvalue *Value)
{
    bool Ok = Value && xrtValueObjectSetTake(Object, xrtStrView(Key), &Value);
    xrtValueRelease(Value);
    return Ok;
}

bool xwork__source_digest(const void *Data, size_t Length, char Key[65])
{
    static const char Hex[] = "0123456789abcdef";
    uint8 Digest[32];
    size_t i;
    if (!xrtSha256(Data, Length, Digest))
        return false;
    for (i = 0u; i < 32u; ++i)
    {
        Key[2u * i] = Hex[Digest[i] >> 4];
        Key[2u * i + 1u] = Hex[Digest[i] & 15u];
    }
    Key[64] = 0;
    return true;
}

bool xwork__delivery_init(const xwork_agent *Agent, const xwork_tool_entry *Tool,
                          const xllm_tool_call *Call, uint64_t Turn,
                          const xllm_pending_tool_call *Pending, xwork_delivery *Delivery)
{
    xllm_pending_tool_call Current;
    xwork_buf Input = {0};
    const char *Branch = xllmSessionBranchId(Agent->pSession);
    const char *Fields[] = {Agent->sWorkspaceRoot, Agent->sExecutionScope,
        Tool ? Tool->sSource : NULL, Tool ? Tool->sParametersJson : NULL,
        Call->sName, Call->sArgumentsJson ? Call->sArgumentsJson : "{}"};
    const char *Id = Call->sId ? Call->sId : "";
    size_t i;
    bool Ok;
    memset(Delivery, 0, sizeof(*Delivery));
    if (!Pending && xllmSessionFindPendingToolCall(Agent->pSession, Turn, Id, &Current))
        Pending = &Current;
    if (!Branch || (Pending && (!Call->sName || !Pending->sName ||
        strcmp(Call->sName, Pending->sName) ||
        strcmp(Pending->sArgumentsJson ? Pending->sArgumentsJson : "{}", Fields[5]))))
        return false;
    Delivery->Durable = Pending != NULL;
    Delivery->Enabled = Agent->pArtifactStore && Tool && (Pending || Tool->bRetrySafeRead);
    Ok = xwork__buf_appendf(&Input, "xwork-operation-2\n%s\n%llu:%llu:%llu:%zu:%s",
        Branch, (unsigned long long)Turn,
        (unsigned long long)(Pending ? Pending->uAssistantSequence : 0u),
        (unsigned long long)(Pending ? Pending->uIssuedWindow : 0u), strlen(Id), Id) &&
        xwork__source_digest(Input.pData, Input.iLen, Delivery->Slot) &&
        xwork__buf_appendf(&Input, "\n%s:%llu:%llu:%u\n", XWORK_VERSION_TEXT,
            (unsigned long long)(Tool ? Tool->uImplementationVersion : 0u),
            (unsigned long long)(Tool ? Tool->uEffects : XWORK_TOOL_EFFECT_ALL),
            Tool && Tool->bStrict ? 1u : 0u);
    for (i = 0u; Ok && i < sizeof(Fields) / sizeof(Fields[0]); ++i)
    {
        const char *Field = Fields[i] ? Fields[i] : "";
        Ok = xwork__buf_appendf(&Input, "%zu:", strlen(Field)) &&
             xwork__buf_append_cstr(&Input, Field);
    }
    Ok = Ok && xwork__source_digest(Input.pData, Input.iLen, Delivery->Key);
    xwork__buf_unit(&Input);
    if (!Pending)
        memcpy(Delivery->Slot, Delivery->Key, sizeof(Delivery->Slot));
    return Ok;
}

/* Only presence, never the saved body, is visible during recovery preflight. */
bool xwork__receipt_present(const xwork_agent *Agent, const xwork_delivery *Delivery,
                            bool *Present, xwork_error *Error)
{
    xfileinfo Info;
    char Name[96];
    *Present = false;
    if (!Delivery->Enabled)
        return true;
    snprintf(Name, sizeof(Name), "completed/%s.receipt", Delivery->Slot);
    if (xrtRootStat(Agent->pArtifactStore->pDirectory, Name, false, &Info))
    {
        *Present = true;
        return true;
    }
    if (xrtErrorKind(xrtGetError()) == XERR_NOT_FOUND)
    {
        xrtClearError();
        return true;
    }
    xwork__set_error(Error, XWORK_ERROR_IO, "cannot check saved tool result");
    return false;
}

/* Hold this lock through receipt publication. A crashed owner releases the
 * OS lock but leaves the attempted identity for the next recovery decision. */
bool xwork__delivery_claim(xwork_agent *Agent, xwork_delivery *Delivery, bool AllowRetry,
                           xwork_error *Error)
{
    char Name[80], Key[64];
    uint64_t Size;
    xroot Directory;
    xfileoptions Options;
    if (!Delivery->Enabled || !Delivery->Durable || !Agent->bAllowArtifactWrites)
        return true;
    Directory = xwork__artifact_open_directory(Agent, "completed", "completed", Error);
    if (!Directory)
        return false;
    snprintf(Name, sizeof(Name), "%s.claim", Delivery->Slot);
    xrtFileOptionsInit(&Options);
    Options.Flags = XFILE_READ | XFILE_WRITE | XFILE_CREATE | XFILE_NOFOLLOW;
    Delivery->Lease = xrtRootFileOpen(Directory, Name, &Options);
    (void)xrtRootClose(Directory);
    if (!Delivery->Lease)
        goto io;
    if (!xrtFileTryLockExclusiveUntilClose(Delivery->Lease))
    {
        xwork__set_error(Error, XWORK_ERROR_RECOVERY_REQUIRED,
                         "cannot acquire exclusive ownership of the tool operation");
        return false;
    }
    if (!xrtFileSize(Delivery->Lease, &Size))
        goto io;
    if (!Size)
    {
        if (!xrtWriteFull(Delivery->Lease, Delivery->Key, 64u, NULL) || !xrtFlush(Delivery->Lease))
            goto io;
        return true;
    }
    if (Size != 64u || !xrtReadFull(Delivery->Lease, Key, 64u, NULL))
        goto io;
    if (memcmp(Key, Delivery->Key, sizeof(Key)) || !AllowRetry)
    {
        xwork__set_error(Error, XWORK_ERROR_RECOVERY_REQUIRED,
                         "tool execution was claimed or its authorization or definition changed");
        return false;
    }
    return true;
io:
    xwork__set_error(Error, XWORK_ERROR_IO, "cannot persist or verify the tool execution claim");
    return false;
}

char *xwork__result_locator(xwork_agent *Agent, const char *Path)
{
    char *Relative;
    char *Result;
    size_t i;
    if (!Path || !Agent->pArtifactStore)
        return xwork__strdup("");
    Relative = xrtPathRel(Agent->pArtifactStore->sDirectory, Path);
    if (!Relative)
        return NULL;
    for (i = 0u; Relative[i]; ++i)
        if (Relative[i] == '\\')
            Relative[i] = '/';
    Result = (char *)malloc(strlen(Relative) + 10u);
    if (Result)
    {
        strcpy(Result, "@results/");
        strcat(Result, Relative);
    }
    xrtFree(Relative);
    if (Result && !xwork__result_file_relative(Result))
    {
        free(Result);
        Result = NULL;
    }
    return Result;
}

static bool xwork__receipt_file_digest(xfile File, char Hex[65], uint64_t *Size)
{
    xsha256 Hash;
    uint8 Digest[32];
    unsigned char Buffer[4096];
    uint64_t Position = 0u;
    size_t Read, i;
    xrtSha256Init(&Hash);
    if (!xrtFileSize(File, Size) || *Size > 1024u * 1024u * 1024u)
        return false;
    while (Position < *Size)
    {
        if (!xrtReadAt(File, Position, Buffer, sizeof(Buffer), &Read) || !Read ||
            !xrtSha256Update(&Hash, Buffer, Read))
            return false;
        Position += Read;
    }
    if (Position != *Size || !xrtSha256Final(&Hash, Digest))
        return false;
    for (i = 0u; i < 32u; ++i)
    {
        static const char Digits[] = "0123456789abcdef";
        Hex[2u * i] = Digits[Digest[i] >> 4];
        Hex[2u * i + 1u] = Digits[Digest[i] & 15u];
    }
    Hex[64] = 0;
    return true;
}

static bool xwork__inspect_asset(xwork_agent *Agent, xllm_session_asset *Asset)
{
    char Path[sizeof(Asset->sKey) + 9u];
    xfile File;
    bool Ok;
    if (!memchr(Asset->sKey, 0, sizeof(Asset->sKey)))
        return false;
    snprintf(Path, sizeof(Path), "@results/%s", Asset->sKey);
    File = xwork__result_file_open(Agent, Path);
    if (!File) return false;
    Ok = xwork__receipt_file_digest(File, Asset->sSha256, &Asset->uBytes);
    return xrtClose(File) && Ok;
}

void xwork__result_ref_unit(xllm_session_result_ref *Ref)
{
    free((void *)Ref->pAssets);
    free((void *)Ref->pDeliveries);
    memset(Ref, 0, sizeof(*Ref));
}

bool xwork__track_delivery(xllm_session_result_ref *Ref, const xllm_session_delivery *Delivery)
{
    if (!Delivery->uTaskId || Delivery->sId[64] ||
        strspn(Delivery->sId, "0123456789abcdef") != 64u) return false;
    for (size_t i = 0; i < Ref->iDeliveryCount; ++i) {
        const xllm_session_delivery *seen = &Ref->pDeliveries[i];
        if (!strcmp(Delivery->sId, seen->sId))
            return seen->bIssued == Delivery->bIssued && seen->uTaskId == Delivery->uTaskId;
    }
    if (Ref->iDeliveryCount >= XLLM_SESSION_MAX_DELIVERIES) return false;
    size_t count = Ref->iDeliveryCount;
    xllm_session_delivery *next = realloc((void *)Ref->pDeliveries, (count + 1u) * sizeof(*next));
    if (!next) return false;
    next[count] = *Delivery;
    Ref->pDeliveries = next;
    ++Ref->iDeliveryCount;
    return true;
}

/* Capture the operation and scope before starting the child. A worker never
 * reads the mutating parent ledger. The private report is a separate receipt
 * from the initial task launch and can never replace it. */
bool xwork__report_identity(const xwork_agent *Agent, const xllm_session_delivery *Task,
                            xwork_delivery *Delivery)
{
    xwork_buf input = {0};
    const char *scope = Agent->sExecutionScope ? Agent->sExecutionScope : "";
    const char *root = Agent->sWorkspaceRoot ? Agent->sWorkspaceRoot : "";
    const char *branch = xllmSessionBranchId(Agent->pSession);
    memset(Delivery, 0, sizeof(*Delivery));
    bool ok = branch && xwork__buf_appendf(&input, "xwork-report-1\n%s:%llu", Task->sId,
                                          (unsigned long long)Task->uTaskId) &&
        xwork__source_digest(input.pData, input.iLen, Delivery->Slot) &&
        xwork__buf_appendf(&input, "\n%s:%zu:%s:%zu:%s", branch, strlen(root), root, strlen(scope), scope) &&
        xwork__source_digest(input.pData, input.iLen, Delivery->Key);
    xwork__buf_unit(&input);
    Delivery->Enabled = Agent->pArtifactStore != NULL;
    Delivery->Durable = true;
    return ok;
}

/* Only xwork allocates the writable storage. Session views borrow immutable
 * copies. Most calls have no assets, including ordinary inline reads. */
bool xwork__track_asset(xllm_session_result_ref *Ref, const char *Key)
{
    if (!Key || !*Key || strlen(Key) >= sizeof(Ref->pAssets[0].sKey)) return false;
    for (size_t i = 0; i < Ref->iAssetCount; ++i)
        if (!strcmp(Key, Ref->pAssets[i].sKey)) return true;
    if (Ref->iAssetCount >= XLLM_SESSION_MAX_RESULT_ASSETS) return false;
    size_t count = Ref->iAssetCount;
    xllm_session_asset *assets = realloc((void *)Ref->pAssets, (count + 1u) * sizeof(*assets));
    if (!assets) return false;
    memset(&assets[count], 0, sizeof(*assets));
    strcpy(assets[count].sKey, Key);
    Ref->pAssets = assets;
    Ref->iAssetCount = count + 1u;
    return true;
}

bool xwork__seal_assets(xwork_agent *Agent, xllm_session_result_ref *Ref,
                         const char *Artifact, xwork_error *Error)
{
    size_t i;
    if (Ref->iAssetCount > XLLM_SESSION_MAX_RESULT_ASSETS) goto fail;
    if (Artifact && Agent->pArtifactStore)
    {
        char *Path = xwork__result_locator(Agent, Artifact);
        const char *Key = xwork__result_file_relative(Path);
        bool ok = xwork__track_asset(Ref, Key);
        free(Path);
        if (!ok) goto fail;
    }
    for (i = 0; i < Ref->iAssetCount; ++i)
    {
        if (!xwork__inspect_asset(Agent, &((xllm_session_asset *)Ref->pAssets)[i])) goto fail;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(Ref->pAssets[i].sKey, Ref->pAssets[j].sKey)) goto fail;
    }
    return true;
fail:
    xwork__set_error(Error, XWORK_ERROR_IO, "cannot verify finalized tool originals");
    return false;
}

static bool xwork__save_assets(xvalue *Object, const xllm_session_result_ref *Ref)
{
    xvalue *Assets = xrtValueArray();
    bool Ok = Assets && Ref->iAssetCount <= XLLM_SESSION_MAX_RESULT_ASSETS;
    for (size_t i = 0; Ok && i < Ref->iAssetCount; ++i)
    {
        const xllm_session_asset *Asset = &Ref->pAssets[i];
        xvalue *Item = xrtValueObject();
        Ok = Item && xwork__receipt_value(Item, "key", xrtValueString(xrtStrView(Asset->sKey))) &&
             xwork__receipt_value(Item, "bytes", xrtValueUInt(Asset->uBytes)) &&
             xwork__receipt_value(Item, "sha256", xrtValueString(xrtStrView(Asset->sSha256))) &&
             xrtValueArrayAppend(Assets, Item);
        xrtValueRelease(Item);
    }
    if (Ok) Ok = xrtValueObjectSetTake(Object, xrtStrView("assets"), &Assets);
    xrtValueRelease(Assets);
    xvalue *list = xrtValueArray();
    Ok = Ok && list && Ref->iDeliveryCount <= XLLM_SESSION_MAX_DELIVERIES;
    for (size_t i = 0; Ok && i < Ref->iDeliveryCount; ++i) {
        const xllm_session_delivery *delivery = &Ref->pDeliveries[i];
        xvalue *item = xrtValueObject();
        Ok = item && xwork__receipt_value(item, "id", xrtValueString(xrtStrView(delivery->sId))) &&
             xwork__receipt_value(item, "task", xrtValueUInt(delivery->uTaskId)) &&
             xwork__receipt_value(item, "issued", xrtValueBool(delivery->bIssued)) &&
             xrtValueArrayAppend(list, item);
        xrtValueRelease(item);
    }
    if (Ok) Ok = xrtValueObjectSetTake(Object, xrtStrView("deliveries"), &list);
    xrtValueRelease(list);
    return Ok;
}

static bool xwork__load_assets(xwork_agent *Agent, xvalue *Object,
                                xllm_session_result_ref *Ref, const char *Locator)
{
    xvalue *Assets = xwork__json_get(Object, "assets");
    const char *Primary = xwork__result_file_relative(Locator);
    bool Found = !Locator[0];
    if (!Assets || !xrtValueIs(Assets, XVALUE_ARRAY) ||
        (Ref->iAssetCount = xrtValueCount(Assets)) > XLLM_SESSION_MAX_RESULT_ASSETS)
        return false;
    xllm_session_asset *storage = NULL;
    if (Ref->iAssetCount) {
        storage = calloc(Ref->iAssetCount, sizeof(*storage));
        if (!storage) return false;
        Ref->pAssets = storage;
    }
    for (size_t i = 0; i < Ref->iAssetCount; ++i)
    {
        xllm_session_asset *Asset = &storage[i];
        xvalue *Item = xrtValueArrayGet(Assets, i);
        const char *Key = xwork__json_text(Item, "key");
        const char *Digest = xwork__json_text(Item, "sha256");
        bool Valid;
        uint64_t Size = xwork__json_u64(Item, "bytes", 0u, &Valid);
        if (!Key || !Digest || !Valid || strlen(Key) >= sizeof(Asset->sKey)) return false;
        strcpy(Asset->sKey, Key);
        if (!xwork__inspect_asset(Agent, Asset) || Asset->uBytes != Size ||
            strcmp(Asset->sSha256, Digest)) return false;
        if (Primary && !strcmp(Key, Primary)) Found = true;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(Key, Ref->pAssets[j].sKey)) return false;
    }
    xvalue *list = xwork__json_get(Object, "deliveries");
    if (!Found || !list || !xrtValueIs(list, XVALUE_ARRAY) ||
        xrtValueCount(list) > XLLM_SESSION_MAX_DELIVERIES) return false;
    for (size_t i = 0; i < xrtValueCount(list); ++i) {
        xvalue *item = xrtValueArrayGet(list, i);
        xllm_session_delivery delivery = {0};
        xstrview id;
        bool valid;
        delivery.uTaskId = xwork__json_u64(item, "task", 0, &valid);
        if (!valid || xrtValueCount(item) != 3u ||
            !xrtValueGetString(xwork__json_get(item, "id"), &id) || id.Size != 64u ||
            !xrtValueGetBool(xwork__json_get(item, "issued"), &delivery.bIssued)) return false;
        memcpy(delivery.sId, id.Data, 64);
        if (!xwork__track_delivery(Ref, &delivery) || Ref->iDeliveryCount != i + 1u) return false;
    }
    return true;
}

/* 0: no committed result; 1: reusable result; -1: damaged receipt. */
int xwork__receipt_load(xwork_agent *Agent, const xwork_delivery *Delivery,
                        xwork_tool_output *Output, bool *Effect, char **Artifact,
                        uint64_t *ArtifactId, xwork_error *Error)
{
    char Name[96];
    uint8 Expected[32], DigestBytes[32];
    xfileoptions Options;
    xfile File = NULL;
    xvalue *Object = NULL;
    xjsonreadconfig Config;
    char *Text = NULL;
    uint64_t Size;
    size_t Read = 0u;
    const char *StoredKey;
    const char *StoredText;
    const char *Locator;
    bool Success, Applied, ValidId, AttachImage;
    const char *Image, *Mime;
    uint8 *Bytes = NULL;
    int Result = -1;
    *Artifact = NULL;
    if (!Delivery->Enabled)
        return 0;
    snprintf(Name, sizeof(Name), "completed/%s.receipt", Delivery->Slot);
    xrtFileOptionsInit(&Options);
    Options.Flags = XFILE_READ | XFILE_NOFOLLOW;
    File = xrtRootFileOpen(Agent->pArtifactStore->pDirectory, Name, &Options);
    if (!File && xrtErrorKind(xrtGetError()) == XERR_NOT_FOUND)
    {
        xrtClearError();
        return 0;
    }
    if (!File || !xrtFileSize(File, &Size) || Size <= sizeof(Expected) ||
        Size > XWORK_RECEIPT_LIMIT + sizeof(Expected) ||
        !xrtReadFull(File, Expected, sizeof(Expected), &Read) || Read != sizeof(Expected))
        goto done;
    Size -= sizeof(Expected);
    Text = (char *)malloc((size_t)Size + 1u);
    if (!Text || !xrtReadFull(File, Text, (size_t)Size, &Read) || Read != Size ||
        !xrtSha256(Text, (size_t)Size, DigestBytes) || memcmp(DigestBytes, Expected, 32u))
        goto done;
    Text[Size] = 0;
    xrtJsonReadConfigInit(&Config);
    Config.MaxInputBytes = XWORK_RECEIPT_LIMIT;
    Config.MaxDepth = 5u;
    Config.MaxValues = 64u + 4u * (XLLM_SESSION_MAX_RESULT_ASSETS + XLLM_SESSION_MAX_DELIVERIES);
    Object = xrtJsonRead(xrtStrViewN(Text, (size_t)Size), &Config);
    StoredKey = xwork__json_text(Object, "key");
    StoredText = xwork__json_text(Object, "text");
    Locator = xwork__json_text(Object, "file");
    Image = xwork__json_text(Object, "image");
    Mime = xwork__json_text(Object, "mime");
    *ArtifactId = xwork__json_u64(Object, "artifact", 0u, &ValidId);
    if (!StoredKey || strcmp(StoredKey, Delivery->Key) || !StoredText || !Locator ||
        !ValidId || !Image || !Mime || !!Image[0] != !!Mime[0] ||
        strlen(Mime) >= sizeof(Output->sImageMime) ||
        !xrtValueGetBool(xrtValueObjectGet(Object, xrtStrView("attach")), &AttachImage) ||
        (AttachImage && !Image[0]) ||
        !xrtValueGetBool(xrtValueObjectGet(Object, xrtStrView("effect")), &Applied) ||
        !xrtUtf8Valid(xrtStrView(StoredText), NULL) ||
        !xrtValueGetBool(xrtValueObjectGet(Object, xrtStrView("success")), &Success))
        goto done;
    if (Locator[0])
    {
        const char *Relative = xwork__result_file_relative(Locator);
        if (!Relative) goto done;
        {
            char *Joined = xrtPathJoin(Agent->pArtifactStore->sDirectory, Relative);
            *Artifact = Joined ? xwork__strdup(Joined) : NULL;
            xrtFree(Joined);
        }
        if (!*Artifact)
            goto done;
    }
    xworkToolOutputUnit(Output);
    if (!xworkToolOutputSet(Output, Success, StoredText) ||
        !xwork__load_assets(Agent, Object, &Output->tSource, Locator))
        goto done;
    if (AttachImage)
    {
        size_t ByteCount = 0;
        Bytes = xrtBase64DecodeNew(Image, strlen(Image), &ByteCount, NULL);
        if (!Bytes || !xworkToolOutputSetImage(Output, Bytes, ByteCount, Mime))
            goto done;
    }
    if (xwork__json_get(Object, "source"))
    {
        bool Ok;
        const char *Source = xwork__json_text(Object, "source");
        if (!Source || strlen(Source) != 64u || Image[0])
            goto done;
        memcpy(Output->tSource.sSourceId, Source, sizeof(Output->tSource.sSourceId));
        Output->tSource.uBaseSequence = xwork__json_u64(Object, "base", 0u, &Ok);
        if (!Ok) goto done;
        Output->tSource.uBodyStart = xwork__json_u64(Object, "start", 0u, &Ok);
        if (!Ok) goto done;
        Output->tSource.uBodyBytes = xwork__json_u64(Object, "span", 0u, &Ok);
        if (!Ok) goto done;
    }
    *Effect = Applied;
    Result = 1;
done:
    if (File)
        (void)xrtClose(File);
    xrtFree(Bytes);
    free(Text);
    xrtValueRelease(Object);
    if (Result < 0)
    {
        free(*Artifact);
        *Artifact = NULL;
        xwork__set_error(
            Error, XWORK_ERROR_IO,
            "saved tool result is damaged or unavailable; no repeated request was sent");
    }
    return Result;
}

bool xwork__receipt_save(xwork_agent *Agent, const xwork_delivery *Delivery, const char *Text,
                         const xwork_tool_output *Output, bool AttachImage, bool Effect, const char *Artifact,
                         uint64_t ArtifactId, xwork_error *Error)
{
    char Name[80], Temporary[64];
    uint8 Checksum[32];
    char *Image = NULL;
    char *Locator = NULL;
    char *Json = NULL;
    size_t JsonSize;
    xroot Directory = NULL;
    xfile File = NULL;
    xvalue *Object = NULL;
    bool TemporaryOwned = false, Ok = false;
    if (!Delivery->Enabled || !Agent->bAllowArtifactWrites)
        return true;
    if (strlen(Text) > XWORK_RECEIPT_LIMIT || Output->iImageSize > XWORK_RECEIPT_LIMIT * 3u / 4u)
        goto done;
    if (Output->iImageSize)
    {
        Image = xrtBase64EncodeNew(Output->pImageBytes, Output->iImageSize, NULL);
        if (!Image)
            goto done;
    }
    Locator = xwork__result_locator(Agent, Artifact);
    if (!Locator)
        goto done;
    Object = xrtValueObject();
    if (!Object || !xwork__receipt_value(Object, "key", xrtValueString(xrtStrView(Delivery->Key))) ||
        !xwork__receipt_value(Object, "text", xrtValueString(xrtStrView(Text))) ||
        !xwork__receipt_value(Object, "success", xrtValueBool(Output->bSuccess)) ||
        !xwork__receipt_value(Object, "effect", xrtValueBool(Effect)) ||
        !xwork__receipt_value(Object, "artifact", xrtValueUInt(ArtifactId)) ||
        !xwork__receipt_value(Object, "attach", xrtValueBool(AttachImage)) ||
        !xwork__receipt_value(Object, "mime", xrtValueString(xrtStrView(Output->sImageMime))) ||
        !xwork__receipt_value(Object, "image", xrtValueString(xrtStrView(Image ? Image : ""))) ||
        !xwork__receipt_value(Object, "file", xrtValueString(xrtStrView(Locator))) ||
        !xwork__save_assets(Object, &Output->tSource))
        goto done;
    if (Output->tSource.sSourceId[0] &&
        (!xwork__receipt_value(Object, "source", xrtValueString(xrtStrView(Output->tSource.sSourceId))) ||
         !xwork__receipt_value(Object, "base", xrtValueUInt(Output->tSource.uBaseSequence)) ||
         !xwork__receipt_value(Object, "start", xrtValueUInt(Output->tSource.uBodyStart)) ||
         !xwork__receipt_value(Object, "span", xrtValueUInt(Output->tSource.uBodyBytes))))
        goto done;
    Json = xrtJsonStringify(Object, false, &JsonSize);
    if (!Json || JsonSize > XWORK_RECEIPT_LIMIT || !xrtSha256(Json, JsonSize, Checksum))
        goto done;
    Directory = xwork__artifact_open_directory(Agent, "completed", "completed", Error);
    if (!Directory)
        goto done;
    File = xwork__artifact_temp(Directory, Temporary);
    if (!File)
        goto done;
    TemporaryOwned = true;
    if (!xrtWriteFull(File, Checksum, sizeof(Checksum), NULL) ||
        !xrtWriteFull(File, Json, JsonSize, NULL) || !xrtFlush(File))
        goto done;
    if (!xrtClose(File))
    {
        File = NULL;
        goto done;
    }
    File = NULL;
    snprintf(Name, sizeof(Name), "%s.receipt", Delivery->Slot);
    /* Publish the flushed immutable inode without replacing an existing receipt.
     * The root-relative hard link is atomic and never exposes partial JSON. */
    if (!xrtRootLinkHard(Directory, Temporary, Name))
        goto done;
    Ok = true; /* cleanup unlinks the private temporary name */
done:
    if (File)
        (void)xrtClose(File);
    if (TemporaryOwned)
        (void)xrtRootRemove(Directory, Temporary);
    if (Directory)
        (void)xrtRootClose(Directory);
    free(Locator);
    xrtFree(Image);
    xrtFree(Json);
    xrtValueRelease(Object);
    if (!Ok)
        xwork__set_error(Error, XWORK_ERROR_IO,
                         "cannot save the completed tool result for recovery");
    return Ok;
}
