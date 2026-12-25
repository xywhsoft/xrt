#include "../internal/xwork_internal.h"

/* Only explicit, in-memory sources participate. A denied higher-priority
 * entry still shadows its namesake. Never silently fall back on revocation. */
typedef struct xwork_skill_entry {
    char *Id, *Origin, *Directory;
    xwork_skill_document *Document;
} xwork_skill_entry;

struct xwork_skill_catalog {
    xwork_skill_entry *Entries;
    size_t Count;
};

static int xwork__skill_compare(const void *A, const void *B)
{
    return strcmp(((const xwork_skill_entry *)A)->Id, ((const xwork_skill_entry *)B)->Id);
}

void xworkSkillCatalogDestroy(xwork_skill_catalog *Catalog)
{
    if (!Catalog) return;
    for (size_t i = 0; i < Catalog->Count; ++i) {
        xwork_skill_entry *Entry = &Catalog->Entries[i];
        xrtFree(Entry->Id);
        xrtFree(Entry->Origin);
        xrtFree(Entry->Directory);
        xworkSkillDestroy(Entry->Document);
    }
    xrtFree(Catalog->Entries);
    xrtFree(Catalog);
}

xwork_skill_catalog *xworkSkillCatalogCreate(const xwork_skill_source *Sources, size_t Count,
                                             xwork_error *Error)
{
    xwork_skill_catalog *Catalog = NULL;
    xworkErrorInit(Error);
    if ((!Sources && Count) || Count > 1024u) goto invalid;
    for (size_t i = 0; i < Count; ++i) {
        const xwork_skill_source *S = Sources+i;
        if (!S->Id || !xwork__skill_identifier(xrtStrView(S->Id), false) ||
            !S->Origin || !*S->Origin || strlen(S->Origin) > 1024u || !S->Directory ||
            strlen(S->Directory) > 4096u || !xrtUtf8Valid(xrtStrView(S->Origin), NULL) ||
            !xrtUtf8Valid(xrtStrView(S->Directory), NULL)) goto invalid;
    }
    Catalog = xrtCalloc(1, sizeof(*Catalog));
    if (!Catalog) goto oom;
    if (!Count) return Catalog;
    Catalog->Entries = xrtCalloc(Count, sizeof(*Catalog->Entries));
    if (!Catalog->Entries) goto oom;
    for (size_t i = 0; i < Count; ++i) {
        const xwork_skill_source *S = Sources+i;
        bool Shadowed = false;
        for (size_t j = 0; j < Count; ++j) {
            if ((Sources[j].Priority > S->Priority || (Sources[j].Priority == S->Priority && j < i)) &&
                !strcmp(Sources[j].Id, S->Id)) {
                Shadowed = true;
                break;
            }
        }
        if (Shadowed) continue;
        xwork_skill_entry *Entry = Catalog->Entries + Catalog->Count++;
        Entry->Id = xrtStrDup(S->Id);
        Entry->Origin = xrtStrDup(S->Origin);
        Entry->Directory = xrtStrDup(S->Directory);
        if (!Entry->Id || !Entry->Origin || !Entry->Directory) goto oom;
        Entry->Document = xworkSkillParse(S->Text, S->Bytes, Error);
        if (!Entry->Document) {
            xworkSkillCatalogDestroy(Catalog);
            return NULL;
        }
    }
    qsort(Catalog->Entries, Catalog->Count, sizeof(*Catalog->Entries), xwork__skill_compare);
    return Catalog;
oom:
    xworkSkillCatalogDestroy(Catalog);
    xwork__set_error(Error, XWORK_ERROR_OUT_OF_MEMORY, "Cannot allocate Skill catalog");
    return NULL;
invalid:
    xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill source or source limit exceeded");
    return NULL;
}

static bool xwork__skill_allowed(const xwork_skill_entry *Entry, const xwork_skill_access *Access,
                                  xwork_skill_selection *Selection)
{
    if (!Entry || !Access || !Access->OnAllow || !xworkSkillInfo(Entry->Document, &Selection->Info))
        return false;
    Selection->Id = Entry->Id;
    Selection->Origin = Entry->Origin;
    Selection->Directory = Entry->Directory;
    const xwork_skill_info *Info = &Selection->Info;
    if (!(Access->UserSelected ? Info->UserInvocable : Info->AutoInvoke) ||
        !Access->OnAllow(Access->Data, Selection, XWORK_SKILL_ACCESS, Selection->Id)) return false;
    const xwork_skill_strings Deps[] = {Info->Tools, Info->Mcp, Info->Permissions};
    const xwork_skill_requirement Kinds[] = {
        XWORK_SKILL_REQUIRE_TOOL, XWORK_SKILL_REQUIRE_MCP, XWORK_SKILL_REQUIRE_PERMISSION
    };
    for (size_t i = 0; i < sizeof(Deps)/sizeof(*Deps); ++i)
        for (size_t j = 0; j < Deps[i].Count; ++j)
            if (!Access->OnAllow(Access->Data, Selection, Kinds[i], Deps[i].Items[j])) return false;
    return true;
}

