/*
OPENFORGE_PACK_COMPAT.C

Clean zero-external-pack compatibility layer replacing optional legacy
modules (Skulls, Randomizer, Social, Firefight runtime previews,
and monolithic pack downloaders) with OpenForge's lazy stock index and
strict protocol isolation.
*/

#include "cseries.h"
#include "openforge_version.h"
#include "openforge_stock_index.h"
#include "openforge_tag_bundle.h"
#include "halo_port_limits.h"

#include <stddef.h>
#include <stdint.h>

/* ---------- Test Map & Protocol Routing ---------- */

static int g_openforge_test_mode = 0;
extern int g_forge_session_enabled;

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
	return g_forge_session_enabled ? (int)OPENFORGE_NETWORK_VERSION : (int)HALO_PORT_NETWORK_VERSION;
}

int openforge_get_network_version_advertised(void)
{
	if (g_openforge_test_mode)
		return (int)HALO_PORT_NETWORK_VERSION_ADVERTISED;
	return g_forge_session_enabled ? (int)OPENFORGE_NETWORK_VERSION : (int)HALO_PORT_NETWORK_VERSION_ADVERTISED;
}

int openforge_network_version_plays(unsigned int theirs, int mcc)
{
	if (!g_openforge_test_mode && g_forge_session_enabled)
		return theirs == (unsigned int)OPENFORGE_NETWORK_VERSION ||
			theirs == ((unsigned int)OPENFORGE_NETWORK_VERSION & 0xFFFFu);
	return HALO_PORT_NETWORK_VERSION_PLAYS(theirs, mcc) ? 1 : 0;
}

/* ---------- Removed Non-Forge Modules (Zero Links / False Stubs) ---------- */

unsigned char skulls_effect_harmless = 0;
unsigned char skulls_effect_no_objects = 0;
char const *randomizer_borrowed_weapon_label(long tag_index) { (void)tag_index; return ""; }
extern unsigned char faber_social_is_typing(void);
unsigned char social_chat_typing(void) { return faber_social_is_typing() ? 1 : 0; }
boolean firing_range_requested(void) { return FALSE; }
void mcc_pause_forge(boolean on) { (void)on; }
long tag_injector_level_profile(void) { return NONE; }
long tag_injector_level_baked_profile(void) { return NONE; }
long tag_injector_level_props_profile(void) { return NONE; }
char const *tag_injector_tag_level_name(long profile, long tag) { (void)profile; (void)tag; return NULL; }
void custom_edition_injected_models_dispose(void) {}
boolean controller_glyph_lookup(short style, short slot, void **bitmap, short bounds[4])
{
	(void)style; (void)slot; (void)bitmap; (void)bounds;
	return FALSE;
}
long hud_hires_placeholder_asset(unsigned long data) { (void)data; return -1; }
boolean death_volume_is_deadly(short volume_index) { (void)volume_index; return FALSE; }
boolean death_volume_column(void const *point, float height) { (void)point; (void)height; return FALSE; }
int forge_campaign_actor_wanted(char const *name)
{
	if (!name || !name[0])
		return 0;
	if (_strnicmp(name, "characters\\", 11) != 0)
		return 0;
	if (strstr(name, "cortana") || strstr(name, "captain") || strstr(name, "pilot") ||
		strstr(name, "crewman") || strstr(name, "monitor") || strstr(name, "dead"))
	{
		return 0;
	}
	return 1;
}
void tag_multiplayer_game_forge_profile_set(long profile) { (void)profile; }
unsigned long tag_bundle_file_data_offset(unsigned char const *header) { (void)header; return 0; }
enum tag_bundle_status tag_bundle_load_tags(unsigned char *b, unsigned long ts, unsigned long s, struct tag_bundle_loaded *l)
{
	(void)b; (void)ts; (void)s; (void)l;
	return _tag_bundle_status_bad_bundle;
}

