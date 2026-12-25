#include "../internal/xwork_internal.h"

static bool xwork__skill_grow(void** ppItems, size_t* pCapacity,
    size_t Count, size_t ItemSize, size_t Limit)
{
    size_t Capacity;
    void* pItems;

    if ( Count > Limit || ItemSize == 0u ) return false;
    if ( Count <= *pCapacity ) return true;
    Capacity = *pCapacity != 0u ? *pCapacity : 4u;
    while ( Capacity < Count ) {
        if ( Capacity > Limit / 2u ) {
            Capacity = Limit;
            break;
        }
        Capacity *= 2u;
    }
    if ( Capacity < Count || Capacity > SIZE_MAX / ItemSize ) return false;
    pItems = xrtRealloc(*ppItems, Capacity * ItemSize);
    if ( pItems == NULL ) return false;
    *ppItems = pItems;
    *pCapacity = Capacity;
    return true;
}

/* Bounded Markdown frontmatter reader. No YAML evaluation, aliases or tags.
 * Unknown metadata is preserved in the original file, not interpreted. */
static xvalue* xwork__skill_scalar(xstrview Text)
{
    xvalue* Value;
    Text = xrtStrTrim(Text);
    if (Text.Size == 0u) return xrtValueString(Text);
    if (Text.Data[0] == '"' || Text.Data[0] == '[' || Text.Data[0] == '{') {
        Value = xrtJsonParse(Text);
        if (Value != NULL) return Value;
        xrtClearError();
        if (Text.Data[0] == '"') return NULL;
    }
    if (Text.Data[0] == '\'') {
        char* Copy;
        size_t i, n = 0u;
        if (Text.Size < 2u || Text.Data[Text.Size - 1u] != '\'') return NULL;
        Copy = (char*)xrtMalloc(Text.Size);
        if (Copy == NULL) return NULL;
        for (i = 1u; i + 1u < Text.Size; ++i) {
            if (Text.Data[i] == '\'') {
                if (i + 2u >= Text.Size || Text.Data[i + 1u] != '\'') {
                    xrtFree(Copy); return NULL;
                }
                ++i;
            }
            Copy[n++] = Text.Data[i];
        }
        Value = xrtValueString(xrtStrViewN(Copy, n));
        xrtFree(Copy); return Value;
    }
    if (Text.Data[0] == '&' || Text.Data[0] == '*' || Text.Data[0] == '!')
        return NULL;
    return xrtValueString(Text);
}

size_t xworkSkillHeaderBytes(const char *Text, size_t Bytes, bool EndOfFile)
{
    size_t Start = 0u;
    if (!Text || !Bytes) return 0u;
    if (Bytes > XWORK_SKILL_HEADER_LIMIT) {
        EndOfFile = false;
        Bytes = XWORK_SKILL_HEADER_LIMIT;
    }
    if (Bytes >= 3u && !memcmp(Text, "\xef\xbb\xbf", 3u)) Start = 3u;
    for (size_t Line = 0; Start < Bytes; ++Line) {
        const char *Newline = memchr(Text + Start, '\n', Bytes - Start);
        if (!Newline && !EndOfFile) return 0u;
        size_t End = Newline ? (size_t)(Newline - Text) : Bytes;
        size_t Length = End - Start;
        if (Length && Text[End - 1u] == '\r') --Length;
        bool Marker = Length == 3u && !memcmp(Text + Start, "---", 3u);
        if (!Line && !Marker) return 0u;
        if (Line && Marker) return End + (Newline != NULL);
        Start = End + 1u;
    }
    return 0u;
}

