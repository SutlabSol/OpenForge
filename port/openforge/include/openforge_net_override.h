#ifndef OPENFORGE_NET_OVERRIDE_H
#define OPENFORGE_NET_OVERRIDE_H

#include "openforge_version.h"

#ifdef HALO_PORT_NETWORK_VERSION
#undef HALO_PORT_NETWORK_VERSION
#endif
#define HALO_PORT_NETWORK_VERSION ((unsigned int)openforge_get_network_version())

#endif /* OPENFORGE_NET_OVERRIDE_H */
