#ifndef OPENFORGE_VERSION_H
#define OPENFORGE_VERSION_H

#define OPENFORGE_VERSION_MAJOR 1
#define OPENFORGE_VERSION_MINOR 38
#define OPENFORGE_VERSION_PATCH 10
#define OPENFORGE_VERSION_STRING "1.38.10"
#define OPENFORGE_APP_NAME "OpenForge"
#define OPENFORGE_WINDOW_TITLE "OpenForge v" OPENFORGE_VERSION_STRING
#define OPENFORGE_DATA_DIR "OpenForge"
#define OPENFORGE_LEGACY_DATA_DIR "OpenForge_data"

/* Co-Op Forge isolated protocol version (distinct from vanilla OpenCE).
   Test Map mode dynamically switches to vanilla HALO_PORT_NETWORK_VERSION. */
#define OPENFORGE_NETWORK_VERSION 0x4F460008u

/* Firefight Forge markers and UI remain hidden for vanilla OpenCE parity. */
#define OPENFORGE_SHOW_FIREFIGHT 0

int openforge_get_network_version(void);
int openforge_get_network_version_advertised(void);
int openforge_network_version_plays(unsigned int theirs, int mcc);
int openforge_test_mode_active(void);
int openforge_is_active(void);
void openforge_set_test_mode(int enabled);

#endif /* OPENFORGE_VERSION_H */