static xvalue* xwork__skill_parse(cstr Text,
    char* Error, size_t Capacity)
{
    const char* Line = Text;
    xvalue* Object = NULL;
    xvalue* Active = NULL; /* Borrowed list while reading block items. */
    char BlockKey[96] = {0};
    char* Block = NULL;
    size_t BlockSize = 0u, BlockIndent = 0u;
    bool Fold = false, IgnoredBlock = false, FoundEnd = false;
    bool ListField = false, ArgumentList = false;
    cstr Failure = "Invalid Markdown frontmatter, duplicate field, or text limit";
    if (Error != NULL && Capacity != 0u) Error[0] = '\0';
    if (Text == NULL || strlen(Text) > XWORK_SKILL_TEXT_LIMIT ||
        !xrtUtf8Valid(xrtStrView(Text), NULL)) goto failed;
    if (strncmp(Line, "\xef\xbb\xbf", 3u) == 0) Line += 3;
    Object = xrtValueObject();
    if (Object == NULL) goto failed;
    if (strncmp(Line, "---\n", 4u) != 0 && strncmp(Line, "---\r\n", 5u) != 0) {
        goto failed;
    } else {
        Line = strchr(Line, '\n') + 1;
        while (*Line != '\0') {
            if (Line - Text > (ptrdiff_t)XWORK_SKILL_HEADER_LIMIT) goto failed;
            const char* End = strchr(Line, '\n');
            xstrview Raw = xrtStrViewN(Line, End != NULL ? (size_t)(End - Line) : strlen(Line));
            xstrview Trimmed = xrtStrTrim(Raw);
            size_t Indent = 0u, Colon = 0u;
            while (Indent < Raw.Size && Raw.Data[Indent] == ' ') ++Indent;
            if (BlockKey[0] != '\0' && (Indent != 0u || Trimmed.Size == 0u)) {
                size_t Skip, Bytes;
                if (BlockIndent == 0u && Indent != 0u) BlockIndent = Indent;
                Skip = Indent < BlockIndent ? Indent : BlockIndent;
                Bytes = Raw.Size - Skip;
                if (Bytes != 0u && Raw.Data[Raw.Size - 1u] == '\r') --Bytes;
                if (BlockSize + Bytes + 2u > 64u * 1024u) goto failed;
                if (BlockSize != 0u) Block[BlockSize++] = Fold ? ' ' : '\n';
                memcpy(Block + BlockSize, Raw.Data + Skip, Bytes);
                BlockSize += Bytes; Block[BlockSize] = '\0';
                Line = End != NULL ? End + 1 : Line + Raw.Size; continue;
            }
            if (BlockKey[0] != '\0') {
                xvalue* Value = xrtValueString(xrtStrViewN(Block, BlockSize));
                bool Ok = Value != NULL && xrtValueObjectSet(Object, xrtStrView(BlockKey), Value);
                xrtValueRelease(Value); xrtFree(Block); Block = NULL;
                BlockKey[0] = '\0'; BlockSize = BlockIndent = 0u;
                if (!Ok) goto failed;
            }
            if (Trimmed.Size == 3u && memcmp(Trimmed.Data, "---", 3u) == 0 && Indent == 0u) {
                Line = End != NULL ? End + 1 : Line + Raw.Size; FoundEnd = true; break;
            }
            if (Trimmed.Size == 0u || Trimmed.Data[0] == '#') {
                Line = End != NULL ? End + 1 : Line + Raw.Size; continue;
            }
            if (Indent != 0u) {
                if (Active && xrtValueType(Active)==XVALUE_OBJECT) {
                    size_t Split=0;while(Split<Trimmed.Size&&Trimmed.Data[Split]!=':')++Split;
                    if(!Split||Split==Trimmed.Size||Split>128)goto failed;
                    xstrview Key=xrtStrTrim(xrtStrViewN(Trimmed.Data,Split));
                    if(xrtValueObjectGet(Active,Key))goto failed;
                    xvalue* Item=xwork__skill_scalar(xrtStrTrim(xrtStrViewN(Trimmed.Data+Split+1,Trimmed.Size-Split-1)));
                    bool Ok=Item&&xrtValueType(Item)==XVALUE_STRING&&xrtValueObjectSet(Active,Key,Item);
                    xrtValueRelease(Item);if(!Ok)goto failed;
                } else if (Active != NULL && Trimmed.Size >= 2u &&
                    Trimmed.Data[0] == '-' && Trimmed.Data[1] == ' ') {
                    xvalue* Item = xwork__skill_scalar(xrtStrViewN(Trimmed.Data + 2, Trimmed.Size - 2u));
                    bool Ok = Item != NULL && xrtValueType(Item) == XVALUE_STRING &&
                        xrtValueArrayAppend(Active, Item);
                    xrtValueRelease(Item);
                    if (!Ok) goto failed;
                } else if (ListField) {
                    Failure = ArgumentList ? "Skill arguments require a list of identifiers" :
                                             "Skill metadata requires a list of strings";
                    goto failed;
                } else if (!IgnoredBlock) goto failed;
                Line = End != NULL ? End + 1 : Line + Raw.Size; continue;
            }
            Active = NULL; IgnoredBlock = false; ListField = false;
            while (Colon < Trimmed.Size && Trimmed.Data[Colon] != ':') ++Colon;
            if (Colon == 0u || Colon == Trimmed.Size || Colon >= 96u) goto failed;
            {
                xstrview Key = xrtStrTrim(xrtStrViewN(Trimmed.Data, Colon));
                xstrview Input = xrtStrTrim(xrtStrViewN(Trimmed.Data + Colon + 1u, Trimmed.Size - Colon - 1u));
                xvalue* Value;
                size_t i;
                for (i = 0u; i < Key.Size; ++i) {
                    unsigned char c = (unsigned char)Key.Data[i];
                    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                          (c >= '0' && c <= '9') || c == '-' || c == '_')) goto failed;
                }
                if (xrtValueObjectGet(Object, Key) != NULL ||
                    (Key.Size == 6u && memcmp(Key.Data, "prompt", 6u) == 0)) goto failed;
                if (Input.Size != 0u && (Input.Data[0] == '|' || Input.Data[0] == '>')) {
                    memcpy(BlockKey, Key.Data, Key.Size); BlockKey[Key.Size] = '\0';
                    Fold = Input.Data[0] == '>';
                    Block = (char*)xrtCalloc(64u * 1024u + 1u, 1u);
                    if (Block == NULL) goto failed;
                } else {
                    Value = Input.Size == 0u ? (xrtStrEqual(Key,XRT_STR_LITERAL("metadata"))?xrtValueObject():xrtValueArray()) : xwork__skill_scalar(Input);
                    if (Value == NULL || !xrtValueObjectSet(Object, Key, Value)) {
                        xrtValueRelease(Value); goto failed;
                    }
                    if (Input.Size == 0u) { Active = Value; IgnoredBlock = true;
                        ArgumentList = xrtStrEqual(Key, XRT_STR_LITERAL("arguments"));
                        ListField = ArgumentList ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("allowed-tools")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("tools")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("mcp")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("permissions")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("assets")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("scripts")) ||
                            xrtStrEqual(Key, XRT_STR_LITERAL("templates")); }
                    xrtValueRelease(Value);
                }
            }
            Line = End != NULL ? End + 1 : Line + Raw.Size;
        }
    }
    if (!FoundEnd || Block != NULL || (size_t)(Line - Text) !=
        xworkSkillHeaderBytes(Text, strlen(Text), true)) goto failed;
    {
        xvalue* Body = xrtValueString(xrtStrView(Line));
        bool Ok = Body != NULL && xrtValueObjectSet(Object, XRT_STR_LITERAL("prompt"), Body);
        xrtValueRelease(Body);
        if (!Ok) goto failed;
    }
    return Object;
