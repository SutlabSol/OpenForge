#ifndef OPENFORGE_NET_OVERRIDE_H
#define OPENFORGE_NET_OVERRIDE_H

#include "halo_port_limits.h"
#include "openforge_version.h"

#ifdef HALO_PORT_NETWORK_VERSION
#undef HALO_PORT_NETWORK_VERSION
#endif
#define HALO_PORT_NETWORK_VERSION ((unsigned int)openforge_get_network_version())

#ifdef HALO_PORT_NETWORK_VERSION_ADVERTISED
#undef HALO_PORT_NETWORK_VERSION_ADVERTISED
#endif
#define HALO_PORT_NETWORK_VERSION_ADVERTISED ((unsigned int)openforge_get_network_version_advertised())

#ifdef HALO_PORT_NETWORK_VERSION_PLAYS
#undef HALO_PORT_NETWORK_VERSION_PLAYS
#endif
#define HALO_PORT_NETWORK_VERSION_PLAYS(theirs, mcc) \
	(openforge_network_version_plays((unsigned int)(theirs), (int)(mcc)))

#endif /* OPENFORGE_NET_OVERRIDE_H */
