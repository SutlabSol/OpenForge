/*
OCEM_PROFILE.H

Build-profile constants for OpenForge OCEM v1/v2 support (Universal vs PC UNLIMITED).
Pure preprocessor macros shared across C89 game units, C11 platform units,
and standalone test tools.

NOTE: OpenForge keeps OpenCE's stock halo_port_limits.h and halo_port_capacity.h
untouched so vanilla OpenCE multiplayer and saved-game compatibility remain intact.
*/

#ifndef __OCEM_PROFILE_H
#define __OCEM_PROFILE_H

#define OCEM_PROFILE_UNIVERSAL     0
#define OCEM_PROFILE_PC_UNLIMITED  1

#ifndef OCEM_BUILD_PROFILE
#if defined(HALO_ARM64_GUEST) || defined(HALO_WEB)
#define OCEM_BUILD_PROFILE OCEM_PROFILE_UNIVERSAL
#else
#define OCEM_BUILD_PROFILE OCEM_PROFILE_PC_UNLIMITED
#endif
#endif

/* Explicit Universal profile ceilings (shared by validators regardless of host profile) */
#define OCEM_UNIVERSAL_TAG_CACHE_BYTES        0x04000000UL
#define OCEM_UNIVERSAL_FILE_MAX_BYTES         0x30000000ULL
#define OCEM_UNIVERSAL_MAX_BSP_TRIANGLES      524288UL
#define OCEM_UNIVERSAL_MAX_BVH_TRIANGLES      524288UL
#define OCEM_UNIVERSAL_MAX_MESH_CHUNKS        4096UL
#define OCEM_UNIVERSAL_MAX_BVH_NODES          1048576UL
#define OCEM_UNIVERSAL_MAX_BVH_VERTICES       524288UL
#define OCEM_UNIVERSAL_MAX_MODEL_NODES_EXT    64

#if OCEM_BUILD_PROFILE == OCEM_PROFILE_PC_UNLIMITED

#define OCEM_BUILD_TAG                            "OpenForge OCEMU (PC UNLIMITED)"

/* geometry and 1:1 BVH2 collision ceilings (per structure BSP) */
#define OCEM_MAX_BSP_TRIANGLES                    4194304UL
#define OCEM_MAX_MESH_CHUNKS                      16384UL
#define OCEM_MAX_BVH_TRIANGLES                    4194304UL
#define OCEM_MAX_BVH_NODES                        8388608UL
#define OCEM_MAX_BVH_VERTICES                     4194304UL

/* 32-bit /LARGEADDRESSAWARE virtual address layout:
   - 0x40440000..0x60440000: 512 MiB lazy CE/OCEM reservation (0 B idle;
     shares 0x50000000..0x54000000 mutually exclusively with MCC maps;
     falls back to 248 MiB at 0x40440000..0x4FC40000 if 512 MiB is busy) */
#define OCEM_TAG_CACHE_BYTES                      0x20000000UL
#define OCEM_TAG_CACHE_FALLBACK_BYTES             0x0F800000UL
#define OCEM_MCC_SHARED_WINDOW                    1
#define OCEM_MCC_WINDOW_MIN_ADDRESS               0x50000000UL
#define OCEM_CACHE_FILE_MAX_BYTES                 0x40000000ULL
#define OCEM_ALLOW_TAG_EXT_SIM                    1
#define OCEM_MAX_MODEL_GEOMETRY_BYTES             0x04000000UL
#define OCEM_MAX_MODEL_NODES_EXT                  256

#define OCEM_MAX_LIGHTMAPS_PER_STRUCTURE          512
#define OCEM_MAX_HS_SYNTAX_NODES                  32767
#define OCEM_MAX_HS_SCRIPTS                       1024

#define OCEM_DEFAULT_LOD_BIAS                     0
#define OCEM_DEFAULT_MAX_TEXTURE_SIZE             4096

#else /* OCEM_PROFILE_UNIVERSAL */

#define OCEM_BUILD_TAG                            "OpenForge OCEM (Universal)"

#define OCEM_MAX_BSP_TRIANGLES                    OCEM_UNIVERSAL_MAX_BSP_TRIANGLES
#define OCEM_MAX_MESH_CHUNKS                      OCEM_UNIVERSAL_MAX_MESH_CHUNKS
#define OCEM_MAX_BVH_TRIANGLES                    OCEM_UNIVERSAL_MAX_BVH_TRIANGLES
#define OCEM_MAX_BVH_NODES                        OCEM_UNIVERSAL_MAX_BVH_NODES
#define OCEM_MAX_BVH_VERTICES                     OCEM_UNIVERSAL_MAX_BVH_VERTICES

#define OCEM_TAG_CACHE_BYTES                      OCEM_UNIVERSAL_TAG_CACHE_BYTES
#define OCEM_TAG_CACHE_FALLBACK_BYTES             0x01700000UL
#define OCEM_MCC_SHARED_WINDOW                    0
#define OCEM_MCC_WINDOW_MIN_ADDRESS               0x45000000UL
#define OCEM_CACHE_FILE_MAX_BYTES                 OCEM_UNIVERSAL_FILE_MAX_BYTES
#define OCEM_ALLOW_TAG_EXT_SIM                    0
#define OCEM_MAX_MODEL_GEOMETRY_BYTES             0x01000000UL
#define OCEM_MAX_MODEL_NODES_EXT                  OCEM_UNIVERSAL_MAX_MODEL_NODES_EXT

#define OCEM_MAX_LIGHTMAPS_PER_STRUCTURE          256
#define OCEM_MAX_HS_SYNTAX_NODES                  19001
#define OCEM_MAX_HS_SCRIPTS                       512

#if defined(HALO_ARM64_GUEST) || defined(HALO_WEB)
#define OCEM_DEFAULT_LOD_BIAS                     1
#define OCEM_DEFAULT_MAX_TEXTURE_SIZE             1024
#else
#define OCEM_DEFAULT_LOD_BIAS                     0
#define OCEM_DEFAULT_MAX_TEXTURE_SIZE             2048
#endif

#endif /* OCEM_BUILD_PROFILE */

#endif /* __OCEM_PROFILE_H */