failed:
    xrtFree(Block); xrtValueRelease(Object);
    if (Error != NULL && Capacity != 0u)
        snprintf(Error, Capacity, "%s", Failure);
    return NULL;
}

/* Prompt substitution only: no shell evaluation, variable expansion or execution. */
#define XWORK_SKILL_ARGUMENT_BYTES 16384u
#define XWORK_SKILL_RENDER_BYTES (2u * 1024u * 1024u)

typedef struct xwork__skill_arguments {
    char* Text;
    xstrview* Items;
    size_t Count, Capacity;
} xwork__skill_arguments;

static bool xwork__skill_argument_space(char c)
{
    return c==' '||c=='\t'||c=='\r'||c=='\n';
}

static bool xwork__skill_argument_identifier(char c)
{
    return (c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='_';
}

static bool xwork__skill_split_arguments(cstr Raw,xwork__skill_arguments* Split)
{
    size_t Length=strlen(Raw);
    if(Length>XWORK_SKILL_ARGUMENT_BYTES)return false;
    Split->Text=xrtMalloc(Length+1);
    if(!Split->Text)return false;
    char* Out=Split->Text;
    const char* p=Raw;
    while(*p) {
        while(xwork__skill_argument_space(*p))++p;
        if(!*p)break;
        char* Start=Out;
        char Quote=0;
        while(*p && (Quote||!xwork__skill_argument_space(*p))) {
            if((*p=='\''||*p=='"') && (!Quote||Quote==*p)) {
                Quote=Quote?0:*p;++p;continue;
            }
            if(*p=='\\' && Quote!='\'' && p[1] &&
                (p[1]=='\\'||p[1]=='"'||(!Quote&&(p[1]=='\''||xwork__skill_argument_space(p[1])))))++p;
            *Out++=*p++;
        }
        /* An unfinished quote consumes the rest of this input, without failing
         * the conversation. Ordinary Windows path backslashes remain literal. */
        if(!xwork__skill_grow((void**)&Split->Items,&Split->Capacity,Split->Count+1,
                sizeof(*Split->Items),XWORK_SKILL_ARGUMENT_BYTES+1))return false;
        Split->Items[Split->Count++]=xrtStrViewN(Start,(size_t)(Out-Start));
    }
    *Out=0;return true;
}

/* Returns the original placeholder length; a missing index has no replacement.
 * Named optional positions expand to empty, matching Claude Code semantics. */
static size_t xwork__skill_argument_token(cstr p,cstr Raw,const xwork__skill_arguments* Split,
    const char* const* Names,size_t NameCount,xstrview* Value,bool* Receives)
{
    if(*p!='$')return 0;
    const char* Start=p++;
    bool Indexed=*p>='0'&&*p<='9';
    bool Brackets=false;
    size_t Index=0;
    bool Overflow=false;
    if(!Indexed) {
        const char* Name=p;
        while(xwork__skill_argument_identifier(*p))++p;
        size_t Size=(size_t)(p-Name);
        if(Size==9 && !memcmp(Name,"ARGUMENTS",9)) {
            if(*p!='[') {*Value=xrtStrView(Raw);*Receives=true;return (size_t)(p-Start);}
            Brackets=true;Indexed=true;++p;
            if(*p<'0'||*p>'9')return 0;
        } else {
            for(size_t i=0;i<NameCount;i++)if(strlen(Names[i])==Size&&!memcmp(Name,Names[i],Size)) {
                *Value=i<Split->Count?Split->Items[i]:XRT_STR_LITERAL("");
                *Receives=true;return (size_t)(p-Start);
            }
            return 0;
        }
    }
    if(Indexed) {
        while(*p>='0'&&*p<='9') {
            size_t Digit=(size_t)(*p++-'0');
            if(Index>(SIZE_MAX-Digit)/10)Overflow=true;
            if(!Overflow)Index=Index*10+Digit;
        }
        if(Brackets && *p++!=']')return 0;
        if(!Overflow && Index<Split->Count){*Value=Split->Items[Index];*Receives=true;}
        return (size_t)(p-Start);
    }
    return 0;
}

static bool xwork__skill_render_copy(char* Out,size_t* Bytes,xstrview Value)
{
    if(Value.Size>=XWORK_SKILL_RENDER_BYTES-*Bytes)return false;
    if(Out && Value.Size)memcpy(Out+*Bytes,Value.Data,Value.Size);
    *Bytes+=Value.Size;return true;
}

static bool xwork__skill_render_pass(cstr Text,cstr Directory,cstr Raw,
    const xwork__skill_arguments* Split,const char* const* Names,size_t NameCount,
    char* Out,size_t* Bytes)
{
    static const char* const Dirs[]={"${SKILL_DIR}","${CLAUDE_SKILL_DIR}","${ZCODE_SKILL_DIR}"};
    bool Received=false;
    *Bytes=0;
    for(const char* p=Text;*p;) {
        size_t Length=0;
        for(size_t i=0;i<sizeof(Dirs)/sizeof(Dirs[0]);i++)if(!strncmp(p,Dirs[i],strlen(Dirs[i]))) {
            Length=strlen(Dirs[i]);break;
        }
        if(Length) {
            if(!xwork__skill_render_copy(Out,Bytes,xrtStrView(Directory)))return false;
            p+=Length;continue;
        }
        if(*p=='\\') {
            size_t Slashes=0;while(p[Slashes]=='\\')++Slashes;
            xstrview Ignored={0};bool Receives=false;
            Length=Slashes==1?xwork__skill_argument_token(p+1,Raw,Split,Names,NameCount,&Ignored,&Receives):0;
            if(Length) {
                if(!xwork__skill_render_copy(Out,Bytes,xrtStrViewN(p+1,Length)))return false;
                p+=Length+1;continue;
            }
            if(!xwork__skill_render_copy(Out,Bytes,xrtStrViewN(p,Slashes)))return false;
            p+=Slashes;continue;
        }
        xstrview Value={0};bool Receives=false;
        Length=xwork__skill_argument_token(p,Raw,Split,Names,NameCount,&Value,&Receives);
        if(!Length){Length=1;Value=xrtStrViewN(p,1);}
        else if(!Receives)Value=xrtStrViewN(p,Length);
        Received=Received||Receives;
        if(!xwork__skill_render_copy(Out,Bytes,Value))return false;
        p+=Length;
    }
    if(*Raw && !Received &&
        (!xwork__skill_render_copy(Out,Bytes,XRT_STR_LITERAL("\n\nARGUMENTS: "))||
         !xwork__skill_render_copy(Out,Bytes,xrtStrView(Raw))))return false;
    if(Out)Out[*Bytes]=0;
    return true;
}

static char* xwork__skill_render_arguments(cstr Text,cstr Directory,cstr Arguments,
    const char* const* Names,size_t NameCount)
{
    if(!Text||!Directory||(!Names&&NameCount))return NULL;
    cstr Raw=Arguments?Arguments:"";
    xwork__skill_arguments Split={0};
    char* Result=NULL;
    size_t Bytes=0;
    if(xwork__skill_split_arguments(Raw,&Split) &&
        xwork__skill_render_pass(Text,Directory,Raw,&Split,Names,NameCount,NULL,&Bytes)) {
        Result=xrtMalloc(Bytes+1);
        if(Result && !xwork__skill_render_pass(Text,Directory,Raw,&Split,Names,NameCount,Result,&Bytes)) {
            xrtFree(Result);Result=NULL;
        }
    }
    xrtFree(Split.Items);xrtFree(Split.Text);
    return Result;
}

enum xwork_skill_list_kind {
    XWORK_SKILL_TOOLS, XWORK_SKILL_MCP, XWORK_SKILL_PERMISSIONS, XWORK_SKILL_ARGUMENTS,
    XWORK_SKILL_SCRIPTS, XWORK_SKILL_TEMPLATES, XWORK_SKILL_ASSETS, XWORK_SKILL_LIST_COUNT
};

typedef struct xwork_skill_list {
    char **Items;
    size_t Count, Capacity;
} xwork_skill_list;

struct xwork_skill_document {
    char *Name, *Description, *Version, *License, *Compatibility, *ArgumentHint;
    char *Body;
    bool AutoInvoke, UserInvocable, AutoResources;
    char Digest[65];
    xwork_skill_list Lists[XWORK_SKILL_LIST_COUNT];
};

static bool xwork__skill_text(const xvalue *Object, const char *Key, size_t Limit, bool Required,
                              char **Output)
{
    const xvalue *Value = xrtValueObjectGet(Object, xrtStrView(Key));
    xstrview Text;
    if (!Value) return !Required;
    if (!xrtValueGetString(Value, &Text) || Text.Size > Limit || memchr(Text.Data, 0, Text.Size) ||
        (Required && !xrtStrTrim(Text).Size)) return false;
    *Output = xrtStrDupN(Text.Data, Text.Size);
    return *Output != NULL;
}

static bool xwork__skill_option(const xvalue *Object, const char *Key, bool Default, bool *Output)
{
    const xvalue *Value = Object ? xrtValueObjectGet(Object, xrtStrView(Key)) : NULL;
    xstrview Text;
    *Output = Default;
    if (!Value) return true;
    if (xrtValueType(Value) == XVALUE_BOOL) return xrtValueGetBool(Value, Output);
    if (!xrtValueGetString(Value, &Text)) return false;
    if (xrtStrEqual(Text, XRT_STR_LITERAL("true"))) *Output = true;
    else if (xrtStrEqual(Text, XRT_STR_LITERAL("false"))) *Output = false;
    else return false;
    return true;
}

bool xwork__skill_identifier(xstrview Name, bool Argument)
{
    if (!Name.Size || Name.Size > 64u || Name.Data[0] == '.' || Name.Data[Name.Size-1] == '.')
        return false;
    if (Argument && xrtStrEqual(Name, XRT_STR_LITERAL("ARGUMENTS"))) return false;
    for (size_t i = 0; i < Name.Size; ++i) {
        char c = Name.Data[i];
        if (c == '_' || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) continue;
        if ((!Argument || i) && c >= '0' && c <= '9') continue;
        if (!Argument && (c == '-' || (c == '.' && i && Name.Data[i-1] != '.'))) continue;
        return false;
    }
    return true;
}

bool xworkSkillResourcePathValid(const char *Path)
{
    if (!Path || !*Path || strlen(Path) > 1024u || !xrtUtf8Valid(xrtStrView(Path), NULL))
        return false;
    for (const char *Part = Path; ; ) {
        size_t N = strcspn(Part, "/");
        if (!N || N > 255u || Part[N-1] == '.' || Part[N-1] == ' ') return false;
        for (size_t i = 0; i < N; ++i)
            if ((unsigned char)Part[i] < 32u || strchr("\\:*?\"<>|", Part[i])) return false;
        size_t Base = strcspn(Part, "./");
        if (Base == 3u || Base == 4u) {
            char Lower[5] = {0};
            for (size_t i = 0; i < Base; ++i) Lower[i] = (char)tolower((unsigned char)Part[i]);
            if (!strcmp(Lower, "con") || !strcmp(Lower, "prn") || !strcmp(Lower, "aux") ||
                !strcmp(Lower, "nul") || ((!strncmp(Lower, "com", 3u) || !strncmp(Lower, "lpt", 3u)) &&
                Lower[3] >= '1' && Lower[3] <= '9')) return false;
        }
        if (!Part[N]) return true;
        Part += N + 1;
    }
}

static bool xwork__skill_add(xwork_skill_list *List, size_t Kind, xstrview Item)
{
    static const char *const Prefixes[] = {"scripts/", "templates/", "assets/"};
    bool Path = Kind >= XWORK_SKILL_SCRIPTS;
    if (!Item.Size || Item.Size > 1024u || memchr(Item.Data, 0, Item.Size) ||
        (!Path && !xwork__skill_identifier(Item, Kind == XWORK_SKILL_ARGUMENTS))) return false;
    char *Copy = xrtStrDupN(Item.Data, Item.Size);
    if (!Copy) return false;
    if (Path) {
        const char *Prefix = Prefixes[Kind-XWORK_SKILL_SCRIPTS];
        if (!xworkSkillResourcePathValid(Copy) || strncmp(Copy, Prefix, strlen(Prefix))) goto fail;
    }
    for (size_t i = 0; i < List->Count; ++i)
        if (!strcmp(Copy, List->Items[i])) goto fail;
    if (!xwork__skill_grow((void **)&List->Items, &List->Capacity, List->Count + 1u,
                            sizeof(*List->Items), Path ? 1024u : 128u)) goto fail;
    List->Items[List->Count++] = Copy;
    return true;
fail:
    xrtFree(Copy);
    return false;
}

/* JSON arrays, YAML block/flow lists and whitespace-separated IDs. Never
 * interpret a tool permission pattern as an executable grant. */
static bool xwork__skill_list(xwork_skill_list *List, size_t Kind, const xvalue *Value)
{
    xstrview Text;
    if (!Value) return true;
    if (xrtValueType(Value) == XVALUE_ARRAY) {
        for (size_t i = 0; i < xrtValueCount(Value); ++i)
            if (!xrtValueGetString(xrtValueArrayGet(Value, i), &Text) ||
                !xwork__skill_add(List, Kind, Text)) return false;
        return true;
    }
    if (!xrtValueGetString(Value, &Text)) return false;
    Text = xrtStrTrim(Text);
    bool Flow = Text.Size && Text.Data[0] == '[';
    if (Flow) {
        if (Text.Size < 2 || Text.Data[Text.Size-1] != ']') return false;
        Text = xrtStrTrim(xrtStrViewN(Text.Data+1, Text.Size-2));
    }
    if (!Text.Size) return Flow;
    size_t Start = 0;
    char Quote = 0;
    for (size_t i = 0; i <= Text.Size; ++i) {
        char c = i < Text.Size ? Text.Data[i] : ',';
        if (Quote) {
            if (c == '\\' && Quote == '"') ++i;
            else if (c == Quote) Quote = 0;
            continue;
        }
        if (c == '\'' || c == '"') { Quote = c; continue; }
        if (c != ',' && (Flow || (c != ' ' && c != '\t'))) continue;
        xstrview Part = xrtStrTrim(xrtStrViewN(Text.Data+Start, i-Start));
        Start = i+1;
        if (!Part.Size && !Flow) continue;
        xvalue *Scalar = xwork__skill_scalar(Part);
        xstrview Name;
        bool Ok = Scalar && xrtValueGetString(Scalar, &Name) && xwork__skill_add(List, Kind, Name);
        xrtValueRelease(Scalar);
        if (!Ok) return false;
    }
    return !Quote && List->Count > 0;
}

void xworkSkillDestroy(xwork_skill_document *Document)
{
    if (!Document) return;
    for (size_t k = 0; k < XWORK_SKILL_LIST_COUNT; ++k) {
        xwork_skill_list *List = &Document->Lists[k];
        for (size_t i = 0; i < List->Count; ++i) xrtFree(List->Items[i]);
        xrtFree(List->Items);
    }
    xrtFree(Document->Name);
    xrtFree(Document->Description);
    xrtFree(Document->Version);
    xrtFree(Document->License);
    xrtFree(Document->Compatibility);
    xrtFree(Document->ArgumentHint);
    xrtFree(Document->Body);
    xrtFree(Document);
}

static bool xwork__skill_metadata(xwork_skill_document *D, const xvalue *Object, xwork_error *Error)
{
    static const char *const Unsupported[] = {
        "context", "agent", "model", "effort", "hooks", "shell", "paths", "disallowed-tools"
    };
    static const char *const Keys[XWORK_SKILL_LIST_COUNT] = {
        "tools", "mcp", "permissions", "arguments", "scripts", "templates", "assets"
    };
    const xvalue *Meta = xrtValueObjectGet(Object, XRT_STR_LITERAL("metadata"));
    const xvalue *Allowed = xrtValueObjectGet(Object, XRT_STR_LITERAL("allowed-tools"));
    bool Disabled;
    for (size_t i = 0; i < sizeof(Unsupported) / sizeof(*Unsupported); ++i) {
        if (xrtValueObjectGet(Object, xrtStrView(Unsupported[i]))) {
            char Message[192];
            snprintf(Message, sizeof(Message), "Skill field '%s' requires unsupported execution behavior",
                     Unsupported[i]);
            xwork__set_error(Error, XWORK_ERROR_POLICY, Message);
            return false;
        }
    }
    if (!xwork__skill_text(Object, "name", 256u, true, &D->Name) ||
        !xwork__skill_text(Object, "description", 4096u, true, &D->Description) ||
        !xwork__skill_text(Object, "version", 1024u, false, &D->Version) ||
        !xwork__skill_text(Object, "license", 1024u, false, &D->License) ||
        !xwork__skill_text(Object, "compatibility", 1024u, false, &D->Compatibility) ||
        !xwork__skill_text(Object, "argument-hint", 256u, false, &D->ArgumentHint) ||
        !xwork__skill_text(Object, "prompt", XWORK_SKILL_TEXT_LIMIT, false, &D->Body) || !D->Body ||
        (D->ArgumentHint && strpbrk(D->ArgumentHint, "\r\n")) || strpbrk(D->Name, "\r\n")) {
        xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill text; name and description are required");
        return false;
    }
    if ((Meta && xrtValueType(Meta) != XVALUE_OBJECT) ||
        !xwork__skill_option(Object, "disable-model-invocation", false, &Disabled) ||
        !xwork__skill_option(Object, "user-invocable", true, &D->UserInvocable) ||
        !xwork__skill_option(Meta, "opencode/autoinvoke", true, &D->AutoInvoke)) {
        xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill invocation controls");
        return false;
    }
    D->AutoInvoke = D->AutoInvoke && !Disabled;
    if (xrtValueObjectGet(Object, XRT_STR_LITERAL("when_to_use"))) {
        char *When = NULL;
        if (!xwork__skill_text(Object, "when_to_use", 4096u, true, &When) ||
            strlen(When) + strlen(D->Description) >= 4096u) {
            xrtFree(When);
            xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill use description");
            return false;
        }
        size_t Size = strlen(D->Description) + strlen(When) + 2u;
        char *Combined = xrtMalloc(Size);
        if (Combined) snprintf(Combined, Size, "%s %s", D->Description, When);
        xrtFree(When);
        if (!Combined) {
            xwork__set_error(Error, XWORK_ERROR_OUT_OF_MEMORY, "Cannot allocate Skill description");
            return false;
        }
        xrtFree(D->Description);
        D->Description = Combined;
    }
    D->AutoResources = true;
    for (size_t k = 0; k < XWORK_SKILL_LIST_COUNT; ++k) {
        const xvalue *List = xrtValueObjectGet(Object, xrtStrView(Keys[k]));
        if (k == XWORK_SKILL_TOOLS && Allowed) {
            if (List) {
                xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Conflicting tools and allowed-tools");
                return false;
            }
            List = Allowed;
        }
        if (k >= XWORK_SKILL_SCRIPTS && List) D->AutoResources = false;
        if (!xwork__skill_list(&D->Lists[k], k, List)) {
            char Message[160];
            snprintf(Message, sizeof(Message), "Invalid or duplicate Skill %s entry", Keys[k]);
            xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, Message);
            return false;
        }
    }
    return true;
}

