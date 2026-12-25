#include "../internal/xllm_internal.h"

/* Dialect registry: providers resolve to a wire-dialect vtable. GLM rides
 * the completions dialect with provider tweak flags; Responses and Anthropic
 * register their own tables as they land. */

const xllm_dialect_ops *xllm__dialect_ops_for(xllm_provider eProvider)
{
    switch (eProvider)
    {
    case XLLM_PROVIDER_GLM:
    case XLLM_PROVIDER_OPENAI_COMPAT:
        return xllm__dialect_completions();
    case XLLM_PROVIDER_OPENAI_RESPONSES:
        return xllm__dialect_responses();
    case XLLM_PROVIDER_ANTHROPIC:
        return xllm__dialect_anthropic();
    default:
        return NULL;
    }
}

/* Provider strict mode has a narrower contract than a tool's JSON Schema.
 * Keep optional fields optional: do not invent required/null arguments or
 * rewrite schemas that the local tool validator and executor already use. */
static bool xllm__strict_schema(const xvalue* Schema, unsigned Depth)
{
    if (!Schema || xrtValueType(Schema) != XVALUE_OBJECT || Depth > 48u) return false;
    const xvalue* Type = xrtValueObjectGet(Schema, XRT_STR_LITERAL("type"));
    xstrview Name = {0}; bool Object = false, Array = false;
    if (xrtValueGetString(Type, &Name)) {
        Object = Name.Size == 6u && !memcmp(Name.Data, "object", 6u);
        Array = Name.Size == 5u && !memcmp(Name.Data, "array", 5u);
    } else if (xrtValueType(Type) == XVALUE_ARRAY) {
        if (!xrtValueCount(Type)) return false;
        for (size_t i = 0u; i < xrtValueCount(Type); ++i) {
            if (!xrtValueGetString(xrtValueArrayGet(Type, i), &Name)) return false;
            Object |= Name.Size == 6u && !memcmp(Name.Data, "object", 6u);
            Array |= Name.Size == 5u && !memcmp(Name.Data, "array", 5u);
        }
    } else if (!xrtValueObjectGet(Schema, XRT_STR_LITERAL("$ref")) &&
        !xrtValueObjectGet(Schema, XRT_STR_LITERAL("anyOf"))) return false;
    if (Object) {
        const xvalue* Properties = xrtValueObjectGet(Schema, XRT_STR_LITERAL("properties"));
        const xvalue* Required = xrtValueObjectGet(Schema, XRT_STR_LITERAL("required"));
        bool Additional = true;
        if (xrtValueType(Properties) != XVALUE_OBJECT || xrtValueType(Required) != XVALUE_ARRAY ||
            xrtValueCount(Properties) != xrtValueCount(Required) ||
            !xrtValueGetBool(xrtValueObjectGet(Schema, XRT_STR_LITERAL("additionalProperties")), &Additional) || Additional) return false;
        for (size_t i = 0u; i < xrtValueCount(Properties); ++i) {
            xstrview Key = {0}; const xvalue* Property = xrtValueObjectAt(Properties, i, &Key); size_t Matches = 0u;
            for (size_t j = 0u; j < xrtValueCount(Required); ++j) {
                xstrview Field = {0};
                if (!xrtValueGetString(xrtValueArrayGet(Required, j), &Field)) return false;
                if (Field.Size == Key.Size && !memcmp(Field.Data, Key.Data, Key.Size)) ++Matches;
            }
            if (Matches != 1u || !xllm__strict_schema(Property, Depth + 1u)) return false;
        }
    }
    if (Array && !xllm__strict_schema(xrtValueObjectGet(Schema, XRT_STR_LITERAL("items")), Depth + 1u)) return false;
    /* A conservative subset. An unsupported strict keyword still keeps its
     * original best-effort schema and local validation; only strict is false. */
    static const char* const Unsupported[] = {"allOf", "oneOf", "not", "if", "then", "else",
        "dependentRequired", "dependentSchemas", "patternProperties", "prefixItems", "default"};
    for (size_t i = 0u; i < sizeof(Unsupported) / sizeof(Unsupported[0]); ++i)
        if (xrtValueObjectGet(Schema, xrtStrView(Unsupported[i]))) return false;
    const xvalue* Any = xrtValueObjectGet(Schema, XRT_STR_LITERAL("anyOf"));
    if (Any) {
        if (xrtValueType(Any) != XVALUE_ARRAY || !xrtValueCount(Any)) return false;
        for (size_t i = 0u; i < xrtValueCount(Any); ++i)
            if (!xllm__strict_schema(xrtValueArrayGet(Any, i), Depth + 1u)) return false;
    }
    const xvalue* Defs = xrtValueObjectGet(Schema, XRT_STR_LITERAL("$defs"));
    if (Defs) {
        if (xrtValueType(Defs) != XVALUE_OBJECT) return false;
        for (size_t i = 0u; i < xrtValueCount(Defs); ++i)
            if (!xllm__strict_schema(xrtValueObjectAt(Defs, i, NULL), Depth + 1u)) return false;
    }
    return true;
}

static bool xllm__strict_root(const xvalue* Schema)
{
    xstrview RootType = {0};
    return Schema && !xrtValueObjectGet(Schema, XRT_STR_LITERAL("anyOf")) &&
        xrtValueGetString(xrtValueObjectGet(Schema, XRT_STR_LITERAL("type")), &RootType) &&
        RootType.Size == 6u && !memcmp(RootType.Data, "object", 6u) && xllm__strict_schema(Schema, 0u);
}

/* Validate before the original bytes are copied. A false strict flag is
 * never permission to mutate required, nullability or property types. */
bool xllm__tool_mode(const xllm_tool *tool, const char *schema, bool supported,
                     bool required, bool *strict, xllm_error *error)
{
    xstrview text = xrtStrView(schema);
    *strict = false;
    if (!tool->sName || !*tool->sName || !xrtJsonValid(text))
        goto invalid;
    if (tool->bStrict && supported)
    {
        xvalue *root = xrtJsonParse(text);
        if (!root)
        {
            xllm__error_set(error, XLLM_ERROR_OUT_OF_MEMORY, "cannot inspect tool schema");
            return false;
        }
        *strict = xllm__strict_root(root);
        xrtValueRelease(root);
    }
    if (tool->bStrict && required && !*strict)
    {
        xllm__error_set(error, XLLM_ERROR_INVALID_ARGUMENT,
                        "strict tool schema cannot be represented by the selected provider");
        return false;
    }
    return true;
invalid:
    xllm__error_set(error, XLLM_ERROR_INVALID_ARGUMENT,
                    "tool has an invalid name or JSON parameter schema");
    return false;
}

const char *xllm__effort(const xllm_client *client, const xllm_request *request)
{
    const char *value = request->sReasoningEffort;
    if (!value || !*value)
    {
        if (client->bHasModelProfile &&
            !(client->tModelProfile.uCapabilities & XLLM_CAP_REASONING_CONTROL))
            return NULL;
        value = client->sReasoningEffort;
    }
    if (!value || !*value || !strcmp(value, "default"))
        return NULL;
    if (!strcmp(value, "off") || !strcmp(value, "none"))
    {
        if (client->bHasModelProfile && request->bAllowOptionalControls &&
            !(client->tModelProfile.uCapabilities & XLLM_CAP_REASONING_CONTROL))
            return NULL;
        return "none";
    }
    return value;
}
