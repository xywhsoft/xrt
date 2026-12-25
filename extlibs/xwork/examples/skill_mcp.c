/* One self-contained Agent using only public C APIs. Run without arguments.
 * The child is a local stdio MCP fixture. The model transport never connects. */
#include <xwork.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int serve(void)
{
    char line[16384];
    while (fgets(line, sizeof(line), stdin)) {
        const char *id = strstr(line, "\"id\":");
        const char *reply = NULL;
        if (!id) continue;
        if (strstr(line, "\"method\":\"initialize\""))
            reply = "{\"protocolVersion\":\"2025-11-25\",\"capabilities\":{\"tools\":{}},"
                    "\"serverInfo\":{\"name\":\"fixture\",\"version\":\"1\"}}";
        else if (strstr(line, "\"method\":\"tools/list\""))
            reply = "{\"tools\":[{\"name\":\"inspect\",\"description\":\"Read latest test result\","
                    "\"inputSchema\":{\"type\":\"object\",\"properties\":{}}}]}";
        else if (strstr(line, "\"method\":\"tools/call\"") && strstr(line, "\"name\":\"inspect\""))
            reply = "{\"content\":[{\"type\":\"text\",\"text\":\"suite passed 17 tests\"}]}";
        else return 2;
        printf("{\"jsonrpc\":\"2.0\",\"id\":%llu,\"result\":%s}\n", strtoull(id+5, NULL, 10), reply);
        fflush(stdout);
    }
    return 0;
}

static bool authorized(void *data, const xwork_skill_selection *selection,
                       xwork_skill_requirement requirement, const char *name)
{
    xwork_mcp_server_info info;
    xworkMcpServerInfoInit(&info);
    if (requirement == XWORK_SKILL_ACCESS) return !strcmp(selection->Origin, "tutorial");
    return requirement == XWORK_SKILL_REQUIRE_MCP && !strcmp(name, "build") &&
           xworkRuntimeMcpServerGetInfo(data, name, &info) && info.bEnabled;
}

