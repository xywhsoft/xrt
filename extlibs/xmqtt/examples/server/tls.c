#include "app_listener.h"
#include "app_tls.h"
#include <stdlib.h>
#include <string.h>

int main(int Argc, char** Argv)
{
	bool Compare = Argc >= 4 && !strcmp(Argv[3], "--compare");
	uint32 Workers = Compare ? 1 : 2;
	if (Compare && Argc >= 6 && !strcmp(Argv[Argc - 2], "--workers")) {
		const char* Text = Argv[Argc - 1];
		char* End;
		unsigned long Count = strtoul(Text, &End, 10);
		if (*Text < '0' || *Text > '9' || *End || !Count || Count > 64) {
			fputs("--workers requires a count from 1 to 64\n", stderr);
			return 2;
		}
		Workers = (uint32)Count;
		Argc -= 2;
	}
	if (Argc != 3 && !(Compare && (Argc == 4 || Argc == 5))) {
		puts("usage: examples_server_tls certificate.der rsa-private-key.der [--compare [max-connections 1..10000] [--workers 1..64]]");
		return Argc == 1 ? 0 : 1;
	}
	xmqttserverconfig Config;
	if (!xmqttServerConfigInit(&Config)) return 1;
	if (Compare && Argc == 5) {
		const char* Text = Argv[4];
		char* End;
		unsigned long Limit = strtoul(Text, &End, 10);
		if (*Text < '0' || *Text > '9' || *End || !Limit || Limit > 10000) {
			fputs("--compare requires a connection limit from 1 to 10000\n", stderr);
			return 2;
		}
		Config.MaxConnections = (size_t)Limit;
	}
	serverexample Example = {0};
	if (!exampleServerSelectBackend(&Example)) return 2;
	xtlsserverconfig Tls;
	if (!exampleServerLoadTls(&Tls, Argv[1], Argv[2])) return 1;

#if defined(XMQTT_FEATURE_XMQTT_CODEC311)
	Config.Allow311 = true;
#endif
	Example.Tls = &Tls;
	char Endpoint[80];
	bool Ready = exampleServerStart(&Example, &Config, Workers) &&
		xrtNetAddrEndpointText(&Example.Address, Endpoint, sizeof(Endpoint));
	if (Ready) {
		puts(Endpoint);
		fflush(stdout);
		(void)getchar();
	}
	bool Closed = exampleServerStop(&Example);
	exampleServerReleaseTls(&Tls);
	return Ready && Closed ? 0 : 1;
}