xwork_skill_document *xworkSkillParse(const char *Text, size_t Bytes, xwork_error *Error)
{
    char Reason[160] = {0};
    xworkErrorInit(Error);
    if (!Text || !Bytes || Bytes > XWORK_SKILL_TEXT_LIMIT || memchr(Text, 0, Bytes)) {
        xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Expected a bounded Skill document");
        return NULL;
    }
    char *Copy = xrtStrDupN(Text, Bytes);
    xvalue *Object = Copy ? xwork__skill_parse(Copy, Reason, sizeof(Reason)) : NULL;
    xrtFree(Copy);
    if (!Object) {
        xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, Reason[0] ? Reason : "Cannot read Skill document");
        return NULL;
    }
    xwork_skill_document *D = xrtCalloc(1, sizeof(*D));
    if (!D || !xwork__source_digest(Text, Bytes, D->Digest)) {
        xwork__set_error(Error, XWORK_ERROR_OUT_OF_MEMORY, "Cannot allocate Skill document");
        xworkSkillDestroy(D);
        D = NULL;
    } else if (!xwork__skill_metadata(D, Object, Error)) {
        xworkSkillDestroy(D);
        D = NULL;
    }
    xrtValueRelease(Object);
    return D;
}

static xwork_skill_strings xwork__skill_strings(const xwork_skill_list *List)
{
    xwork_skill_strings Strings = {(const char *const *)List->Items, List->Count};
    return Strings;
}