/* Firefight Forge previews and runtime checks remain disabled unless OPENFORGE_SHOW_FIREFIGHT != 0. */
unsigned char firefight_active(void) { return 0; }
unsigned char multiplayer_firefight_mode(void) { return 0; }
unsigned char firefight_is_generator_hidden_biped(long object_index) { (void)object_index; return 0; }
unsigned char firefight_stats_poll_pending_link_popup(char *c, size_t cs, char *d, size_t ds)
{
	if (c && cs) c[0] = 0;
	if (d && ds) d[0] = 0;
	return 0;
}
unsigned char firefight_dropship_preview_departing(void) { return 0; }
unsigned char firefight_dropship_preview_start(void const *zone, float facing, long tag) { (void)zone; (void)facing; (void)tag; return 0; }
void firefight_dropship_preview_stop(void) {}
short firefight_dropship_preview_update(float seconds) { (void)seconds; return 0; }
unsigned char firefight_flood_drop_preview_start(void const *zone, float facing, long tag) { (void)zone; (void)facing; (void)tag; return 0; }
void firefight_flood_drop_preview_stop(void) {}
unsigned char firefight_flood_drop_preview_update(float seconds) { (void)seconds; return 0; }
short firefight_ordnance_preview_start(void const *area, long area_object, short count) { (void)area; (void)area_object; (void)count; return 0; }
short firefight_ordnance_preview_update(void) { return 0; }
void firefight_ordnance_preview_stop(void) {}
void firefight_ordnance_preview_refusals(char *text, long size) { if (text && size > 0) text[0] = 0; }

/* ---------- Lazy Stock Index & Community Vault Adapter (Phase 6 Hook) ---------- */

int tag_pack_ready(char const *name)
{
	(void)name;
	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
	return 1;
}

void tag_pack_request(char const *name)
{
	(void)name;
	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
}

unsigned long tag_pack_content(char const *name)
{
	(void)name;
	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
	return (unsigned long)openforge_stock_index_map_count();
}

long port_tag_packs_find(char const *name)
{
	(void)name;
	if (!openforge_stock_index_ready())
		openforge_stock_index_load_cached_only();
	return openforge_stock_index_map_count() > 0 ? 0 : -1;
}

long port_tag_packs_map_count(long pack)
{
	(void)pack;
	return (long)openforge_stock_index_map_count();
}

char const *port_tag_packs_map(long pack, long index)
{
	struct openforge_stock_map_info const *info = openforge_stock_index_map_get((int)index);
	(void)pack;
	return info ? info->map_name : NULL;
}

long port_tag_profiles_scan(void) { return 0; }
long port_tag_profiles_count(void) { return 0; }
long port_tag_profiles_find(char const *folder) { (void)folder; return -1; }
char const *port_tag_profiles_folder(long profile) { (void)profile; return ""; }
char const *port_tag_profiles_name(long profile) { (void)profile; return ""; }
long port_tag_profiles_tag_count(long profile) { (void)profile; return 0; }
unsigned long port_tag_profiles_tag_group(long profile, long tag) { (void)profile; (void)tag; return 0; }
char const *port_tag_profiles_tag_name(long profile, long tag) { (void)profile; (void)tag; return ""; }
char const *port_tag_profiles_tag_map(long profile, long tag) { (void)profile; (void)tag; return ""; }
int port_tag_profiles_tag_enabled(long profile, long tag) { (void)profile; (void)tag; return 0; }
int port_tag_profiles_tag_mcc_own(long profile, long tag) { (void)profile; (void)tag; return 0; }
char const *port_tag_profiles_tag_option(long profile, long tag, char const *key) { (void)profile; (void)tag; (void)key; return ""; }
unsigned long port_tag_profiles_tag_size(long profile, long tag) { (void)profile; (void)tag; return 0; }
unsigned long port_tag_profiles_tag_signature(long profile, long tag) { (void)profile; (void)tag; return 0; }
long port_tag_profiles_tag_find(long profile, unsigned long group, char const *name) { (void)profile; (void)group; (void)name; return -1; }
long port_tag_profiles_bundle_open(long profile, long tag, unsigned long *size) { (void)profile; (void)tag; if (size) *size = 0; return -1; }
int port_tag_profiles_bundle_read_at(long handle, unsigned long offset, void *buffer, unsigned long size) { (void)handle; (void)offset; (void)buffer; (void)size; return 0; }
void port_tag_profiles_bundle_close(long handle) { (void)handle; }
long port_tag_profiles_baked_build(long const *p, long const *t, long c, char const *a) { (void)p; (void)t; (void)c; (void)a; return 0; }
long port_tag_profiles_baked_build_local(long const *p, long const *t, long c, char const *a) { (void)p; (void)t; (void)c; (void)a; return 0; }
int port_tag_profiles_baked_unpack(char const *a, char const *id) { (void)a; (void)id; return 0; }
int port_tag_profiles_baked_present(char const *id) { (void)id; return 0; }
long port_tag_profiles_baked_open(char const *id) { (void)id; return -1; }
void port_tag_profiles_baked_scratch_path(char *path, unsigned long size) { if (path && size) path[0] = 0; }