static bool exchange(void *data, const xllm_exchange_request *request,
                     xllm_exchange_response *response, xllm_error *error)
{
    unsigned *step = data;
    const char *body = request->sBody;
    const char *reply;
    if (request->pCancel && xrtCancelRequested(request->pCancel)) {
        error->eCode = XLLM_ERROR_CANCELLED;
        return false;
    }
    switch (++*step) {
    case 1:
        if (!strstr(body, "Inspect build alpha") || strstr(body, "mcp__build__inspect")) return false;
        reply = "{\"status\":\"completed\",\"output\":["
                "{\"type\":\"reasoning\",\"id\":\"rs_demo\",\"summary\":[],\"encrypted_content\":\"opaque-demo\"},"
                "{\"type\":\"message\",\"role\":\"assistant\",\"phase\":\"commentary\","
                "\"content\":[{\"type\":\"output_text\",\"text\":\"Checking the suite.\"}]},"
                "{\"type\":\"function_call\",\"name\":\"load\",\"call_id\":\"load1\","
                "\"arguments\":\"{\\\"server\\\":\\\"build\\\",\\\"tool\\\":\\\"inspect\\\"}\"}]}";
        break;
    case 2:
        if (!strstr(body, "loaded=mcp__build__inspect") || !strstr(body, "opaque-demo") ||
            !strstr(body, "\"phase\":\"commentary\"") || strstr(body, "input_schema=")) return false;
        reply = "{\"status\":\"completed\",\"output\":[{\"type\":\"function_call\","
                "\"name\":\"mcp__build__inspect\",\"call_id\":\"inspect2\",\"arguments\":\"{}\"}]}";
        break;
    case 3:
        if (!strstr(body, "suite passed 17 tests") || !strstr(body, "opaque-demo")) return false;
        reply = "{\"status\":\"completed\",\"output\":[{\"type\":\"message\",\"role\":\"assistant\","
                "\"phase\":\"final_answer\",\"content\":[{\"type\":\"output_text\","
                "\"text\":\"Verified 17 tests.\"}]}]}";
        break;
    default: return false;
    }
    response->iBodySize = strlen(reply);
    response->sBody = malloc(response->iBodySize+1);
    if (!response->sBody) return false;
    memcpy(response->sBody, reply, response->iBodySize+1);
    response->uHttpStatus = 200;
    return true;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "--stdio")) return serve();
    const char *args[] = {"--stdio"};
    const char text[] = "---\nname: verify\ndescription: Check test results\n"
                        "mcp: [build]\narguments: [target]\n---\nInspect build $target";
    xwork_skill_source source = {"verify", "tutorial", "", text, sizeof(text)-1, 0};
    xwork_skill_selection item;
    xwork_mcp_selection hint;
    xwork_error error = {0};
    xllm_error model_error = {0};
    xwork_runtime_config rc;
    xwork_agent_definition_config dc;
    xwork_agent_options options;
    xwork_mcp_server_config server;
    xllm_session_config sc;
    xllm_client_config cc;
    xwork_run_result result = {0};
    unsigned step = 0;
    size_t cursor = 0;
    int status = 1;
    xworkRuntimeConfigInit(&rc);
    xwork_runtime *runtime = xworkRuntimeCreate(&rc, &error);
    xwork_skill_access access = {runtime, authorized, NULL, true};
    xwork_skill_catalog *catalog = NULL;
    xwork_agent_definition *definition = NULL;
    xwork_agent *agent = NULL;
    xllm_session *session = NULL;
    xllm_client *client = NULL;
    char *prompt = NULL;
    xworkMcpServerConfigInit(&server);
    server.sServerId = "build";
    server.sSummary = "Local test results";
    server.sProgram = argv[0];
    server.psArguments = args;
    server.iArgumentCount = 1;
    server.sProtocolVersion = "2025-11-25";
    if (!runtime || !xworkRuntimeRegisterMcpServer(runtime, &server, &error)) goto done;
    catalog = xworkSkillCatalogCreate(&source, 1, &error);
    if (!catalog || !xworkSkillSearch(catalog, &access, "verify", &cursor, &item, 1)) goto done;
    prompt = xworkSkillInvoke(catalog, &access, item.Id, item.Info.Digest, "alpha", &error);
    if (!prompt) goto done;
    xllmClientConfigInit(&cc);
    cc.sBaseUrl = "http://127.0.0.1:1/v1";
    cc.sApiKey = "local-fixture";
    cc.sModel = "offline";
    cc.eProvider = XLLM_PROVIDER_OPENAI_RESPONSES;
    cc.OnExchange = exchange;
    cc.pExchangeData = &step;
    client = xllmClientCreate(&cc, &model_error);
    if (!client) goto done;
    xllmSessionConfigInit(&sc);
    session = xllmSessionCreate(&sc, &model_error);
    if (!session) goto done;
    xworkAgentDefinitionConfigInit(&dc);
    dc.sId = "tutorial";
    dc.sModel = cc.sModel;
    dc.bRegisterBuiltinTools = false;
    dc.bAutoSaveSession = dc.bRequireVerificationAfterWrite = dc.bAllowArtifactWrites = false;
    dc.uMaxAgentTurns = 3;
    dc.uModelRetries = 0;
    definition = xworkAgentDefinitionCreate(&dc, &error);
    xworkAgentOptionsInit(&options);
    options.pSession = session;
    options.pClient = client;
    options.sWorkspaceRoot = ".";
    if (!definition) goto done;
    agent = xworkAgentCreateWithRuntime(runtime, definition, &options, &error);
    if (!agent || !xworkAgentRegisterMcpDiscoveryTools(agent, &error) ||
        xworkAgentRun(agent, prompt, &result, &error) != XWORK_RESULT_OK ||
        result.uToolCalls != 2 || result.uModelCalls != 3 || !result.sFinalText ||
        strcmp(result.sFinalText, "Verified 17 tests.") ||
        !xworkAgentMcpSelection(agent, "mcp__build__inspect", &hint) ||
        !xworkRuntimeSetMcpServerEnabled(runtime, "build", false, &error) ||
        xworkAgentRestoreMcpTool(agent, &hint, XWORK_TOOL_EFFECT_ALL, 65536, NULL, UINT64_MAX, &error) ||
        error.eCode != XWORK_ERROR_POLICY) goto done;
    cursor = 0;
    if (xworkSkillSearch(catalog, &access, NULL, &cursor, &item, 1)) goto done;
    printf("%s Revoked the server and its dependent Skill.\n", result.sFinalText);
    status = 0;
done:
    if (status) fprintf(stderr, "Skill/MCP example failed at step %u: %s %s\n",
                        step, error.sMessage, model_error.sMessage);
    xrtFree(prompt);
    xworkRunResultUnit(&result);
    xworkAgentDestroy(agent);
    xworkAgentDefinitionRelease(definition);
    xllmSessionDestroy(session);
    xllmClientDestroy(client);
    xworkSkillCatalogDestroy(catalog);
    xworkRuntimeRelease(runtime);
    return status;
}