bool xworkSkillInfo(const xwork_skill_document *D, xwork_skill_info *Info)
{
    if (Info) memset(Info, 0, sizeof(*Info));
    if (!D || !Info) return false;
    Info->Name = D->Name;
    Info->Description = D->Description;
    Info->Version = D->Version;
    Info->License = D->License;
    Info->Compatibility = D->Compatibility;
    Info->ArgumentHint = D->ArgumentHint;
    Info->Digest = D->Digest;
    Info->AutoInvoke = D->AutoInvoke;
    Info->UserInvocable = D->UserInvocable;
    Info->AutoResources = D->AutoResources;
    Info->BodyBytes = strlen(D->Body);
    Info->Tools = xwork__skill_strings(&D->Lists[XWORK_SKILL_TOOLS]);
    Info->Mcp = xwork__skill_strings(&D->Lists[XWORK_SKILL_MCP]);
    Info->Permissions = xwork__skill_strings(&D->Lists[XWORK_SKILL_PERMISSIONS]);
    Info->Arguments = xwork__skill_strings(&D->Lists[XWORK_SKILL_ARGUMENTS]);
    Info->Scripts = xwork__skill_strings(&D->Lists[XWORK_SKILL_SCRIPTS]);
    Info->Templates = xwork__skill_strings(&D->Lists[XWORK_SKILL_TEMPLATES]);
    Info->Assets = xwork__skill_strings(&D->Lists[XWORK_SKILL_ASSETS]);
    return true;
}