size_t xworkSkillSearch(const xwork_skill_catalog *Catalog, const xwork_skill_access *Access,
                        const char *Query, size_t *Cursor, xwork_skill_selection *Items, size_t Capacity)
{
    size_t Count = 0;
    if (!Catalog || !Cursor || !Items || (Query && strlen(Query) > 1024u)) return 0;
    while (*Cursor < Catalog->Count && Count < Capacity) {
        xwork_skill_selection Selection;
        const xwork_skill_entry *Entry = &Catalog->Entries[(*Cursor)++];
        if (!xwork__skill_allowed(Entry, Access, &Selection)) continue;
        if (Query && !strstr(Selection.Id, Query) && !strstr(Selection.Info.Name, Query) &&
            !strstr(Selection.Info.Description, Query)) continue;
        Items[Count++] = Selection;
    }
    return Count;
}

static const xwork_skill_entry *xwork__skill_select(const xwork_skill_catalog *Catalog,
    const xwork_skill_access *Access, const char *Id, const char *Digest,
    xwork_skill_selection *Selection, xwork_error *Error)
{
    xworkErrorInit(Error);
    if (Catalog && Catalog->Count && Id && Digest) {
        xwork_skill_entry Key = {0};
        Key.Id = (char *)Id;
        const xwork_skill_entry *Entry = bsearch(&Key, Catalog->Entries, Catalog->Count,
                                                   sizeof(*Catalog->Entries), xwork__skill_compare);
        if (xwork__skill_allowed(Entry, Access, Selection) && !strcmp(Selection->Info.Digest, Digest))
            return Entry;
    }
    xwork__set_error(Error, XWORK_ERROR_POLICY, "Skill version or required access is unavailable");
    return NULL;
}

char *xworkSkillInvoke(const xwork_skill_catalog *Catalog, const xwork_skill_access *Access,
                       const char *Id, const char *ExpectedDigest, const char *Arguments,
                       xwork_error *Error)
{
    xwork_skill_selection Selection;
    const xwork_skill_entry *Entry = xwork__skill_select(Catalog, Access, Id, ExpectedDigest, &Selection, Error);
    return Entry ? xwork__skill_invoke_document(Entry->Document, Entry->Directory, Arguments, Error) : NULL;
}

static bool xwork__skill_resource_allowed(const xwork_skill_selection *Selection, const char *Path)
{
    const xwork_skill_info *Info = &Selection->Info;
    if (Info->AutoResources) return true;
    const xwork_skill_strings Files[] = {Info->Scripts, Info->Templates, Info->Assets};
    for (size_t i = 0; i < sizeof(Files)/sizeof(*Files); ++i)
        for (size_t j = 0; j < Files[i].Count; ++j)
            if (!strcmp(Files[i].Items[j], Path)) return true;
    return false;
}

bool xworkSkillRead(const xwork_skill_catalog *Catalog, const xwork_skill_access *Access,
                    const char *Id, const char *ExpectedDigest, const char *Path,
                    size_t Limit, void **Buffer, size_t *Bytes, xwork_error *Error)
{
    xwork_skill_selection Selection;
    void *Data = NULL;
    size_t Size = 0;
    xworkErrorInit(Error);
    if (Buffer) *Buffer = NULL;
    if (Bytes) *Bytes = 0;
    if (!Buffer || !Bytes || !Access || !Access->OnRead || !Limit ||
        Limit > XWORK_SKILL_RESOURCE_LIMIT || !xworkSkillResourcePathValid(Path)) {
        xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill resource request");
        return false;
    }
    const xwork_skill_entry *Entry = xwork__skill_select(Catalog, Access, Id, ExpectedDigest, &Selection, Error);
    if (!Entry) return false;
    if (!xwork__skill_resource_allowed(&Selection, Path) ||
        !Access->OnAllow(Access->Data, &Selection, XWORK_SKILL_READ_RESOURCE, Path)) goto denied;
    if (!Access->OnRead(Access->Data, &Selection, Path, Limit, &Data, &Size) ||
        Size > Limit || (!Data && Size)) {
        xrtFree(Data);
        xwork__set_error(Error, XWORK_ERROR_IO, "Skill resource unavailable or over limit");
        return false;
    }
    if (!xwork__skill_allowed(Entry, Access, &Selection) ||
        !Access->OnAllow(Access->Data, &Selection, XWORK_SKILL_READ_RESOURCE, Path)) goto denied;
    *Buffer = Data;
    *Bytes = Size;
    return true;
denied:
    xrtFree(Data);
    xwork__set_error(Error, XWORK_ERROR_POLICY, "Skill resource access denied");
    return false;
}
