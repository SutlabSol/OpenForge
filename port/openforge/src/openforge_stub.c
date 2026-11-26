/*
OPENFORGE_STUB.C

Phase 0 foundation state and network-version routing for OpenForge.
Replaced/expanded cleanly as Phases 1 and 2 are brought online.
*/

#include "openforge_version.h"
#include "halo_port_limits.h"

#include <string.h>

static int g_openforge_test_mode = 0;

int openforge_is_active(void)
{
	return !g_openforge_test_mode;
}

int openforge_test_mode_active(void)
{
	return g_openforge_test_mode;
}

void openforge_set_test_mode(int enabled)
{
	g_openforge_test_mode = enabled ? 1 : 0;
}

int openforge_get_network_version(void)
{
	if (g_openforge_test_mode)
		return (int)HALO_PORT_NETWORK_VERSION;
	return (int)OPENFORGE_NETWORK_VERSION;
}

/* Phase 0 menu event dispatcher invoked from menu_functions.c under OPENFORGE_BUILD. */
int openforge_handle_menu_event(const char *name)
{
	if (!name)
		return 0;
	if (!strcmp(name, "openforge edit mode select") ||
		!strcmp(name, "openforge coop select"))
	{
		openforge_set_test_mode(0);
		return 1;
	}
	if (!strcmp(name, "openforge test mode select"))
	{
		openforge_set_test_mode(1);
		return 1;
	}
	if (!strcmp(name, "openforge menu noop"))
	{
		return 1;
	}
	return 0;
}