char *xworkSkillExpand(const char *Text, const char *Directory, const char *Arguments,
                        const char *const *Names, size_t NameCount, xwork_error *Error)
{
    xworkErrorInit(Error);
    if (!Text || !Directory || NameCount > 128u || (NameCount && !Names) ||
        strlen(Text) >= XWORK_SKILL_RENDER_BYTES || !xrtUtf8Valid(xrtStrView(Text), NULL) ||
        strlen(Directory) > 4096u || !xrtUtf8Valid(xrtStrView(Directory), NULL) ||
        (Arguments && !xrtUtf8Valid(xrtStrView(Arguments), NULL))) goto invalid;
    for (size_t i = 0; i < NameCount; ++i) {
        if (!Names[i] || !xwork__skill_identifier(xrtStrView(Names[i]), true)) goto invalid;
        for (size_t j = 0; j < i; ++j)
            if (!strcmp(Names[i], Names[j])) goto invalid;
    }
    char *Result = xwork__skill_render_arguments(Text, Directory, Arguments, Names, NameCount);
    if (!Result) xwork__set_error(Error, XWORK_ERROR_LIMIT, "Skill arguments or expanded text exceed available capacity");
    return Result;
invalid:
    xwork__set_error(Error, XWORK_ERROR_INVALID_ARGUMENT, "Invalid Skill rendering inputs");
    return NULL;
}

char *xwork__skill_invoke_document(const xwork_skill_document *D, const char *Directory,
                                    const char *Arguments, xwork_error *Error)
{
    xwork_skill_strings Names = xwork__skill_strings(&D->Lists[XWORK_SKILL_ARGUMENTS]);
    return xworkSkillExpand(D->Body, Directory, Arguments, Names.Items, Names.Count, Error);
}
